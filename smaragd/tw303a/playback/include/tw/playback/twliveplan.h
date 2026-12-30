#ifndef _TW_LIVE_PLAN_H_
#define _TW_LIVE_PLAN_H_

#include "tw/core/twtypes.h"
#include "tw/mix/twgainstage.h"
#include "tw/plugins/twpluginslotproc.h"

#include <cstdint>
#include <memory>
// Only for twLiveMixRingDefaultDepth, so requiredRingDepth() can name the same
// number openLive() sizes the ring with.
#include "tw/playback/twlivering.h"

#include <string>
#include <vector>

class twComponent;
class twMixer;
class twRewire;
class twLiveTail;

// QBX-493: THE DELAY RINGS' POOL. Every live delay line's ring (alignment and
// bypass) is ONE heap buffer with exactly ONE owner at any time: the
// DelayLine that holds its Ring. A Ring is taken here by finalize() on the
// main thread - reused from the pool when one of the size is free, else
// allocated UNINITIALISED (a line never reads a frame it was not written,
// twLivePlan::runDelayLine) - and given back by its deleter when its plan is
// destroyed, which is never on the pump (it retires plans to the main
// thread, LiveGraphPump::drainRetired()). The pump moves Rings between plans
// at adoption (carryDelayLine, CarryMode::Swap): O(1), nothing copied,
// nothing allocated, nothing freed. The pool keeps at most kMaxPooledFloats;
// a Ring given back past that, or while another thread holds the pool, is
// freed.
class twLiveRingPool {
public:
    struct Give {
        std::size_t floats = 0;
        void operator()( float *p ) const;
    };
    using Ring = std::unique_ptr<float[], Give>;

    static constexpr std::size_t kMaxPooledFloats = (std::size_t)24 << 20;   // 96 MB

    // Main thread (finalize()). Never zero-filled.
    static Ring take( std::size_t floats );

    // Process-wide counters, for the gates.
    static std::uint64_t allocs();    // new buffers
    static std::uint64_t reuses();    // taken from the pool
    static std::uint64_t returns();   // given back into the pool
    static std::uint64_t frees();     // given back and freed
    static std::size_t   pooledFloats();
};

// THE LIVE PLAN (proposal 21 L1a, design D1).
//
// An IMMUTABLE, main-thread-built snapshot of the live-owned subgraph. It is
// deliberately NOT a component graph: the frozen-page machinery is unreachable
// from the pump (a live thread is `RenderPolicy::Never`), and the parts of the
// graph that survive block-wise are three pure-in-position pieces —
// `twPluginSlotProcessor::render(..., positional=true)`, `twGainStage::
// applyGain` over an Envelope snapshot, and `twRewire`'s channel map. The plan
// is those three, per track, in order, plus the frozen inputs a folder sums by
// position.
//
// LIFETIME. The pump holds it as `shared_ptr<const twLivePlan>` and adopts a
// new one under planMutex_ at the top of a block (setPlan(); this said "a
// single atomic_store" until QBX-298); the OLD plan is released after the
// pump's next block, so nothing is destroyed underneath a render in flight (design §3).
//
// SCRATCH. The plan owns the pump's working buffers, allocated ONCE by
// finalize() for the widest track x the device block. They are `mutable` and
// belong to whichever pump holds the plan — which is exactly one, because a
// plan is built for one pump. That is what makes the pump's steady state
// allocation-free without giving the pump a resize path on its own hot loop.
//
// A COPY DOES NOT CARRY THE SCRATCH (QBX-298). Copying a plan is how a caller
// derives the next one ("the same, but playing"), and the plan it copies may
// already be held by a running pump, which writes that scratch on every block.
// A member-wise copy READ it there: TSan named the copy constructor against
// LiveGraphPump::renderTrack. So the scratch is a member whose copy is EMPTY:
// a copy is an unfinalized plan (scratch() returns nullptr) until its own
// finalize(), and copying a published plan touches only what is immutable.

// Where a live track's audio comes in. L1a defines the seam; L1b hands it an
// input device's SPSC ring, L2 an instrument (no audio input at all).
class twLiveInputSource {
public:
    virtual ~twLiveInputSource() = default;

