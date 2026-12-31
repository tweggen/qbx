#ifndef _TWPLUGINSLOTPROC_H_
#define _TWPLUGINSLOTPROC_H_

#include "tw/core/twtypes.h"
#include "tw/events/twautomationcurve.h"
#include "tw/events/tweventsource.h"
#include "tw/events/twtempomap.h"
#include "tw/plugins/twplugin.h"
#include "tw/pages/tw_output_page.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

class tw303aEnvironment;

namespace audio {

class twPluginInsert;

// Where one plugin slot stands (proposal 08 M3/M4).
//
// M3 only ever produces Active and Unsupported. Missing is declared HERE, with
// the other two, so that M4 (serialization + the missing-plugin placeholder)
// adds behaviour and persistence to an existing type instead of introducing a
// second, competing one.
enum class twPluginSlotState {
    Active = 0,     // a real plugin instance is processing
    Missing,        // the descriptor did not resolve; createNullPlugin() stands in
    Unsupported     // resolved, but its channel layout has no defined mapping
};

// How the slot maps the track's N CHANNELS onto the plugin's own channel count.
// This is the channel-mismatch table of proposal 08 §Layer 3, PRESERVED
// SEMANTICALLY by proposal 36 B4 and re-derived from PAGE WIDTH instead of bus
// count — the number moved, what a user hears did not.
//
// The GENERATOR rows (proposal 37 P3b, design 4.3) were added when a 0-input
// plugin stopped being Unsupported. They are the same table asked of a plugin
// that has no audio input at all, and they all share one extra rule: the
// slot's audio input is NOT consumed by the plugin, so the host SUMS it onto
// the generator's output ("pass-through sum", D3) and an audio clip on an
// instrument track stays audible. `x + 0.0f == x`, so an instrument with no
// notes leaves the render byte-identical to the no-instrument one.
enum class twPluginSlotMode {
    Transparent,    // no plugin, or Unsupported: input copied to output per channel
    Direct,         // nIn == nOut == nChannels: one instance, all channels coherently
    DualMono,       // a 1->1 plugin on N channels: N independent instances
    MonoFold,       // a 2->2 plugin on ONE channel: feed both inputs, average outputs

    DirectGen,      // 0 -> C on a C-channel page: one generator, channel for channel
    MonoSpread,     // 0 -> 1 on a C>1 page: the mono voice on every channel
    GenFold,        // 0 -> 2 on a ONE-channel page: average the pair down
    WideGen         // 0 -> M with M > C: outs 0..C-1 to the page, the surplus
                    // into the slot's own buffer for the aux taps of 5.4 (P9)
};

// How a slot's KEY (proposal 55 D5, M3) of C channels -- the width of the
// page wired into the insert's port 1 -- reaches the plugin's sidechain input
// bus of S channels. Proposal 55 D4's key rows, decided ONCE per wiring
// (setKeyChannels / a rebuild), never per page.
enum class twKeyMapping {
    None,           // not keyed: the slot makes exactly the calls it made before M3
    Copy,           // S == C: channel for channel, no arithmetic
    Mean,           // S == 1, C > 1: the mean of the C key channels
    Duplicate,      // S == 2, C == 1: the one key channel on both inputs
    Refused,        // keyed, but no row (or no sidechain bus): the key is silent
    Unroutable      // keyed, but the slot has no single instance to feed (55 D9)
};
const char *twKeyMappingName( twKeyMapping m );

// THE LIVE TRANSPORT (proposal 21 L1a, design D2).
//
// The pump renders a live-owned slot BLOCK BY BLOCK at a position that depends
// on the transport, and the two things the freeze path can hard-wire — "we are
// playing" and "evaluate the automation where the block is" — stop being true
// the moment the transport is STOPPED and the user is monitoring an input:
//
//   - `playing` is reported to the plugin as `twProcessContext.playing`. The
//     freeze path hard-wires it true (a render IS a moving timeline as far as a
//     plugin's transport is concerned); a stopped live lane is the first caller
//     for which that is a lie.
//   - `feedEnabled` false makes the render skip collecting the SEQUENCED feed
//     (`events_`) and nothing else — the LIVE source is always collected. No
//     reference DAW plays sequenced notes while the transport is stopped; the
//     chase happens on PLAY.
//   - `holdAutomationAt >= 0` freezes every automation lane at that position:
//     the per-chunk build takes its chase there and emits nothing else, so an
//     automated parameter reads the value under the stopped playhead instead of
//     sweeping along the pump's virtual counter.
//
// EVERY FIELD IS INERT UNLESS THE SLOT IS `setLiveOwned(true)` (plugins inv.
// 43). That is what keeps the frozen path — and therefore the golden corpus —
// byte-identical: a processor nobody has handed to a pump never reads this.
struct twLiveTransport {
    bool     playing          = true;
    bool     feedEnabled      = true;
    // < 0 == no hold (evaluate each chunk where it is).
    offset_t holdAutomationAt = -1;
};

// THE LIVE REFILL'S INPUT (QBX-442, plugins inv. 72). A LIVE-OWNED latent
// effect that starts a fresh run while its track goes on being rendered - a
// plugin restart (CLAP request_restart: deactivate + activate + reset), a
// re-prepare, a kept plan reposition that moved its mapping - has an empty
// delay buffer, and would answer silence for its latency. The pump keeps the
// insert's INPUT anyway (the D13 bypass line, proposal 60 M10), so it hands
// render() a view of it: the newest frames() frames the insert was fed,
// ending exactly at the block's start, read back from there. render() reads
// it under the slot's own lock, only when it decides the refill itself, so a
// restart between the pump's decision and the render cannot slip through.
// Pump (and tail worker) thread; no allocation; never retained.
class twLiveInputHistory {
public:
    // How many frames before the block's start are held, for this timeline
    // (0 after a seek: what the line holds belongs to another position).
    virtual length_t frames() const = 0;
    // Copy the `n` frames that begin `back` frames before the block's start
    // (n <= back <= frames()) into `dst`, `channels` planar buffers; a
    // channel the history does not have is written as silence.
    virtual void read( sample_t *const *dst, idx_t channels, length_t back,
                       length_t n ) const = 0;
protected:
    ~twLiveInputHistory() = default;
};

// TEST SEAM (QBX-498, plan 61 M0 and §5): THE RUN OBSERVER AND ITS ROLE TAG.
//
// Every call that ADVANCES a slot's run - render() (and the refusal the
// ownership guard answers instead), chaseLive(), catchUpLive() and
// renderLiveFadeOut() - is reported, while an observer is installed, as one
// twSlotCall: the processor, the method, the position and length it covered,
// and the ROLE of the party that made it. The role is a SCOPED thread-local
// tag (twLiveRoleScope: set on entry to a party's step, restored on exit), not
// a thread id: in a stepped harness the pump and its workers share one thread.
// The live-lane interleaving sweep (playback_test --sweep) judges "one renderer
// per processor" (its oracle P1) from this log. Nothing in the product installs
// an observer; the product pays one relaxed load and a predictable branch per
// call.
enum class twLiveRole : int { None = 0, Pump = 1, Join = 2, Tail = 3, Freeze = 4 };

class twLiveRoleScope {
public:
    explicit twLiveRoleScope( twLiveRole role );
    ~twLiveRoleScope();
    twLiveRoleScope( const twLiveRoleScope & )            = delete;
    twLiveRoleScope &operator=( const twLiveRoleScope & ) = delete;
    static twLiveRole current();
private:
    twLiveRole prev_;
};

class twPluginSlotProcessor;
struct twSlotCall {
    enum Method : int { Render = 0, Refused = 1, Chase = 2, CatchUp = 3, FadeOut = 4,
                        // QBX-499 (plan 61 M1, P5): a blocking take of the
                        // slot's mutex, reported BEFORE the lock (from = len
                        // = 0) - by the four methods the pump calls most by
                        // name, every other one as Lock. Never a run advance:
                        // the sweep's P1 skips them (isLock()).
                        Lock = 5, IsGenerator = 6, ChannelCount = 7, Forget = 8, Transport = 9 };
    static bool isLock( Method m ) { return m >= Lock; }
    const twPluginSlotProcessor *proc   = nullptr;
    Method                       method = Render;
    twLiveRole                   role   = twLiveRole::None;
    offset_t                     from   = 0;
    length_t                     len    = 0;
};
// Called on the calling thread - under the slot's own lock for a run advance,
// just before taking it for a locking method (twSlotCall::isLock()); it must
// not call back into the slot.
using twSlotObserverFn = void ( * )( const twSlotCall &call, void *ctx );

// The stateful core of one plugin slot: it owns the twPlugin instance(s), the
// bypass flag, the prepare() state, the block chunking and the channel-mismatch
// mapping.
//
// WHY IT IS STILL NOT A twComponent, AFTER B4 RETIRED THE REASON IT WAS BORN.
// Until proposal 36 the frozen page was one MONO page per component, so N
// channels were N parallel component instances and a stereo-linked plugin —
// which must see all its channels in ONE process() call — could not be a
// component at all. Hence the split: N per-bus twPluginInsert TAPS around one
// out-of-band processor with its own all-bus page cache. B4 makes the page
// itself N channels wide, so ONE twPluginInsert now expresses the whole slot,
// and the tap fan-out and the all-bus cache are gone.
//
// What is left here is deliberate and is NOT graph machinery: plugin LIFETIME
// and STATE. The instance(s), prepare()/activate() bookkeeping, the mismatch
// mapping, the chunking, the position-continuity reset and the parameter/state
// surface the app writes to all outlive any particular component — proposal 08
// invariant 18's "re-resolution is setFactory(), not a new processor" depends on
// exactly that, because a slot's identity in the graph is its processor and
// swapping it would mean re-wiring every chain from the UI. Folding this into
// twPluginInsert would put a plugin's lifetime inside a component's, which is
// the thing M4 went out of its way to avoid.
//
// Threading: every public method is safe from any non-realtime thread.
// setChannelCount() (and therefore the initial construction path) calls
// twPlugin::prepare(), which for CLAP is activate() — annotated [main-thread] —
// so it must be reached from the UI thread. Nothing here may be called from the
// realtime audio callback; the RT path reads ready pages (twRtThreadGuard).
class twPluginSlotProcessor {
public:
    // The block size the host promises never to exceed. Pages are
    // twOutputPage::FRAME_CAPACITY (65536) frames, which no real plugin accepts
    // in one call, so prepare() declares this and process() never sees more.
    static constexpr length_t kChunkFrames = 4096;

