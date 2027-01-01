#ifndef _TW_LIVE_RING_H_
#define _TW_LIVE_RING_H_

#include "tw/core/twtypes.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

// THE LIVE MIX RING and THE RT SUM (proposal 21 L1a, design D1/D2/D3).
//
// The pump produces one entry per device block; the RT callback consumes it and
// ADDS it to the frozen root page it was going to play anyway:
//
//     out = (frozen == PLAYING ? root : 0) + (live == ON ? ring : 0)
//
// which is sample-for-sample equal to rendering everything together ONLY
// because the master is a unity sum with an identity map — the precondition
// twlive::checkMasterShape() checks and the plan carries as `masterLinear`.
// Where it does not hold, the master joins the closure, the pump renders it,
// and the RT POPS THE RING ONLY (design D3's general rule). Both modes read the
// same entries through the same function below; they differ in whether the
// caller passes a root page at all.
//
// WHY THE ENTRIES ARE POSITION-STAMPED, AND WHY THEY ARE A STREAM.
//
// The pump and the callback are two free-running threads with two different
// clocks. An unstamped queue would happily hand the callback a block rendered
// for a position the playhead has since left (a seek, a loop wrap, or simply
// the pump running ahead), and the mix would be audibly wrong in a way no
// counter could see.
//
// But the stamp must be read as a RANGE, never as an equality. The RT's block
// is VARIABLE on a real device -- WASAPI asks the callback for
// `bufferFrames - padding` frames, so its grid is irregular by construction
// (design F6) -- while the pump produces fixed-size blocks. An RT that summed
// an entry only when `entry.startPos == theFrameBeingDelivered` would align
// with the pump exactly never on real hardware: every entry a mismatch, the
// live lane permanently silent, and a counter saying so in a log nobody reads.
//
// So the ring is consumed as a STREAM OF FRAMES with a read cursor into the
// head entry (twLiveMixRing::Reader). For a wanted range [P, P+n):
//
//   * entries lying wholly BEHIND P are dropped and counted (`dropped`) -- the
//     RT has moved past them, which is what a seek forward or a late callback
//     looks like;
//   * an entry starting AFTER the current want position is the FUTURE and is
//     KEPT: the RT emits silence for the gap and counts `notYet`. Popping it
//     would throw away audio the very next callback needs;
//   * an overlap is summed from the entry's own offset, the cursor advances,
//     and the entry is popped only when it is exhausted -- so one 2048-frame
//     callback consumes two 1024-frame entries and a 33-frame one consumes a
//     sliver of one.
//
// The epoch gate below is evaluated PER ENTRY (a partially consumed entry
// keeps the verdict its epochs give it), and the crossfade state carries
// across entries and across callbacks.
//
// AND THE RUN ID, which is what makes "keep the future" safe. A REPOSITION
// abandons a timeline: everything queued describes a future that no longer
// exists, and it is arbitrarily far from where the RT now is, so the consumer's
// keep-the-future rule would hold it forever -- the ring fills, the producer
// can never write the NEW position, and the live lane stops dead. (Measured:
// exactly that, on a seek back and on the STOPPED -> PLAYING transport switch.)
// So the producer stamps a monotone run id, bumps it at every reposition, and
// publishes it; the consumer DROPS any entry that is not of the current run.
// The ring unblocks within one callback, and the drop is counted rather than
// silent.
//
// WHY THEY ARE EPOCH-TAGGED. Arming a track re-wires the mixer, so the root
// page STILL CONTAINS that track's audio until the re-summed page lands (design
// F4). Summing the ring onto such a page would double the track for as long as
// the re-freeze takes. So an entry carries `flipEpoch` — the ROOT REWIRE's
// contentEpochNow() read right after the exclusion wiring's bump — and the RT
// sums only once the page it is serving is at least that new. Disarm is the
// mirror: `flipEpochPrime` is the root epoch after the re-wiring back, and the
// RT KEEPS summing while the served page is older than it (that page still
// LACKS the track) and stops the moment the re-summed page arrives. A 2-3 ms
// crossfade smooths both flips: the ring fades IN on the first entry summed
// after a refusal, and fades OUT over the first entry the disarm gate refuses
// -- keyed to the VERDICT, never to the entry merely carrying a disarm epoch
// (QBX-437: fading out on the first tail entry silenced the departing track
// at once, and for as long as the re-summed page took to land).
//
// THE DISARM CUT (QBX-437). Entries the pump queued BEFORE it adopted the
// disarm's tail plan carry the old plan's gate (an arm epoch, or none), and
// they are up to a lead deep: a re-summed root page landing inside that lead
// had them summed onto a page that HAS the track again - the departing track
// doubled for one or two blocks. They cannot be re-stamped (the producer may
// not touch a committed slot), so the disarm hands the CONSUMER the gate
// instead: `setDisarmCut(epoch, beforeGen)` says "every entry of a plan
// generation older than `beforeGen` is a disarm entry gated on `epoch`", and it
// is published BEFORE the un-wire's bump, so no page that new can be served
// before the cut is visible. Each entry carries its plan's generation for this.
//
// THE FLUX LAYER (QBX-438). One entry carries EVERY live member's sum, so a
// gate that may only keep or refuse the entry whole could not keep a member
// that STAYS live while another one flips: on an arm the staying member was
// refused with the arriving one, on a disarm cut with the departing one. So a
// plan whose flip moves only SOME top-level members of a linear master writes
// a second layer beside the sum: the FLUX, the flipping members' share of it
// (the live sum is a unity sum, so the share is exact). The gate's verdict
// then applies to the flux alone - a refusal sums `full - flux`, the steady
// members - and the crossfade fades the flux alone. An entry with no flux
// layer is gated whole, as before. Each entry carries the flux's TAG (the
// flipping members' identity) so a disarm cut gates a flux only when it is
// the departing members' (setDisarmCut's `fluxTag`), and whole otherwise.
//
// THE PAGE HOLD (QBX-438). The flux makes the entries a flip PRODUCES right
// over either root page. The entries queued BEFORE the flip are right only
// over the OLD page - an arm's lack the arriving track, a disarm's hold the
// departing one whole - so the RT must not adopt the re-summed page while it
// still plays them. `setPageHold(epoch, beforeGen)` says "an entry of a plan
// generation older than `beforeGen` is played over root pages older than
// `epoch`": the RT asks pageHoldFor() before it pulls the frozen lane and the
// engine keeps serving the page it holds (AudioEngine::setLiveHoldEpoch). The
// root page's switch thereby lands where the ring's does, at the first entry
// of the flip's plan, and the queued run can be KEPT across an arm (it used to
// be dropped, which starved the RT for a block while the pump pre-rolled).
// A hold lasts at most kPageHoldMaxFrames per record and is then ignored
// (counted): a hold that outlived its entries would freeze the backing.
//
// THE RETAKE (QBX-485, playback inv. 34). A seek or a wrap after a disarm's
// hand-back TAKES THE DEPARTING MEMBERS BACK: they are wired out of the
// frozen sum again, so the root pages from that bump on LACK them once more,
// while the pages in between HOLD them. `setRetake(from, to, fluxTag)` says
// "root pages of epochs [from, to) hold the members of `fluxTag`; the disarm
// gated on `from` lacks them again from `to` on". The gate then refuses a
// tagged entry over a page that holds them and sums it over one that lacks
// them - however many hand-backs and take-backs came before (up to
// kRetakeRecords windows are kept; the newest replaces the oldest). Like the
// cut, it is published BEFORE the bump, so no page that new is served first.
//
// Threading: strict SPSC. ONE producer (the pump) calls beginWrite()/commit();
// ONE consumer (the RT callback) drives a Reader. reset() is a control-plane
// call, legal only while neither side runs. No lock, no allocation on either
// path; the storage is allocated once by reset(). The Reader's cursor is
// CONSUMER-PRIVATE state and must live across callbacks -- twSpeaker holds one
// as a member for exactly that reason.

