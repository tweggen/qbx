#include "tw/playback/twlivetail.h"

#include "tw/core/twlog.h"
#include "tw/core/twqtfree.h"
#include "tw/devices/midi_out_scheduler.h"
#include "tw/graph/tw_freeze_context.h"
#include "tw/playback/twliveplan.h"
#include "tw/plugins/twpluginslotproc.h"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace {
std::atomic<length_t> g_capForTest{ 0 };
std::atomic<double>   g_paceForTest{ 0.0 };
std::atomic<std::uint64_t> g_totalRendered{ 0 };
std::atomic<std::uint64_t> g_totalPlayed{ 0 };
std::atomic<std::uint64_t> g_totalRunOuts{ 0 };
// The worker's idle wait: a job is posted with a wake, so this only bounds how
// late a missed wake is noticed. PreciseWaiter, not sleep_for, for the reason
// the pump gives (QBX-214: Windows rounds a short sleep up to its 15.6 ms tick).
constexpr std::int64_t kWorkerIdleNs = 1000000;
// "Silent": below -120 dBFS.
constexpr float kSilence = 1e-6f;
}  // namespace

void twLiveTail::setCapForTest( length_t frames )
{
    g_capForTest.store( frames < 0 ? 0 : frames, std::memory_order_relaxed );
}

length_t twLiveTail::capForTest()
{
    return g_capForTest.load( std::memory_order_relaxed );
}

void twLiveTail::setPaceForTest( double speed )
{
    g_paceForTest.store( speed > 0.0 ? speed : 0.0, std::memory_order_relaxed );
}

double twLiveTail::paceForTest()
{
    return g_paceForTest.load( std::memory_order_relaxed );
}

std::uint64_t twLiveTail::totalFramesRendered() { return g_totalRendered.load( std::memory_order_relaxed ); }
std::uint64_t twLiveTail::totalFramesPlayed()   { return g_totalPlayed.load( std::memory_order_relaxed ); }
std::uint64_t twLiveTail::totalRunOuts()        { return g_totalRunOuts.load( std::memory_order_relaxed ); }
void twLiveTail::resetTotalsForTest()
{
    g_totalRendered.store( 0, std::memory_order_relaxed );
    g_totalPlayed.store( 0, std::memory_order_relaxed );
    g_totalRunOuts.store( 0, std::memory_order_relaxed );
}

void twLiveTail::notePlayed( length_t frames )
{
    framesPlayed_.fetch_add( (std::uint64_t)frames, std::memory_order_relaxed );
    blocksPlayed_.fetch_add( 1, std::memory_order_relaxed );
    g_totalPlayed.fetch_add( (std::uint64_t)frames, std::memory_order_relaxed );
}

void twLiveTail::noteRunOut( bool faded )
{
    if( faded ) runOutFades_.fetch_add( 1, std::memory_order_relaxed );
    else        starved_.fetch_add( 1, std::memory_order_relaxed );
    g_totalRunOuts.fetch_add( 1, std::memory_order_relaxed );
}

twLiveTail::twLiveTail( idx_t channels, length_t capFrames, std::uint32_t fadeFrames,
                        bool mayEndOnSilence, length_t silentFrames )
    : channels_( channels < 1 ? 1 : channels ),
      cap_( capFrames < 0 ? 0 : capFrames ),
      fade_( fadeFrames ),
      mayEndOnSilence_( mayEndOnSilence ),
      silentFrames_( silentFrames < 1 ? 1 : silentFrames )
{
    if( const length_t t = capForTest() ) cap_ = std::min( cap_, t );
    // Allocated HERE, on the main thread, never by the pump or the worker
    // (the block rounding in handOff() only ever shrinks what is used).
    buf_.assign( (std::size_t)channels_ * (std::size_t)cap_, 0.0f );
    rs_.pump         = false;
    rs_.frozenMisses = &frozenMisses_;
    rs_.shortfalls   = &shortfalls_;
}

twLiveTail::~twLiveTail() = default;

void twLiveTail::cancel()
{
    int s = state_.load( std::memory_order_acquire );
    while( s != (int)State::Cancelled &&
           !state_.compare_exchange_weak( s, (int)State::Cancelled, std::memory_order_seq_cst ) ) {}
}

