#include "tw/playback/twlivetail.h"

#include "tw/core/twlog.h"
#include "tw/core/twqtfree.h"
#include "tw/devices/midi_out_scheduler.h"
#include "tw/graph/tw_freeze_context.h"
#include "tw/playback/twliveplan.h"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace {
std::atomic<length_t> g_capForTest{ 0 };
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

bool twLiveTail::waitIdle( int timeoutMs ) const
{
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds( timeoutMs );
    for( ;; ) {
        // The worker sets busy_ and THEN re-reads the state (renderBlock()),
        // both seq_cst; a canceller stores the state and THEN reads busy_.
        // So either the worker sees the cancel and never starts, or the
        // canceller sees it busy and waits for the block to end.
        if( !busy_.load( std::memory_order_seq_cst ) && state() != State::Running ) return true;
        if( std::chrono::steady_clock::now() >= until ) return false;
        std::this_thread::sleep_for( std::chrono::microseconds( 200 ) );
    }
}

bool twLiveTail::handOff( offset_t start, const twLivePlan &planRef,
                          const twLiveRenderState &from )
{
    if( state() != State::Pending ) return false;
    const twLivePlan *plan = &planRef;
    // Whole blocks: the worker renders the plan's block, so every block the
    // pump asks for is either all there or not at all.
    const length_t b = plan->blockFrames > 0 ? plan->blockFrames : 1;
    cap_ = ( cap_ / b ) * b;
    rs_.adopt( plan );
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
    busy_.store( true, std::memory_order_seq_cst );
    struct Idle { std::atomic<bool> &b; ~Idle() { b.store( false, std::memory_order_seq_cst ); } } idle{ busy_ };
    if( state() != State::Running ) return false;   // finished or cancelled
    const length_t w   = written_.load( std::memory_order_relaxed );
    const length_t blk = plan.blockFrames;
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
    }
    if( job && job != job_ && !job->workerFinished() ) job->workerCancel();
    if( running_.load( std::memory_order_acquire ) ) waiter_.wake();
}

bool twLiveTailWorker::step()
{
    std::shared_ptr<twLiveWorkerJob>  job;
    std::shared_ptr<const twLivePlan> plan;
    {
        std::lock_guard<std::mutex> lk( m_ );
        job  = job_;
        plan = jobPlan_;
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
        if( job_ == job ) {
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
