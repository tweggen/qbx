#ifndef _TW_LIVE_JOIN_H_
#define _TW_LIVE_JOIN_H_

#include "tw/core/twtypes.h"
#include "tw/playback/twliverecord.h"
#include "tw/playback/twliverender.h"
#include "tw/playback/twlivetail.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

class twLivePlan;
namespace audio { class twPluginSlotProcessor; }

// THE JOIN: AN ARRIVING TRACK'S CHASE OFF THE PUMP'S CRITICAL PATH (QBX-460;
// playback inv. 29; the author's `live-heavy-chase-off-critical-path`).
//
// A kept plan reposition (an arm while playing, QBX-436) used to chase every
// arriving instrument ON THE PUMP THREAD - reset + chase + up to 4 s of
// pre-roll (QBX-443's chaseLive(), or QBX-442's chain pre-roll) - so the WHOLE
// live lane went without for as long as that took: on a heavy instrument
// (~20x realtime) one counted chase miss of 8192 frames, the staying tracks
// and the monitored inputs silent with it (QBX-453's bound). This is QBX-454's
// design S run the other way: the pump hands the arriving tracks to its JOIN
// WORKER at the block boundary where the plan is adopted, the worker renders
// their reset, chase and pre-roll and then catches them up to the pump block
// by block, ahead of it, into this buffer, and the pump - which renders every
// other track on every block meanwhile - plays the buffer where it would have
// summed them, and takes the processors back at the block where the buffer
// ends. Only the arriving tracks wait.
//
//   Running   -> Complete   the worker caught up: its frontier written() is
//                            at least `marginBlocks` blocks past the block
//                            the pump last said it renders (pumpAt()); or it
//                            gave up, the frontier more than the 4 s cap
//                            behind the pump (an instrument slower than
//                            realtime cannot catch up: the pump then takes it
//                            back late and its own continuity rule decides)
//   Running   -> Cancelled  the pump cancelled it: a seek, a wrap, a
//                            transport edge, a request, a plan that no longer
//                            holds the arriving tracks, or the pump stopping
//   Complete  -> Running    (QBX-490) REOPENED: a plan moved a held
//                            generator's lag before the pump took the job
//                            back (reopen()); the worker renders on from its
//                            frontier and the consumers read the buffer
//                            below it as for a running job
//
//   Pending   -> Running    (QBX-501, plan 61 M3) CLAIMED: a MEMBER handed
//                            in to a running job (twLiveJoinJob below) is
//                            the pump's until the worker takes it from the
//                            job's hand-in slot at a step boundary (claim())
//   Pending   -> Cancelled  cancelled (or reclaimed) before the claim
//
// Built on the PUMP thread, in the call that adopts the kept plan (its
// allocation is that adoption's), and handed to the worker as a MEMBER of a
// twLiveJoinJob; rendered by the WORKER; read by the pump once THIS MEMBER is
// Complete (so the buffer is never read while it is written), or, reopened,
// below the frontier only (the frames there are final). Members of one job
// are read, handed back and released each on its own (QBX-501).
class twLiveJoin final : public twLiveWorkerJob,
                         public std::enable_shared_from_this<twLiveJoin> {
public:
    enum class State : int { Pending = 0, Running = 1, Complete = 2, Cancelled = 3 };

    // QBX-501 (plan 61 §3.5): WHAT THE PUMP ALREADY KNOWS of a processor it
    // must not ask (a track TAKEN OVER from a cancelled member whose worker
    // may still be inside a block of it, or carried from a reclaimed one):
    // whether it is a live-owned generator, and its channel count. The
    // constructor asks a processor nothing it finds here.
    struct Known {
        const audio::twPluginSlotProcessor *proc = nullptr;
        bool  gen = false;
        idx_t ch  = 0;
    };

    // `mask`: 1 for every track of `plan` the worker renders (the arriving
    // tracks and everything below them); `roots`: the masked tracks whose
    // parent is not masked - their output is what the buffer holds, one
    // buffer per root at the root's width. The worker renders [from, want)
    // as the CHAIN PRE-ROLL (inv. 24, output discarded; from == want when the
    // tracks need none), then [want, ...) block by block into the buffer.
    // `fadeFrames`: the plan's crossfade, which sizes the margin. `pumpRs`:
    // the pump's render state for the same plan, whose masked frozen-input
    // state the worker carries on. `preRolls`/`preRollTracks`/
    // `preRollFrames`/`preRollReruns`: the pump's counters (may be null), the
    // worker's pre-roll is counted in them as the pump's own was.
    //
    // QBX-482 (playback inv. 33): `rechase` - STAYING GENERATORS whose
    // mapping changed on this kept run (their lag moved, e.g. a folder
    // instrument's 0 <-> 4800 when D moves). The worker renders each ALONE
    // (no pass-through: the pump adds the track's own input) at `want` and on,
    // at its new lag - its first render there is its reposition: reset,
    // chase, pre-roll - into a buffer of its own, beside the roots', up to
    // the same frontier. `mask` may be empty of tracks when only re-chases
    // are posted.
    struct Rechase {
        std::shared_ptr<audio::twPluginSlotProcessor> proc;
        std::uint32_t lag      = 0;   // the NEW lag (insertLin) it is rendered at
        idx_t         channels = 1;   // the track's width: what the pump adds
        int           track    = -1;  // in the plan the job was posted with
        int           slot     = -1;
        idx_t         procCh   = 0;   // QBX-501: its channelCount(), 0 = ask it
    };
    // QBX-501: `pending` - a member handed in through a job's slot (Pending
    // until claimed); `known` - see Known; `forget` - processors whose
    // continuity the WORKER forgets at the member's first step (a take-over:
    // the pump must not call them while the cancelled member's worker may
    // be inside one).
    twLiveJoin( const twLivePlan &plan, const std::vector<char> &mask, std::vector<int> roots,
                offset_t from, offset_t want, const twLiveRenderState &pumpRs,
                std::atomic<std::uint64_t> *preRolls, std::atomic<std::uint64_t> *preRollTracks,
                std::atomic<std::uint64_t> *preRollFrames,
                std::atomic<std::uint64_t> *preRollReruns,
                std::vector<Rechase> rechase = {}, bool pending = false,
                const std::vector<Known> *known = nullptr,
                std::vector<audio::twPluginSlotProcessor *> forget = {} );
    ~twLiveJoin() override;

    twLiveJoin( const twLiveJoin & )            = delete;
    twLiveJoin &operator=( const twLiveJoin & ) = delete;

    State    state() const { return (State)state_.load( std::memory_order_acquire ); }
    bool     finished() const
    { const State s = state(); return s == State::Complete || s == State::Cancelled; }
    // Pending or Running: what the pump treats as "the worker has it".
    bool     running() const { return !finished(); }
    // The worker will not touch the processors or the plan's masked state
    // again: not inside a block and not Running (cancel() first; then the
    // seq_cst pair in workerStep() decides, as twLiveTail::waitIdle's does).
    bool     idle() const
    { return !busy_.load( std::memory_order_seq_cst ) && finished(); }
    // Pending|Running -> Cancelled.
    void     cancel();
    // WORKER (QBX-501): Pending -> Running at the claim; false when it was
    // cancelled first (the worker then never renders it).
    bool     claim();
    // What this member's tracks hold, as the pump may pass it to a member
    // that takes them over (Known): every processor of a masked track, its
    // generator flag and (for a generator) its channel count. Pump thread.
    void     knownProcs( std::vector<Known> &out ) const;
    // Live instances, for the leak gate (QBX-501).
    static long instancesForTest();
    // The processors forgotten at the first step (QBX-501), for a gate.
    std::uint64_t startForgets() const { return startForgets_.load( std::memory_order_relaxed ); }

    offset_t from() const      { return from_; }
    offset_t want() const      { return want_; }
    // The worker's frontier: every block below it is rendered (from want()
    // on, into the buffer). Acquire.
    offset_t written() const   { return written_.load( std::memory_order_acquire ); }
    length_t capFrames() const { return cap_; }
    length_t blockFrames() const { return block_; }
    int      marginBlocks() const { return margin_; }
    // True when it completed by giving up (see the state table).
    bool     gaveUp() const    { return gaveUp_.load( std::memory_order_acquire ); }

    const std::vector<char> &mask() const  { return mask_; }
    const std::vector<int>  &roots() const { return roots_; }
    // The processors the worker renders (every insert of every masked
    // track), for the pump's identity checks.
    const std::vector<const audio::twPluginSlotProcessor *> &processors() const { return procs_; }
    // QBX-482: the re-chased staying generators (not in processors(): their
    // tracks are the pump's).
    const std::vector<Rechase> &rechases() const { return rechase_; }
    bool holdsRechase( const audio::twPluginSlotProcessor *p ) const
    {
        for( const Rechase &r : rechase_ ) if( r.proc.get() == p ) return true;
        return false;
    }
    // PUMP THREAD, only once Complete: re-chase `e`'s frames [pos, pos + n),
    // as copyRoot().
    // QBX-488: `running` - the hand-back TAIL's read while the job still
    // runs: frames below the frontier are final, and the worker never laps
    // them - it is done `margin` blocks past the pump's block, the tail
    // reads at or past that block (the pump plays the tail's buffer), and
    // the buffer is `margin` + 4 blocks.
    bool copyRechase( std::size_t e, offset_t pos, length_t n, float *dst, std::size_t stride,
                      bool running = false ) const;
    // QBX-505 (plan 61 M6): THE RENDERED-AHEAD RECORDS. Re-chase `e`'s
    // record of the assembled block the consumer plays (the history replay,
    // the seam crossfade, the fade-in: the job's, N3) and root `r`'s output
    // record (a sum), both STREAM records indexed by the block position the
    // pump plays, their run starting at want(). The worker is their one
    // writer; a reader (the pump, or a tail the job's part was handed to)
    // reads them only through readAhead() with [want(), written()) - the
    // bounds the worker published - and only below that frontier. The
    // join -> tail hand-over (inv. 36) passes these records. Null past the
    // last.
    const twLiveOutputRecord *rechaseRecord( std::size_t e ) const
    { return e < crec_.size() ? &crec_[e] : nullptr; }
    const twLiveOutputRecord *rootRecord( std::size_t r ) const
    { return r < rrec_.size() ? &rrec_[r] : nullptr; }

    // PUMP THREAD: the block the pump renders now. The worker's target.
    void setPumpAt( offset_t pos ) { pumpAt_.store( pos, std::memory_order_release ); }

    // --- QBX-488 (playback inv. 36; the author's `disarm-mid-rechase-hands-
    // join-buffer-to-tail`): A JOB WHOSE TRACK DEPARTS ---------------------
    // ANY THREAD: the worker renders re-chase `e` (or plan track `ti` of
    // the job's plan) no more, from its next block on: an ARRIVING track
    // that left the plan without a tail (its owner is the freeze path
    // again), or a consumer that let go (a tail cancelled before its
    // hand-over). seq_cst: with inBlock(), Dekker against workerStep().
    void dropRechase( std::size_t e );
    void dropTrack( std::size_t ti );
    bool rechaseDropped( std::size_t e ) const
    { return e < rechase_.size() && rdrop_[e].load( std::memory_order_seq_cst ) != 0; }
    bool trackDropped( std::size_t ti ) const
    { return ti < nTracks_ && tdrop_[ti].load( std::memory_order_seq_cst ) != 0; }
    // The worker is inside a block (whatever the state). After a drop, a
    // caller that reads this false knows no block renders the dropped
    // processor any more.
    bool inBlock() const { return busy_.load( std::memory_order_seq_cst ); }
    // PUMP THREAD: an adopted plan MOVED re-chase `e`'s lag. No second
    // chase either way (QBX-490, playback inv. 36 (b) as amended):
    //   SHRANK (another member's latent effect left: D moved back) - its
    //   material moves FORWARD by the difference, which the worker renders
    //   through at its next block and renders on at `lag`. QBX-503: with the
    //   output KEPT in the history (a later grow replays it), within the
    //   live catch-up's bound (catchUpLiveAccepts()); beyond it the history
    //   starts again at the new material, and below that is missing;
    //   GREW (another member's latent arm) - its material moves BACK by the
    //   difference. The generator is not reset: it HOLDS its run while the
    //   job plays the difference again from the generator's own output (its
    //   history: the generator's own-output RECORD, material domain, see
    //   historyForTest()), crossfaded over the plan's fadeFrames from the
    //   old run's continuation at the block where the worker takes the new
    //   lag - as a growing alignment delay repeats its difference once
    //   (dec11a35). Material outside the record's [floor, frontier) - before
    //   its chase, or no longer held - is MISSING: silence, and the first
    //   frames after it fade in. The job completes only once every
    //   held generator renders in step again (its material at the frontier
    //   is the frontier minus its lag), so whoever renders it from there
    //   continues its run.
    // A generator not chased yet simply chases at the new lag. The lag the
    // job renders `e` at now: rechaseLag().
    void          retargetRechase( std::size_t e, std::uint32_t lag );
    // PUMP THREAD (QBX-490): a job Complete but not handed back whose plan
    // moved a held generator's lag RUNS AGAIN - the worker renders on from
    // its frontier at the new lag (the consumers read the buffer below the
    // frontier while it runs, as the hand-back tail already does) and
    // completes again once in step. False - nothing changed - when it is
    // not Complete or it gave up. The caller posts it to the worker again.
    bool          reopen();
    bool          reopened() const { return reopened_.load( std::memory_order_acquire ); }
    // QBX-504 (plan 61 M5, §3.2): THE GENERATOR'S HISTORY IS ITS OWN-OUTPUT
    // RECORD - a twLiveOutputRecord in the MATERIAL domain, one per generator
    // the job holds (re-chases first, then arriving generators), its storage
    // allocated with the job. Index = material position; the generator's run
    // is at the record's `frontier` (the slot's continuity: the next render
    // continues there and appends what it rendered, O4), and `floor` is the
    // first material still held - the start of the current run, or
    // `frontier - cap` once the run is longer than the ring. A run that
    // starts again elsewhere (its chase, a shrink the slot declines, an
    // arriving generator's new run) is restartAt(): nothing below is
    // readable. Written only by the join worker, inside this member's step
    // (O3); read by material only (readMaterial(): outside [floor, frontier)
    // is MISSING, O6). The seam assembly - the fade-in after missing material
    // (rampFrom_), the crossfade from the old run (xOld_/xDone_) and the lag
    // rendered last (glagDone_) - stays with the job (plan 61 N3).
    // CAPACITY: at least kHistorySeconds of material, and never less than the
    // job's buffer - how far back a grow can replay.
    static constexpr int kHistorySeconds = 1;
    std::uint32_t rechaseLag( std::size_t e ) const
    { return e < rechase_.size() ? rlag_[e].load( std::memory_order_acquire ) : 0u; }
    std::uint64_t retargets() const { return retargets_.load( std::memory_order_relaxed ); }

    // --- QBX-492 (playback inv. 29 as amended): AN ARRIVING GENERATOR'S LAG
    // MOVES WHILE THE JOB RUNS ------------------------------------------------
    // Every live-owned generator on a track of the job (an ARRIVING
    // generator: in processors(), rendered in its chain by the worker) is
    // known by its index here. Its own output is kept, as a re-chase's is, in
    // a HISTORY by material position (the worker taps it after each render:
    // twLiveRenderState::taps; QBX-504: its own-output record, written by
    // material position after each render). A plan that moves its lag - a latent arm
    // below a folder that arrives with an instrument, or a plugin's latency
    // raised in the arriving subtree - no longer cancels the job:
    // retargetArrival() hands the worker the new lag, and from its next block
    // the generator is HELD exactly as a re-chased one is (inv. 36 (b)): it
    // is rendered alone, continuing its run, and its chain gets the history's
    // block in its place (twLiveRenderState::subst) - a GROW plays the
    // difference again, crossfaded over fadeFrames from the old run's
    // continuation (material outside the record is missing: silence, then a
    // fade-in), a SHRINK renders through the difference into the record. The job completes only once it is in
    // step, so the pump's render at the frontier continues its run.
    std::size_t   arrivals() const { return arr_.size(); }
    // The arriving generator `p`'s index, or -1.
    int           arrivalIndex( const audio::twPluginSlotProcessor *p ) const
    {
        for( std::size_t a = 0; a < arr_.size(); ++a ) if( arr_[a].proc == p ) return (int)a;
        return -1;
    }
    // PUMP THREAD: the lag arriving generator `a` is rendered at from the
    // worker's next block on.
    void          retargetArrival( std::size_t a, std::uint32_t lag );
    std::uint32_t arrivalLag( std::size_t a ) const
    { return a < arr_.size() ? alag_[a].load( std::memory_order_acquire ) : 0u; }
    // ANY THREAD (QBX-492): the worker no longer sums frozen input `k` of
    // track `ti` of the job's plan, from its next block on (a member of an
    // arriving folder armed while it arrives: live from that plan on).
    void          muteFrozen( std::size_t ti, std::size_t k );

    // PUMP THREAD, only once Complete: root `r`'s frames [pos, pos + n) into
    // `dst` (planar, the root's channels, `stride` apart). False - nothing
    // copied - when they are not all in the buffer.
    bool copyRoot( std::size_t r, offset_t pos, length_t n, float *dst, std::size_t stride,
                   bool running = false ) const;
    idx_t rootChannels( std::size_t r ) const
    { return r < rootCh_.size() ? rootCh_[r] : 0; }

    // Counters (worker-written, read by anyone).
    std::uint64_t blocksRendered() const { return blocks_.load( std::memory_order_relaxed ); }
    std::uint64_t framesRendered() const { return frames_.load( std::memory_order_relaxed ); }
    std::uint64_t frozenMisses()   const { return frozenMisses_.load( std::memory_order_relaxed ); }
    // QBX-490: grown lags the worker took (each a seam, crossfaded), frames
    // it played from a generator's history, and frames silent because the
    // generator never rendered that material (or it was older than the
    // history).
    std::uint64_t regrows()        const { return regrows_.load( std::memory_order_relaxed ); }
    std::uint64_t heldFrames()     const { return heldFrames_.load( std::memory_order_relaxed ); }
    std::uint64_t missingFrames()  const { return missingFrames_.load( std::memory_order_relaxed ); }
    // Every held generator renders in step with the job (worker-written).
    bool          inStep() const { return inStep_.load( std::memory_order_acquire ); }
    // QBX-504, FOR GATES (read only while the worker is not inside a step):
    // generator g's own-output record (g < rechases(): re-chase g; then
    // arriving generator g - rechases()), null past the last, and the frames
    // ever written into it.
    std::size_t   generators() const { return hrec_.size(); }
    const twLiveOutputRecord *historyForTest( std::size_t g ) const
    { return g < hrec_.size() ? &hrec_[g] : nullptr; }
    std::uint64_t historyWrittenForTest( std::size_t g ) const
    { return g < hwritten_.size() ? hwritten_[g] : 0u; }

    // twLiveWorkerJob (the worker thread).
    bool     workerStep( const twLivePlan &plan ) override;
    // QBX-501: one step without the nap (the job decides whom to step next
    // when this one only waits): `nap` says it did nothing but wait.
    bool     stepOnce( const twLivePlan &plan, bool &nap ) { return renderStep_( plan, nap ); }
    bool     workerActive() const override { return state() == State::Running; }
    bool     workerFinished() const override { return finished(); }
    void     workerCancel() override { cancel(); }
    std::uint64_t workerProgress() const override { return framesRendered(); }

private:
    std::vector<char>                          mask_;
    std::vector<int>                           roots_;
    std::vector<idx_t>                         rootCh_;
    std::vector<const audio::twPluginSlotProcessor *> procs_;
    const offset_t                             from_;
    const offset_t                             want_;
    const length_t                             block_;
    const int                                  margin_;
    const int                                  rate_;
    length_t                                   cap_ = 0;
    // One circular buffer per root, planar: rootCh_[r] x cap_ - QBX-505
    // (plan 61 M6): the storage of the root's OUTPUT RECORD (rrec_, stream,
    // indexed by block position from want_), written by the worker only and
    // read through written(); rootPtrs_ is the write's channel pointers.
    std::vector<std::vector<float> >           buf_;
    std::vector<twLiveOutputRecord>            rrec_;
    std::vector<const float *>                 rootPtrs_;
    // QBX-482: the re-chases, one circular buffer each (channels x cap_), and
    // the worker's render scratch for them (widest x block) with its pointers.
    // QBX-505: each buffer the storage of the re-chase's own STREAM record of
    // the assembled block (crec_; plan 61 N3).
    std::vector<Rechase>                       rechase_;
    std::vector<std::vector<float> >           rbuf_;
    std::vector<twLiveOutputRecord>            crec_;
    std::vector<float>                         rscratch_;
    std::vector<float *>                       rptrs_;
    length_t                                   rstride_ = 1;   // rscratch_'s channel stride (QBX-503)

    // QBX-488: the lag each re-chase is rendered at now (the pump's
    // retarget) and the one the worker rendered last (worker-owned); the
    // drop flags, per re-chase and per track of the job's plan; the tail's
    // block.
    std::unique_ptr<std::atomic<std::uint32_t>[]> rlag_;
    std::unique_ptr<std::atomic<char>[]>          rdrop_;
    std::unique_ptr<std::atomic<char>[]>          tdrop_;
    std::size_t                                   nTracks_ = 0;
    std::atomic<std::uint64_t> retargets_{ 0 };

    // QBX-490 (worker-owned): per generator, whether the worker has rendered
    // it (its chase); its HISTORY - QBX-504: its own-output record (hrec_,
    // material domain, histCap_ frames per channel), whose frontier is the
    // material its run has reached (the slot's continuity) and whose floor
    // is the first material held; and the seam's assembly (the old run's
    // material cursor and frames done, the fade-in's start). Allocated in
    // the constructor (the pump's adoption).
    bool renderStep_( const twLivePlan &plan, bool &nap );
    void bringForward_( std::size_t e, const twLivePlan &plan, offset_t to, std::uint32_t lag,
                        length_t piece = 0 );
    void writeHistory_( std::size_t e, const float *const *src, length_t n );
    void readHistory_( std::size_t e, offset_t mat, length_t n, float *dst, std::size_t stride,
                       bool ramp );
    // QBX-492: the arriving generators (worker state shares the vectors
    // below: index g < rechase_.size() is re-chase g, rechase_.size() + a is
    // arriving generator a). Allocated in the constructor.
    struct Arrival {
        const audio::twPluginSlotProcessor *proc = nullptr;
        audio::twPluginSlotProcessor       *mproc = nullptr;   // the same, to render it
        int   track    = -1;     // in the job's plan
        int   slot     = -1;
        idx_t channels = 1;      // the track's width (what its chain carries)
        idx_t pch      = 1;      // QBX-501: its channelCount()
    };
    std::vector<Arrival>                          arr_;
    std::unique_ptr<std::atomic<std::uint32_t>[]> alag_;
    std::vector<char>                             held_;   // worker-owned: rendered alone from the history
    std::vector<std::vector<float> >              abuf_;   // per arrival: its tap / held block (channels x block)
    std::unique_ptr<std::atomic<char>[]>          fmute_;  // per frozen slot of the job's plan (muteFrozen())
    std::size_t                                   nSlots_ = 0;
    audio::twPluginSlotProcessor *genProc_( std::size_t g ) const;
    idx_t                         genCh_( std::size_t g ) const;
    std::atomic<std::uint32_t>   &genLag_( std::size_t g );
    // The held generator g's block [pos_, pos_ + n) at lag `lag` into `out`
    // (planar, block_ apart): inv. 36 (b)'s history play. False when g is
    // in step after it.
    bool heldBlock_( std::size_t g, const twLivePlan &plan, length_t n, float *out );
    std::vector<std::uint32_t>        glagDone_;   // per g: the lag the worker rendered last
    std::vector<char>                 chased_;
    std::vector<offset_t>             rampFrom_;   // fade in from here (missing history before it)
    std::vector<offset_t>             xOld_;       // the old run's material cursor in a seam
    std::vector<std::uint32_t>        xDone_;      // frames of the seam's crossfade done
    std::vector<std::vector<float> >  hist_;       // the records' storage (genCh_(g) x histCap_)
    std::vector<twLiveOutputRecord>   hrec_;       // QBX-504: per g, its own-output record
    std::vector<std::uint64_t>        hwritten_;   // per g, frames written into it (a gate)
    std::vector<float *>              hptrs_;      // the material read's channel pointers
    std::vector<const float *>        wptrs_;      // the write's channel pointers
    length_t                          histCap_ = 0;
    std::vector<float>                xscratch_;   // the old run's frames in a seam
    std::vector<float>                oscratch_;   // the block assembled from the history
    std::uint32_t                     fade_ = 0;
    std::atomic<bool>                 reopened_{ false };
    std::atomic<bool>                 inStep_{ true };
    std::atomic<std::uint64_t>        regrows_{ 0 };
    std::atomic<std::uint64_t>        heldFrames_{ 0 };
    std::atomic<std::uint64_t>        missingFrames_{ 0 };

    std::atomic<int>      state_{ (int)State::Running };
    // QBX-501: the take-over's processors, forgotten at the first step.
    std::vector<audio::twPluginSlotProcessor *> forget_;
    bool                                        started_ = false;
    std::atomic<std::uint64_t>                  startForgets_{ 0 };
    std::atomic<offset_t> written_{ 0 };
    std::atomic<offset_t> pumpAt_{ 0 };
    std::atomic<bool>     gaveUp_{ false };
    mutable std::atomic<bool> busy_{ false };

    // Worker-owned.
    twLiveRenderState rs_;
    offset_t          pos_ = 0;
    int               pass_ = 0;
    std::uint64_t     restarts0_ = 0;

    std::atomic<std::uint64_t> *preRolls_      = nullptr;
    std::atomic<std::uint64_t> *preRollTracks_ = nullptr;
    std::atomic<std::uint64_t> *preRollFrames_ = nullptr;
    std::atomic<std::uint64_t> *preRollReruns_ = nullptr;

    std::atomic<std::uint64_t> blocks_{ 0 };
    std::atomic<std::uint64_t> frames_{ 0 };
    std::atomic<std::uint64_t> frozenMisses_{ 0 };
    std::atomic<std::uint64_t> shortfalls_{ 0 };
};