    // Produces a FRESH plugin instance per call. A factory rather than one
    // instance because the dual-mono mapping needs N of them, and the mapping
    // is only known once the channel count is.
    using Factory = std::function<std::unique_ptr<twPlugin>()>;

    twPluginSlotProcessor( tw303aEnvironment &env, Factory factory,
                           const twPluginIoLayout &declaredIo );
    ~twPluginSlotProcessor();

    twPluginSlotProcessor( const twPluginSlotProcessor & )            = delete;
    twPluginSlotProcessor &operator=( const twPluginSlotProcessor & ) = delete;

    // --- configuration (UI thread) -----------------------------------------

    // Declare how many CHANNELS this slot processes — the width of the pages
    // its insert will be handed. Re-derives the channel-mismatch policy,
    // re-instantiates, and prepare()s. Idempotent, and it SHRINKS as readily as
    // it grows: proposal 36 B4 retired the per-bus component instantiation that
    // made a shrink a rewiring problem, so a project going 8 -> 2 is now one
    // call with no components created or destroyed.
    void setChannelCount( idx_t nChannels );
    idx_t channelCount() const;

    // Replace the instantiation factory and re-derive everything (proposal 08
    // M4). This is how a slot whose plugin was MISSING becomes Active after a
    // rescan found it: the insert and the twPluginChain holding it are left
    // completely alone, because they only ever reference this processor. The
    // caller re-applies its stored state chunk afterwards.
    void setFactory( Factory factory );

    // Register the slot's insert. Held WEAKLY: the insert owns the processor,
    // so a strong ref here would be a cycle. It is how bumpParamEpoch() reaches
    // the pages an edit has to stale.
    void attachTap( const std::shared_ptr<twPluginInsert> &tap );

    twPluginSlotMode  mode()  const;
    twPluginSlotState state() const;

    void setBypass( bool bypass );
    bool bypass() const { return bypass_.load( std::memory_order_acquire ); }

    // PROPOSAL 60 D13 (M4, QBX-409): A BYPASSED PLUGIN KEEPS ITS LATENCY. The
    // frames the bypass copy is delayed by: the cached latency while the slot
    // is bypassed AND would otherwise process (an effect with instances; a
    // transparent slot reports 0 and copies undelayed, as always), 0 otherwise.
    // An instrument's bypass is silence, which no delay changes, so it is 0
    // there too. The insert reads its upstream that much earlier, so a bypass
    // toggle changes no path and re-aligns nothing (proposal 60 inv. 8).
    std::uint32_t bypassDelayFrames() const;

    // --- the instrument slot (proposal 37 P3b, design 4.3) -------------------

    // True when the mapping is one of the GENERATOR rows, i.e. the plugin has
    // no audio input and produces its output from EVENTS. Derived in
    // rebuild_nolock() from the instance's own ioLayout(), never from the
    // descriptor: a project whose scan cache is stale must not be able to make
    // the host feed a plugin buffers it did not ask for.
    bool isGenerator() const;

    // THE FEED. A track's twEventSource (its own event clip set merged with the
    // feeds of the children that bubble events up, design 3.2.1) — the
    // processor cannot tell a merge from a plain clip set and does not care.
    //
    // Held by shared_ptr and swapped under mutex_, so a render already holding
    // one keeps a live source for its whole duration. The APP refreshes the
    // merge's SOURCES on the main thread (STrack::eventFeed()); nothing here
    // ever walks the model.
    void setEventSource( std::shared_ptr<const twEventSource> source );
    bool hasEventSource() const;

