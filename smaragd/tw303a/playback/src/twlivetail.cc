#include "tw/playback/twlivetail.h"

#include "tw/core/twlog.h"
#include "tw/core/twqtfree.h"
#include "tw/devices/midi_out_scheduler.h"
#include "tw/graph/tw_freeze_context.h"
#include "tw/playback/twlivejoin.h"
#include "tw/playback/twliveplan.h"
#include "tw/plugins/twpluginslotproc.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>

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
    rec_.domain   = twLiveOutputRecord::Domain::Stream;
    rec_.channels = channels_;
    rec_.cap      = (std::size_t)cap_;
    rec_.buf      = buf_.empty() ? nullptr : buf_.data();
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
    // QBX-488: the job stops rendering what it was rendering for this tail;
    // its own processors' hand-back (the monitor's) waits for its block.
    abandonJoin();
}

void twLiveTail::abandonJoin()
{
    if( !joinAttached_.load( std::memory_order_seq_cst ) || joinGone_.load( std::memory_order_seq_cst ) )
        return;
    if( joinAbandoned_.exchange( true, std::memory_order_seq_cst ) ) return;
    for( const JoinRechase &e : joinRechase_ ) join_->dropRechase( e.e );
    for( const JoinRoot &r : joinRoots_ )
        for( const std::pair<int, int> &tj : r.sub )
            if( tj.second >= 0 ) join_->dropTrack( (std::size_t)tj.second );
}

void twLiveTail::attachJoin( std::shared_ptr<twLiveJoin> job, std::shared_ptr<const twLivePlan> jobPlan,
                             std::vector<JoinRechase> rechase, std::vector<JoinRoot> roots,
                             const twLivePlan &plan, std::vector<float> fadeOut, length_t fadeN,
                             bool pumpHeard, bool pumpFade )
{
    if( !job || state() != State::Pending ) return;
    if( !jobPlan ) roots.clear();
    if( rechase.empty() && roots.empty() ) return;
    join_      = std::move( job );
    joinPlan_  = std::move( jobPlan );
    joinRechase_ = std::move( rechase );
    joinRoots_   = std::move( roots );
    const std::size_t B = (std::size_t)std::max<length_t>( plan.blockFrames, 1 );
    joinWidest_ = 1;
    for( const JoinRechase &e : joinRechase_ )
        if( e.e < join_->rechases().size() )
            joinWidest_ = std::max<std::size_t>( joinWidest_, (std::size_t)join_->rechases()[e.e].channels );
    for( const JoinRoot &r : joinRoots_ )
        joinWidest_ = std::max<std::size_t>( joinWidest_, (std::size_t)std::max<idx_t>( join_->rootChannels( r.r ), 1 ) );
    joinScratch_.assign( ( joinRechase_.size() + joinRoots_.size() ) * joinWidest_ * B, 0.0f );
    joinFadeOut_ = std::move( fadeOut );
    joinFadeN_   = joinFadeOut_.empty() ? 0 : fadeN;
    joinRamp_.assign( joinRechase_.size() + joinRoots_.size(), 0u );
    // QBX-488: what the pump already played of the job's buffer: the tail
    // goes on from there - the same fade-in, not a second one.
    joinHeard_ = pumpHeard;
    joinFade_  = pumpHeard && pumpFade;
    for( std::size_t i = 0; i < joinRechase_.size(); ++i ) joinRamp_[i] = joinRechase_[i].ramp;
    for( std::size_t i = 0; i < joinRoots_.size(); ++i )
        joinRamp_[joinRechase_.size() + i] = joinRoots_[i].ramp;
    joinFadeOutDone_ = joinFadeN_ <= 0 || pumpHeard;
    // The tail's render state: the job's re-chased inserts are substituted
    // (the pass-through plus the job's block, or nothing), the job's tracks
    // are not rendered and their root's block is summed at its parent.
    rs_.subst.assign( joinRechase_.size(), twLiveRenderState::InsertSubst{} );
    for( std::size_t i = 0; i < joinRechase_.size(); ++i ) {
        twLiveRenderState::InsertSubst &sub = rs_.subst[i];
        sub.track    = joinRechase_[i].track;
        sub.slot     = joinRechase_[i].slot;
        sub.stride   = B;
        sub.render   = false;
        sub.rampDone = plan.fadeFrames;
        sub.rampN    = plan.fadeFrames;
    }
    rs_.joinMask.assign( plan.tracks.size(), 0 );
    rs_.joinBlk.assign( plan.tracks.size(), nullptr );
    rs_.joinStride = B;
    for( const JoinRoot &r : joinRoots_ )
        for( const std::pair<int, int> &tj : r.sub )
            if( tj.first >= 0 && (std::size_t)tj.first < rs_.joinMask.size() )
                rs_.joinMask[(std::size_t)tj.first] = 1;
    pumpAt_.store( -1, std::memory_order_release );
    joinGone_.store( false, std::memory_order_seq_cst );
    joinAbandoned_.store( false, std::memory_order_seq_cst );
    joinAttached_.store( true, std::memory_order_seq_cst );
}