bool twLiveTail::claimForHandBack()
{
    // QBX-485: a seek the monitor was told of and the pump has not made yet
    // holds the members where they are (dropped by the pump's restart).
    if( seekHold_.load( std::memory_order_seq_cst ) ) return state() == State::Cancelled;
    // QBX-487: and a wrap the pump sees coming, likewise.
    if( wrapHold_.load( std::memory_order_seq_cst ) ) return state() == State::Cancelled;
    int expect = (int)State::Complete;
    state_.compare_exchange_strong( expect, (int)State::Released, std::memory_order_seq_cst );
    const State s = state();
    return s == State::Released || s == State::Cancelled;
}

bool twLiveTail::requestRestart( offset_t at )
{
    // The position first, then the state: the worker reads the state, then
    // takes the position (renderBlock()).
    if( at >= 0 ) restartTo_.store( at, std::memory_order_seq_cst );
    int s = state_.load( std::memory_order_acquire );
    bool ok = false;
    for( ;; ) {
        if( s == (int)State::Running || s == (int)State::Complete ) {
            if( state_.compare_exchange_weak( s, (int)State::Restart, std::memory_order_seq_cst ) ) {
                ok = true;
                break;
            }
            continue;
        }
        ok = s == (int)State::Restart;
        break;
    }
    // QBX-485: the monitor's claim hold is dropped by the pump once the seek
    // it was held for is made (dropSeekHold(), after this: the state has
    // left Complete, so the claim cannot slip in between).
    return ok;
}

bool twLiveTail::requestTakeBack( offset_t at )
{
    if( state() != State::Released ) return false;
    takeBackTo_.store( at < 0 ? 0 : at, std::memory_order_seq_cst );
    return state() == State::Released;
}

bool twLiveTail::retake( offset_t at )
{
    // The position first (the worker and the pump read the state, then it).
    restartTo_.store( at, std::memory_order_seq_cst );
    int expect = (int)State::Released;
    if( !state_.compare_exchange_strong( expect, (int)State::Restart, std::memory_order_seq_cst ) )
        return false;
    takeBackTo_.store( -1, std::memory_order_seq_cst );
    takeBacks_.fetch_add( 1, std::memory_order_relaxed );
    return true;
}

bool twLiveTail::unretake()
{
    // Only with no position named: the worker renders nothing in that state
    // (renderBlockImpl() returns at once), so the buffer is as the claim left
    // it, and only the pump names one (this is the pump).
    if( restartTo_.load( std::memory_order_seq_cst ) >= 0 ) return false;
    int expect = (int)State::Restart;
    if( !state_.compare_exchange_strong( expect, (int)State::Complete, std::memory_order_seq_cst ) )
        return false;
    return true;
}

bool twLiveTail::pumpTake( int timeoutUs )
{
    // Dekker with renderBlock(): the pump stores the hold and THEN reads
    // busy_; the worker stores busy_ and THEN reads the hold (both seq_cst).
    // So either the worker sees the hold and renders nothing, or the pump
    // sees it busy and waits for its block to end.
    pumpHeld_.store( true, std::memory_order_seq_cst );
    if( !busy_.load( std::memory_order_seq_cst ) ) return true;
    const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds( timeoutUs );
    while( busy_.load( std::memory_order_seq_cst ) ) {
        if( std::chrono::steady_clock::now() >= until ) {
            pumpHeld_.store( false, std::memory_order_seq_cst );
            return false;
        }
        std::this_thread::yield();
    }
    return true;
}

bool twLiveTail::waitIdle( int timeoutMs ) const
{
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds( timeoutMs );
    for( ;; ) {
        // The worker sets busy_ and THEN re-reads the state (renderBlock()),
        // both seq_cst; a canceller stores the state and THEN reads busy_.
        // So either the worker sees the cancel and never starts, or the
        // canceller sees it busy and waits for the block to end.
        // QBX-485: nor while the PUMP holds it (it renders it at a seek).
        if( !busy_.load( std::memory_order_seq_cst ) && !pumpHeld_.load( std::memory_order_seq_cst ) &&
            state() != State::Running )
            return true;
        if( std::chrono::steady_clock::now() >= until ) return false;
        std::this_thread::sleep_for( std::chrono::microseconds( 200 ) );
    }
}