    // The transport half of twProcessContext (F5). A value copy, set from the
    // project's tempo map on the UI thread; `valid` false means "we do not know
    // the tempo", which is reported as such rather than as a default 120.
    void setTempoMap( const twTempoMap &map, bool valid = true );

    // How long the plugin keeps producing after its last event — the max over
    // the instances. Sizes the pre-roll AND the project end (D4 / 3.1).
    std::uint32_t tailFrames() const;

    // FORGET WHERE WE WERE. The run barrier (D4, built in P3c) needs this: an
    // epoch bump does NOT clear lastEnd_, so a render whose first page starts
    // exactly where the previous run stopped would otherwise CONTINUE that
    // run's voices instead of chasing them. Reached through SPluginSlot.
    void forgetContinuity();

    // CHASE EARLY (QBX-443, the author's decision
    // `live-flip-chase-early-missed-block-is-a-bound`; plugins inv. 45a as
    // amended).
    // What forgetContinuity() makes the NEXT block do, done NOW: for a
    // LIVE-OWNED GENERATOR on the pump thread, reset + chase + pre-roll to the
    // material position of the block at `startPos` (startPos - `lag`, the
    // block's insertLin, exactly as render() places it: plugins inv. 40 and
    // D10), re-state the live source's held notes, and set continuity there -
    // so the block at `startPos`, when it comes, renders only its own frames.
    // The pump calls it when it ADOPTS a kept plan reposition that changed
    // this processor's mapping (playback inv. 17), a lead ahead of the clock,
    // instead of leaving the chase to the block one block ahead of it.
    // Returns false and does NOTHING for anything else - an effect, a slot
    // not live-owned, a call off the pump thread, a sample rate the slot is
    // not prepared for, no instance - and the caller then forgets continuity
    // as before. Bit-identical to the chase render() would have made at the
    // block: the same reset, the same pre-roll span and events, the same
    // requestChase(), only earlier.
    bool chaseLive( offset_t startPos, int sampleRate, std::uint32_t lag = 0 );

    // CATCH UP NOW (QBX-453; plugins inv. 45a as amended). The live
    // catch-up render() makes by itself for a gap of at most
    // kLiveCatchUpMaxFrames, made for a LARGER gap the pump has excused: one
    // its own chase (or the catch-up that followed it) made it late by
    // (playback inv. 17 as amended). For a LIVE-OWNED slot on the pump thread
    // whose continuity ends 0 < gap <= `maxGap` before the block at
    // `startPos` (a generator on its material, startPos - `lag`): a generator
    // renders the gap with its output discarded, an effect carries on, and
    // continuity is set there - so the block renders only its own frames and
    // nothing is reset or chased again. Returns false and does NOTHING
    // otherwise; render()'s own rule then decides at the block.
    bool catchUpLive( offset_t startPos, int sampleRate, std::uint32_t lag,
                      length_t maxGap );
    // QBX-503 (playback inv. 36 (b) as amended): would catchUpLive() with
    // these arguments catch up? The same test - its gap bound and every
    // reason it declines - and NOTHING done: the join worker asks it before
    // it renders a shrink's skipped range with its output KEPT (into the
    // generator's history) instead of discarded.
    bool catchUpLiveAccepts( offset_t startPos, int sampleRate, std::uint32_t lag,
                             length_t maxGap );
    // QBX-535 (playback inv. 36 (b) as amended): HOLD THE LIVE SOURCE BACK.
    // While held, render() does not collect the live event source: what the
    // performer played stays in it (its ring, its deferred events) for the
    // next render that is not held. The join worker holds it while it brings
    // a generator through a shrink's skipped range - material nobody hears -
    // so a live event mapped before the shrink's block lands at that block's
    // first frame (clamped, as the live source does), exactly where it landed
    // when the range was the live catch-up's, which never collects the live
    // source. Only the thread that renders the slot calls it (the job's
    // worker, which owns the processor); no lock.
    void holdLiveEvents( bool hold ) { holdLive_.store( hold, std::memory_order_relaxed ); }

    // TEST SEAMS for a SLOW CHASE (QBX-443). Both act at the one place a
    // live-owned generator's reposition chase ends on the pump thread - in
    // chaseLive() and in render()'s own reposition branch alike - after the
    // pre-roll and before the block (if any) is rendered.
    //   * the HOOK (per processor) is called with the chased material
    //     position: a harness that stamps the engine clock forward inside it
    //     gets a chase that took exactly that long, deterministically. Set
    //     it while nothing renders the processor.
    //   * the DELAY (process-wide) makes the next `count` such chases sleep
    //     `ms` first: a chase that slow on a real box, for a qxa.
    void setLiveChaseHookForTest( std::function<void( offset_t )> hook );
    static void delayLiveChasesForTest( int ms, int count );

    // TEST SEAM (QBX-498): install (or, with null, remove) THE RUN OBSERVER
    // (twSlotCall above), process-wide. Install it while nothing renders.
    static void setObserverForTest( twSlotObserverFn fn, void *ctx );

    // THE RUN'S LAST FRAMES, FOR A FADE-OUT (QBX-482; plugins inv. 76,
    // playback inv. 33). A live-owned GENERATOR on a live thread whose run
    // ends exactly at the material position of the block at `startPos`
    // (startPos - `lag`, its OLD lag) renders the next `len` frames of that
    // run into `out` (channelCount() planar channels; the generator's own
    // output, no pass-through), as render() would - the sequenced feed's
    // events at their offsets, no chase, NOT the live source (it drains a
    // ring that belongs to the run's next block) - and moves its continuity
    // past them. The pump makes it when it hands a STAYING generator whose
    // mapping changed to its join worker: what the track was sounding is
    // faded out over these frames instead of cut. Returns false and renders
    // nothing for anything else: an effect, not live-owned, off a live
    // thread, an unprepared rate, no instance, a run that does not end
    // there (the caller then has no fade-out).
    bool renderLiveFadeOut( sample_t **out, length_t len, offset_t startPos,
                            int sampleRate, std::uint32_t lag );

    // --- live ownership (proposal 21 L1a, design D2/D4) ---------------------
    //
    // THE OWNERSHIP GUARD. While a slot is live-owned its processor belongs to
    // ONE thread — the LiveGraphPump, which renders it block by block. The
    // exclusion wiring means no NEW freeze plan contains the chain at all, but
    // an in-flight node, a preview or an asset capture (neither of which is a
    // graph node, so `retireComponentNodes` cannot retire them) can still
    // arrive. Such a call answers SILENCE and counts, rather than interleaving
    // a second position stream into a stateful plugin and corrupting the voice
    // the user is playing. It is deliberately not an assert: the design says
    // the arrival is recoverable, so it must be a number a test can bound
    // (`assert-render-policy`), never a process the user loses.
    //
    // "The pump" is identified by the per-thread render policy marker
    // (`twRtThreadGuard::markLiveThread`, proposal 21 L0), so this needs no
    // thread id of its own and cannot drift from the graph's own guard.
    //
    // Continuity state is NOT touched by a refusal: the refused caller is the
    // foreign one, and clearing lastEnd_ would make the PUMP's next block a
    // spurious reposition.
    void setLiveOwned( bool owned );
    bool liveOwned() const { return liveOwnedFlag_.load( std::memory_order_acquire ); }

