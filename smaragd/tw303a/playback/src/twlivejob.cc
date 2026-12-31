#include "tw/playback/twlivejob.h"

#include <chrono>
#include <thread>

namespace {
std::atomic<long> g_jobs{ 0 };   // QBX-501: live jobs (the leak gate)
}

const char *twLiveDirectionName( twLiveDirection d )
{
    switch( d ) {
    case twLiveDirection::Arriving:  return "arriving";
    case twLiveDirection::Rechased:  return "rechased";
    case twLiveDirection::Departing: return "departing";
    }
    return "?";
}

bool twLiveJobMember::disjointFrom( const twLiveJobMember &o ) const
{
    for( const audio::twPluginSlotProcessor *a : res_ )
        for( const audio::twPluginSlotProcessor *b : o.res_ )
            if( a == b ) return false;
    return true;
}

twLiveJob::twLiveJob()
{
    g_jobs.fetch_add( 1, std::memory_order_relaxed );
    for( std::size_t i = 0; i < kMaxMembers; ++i ) memAt_[i].store( nullptr, std::memory_order_relaxed );
}

twLiveJob::twLiveJob( std::shared_ptr<twLiveJobMember> member )
    : fixed_( true )
{
    g_jobs.fetch_add( 1, std::memory_order_relaxed );
    for( std::size_t i = 0; i < kMaxMembers; ++i ) memAt_[i].store( nullptr, std::memory_order_relaxed );
    if( member ) {
        mem_[0] = std::move( member );
        memAt_[0].store( mem_[0].get(), std::memory_order_release );
        n_.store( 1, std::memory_order_release );
        handed_.store( 1, std::memory_order_relaxed );
    }
}

twLiveJob::~twLiveJob()
{
    delete slot_.exchange( nullptr, std::memory_order_acq_rel );
    g_jobs.fetch_sub( 1, std::memory_order_relaxed );
}

long twLiveJob::instancesForTest() { return g_jobs.load( std::memory_order_relaxed ); }

bool twLiveJob::handIn( std::shared_ptr<twLiveJobMember> m, std::shared_ptr<const twLivePlan> plan )
{
    if( fixed_ || !m || !plan || slotFull() ) return false;
    if( handed_.load( std::memory_order_relaxed ) >= kMaxMembers ) return false;
    HandIn *h  = new HandIn;
    h->member  = std::move( m );
    h->plan    = std::move( plan );
    h->stepsAt = steps_.load( std::memory_order_acquire );
    HandIn *expect = nullptr;
    if( !slot_.compare_exchange_strong( expect, h, std::memory_order_acq_rel ) ) {
        delete h;
        return false;
    }
    handed_.fetch_add( 1, std::memory_order_relaxed );
    return true;
}

std::unique_ptr<twLiveJob::HandIn> twLiveJob::reclaim()
{
    HandIn *h = slot_.exchange( nullptr, std::memory_order_acq_rel );
    if( h ) handed_.fetch_sub( 1, std::memory_order_relaxed );
    return std::unique_ptr<HandIn>( h );
}

bool twLiveJob::allFinished() const
{
    if( slotFull() ) return false;
    const std::size_t n = members();
    for( std::size_t i = 0; i < n; ++i ) {
        const twLiveJobMember *m = memAt_[i].load( std::memory_order_acquire );
        if( m && !m->memberFinished() ) return false;
    }
    return true;
}

bool twLiveJob::workerActive() const
{
    if( slotFull() ) return true;
    const std::size_t n = members();
    for( std::size_t i = 0; i < n; ++i ) {
        const twLiveJobMember *m = memAt_[i].load( std::memory_order_acquire );
        if( m && m->memberReady() ) return true;
    }
    return false;
}

void twLiveJob::workerCancel()
{
    std::unique_ptr<HandIn> h = reclaim();
    if( h && h->member ) h->member->memberCancel();
    const std::size_t n = members();
    for( std::size_t i = 0; i < n; ++i )
        if( twLiveJobMember *m = memAt_[i].load( std::memory_order_acquire ) ) m->memberCancel();
}

