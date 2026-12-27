#ifndef _TW_LIVE_JOIN_H_
#define _TW_LIVE_JOIN_H_

#include "tw/core/twtypes.h"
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
// Built and posted on the PUMP thread, in the call that adopts the kept plan
// (its allocation is that adoption's); rendered by the WORKER; read by the
// pump once Complete (so the buffer is never read while it is written), or,
// reopened, below the frontier only (the frames there are final).
class twLiveJoin final : public twLiveWorkerJob {
public:
    enum class State : int { Running = 1, Complete = 2, Cancelled = 3 };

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
    };
    twLiveJoin( const twLivePlan &plan, const std::vector<char> &mask, std::vector<int> roots,
                offset_t from, offset_t want, const twLiveRenderState &pumpRs,
                std::atomic<std::uint64_t> *preRolls, std::atomic<std::uint64_t> *preRollTracks,
                std::atomic<std::uint64_t> *preRollFrames,
                std::atomic<std::uint64_t> *preRollReruns,
                std::vector<Rechase> rechase = {} );
    ~twLiveJoin() override;

    twLiveJoin( const twLiveJoin & )            = delete;
    twLiveJoin &operator=( const twLiveJoin & ) = delete;

    State    state() const { return (State)state_.load( std::memory_order_acquire ); }
    bool     finished() const { return state() != State::Running; }
    // The worker will not touch the processors or the plan's masked state
    // again: not inside a block and not Running (cancel() first; then the
    // seq_cst pair in workerStep() decides, as twLiveTail::waitIdle's does).
    bool     idle() const
    { return !busy_.load( std::memory_order_seq_cst ) && state() != State::Running; }
    void     cancel();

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
    //   through at its next block (the generator's live catch-up, output
    //   discarded) and renders on at `lag`;
    //   GREW (another member's latent arm) - its material moves BACK by the
    //   difference. The generator is not reset: it HOLDS its run while the
    //   job plays the difference again from the generator's own output (the
    //   history, kept by material position), crossfaded over the plan's
    //   fadeFrames from the old run's continuation at the block where the
    //   worker takes the new lag - as a growing alignment delay repeats its
    //   difference once (dec11a35). Material the generator never rendered
    //   (before its chase, or older than kHistorySeconds) is silence, and
    //   the first frames after it fade in. The job completes only once every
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
    // The generator's history: the frames of its own output kept by
    // material position (allocated with the job, per re-chase).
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
    // twLiveRenderState::taps). A plan that moves its lag - a latent arm
    // below a folder that arrives with an instrument, or a plugin's latency
    // raised in the arriving subtree - no longer cancels the job:
    // retargetArrival() hands the worker the new lag, and from its next block
    // the generator is HELD exactly as a re-chased one is (inv. 36 (b)): it
    // is rendered alone, continuing its run, and its chain gets the history's
    // block in its place (twLiveRenderState::subst) - a GROW plays the
    // difference again, crossfaded over fadeFrames from the old run's
    // continuation (missing material is silence and fades in), a SHRINK
    // renders through the difference. The job completes only once it is in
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

    // twLiveWorkerJob (the worker thread).
    bool     workerStep( const twLivePlan &plan ) override;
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
    // One circular buffer per root, planar: rootCh_[r] x cap_.
    std::vector<std::vector<float> >           buf_;
    // QBX-482: the re-chases, one circular buffer each (channels x cap_), and
    // the worker's render scratch for them (widest x block) with its pointers.
    std::vector<Rechase>                       rechase_;
    std::vector<std::vector<float> >           rbuf_;
    std::vector<float>                         rscratch_;
    std::vector<float *>                       rptrs_;

    // QBX-488: the lag each re-chase is rendered at now (the pump's
    // retarget) and the one the worker rendered last (worker-owned); the
    // drop flags, per re-chase and per track of the job's plan; the tail's
    // block.
    std::unique_ptr<std::atomic<std::uint32_t>[]> rlag_;
    std::unique_ptr<std::atomic<char>[]>          rdrop_;
    std::unique_ptr<std::atomic<char>[]>          tdrop_;
    std::size_t                                   nTracks_ = 0;
    std::atomic<std::uint64_t> retargets_{ 0 };

    // QBX-490 (worker-owned): per re-chase, whether the worker has rendered
    // it (its chase), the material position its run has reached (the slot's
    // continuity), the HISTORY - its output by material position, a ring of
    // histCap_ frames per channel - from material histFrom_ on, and the
    // seam's crossfade (the old run's material cursor, frames done).
    // Allocated in the constructor (the pump's adoption).
    bool renderStep_( const twLivePlan &plan, bool &nap );
    void bringForward_( std::size_t e, const twLivePlan &plan, offset_t to, std::uint32_t lag );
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
    std::vector<offset_t>             mat_;
    std::vector<offset_t>             histFrom_;
    std::vector<offset_t>             rampFrom_;   // fade in from here (missing history before it)
    std::vector<offset_t>             xOld_;       // the old run's material cursor in a seam
    std::vector<std::uint32_t>        xDone_;      // frames of the seam's crossfade done
    std::vector<std::vector<float> >  hist_;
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

#endif  // _TW_LIVE_JOIN_H_