// The ring depth openLive() uses and twLivePlan::requiredRingDepth() compares
// against. Four covers the default two-block lead (2 inside the lead, 1 being
// consumed, 1 being written); deeper buys latency, not safety.
inline constexpr std::uint32_t twLiveMixRingDefaultDepth = 4;

// One block the pump produced, as the RT sees it.
struct twLiveRingEntry {
    std::int64_t  startPos       = -1;   // PROJECT frame of the block's frame 0
    std::uint64_t runId          = 0;    // which contiguous run produced it
    std::uint64_t flipEpoch      = 0;    // arm side; 0 == no arm gate
    std::uint64_t flipEpochPrime = 0;    // disarm side; 0 == not disarming
    std::uint64_t planGen        = 0;    // the producing plan's generation (QBX-437)
    std::uint64_t fluxTag        = 0;    // the flux's members (QBX-438); 0 == none
    // QBX-485: the flux's tag when the flux IS the whole entry (it was the
    // plan's output, so there is no layer); the retake windows gate it whole.
    std::uint64_t wholeTag       = 0;
    std::uint32_t frames         = 0;
    std::uint32_t channels       = 0;
    bool          playing        = false;  // false == stopped-and-monitoring
    const float  *data           = nullptr;  // planar, `channels * stride`
    // QBX-438: the FLUX layer, the flipping members' share of `data`, laid out
    // like it; null == no flux, the gate applies to the whole entry.
    const float  *flux           = nullptr;
    std::size_t   stride         = 0;        // floats between channels