bool twLiveTail::dropJoinForRestart()
{
    if( !joinHeld() ) return true;
    join_->cancel();
    if( !join_->idle() ) return false;
    // The job let go before its frontier: the processors' runs are its
    // unfinished ones, so they start over - the restart forgets and
    // re-positions every member anyway.
    for( const JoinRechase &e : joinRechase_ )
        if( e.e < join_->rechases().size() && join_->rechases()[e.e].proc )
            join_->rechases()[e.e].proc->forgetContinuity();
    for( twLiveRenderState::InsertSubst &sub : rs_.subst ) {
        sub.render   = true;
        sub.blk      = nullptr;
        sub.rampDone = sub.rampN;
    }
    std::fill( rs_.joinMask.begin(), rs_.joinMask.end(), 0 );
    std::fill( rs_.joinBlk.begin(), rs_.joinBlk.end(), nullptr );
    joinLateHandOvers_.fetch_add( 1, std::memory_order_relaxed );
    joinGone_.store( true, std::memory_order_seq_cst );
    return true;
}

void twLiveTail::joinHandOver( const twLivePlan &plan, offset_t pos, bool late )
{
    const std::uint32_t F = plan.fadeFrames;
    const offset_t      want = join_->want();
    const bool cancelled = join_->state() == twLiveJoin::State::Cancelled;
    for( std::size_t i = 0; i < joinRechase_.size() && i < rs_.subst.size(); ++i ) {
        twLiveRenderState::InsertSubst &sub = rs_.subst[i];
        // The fade-in still owed, finished on the tail's own render of it
        // (its contribution only), as the pump's hand-back does.
        sub.rampN = F;
        if( !joinHeard_ ) sub.rampDone = ( pos > want && F > 0 ) ? 0u : F;
        else              sub.rampDone = joinFade_ && i < joinRamp_.size() ? joinRamp_[i] : F;
        sub.render = true;
        sub.blk    = nullptr;
        if( cancelled ) {
            const std::size_t e = joinRechase_[i].e;
            if( e < join_->rechases().size() && join_->rechases()[e].proc )
                join_->rechases()[e].proc->forgetContinuity();
            sub.rampDone = 0;
        }
    }
    // The job's tracks: the tail renders them from here, their delay lines
    // carried from the plan the job rendered.
    if( joinPlan_ && joinPlan_.get() != &plan ) {
        for( std::size_t i = 0; i < plan.delayLineCount(); ++i ) {
            twLivePlan::DelayLine *to = plan.delayLine( i );
            if( !to || to->track < 0 || (std::size_t)to->track >= rs_.joinMask.size() ||
                !rs_.joinMask[(std::size_t)to->track] )
                continue;
            int jt = -1;
            for( const JoinRoot &r : joinRoots_ )
                for( const std::pair<int, int> &tj : r.sub )
                    if( tj.first == to->track ) jt = tj.second;
            const twLivePlan::DelayLine *from = jt >= 0 ? joinPlan_->findDelayLine( jt, to->slot ) : nullptr;
            twLivePlan::carryDelayLine( from, *to, plan.fadeFrames );
        }
    }
    if( cancelled )
        for( const JoinRoot &r : joinRoots_ )
            for( const std::pair<int, int> &tj : r.sub )
                if( tj.first >= 0 && (std::size_t)tj.first < plan.tracks.size() )
                    for( const std::shared_ptr<audio::twPluginSlotProcessor> &sp :
                         plan.tracks[(std::size_t)tj.first].inserts )
                        if( sp ) sp->forgetContinuity();
    std::fill( rs_.joinMask.begin(), rs_.joinMask.end(), 0 );
    std::fill( rs_.joinBlk.begin(), rs_.joinBlk.end(), nullptr );
    if( !joinHeard_ ) {
        joinHeard_ = true;
        joinGapFrames_.fetch_add( (std::uint64_t)std::max<offset_t>( 0, pos - want ),
                                  std::memory_order_relaxed );
        noteJoinHeard_( pos );   // QBX-537
    }
    joinHandOvers_.fetch_add( 1, std::memory_order_relaxed );
    if( late || cancelled ) joinLateHandOvers_.fetch_add( 1, std::memory_order_relaxed );
    joinGone_.store( true, std::memory_order_seq_cst );
    TW_LOGI( "playback", "[live] tail: the join worker hands its processors to the tail at %lld%s",
             (long long)pos, cancelled ? " (its job cancelled: they start over)"
                                       : late ? " (LATE: past its frontier)" : " (its frontier)" );
}