std::uint64_t twLiveJob::workerProgress() const
{
    std::uint64_t p = claims();
    const std::size_t n = members();
    for( std::size_t i = 0; i < n; ++i )
        if( const twLiveJobMember *m = memAt_[i].load( std::memory_order_acquire ) )
            p += m->memberProgress();
    return p;
}

// WORKER: at a step boundary, take the member waiting in the slot.
void twLiveJob::claim_()
{
    if( !slotFull() ) return;
    std::unique_ptr<HandIn> h( slot_.exchange( nullptr, std::memory_order_acq_rel ) );
    if( !h ) return;
    const std::size_t n = n_.load( std::memory_order_relaxed );
    if( n >= kMaxMembers || !h->member || !h->member->memberClaim() ) return;   // cancelled first: dropped
    const std::uint64_t lag = steps_.load( std::memory_order_relaxed ) - h->stepsAt;
    std::uint64_t mx = maxLag_.load( std::memory_order_relaxed );
    while( lag > mx && !maxLag_.compare_exchange_weak( mx, lag, std::memory_order_relaxed ) ) {}
    lagSum_.fetch_add( lag, std::memory_order_relaxed );
    mem_[n]  = std::move( h->member );
    plan_[n] = std::move( h->plan );
    memAt_[n].store( mem_[n].get(), std::memory_order_release );
    n_.store( n + 1, std::memory_order_release );
    claims_.fetch_add( 1, std::memory_order_relaxed );
}

bool twLiveJob::workerStep( const twLivePlan &posted )
{
    // THE TAIL WORKER'S INSTANCE: its one member is stepped whatever its
    // state, as the worker always stepped a tail (a step that finds nothing
    // to do answers "no more", and the worker lets the job go).
    if( fixed_ ) {
        twLiveJobMember *m = mem_[0].get();
        if( !m ) return false;
        bool nap = false;
        const bool more = m->memberStep( posted, nap );
        steps_.fetch_add( 1, std::memory_order_acq_rel );
        return more;
    }
    claim_();
    const std::size_t n = n_.load( std::memory_order_relaxed );
    bool napped = false;
    // O10's class order: Departing, Re-chased, Arriving.
    static const twLiveDirection kOrder[3] = { twLiveDirection::Departing, twLiveDirection::Rechased,
                                               twLiveDirection::Arriving };
    for( int c = 0; c < 3; ++c ) {
        const twLiveDirection cls = kOrder[c];
        std::size_t cand = 0;
        for( std::size_t i = 0; i < n; ++i )
            if( mem_[i] && mem_[i]->memberReady() && mem_[i]->direction() == cls ) ++cand;
        if( cand == 0 ) continue;
        for( std::size_t k = 0; k < n; ++k ) {
            const std::size_t i = ( rr_[c] + 1 + k ) % n;
            twLiveJobMember *m = mem_[i].get();
            if( !m || !m->memberReady() || m->direction() != cls ) continue;
            bool nap = false;
            (void)m->memberStep( *plan_[i], nap );
            if( nap ) { napped = true; continue; }
            rr_[c] = i;
            steps_.fetch_add( 1, std::memory_order_acq_rel );
            // THE CAPACITY STAMP: every other ready member that shares no
            // resource with the one just run waited for this worker only.
            for( std::size_t j = 0; j < n; ++j ) {
                twLiveJobMember *o = mem_[j].get();
                if( j != i && o && o->memberReady() && o->disjointFrom( *m ) )
                    o->disjoint_.fetch_add( 1, std::memory_order_relaxed );
            }
            return true;
        }
    }
    if( napped ) {
        // Every running member only waits ahead of the pump: a short nap,
        // outside every busy window.
        std::this_thread::sleep_for( std::chrono::microseconds( 200 ) );
        return true;
    }
    return slotFull();
}

bool twLiveJob::noteLate( const twLiveJobMember &m, std::uint64_t frames, MissAccount &acct )
{
    if( frames == 0 ) return false;
    const bool cap = m.disjointSteps() > 0;
    ( cap ? acct.capacity : acct.resource ).fetch_add( frames, std::memory_order_relaxed );
    acct.events.fetch_add( 1, std::memory_order_relaxed );
    return cap;
}