    const float *channel( std::size_t c ) const
    {
        if( !data || channels == 0 ) return nullptr;
        if( c >= channels ) c = channels - 1;   // "mono plays on every channel"
        return data + c * stride;
    }
    const float *fluxChannel( std::size_t c ) const
    {
        if( !flux || channels == 0 ) return nullptr;
        if( c >= channels ) c = channels - 1;
        return flux + c * stride;
    }
};

// Why a block was or was not summed. Returned by twlive::mixRing so the caller
// owns the counters (the pure function stays pure and unit-testable).
enum class twLiveMixOutcome {
    Summed = 0,
    NoEntry,             // the ring was empty this block
    PositionMismatch,    // the entry describes another frame (one-entry primitive)
    EpochNotYetFlipped,  // arm side: the root page still contains the track
    EpochResummed,       // disarm side: the root page has the track back
};

// What one mixStream() call did. Per CALL, not cumulative -- the ring keeps the
// cumulative numbers, and separating them is what lets a test assert "this
// block dropped exactly one entry" instead of a running total.
struct twLiveStreamStats {
    std::uint32_t dropped      = 0;  // entries wholly behind the wanted range
    std::uint32_t notYet       = 0;  // gaps where the head entry is still future
    std::uint32_t gated        = 0;  // entries the epoch gate refused
    std::uint32_t summed       = 0;  // entries (or parts of them) summed
    std::uint32_t starved      = 0;  // the ring ran empty inside the range
    std::uint32_t seekHeld     = 0;  // QBX-538: pulls that held an armed seek run
    std::uint32_t split        = 0;  // QBX-438: refused spans whose STEADY layer was summed
    // QBX-455: whole (non-split) spans that began on a fade the FLUX layer
    // left unfinished or fading out (see twLiveMixState::fluxScope).
    std::uint32_t fluxHandoffs = 0;
    std::uint32_t framesSummed = 0;
    std::uint32_t framesSilent = 0;  // gap + starvation frames
    // APPENDED (QBX-530): the starvation frames alone (the ring ran empty).
    std::uint32_t framesStarved = 0;
    // QBX-522: the block frame at which a ring span was first summed (a
    // whole entry, or a split entry's span); kNone when nothing was.
    static constexpr std::uint32_t kNone = 0xFFFFFFFFu;
    std::uint32_t firstSummedAt = kNone;
};

// The crossfade the RT carries ACROSS callbacks. Kept by the caller rather than
// inside the pure function so the function has no state at all.
struct twLiveMixState {
    std::uint32_t fadeFrames = 0;   // ramp length (2-3 ms at the device rate)
    std::uint32_t fadeDone   = 0;   // frames of the ramp already applied
    bool          fadingOut  = false;
    // QBX-455: the fade above is the FLUX layer's (the last span summed was a
    // split one, QBX-438), not the whole entry's. In a split span the steady
    // members are at unity whatever the flux does, so a whole entry that
    // follows starts at unity - never on the flux's fade, which faded the
    // staying members in from 0 at another member's disarm.
    bool          fluxScope  = false;

    // Restart the fade-in of whatever the next span brings in (the arm seam,
    // QBX-444): the whole entry, or a split entry's flux.
    void restartFadeIn() { fadingOut = false; fadeDone = 0; fluxScope = false; }
};

// THE CONSUMER'S CURSOR. Consumer-private state, deliberately NOT inside the
// ring: the ring is the shared SPSC object and this is one reader's place in
// it. It must live across callbacks, so twSpeaker holds one as a member.
struct twLiveMixReader {
    std::uint32_t cursor = 0;   // frames already consumed from the HEAD entry
    void rewind() { cursor = 0; }
    // QBX-438: how many frames each page-hold record has held the frozen lane
    // (keyed by the record's serial), so a hold that outlives its entries is
    // dropped after twLiveMixRing::kPageHoldMaxFrames. Consumer-private.
    std::uint64_t holdSerial[4] = { 0, 0, 0, 0 };
    std::uint64_t holdFrames[4] = { 0, 0, 0, 0 };
};