    // Process-wide, for the exit assertion and the log — the same discipline
    // twRtThreadGuard's counters use, and for the same reason.
    static std::uint64_t liveOwnedRefusals();
    // QBX-454 (plugins inv. 71): renders by a LIVE thread (the pump, its tail
    // worker) of a processor that is NOT live-owned - one the freeze path may
    // render at the same time. Counted (once logged), not refused. A live
    // hand-back while playing makes none: the departing members are rendered
    // on the tail worker while still owned, and by no live thread after.
    static std::uint64_t liveReleasedRenders();
    // QBX-442 (plugins inv. 72): live latent effects that started a fresh
    // run and were refilled from the pump's history of their input (see
    // render()'s `liveHistory`). Process-wide, reset with the two above.
    static std::uint64_t liveRefills();
    // QBX-476 (plugins inv. 73): renders that came back unrendered with
    // render()'s `preRollWanted` set - a restart reset the run between the
    // caller's effectPreRollFrames() and its render(). Process-wide, never
    // reset; read as a delta.
    static std::uint64_t preRollRetries();
    // QBX-476 (plugins inv. 73 (c)): restarts the latency poll (or a state
    // re-read) honoured, every slot, process-wide, never reset. The live
    // pump's chain pre-roll compares it across its renders: a restart in
    // between emptied a processor it had already pre-rolled.
    static std::uint64_t restartsHonoured();
    static void          resetLiveOwnedCounters();   // tests only

    // Frames render() has handed this slot's plugin(s) since construction,
    // cumulative: every page the freeze path (or the pump) asked for, counted
    // once past the live-ownership guard. Pre-roll and refused renders are not
    // in it. A WITNESS of re-render cost (QBX-435): how many frames one
    // invalidation of the slot made the engine render again. Any thread.
    std::uint64_t renderedFrames() const
    { return renderedFrames_.load( std::memory_order_relaxed ); }

    // THE SECOND EVENT SOURCE (design D2/D4). It is NOT a `setEventSource`
    // swap and NOT a member of the track's `eventFeed()`:
    //   - `STrack::syncInstrumentSlot()` re-applies the feed from adopt /
    //     insert / remove, so a live source installed as the feed would be
    //     silently overwritten; and `setEventSource` clears continuity and
    //     bumps the param epoch, which a live arm must not do per call.
    //   - the feed is ALSO read by `SMidiOutPump` and `assert-midi-events`,
    //     and a ring-draining collect has exactly one legal reader.
    // So the processor holds two sources and merges them per block, with the
    // live source's note ids NAMESPACED (kLiveNoteIdSource) so a live note and
    // a sequenced note on the same key and channel are two overlapping notes.
    // Collected ONLY while live-owned.
    void setLiveEventSource( std::shared_ptr<const twEventSource> source );
    bool hasLiveEventSource() const;

    // The note-id namespace the live source gets inside a merged block. It is
    // the top index a twEventMerge can hand out, which is the one collision
    // this scheme can have: a feed built from SIXTEEN merged children would
    // reuse it. Recorded as known debt in the CONTRACT rather than papered
    // over — ids only have to be distinct within one collect, and the failure
    // mode is one truncated note, not a corrupted stream.
    static constexpr std::int32_t kLiveNoteIdSource = 15;

    // The transport the live blocks are rendered under (see twLiveTransport).
    // A value copy under mutex_, consulted per chunk WHILE LIVE-OWNED ONLY.
    void            setLiveTransport( const twLiveTransport &tx );
    twLiveTransport liveTransport() const;

    // Host-side access for parameters and state chunks. plugins() returns every
    // instance, which is what the dual-mono mapping needs (a parameter edit has
    // to reach all N). Both return the live pointers; the caller must not
    // outlive the processor.
    twPlugin               *plugin()  const;   // channel 0's instance, or nullptr
    std::vector<twPlugin *> plugins() const;

    // Anything that changes what process() would produce (bypass, a parameter,
    // a state chunk) must land here, or the insert's cached pages are served
    // unchanged and the edit is inaudible. The caller still owns the DOWNSTREAM
    // path (SObject::invalidateRenderPath()).
    //
    // Before B4 this ALSO had to move a key for the processor's own all-bus page
    // cache. That cache existed to stop N sibling taps re-rendering one page N
    // times; with one insert there are no siblings, the component page cache
    // above is the only cache, and this is now just "stale the insert".
    void bumpParamEpoch();

    // THE LOCKED MUTATION (proposal 56 B3). Calls `fn` on EVERY live instance
    // (dual-mono has N) while holding mutex_ -- the mutex render() holds for its
    // whole call -- and then bumps the param epoch, all under that one lock. So
    // whatever `fn` installs lands BETWEEN two process() calls, never inside one,
    // on the frozen path and on the live pump alike, and a plugin may read what
    // was installed from process() without a lock of its own. This is the only
    // legal way to mutate a plugin's non-parameter state from outside (the
    // sampler's twSamplerHost); plugin()/plugins() hand out bare pointers that
    // are NOT under the lock.
    //
    // `fn` runs on the calling thread, under the processor's mutex: it must not
    // call back into this processor, and it should do no heavy work (build the
    // snapshot first, install it here). A Missing slot's placeholder is an
    // instance too; `fn` decides by capability what to do with it. The CALLER
    // still owns the path above the slot (SPluginSlot::notifyPluginEdited()).
    // Returns how many instances `fn` saw.
    std::size_t applyToInstances( const std::function<void( twPlugin & )> &fn );

    // --- aux output buses (proposal 55 D2, M1) -----------------------------
    //
    // THE ROUTED MASK IS STATE: bit b = the plugin's aux output bus b reaches
    // the host (bit 0, the main bus, is ignored). A change re-prepares every
    // instance (a format may activate buses only there) and stales the
    // insert's pages, so the next render hears it from its first frame.
    //
    // Routing is defined for SINGLE-INSTANCE mappings only -- Direct,
    // MonoFold and the generator rows (55 D9). On DualMono "the plugin's bus
    // b" has N candidates, and on Transparent / Unsupported / Missing there is
    // no plugin to read: the mask is kept (it comes back with the plugin) but
    // nothing is routed, and auxLayout() is empty. Said once in the log.
    void          setRoutedOutBuses( std::uint32_t busMask );
    std::uint32_t routedOutBuses() const;
    /// The routed buses that are actually rendered, in bus order, with their
    /// channel offsets in the side page. Empty when nothing is routed.
    std::vector<twAuxBusSlice> auxLayout() const;