    // Fill `channels` PLANAR buffers with `frames` frames for project position
    // `pos`. Returns how many frames it actually delivered; the pump zero-fills
    // the shortfall (a dropout is silence plus a counter, never a stall).
    //
    // Called ON THE PUMP THREAD: it must not block, allocate, take a component
    // mutex or touch Qt. `pos` is passed because a SYNTHETIC source (the L1a
    // harness) is a pure function of position; a device ring ignores it.
    virtual std::size_t pull( float *const *out, std::size_t channels,
                              std::size_t frames, offset_t pos ) = 0;

    // A POSITIONAL source ACROSS A MOVED READ (QBX-428, shell inv. 97 item 5).
    // The pump pulls a positional source at `pos + inputOffset`; when an
    // adopted plan moved that offset (a change of the live backing delay D)
    // from `fromOffset` to `toOffset`, the first block rendered with the new
    // one started at `flipAt`, and the pump calls this instead of pull() for
    // every block from then until a reposition that leaves the timeline (a
    // seek, a wrap, a transport edge; not the one an arm makes onto the
    // timeline already playing). `pos` is the block's
    // position (the heard side, before any offset). The source decides what
    // happens at the seam; the default is a plain jump to the new read, which
    // is what a source with nothing to keep whole (the L1a harness) wants.
    // Same rules as pull().
    virtual std::size_t pullAcrossMove( float *const *out, std::size_t channels,
                                        std::size_t frames, offset_t pos,
                                        std::int64_t toOffset, std::int64_t fromOffset,
                                        offset_t flipAt )
    {
        (void)fromOffset;
        (void)flipAt;
        return pull( out, channels, frames, (offset_t)( pos + (offset_t)toOffset ) );
    }

    // RESYNC AFTER A CLOCK STALL (QBX-320). A STREAM (a device ring) kept
    // filling while the transport clock stood still, so its backlog is now
    // that much deeper and everything monitored from it would stay that much
    // late until disarm; discard() throws away up to `frames` of its OLDEST
    // queued frames and returns how many it threw away. A POSITIONAL source
    // (the harness, the metronome) is a function of `pos`, has no backlog, and
    // is not asked: isStream() is false, which is the default. Same rules as
    // pull(): pump thread, no block, no allocation, no lock.
    virtual bool        isStream() const { return false; }
    virtual std::size_t discard( std::size_t frames ) { (void)frames; return 0; }

    // QBX-530: A RESTART GIVES THE INPUT BACK. A STREAM is told, before the
    // pump renders each block, which ring entry the block is (`tag`, the
    // ring's write index + 1), so it can remember which of its frames went
    // into which entry. When a reposition drops the queued run, the pump asks
    // it to serve again - before anything new - every frame it delivered into
    // an entry from `fromTag` on, less the oldest `starvedFrames` (the RT starved
    // that long, so their time has passed), and the input stays exactly as deep, and as
    // late, as it was. Returns the frames it will serve again. Same rules as
    // pull(); a positional source has nothing to give back.
    virtual void        tagBlock( std::uint64_t tag ) { (void)tag; }
    virtual std::size_t rewind( std::uint64_t fromTag, std::uint64_t starvedFrames )
    { (void)fromTag; (void)starvedFrames; return 0; }
};

// One member of the live closure, in render order (children before parents).
struct twLiveTrackPlan {
    // Identity/diagnostics only — the plan NEVER walks the graph. The pump
    // reads pages off `frozenInputs`, and nothing else here is a component.
    std::string name;

    idx_t channels = 1;

    // The slot processors, in slot order. A null entry is skipped (a slot with
    // no processor is transparent), which is how a chain keeps its shape while
    // a plugin is missing.
    //
    // NOT named `slots`: Qt Core is on this module's include path and `slots`
    // is one of its keyword macros, so the member would expand to nothing.
    std::vector<std::shared_ptr<audio::twPluginSlotProcessor> > inserts;

    // The fader, snapshotted when the plan was built (twGainStage::envelope()).
    twGainStage::Envelope gain;

    // twRewire::channelMap(): output channel c is input channel map[c]. Empty
    // is the identity, which is every track today.
    std::vector<idx_t> channelMap;

    // Where this track's audio comes from. Exactly one of:
    //   input      — an armed audio track (case (i)): the input ring.
    //   (neither)  — an instrument track (case (ii)): its slot 0 is a generator
    //                and produces from events; the audio input is silence.
    //   frozen/live — a folder (case (iii)): the sum of its children.
    std::shared_ptr<twLiveInputSource> input;