// What the RT knows about the frozen lane this block.
struct twLiveMixGate {
    std::int64_t  wantPos   = 0;      // the PROJECT frame being delivered
    std::uint64_t rootEpoch = 0;      // contentEpoch of the root page served
    bool          haveRoot  = false;  // false while STOPPED: out = ring alone
    // QBX-448: the ENGINE's position is the authority for this block although
    // no root page was served - a full frozen miss while the frozen lane plays
    // under a Closure (the miss advances the clock there). The stream is read
    // BY POSITION from `wantPos` (what is wholly behind it is dropped, never
    // played late) while the epoch gate, which needs a root page, stays off as
    // it does without one. Implied by `haveRoot`; false outside a Closure,
    // where a full miss keeps the in-order read (CONTRACT inv. 27).
    bool          enginePos = false;
    // THE DISARM CUT (QBX-437, see the header): an entry with no disarm epoch
    // of its own whose planGen is below `cutBeforeGen` is gated as a disarm
    // entry on `cutEpoch`. 0 == no cut. mixStream() fills both from the ring.
    std::uint64_t cutEpoch     = 0;
    std::uint64_t cutBeforeGen = 0;
    // QBX-438: the departing members' flux tag. A cut entry whose flux has
    // this tag is gated on its flux alone; any other cut entry whole.
    std::uint64_t cutFluxTag   = 0;
    // QBX-485: THE RETAKE windows (see the header), filled by mixStream()
    // from the ring when the caller set none: pages of [retakeFrom,
    // retakeTo) hold the members of retakeTag, and the disarm gated on
    // retakeFrom lacks them again from retakeTo on.
    int           retakeN = 0;
    std::uint64_t retakeFrom[4] = { 0, 0, 0, 0 };
    std::uint64_t retakeTo[4]   = { 0, 0, 0, 0 };
    std::uint64_t retakeTag[4]  = { 0, 0, 0, 0 };
};

class twLiveMixRing;

namespace twlive {

// THE RT SUM, as a pure function — extracted for exactly the reason
// twmonitor::pullChannels/interleave are: the gate is the part of this design
// most able to be got subtly wrong, and it must be assertable without a device,
// a pump, or a graph.
//
// Adds `entry` into the `outChannels` PLANAR buffers (which already hold the
// frozen lane's audio, or silence) for `frames` frames, applying the crossfade
// in `st`. Returns why it did or did not.
//
// It never reads more than `entry.frames` and never writes more than `frames`;
// a channel the entry does not have is served by its last one (the §4.4 read
// clamp), so a mono live lane is heard on every destination channel.
twLiveMixOutcome mixRing( float *const *out, std::size_t outChannels,
                          std::size_t frames, const twLiveRingEntry &entry,
                          const twLiveMixGate &gate, twLiveMixState &st );

// Whether the EPOCHS alone would let this entry be summed (design D2's flip).
// Split out so the decision can be asserted with no buffers at all, and so the
// stream consumer can ask it per entry without a position claim.
twLiveMixOutcome gateEpoch( const twLiveRingEntry &entry, const twLiveMixGate &gate );

// QBX-485: does a root page of `epoch` hold the departing members an entry
// gated on the disarm epoch `prime` (0: none) and tagged `tag` stands for?
// The disarm alone: `epoch >= prime`; with the retake windows of `gate`
// (see the header), a window holds them and a retaken disarm lacks them again
// from its window's end. `tag` 0 ignores the windows' tags.
bool departingHeld( std::uint64_t epoch, std::uint64_t prime, std::uint64_t tag,
                    const twLiveMixGate &gate );

// gateEpoch() plus the one-entry primitive's EXACT position claim. Used by
// mixRing(); the stream consumer does not, because the RT's block grid and the
// pump's are different grids by construction (see the header note).
twLiveMixOutcome gateEntry( const twLiveRingEntry &entry, const twLiveMixGate &gate );

// THE RT CONSUMER (proposal 21 L1a review fix 1). Sums the ring's stream over
// [wantPos, wantPos + frames) into `out`, which already holds the frozen lane's
// audio (or silence). Frames the stream does not cover are LEFT ALONE, so the
// caller's zeroing is what makes a gap silence.
//
// It is tolerant of `frames` differing from the ring's framesPerEntry IN BOTH
// DIRECTIONS: a callback smaller than one entry consumes a sliver and leaves
// the cursor mid-entry; a callback larger than one entry consumes several.
//
// Pure in everything except the two pieces of state it is explicitly handed:
// the reader's cursor and the crossfade. That is what keeps it testable
// against a synthetic ring with no device, no pump and no graph.
void mixStream( float *const *out, std::size_t outChannels, std::size_t frames,
                std::int64_t wantPos, const twLiveMixGate &gate,
                twLiveMixRing &ring, twLiveMixReader &reader,
                twLiveMixState &st, twLiveStreamStats &stats );

// QBX-481 (playback inv. 32): mixStream() over a pull that served pages of
// MORE THAN ONE EPOCH - it crossed a page boundary - gated SPAN BY SPAN, each
// span with the epoch of the page under it (AudioEngine::servedSpans()). One
// verdict from the last page summed the ring over both: the re-summed page
// that brings a departing track back can end at the boundary while the next
// is still the stale fallback that lacks it, and the track doubled up to the
// boundary. The spans cover [0, frames) in order; the last one is extended
// to `frames`. A span boundary that crosses the disarm cut's epoch is HARD on
// the page side (a page carries no predecessor to fade from), so the ring
// goes with it at once: in at unity where the page drops the track, out where
// it brings it back - its own ramp there was a dip to 0, or a doubling.
// `scratch` holds outChannels pointers (no allocation on the RT). Returns
// those hard edges; `stats` is the sum over the spans.
struct twLiveServedSpan { std::uint32_t frames = 0; std::uint64_t epoch = 0; };
std::uint32_t mixStreamSpans( float *const *out, float **scratch, std::size_t outChannels,
                              std::size_t frames, std::int64_t wantPos,
                              const twLiveMixGate &gate,
                              const twLiveServedSpan *spans, int nSpans,
                              twLiveMixRing &ring, twLiveMixReader &reader,
                              twLiveMixState &st, twLiveStreamStats &stats );

// THE PAGE HOLD (QBX-438, see the header): the root epoch the frozen lane must
// stay BELOW while the RT plays [from, to), or 0 for no hold. Asked by the RT
// before it pulls the root. Counts `frames` against every record it applies
// (reader-private), and ignores a record past kPageHoldMaxFrames.
std::uint64_t pageHoldFor( twLiveMixRing &ring, twLiveMixReader &reader,
                           std::int64_t from, std::int64_t to );

// THE ARM SEAM (QBX-444): the arm epoch the RT plays over [from, to) - the
// newest `flipEpoch` of a current-run entry overlapping the range - or 0. Asked by the RT before it pulls the root and
// handed to AudioEngine::setLiveSeam(), so the page that drops the arriving
// track is crossfaded against the ring's fade-in rather than cut hard.
std::uint64_t armSeamFor( const twLiveMixRing &ring, std::int64_t from, std::int64_t to );

}  // namespace twlive