bool twLiveTail::handOff( offset_t start, const twLivePlan &planRef,
                          const twLiveRenderState &from, bool reposition )
{
    if( state() != State::Pending ) return false;
    const twLivePlan *plan = &planRef;
    // Whole blocks: the worker renders the plan's block, so every block the
    // pump asks for is either all there or not at all.
    const length_t b = plan->blockFrames > 0 ? plan->blockFrames : 1;
    cap_ = ( cap_ / b ) * b;
    rs_.adopt( plan );
    // QBX-481: the chain pre-roll's set, should a seek or a wrap restart the
    // tail (or this hand-off be one): the masked tracks.
    preMask_.assign( plan->tracks.size(), 0 );
    for( std::size_t ti = 0; ti < plan->tracks.size(); ++ti )
        preMask_[ti] = plan->masked( (int)ti ) ? 1 : 0;
    rerun_ = reposition;
    if( reposition ) restarts_.fetch_add( 1, std::memory_order_relaxed );
    // The masked tracks' frozen-input state goes with them (the slots line
    // up: `from` was adopted for this same plan).
    if( from.pageBase.size() == rs_.pageBase.size() )
        for( std::size_t ti = 0; ti < plan->tracks.size(); ++ti ) {
            if( !plan->masked( (int)ti ) ) continue;
            for( std::size_t k = 0; k < plan->tracks[ti].frozenInputs.size(); ++k ) {
                const std::size_t slot = rs_.pageBase[ti] + k;
                if( slot >= rs_.heldPages.size() || slot >= from.heldPages.size() ) continue;
                rs_.heldPages[slot]      = from.heldPages[slot];
                rs_.fadeFromOffset[slot] = from.fadeFromOffset[slot];
                rs_.fadeDone[slot]       = from.fadeDone[slot];
            }
        }
    silentRun_ = 0;
    start_.store( start, std::memory_order_release );
    written_.store( 0, std::memory_order_release );
    int expect = (int)State::Pending;
    return state_.compare_exchange_strong( expect, (int)State::Running, std::memory_order_seq_cst );
}

bool twLiveTail::renderBlock( const twLivePlan &plan )
{
    bool more = false;
    std::uint64_t n0 = 0, n1 = 0;
    {
        busy_.store( true, std::memory_order_seq_cst );
        struct Idle { std::atomic<bool> &b; ~Idle() { b.store( false, std::memory_order_seq_cst ); } } idle{ busy_ };
        // QBX-485: the pump holds the tail (it renders it itself at a seek).
        if( pumpHeld_.load( std::memory_order_seq_cst ) ) return false;
        n0   = framesRendered_.load( std::memory_order_relaxed );
        more = renderBlockImpl( plan );
        n1   = framesRendered_.load( std::memory_order_relaxed );
    }
    // TEST SEAM (QBX-481): the WORKER's pace - it widens the pre-render
    // window a seek or a wrap must land in. QBX-485: slept OUTSIDE the busy
    // window, so it slows the worker's throughput but never the pump's take
    // at a seek (a real heavy instrument's cost there is playback_test's
    // HeavyGen, charged to the clock), and not the pump's own render.
    if( const double pace = paceForTest(); pace > 0.0 && plan.sampleRate > 0 && n1 > n0 )
        std::this_thread::sleep_for( std::chrono::microseconds(
            (std::int64_t)( 1e6 * (double)( n1 - n0 ) / ( (double)plan.sampleRate * pace ) ) ) );
    return more;
}