    // --- the sidechain key (proposal 55 D5, M3) ----------------------------
    //
    // THE KEY IS STATE: `keyChannels` is the width of the page wired into the
    // insert's port 1 (0 = not keyed). The insert says it when it wires or
    // unwires the port (twPluginInsert::setKeySource); nothing else should.
    // From it, the mode and instance 0's own input-bus list the processor
    // derives the D4 key mapping, once, and the plugin is told to expect its
    // input bus 1 (setRoutedInBuses) exactly when the mapping is defined -- a
    // change re-prepares every instance (VST3 activates the bus there) and
    // stales the insert's pages. Like the routed mask it is KEPT across a
    // rebuild, a missing plugin and a DualMono mapping, and applied again when
    // it can be. Unkeyed, render() makes exactly the calls it made before M3.
    void          setKeyChannels( idx_t keyChannels );
    idx_t         keyChannels() const;
    twKeyMapping  keyMapping() const;
    /// "keyChannels=C|busChannels=S|mapping=<name>" -- what the slot decided.
    std::string   describeKey() const;

    // --- automation (proposal 37 P5, design D5 / §4.5) ----------------------

    // How often a CONTINUOUS segment is re-stated inside a chunk. 64 frames is
    // 1.33 ms at 48 kHz: fine enough that a plugin which does NOT interpolate
    // between parameter points still sounds like a ramp, coarse enough that a
    // 4096-frame chunk costs 64 events per automated parameter and stays well
    // inside twEventLimits::kMaxEventsPerBlock.
    static constexpr length_t kAutoRampFrames = 64;

    // The lanes, by parameter id, in the plugin's HOST-FACING domain (native
    // for CLAP/AU, normalized for VST3 — plugins inv. 26, the same domain
    // set-plugin-param writes). Swapped WHOLE under mutex_; a render already
    // running keeps the map it started with.
    //
    // THE EPOCH IS THE HASH (design D5). Every swap bumps automationEpoch_ AND
    // stales the insert's pages through bumpParamEpoch_nolock() — an automated
    // parameter is not observable in any other way, so a curve that changed
    // without a bump would be served from cache and be completely inaudible.
    void setParamCurves(
        std::map<std::uint32_t, std::shared_ptr<const twAutomationCurve> > curves );
    bool hasParamCurves() const;
    /// Monotonic; enters the insert's page stamp by way of bumpParamEpoch().
    std::uint64_t automationEpoch() const
    {
        return automationEpoch_.load( std::memory_order_acquire );
    }

    // --- the render --------------------------------------------------------

    // Process `len` frames of every channel. `in` and `out` are channelCount()
    // PLANAR buffers of at least `len` frames, supplied by the caller — which
    // is the insert, holding its upstream page and its own output page. They
    // must not alias; the insert's are two different pages.
    //
    // `startPos` drives the position-continuity check: the plugin is stateful,
    // so a page that does not start exactly where the last one ended is a
    // discontinuity and resets it. `positional = false` for the legacy pull,
    // which has no page identity at all.
    //
    // `auxOut` (proposal 55 M1): when non-null and the slot ROUTES aux output
    // buses (setRoutedOutBuses), the processor allocates a side page of the
    // routed width, fills it in the SAME process() calls as `out`, stamps it
    // with its bus layout and hands it back; otherwise it leaves *auxOut null.
    // Allocated here, under the processor's own lock, so the page and the
    // layout it was filled by can never come from two different masks (T10).
    // Null -- the default, and every caller before M1 -- makes exactly the
    // calls render() always made.
    //
    // `key` / `keyCh` (proposal 55 M3): the KEY, keyCh planar buffers of at
    // least `len` frames (the insert's gather of its port-1 page). Read only
    // while a key mapping is applied, and only when keyCh is the width the
    // mapping was decided for: a key gathered under another width (a rewire
    // racing the render) is fed as silence, never mis-mapped. Null -- the
    // default -- feeds a keyed plugin a silent key.
    //
    // `preIn` / `preLen` (QBX-400): the EFFECT PRE-ROLL's input, channelCount()
    // planar buffers holding the upstream's frames [startPos - preLen,
    // startPos). Used only when this page is a discontinuity for a LATENT
    // effect and preLen is exactly effectPreRollFrames() as decided under the
    // lock here; anything else (null, a length decided before a racing render
    // moved lastEnd_) is ignored and the page renders as it always did. Null --
    // the default, the live pump and every zero-latency slot -- makes exactly
    // the calls render() always made.
    //
    // `automationLag` (proposal 60 D10, M4): the input latency Lin of the
    // insert rendering this page. Automation is evaluated at P - Lin, so a
    // step on a plugin after a latent insert lands on the material's frame,
    // and so is the transport context's position (QBX-425). An INSTRUMENT
    // runs entirely at P - Lin (QBX-425): its note feed, its transport
    // context, its lanes, and the continuity / chase / pre-roll decisions,
    // so a folder instrument over latent lanes plays with them, not Lin
    // early. In the first Lin frames of the timeline that position is
    // NEGATIVE (material before frame 0: no events, and a context a plugin
    // sees as a count-in). The live pump passes the slot's live Lin
    // (twLiveTrackPlan::insertLin, QBX-426). 0 -- the default, and every
    // slot with no latency in front of it -- is the pre-M4 evaluation. The
    // stopped-transport hold ignores it.
    //
    // `liveHistory` (QBX-442, plugins inv. 72): the live pump's view of this
    // insert's past input. Read only by a LIVE-OWNED latent effect whose run
    // starts fresh on this block (no continuity: a restart, a re-prepare, a
    // reposition the pump made): it is reset - never continued from whatever
    // its buffer held - and pre-rolled over min(K, frames()) frames of the
    // history, K the effect pre-roll's formula. Null - every frozen caller,
    // and the pump's own chain pre-roll at an arrival or a seek - resets
    // alone.
    //
    // `preRollWanted` (QBX-476, plugins inv. 73): non-null from a caller
    // that can gather the effect pre-roll's input itself (twPluginInsert).
    // When this page, decided under the lock, needs a pre-roll that preIn /
    // preLen do not hold - a restart honoured between the caller's
    // effectPreRollFrames() and this call reset the run - nothing is
    // rendered or changed: `out` is zeroed, *preRollWanted is the length to
    // gather, and the caller calls again with it (passing null then, so a
    // second race renders without, as before). Otherwise *preRollWanted is
    // 0 and the page is rendered. Null - the default - never defers.
    void render( const sample_t *const *in, sample_t **out, length_t len,
                 offset_t startPos, bool positional, int sampleRate,
                 std::shared_ptr<twOutputPage> *auxOut = nullptr,
                 const sample_t *const *key = nullptr, idx_t keyCh = 0,
                 const sample_t *const *preIn = nullptr, length_t preLen = 0,
                 std::uint32_t automationLag = 0,
                 const twLiveInputHistory *liveHistory = nullptr,
                 length_t *preRollWanted = nullptr );

    // --- the effect pre-roll (QBX-400, plugins inv. 40) ---------------------
    //
    // A LATENT EFFECT is pre-rolled on a page that does not continue the last
    // one: reset, then run over its upstream's [P - K, P) with the output
    // discarded, so its delay line holds real material at P instead of the
    // silence a bare reset leaves there. The author's ruling (convention
    // effect-preroll-equals-latency-max-4s):
    //
    //     K = min( latency, kMaxPreRollSeconds * rate, P )
    //
    // A zero-latency effect gets K = 0 and behaves exactly as before; an
    // instrument has its own pre-roll (design D4) and always gets 0 here.
    //
    // The ONE formula, shared by the insert's plan (which declares the upstream
    // pages the pre-roll reads) and the render (which decides whether to run
    // it), so plan and render cannot disagree about K.
    static length_t effectPreRollLength( std::uint32_t latency, offset_t pos,
                                         int sampleRate );