    // A folder's UNARMED children, read BY POSITION out of their frozen root
    // pages (`getPageIfExists`, try-lock, miss = the previous page or silence).
    // The pump never demands them; the readahead re-roots demands for exactly
    // this list (L1b). Summed ONLY while `transport.playing` (design D2): the
    // list stays populated while stopped because it is also what the page
    // warming at the locator reads.
    std::vector<std::shared_ptr<twComponent> > frozenInputs;

    // A folder's LIVE children: indices into twLivePlan::tracks, all strictly
    // less than this track's own index (the vector is in topological order).
    std::vector<int> liveChildren;

    // FALSE for a track that has no position in the transport's domain: one
    // held by an ARRANGEMENT root (QBX-286). Its clips keep sounding from the
    // arrangement's capture, so the pump hands its inserts the plan's
    // transport with the sequenced feed OFF and the automation held at 0 -
    // feeding them at master positions would play them a second time, at the
    // wrong place.
    bool sequenced = true;

    // --- PROPOSAL 60 M10 (QBX-414): the live lane's latency (D3, D14) -------
    //
    // IDENTITY ACROSS PLANS. A plan is rebuilt for a fader move as readily as
    // for an arm, and the delay lines below are STATEFUL: the pump carries a
    // line's history from the plan it replaces to the new one by this key
    // (the STrack's address for a track, a fixed tag for a synthetic node).
    // 0 = no identity, the line starts silent.
    std::uint64_t key = 0;

    // A POSITIONAL input (the metronome): a pure function of the position it
    // is pulled at, so it is ALIGNED BY ITS READ POSITION like a frozen input
    // (`inputOffset`), never by a delay line, and it does not take part in
    // its parent's live alignment. A device input or an instrument is not.
    bool positional = false;

    // QBX-434 (shell inv. 101): a member ONLY an audition hold put in the plan
    // (the piano roll's keyboard audition). It is treated as CONSTRAINED: its
    // live path never raises its parent's linLatency, so a key press moves
    // neither D nor any other track's alignment; it is aligned at its parent's
    // sum when it is no later than the rest (alignDelay = lin - livePath) and
    // otherwise plays late by its own chain (alignDelay 0).
    bool unaligned = false;

    // Computed by twLivePlan::computeLatency() on the main thread, from the
    // values the graph PUBLISHED (an insert's cached latency, a frozen root's
    // path), and never re-derived by the pump:
    //   ownLatency  the inserts in series (their cached latency; a bypassed
    //               insert keeps it, D13, and its bypass copy is delayed by it)
    //   linLatency  the latest live child at this track's sum (0: none)
    //   livePath    ownLatency + linLatency: how late this track's output is
    //               against the "now" its live material entered at
    //   alignDelay  the REAL DELAY LINE on this track's output at its parent's
    //               sum: parent.linLatency - livePath. Kept under constrain
    //               (D14): live paths stay aligned with each other.
    //   inputOffset a positional input is pulled at pos + inputOffset
    //   frozenOffsets[k]  frozenInputs[k] is read at pos + frozenOffsets[k]
    std::uint32_t ownLatency = 0;
    std::uint32_t linLatency = 0;
    std::uint32_t livePath   = 0;
    std::uint32_t alignDelay = 0;
    std::int64_t  inputOffset = 0;
    std::vector<std::int64_t> frozenOffsets;
    int parent = -1;   // the track whose liveChildren name this one; -1 = the output

    // --- QBX-426 (proposal 60 D10 in the live lane): AUTOMATION FOLLOWS THE
    // MATERIAL, as it does in the frozen graph (M4's parameter lanes at
    // P - Lin, M5's fader at P - Lin). At block position `pos` the live
    // material reaching insert k entered the track's sum at pos - insertLin[k]
    // (the latest live child at the sum, plus the inserts before k in series,
    // a bypassed one included: D13), and the material reaching the fader at
    // pos - faderLin (= livePath). The pump hands insertLin[k] to the slot as
    // `render(..., automationLag)` and applies the fader Envelope -- volume,
    // mute, pan and the mute ramp's anchor -- at pos - faderLin. Computed by
    // computeLatency() from the SAME latency reads as ownLatency, so the lags
    // and the delay lines can never disagree within one plan.
    //
    // CONSTRAIN DOES NOT MOVE THEM (the rule, shell inv. 98): constrain moves
    // the BACKING, never the live lane's processing, so the lags are the live
    // paths with constrain on or off. A live folder's FROZEN inputs read under
    // constrain are not on that position (they are read ahead so the backing
    // leaves undelayed); the folder's curves follow its live material. A
    // POSITIONAL source (the metronome) has no inserts and a unity Envelope.
    // Every latency 0 => every lag 0 => today's render, byte for byte.
    std::vector<std::uint32_t> insertLin;   // one per `inserts` entry
    std::uint32_t              faderLin = 0;
};