bool twLiveTail::renderBlockImpl( const twLivePlan &plan )
{
    // QBX-481: A RESTART (a seek or a loop wrap while this worker still held
    // the members) IS MADE HERE, between two blocks, by the thread that
    // renders them: the buffer starts over at the position the pump named,
    // and the members are repositioned there (below). A newer request that
    // lands meanwhile is taken too, so the last seek wins.
    for( ;; ) {
        if( state() != State::Restart ) break;
        const offset_t to = restartTo_.exchange( -1, std::memory_order_seq_cst );
        if( to < 0 ) return false;   // held by the monitor: the pump names it
        silentRun_ = 0;
        rerun_     = true;
        capEnd_.store( false, std::memory_order_relaxed );
        silenceEnd_.store( false, std::memory_order_relaxed );
        written_.store( 0, std::memory_order_release );
        start_.store( to, std::memory_order_release );
        int expect = (int)State::Restart;
        if( !state_.compare_exchange_strong( expect, (int)State::Running, std::memory_order_seq_cst ) )
            return false;   // cancelled meanwhile
        restarts_.fetch_add( 1, std::memory_order_release );
        if( restartTo_.load( std::memory_order_seq_cst ) < 0 ) break;
        expect = (int)State::Running;
        state_.compare_exchange_strong( expect, (int)State::Restart, std::memory_order_seq_cst );
    }
    if( state() != State::Running ) return false;   // finished or cancelled
    const length_t blk = plan.blockFrames;
    // QBX-481: A RESTART (a seek or a loop wrap while the worker still held
    // the members) REPOSITIONS THEM HERE, on the thread that renders them, as
    // the pump repositions its own tracks at a seek (applyReposition()):
    // every insert forgets its continuity (so its first render below is its
    // reposition - a generator resets, chases and pre-rolls at its own
    // position), every line forgets the timeline it holds, and a chain that
    // needs it is pre-rolled over [start - K, start) first (inv. 24's
    // formula: own latency plus alignment, plus the masked parent's need).
    if( rerun_ && blk > 0 ) {
        rerun_ = false;
        const offset_t start = start_.load( std::memory_order_relaxed );
        std::int64_t K = 0;
        for( std::size_t ti = 0; ti < plan.tracks.size(); ++ti ) {
            if( !plan.masked( (int)ti ) ) continue;
            for( const std::shared_ptr<audio::twPluginSlotProcessor> &sp : plan.tracks[ti].inserts )
                if( sp ) sp->forgetContinuity();
            std::int64_t v = 0;
            for( int t = (int)ti; t >= 0 && plan.masked( t ); t = plan.tracks[(std::size_t)t].parent ) {
                v += (std::int64_t)plan.tracks[(std::size_t)t].ownLatency +
                     (std::int64_t)plan.tracks[(std::size_t)t].alignDelay;
                if( plan.tracks[(std::size_t)t].parent <= t ) break;
            }
            K = std::max( K, v );
        }
        for( std::size_t i = 0; i < plan.delayLineCount(); ++i ) {
            twLivePlan::DelayLine *l = plan.delayLine( i );
            if( l && plan.masked( l->track ) ) l->timeline = 0;
        }
        rs_.posMoves.clear();
        if( plan.sampleRate > 0 )
            K = std::min<std::int64_t>( K, (std::int64_t)plan.sampleRate *
                                               audio::twPluginSlotProcessor::kMaxPreRollSeconds );
        K = std::min<std::int64_t>( K, (std::int64_t)start );
        pre_          = K > 0;
        preFrom_      = start - (offset_t)( K > 0 ? K : 0 );
        prePos_       = preFrom_;
        prePass_      = 0;
        preRestarts0_ = audio::twPluginSlotProcessor::restartsHonoured();
    }
    if( pre_ && blk > 0 ) {
        const offset_t start = start_.load( std::memory_order_relaxed );
        const length_t pn = (length_t)std::min<offset_t>( (offset_t)blk, start - prePos_ );
        for( std::size_t i = 0; i < plan.tracks.size(); ++i )
            if( plan.masked( (int)i ) )
                twlive::renderLiveTrack( rs_, plan, (int)i, pn, prePos_, nullptr, 0, &preMask_ );
        prePos_ += (offset_t)pn;
        preFrames_.fetch_add( (std::uint64_t)pn, std::memory_order_relaxed );
        if( prePos_ >= start ) {
            // inv. 25 on the worker: a restart honoured inside the pre-roll
            // emptied a latent effect the earlier blocks filled - run it
            // again, twice at most.
            if( audio::twPluginSlotProcessor::restartsHonoured() != preRestarts0_ && prePass_ < 2 ) {
                ++prePass_;
                for( std::size_t ti = 0; ti < plan.tracks.size(); ++ti ) {
                    if( !plan.masked( (int)ti ) ) continue;
                    for( const std::shared_ptr<audio::twPluginSlotProcessor> &sp : plan.tracks[ti].inserts )
                        if( sp ) sp->forgetContinuity();
                }
                for( std::size_t i = 0; i < plan.delayLineCount(); ++i ) {
                    twLivePlan::DelayLine *l = plan.delayLine( i );
                    if( l && l->slot >= 0 && plan.masked( l->track ) ) l->timeline = 0;
                }
                prePos_       = preFrom_;
                preRestarts0_ = audio::twPluginSlotProcessor::restartsHonoured();
            } else {
                pre_ = false;
            }
        }
        return true;
    }
    const length_t w   = written_.load( std::memory_order_relaxed );
    if( blk <= 0 || w >= cap_ ) {
        int expect = (int)State::Running;
        if( state_.compare_exchange_strong( expect, (int)State::Complete ) )
            capEnd_.store( true, std::memory_order_relaxed );
        return false;
    }
    const length_t n   = std::min<length_t>( blk, cap_ - w );
    const offset_t pos = start_.load( std::memory_order_relaxed ) + (offset_t)w;

    // The departing tracks, children first (the plan's order), exactly as the
    // pump would have rendered them in this block.
    for( std::size_t i = 0; i < plan.tracks.size(); ++i )
        if( plan.masked( (int)i ) ) twlive::renderLiveTrack( rs_, plan, (int)i, n, pos );

    // Their sum, at the buffer's width, with the parent's own channel clamp.
    const std::size_t stride = plan.scratchStride();
    float peak = 0.0f;
    for( idx_t c = 0; c < channels_; ++c ) {
        float *d = buf_.data() + (std::size_t)c * (std::size_t)cap_ + (std::size_t)w;
        std::fill( d, d + n, 0.0f );
        for( int tt : plan.tailTracks ) {
            const twLiveTrackPlan &t = plan.tracks[(std::size_t)tt];
            const float *src = plan.scratch( tt, rs_.resultBuf[(std::size_t)tt] );
            if( !src ) continue;
            const idx_t sc = ( c < t.channels ) ? c : (idx_t)( t.channels - 1 );
            const float *s = src + (std::size_t)sc * stride;
            for( length_t i = 0; i < n; ++i ) d[i] += s[i];
        }
        for( length_t i = 0; i < n; ++i ) peak = std::max( peak, std::fabs( d[i] ) );
    }

    bool last = ( w + n >= cap_ );
    bool silentEnd = false;
    if( mayEndOnSilence_ ) {
        silentRun_ = ( peak < kSilence ) ? silentRun_ + n : 0;
        if( !last && silentRun_ >= silentFrames_ ) { last = true; silentEnd = true; }
    }
    // THE END AT THE CAP IS FADED, here, before the pump can read it: if the
    // re-summed page has not landed by then, the departing track goes out
    // under a fade, never with a step (never silence without a fade).
    if( last && !silentEnd && fade_ > 0 ) {
        const length_t f = std::min<length_t>( (length_t)fade_, n );
        for( idx_t c = 0; c < channels_; ++c ) {
            float *d = buf_.data() + (std::size_t)c * (std::size_t)cap_ + (std::size_t)( w + n - f );
            for( length_t i = 0; i < f; ++i ) d[i] *= (float)( f - 1 - i ) / (float)f;
        }
    }
    written_.store( w + n, std::memory_order_release );
    framesRendered_.fetch_add( (std::uint64_t)n, std::memory_order_relaxed );
    g_totalRendered.fetch_add( (std::uint64_t)n, std::memory_order_relaxed );
    if( last ) {
        int expect = (int)State::Running;
        if( state_.compare_exchange_strong( expect, (int)State::Complete ) ) {
            if( silentEnd ) silenceEnd_.store( true, std::memory_order_relaxed );
            else            capEnd_.store( true, std::memory_order_relaxed );
        }
        return false;
    }
    return true;
}