class twLiveMixRing {
public:
    // 3-4 deep (design D1). Deeper buys latency, not safety.
    static constexpr std::uint32_t kDefaultDepth = twLiveMixRingDefaultDepth;

    // Control plane. Allocates once; every later call on either side is
    // allocation-free.
    void reset( std::uint32_t channels, std::uint32_t framesPerEntry,
                std::uint32_t depth = kDefaultDepth );

    std::uint32_t channels()       const { return channels_; }
    std::uint32_t framesPerEntry() const { return frames_; }
    std::uint32_t depth()          const { return depth_; }
    bool          configured()     const { return depth_ > 0; }

    // --- producer (the pump) ------------------------------------------------

    // The planar block to write into (`channels * framesPerEntry` floats,
    // channel c at `+ c * framesPerEntry`), or null when the ring is full —
    // which means the RT is not draining, and the pump must DROP rather than
    // block or grow.
    float *beginWrite();
    // QBX-438: the FLUX block of the slot beginWrite() last handed out, laid
    // out like it. Written only for an entry committed with a flux tag.
    float *fluxWrite();

    // Publish what beginWrite() handed out. `frames` may be shorter than
    // framesPerEntry (a short last block); the rest is not read. The entry is
    // stamped with the CURRENT RUN (see setRun).
    void commit( std::int64_t startPos, std::uint32_t frames,
                 std::uint64_t flipEpoch, std::uint64_t flipEpochPrime,
                 bool playing, std::uint64_t planGen = 0,
                 std::uint64_t fluxTag = 0, std::uint64_t wholeTag = 0 );

    // THE DISARM CUT (QBX-437, see the header). Control plane, any thread;
    // the consumer reads it per entry. A later cut replaces an earlier one:
    // by then every entry the earlier one covered has long been consumed.
    void setDisarmCut( std::uint64_t epoch, std::uint64_t beforeGen,
                       std::uint64_t fluxTag = 0 )
    {
        cutEpoch_.store( 0, std::memory_order_seq_cst );   // no torn cut is read
        cutBeforeGen_.store( beforeGen, std::memory_order_seq_cst );
        cutFluxTag_.store( fluxTag, std::memory_order_seq_cst );
        cutEpoch_.store( epoch, std::memory_order_seq_cst );
    }
    std::uint64_t disarmCutFluxTag() const
    { return cutFluxTag_.load( std::memory_order_seq_cst ); }

