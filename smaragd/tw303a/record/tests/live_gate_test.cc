// tw/record LIVE PULL MARGIN gate (QBX-529). Deterministic: no thread, no clock.
//
// The defect. The live pump pulls one block of device input per block it
// renders, at a phase against the device's deliveries that is fixed when the
// input opens and is arbitrary. Without a standing margin the live ring holds
// less than one block when the pump pulls, so once a delivery reached the ring
// later than that phase (the bridge's half-block poll swept the delay over
// 0..10.7 ms; load adds more) a pull found nothing: one block of silence, and
// the monitored input a block later from then on. Measured on main 77d5f454:
// 18 of 100 live_rederive_audio runs under load lost a block after the undo
// re-arm, 56 of 100 one at a first arm.
//
// The gate replays that on a virtual timeline through the product's own
// decision, audio::liveGateTake(): a device that delivers one block per period
// with scripted jitter (and, in the late arms, one block 20 ms LATE), and a
// pump that pulls one block per period at every phase across a
// period. A pull that takes less than a block after the first sound is a hole.
//
//   (a) the pure function's contract, case by case;
//   (b) guard = one block, 2 ms of jitter (the bridge woken by the device),
//       one block 20 ms late: no hole at any of 64 phases, and the margin it
//       costs is at most one block;
//   (c) guard = 0 (the pull before QBX-529), the same late block: a hole at
//       every phase whose pull falls inside the 20 ms (>= 56 of 64), and never
//       more than one - so (b) tests the guard, not a kind timeline;
//   (d) guard = 0, the old poll's 12 ms of jitter alone: holes at some phases
//       (the measured defect);
//   (e) guard = one block under that same jitter: none.
#include "tw/record/capture_bridge.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <vector>

static int failures = 0;
#define CHECK(cond, msg)                                                    \
    do {                                                                    \
        if (cond) { std::printf("ok   %s\n", msg); }                        \
        else      { std::printf("FAIL %s\n", msg); ++failures; }            \
    } while (0)

namespace {

constexpr std::size_t   B      = 1024;                  // frames per block
constexpr std::int64_t  P      = 21333333;              // ns per block at 48 kHz
constexpr int           BLOCKS = 200;

struct SimResult {
    int          holes      = 0;   // short pulls after the first sound
    int          leadPulls  = 0;   // empty pulls before it (the prime)
    std::size_t  maxStanding = 0;  // the most frames left in the ring after a pull
};

// A small deterministic generator, so the jitter is the same on every box.
std::uint32_t lcg( std::uint32_t &s ) { s = s * 1664525u + 1013904223u; return s >> 8; }

// Deliveries at k*P + jitter_k (+ `lateNs` for block `lateBlock`), pulls at
// phase + j*P, merged in time order (a delivery first on a tie).
SimResult simulate( std::size_t guard, std::int64_t phase, std::int64_t jitterMax,
                    int lateBlock, std::int64_t lateNs, std::uint32_t seed )
{
    // The device is SEQUENTIAL, as the file pacer and every real device are:
    // block k+1 never reaches the ring before block k. Jitter is late-only
    // (scheduling and the bridge's hop can only delay a block).
    std::vector<std::int64_t> del( BLOCKS );
    std::int64_t prev = 0;
    for( int k = 0; k < BLOCKS; ++k ) {
        const std::int64_t j = jitterMax > 0 ? (std::int64_t)( lcg( seed ) % (std::uint32_t) jitterMax ) : 0;
        const std::int64_t t = (std::int64_t) k * P + j + ( k == lateBlock ? lateNs : 0 );
        prev = std::max( prev, t );
        del[(std::size_t) k] = prev;
    }
    SimResult r;
    std::size_t avail = 0, d = 0;
    bool primed = false, sound = false;
    for( int j = 0; j < BLOCKS - 4; ++j ) {
        const std::int64_t at = phase + (std::int64_t) j * P;
        while( d < del.size() && del[d] <= at ) { avail += B; ++d; }
        const std::size_t take = audio::liveGateTake( avail, B, guard, primed );
        avail -= take;
        if( take > 0 ) sound = true;
        if( !sound ) ++r.leadPulls;
        else if( take < B ) ++r.holes;
        if( sound ) r.maxStanding = std::max( r.maxStanding, avail );
    }
    return r;
}

}  // namespace