// ------------------------------------------------------------------ the worker

void twLiveTailWorker::start()
{
    if( running_.load( std::memory_order_acquire ) ) return;
    stopFlag_.store( false, std::memory_order_relaxed );
    waiter_.open();
    running_.store( true, std::memory_order_release );
    thread_ = std::thread( [this] { loop(); } );
}

void twLiveTailWorker::stop()
{
    if( running_.load( std::memory_order_acquire ) || thread_.joinable() ) {
        stopFlag_.store( true, std::memory_order_release );
        waiter_.wake();
        if( thread_.joinable() ) thread_.join();
        running_.store( false, std::memory_order_release );
        waiter_.close();
    }
    std::shared_ptr<twLiveWorkerJob>  job;
    std::shared_ptr<const twLivePlan> plan;
    {
        std::lock_guard<std::mutex> lk( m_ );
        job.swap( job_ );
        plan.swap( jobPlan_ );
    }
    if( job && !job->workerFinished() ) job->workerCancel();
}

void twLiveTailWorker::post( std::shared_ptr<twLiveWorkerJob> job,
                             std::shared_ptr<const twLivePlan> plan )
{
    {
        std::lock_guard<std::mutex> lk( m_ );
        job_.swap( job );       // the previous job and plan (if any) are
        jobPlan_.swap( plan );  // released below, outside the lock
        ++postSeq_;
    }
    if( job && job != job_ && !job->workerFinished() ) job->workerCancel();
    if( running_.load( std::memory_order_acquire ) ) waiter_.wake();
}