    // THE SLOT'S LATENCY (proposal 60 §3.2, D7): the max reportedLatency()
    // over the instances, CACHED on the main thread -- wherever the instances
    // are (re-)prepared, and on a REAL change found by rereadLatency() /
    // pollLatency() -- so no render or plan ever queries a plugin from a worker
    // (CLAP's latency.get is [main-thread]). An instrument's counts (M3); 0 for
    // a transparent slot (Missing, Unsupported, none). A bypass keeps it (D13).
    std::uint32_t latencyFrames() const
    { return latency_.load( std::memory_order_acquire ); }

    // The latency the EFFECT pre-roll uses (QBX-400, plugins inv. 40): the
    // cache above, or 0 for an instrument, which sizes its own pre-roll
    // (design D4). Stored beside it so neither read takes the lock.
    std::uint32_t effectLatencyFrames() const
    { return effectLatency_.load( std::memory_order_acquire ); }

    // --- runtime latency changes (proposal 60 D7, §3.6, M3) -----------------
    //
    // Two kinds of request (twPlugin::twRestartRequest), two answers -- the
    // author's ruling, convention clap-request-restart-honoured-echoes-ignored:
    //
    //  * A LOOK (CLAP clap.latency changed(), VST3 kLatencyChanged, an editor's
    //    report): the instances' latency is read and compared with the cache
    //    BEFORE anything moves. The same value changes nothing (trap T1); a
    //    different one runs the restart below.
    //  * An external RESTART (CLAP request_restart()): honoured every time --
    //    the format's restart runs, THEN the latency is read and compared. A
    //    spec-following plugin applies a new latency only across a restart,
    //    so comparing first would never see it.
    //
    // THE RESTART: twPlugin::restart() (deactivate + activate) on every
    // instance, a reset, forgotten continuity (the DSP was reset), a read the
    // cache takes -- all under this processor's lock -- and then every request
    // the instances raised DURING it is drained unanswered: those are ECHOES
    // of our own restart (an iPlug2 plugin re-reports from its activation), and
    // answering them would loop. Nothing is invalidated: no page, no epoch (M3
    // moves only the cache and the badge; M8 re-aligns).
    struct LatencyRead {
        bool          contended = false;   // pollLatency only: a render held the lock
        bool          requested = false;   // a plugin asked (or `force`)
        bool          external  = false;   // ...and one asked for a RESTART
        std::uint32_t before    = 0;       // the cache when we looked
        std::uint32_t now       = 0;       // the cache afterwards
        bool          changed   = false;   // now != before: a real change
        bool          restarted = false;   // the restart ran (once per read)
        std::size_t   paramCount = 0;      // instance 0's, when we looked
    };

    // The SLOT'S POLL (main thread). Drains every instance's
    // twPlugin::takeRestartRequest(); answers only when one asked or `force`
    // (a look). NEVER BLOCKS: it try-locks, and a render in flight answers
    // `contended` with every request still undrained, for the next tick.
    LatencyRead pollLatency( bool force );

    // The same, unconditional and BLOCKING, for a caller that has just changed
    // what the plugin reports -- a state replayed into the instances
    // (SPluginSlot::ensureChannels, restoreState, reloadPlugin): a look, or the
    // restart when the state load made an instance ask for one. Main thread.
    LatencyRead rereadLatency();

    // AFTER A HOST PARAMETER EDIT (proposal 60 M8). M3 left a host edit's
    // latency change waiting for the plugin's next process() -- and with the
    // transport stopped for the next RENDER, which was then aligned for the
    // old value. So: hand the instances their queued edits now
    // (twPlugin::flushParamEdits; QBX-332's flush, CLAP only), then answer any
    // request that raised exactly as the poll does. With no render in flight
    // (try-lock) all of it runs under the lock. With one in flight the flush
    // relies on the backend's own non-concurrency with process(), and the
    // answer WAITS for the render (at most one page) only when an instance
    // actually asked: an edit that moves no latency never blocks the main
    // thread. Main thread. `requested` false: nothing to answer.
    LatencyRead settleAfterHostEdit();

    // Reset every instance under the lock and forget continuity -- exactly
    // what a page that does not continue the last one does to the plugin (the
    // reset half of inv. 5's continuity rule), without rendering a page. The
    // D7 gate's seam: `plugin-reset-storm` provokes iPlug2's re-report on
    // reset this way, fifty times, with no render to race. Main thread.
    void resetInstances();

    // K for a render of the page at startPos NOW: 0 unless the slot is a
    // latent effect, not bypassed, not live-owned, and the page would be a
    // discontinuity. The insert asks this BEFORE it gathers the pre-roll's
    // input; render() decides again under its lock and ignores an input whose
    // length no longer matches.
    length_t effectPreRollFrames( offset_t startPos, int sampleRate ) const;

    // The pre-roll floor and ceiling of design D4's
    //     K = min( max(4096, tailFrames(), P - start(earliest held note)), 4 s )
    // The floor is one chunk — enough for a filter to settle; the ceiling
    // bounds the cost, and a note held longer than four seconds has converged.
    static constexpr length_t kMinPreRollFrames = 4096;
    static constexpr int      kMaxPreRollSeconds = 4;

    // QBX-214: the largest FORWARD jump a LIVE-OWNED slot treats as a catch-up
    // (the pump was late) rather than a reposition. Within it a generator
    // renders the gap with its output discarded — the state a continuous run
    // would have — and an effect carries on; beyond it rendering the gap would
    // cost more than reset + chase + the minimum pre-roll, so it repositions.
    // LiveGraphPump uses the same bound to decide what it calls a catch-up.
    static constexpr length_t kLiveCatchUpMaxFrames = kMinPreRollFrames;

private:
    // All _nolock helpers require mutex_.
    void  bumpParamEpoch_nolock();
    void  rebuild_nolock();
    void  ensureScratch_nolock();
    void  resetInstances_nolock();
    // QBX-476 (plugins inv. 73): resetInstances_nolock() unless nothing has
    // run through the instances since the last reset (instancesClean_).
    void  resetInstancesIfUsed_nolock();
    // `startPos` and `positional` are what let an automated EFFECT place its
    // parameter events: a chunk's events are chunk-relative, but which values
    // they carry depends on where the chunk IS.
    void  runChunked_nolock( const sample_t *const *in, sample_t **out, length_t len,
                             offset_t startPos, bool positional );
    // A live-owned generator's catch-up over [lastEnd_, mat), output
    // discarded (inv. 45a); render() and catchUpLive() share it (QBX-453).
    void  catchUpGenerator_nolock( offset_t mat, int sampleRate );
    bool  catchUpLiveAccepts_nolock( offset_t startPos, int sampleRate, std::uint32_t lag,
                                     length_t maxGap ) const;