class twLivePlan {
public:
    std::vector<twLiveTrackPlan> tracks;

    // The top of the closure — the track whose output goes into the ring.
    // -1 == an empty plan (the pump then produces nothing).
    int outputTrack = -1;

    // The device block the plan is scratch-sized for, and the project rate the
    // processors are rendered at.
    length_t blockFrames = 0;
    int      sampleRate  = 48000;

    // THE PRECONDITION RESULT (design D3). true == the master really is
    // `twMixer(unity) -> twRewire(identity)`, so `root(unarmed) + ring` is
    // exact and the RT adds the ring to the frozen root page. false == the
    // master has joined the closure, the pump renders it, and the RT POPS THE
    // RING ONLY. The plan builder decides once; the RT never re-derives it.
    bool masterLinear = true;

    // The epoch gate the entries carry (see twlivering.h). `flipEpoch` is the
    // root rewire's contentEpochNow() read after the arm wiring's bump;
    // `flipEpochPrime` is the same after the disarm wiring, and is 0 for any
    // plan that is not the disarm tail.
    std::uint64_t flipEpoch      = 0;
    std::uint64_t flipEpochPrime = 0;
    // A monotone number the publisher stamps on every plan (QBX-437). The
    // pump commits it with each entry, so a disarm can gate the entries queued
    // before its tail plan (twLiveMixRing::setDisarmCut). 0 == unstamped.
    std::uint64_t generation     = 0;
    // THE FLUX (QBX-438, twlivering.h): the top-level members this plan's
    // flip moves (indices into `tracks`), whose share of the output the pump
    // writes as the entry's flux layer so the gate applies to them alone.
    // Only on a LINEAR master whose output is a unity sum of the members:
    // empty otherwise, and then the gate applies to the whole entry. `fluxTag`
    // names the set (non-zero iff `fluxTracks` is non-empty).
    std::vector<int> fluxTracks;
    std::uint64_t    fluxTag = 0;
    // QBX-485: the flux's tag when finalize() dropped the flux because it was
    // the output itself (the flux IS the entry): the entries carry it as
    // twLiveRingEntry::wholeTag, so the retake windows still know them.
    std::uint64_t    wholeFluxTag = 0;

    // --- QBX-454 (design S, playback inv. 22): THE PRE-RENDERED TAIL --------
    //
    // A hand-back plan (a disarm while playing) names the DEPARTING top-level
    // members in `tailTracks` and carries the `tail` they are rendered into.
    // The pump renders none of them, nor anything below them: at its first
    // block under this plan it hands them to its TAIL WORKER (twlivetail.h),
    // which renders them ahead of the clock into the tail's buffer while they
    // are still live-owned, and the pump sums that buffer where it would have
    // summed them (at `tailParent`) and writes it as the flux. So the freeze
    // path, once the monitor releases them, has the instances to itself.
    // Empty for every other plan, which then renders as it always did.
    std::vector<int>            tailTracks;
    std::shared_ptr<twLiveTail> tail;
    // Filled by finalize() from tailTracks: 1 for every track the worker
    // renders (the tail tracks and their live children, recursively), and the
    // one track that sums the tail tracks (-1 when a tail track IS the
    // output). A plan whose tail tracks do not share one parent drops the tail.
    std::vector<std::uint8_t>   tailMask;
    int                         tailParent = -1;
    // QBX-500 (plan 61 M2, playback inv. 43): MEMBERSHIP, NOT OWNERSHIP.
    // Track i belongs to this plan's tail job: what the tail worker renders,
    // what the pump sums the tail's block in place of, and what it skips
    // carrying once the tail runs. Whether the pump may render it NOW is the
    // owner table's answer (LiveGraphPump::mayRender()), never this one.
    bool isTailMember( int i ) const
    { return i >= 0 && (std::size_t)i < tailMask.size() && tailMask[(std::size_t)i] != 0; }

    // The transport every live-owned processor is rendered under (design D2).
    audio::twLiveTransport transport;