// QBX-537: the join part first heard here, past the join member's deadline,
// is a late point of the lane's account (inv. 29), as on the pump.
void twLiveTail::noteJoinHeard_( offset_t pos )
{
    const offset_t late = pos - join_->deadline();
    if( late <= 0 ) return;
    joinLateFrames_.fetch_add( (std::uint64_t)late, std::memory_order_relaxed );
    if( missAcct_ ) (void)twLiveJob::noteLate( *join_, (std::uint64_t)late, *missAcct_ );
}

bool twLiveTail::joinBlock( const twLivePlan &plan, offset_t pos, length_t n )
{
    twLiveJoin &j = *join_;
    for( twLiveRenderState::InsertSubst &sub : rs_.subst ) sub.blk = nullptr;
    std::fill( rs_.joinBlk.begin(), rs_.joinBlk.end(), nullptr );
    const twLiveJoin::State st = j.state();
    const std::size_t B = (std::size_t)std::max<length_t>( plan.blockFrames, 1 );
    const std::uint32_t F = plan.fadeFrames;
    if( st == twLiveJoin::State::Cancelled ) {
        // NEVER TWO RENDERERS: the job's worker may be inside a block.
        if( !j.idle() ) {
            joinWaited_ = true;
            return false;
        }
        joinHandOver( plan, pos, /*late=*/true );
        return true;
    }
    // QBX-501: a member still Pending (handed in, the worker not at its
    // claim yet) is running too: handed over here, the worker would claim
    // and render it with the tail - two renderers.
    const bool running = st == twLiveJoin::State::Running || st == twLiveJoin::State::Pending;
    const offset_t W = j.written();
    // THE JOB'S BUFFER, final below its frontier - while the job still runs
    // too, so the departing part comes in as early as for the pump.
    if( pos >= j.want() && pos + (offset_t)n <= W ) {
        bool all = true;
        const std::size_t nr = joinRechase_.size();
        // QBX-505 (plan 61 M6): through the RECORDS the hand-over passed,
        // below the frontier the job published (a Pending member's is its
        // `want`: nothing to read).
        const bool readable = st == twLiveJoin::State::Running || st == twLiveJoin::State::Complete;
        for( std::size_t i = 0; i < nr && all; ++i ) {
            float *dst = joinScratch_.data() + i * joinWidest_ * B;
            const twLiveOutputRecord *rec = joinRechase_[i].rec;
            const idx_t ch = joinRechase_[i].e < j.rechases().size() ? j.rechases()[joinRechase_[i].e].channels : 0;
            if( !readable || !rec ||
                rec->readAhead( pos, n, dst, B, ch, j.want(), j.written(), true ) != n )
                all = false;
        }
        for( std::size_t i = 0; i < joinRoots_.size() && all; ++i ) {
            float *dst = joinScratch_.data() + ( nr + i ) * joinWidest_ * B;
            const twLiveOutputRecord *rec = joinRoots_[i].rec;
            if( !readable || !rec ||
                rec->readAhead( pos, n, dst, B, j.rootChannels( joinRoots_[i].r ), j.want(),
                                j.written(), true ) != n )
                all = false;
        }
        if( all ) {
            joinFadeOutDone_ = true;
            if( !joinHeard_ ) {
                joinHeard_ = true;
                joinFade_  = pos > j.want() && F > 0;
                joinGapFrames_.fetch_add( (std::uint64_t)std::max<offset_t>( 0, pos - j.want() ),
                                          std::memory_order_relaxed );
                noteJoinHeard_( pos );   // QBX-537
                TW_LOGI( "playback", "[live] tail: the join worker's buffer sounds at %lld (%lld "
                         "frames after %lld)%s", (long long)pos, (long long)( pos - j.want() ),
                         (long long)j.want(), joinFade_ ? ", fading in" : "" );
            }
            for( std::size_t i = 0; i < nr + joinRoots_.size(); ++i ) {
                float *dst = joinScratch_.data() + i * joinWidest_ * B;
                const idx_t ch = i < nr ? j.rechases()[joinRechase_[i].e].channels
                                        : j.rootChannels( joinRoots_[i - nr].r );
                if( joinFade_ && joinRamp_[i] < F ) {
                    const std::uint32_t d0 = joinRamp_[i];
                    for( idx_t c = 0; c < ch; ++c ) {
                        float *x = dst + (std::size_t)c * B;
                        for( length_t k = 0; k < n && d0 + (std::uint32_t)k < F; ++k )
                            x[k] *= (float)( d0 + (std::uint32_t)k ) / (float)F;
                    }
                    joinRamp_[i] = (std::uint32_t)std::min<std::uint64_t>( F, (std::uint64_t)d0 + (std::uint64_t)n );
                }
                if( i < nr ) {
                    rs_.subst[i].blk    = dst;
                    rs_.subst[i].stride = B;
                } else {
                    const int tt = joinRoots_[i - nr].track;
                    if( tt >= 0 && (std::size_t)tt < rs_.joinBlk.size() ) rs_.joinBlk[(std::size_t)tt] = dst;
                }
            }
            return true;
        }
    }
    if( running ) {
        // AHEAD ENOUGH: the pump has the blocks before this in hand (up to
        // kJoinAheadBlocks past its own; once the buffer sounds, two - the
        // run-out rule's): wait for the job, so its part comes in as early as
        // the job allows and, once in, never drops a block. Short of that the
        // pump would run out of the tail: render without it (counted).
        const offset_t pp = std::max<offset_t>( pumpAt_.load( std::memory_order_acquire ),
                                                start_.load( std::memory_order_relaxed ) );
        const offset_t ahead = joinHeard_ ? 2 : (offset_t)kJoinAheadBlocks;
        if( pos >= pp + ahead * (offset_t)B ) {
            joinWaits_.fetch_add( 1, std::memory_order_relaxed );
            joinWaited_ = true;
            return false;
        }
        // THE FADE-OUT the pump would have played at the job's start: what
        // each re-chased generator was sounding, faded to nothing.
        if( !joinFadeOutDone_ && pos == j.want() && joinFadeN_ > 0 ) {
            std::size_t off = 0;
            for( std::size_t i = 0; i < joinRechase_.size() && i < rs_.subst.size(); ++i ) {
                if( !joinRechase_[i].fade || joinRechase_[i].e >= j.rechases().size() ) continue;
                const idx_t ch = j.rechases()[joinRechase_[i].e].channels;
                float *dst = joinScratch_.data() + i * joinWidest_ * B;
                std::fill( dst, dst + joinWidest_ * B, 0.0f );
                for( idx_t c = 0; c < ch; ++c )
                    for( length_t k = 0; k < joinFadeN_ && (std::size_t)k < B; ++k )
                        dst[(std::size_t)c * B + (std::size_t)k] =
                            joinFadeOut_[off + (std::size_t)c * (std::size_t)joinFadeN_ + (std::size_t)k] *
                            ( 1.0f - (float)k / (float)joinFadeN_ );
                off += (std::size_t)ch * (std::size_t)joinFadeN_;
                rs_.subst[i].blk    = dst;
                rs_.subst[i].stride = B;
            }
        }
        joinFadeOutDone_ = true;
        joinSilentBlocks_.fetch_add( 1, std::memory_order_relaxed );
        // A block dropped after the buffer sounded: it fades in again.
        if( joinHeard_ ) {
            joinFade_ = F > 0;
            std::fill( joinRamp_.begin(), joinRamp_.end(), 0u );
        }
        return true;
    }
    joinFadeOutDone_ = true;
    if( pos < j.want() ) return true;   // before the job's start: nothing of it (never reached)
    // THE HAND-OVER at the job's frontier (or past it, late).
    joinHandOver( plan, pos, /*late=*/pos != W || j.gaveUp() );
    return true;
}