    // THE PAGE HOLD (QBX-438, see the header). Control plane, main thread; the
    // consumer reads it every callback through twlive::pageHoldFor(). Up to
    // kPageHoldRecords holds are kept (a later flip before an earlier one's
    // entries are played); the newest replaces the oldest. clearPageHolds()
    // drops them all (a flip that published nothing after all).
    static constexpr int           kPageHoldRecords   = 4;
    static constexpr std::uint64_t kPageHoldMaxFrames = 32768;
    void setPageHold( std::uint64_t epoch, std::uint64_t beforeGen );
    void clearPageHolds();
    // Consumer side: record i, or false when empty / being rewritten.
    bool pageHoldRecord( int i, std::uint64_t &serial, std::uint64_t &epoch,
                         std::uint64_t &beforeGen ) const;
    // The i-th readable entry (0 == the head), or false. Consumer side.
    bool peekAt( std::uint32_t i, twLiveRingEntry &out ) const;
    std::uint64_t disarmCutEpoch() const
    { return cutEpoch_.load( std::memory_order_seq_cst ); }

    // THE RETAKE (QBX-485, see the header). Control plane, main thread; the
    // consumer reads the records every callback (twlive::mixStream()).
    // clearRetakes() at the end of the hand-back the windows belong to.
    static constexpr int kRetakeRecords = 4;
    void setRetake( std::uint64_t from, std::uint64_t to, std::uint64_t fluxTag );
    void clearRetakes();
    // Consumer side: record i, or false when empty / being rewritten.
    bool retakeRecord( int i, std::uint64_t &serial, std::uint64_t &from, std::uint64_t &to,
                       std::uint64_t &fluxTag ) const;
    // The newest window (0, 0 when none), for the engine's retake seam.
    void newestRetake( std::uint64_t &from, std::uint64_t &to ) const;
    // Fills gate.retake* from the records (consumer side).
    void loadRetakes( twLiveMixGate &gate ) const;
    std::uint64_t disarmCutBeforeGen() const
    { return cutBeforeGen_.load( std::memory_order_seq_cst ); }

    // THE NEWEST ROOT EPOCH THE RT HAS SERVED a ring sum against (QBX-437).
    // The disarm tail ends on this evidence - the re-summed page is being
    // played - rather than after a fixed time that a slow re-freeze outlasts.
    // Monotone: an older page served later (a stale fallback) does not lower it.
    std::uint64_t servedRootEpoch() const
    { return servedRoot_.load( std::memory_order_acquire ); }
    void noteServedRoot( std::uint64_t epoch );

    // Producer control plane, called at every REPOSITION and before any commit
    // of the new run. Entries of an older run are dropped by the consumer on
    // its next call, which is what stops an abandoned timeline from filling the
    // ring and starving the producer forever.
    void setRun( std::uint64_t runId )
    { std::uint64_t first = 0; (void)setRunCounting( runId, first ); }
    std::uint64_t currentRun() const
    { return run_.load( std::memory_order_acquire ); }

    // QBX-530: setRun(), and HOW MUCH OF WHAT IS QUEUED THE RT WILL NEVER PLAY:
    // the frames of the entries committed (since the last count) that the
    // consumer has not CLAIMED - claimHead(), which it calls before it plays an
    // entry or drops one it has moved past. The run and the claim count are
    // one atomic word, so an entry is either claimed under the old run (and
    // played) or refused under the new one (and counted here); never both,
    // never neither. `firstUnplayed` is the write index (writeIndex()) of the
    // first entry counted. Producer thread.
    std::uint64_t setRunCounting( std::uint64_t runId, std::uint64_t &firstUnplayed );
    // The write index of the entry the next commit() publishes (producer).
    std::uint64_t writeIndex() const { return head_.load( std::memory_order_relaxed ); }
    // Consumer: claim the head entry (run `entryRun`) for playing, or for a
    // drop the RT has moved past. False when its run is no longer current
    // (an abandoned entry: drop it, it was counted).
    bool claimHead( std::uint64_t entryRun );