    // Fill autoEvents_ with this chunk's ParamValue events, times relative to
    // the chunk: the value AT the chunk start ("chase" — pages render out of
    // order, so a plugin can never be assumed to already hold it), then one
    // event per breakpoint inside the chunk, then a kAutoRampFrames grid over
    // continuous stretches. Redundant repeats are dropped, which is what makes
    // a STEP lane cost two events per chunk instead of sixty-four.
    void  buildAutomationChunk_nolock( offset_t chunkStart, length_t n );

    // The ONE call site the two render paths use. It is `buildAutomationChunk_
    // nolock(chunkStart, n)` verbatim unless the live transport is holding, in
    // which case it is `(holdAutomationAt, 1)` — the chase alone, i.e. one
    // constant value for the whole chunk (design D2). Inert unless live-owned.
    void  buildAutomationForChunk_nolock( offset_t chunkStart, length_t n );

    // What `twProcessContext.playing` should say. True everywhere except a
    // live-owned slot under a stopped transport.
    bool  ctxPlaying_nolock() const
    { return liveOwned_ ? liveTx_.playing : true; }

    // Append `src`'s events and chase onto `dst`, note ids namespaced to
    // kLiveNoteIdSource. `dst` is re-sorted by the caller.
    void  mergeLiveBlock_nolock( twEventBlock &dst, const twEventBlock &src ) const;

    // --- the generator half (proposal 37 P3b) -------------------------------
    // All of these require mutex_.

    // Render `len` frames of the generator into `out` and SUM `in` onto it.
    // `block` carries the events for the whole span, times relative to
    // `startPos`; `injectChase` turns the block's chase set into events at
    // offset 0 of the first chunk (true only for a pre-roll — a page render
    // never re-issues the chase, its state having just been rebuilt).
    void  runGenerator_nolock( const sample_t *const *in, sample_t **out,
                               length_t len, offset_t startPos,
                               const twEventBlock &block, bool injectChase,
                               int sampleRate );
    // reset() + chase(P-K) + K discarded frames (D4). No-op when K works out
    // to zero (a page at position 0 has nothing behind it to rebuild).
    // Returns where the DSP was chased (P - K), or `pos` when nothing was
    // pre-rolled.
    offset_t preRoll_nolock( offset_t pos, int sampleRate );
    // A GENERATOR'S REPOSITION at material position `mat` (plugins inv. 40):
    // reset, then the freeze path's resume (QBX-439) or the pre-roll, then the
    // live source's chase. render()'s reposition branch and chaseLive()
    // (QBX-443) are this one body, so the two cannot drift.
    void  repositionGenerator_nolock( offset_t mat, int sampleRate, bool liveThread );
    // QBX-439: rebuild the state the freeze path's own run had at `pos` (its
    // frozenEnd_) by replaying it from its origin, output discarded: reset,
    // chase at frozenOrigin_, [frozenOrigin_, frozenStart_) exactly as the
    // run's pre-roll ran, then [frozenStart_, pos) on the pages' chunk grid.
    // The caller has already reset().
    void  resumeFrozenRun_nolock( offset_t pos, int sampleRate );
    // QBX-400: K for a positional effect page at startPos, under mutex_ (see
    // effectPreRollFrames()). `liveCatchUp` is the caller's own verdict.
    length_t effectPreRoll_nolock( offset_t startPos, int sampleRate,
                                   bool liveCatchUp ) const;
    // Run the effect over `k` frames of `preIn` starting at timeline `p0`, the
    // output DISCARDED. The caller has already reset().
    void  preRollEffect_nolock( const sample_t *const *preIn, length_t k,
                                offset_t p0 );
    // QBX-442: the same, over `k` frames read chunk by chunk out of `hist`
    // (the frames ending at `startPos`). The caller has already reset().
    void  refillEffect_nolock( const twLiveInputHistory &hist, length_t k,
                               offset_t startPos );
    // Re-read latency_ (and effectLatency_) from the instances. Called after
    // every prepare(), and by the D7 re-read on a real change.
    void  cacheEffectLatency_nolock();
    // What the instances report now, under the cache's rules (0 for a
    // transparent slot). Main thread, mutex_ held; stores nothing.
    std::uint32_t queryLatency_nolock() const;
    // The D7 answer itself (see LatencyRead), mutex_ held. `restartFirst`:
    // an external restart request, honoured before the read.
    void  rereadLatency_nolock( LatencyRead &r, bool restartFirst );
    // Drain every instance's requests; the OR of what they asked.
    std::uint32_t takeRequests_nolock();
    // The chase set, as the events that put a plugin into that state: every
    // controller first, then the note-ons, all at offset 0.
    void  chaseToEvents_nolock( const twEventState &chase,
                                std::vector<twEvent> &out ) const;
    void  ensureGenScratch_nolock( length_t frames );

    tw303aEnvironment &env_;
    Factory            factory_;
    twPluginIoLayout   declaredIo_;

    mutable std::mutex mutex_;

    idx_t              nChannels_ = 0;
    twPluginSlotMode   mode_   = twPluginSlotMode::Transparent;
    twPluginSlotState  state_  = twPluginSlotState::Active;
    int                preparedRate_ = 0;

    std::vector<std::unique_ptr<twPlugin>> instances_;
    std::weak_ptr<twPluginInsert>          tap_;

    // The two extra output buffers the MonoFold mapping folds down from. One
    // CHUNK each, not one page: the fold happens inside the chunk loop.
    std::vector<std::vector<sample_t>> foldOut_;

    // Pointer arrays handed to twPlugin::process(). Members, not locals, so the
    // per-chunk loop allocates nothing (CONTRACT invariant 2).
    std::vector<const sample_t *> inPtrs_;
    std::vector<sample_t *>       outPtrs_;

    std::atomic<bool> bypass_{ false };

    // renderedFrames(): relaxed, a counter and nothing else.
    std::atomic<std::uint64_t> renderedFrames_{ 0 };

    // --- automation (proposal 37 P5) ---------------------------------------
    std::map<std::uint32_t, std::shared_ptr<const twAutomationCurve> > paramCurves_;
    std::atomic<std::uint64_t> automationEpoch_{ 0 };
    // Per-chunk scratch; members so the render path allocates nothing.
    std::vector<twEvent> autoEvents_;
    twEventOut           autoSink_;

    // Position continuity: the plugin is stateful, so a page that does not
    // start exactly where the last one ended is a discontinuity and resets it.
    offset_t lastEnd_        = 0;
    bool     haveLastEnd_    = false;
    // QBX-476: true from a reset of the instances until the next process()
    // through them (runChunked_nolock / runGenerator_nolock). False at
    // construction: a fresh instance's state is the plugin's, not ours.
    bool     instancesClean_ = false;

    // QBX-439: THE FREEZE PATH'S OWN RUN of a generator, beside lastEnd_
    // (which every renderer moves). `frozenOrigin_` is where the run's DSP was
    // reset and chased (its pre-roll's P - K, or its first page when nothing
    // was pre-rolled), `frozenStart_` its first page, `frozenEnd_` the end of
    // its last page. See resumeFrozenRun_nolock(). Cleared wherever
    // haveLastEnd_ is, except by the run's own reposition.
    offset_t frozenOrigin_   = 0;
    offset_t frozenStart_    = 0;
    offset_t frozenEnd_      = 0;
    bool     haveFrozenRun_  = false;