// QBX-501 (plan 61 M3, §3.5; playback inv. 29): THE JOIN JOB - the members
// the join worker renders, interleaved. The worker is posted this job; the
// pump makes a member (a twLiveJoin with its own plan) at each kept
// adoption that brings arrivals or re-chases, and HANDS IT IN through one
// slot: an unclaimed member is the pump's (it may take it back, reclaim(),
// to combine it with a newer arrival, or on a cancel); the worker CLAIMS it
// at its next step boundary (exchange), so a member is never added to the
// arrays of a member the worker is inside. Members never leave the job; the
// pump reads, hands back and releases each on its own.
//
// THE PICK RULE (§3.6): at each step, the claimed members still Running, by
// class - a member with re-chases (a staying generator, sounding before)
// first, then arriving ones - round-robin within a class; a member that
// only waits (napping ahead of the pump) yields to the next. THE RESPONSE
// BOUND's first term: a member handed in is claimed before the worker
// starts another step, so at most the ONE step it is inside runs first
// (maxClaimLagSteps() <= 1).
class twLiveJoinJob final : public twLiveWorkerJob {
public:
    static constexpr std::size_t kMaxMembers = 16;

    twLiveJoinJob();
    ~twLiveJoinJob() override;
    twLiveJoinJob( const twLiveJoinJob & )            = delete;
    twLiveJoinJob &operator=( const twLiveJoinJob & ) = delete;

