#include "tw/playback/twliverecord.h"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <utility>
#include <vector>

// --- QBX-502 (plan 61 M4): the live output record ---------------------------

void twLiveOutputRecord::write( const float *const *src, idx_t nch, length_t n )
{
    if( !buf || cap == 0 || n <= 0 ) return;
    const std::size_t nn = (std::size_t)n;
    nch = std::min<idx_t>( nch, channels );
    const std::size_t w0 = at( frontier );
    for( idx_t c = 0; c < nch; ++c ) {
        float       *ring = channel( c );
        const float *x    = src[c];
        std::size_t  w    = w0;
        for( std::size_t i = 0; i < nn; ++i ) {
            ring[w] = x ? x[i] : 0.0f;
            if( ++w == cap ) w = 0;
        }
    }
    frontier += (offset_t)n;
    floor     = std::max<offset_t>( floor, frontier - (offset_t)cap );
    timeline  = std::min<std::uint64_t>( (std::uint64_t)cap, timeline + nn );
}

void twLiveOutputRecord::readStream( const twLiveStreamTap &tap, float *const *io, idx_t nch,
                                     offset_t at0, length_t frames, offset_t heldFrom ) const
{
    if( !buf || cap == 0 || frames <= 0 ) return;
    const std::size_t n = (std::size_t)frames;
    nch = std::min<idx_t>( nch, channels );
    // The fade's old tap is read only while the ring still holds it.
    const bool fadeTap = tap.fadeDone < tap.fadeLen &&
                         (std::size_t)tap.fadeFromDelay + n <= cap;
    const bool fadeIn  = tap.validFrom > 0 && tap.fadeLen > 0 &&
                         tap.run < tap.validFrom + tap.fadeLen;
    // QBX-493: A RECORD READS ONLY FRAMES IT WAS WRITTEN. Frame i reads index
    // at0 + i - delay, which exists iff it is not below `heldFrom` - i.e.
    // delay <= hb + i, with hb the frames held before the block. Anything
    // older is silence, and its ring memory is never touched - so a ring
    // needs no zero-fill (finalize() takes it from the pool as it is) and a
    // ring moved out of a record leaves nothing readable. Every index read
    // is below the frontier (O3): at0 + i < at0 + n.
    const std::uint64_t hb = (std::uint64_t)( at0 - heldFrom );
    for( idx_t c = 0; c < nch; ++c ) {
        const float *ring = channel( c );
        float       *x    = io[c];
        std::size_t r = at( at0 - (offset_t)tap.delay );
        std::size_t o = fadeTap ? at( at0 - (offset_t)tap.fadeFromDelay ) : 0u;
        for( std::size_t i = 0; i < n; ++i ) {
            float v = (std::uint64_t)tap.delay <= hb + i ? ring[r] : 0.0f;
            if( fadeIn ) {
                const std::uint64_t g = tap.run + i;
                if( g < tap.validFrom ) v = 0.0f;
                else if( g < tap.validFrom + tap.fadeLen )
                    v *= (float)( g - tap.validFrom ) / (float)tap.fadeLen;
            }
            if( fadeTap && tap.fadeDone + i < tap.fadeLen ) {
                // o + t(n - o): two equal taps blend to exactly the tap.
                const float old = (std::uint64_t)tap.fadeFromDelay <= hb + i ? ring[o] : 0.0f;
                const float t = (float)( tap.fadeDone + i ) / (float)tap.fadeLen;
                v = old + t * ( v - old );
            }
            x[i] = v;
            if( ++r == cap ) r = 0;
            if( fadeTap && ++o == cap ) o = 0;
        }
    }
}

void twLiveOutputRecord::streamStep( twLiveStreamTap &tap, float *const *io, idx_t nch,
                                     length_t frames )
{
    if( !buf || cap == 0 || frames <= 0 ) return;
    const std::size_t n        = (std::size_t)frames;
    const offset_t    at0      = frontier;
    const offset_t    heldFrom = floor;
    write( io, nch, frames );
    readStream( tap, io, nch, at0, frames, heldFrom );
    tap.run += n;
    if( tap.fadeDone < tap.fadeLen )
        tap.fadeDone = (std::uint32_t)std::min<std::size_t>( tap.fadeLen, tap.fadeDone + n );
}

length_t twLiveOutputRecord::timelineFrames() const
{
    if( !buf || cap == 0 ) return 0;
    return (length_t)std::min<std::uint64_t>( timeline, (std::uint64_t)cap );
}

void twLiveOutputRecord::readBack( sample_t *const *dst, idx_t nch, length_t back,
                                   length_t n ) const
{
    for( idx_t c = 0; c < nch; ++c ) {
        sample_t *d = dst[c];
        if( !d ) continue;
        if( c >= channels || !buf || cap == 0 || back <= 0 || (std::size_t)back > cap ) {
            std::fill( d, d + n, 0.0f );
            continue;
        }
        const float *ring = channel( c );
        // QBX-493: a frame older than what the record holds for this
        // timeline is silence and its ring memory is not read (a pooled ring
        // is not zero-filled). O3: index frontier - back + i < frontier.
        const std::uint64_t tl = std::min<std::uint64_t>( timeline, (std::uint64_t)cap );
        std::size_t r = at( frontier - (offset_t)back );
        for( length_t i = 0; i < n; ++i ) {
            const std::uint64_t age = (std::uint64_t)( back - i );
            d[i] = age <= tl ? ring[r] : 0.0f;
            if( ++r == cap ) r = 0;
        }
    }
}