    // While STOPPED the pump has no engine clock to follow, so it counts from
    // here: `vpos = stoppedAnchor + blocks * n`, monotone by construction.
    offset_t stoppedAnchor = 0;

    // HOW FAR AHEAD OF THE RT the pump keeps the ring covered, in frames: it
    // renders while `nextPos < clock.nextFrame + leadFrames` and idles
    // otherwise (review fix 2). The pump must be at least one block ahead or
    // the RT finds nothing stamped for the frame it is on; more than that is
    // latency the user pays for nothing.
    //
    // NEGATIVE means "take the default", which is TWO blocks: one so the RT
    // always has the block it is on, one of slack for a late pump wake-up.
    // ZERO is a legal explicit value and means "cover nothing ahead", i.e. the
    // pump renders only when the RT has already moved on — useful only to a
    // test that is driving both sides itself.
    length_t leadFrames = -1;

    /// How deep the ring must be for this plan: the blocks inside the lead,
    /// plus the one the RT is consuming, plus one being written. openLive()
    /// sizes the ring; the pump WARNS (once) if a plan asks for more than the
    /// ring it was handed, because the symptom otherwise is a silent stall.
    std::uint32_t requiredRingDepth() const
    {
        if( blockFrames <= 0 ) return twLiveMixRingDefaultDepth;
        const length_t lead = ( leadFrames < 0 ) ? ( 2 * blockFrames ) : leadFrames;
        return (std::uint32_t)( ( lead + blockFrames - 1 ) / blockFrames ) + 2u;
    }

    // --- PROPOSAL 60 M10 (QBX-414, D3/D12/D14): THE BACKING DELAY ----------
    //
    // D is the latest live path where live and frozen material meet: the
    // output track's livePath (the ring in LinearSplit; the pump's master sum
    // in Closure). The BACKING is delayed by D -- the RT reads the root at
    // P + path(root) - D (twSpeaker::setLiveBackingDelay), the pump reads a
    // frozen input so that its material leaves the plan D late, and the
    // metronome is pulled so that its click leaves D late -- so the monitored
    // input and the backing it is played against stay together. CONSTRAIN
    // (SOpt::ConstrainDelayCompensation, default off) sets D to 0: the backing
    // is not delayed and the live paths play late by their chains, as before
    // PDC; the delay lines that align the live paths WITH EACH OTHER stay
    // (D14). Every latency 0 => every offset and delay 0: today's plan.
    bool          constrain    = false;
    std::uint32_t liveLatency  = 0;   // livePath(output): D before constrain
    std::uint32_t backingDelay = 0;   // D

    // The crossfade the pump applies when a plan it adopts moves a delay
    // line's tap or a frozen input's read offset (D12), in project frames.
    std::uint32_t fadeFrames = 120;

    // Fill the latency fields above and on every track. Main thread, after the
    // tracks, their inserts and frozen inputs are set and BEFORE finalize()
    // (which sizes the delay lines from them).
    //
    // `backingFixed` (QBX-434): the plan exists only for audition holds, so D
    // stays what it is with no plan at all, 0, as under constrain - without
    // reporting `constrain` (the option did not change).
    void computeLatency( bool constrainOn, bool backingFixed = false );

    // Allocate the scratch and validate the shape. Called once, on the main
    // thread, before the plan is published. Returns false (and logs) when the
    // plan is inconsistent — a topological order violation, a zero block.
    //
    // M10: `previous` is the plan this one replaces (the one the pump holds),
    // or null. Its delay lines size this plan's: a line whose delay goes to 0
    // is kept (at delay 0) so the pump can crossfade out of the old tap, and
    // every line holds the old delay's history as well as its own.
    bool finalize( const twLivePlan *previous = nullptr );
    // QBX-499 (plan 61 M1): tracks whose identity (key, else first insert)
    // an earlier track of this plan has too, counted by finalize(). The
    // pump's owner table is remapped by identity; a gate asserts 0.
    std::uint32_t identityDuplicates = 0;

    bool empty() const { return outputTrack < 0 || tracks.empty(); }

    // The pump's per-track working buffers: two planar blocks per track, so a
    // chain of inserts can ping-pong (twPluginSlotProcessor::render forbids
    // aliasing in and out). Valid only after finalize().
    float *scratch( int track, int which ) const;   // which = 0 | 1
    std::size_t scratchStride() const { return (std::size_t)blockFrames; }