bool twLiveTailWorker::step()
{
    std::shared_ptr<twLiveWorkerJob>  job;
    std::shared_ptr<const twLivePlan> plan;
    std::uint64_t                     seq = 0;
    {
        std::lock_guard<std::mutex> lk( m_ );
        job  = job_;
        plan = jobPlan_;
        seq  = postSeq_;
    }
    if( !job || !plan ) return false;
    const std::uint64_t before = job->workerProgress();
    const bool more = job->workerStep( *plan );
    if( job->workerProgress() != before ) blocks_.fetch_add( 1, std::memory_order_relaxed );
    if( !more ) {
        // Let the job and its plan go (the plan's masked scratch was ours).
        std::shared_ptr<twLiveWorkerJob>  oldJob;
        std::shared_ptr<const twLivePlan> oldPlan;
        std::lock_guard<std::mutex> lk( m_ );
        // ...unless it was posted again since: QBX-481's restart re-posts
        // the same tail, and may do so between its step returning and this
        // lock.
        if( job_ == job && postSeq_ == seq ) {
            oldJob.swap( job_ );
            oldPlan.swap( jobPlan_ );
        }
    }
    return more;
}

int twLiveTailWorker::stepForTest( int blocks )
{
    twRtThreadGuard::markLiveThread();
    int n = 0;
    for( ; n < blocks; ++n ) {
        std::shared_ptr<twLiveWorkerJob> job;
        {
            std::lock_guard<std::mutex> lk( m_ );
            job = job_;
        }
        if( !job || !job->workerActive() ) break;
        const std::uint64_t before = job->workerProgress();
        step();
        if( job->workerProgress() == before ) break;
    }
    return n;
}

void twLiveTailWorker::loop()
{
    // A LIVE thread: it renders processors that are still live-owned, which
    // the ownership guard (plugins inv. 45) lets only a live thread do; and a
    // freeze reached from here answers silence rather than blocking (it never
    // should be: frozen inputs are read with getPageIfExists, as the pump does).
    twRtThreadGuard::markLiveThread();
    // ...and QT-FREE (docs/contracts/THREADING.md rule 1, QBX-305): nothing it
    // reaches may construct a QObject. The plugins, pages and delay lines it
    // touches are the pump's, which has the same rule.
    twQtFreeScope qtFree;
    while( !stopFlag_.load( std::memory_order_acquire ) ) {
        while( step() )
            if( stopFlag_.load( std::memory_order_acquire ) ) break;
        if( stopFlag_.load( std::memory_order_acquire ) ) break;
        waiter_.waitUntil( audio::MidiOutScheduler::hostNowNs() + kWorkerIdleNs );
    }
}