int main()
{
    // ---------------------------------------------------------------- (a)
    {
        bool primed = false;
        CHECK( audio::liveGateTake( 0, B, B, primed ) == 0 && !primed,
               "gate: an empty ring takes nothing and does not prime" );
        CHECK( audio::liveGateTake( B, B, B, primed ) == 0 && !primed,
               "gate: one block is not enough while unprimed (the guard is a block)" );
        CHECK( audio::liveGateTake( 2 * B - 1, B, B, primed ) == 0 && !primed,
               "gate: one frame short of block + guard still waits" );
        CHECK( audio::liveGateTake( 2 * B, B, B, primed ) == B && primed,
               "gate: block + guard primes and takes exactly one block" );
        CHECK( audio::liveGateTake( 300, B, B, primed ) == 300 && primed,
               "gate: once primed a short ring is a short read, as before" );
        CHECK( audio::liveGateTake( 0, B, B, primed ) == 0 && primed,
               "gate: once primed an empty ring stays primed (no second prime)" );
        bool p0 = false;
        CHECK( audio::liveGateTake( B, B, 0, p0 ) == B && p0,
               "gate: guard 0 takes the first block at once (the old pull)" );
        bool p1 = false;
        CHECK( audio::liveGateTake( 5 * B, 0, B, p1 ) == 0 && !p1,
               "gate: a pull of 0 frames takes nothing and does not prime" );
    }

    // ---------------------------------------------------------------- (b)-(e)
    // J_WAKE: what is left of the device-to-ring delay once the device wakes
    // the bridge (scheduling only); J_POLL: the half-block poll it replaced,
    // plus load. LATE: the qxa seam's 20 ms, just under one period - a delay
    // past one period also holds back the NEXT block (the device is
    // sequential), which no one-block margin can absorb.
    const std::int64_t J_WAKE = 2000000, J_POLL = 12000000, LATE = 20000000;
    int bHoles = 0, eHoles = 0, cPhases = 0, cMulti = 0, dPhases = 0;
    std::size_t bStanding = 0;
    int bLead = 0;
    for( int i = 0; i < 64; ++i ) {
        const std::int64_t phase = P * i / 64 + 1;
        const std::uint32_t seed = 0x5291u + (std::uint32_t) i;
        const SimResult b = simulate( B, phase, J_WAKE, 40, LATE, seed );
        bHoles += b.holes;
        bStanding = std::max( bStanding, b.maxStanding );
        bLead = std::max( bLead, b.leadPulls );
        eHoles += simulate( B, phase, J_POLL, -1, 0, seed ).holes;
        const SimResult c = simulate( 0, phase, J_WAKE, 40, LATE, seed );
        if( c.holes > 0 ) ++cPhases;
        if( c.holes > 1 ) ++cMulti;
        if( simulate( 0, phase, J_POLL, -1, 0, seed ).holes > 0 ) ++dPhases;
    }
    char msg[256];
    std::snprintf( msg, sizeof msg,
                   "(b) guard one block: no hole at any of 64 phases, 2 ms jitter and a "
                   "block 20 ms late (holes=%d)", bHoles );
    CHECK( bHoles == 0, msg );
    std::snprintf( msg, sizeof msg,
                   "(b) the margin costs at most one block: standing max %zu frames <= 2 blocks, "
                   "the prime at most 2 pulls (%d)", bStanding, bLead );
    CHECK( bStanding <= 2 * B && bLead <= 2, msg );
    std::snprintf( msg, sizeof msg,
                   "(e) guard one block: no hole at any phase under the old poll's 12 ms "
                   "jitter either (holes=%d)", eHoles );
    CHECK( eHoles == 0, msg );
    std::snprintf( msg, sizeof msg,
                   "(c) guard 0: the 20 ms late block is a hole at %d of 64 phases "
                   "(>= 56: every phase whose pull falls inside the 20 of 21.3 ms), "
                   "never more than one (%d with more)", cPhases, cMulti );
    CHECK( cPhases >= 56 && cMulti == 0, msg );
    std::snprintf( msg, sizeof msg,
                   "(d) guard 0: the old poll's jitter alone makes holes at some phases "
                   "(%d of 64), the defect QBX-529 measured", dPhases );
    CHECK( dPhases > 0, msg );

    std::printf( "\n%s (%d failure%s)\n", failures ? "FAILED" : "PASSED",
                 failures, failures == 1 ? "" : "s" );
    return failures ? 1 : 0;
}