    // QBX-400 / proposal 60 D7: see latencyFrames() and effectLatencyFrames().
    // Written under mutex_ on the main thread (and by a worker's rate-change
    // re-prepare, the debt recorded in render()), read without.
    std::atomic<std::uint32_t> latency_{ 0 };
    std::atomic<std::uint32_t> effectLatency_{ 0 };
    // The pre-roll's discarded output and its pointer arrays, one chunk wide.
    std::vector<std::vector<sample_t>> preDiscard_;
    std::vector<const sample_t *>      preInPtrs_;
    std::vector<sample_t *>            preOutPtrs_;
    // QBX-442: one chunk of the live refill's input, read out of the history.
    std::vector<std::vector<sample_t>> refillIn_;
    std::vector<sample_t *>            refillInPtrs_;

    // "Unsupported" is logged once per slot, not once per page.
    bool     loggedUnsupported_ = false;

    // Aux routing (proposal 55 M1). The layout is derived from the mask, the
    // mode and instance 0's own bus list, at every change of any of them.
    void  computeAuxLayout_nolock();
    bool  auxRoutable_nolock() const;
    // Points busArr_ at the main bus and, for every routed aux bus, at this
    // chunk's slice of the side page (auxBase_ + off); unrouted entries null.
    float *const *const *busArrayForChunk_nolock( float *const *mainBus, length_t off,
                                                  bool withAux );

    std::uint32_t              routedMask_ = 0;
    // The buses actually rendered (auxLayout_'s), which is what the plugin is
    // told: a backend reads outBuses[b] for exactly these, so every
    // event-aware call while it is non-zero passes a full-length bus array.
    std::uint32_t              appliedMask_ = 0;
    std::vector<twAuxBusSlice> auxLayout_;
    std::uint16_t              auxChannels_ = 0;
    bool                       loggedAuxUnroutable_ = false;
    // Set for the duration of ONE page render that routes aux buses (render()
    // with an auxOut); null otherwise -- the pre-roll and every discarded run
    // never write the side page.
    sample_t                  **auxBase_ = nullptr;
    std::vector<sample_t *>     auxBaseStore_;
    std::vector<sample_t *>     auxChunk_;
    std::vector<float *const *> busArr_;

    // The sidechain key (proposal 55 M3). Derived like the aux layout, at
    // every change of the key width, the mode or the instance.
    void  computeKeyLayout_nolock();
    // inBusArr_ for this chunk: [0] = the main input (null for a generator),
    // [1] = the mapped key at chunk offset `off` (silence when no key is in
    // hand), every other entry null. Only called while appliedInMask_ != 0.
    const float *const *const *inBusArrayForChunk_nolock( const float *const *mainIn,
                                                          length_t off, length_t n );

    idx_t                      keyChannels_   = 0;
    twKeyMapping               keyMapping_    = twKeyMapping::None;
    std::uint16_t              keyBusChannels_ = 0;   // S
    // Bit 1 when the key is applied: what the plugin was told, and the switch
    // between the pre-M3 calls and processBuses().
    std::uint32_t              appliedInMask_ = 0;
    bool                       loggedKeyRefused_ = false;
    // Set for the duration of ONE page render (render() with a key of the
    // decided width); null otherwise, which feeds silence.
    const sample_t *const     *keyIn_ = nullptr;
    // PROPOSAL 60 D10 (M4): the input latency Lin of the page being rendered,
    // held for that one render() only. The parameter lanes and the transport
    // context are evaluated at P - Lin, the timeline position of the material
    // the plugin is processing. An instrument consumes it at the top of its
    // branch (render() moves the whole generator to P - Lin and zeroes this,
    // so the lanes are not shifted twice; QBX-425). 0 -- every caller but an
    // insert behind latency, frozen or in the live pump (QBX-426) --
    // evaluates them where they always were.
    offset_t                   autoLag_ = 0;
    std::vector<std::vector<sample_t>> keyMapped_;   // S x kChunkFrames, Mean/Duplicate
    std::vector<const sample_t *>      keyChunk_;    // S pointers for this chunk
    std::vector<const float *const *>  inBusArr_;    // audioInBusCount() entries

    // --- the instrument slot (proposal 37 P3b) ------------------------------

    bool     isGenerator_ = false;

    std::shared_ptr<const twEventSource> events_;
    // The live half of the feed (proposal 21 L1a). Swapped under mutex_ like
    // events_, collected only while liveOwned_.
    std::shared_ptr<const twEventSource> liveEvents_;
    // setLiveChaseHookForTest() (QBX-443). Empty outside the harness.
    std::function<void( offset_t )>      liveChaseHook_;
    twEventBlock                         liveBlock_;   // per-call scratch
    std::atomic<bool>                    holdLive_{ false };   // QBX-535: holdLiveEvents()
    bool                                 liveOwned_ = false;
    bool                                 loggedReleasedRender_ = false;   // QBX-454
    twLiveTransport                      liveTx_;
    // An atomic MIRROR of liveOwned_ so liveOwned() is a lock-free read from
    // the app while the pump holds mutex_ for a block. mutex_ remains the
    // authority; this is never read inside the render.
    std::atomic<bool>                    liveOwnedFlag_{ false };
    bool                                 loggedLiveRefusal_ = false;
    twTempoMap                           tempo_;
    bool                                 tempoValid_ = false;

    // "An instrument is freeze-path only" is logged once per slot: the legacy
    // pull is positionless, so it cannot place an event and has to answer
    // silence (design 4.3). SMARAGD_REVAL_WORKERS=0 therefore makes an
    // instrument track silent BY DESIGN.
    bool     loggedNoPull_ = false;

    // Per-call scratch. Members, not locals: the render path allocates nothing
    // once it is warm (CONTRACT invariant 2).
    twEventBlock          pageBlock_, preBlock_, probeBlock_;
    twEventBlock          gapBlock_;   // a live catch-up's skipped frames (QBX-214)
    std::vector<twEvent>  chunkEvents_;
    std::vector<uint8_t>  chunkArena_;
    std::vector<twEvent>  chaseEvents_;
    // The plugin's OWN output when it does not land straight in the page:
    // MonoSpread's single voice, GenFold's pair, WideGen's surplus channels,
    // and the whole of a bypassed or pre-rolling call. One chunk per channel.
    std::vector<std::vector<sample_t>> genOut_;
    std::vector<sample_t *>            genPtrs_;
    std::vector<float *const *>        busPtrs_;
    // Storage for the plugin -> host event sink. Nothing consumes it in P3b
    // (an arpeggiator feeding the next slot is 5.4 / P9); it exists so a
    // plugin that pushes has somewhere to push and the drop count is real.
    std::vector<twEvent>  outEvents_;
    std::vector<uint8_t>  outArena_;
};

}  // namespace audio

#endif