    // --- the delay lines (M10). Pump-thread state, allocated by finalize() --
    //
    // One line per track whose alignDelay > 0 (`slot` -1) - QBX-493: and per
    // non-positional track with a key even at alignDelay 0, holding
    // alignHistoryFrames() of history - and one per LATENT
    // insert (`slot` = its index in `inserts`) for the D13 bypass copy, which
    // the pump otherwise passes undelayed. A line is a ring of `cap` frames
    // per channel, written every block and read `delay` frames back.
    struct DelayLine {
        std::uint64_t key     = 0;    // the track's key
        int           track   = -1;
        int           slot    = -1;   // -1 = the track's alignment line
        idx_t         channels = 1;
        std::uint32_t delay   = 0;
        std::size_t   cap     = 0;    // frames per channel
        std::size_t   write   = 0;    // next write index
        // The crossfade from a tap the previous plan used (D12): the first
        // `fadeLen` frames blend the old tap into the new one.
        std::uint32_t fadeFromDelay = 0;
        std::uint32_t fadeLen  = 0;
        std::uint32_t fadeDone = 0;
        // Frames run since adoption, and the first one whose tap reads a frame
        // that was really written (a line with no history reads silence until
        // then, and fades in over `fadeLen` from there, so a delay inserted
        // into a running stream is a short hole, never a click).
        std::uint64_t run       = 0;
        std::uint64_t validFrom = 0;
        // QBX-452: how many of the ring's newest frames were really written
        // into the stream - the history carried in at adoption plus every
        // block written since, saturating at `cap`. The line keeps it ITSELF
        // and carries it on: a plan adopted and replaced with no block
        // between (the pump adopts at the top of renderOneBlock and may then
        // idle) still holds what it was handed, which `run` does not know.
        std::uint64_t history   = 0;
        // QBX-442 (playback inv. 24): how many of those newest frames belong
        // to the timeline being rendered NOW - `history`, but zeroed at every
        // reposition that leaves the timeline (a seek, a wrap, a transport
        // edge), carried like it. What a bypass line holds is the insert's
        // own input, which the live refill reads back (twLiveInputHistory);
        // frames of a timeline that no longer exists are not that input.
        std::uint64_t timeline  = 0;
        float        *buf     = nullptr;   // planar, channels * cap
        // QBX-493: the buffer `buf` points into, when the line owns it (every
        // line finalize() makes; null for a line over borrowed storage, as
        // the unit tests build). Its ONE owner; moved, never shared.
        twLiveRingPool::Ring ring;
    };
    std::size_t delayLineCount() const { return scratch_.lines.size(); }
    DelayLine  *delayLine( std::size_t i ) const
    { return i < scratch_.lines.size() ? &scratch_.lines[i] : nullptr; }
    // The line on track `track`'s output (slot -1) or after its insert `slot`,
    // or null when there is none.
    DelayLine  *findDelayLine( int track, int slot ) const;

    // Push `frames` frames of `io` (planar, `stride` apart) through `line`,
    // in place: written first, then read `delay` back (so a delay shorter than
    // the block reads what was just written). Pump thread; no allocation.
    static void runDelayLine( DelayLine &line, float *const *io, idx_t channels,
                              length_t frames );
    // Carry `from`'s history into `to` (the newest frames, as many as fit) and
    // arm the crossfade when the tap moved. Pump thread, at plan adoption.
    // The history `to` can read is `from->history` (QBX-452), never the
    // frames `from` ran since its own adoption.
    // `from` null: the stream ran undelayed before (no line), so tap 0 is the
    // old tap and the new line has no history to read. QBX-493: every keyed,
    // non-positional track has its alignment line (finalize()), so for a
    // track that was live in the plan before, `from` is never null.
    //
    // Returns kCarryGrew when the tap moved later, and kCarryHole when the
    // new tap reaches past the history carried (`validFrom` > 0: the line
    // reads silence there and fades in) - the pump counts both for an
    // alignment line whose track was live before (alignGrows/alignHoles).
    enum : unsigned { kCarryGrew = 1u, kCarryHole = 2u };
    static unsigned carryDelayLine( const DelayLine *from, DelayLine &to,
                                    std::uint32_t fadeFrames );
    // QBX-493: CarryMode::Swap MOVES `from`'s ring into `to` (and `to`'s
    // fresh one into `from`, which then holds nothing: history 0) when both
    // own a ring of the same capacity and width - O(1), no frame copied. It
    // is for the pump's own lines only: a line the join or tail worker owns
    // is never swapped, and a job's line only once the worker has let go
    // (shell inv. 98 item 4 as amended). Anything else falls back to Copy.
    enum class CarryMode { Copy, Swap };
    static unsigned carryDelayLine( DelayLine *from, DelayLine &to,
                                    std::uint32_t fadeFrames, CarryMode mode );
    // Process-wide, for the gates: frames copied by carries (summed over
    // channels), and carries that swapped a ring.
    static std::uint64_t carryCopiedFrames();
    static std::uint64_t carrySwaps();
    // Plans destroyed, process-wide (the gate that the pump frees none).
    static std::uint64_t plansDestroyed();