length_t twLiveOutputRecord::readMaterial( offset_t m, length_t n, float *const *dst,
                                           idx_t nch ) const
{
    if( n <= 0 ) return 0;
    // O6: [floor, frontier) is what is held; everything else is MISSING.
    const offset_t lo = std::max<offset_t>( m, floor );
    const offset_t hi = std::min<offset_t>( m + (offset_t)n, frontier );
    const length_t present = ( buf && cap > 0 && hi > lo ) ? (length_t)( hi - lo ) : 0;
    for( idx_t c = 0; c < nch; ++c ) {
        float *d = dst[c];
        if( !d ) continue;
        std::fill( d, d + n, 0.0f );
        if( present == 0 || c >= channels ) continue;
        const float *ring = channel( c );
        std::size_t r = at( lo );
        for( offset_t k = lo; k < hi; ++k ) {
            d[(std::size_t)( k - m )] = ring[r];
            if( ++r == cap ) r = 0;
        }
    }
    return n - present;
}

length_t twLiveOutputRecord::heldAhead( offset_t idx, length_t n, offset_t lo, offset_t hi ) const
{
    if( !buf || cap == 0 || n <= 0 ) return 0;
    // O3: below the frontier the writer published, never at or after it; and
    // not an index the ring has lapped since.
    if( idx < lo || idx < hi - (offset_t)cap || idx >= hi ) return 0;
    return (length_t)std::min<offset_t>( (offset_t)n, hi - idx );
}

length_t twLiveOutputRecord::readAhead( offset_t idx, length_t n, float *dst, std::size_t stride,
                                        idx_t nch, offset_t lo, offset_t hi, bool whole ) const
{
    const length_t k = heldAhead( idx, n, lo, hi );
    if( k <= 0 || !dst || ( whole && k < n ) ) return 0;
    nch = std::min<idx_t>( nch, channels );
    const std::size_t a     = at( idx );
    const std::size_t first = std::min<std::size_t>( (std::size_t)k, cap - a );
    for( idx_t c = 0; c < nch; ++c ) {
        const float *ring = channel( c );
        float       *d    = dst + (std::size_t)c * stride;
        std::copy( ring + a, ring + a + first, d );
        if( first < (std::size_t)k ) std::copy( ring, ring + ( (std::size_t)k - first ), d + first );
    }
    return k;
}

// --- QBX-493: the delay rings' pool -----------------------------------------

namespace {
struct RingPoolState {
    std::mutex mu;
    std::vector<std::pair<std::size_t, float *> > free;   // (floats, buffer)
    std::size_t floats = 0;
    std::atomic<std::uint64_t> allocs{ 0 }, reuses{ 0 }, returns{ 0 }, frees{ 0 };
    RingPoolState() { free.reserve( 512 ); }
};
// Never destroyed: a plan may outlive static destruction order.
RingPoolState &ringPool()
{
    static RingPoolState *p = new RingPoolState();
    return *p;
}
}  // namespace

void twLiveRingPool::Give::operator()( float *p ) const
{
    if( !p ) return;
    RingPoolState &rp = ringPool();
    {
        std::unique_lock<std::mutex> lock( rp.mu, std::try_to_lock );
        if( lock.owns_lock() && rp.floats + floats <= kMaxPooledFloats &&
            rp.free.size() < rp.free.capacity() ) {
            rp.free.emplace_back( floats, p );
            rp.floats += floats;
            rp.returns.fetch_add( 1, std::memory_order_relaxed );
            return;
        }
    }
    rp.frees.fetch_add( 1, std::memory_order_relaxed );
    delete[] p;
}

twLiveRingPool::Ring twLiveRingPool::take( std::size_t floats )
{
    if( floats == 0 ) return Ring( nullptr, Give{ 0 } );
    RingPoolState &rp = ringPool();
    {
        std::lock_guard<std::mutex> lock( rp.mu );
        for( std::size_t i = rp.free.size(); i-- > 0; ) {
            if( rp.free[i].first != floats ) continue;
            float *p = rp.free[i].second;
            rp.free[i] = rp.free.back();
            rp.free.pop_back();
            rp.floats -= floats;
            rp.reuses.fetch_add( 1, std::memory_order_relaxed );
            return Ring( p, Give{ floats } );
        }
    }
    rp.allocs.fetch_add( 1, std::memory_order_relaxed );
    return Ring( new float[floats], Give{ floats } );   // uninitialised, by design
}

std::uint64_t twLiveRingPool::allocs()  { return ringPool().allocs.load( std::memory_order_relaxed ); }
std::uint64_t twLiveRingPool::reuses()  { return ringPool().reuses.load( std::memory_order_relaxed ); }
std::uint64_t twLiveRingPool::returns() { return ringPool().returns.load( std::memory_order_relaxed ); }
std::uint64_t twLiveRingPool::frees()   { return ringPool().frees.load( std::memory_order_relaxed ); }
std::size_t   twLiveRingPool::pooledFloats()
{
    RingPoolState &rp = ringPool();
    std::lock_guard<std::mutex> lock( rp.mu );
    return rp.floats;
}
