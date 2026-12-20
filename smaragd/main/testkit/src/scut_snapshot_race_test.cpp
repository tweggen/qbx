// QBX-463: SCut::getSnapshot()'s try-lock FALLBACK must never copy a
// lastGoodSnapshot_ that another thread is assigning.
//
// The fallback runs exactly when another thread holds the cut's mutex(), and
// the thread holding it may be inside buildSnapshot_nolock(), assigning
// lastGoodSnapshot_. Before the fix the fallback copied it with no lock at all,
// so it could read a half-assigned snapshot: a warp-anchor vector from one
// state beside a stretch from the other, and -- the part that corrupted the
// heap in qxa.sampler_routing_cycle_link on CI -- reader shared_ptrs torn
// between two control blocks.
//
// The shape here is that case reduced to the cut alone. A WRITER thread
// alternates the cut's grain params between two self-consistent states and
// publishes each one through getSnapshotBlocking() (mutex() held while
// lastGoodSnapshot_ is assigned). The main thread hammers getSnapshot(), whose
// try-lock fails whenever the writer holds mutex(), so a large share of its
// reads take the fallback at the very moment the fallback's source is being
// written. Every snapshot it gets back must be ONE of the two states:
//
//   A: stretch 1, one warp anchor  {1, 1}
//   B: stretch 2, 64 warp anchors, each {2, 2}
//
// Anything else is a torn copy. It is a race, so the gate is a count over many
// rounds, not a single deterministic step; how often the unfixed code fails it
// is recorded in the PR and in objects/cut/CONTRACT.md (invariant 1).
//
// No project, no audio device: an SCut parented to no project has no
// revalidator and falls back to 48 kHz. A QApplication (offscreen) is needed
// only for the app object libraries' static registrars.

#include "app/model/sobject.h"
#include "app/objects/cut/scut.h"

#include "tw/sources/twgrainparams.h"

#include <QApplication>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;

void check( bool ok, const char *what )
{
    if( ok ) { std::printf( "ok   %s\n", what ); return; }
    std::printf( "FAIL %s\n", what );
    ++g_failures;
}

// The cut's content: a plain object with a duration, nothing to render.
class Content : public SObject {
public:
    Content() : SObject( nullptr ) {}
    std::shared_ptr<twComponent> getRootComponent() override { return nullptr; }
    bool hasDuration() const override { return true; }
    length_t getDuration() const override { return 48000; }
    QWidget *getDetailEditWidget( QWidget * ) override { return nullptr; }
    QWidget *getInlineEditWidget( QWidget * ) override { return nullptr; }
    SObjectRenderer *getInlineRenderer() override { return nullptr; }
};

// The test may hold the cut's object mutex, as every product writer does.
class TestCut : public SCut {
public:
    TestCut( SObject &content ) : SCut( nullptr, content ) {}
    std::mutex &objectMutex() const { return mutex(); }
};

constexpr std::size_t kBAnchors = 64;

twGrainParams stateA()
{
    twGrainParams p;
    p.stretch = Fraction( 1 );
    p.warpAnchors.assign( 1, twWarpAnchor{ 1, 1 } );
    return p;
}

twGrainParams stateB()
{
    twGrainParams p;
    p.stretch = Fraction( 2 );
    p.warpAnchors.assign( kBAnchors, twWarpAnchor{ 2, 2 } );
    return p;
}

// One of the two states, whole -- or a torn copy.
bool consistent( const SCutSnapshot &s )
{
    const std::vector<twWarpAnchor> &a = s.grainParams.warpAnchors;
    std::int64_t v = 0;
    if( s.grainParams.stretch == Fraction( 1 ) && a.size() == 1 ) v = 1;
    else if( s.grainParams.stretch == Fraction( 2 ) && a.size() == kBAnchors ) v = 2;
    else return false;
    for( const twWarpAnchor &w : a )
        if( w.src != v || w.warped != v ) return false;
    return true;
}

}  // namespace

// This test's main(): run as `smaragd --unit-test scut_snapshot_race_test` (QBX-471),
// registered by smaragd_unit_test() in main/CMakeLists.txt.
int smaragdUnitTest_scut_snapshot_race_test( int argc, char **argv )
{
    QApplication app( argc, argv );

    Content content;
    TestCut cut( content );

    const twGrainParams A = stateA();
    const twGrainParams B = stateB();
    {
        std::lock_guard<std::mutex> lk( cut.objectMutex() );
        cut.setGrainParamsRaw( A );
    }
    (void) cut.getSnapshotBlocking();   // lastGoodSnapshot_ = A
    check( consistent( cut.getSnapshot() ), "the published state reads back whole" );

    // THE RACE. Bounded by rounds AND by wall time, so a slow (sanitizer)
    // build still ends; the minimum read count below keeps a run that could
    // not overlap anything from passing as if it had.
    constexpr long kRounds = 400000;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds( 4 );

    std::atomic<bool> stop{ false };
    std::atomic<long> published{ 0 };
    std::thread writer( [&] {
        for( long i = 0; i < kRounds && !stop.load( std::memory_order_relaxed ); ++i ) {
            {
                std::lock_guard<std::mutex> lk( cut.objectMutex() );
                cut.setGrainParamsRaw( ( i & 1 ) ? B : A );
            }
            // mutex() held while lastGoodSnapshot_ is assigned: the window the
            // reader's fallback lands in.
            (void) cut.getSnapshotBlocking();
            published.fetch_add( 1, std::memory_order_relaxed );
            if( ( i & 1023 ) == 0 && std::chrono::steady_clock::now() > deadline ) break;
        }
        stop.store( true, std::memory_order_relaxed );
    } );

    long reads = 0, torn = 0;
    while( !stop.load( std::memory_order_relaxed ) ) {
        const SCutSnapshot s = cut.getSnapshot();
        ++reads;
        if( !consistent( s ) ) ++torn;
    }
    writer.join();

    std::printf( "     %ld publications, %ld reads, %ld torn\n",
                 published.load(), reads, torn );
    check( published.load() >= 1000 && reads >= 1000,
           "the writer and the reader both ran (enough rounds to overlap)" );
    check( torn == 0,
           "every getSnapshot() is one whole state, also while the writer holds "
           "mutex() and assigns the fallback's snapshot (QBX-463)" );

    std::printf( g_failures ? "FAILED (%d)\n" : "ALL OK\n", g_failures );
    return g_failures ? 1 : 0;
}