    // QBX-493: the history every live child's alignment line keeps, in
    // frames - the 4 s pre-roll cap (twPluginSlotProcessor::
    // kMaxPreRollSeconds) at the plan's rate. A growth beyond it still reads
    // silence for the part the line never held.
    std::size_t alignHistoryFrames() const
    {
        return sampleRate > 0 ? (std::size_t)sampleRate *
                                    (std::size_t)audio::twPluginSlotProcessor::kMaxPreRollSeconds
                              : 0u;
    }

private:
    // The pump's working memory; see SCRATCH and A COPY DOES NOT CARRY THE
    // SCRATCH above. Copy-constructing or copy-assigning yields an EMPTY
    // scratch and never reads the source's; moving is member-wise.
    struct Scratch {
        std::vector<float>       arena;
        std::vector<std::size_t> base;   // per track, index of its buffer 0
        // M10: the delay lines. QBX-493: each owns its ring (DelayLine::ring),
        // no shared arena - so the pump can move one ring between plans.
        std::vector<DelayLine>   lines;

        Scratch() = default;
        Scratch( const Scratch & ) {}
        Scratch &operator=( const Scratch & )
        {
            arena.clear();
            base.clear();
            lines.clear();
            return *this;
        }
        Scratch( Scratch && ) = default;
        Scratch &operator=( Scratch && ) = default;
        // QBX-493: counts a plan's working memory going away (a moved-from
        // scratch owns nothing and is not counted) - plansDestroyed().
        ~Scratch();
    };
    mutable Scratch scratch_;
};

namespace twlive {

// THE MASTER-SHAPE PRECONDITION (design D3), as an engine helper over the
// master's own components.
//
// The whole "root(unarmed) + ring" optimization rests on ONE algebraic fact:
//
//     master(unarmed u live) == master(unarmed) + master(live)
//
// which holds sample-for-sample iff the master is a UNITY SUM followed by an
// IDENTITY MAP. That is what `SStdMixer` builds today (design F4) — and the day
// somebody puts an insert, a fader curve or a channel re-map on the master, it
// stops holding and the split becomes an audible bug rather than an
// optimization. So it is CHECKED, here, every time a plan is built, and the
// answer selects between the two modes design D3 names.
//
// It deliberately takes the components rather than walking the graph from the
// root: the app knows which twMixer and which twRewire are "the master", the
// engine does not, and a walk would have to guess.
enum class twMasterMode {
    LinearSplit = 0,   // root(unarmed) + ring in the RT
    Closure,           // the master joins the pump's closure; the RT pops only
};

struct twMasterShape {
    twMasterMode mode   = twMasterMode::LinearSplit;
    const char  *reason = "unity sum, identity map";

    /**
     * TRUE when the reason is the MASTER LANE doing something -- an insert, a
     * fader, a mute, an automation lane -- rather than the mixer's own sum or
     * the rewire's map.
     *
     * The distinction is not cosmetic and it is why this flag exists rather
     * than a caller matching on `reason`. Proposal 45 M3 wires Closure by
     * giving the pump's master node the master LANE's inserts and gain
     * envelope, so a lane-caused Closure is renderable. A non-unity mixer INPUT
     * LEVEL is not: the pump sums its `frozenInputs` and `liveChildren` with no
     * per-input level anywhere, so a plan built for that shape would silently
     * drop the level. Those reasons are still REFUSED.
     */
    bool fromMasterLane = false;