bool twLiveTail::claimForHandBack()
{
    // QBX-485: a seek the monitor was told of and the pump has not made yet
    // holds the members where they are (dropped by the pump's restart).
    if( seekHold_.load( std::memory_order_seq_cst ) ) return state() == State::Cancelled;
    // QBX-487: and a wrap the pump sees coming, likewise.
    if( wrapHold_.load( std::memory_order_seq_cst ) ) return state() == State::Cancelled;
    // QBX-506 (plan 61 M7): only a DEPARTING member goes to the freeze side
    // through the claim; any other direction is the pump's to take back.
    if( direction() != twLiveDirection::Departing ) return state() == State::Cancelled;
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

// ---------------------------------------------- the waits' test seams (QBX-498)
//
// Plan 61 §3.4: the interleaving sweep parks a worker INSIDE its block and runs
// the pump's wake on a second thread. It releases the worker when the wake
// returns or reports itself blocked on it - blockedWaits, counted inside the
// two real waiting loops below. With the waits UNBOUNDED the wake then waits
// until the worker's block ends, never by timing out (up to the sweep's 2 s
// hang limit, past which the wait gives up and counts a hang); a forced
// timeout makes a chosen wait take its timeout path at once, so both outcomes
// are deterministic cells. The product's budgets are unchanged: nothing here
// acts until a test sets it.
namespace {
std::atomic<bool>          g_unboundedWaits{ false };
std::atomic<int>           g_forceTimeoutAt{ 0 };
std::atomic<std::uint64_t> g_blockedWaits{ 0 };
std::atomic<std::uint64_t> g_forcedTimeouts{ 0 };
std::atomic<std::uint64_t> g_waitTimeouts{ 0 };
std::atomic<std::uint64_t> g_waitHangs{ 0 };
constexpr int kWaitHangLimitMs = 2000;

// A wait that found the worker busy: counted, and true when it is the one a
// test forced to time out.
bool noteBlockedWait()
{
    g_blockedWaits.fetch_add( 1, std::memory_order_seq_cst );
    int n = g_forceTimeoutAt.load( std::memory_order_seq_cst );
    while( n > 0 )
        if( g_forceTimeoutAt.compare_exchange_weak( n, n - 1, std::memory_order_seq_cst ) ) {
            if( n == 1 ) {
                g_forcedTimeouts.fetch_add( 1, std::memory_order_relaxed );
                return true;
            }
            return false;
        }
    return false;
}

std::chrono::steady_clock::time_point waitDeadline( std::chrono::microseconds budget )
{
    if( g_unboundedWaits.load( std::memory_order_relaxed ) )
        budget = std::chrono::milliseconds( kWaitHangLimitMs );
    return std::chrono::steady_clock::now() + budget;
}

void noteWaitExpired()
{
    if( g_unboundedWaits.load( std::memory_order_relaxed ) )
        g_waitHangs.fetch_add( 1, std::memory_order_relaxed );
    else
        g_waitTimeouts.fetch_add( 1, std::memory_order_relaxed );
}
}  // namespace

void twLiveTail::setUnboundedWaitsForTest( bool on ) { g_unboundedWaits.store( on ); }
void twLiveTail::forceWaitTimeoutForTest( int nth ) { g_forceTimeoutAt.store( nth ); }
std::uint64_t twLiveTail::blockedWaitsForTest() { return g_blockedWaits.load( std::memory_order_seq_cst ); }
std::uint64_t twLiveTail::forcedTimeoutsForTest() { return g_forcedTimeouts.load(); }
std::uint64_t twLiveTail::waitTimeoutsForTest() { return g_waitTimeouts.load(); }
std::uint64_t twLiveTail::waitHangsForTest() { return g_waitHangs.load(); }
void twLiveTail::resetWaitCountersForTest()
{
    g_forceTimeoutAt.store( 0 );
    g_blockedWaits.store( 0 );
    g_forcedTimeouts.store( 0 );
    g_waitTimeouts.store( 0 );
    g_waitHangs.store( 0 );
}

bool twLiveTail::pumpTake( int timeoutUs )
{
    // Dekker with renderBlock(): the pump stores the hold and THEN reads
    // busy_; the worker stores busy_ and THEN reads the hold (both seq_cst).
    // So either the worker sees the hold and renders nothing, or the pump
    // sees it busy and waits for its block to end.
    pumpHeld_.store( true, std::memory_order_seq_cst );
    if( !busy_.load( std::memory_order_seq_cst ) ) return true;
    if( noteBlockedWait() ) {   // QBX-498 test seam: a forced timeout
        pumpHeld_.store( false, std::memory_order_seq_cst );
        return false;
    }
    const auto until = waitDeadline( std::chrono::microseconds( timeoutUs ) );
    while( busy_.load( std::memory_order_seq_cst ) ) {
        if( std::chrono::steady_clock::now() >= until ) {
            noteWaitExpired();
            pumpHeld_.store( false, std::memory_order_seq_cst );
            return false;
        }
        std::this_thread::yield();
    }
    return true;
}

twLiveTail::AdoptWait twLiveTail::pumpAwaitBlockEnd( std::atomic<std::uint64_t> &waits )
{
    if( !busy_.load( std::memory_order_seq_cst ) ) return AdoptWait::Idle;
    waits.fetch_add( 1, std::memory_order_seq_cst );
    // QBX-498's seam: a counted wait (the sweep's park releases the worker
    // on it). No forced timeout here: going on while the worker renders is
    // the backstop failing, not a path a cell should be made to take.
    g_blockedWaits.fetch_add( 1, std::memory_order_seq_cst );
    const bool unbounded = g_unboundedWaits.load( std::memory_order_relaxed );
    const auto until     = waitDeadline( std::chrono::microseconds( 0 ) );
    for( int spin = 0; busy_.load( std::memory_order_seq_cst ); ++spin ) {
        if( unbounded ? std::chrono::steady_clock::now() >= until : spin >= kAdoptWaitSpins ) {
            noteWaitExpired();
            return AdoptWait::Expired;
        }
        std::this_thread::yield();
    }
    return AdoptWait::Ended;
}

bool twLiveTail::waitIdle( int timeoutMs ) const
{
    auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds( timeoutMs );
    bool blocked = false;   // QBX-498 test seam: counted once per wait that waits
    for( ;; ) {
        // The worker sets busy_ and THEN re-reads the state (renderBlock()),
        // both seq_cst; a canceller stores the state and THEN reads busy_.
        // So either the worker sees the cancel and never starts, or the
        // canceller sees it busy and waits for the block to end.
        // QBX-485: nor while the PUMP holds it (it renders it at a seek).
        // QBX-488: nor while the JOIN worker may still render a processor of
        // this tail (a job it played, abandoned when the tail ended: the
        // job's block in flight is awaited).
        const bool jobClear = !joinHeld() ||
                              ( joinAbandoned_.load( std::memory_order_seq_cst ) && !join_->inBlock() );
        if( !busy_.load( std::memory_order_seq_cst ) && !pumpHeld_.load( std::memory_order_seq_cst ) &&
            state() != State::Running && jobClear )
            return true;
        if( !blocked ) {
            blocked = true;
            if( noteBlockedWait() ) return false;
            until = waitDeadline( std::chrono::milliseconds( timeoutMs ) );
        }
        if( std::chrono::steady_clock::now() >= until ) {
            noteWaitExpired();
            return false;
        }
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
    // QBX-505: the record holds at most a run (cap_, whole blocks); the sum
    // of a block is assembled in blk_ and then written.
    rec_.cap = (std::size_t)cap_;
    if( rec_.cap == 0 ) rec_.buf = nullptr;
    blk_.assign( (std::size_t)channels_ * (std::size_t)b, 0.0f );
    blkPtrs_.assign( (std::size_t)channels_, nullptr );
    rs_.adopt( plan );
    // QBX-481: the chain pre-roll's set, should a seek or a wrap restart the
    // tail (or this hand-off be one): the masked tracks.
    preMask_.assign( plan->tracks.size(), 0 );
    for( std::size_t ti = 0; ti < plan->tracks.size(); ++ti )
        preMask_[ti] = plan->isTailMember( (int)ti ) ? 1 : 0;
    // QBX-506 (plan 61 M7): THE MEMBER'S FIELDS. The resources it holds are
    // the masked tracks' processors; it is released at `start`; and the
    // hand-off is its DIRECTION CHANGE - the members leave the pump for the
    // freeze side, which only a Departing member reaches (claimForHandBack()).
    res_.clear();
    for( std::size_t ti = 0; ti < plan->tracks.size(); ++ti )
        if( preMask_[ti] )
            for( const std::shared_ptr<audio::twPluginSlotProcessor> &sp : plan->tracks[ti].inserts )
                if( sp ) res_.push_back( sp.get() );
    setRelease( start );
    setDeadline( start );
    setDirection( twLiveDirection::Departing );
    rerun_ = reposition;
    if( reposition ) restarts_.fetch_add( 1, std::memory_order_relaxed );
    // The masked tracks' frozen-input state goes with them (the slots line
    // up: `from` was adopted for this same plan).
    if( from.pageBase.size() == rs_.pageBase.size() )
        for( std::size_t ti = 0; ti < plan->tracks.size(); ++ti ) {
            if( !plan->isTailMember( (int)ti ) ) continue;
            for( std::size_t k = 0; k < plan->tracks[ti].frozenInputs.size(); ++k ) {
                const std::size_t slot = rs_.pageBase[ti] + k;
                if( slot >= rs_.heldPages.size() || slot >= from.heldPages.size() ) continue;
                rs_.heldPages[slot]      = from.heldPages[slot];
                rs_.fadeFromOffset[slot] = from.fadeFromOffset[slot];
                rs_.fadeDone[slot]       = from.fadeDone[slot];
            }
        }
    silentRun_ = 0;
    rec_.restartAt( start );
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
    // QBX-488: waiting for the join worker (or the pump to need the next
    // block): a short nap, outside the busy window, instead of a spin.
    if( joinWaited_ ) std::this_thread::sleep_for( std::chrono::microseconds( 200 ) );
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
        rec_.restartAt( to );   // QBX-505: a new run of the record, at `to`
        setRelease( to );       // QBX-506: released again there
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
    joinWaited_ = false;
    // QBX-488: a restart (a seek or a wrap) ends the job the tail was
    // playing - the seek cancels it (inv. 29) - and repositions the
    // processors here with every member, once the job's worker has let go
    // of them; until then nothing is rendered (never two renderers).
    if( rerun_ && blk > 0 && joinHeld() && !dropJoinForRestart() ) {
        joinWaited_ = true;
        return true;
    }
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
            if( !plan.isTailMember( (int)ti ) ) continue;
            for( const std::shared_ptr<audio::twPluginSlotProcessor> &sp : plan.tracks[ti].inserts )
                if( sp ) sp->forgetContinuity();
            std::int64_t v = 0;
            for( int t = (int)ti; t >= 0 && plan.isTailMember( t ); t = plan.tracks[(std::size_t)t].parent ) {
                v += (std::int64_t)plan.tracks[(std::size_t)t].ownLatency +
                     (std::int64_t)plan.tracks[(std::size_t)t].alignDelay;
                if( plan.tracks[(std::size_t)t].parent <= t ) break;
            }
            K = std::max( K, v );
        }
        for( std::size_t i = 0; i < plan.delayLineCount(); ++i ) {
            twLivePlan::DelayLine *l = plan.delayLine( i );
            if( l && plan.isTailMember( l->track ) ) l->leaveTimeline();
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
            if( plan.isTailMember( (int)i ) )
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
                    if( !plan.isTailMember( (int)ti ) ) continue;
                    for( const std::shared_ptr<audio::twPluginSlotProcessor> &sp : plan.tracks[ti].inserts )
                        if( sp ) sp->forgetContinuity();
                }
                for( std::size_t i = 0; i < plan.delayLineCount(); ++i ) {
                    twLivePlan::DelayLine *l = plan.delayLine( i );
                    if( l && l->slot >= 0 && plan.isTailMember( l->track ) ) l->leaveTimeline();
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
        abandonJoin();   // QBX-488: complete with the job's processors still its
        return false;
    }
    const length_t n   = std::min<length_t>( blk, cap_ - w );
    const offset_t pos = start_.load( std::memory_order_relaxed ) + (offset_t)w;

    // QBX-488: the join worker's part of this block (its buffer, nothing, or
    // the hand-over of its processors to this tail) - or wait for it.
    if( joinHeld() && !joinAbandoned_.load( std::memory_order_seq_cst ) &&
        !joinBlock( plan, pos, n ) )
        return true;

    // The departing tracks, children first (the plan's order), exactly as the
    // pump would have rendered them in this block. QBX-488: not a track the
    // join worker still renders (its root's block is summed at its parent).
    for( std::size_t i = 0; i < plan.tracks.size(); ++i )
        if( plan.isTailMember( (int)i ) && !( i < rs_.joinMask.size() && rs_.joinMask[i] ) )
            twlive::renderLiveTrack( rs_, plan, (int)i, n, pos );

    // Their sum, at the buffer's width, with the parent's own channel clamp.
    // QBX-505: assembled in the block, then written into the record at the
    // block's position (its frontier: pos).
    const std::size_t stride = plan.scratchStride();
    const std::size_t bs     = (std::size_t)blk;
    float peak = 0.0f;
    for( idx_t c = 0; c < channels_; ++c ) {
        float *d = blk_.data() + (std::size_t)c * bs;
        std::fill( d, d + n, 0.0f );
        for( int tt : plan.tailTracks ) {
            const twLiveTrackPlan &t = plan.tracks[(std::size_t)tt];
            // QBX-488: a departing track the join worker still renders is
            // its block (null: nothing yet).
            const bool joined = (std::size_t)tt < rs_.joinMask.size() && rs_.joinMask[(std::size_t)tt];
            const float *src = joined ? rs_.joinBlk[(std::size_t)tt]
                                      : plan.scratch( tt, rs_.resultBuf[(std::size_t)tt] );
            if( !src ) continue;
            const idx_t sc = ( c < t.channels ) ? c : (idx_t)( t.channels - 1 );
            const float *s = src + (std::size_t)sc * ( joined ? rs_.joinStride : stride );
            for( length_t i = 0; i < n; ++i ) d[i] += s[i];
        }
        for( length_t i = 0; i < n; ++i ) peak = std::max( peak, std::fabs( d[i] ) );
    }

    bool last = ( w + n >= cap_ );
    bool silentEnd = false;
    if( mayEndOnSilence_ && !joinHeld() ) {
        silentRun_ = ( peak < kSilence ) ? silentRun_ + n : 0;
        if( !last && silentRun_ >= silentFrames_ ) { last = true; silentEnd = true; }
    }
    // THE END AT THE CAP IS FADED, here, before the pump can read it: if the
    // re-summed page has not landed by then, the departing track goes out
    // under a fade, never with a step (never silence without a fade).
    if( last && !silentEnd && fade_ > 0 ) {
        const length_t f = std::min<length_t>( (length_t)fade_, n );
        for( idx_t c = 0; c < channels_; ++c ) {
            float *d = blk_.data() + (std::size_t)c * bs + (std::size_t)( n - f );
            for( length_t i = 0; i < f; ++i ) d[i] *= (float)( f - 1 - i ) / (float)f;
        }
    }
    for( idx_t c = 0; c < channels_; ++c )
        blkPtrs_[(std::size_t)c] = blk_.data() + (std::size_t)c * bs;
    rec_.write( blkPtrs_.data(), channels_, n );
    written_.store( w + n, std::memory_order_release );
    framesRendered_.fetch_add( (std::uint64_t)n, std::memory_order_relaxed );
    g_totalRendered.fetch_add( (std::uint64_t)n, std::memory_order_relaxed );
    if( last ) {
        int expect = (int)State::Running;
        if( state_.compare_exchange_strong( expect, (int)State::Complete ) ) {
            if( silentEnd ) silenceEnd_.store( true, std::memory_order_relaxed );
            else            capEnd_.store( true, std::memory_order_relaxed );
        }
        abandonJoin();   // QBX-488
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

bool twLiveTailWorker::idleStepForTest()
{
    twRtThreadGuard::markLiveThread();
    (void)step();
    std::lock_guard<std::mutex> lk( m_ );
    return (bool)job_;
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