    // --- QBX-538 (plan 61 §3.7): THE SEEK RUN -------------------------------
    // Producer: start run `runId` for the seek numbered `ticket` WITHOUT
    // moving the consumer's current run: entries committed from here carry
    // `runId` (and the depth counts only them), while the old run's queue
    // goes on playing until the RT adopts the seek. A seek run already armed
    // is replaced (its entries are then abandoned); one already adopted is
    // settled first. setRunCounting() disarms it the same way.
    void beginSeekRun( std::uint64_t runId, std::uint64_t ticket );
    // Consumer (the RT, after the callback that made the jump numbered
    // `ticket`): the armed seek run of that ticket becomes the current run
    // (the claim word moves with it). `clockSeq` is the clock publication
    // from which the clock describes the new timeline. Records the ticket
    // whether or not a run was armed for it.
    void adoptSeek( std::uint64_t ticket, std::uint64_t clockSeq );
    // Consumer: the armed, not yet adopted seek run (0 = none). Its entries
    // are HELD (silence, kept) if the RT reaches them first.
    std::uint64_t armedSeekRun() const;
    // Producer: the armed seek run was adopted; `clockSeq` as adoptSeek()
    // was given it. settleSeekRun() then counts the old run's frames the RT
    // never claimed (QBX-530's count; returns them) and clears the state.
    bool seekAdopted( std::uint64_t &clockSeq ) const;
    std::uint64_t settleSeekRun();
    bool seekArmed() const;   // producer: armed or adopted, not yet settled
    // The newest ticket the consumer has adopted (0 = none).
    std::uint64_t lastAdoptedTicket() const
    { return lastAdoptedTicket_.load( std::memory_order_acquire ); }
    // Frames the RT starved (the ring ran empty), cumulative (QBX-530).
    std::uint64_t starvedFrames() const
    { return starvedFrames_.load( std::memory_order_acquire ); }
    // Physical slots: QBX-530 keeps room for an abandoned run beside a full
    // new one (twice over, for a second restart before the RT has dropped
    // the first), so a restart never waits for the RT to drop a full ring -
    // which starved the RT for a block. depth() still bounds the current run.
    std::uint32_t capacity() const { return cap_; }

    // --- consumer (the RT callback, through twlive::mixStream) -------------

    // The oldest unread entry, or false. The pointer stays valid until pop().
    bool peek( twLiveRingEntry &out ) const;
    void pop();

    // How many entries OF THE CURRENT RUN are readable right now (QBX-530: an
    // abandoned run's entries, which share the ring until the consumer drops
    // them, are not counted). The pacing gate asserts on it (a pump that keeps
    // its lead cannot exceed ceil(lead/block) + 1).
    std::uint32_t pending() const;

    // --- counters (both sides; relaxed) ------------------------------------
    std::uint64_t committed()  const { return committed_.load( std::memory_order_relaxed ); }
    std::uint64_t summed()     const { return summed_.load( std::memory_order_relaxed ); }
    std::uint64_t mismatches() const { return mismatches_.load( std::memory_order_relaxed ); }
    std::uint64_t misses()     const { return misses_.load( std::memory_order_relaxed ); }
    std::uint64_t gated()      const { return gated_.load( std::memory_order_relaxed ); }
    std::uint64_t overruns()   const { return overruns_.load( std::memory_order_relaxed ); }
    // Stream-side (review fix 1).
    std::uint64_t dropped()    const { return dropped_.load( std::memory_order_relaxed ); }
    std::uint64_t notYet()     const { return notYet_.load( std::memory_order_relaxed ); }
    // QBX-438: refused spans whose steady layer was still summed (the flux
    // gated alone), callbacks the RT held the frozen lane for a flip, and page
    // holds dropped at kPageHoldMaxFrames.
    std::uint64_t split()        const { return split_.load( std::memory_order_relaxed ); }
    // QBX-455: whole spans that followed a flux fade left unfinished or
    // fading out (twLiveStreamStats::fluxHandoffs), cumulative.
    std::uint64_t fluxHandoffs() const { return fluxHandoffs_.load( std::memory_order_relaxed ); }
    std::uint64_t holds()        const { return holds_.load( std::memory_order_relaxed ); }
    std::uint64_t holdTimeouts() const { return holdTimeouts_.load( std::memory_order_relaxed ); }
    void noteHold( bool timedOut )
    {
        if( timedOut ) holdTimeouts_.fetch_add( 1, std::memory_order_relaxed );
        else           holds_.fetch_add( 1, std::memory_order_relaxed );
    }
    // FRAMES OF LIVE AUDIO THE RT ACTUALLY HANDED THE DEVICE, cumulative
    // (proposal 21 L5). It is the only wall-clock-free measure of how far a
    // STOPPED live lane has got: while stopped there is no engine clock and no
    // root page, so the ring IS the transport, and a count-in that ends after
    // N bars of PUMP time has to count exactly this. A QTimer would measure the
    // scheduler instead - 15.6 ms of granularity on Windows, against a beat
    // grid the same case asserts to the frame.
    std::uint64_t framesDelivered() const
    { return delivered_.load( std::memory_order_relaxed ); }
    void noteOutcome( twLiveMixOutcome o );
    void noteStream( const twLiveStreamStats &s );
    void resetStats();

private:
    struct Slot {
        std::int64_t  startPos       = -1;
        std::uint64_t runId          = 0;
        std::uint64_t flipEpoch      = 0;
        std::uint64_t flipEpochPrime = 0;
        std::uint64_t planGen        = 0;
        std::uint64_t fluxTag        = 0;
        std::uint64_t wholeTag       = 0;
        std::uint32_t frames         = 0;
        bool          playing        = false;
    };