    bool linear() const { return mode == twMasterMode::LinearSplit; }
};

/**
 * What the MASTER LANE'S chain is doing, as three plain facts.
 *
 * PROPOSAL 45 M2 / D4a. `checkMasterShape` reads two components' widths, the
 * mixer's input levels and the rewire's channel map -- and after M2 wired the
 * master lane's `twPluginChain` and `twGainStage` BETWEEN those two, none of
 * that sees them. A user who drops a limiter on the master would get
 * `LinearSplit`: monitoring stays ON, the RT adds the frozen root page (now
 * processed by the limiter) to a live ring that BYPASSED the master chain
 * entirely, and the two halves no longer belong to the same signal. With no
 * log line, because nothing detected anything.
 *
 * PASSED AS VALUES, NOT AS COMPONENTS, and that is the module DAG again:
 * `tw/playback` may not include `tw/plugins`, so it cannot be handed a
 * `twPluginChain`. The app reads the lane -- which it can, having the model --
 * and hands over what the algebra actually needs.
 */
struct twMasterChainState {
    /** Inserts on the master lane. Any at all breaks the split: an insert is
     * a function of the whole sum, and `master(a u b) == master(a) + master(b)`
     * holds only for a linear one. Bypassed slots are NOT excluded -- a bypass
     * is a runtime state the plan would have to re-read on every change. */
    int    insertCount = 0;
    /** The master fader, dB. Non-zero is a scale, and a scale grows curves. */
    double gainDb      = 0.0;
    /** The master's audio mute (`self:Muted`), not the structural one. */
    bool   muted       = false;
    /** An automation lane on the master's own volume or mute. A CONSTANT scale
     * would at least be a fixed factor; an automated one is not even that, so
     * this is checked separately rather than folded into gainDb. */
    bool   automated   = false;
    /** The master lane's pan (proposal 49 D6, trap T6). A constant pan is a
     * per-channel LINEAR scale, so the split algebra would technically hold --
     * and the check stays strict for the reason gainDb gives: a scale is a
     * fader, faders grow curves. Without this the split sums an UNPANNED live
     * ring onto a PANNED root page. */
    double pan         = 0.0;
    /** A `self:Pan` lane on the master (proposal 49 D3/D6). Separate from
     * `automated` so the refusal can name WHICH control did it, exactly as the
     * four older reasons do. */
    bool   panAutomated = false;

    bool unity() const
    { return insertCount == 0 && !muted && !automated
             && gainDb > -1e-9 && gainDb < 1e-9 && pan == 0.0
             && !panAutomated; }
};

// `width` is the project's channel count. A null component, a non-unity input
// level, a non-identity channel map, a width disagreement -- or a master lane
// doing anything at all (D4a) -- all mean Closure.
//
// `chain` is REQUIRED and has no default ON PURPOSE. A defaulted "no chain"
// argument is exactly how a future caller would silently get the pre-M2 answer
// and leave monitoring on over a signal that no longer matches.
twMasterShape checkMasterShape( const twMixer *mixer, const twRewire *root,
                                idx_t width, const twMasterChainState &chain );

// --- PROPOSAL 60 M10 (QBX-414, D12, trap T4): WHICH PAGES A D CHANGE WAITS FOR.
// Two decisions, as pure functions so a unit test can hold the engine's flip
// and the ring's gate against each other (playback_test "proposal 60 M10").
//
// backingFlipEpoch: the epoch the ENGINE's running flip to path(root) - D
// waits for (AudioEngine::setReadAhead's flipEpoch). `before`/`after` are the
// root's content epoch around the path publication that preceded it,
// `alignEpoch` the plan's ring gate (an arm or disarm re-wired the master) or
// 0, `served` the epoch of the page the RT is serving. A change of D ALONE
// moves no page: 0, no hold, the next pull flips -- holding the CURRENT epoch
// would refuse the page the old offset is playing. Pages are OLD only when the
// walk re-aligned the root (its epoch moved) or the wiring changed after the
// page in hand.
std::uint64_t backingFlipEpoch( std::uint64_t before, std::uint64_t after,
                                std::uint64_t alignEpoch, std::uint64_t served );

// ringGateEpoch: the epoch the plan's ring entries gate on (twLiveRingEntry::
// flipEpoch) once D has reached the RT. A plan that gates at all gates on the
// root's epoch AFTER the path publication when that is newer: the engine
// HOLDS pages older than its flip epoch at the old offset, so a ring that
// opened on the wiring's (older) epoch would sum entries built for the new D
// onto a root read at the old offset (T4). 0 stays 0 (no gate).
std::uint64_t ringGateEpoch( std::uint64_t planFlipEpoch, std::uint64_t rootEpochAfter );

}  // namespace twlive

#endif  // _TW_LIVE_PLAN_H_