    struct HandIn {
        std::shared_ptr<twLiveJoin>       member;
        std::shared_ptr<const twLivePlan> plan;
        std::uint64_t                     stepsAt = 0;
    };

    // PUMP: publish `m` (Pending) with its plan. False when the slot is
    // full or the job holds kMaxMembers. The caller re-posts the job.
    bool handIn( std::shared_ptr<twLiveJoin> m, std::shared_ptr<const twLivePlan> plan );
    // PUMP: take back the unclaimed member (null once the worker has it).
    std::unique_ptr<HandIn> reclaim();
    bool slotFull() const { return slot_.load( std::memory_order_acquire ) != nullptr; }
    bool full() const { return handed_.load( std::memory_order_relaxed ) >= kMaxMembers; }
    // Members claimed (worker-written).
    std::size_t members() const { return n_.load( std::memory_order_acquire ); }
    // Whether every member claimed is finished and none waits in the slot.
    bool allFinished() const;

    bool          workerStep( const twLivePlan &plan ) override;
    bool          workerActive() const override;
    bool          workerFinished() const override { return allFinished(); }
    void          workerCancel() override;
    std::uint64_t workerProgress() const override;

    std::uint64_t claims() const        { return claims_.load( std::memory_order_relaxed ); }
    std::uint64_t steps() const         { return steps_.load( std::memory_order_acquire ); }
    std::uint64_t maxClaimLagSteps() const { return maxLag_.load( std::memory_order_relaxed ); }
    std::uint64_t claimLagSteps() const { return lagSum_.load( std::memory_order_relaxed ); }
    static long instancesForTest();

private:
    void claim_();

    std::atomic<HandIn *>             slot_{ nullptr };
    std::shared_ptr<twLiveJoin>       mem_[kMaxMembers];   // worker-written at the claim
    std::shared_ptr<const twLivePlan> plan_[kMaxMembers];
    std::atomic<twLiveJoin *>         memAt_[kMaxMembers]; // the same, for any thread
    std::atomic<std::size_t>          n_{ 0 };
    std::atomic<std::size_t>          handed_{ 0 };        // hand-ins accepted (pump)
    std::size_t                       rr_[2] = { 0, 0 };
    std::atomic<std::uint64_t>        steps_{ 0 };
    std::atomic<std::uint64_t>        claims_{ 0 };
    std::atomic<std::uint64_t>        maxLag_{ 0 };
    std::atomic<std::uint64_t>        lagSum_{ 0 };
};

#endif  // _TW_LIVE_JOIN_H_