    std::vector<float> buf_;
    std::vector<float> fluxBuf_;   // QBX-438: one flux block per slot
    std::vector<Slot>  slots_;
    std::uint32_t      channels_ = 0;
    std::uint32_t      frames_   = 0;
    std::uint32_t      depth_    = 0;
    std::uint32_t      cap_      = 0;   // QBX-530: physical slots (kCapacityFactor * depth_)
public:
    static constexpr std::uint32_t kCapacityFactor = 3;
private:

    std::atomic<std::uint64_t> run_{ 0 };    // producer's current run
    // QBX-538: the run commit() stamps (run_, or an armed seek run) - producer
    // only - and the seek run's state: 0 none, 1 armed, 2 being adopted (the
    // consumer), 3 adopted (the producer settles it).
    std::uint64_t              stampRun_ = 0;
    std::atomic<int>           seekState_{ 0 };
    std::atomic<std::uint64_t> seekRun_{ 0 };
    std::atomic<std::uint64_t> seekTicket_{ 0 };
    std::uint64_t              seekStartIdx_ = 0;             // producer
    std::atomic<std::uint64_t> seekClaimedAtAdopt_{ 0 };
    std::atomic<std::uint64_t> seekClockSeq_{ 0 };
    std::atomic<std::uint64_t> lastAdoptedTicket_{ 0 };
    void disarmSeekRun_();
    std::atomic<std::uint64_t> head_{ 0 };   // entries written (producer)
    std::atomic<std::uint64_t> tail_{ 0 };   // entries read (consumer)
    // QBX-530: (run & 0xffffffff) << 32 | (claimed entries & 0xffffffff).
    std::atomic<std::uint64_t> claim_{ 0 };
    // QBX-530: the write index at the last setRun() (the first entry of the
    // current run), read by pending(); and where the last count ended.
    std::atomic<std::uint64_t> runStart_{ 0 };
    std::uint64_t              counted_ = 0;   // producer only
    std::atomic<std::uint64_t> starvedFrames_{ 0 };

    std::atomic<std::uint64_t> cutEpoch_{ 0 };      // QBX-437, see setDisarmCut
    std::atomic<std::uint64_t> cutBeforeGen_{ 0 };
    std::atomic<std::uint64_t> cutFluxTag_{ 0 };    // QBX-438
    std::atomic<std::uint64_t> servedRoot_{ 0 };    // QBX-437, see servedRootEpoch
    // QBX-438: the page holds. A record is (serial, epoch, beforeGen); serial
    // 0 == empty. Written seqlock-style: serial to 0, the fields, then the new
    // serial, so the consumer never reads a torn record as a valid one.
    struct HoldRecord {
        std::atomic<std::uint64_t> serial{ 0 };
        std::atomic<std::uint64_t> epoch{ 0 };
        std::atomic<std::uint64_t> beforeGen{ 0 };
    };
    HoldRecord                 holds_r_[kPageHoldRecords];
    std::uint64_t              holdSerialNext_ = 0;   // main thread only
    // QBX-485: the retake windows, written seqlock-style like the holds.
    struct RetakeRecord {
        std::atomic<std::uint64_t> serial{ 0 };
        std::atomic<std::uint64_t> from{ 0 };
        std::atomic<std::uint64_t> to{ 0 };
        std::atomic<std::uint64_t> tag{ 0 };
    };
    RetakeRecord               retakes_r_[kRetakeRecords];
    std::uint64_t              retakeSerialNext_ = 0;   // main thread only

    std::atomic<std::uint64_t> committed_{ 0 };
    std::atomic<std::uint64_t> summed_{ 0 };
    std::atomic<std::uint64_t> mismatches_{ 0 };
    std::atomic<std::uint64_t> misses_{ 0 };
    std::atomic<std::uint64_t> gated_{ 0 };
    std::atomic<std::uint64_t> overruns_{ 0 };
    std::atomic<std::uint64_t> dropped_{ 0 };
    std::atomic<std::uint64_t> notYet_{ 0 };
    std::atomic<std::uint64_t> delivered_{ 0 };
    std::atomic<std::uint64_t> split_{ 0 };
    std::atomic<std::uint64_t> fluxHandoffs_{ 0 };   // QBX-455
    std::atomic<std::uint64_t> holds_{ 0 };
    std::atomic<std::uint64_t> holdTimeouts_{ 0 };
};

#endif  // _TW_LIVE_RING_H_
