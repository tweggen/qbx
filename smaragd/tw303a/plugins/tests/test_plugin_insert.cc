#include "tw/plugins/twplugininsert.h"
#include "tw/plugins/twpluginauxtap.h"
#include "tw/plugins/twpluginchain.h"
#include "tw/plugins/twpluginslotproc.h"
#include "tw/events/tweventsource.h"
#include "tw/events/twautomationcurve.h"
#include "tw/events/twtempomap.h"
#include "tw/graph/tw303aenv.h"
#include "tw/graph/tw_freeze_context.h"
#include "tw/pages/io_vector.h"
#include "tw/plugins/twplugindescriptor.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <functional>
#include <future>
#include <iostream>
#include <map>
#include <memory>
#include <thread>
#include <vector>

namespace audio {

#ifdef TW_TESTVST3_PATH
// Defined in the backend's PRIVATE header (plugins/src/twvst3module.h). Named
// here rather than included, so this test does not drag the VST3 SDK headers —
// and their deliberately PRIVATE include path — into a target that needs exactly
// one symbol from them.
std::vector<twPluginDescriptor> vst3ModuleDescriptors( const std::string &path );
#endif

namespace {

int gFailures = 0;

bool check( bool ok, const char *what )
{
    if( ok ) {
        std::cout << "  ok   " << what << std::endl;
    } else {
        std::cerr << "  FAIL " << what << std::endl;
        ++gFailures;
    }
    return ok;
}

bool nearly( double a, double b, double eps = 1e-6 )
{
    return std::fabs( a - b ) <= eps;
}

// ---------------------------------------------------------------------------
// A twPlugin with a configurable channel layout, so the channel-mismatch table
// of proposal 08 §Layer 3 can be exercised without needing four different real
// plugins. Output channel c is input channel c scaled by gain * (c + 1): the
// per-channel asymmetry is what makes "did bus 1 really get its own wire?"
// observable at all.
class MockPlugin : public twPlugin {
public:
    MockPlugin( int nIn, int nOut, std::atomic<int> *liveCount = nullptr )
        : live_( liveCount )
    {
        io_.audioInputs  = (std::uint16_t)nIn;
        io_.audioOutputs = (std::uint16_t)nOut;
        if( live_ ) live_->fetch_add( 1 );
    }
    ~MockPlugin() override { if( live_ ) live_->fetch_sub( 1 ); }

    const twPluginIoLayout &ioLayout() const override { return io_; }

    void prepare( std::uint32_t sampleRate, std::uint32_t maxBlock ) override
    {
        rate_     = sampleRate;
        maxBlock_ = maxBlock;
        ++prepares_;
    }

    void process( const float *const *in, float *const *out,
                  std::uint32_t nframes ) override
    {
        if( nframes > maxBlock_ ) ++overruns_;
        if( nframes > maxSeen_ )  maxSeen_ = nframes;

        // AC B4.4: how many of this plugin's inputs carried actual SIGNAL in
        // this one call. Counted on the way IN, because two silent channels are
        // indistinguishable from "the host only wired one" once they have been
        // multiplied by a gain and written out.
        {
            std::uint16_t liveIn = 0;
            for( std::uint16_t c = 0; c < io_.audioInputs; ++c ) {
                bool any = false;
                for( std::uint32_t i = 0; i < nframes && !any; ++i )
                    any = ( in[c][i] != 0.0f );
                if( any ) ++liveIn;
            }
            if( liveIn > maxChannelsSeen_ ) maxChannelsSeen_ = liveIn;
        }

        for( std::uint16_t c = 0; c < io_.audioOutputs; ++c ) {
            const float *src = ( c < io_.audioInputs ) ? in[c] : nullptr;
            const float  g   = gain_ * (float)( c + 1 );
            for( std::uint32_t i = 0; i < nframes; ++i )
                out[c][i] = src ? src[i] * g : 0.0f;
        }
    }

    void reset() override { ++resets_; }

    std::size_t       paramCount() const override { return 1; }
    twPluginParamInfo paramInfo( std::size_t ) const override
    {
        return twPluginParamInfo{ 0, "Gain", 0.0, 8.0, 1.0, false };
    }
    double getParam( std::uint32_t ) const override { return gain_; }
    void   setParam( std::uint32_t, double v ) override { gain_ = (float)v; }

    std::vector<std::uint8_t> saveState() const override { return {}; }
    bool loadState( const std::vector<std::uint8_t> & ) override { return true; }

    std::uint32_t maxSeen_  = 0;
    std::uint16_t maxChannelsSeen_ = 0;   // see process(); AC B4.4
    int           overruns_ = 0;
    int           prepares_ = 0;
    int           resets_   = 0;

private:
    twPluginIoLayout  io_{};
    float             gain_     = 1.0f;
    std::uint32_t     rate_     = 0;
    std::uint32_t     maxBlock_ = 0xffffffffu;
    std::atomic<int> *live_     = nullptr;
};

// A position-deterministic WIDE source: value(c, p) depends only on the channel
// and the absolute frame position, so a page's contents can be predicted
// exactly and a page served for the wrong position — or a channel filled from
// the wrong page, the "coherent page displaced by one page" bug — is
// detectable.
//
// Proposal 36 B4: this used to be N separate MONO sources, one per bus, because
// a page was mono and a track was N parallel component instances. One wide
// source with an asymmetric per-channel signal is the same test at the shape
// the engine now has, and value(c, p) reproduces exactly what the old
// `TestSource(base = c+1)->value(p)` produced for bus c.
class TestSource : public twComponent {
public:
    TestSource( tw303aEnvironment &env, idx_t channels )
        : twComponent( env ), channels_( channels < 1 ? 1 : channels ) {}

    idx_t getNInputs() const override  { return 0; }
    idx_t getNOutputs() const override { return 1; }
    idx_t getOutputChannels() const override { return channels_; }
    const char *getInputName( idx_t ) const override  { return nullptr; }
    const char *getOutputName( idx_t ) const override { return nullptr; }

    void createOutputLatches() override
    {
        pOutputLatches_.resize( 1 );
        pOutputLatches_[0] =
            std::make_shared<twStreamingLatch>( shared_from_this(), 0, 4096 );
    }

    void reset() override {}
    bool isSeekable() const override { return true; }
    // It carries a cursor, so its freeze must serialize (proposal 19 Phase 1).
    bool usesSerialCursor() const override { return true; }
    int  seekTo( offset_t o ) override { pos_ = o; return 0; }

    // §4.3's shape: seek once, fill every channel in one pass, advance once.
    length_t renderPageWide( twOutputPage &page, length_t frames,
                             const sample_t *, length_t ) override
    {
        if( onRender ) onRender( pos_ );   // QBX-476: what lands mid-render
        length_t n = frames;
        if( n > (length_t)page.channelFrames() ) n = (length_t)page.channelFrames();
        const idx_t nCh = (idx_t)page.channels();
        for( idx_t c = 0; c < nCh; ++c ) {
            sample_t *dst = page.channelPtr( c );
            for( length_t i = 0; i < n; ++i ) dst[i] = value( c, pos_ + i );
        }
        pos_ += n;
        return n;
    }

    // The narrow degradation (§7 trap 18): channel 0, and it must exist or the
    // base renderFrames/calcOutputTo pair recurses until the stack ends.
    length_t renderFrames( sample_t *out, length_t len, const sample_t *,
                           length_t, idx_t ) override
    {
        for( length_t i = 0; i < len; ++i ) out[i] = value( 0, pos_ + i );
        pos_ += len;
        return len;
    }

    float value( idx_t c, offset_t p ) const
    {
        return (float)( c + 1 ) * (float)( ( p % 17 ) + 1 ) * 0.01f;
    }

    // QBX-476: called with the page's position as each page is rendered -
    // while the insert downstream is between its pre-roll question and its
    // processor's render (a restart the latency poll honours lands there).
    std::function<void( offset_t )> onRender;

private:
    idx_t    channels_;
    offset_t pos_ = 0;
};

// Build a slot: one processor, one wide source, ONE insert (proposal 36 B4 —
// there used to be one tap per bus, each with its own mono source).
struct Rig {
    std::shared_ptr<twPluginSlotProcessor> proc;
    std::shared_ptr<TestSource>            source;
    std::shared_ptr<twPluginInsert>        insert;
};

Rig buildRig( tw303aEnvironment &env, int nChannels, int pluginIn, int pluginOut,
              std::atomic<int> *live = nullptr )
{
    Rig r;
    r.proc = std::make_shared<twPluginSlotProcessor>(
        env,
        [pluginIn, pluginOut, live]() -> std::unique_ptr<twPlugin> {
            return std::make_unique<MockPlugin>( pluginIn, pluginOut, live );
        },
        twPluginIoLayout{ (std::uint16_t)pluginIn, (std::uint16_t)pluginOut } );
    r.proc->setChannelCount( (idx_t)nChannels );

    r.source = std::make_shared<TestSource>( env, (idx_t)nChannels );
    r.source->init();
    r.insert = std::make_shared<twPluginInsert>( env, r.proc );
    r.insert->init();
    r.insert->setInput( 0, r.source->linkOutput( 0 ) );
    return r;
}

std::shared_ptr<twOutputPage> freezeInsert( const std::shared_ptr<twPluginInsert> &insert,
                                            offset_t pos, int rate )
{
    return insert->requestPage( pos, nullptr, 0,
                                (length_t)twOutputPage::FRAME_CAPACITY, rate, nullptr );
}

}  // namespace

// Phase 1 proof-of-concept, kept as the built-in-plugin smoke test:
// instantiate the PassThrough bit-crusher through the registry and check the
// descriptor / parameter / state surface.
static int testBuiltinPlugin()
{
    std::cout << "=== Built-in plugin (tw.passthrough) ===" << std::endl;

    tw303aEnvironment env;

    auto &registry = pluginRegistry();
    registry.rescan();

    const auto &plugins = registry.plugins();
    if( !check( !plugins.empty(), "registry lists at least one plugin" ) )
        return 1;

    twPluginDescriptor pt;
    if( !check( registry.findByUid( "tw", "tw.passthrough", pt ),
                "registry resolves tw.passthrough by uid" ) )
        return 1;

    std::unique_ptr<twPlugin> plugin = registry.instantiate( pt );
    if( !check( plugin != nullptr, "instantiate PassThrough" ) )
        return 1;

    check( plugin->ioLayout().audioInputs == 2 && plugin->ioLayout().audioOutputs == 2,
           "PassThrough is 2-in / 2-out" );

    auto insert = std::make_unique<twPluginInsert>( env, std::move( plugin ) );

    // Since M3 an insert is a per-bus TAP: always exactly one mono wire in and
    // one out, whatever the plugin's own channel count is. Channel coherence
    // lives in the shared twPluginSlotProcessor, not in the component.
    // Proposal 55 M3 added port 1, the OPTIONAL sidechain key: two input
    // ports, of which the series wiring only ever touches port 0.
    check( insert->getNInputs() == 2 && insert->getNOutputs() == 1,
           "a tap is 1-in (+ the optional key port) / 1-out regardless of the "
           "plugin's layout" );
    check( insert->getPlugin() != nullptr, "the tap exposes its plugin" );
    check( insert->getPlugin()->paramCount() == 1, "PassThrough has 1 parameter" );

    auto state = insert->getPlugin()->saveState();
    check( insert->getPlugin()->loadState( state ), "PassThrough state round-trips" );

    // An unknown format must be refused, not crash: the registry has to survive
    // the descriptors a stale project file or a failed scan will hand it.
    twPluginDescriptor bogus;
    bogus.format = "nope";
    bogus.uid    = "nope.nothing";
    check( registry.instantiate( bogus ) == nullptr,
           "registry refuses an unknown plugin format" );

    return 0;
}

// ---------------------------------------------------------------------------
// M3: the channel-mismatch table of proposal 08 §Layer 3.
//
// PROPOSAL 36 B4 PRESERVED THIS POLICY SEMANTICALLY AND CHANGED ONLY WHERE THE
// NUMBER COMES FROM: it is the PAGE WIDTH the slot's single insert is handed,
// not the count of parallel mono components a track was built out of. Every
// verdict below — Direct, DualMono with its instance count, MonoFold's average,
// Unsupported staying transparent — is the one proposal 08 settled, and the
// levels asserted are the same numbers the per-bus version asserted.
static int testChannelPolicy()
{
    std::cout << "=== M3 channel-mismatch policy ===" << std::endl;

    tw303aEnvironment env;
    env.setSRate( 48000 );
    const int rate = env.getSRate();

    // --- N -> N: the normal case ------------------------------------------
    {
        std::atomic<int> live{ 0 };
        Rig r = buildRig( env, 2, 2, 2, &live );
        check( r.proc->mode() == twPluginSlotMode::Direct,
               "2-in/2-out on 2 channels is Direct" );
        check( r.proc->state() == twPluginSlotState::Active, "...and Active" );
        check( live.load() == 1, "...served by exactly ONE plugin instance" );
        check( r.insert->getOutputChannels() == 2,
               "...and the insert declares the slot's width" );
    }

    // --- 1 -> 1 on N channels: dual-mono ----------------------------------
    {
        std::atomic<int> live{ 0 };
        Rig r = buildRig( env, 2, 1, 1, &live );
        check( r.proc->mode() == twPluginSlotMode::DualMono,
               "1-in/1-out on 2 channels is DualMono" );
        check( live.load() == 2,
               "...served by ONE INSTANCE PER CHANNEL (why the processor takes a factory)" );

        // Prove the instances are genuinely independent: give channel 1's its
        // own gain and watch only channel 1 change.
        std::vector<twPlugin *> ps = r.proc->plugins();
        if( check( ps.size() == 2, "both dual-mono instances are reachable" ) ) {
            ps[1]->setParam( 0, 3.0 );
            r.proc->bumpParamEpoch();
            auto p = freezeInsert( r.insert, 0, rate );
            const float in0 = r.source->value( 0, 100 );
            const float in1 = r.source->value( 1, 100 );
            check( p && p->channels() == 2, "the slot's page is two channels wide" );
            check( p && nearly( p->channelPtr(0)[100], in0 * 1.0f, 1e-6 ),
                   "dual-mono channel 0 keeps its own gain" );
            check( p && nearly( p->channelPtr(1)[100], in1 * 3.0f, 1e-5 ),
                   "dual-mono channel 1 uses its own instance's gain" );
        }
    }

    // --- 2 -> 2 on ONE channel: feed both inputs, average the outputs -----
    {
        Rig r = buildRig( env, 1, 2, 2 );
        check( r.proc->mode() == twPluginSlotMode::MonoFold,
               "2-in/2-out on 1 channel is MonoFold" );
        auto p = freezeInsert( r.insert, 0, rate );
        // MockPlugin scales channel c by (c+1), and both inputs see the same
        // mono wire, so the average of the two outputs is in * 1.5.
        const float in = r.source->value( 0, 77 );
        check( p && nearly( p->channelPtr(0)[77], in * 1.5f, 1e-5 ),
               "MonoFold feeds both inputs and averages the outputs" );
    }

    // --- anything else: Unsupported, transparent, logged once -------------
    {
        Rig r = buildRig( env, 2, 3, 3 );
        check( r.proc->mode() == twPluginSlotMode::Transparent,
               "3-in/3-out on 2 channels has no mapping" );
        check( r.proc->state() == twPluginSlotState::Unsupported,
               "...and the slot is Unsupported" );
        auto p = freezeInsert( r.insert, 0, rate );
        check( p && nearly( p->channelPtr(0)[5], r.source->value( 0, 5 ), 1e-6 ) &&
                   nearly( p->channelPtr(1)[5], r.source->value( 1, 5 ), 1e-6 ),
               "...and it loads TRANSPARENT (input reaches the output unchanged, "
               "on every channel)" );
    }
    {
        Rig r = buildRig( env, 1, 1, 2 );
        check( r.proc->state() == twPluginSlotState::Unsupported,
               "an asymmetric 1-in/2-out plugin is Unsupported" );
    }

    // --- AC B4.4: the table still holds at width 6 ------------------------
    //
    // Six is the width nothing in this repo had ever run a plugin at, and it is
    // where "the mapping is derived from the page width" earns its keep: a 2->2
    // plugin that is Direct on a stereo track must be UNSUPPORTED here, and a
    // 1->1 plugin must produce six independent instances.
    {
        std::atomic<int> live{ 0 };
        Rig r = buildRig( env, 6, 6, 6, &live );
        check( r.proc->mode() == twPluginSlotMode::Direct,
               "6-in/6-out on 6 channels is Direct" );
        check( live.load() == 1, "...one instance" );
        auto p = freezeInsert( r.insert, 0, rate );
        bool ok = p && p->channels() == 6;
        for( idx_t c = 0; ok && c < 6; ++c ) {
            ok = nearly( p->channelPtr(c)[13],
                         r.source->value( c, 13 ) * (float)( c + 1 ), 1e-5 );
        }
        check( ok, "...and all six channels went through the plugin coherently" );
    }
    {
        std::atomic<int> live{ 0 };
        Rig r = buildRig( env, 6, 1, 1, &live );
        check( r.proc->mode() == twPluginSlotMode::DualMono,
               "1-in/1-out on 6 channels is DualMono" );
        check( live.load() == 6, "...with six independent instances" );
    }
    {
        Rig r = buildRig( env, 6, 2, 2 );
        check( r.proc->mode() == twPluginSlotMode::Transparent &&
               r.proc->state() == twPluginSlotState::Unsupported,
               "2-in/2-out on 6 channels is Unsupported (no routing matrix — "
               "proposal 36 §8 non-goal)" );
    }

    return 0;
}

// ---------------------------------------------------------------------------
// M4: the missing-plugin placeholder, and becoming Active again after a rescan.
//
// Both halves of what proposal 08 AC 5 promises, at the level the app cannot
// reach: a slot whose factory produces NOTHING must still have the graph shape
// its DESCRIPTOR declared (so installing the plugin later changes only what
// process() computes), and setFactory() must be able to turn it Active in place
// — the insert and the twPluginChain holding it are never rebuilt, because a
// slot's identity in the graph is its processor.
static int testMissingAndReload()
{
    std::cout << "=== M4 missing placeholder + reload ===" << std::endl;

    tw303aEnvironment env;
    env.setSRate( 48000 );
    const int rate = env.getSRate();

    // The factory the app installs: it returns null exactly while the plugin is
    // "not installed", which is what twPluginRegistry::instantiate() does for an
    // unknown uid or a module that is not on disk.
    std::atomic<bool> installed{ false };
    std::atomic<int>  live{ 0 };
    auto factory = [&installed, &live]() -> std::unique_ptr<twPlugin> {
        if( !installed.load() ) return nullptr;
        return std::make_unique<MockPlugin>( 2, 2, &live );
    };

    auto proc = std::make_shared<twPluginSlotProcessor>(
        env, factory, twPluginIoLayout{ 2, 2 } );   // the DECLARED layout
    proc->setChannelCount( 2 );

    auto source = std::make_shared<TestSource>( env, 2 );
    source->init();
    auto insert = std::make_shared<twPluginInsert>( env, proc );
    insert->init();
    insert->setInput( 0, source->linkOutput( 0 ) );

    check( proc->state() == twPluginSlotState::Missing,
           "a factory that produces nothing leaves the slot MISSING" );
    check( proc->mode() == twPluginSlotMode::Direct,
           "...but the mapping is still Direct, derived from the DECLARED 2-in/2-out "
           "(so a reload does not change the graph's shape)" );
    check( live.load() == 0, "...and no real plugin instance exists" );
    {
        auto p = freezeInsert( insert, 0, rate );
        check( p && nearly( p->channelPtr(0)[9], source->value( 0, 9 ), 1e-6 ) &&
                   nearly( p->channelPtr(1)[9], source->value( 1, 9 ), 1e-6 ),
               "...the placeholder is bit-transparent on every channel" );
    }

    // The rescan found it. Same processor, new factory.
    installed.store( true );
    proc->setFactory( [&installed, &live]() -> std::unique_ptr<twPlugin> {
        if( !installed.load() ) return nullptr;
        return std::make_unique<MockPlugin>( 2, 2, &live );
    } );

    check( proc->state() == twPluginSlotState::Active,
           "setFactory() turns a MISSING slot Active without touching the insert" );
    check( live.load() == 1, "...with exactly one real instance for Direct" );
    {
        // MockPlugin scales channel c by gain * (c + 1) — so channel 1 at 2x is
        // the proof the insert still reaches the SAME processor after the swap.
        auto p = freezeInsert( insert, 0, rate );
        check( p && nearly( p->channelPtr(0)[9], source->value( 0, 9 ) * 1.0f, 1e-6 ),
               "...channel 0 is now processed" );
        check( p && nearly( p->channelPtr(1)[9], source->value( 1, 9 ) * 2.0f, 1e-5 ),
               "...channel 1 too, through the same insert as before" );
    }

    // A state chunk re-applied after the reload has to be audible, which is what
    // makes "the settings survived the plugin being missing" true rather than
    // merely stored. (The app does exactly this in SPluginSlot::reloadPlugin.)
    for( twPlugin *p : proc->plugins() ) p->setParam( 0, 4.0 );
    proc->bumpParamEpoch();
    {
        auto p = freezeInsert( insert, 0, rate );
        check( p && nearly( p->channelPtr(0)[9], source->value( 0, 9 ) * 4.0f, 1e-5 ),
               "...and a parameter applied after the reload is audible" );
    }

    // Going the other way: the plugin disappeared under us (a rescan that lost
    // it). The slot must fall BACK to the placeholder, not keep a dangling
    // instance or go silent.
    installed.store( false );
    proc->setFactory( [&installed, &live]() -> std::unique_ptr<twPlugin> {
        if( !installed.load() ) return nullptr;
        return std::make_unique<MockPlugin>( 2, 2, &live );
    } );
    check( proc->state() == twPluginSlotState::Missing,
           "losing the plugin again returns the slot to MISSING" );
    check( live.load() == 0, "...and releases the real instance" );
    {
        auto p = freezeInsert( insert, 0, rate );
        check( p && nearly( p->channelPtr(0)[9], source->value( 0, 9 ), 1e-6 ),
               "...transparent once more" );
    }

    // A declared layout with no mapping AND no plugin: MISSING wins over
    // Unsupported, because "the plugin is not here" is the actionable report.
    {
        auto p = std::make_shared<twPluginSlotProcessor>(
            env, []() -> std::unique_ptr<twPlugin> { return nullptr; },
            twPluginIoLayout{ 3, 3 } );
        p->setChannelCount( 2 );
        check( p->state() == twPluginSlotState::Missing,
               "an unmappable DECLARED layout with no plugin reports MISSING, not "
               "Unsupported" );
        check( p->mode() == twPluginSlotMode::Transparent,
               "...and stays transparent" );
    }

    return 0;
}

// ---------------------------------------------------------------------------
// M3: real audio through a slot. This is what the pre-M3 code could not do —
// twPluginInsert::freezePage wrote INTERLEAVED stereo into a page the engine
// read as mono, and a 2-in plugin's second input was never wired at all. Since
// proposal 36 B4 it is ONE page, genuinely two channels wide, which is the
// shape M3's comment was describing as impossible.
static int testChainAudio()
{
    std::cout << "=== audio through a two-channel slot ===" << std::endl;

    tw303aEnvironment env;
    env.setSRate( 48000 );
    const int      rate  = env.getSRate();
    const length_t pageN = (length_t)twOutputPage::FRAME_CAPACITY;

    Rig r = buildRig( env, 2, 2, 2 );

    auto p0 = freezeInsert( r.insert, 0, rate );
    if( !check( p0 != nullptr, "the insert produced a page" ) ) return 1;

    check( p0->channels() == 2, "...two channels wide" );
    check( p0->validFrames == (uint32_t)pageN, "...and a full page of frames" );

    // MockPlugin: out[c] = in[c] * (c+1), and the source's channel c carries
    // (c+1) * f(pos) — so a silent second input, a swapped pair or an
    // interleaved write all show up here.
    bool okL = true, okR = true, differ = false;
    for( length_t i = 0; i < 4096; ++i ) {
        const float wantL = r.source->value( 0, i ) * 1.0f;
        const float wantR = r.source->value( 1, i ) * 2.0f;
        okL = okL && nearly( p0->channelPtr(0)[i], wantL, 1e-6 );
        okR = okR && nearly( p0->channelPtr(1)[i], wantR, 1e-6 );
        if( !nearly( p0->channelPtr(0)[i], p0->channelPtr(1)[i], 1e-9 ) ) differ = true;
    }
    check( okL, "channel 0 carries its own upstream through the plugin" );
    check( okR, "channel 1 carries ITS OWN upstream through the plugin (not silence)" );
    check( differ, "the two channels are genuinely different audio" );

    // Chunking (CONTRACT invariant 5): the plugin never sees more than it was
    // activated for, and it really does see the declared block size.
    std::vector<twPlugin *> ps = r.proc->plugins();
    if( check( ps.size() == 1, "Direct mode has one instance" ) ) {
        MockPlugin *mp = static_cast<MockPlugin *>( ps[0] );
        check( mp->overruns_ == 0, "the plugin was never handed more than maxBlock" );
        check( mp->maxSeen_ == (std::uint32_t)twPluginSlotProcessor::kChunkFrames,
               "a 65536-frame page reaches the plugin as kChunkFrames blocks" );
        check( mp->prepares_ == 1, "prepare() ran exactly once for the slot" );
        check( mp->maxChannelsSeen_ == 2,
               "AC B4.4: the plugin saw BOTH channels in one process() call" );
    }

    // A second page at the same position must be served from the cache, not
    // re-rendered.
    auto p0b = freezeInsert( r.insert, 0, rate );
    check( p0b == p0, "re-requesting the same page hits the component cache" );

    // The next page in sequence must not reset the plugin (state continuity).
    auto n0 = freezeInsert( r.insert, (offset_t)pageN, rate );
    if( check( n0 != nullptr, "the following page freezes" ) ) {
        check( nearly( n0->channelPtr(0)[3], r.source->value( 0, (offset_t)pageN + 3 ), 1e-6 ),
               "the following page carries the audio for ITS position" );
        check( nearly( n0->channelPtr(1)[3],
                       r.source->value( 1, (offset_t)pageN + 3 ) * 2.0f, 1e-6 ),
               "...on channel 1 as well, i.e. not displaced by a page (§4.3)" );
    }

    // --- bypass must invalidate pages, or the toggle is inaudible ----------
    r.proc->setBypass( true );
    auto b0 = freezeInsert( r.insert, 0, rate );
    check( b0 != p0, "toggling bypass stales the cached page" );
    check( b0 && nearly( b0->channelPtr(0)[9], r.source->value( 0, 9 ), 1e-6 ) &&
               nearly( b0->channelPtr(1)[9], r.source->value( 1, 9 ), 1e-6 ),
           "a bypassed slot passes its input straight through, on every channel" );
    r.proc->setBypass( false );
    auto u0 = freezeInsert( r.insert, 0, rate );
    check( u0 && nearly( u0->channelPtr(0)[9], r.source->value( 0, 9 ) * 1.0f, 1e-6 ),
           "un-bypassing brings the plugin back" );

    // --- a parameter edit must invalidate pages too ------------------------
    if( !ps.empty() ) {
        ps[0]->setParam( 0, 4.0 );
        r.proc->bumpParamEpoch();
        auto g0 = freezeInsert( r.insert, 0, rate );
        check( g0 && nearly( g0->channelPtr(0)[9], r.source->value( 0, 9 ) * 4.0f, 1e-5 ),
               "a parameter edit is audible on the next freeze (pages invalidated)" );
    }

    // --- a preview freeze must not touch the plugin ------------------------
    if( !ps.empty() ) {
        MockPlugin *mp = static_cast<MockPlugin *>( ps[0] );
        const int preparesBefore = mp->prepares_;
        auto pv = r.insert->freezePage( 0, nullptr, 0, 1000, 1000, nullptr );
        check( mp->prepares_ == preparesBefore,
               "a preview freeze does NOT re-prepare the plugin (CONTRACT 6)" );
        check( pv && nearly( pv->channelPtr(0)[3], r.source->value( 0, 3 ), 1e-6 ),
               "...and forwards the upstream envelope unprocessed" );
    }

    return 0;
}

// ---------------------------------------------------------------------------
// CONCURRENT FREEZES OF ONE SLOT.
//
// What this gate used to be, and why it changed. Proposal 08 M3's hard
// invariant 1 was about two TAPS of one slot freezing at once: tap 0 rendered
// holding the processor mutex and gathered bus 1 SIDEWAYS through tap 1's
// pullUpstreamPage(), so a tap that held its own component mutex there
// deadlocked against tap 1's own freeze. Proposal 36 B4 retired the sideways
// gather — there is one insert, it reads its own upstream page, and no lock is
// ever taken across a sibling — so that particular deadlock is not reachable
// any more.
//
// What IS still reachable, and is what this now gates, is the other hazard the
// same slot has: two drivers (a revalidation worker, the playback readahead, an
// offline render) freezing the SAME insert at DIFFERENT positions at the same
// time. The insert has a streaming input, so its freeze serializes on
// cursorMutex_ (twComponent::freezePage), and the processor serializes its own
// state; if either failed, one thread's page would come back carrying the other
// thread's position — the "coherent page displaced by a whole page" bug this
// repo has already bled for. A hang is reported as a failure and the process is
// aborted, because a deadlocked thread cannot be joined.
static int testConcurrentSlotFreeze()
{
    std::cout << "=== concurrent freezes of one slot (race + deadlock gate) ==="
              << std::endl;

    tw303aEnvironment env;
    env.setSRate( 48000 );
    const int      rate  = env.getSRate();
    const length_t pageN = (length_t)twOutputPage::FRAME_CAPACITY;

    Rig r = buildRig( env, 2, 2, 2 );

    std::atomic<int>  mismatches{ 0 };
    std::atomic<bool> done{ false };

    auto body = [&]() {
        const int kIters = 120;
        for( int it = 0; it < kIters; ++it ) {
            // Force a real render this round.
            r.proc->bumpParamEpoch();
            const offset_t posA = (offset_t)( ( it % 3 ) * pageN );
            const offset_t posB = (offset_t)( ( ( it + 1 ) % 3 ) * pageN );
            const offset_t pos[2] = { posA, posB };

            std::atomic<int> ready{ 0 };
            std::shared_ptr<twOutputPage> pages[2];

            auto worker = [&]( int which ) {
                ready.fetch_add( 1 );
                while( ready.load() < 2 ) { /* line the two threads up */ }
                pages[which] = freezeInsert( r.insert, pos[which], rate );
            };

            std::thread t0( worker, 0 );
            std::thread t1( worker, 1 );
            t0.join();
            t1.join();

            for( int which = 0; which < 2; ++which ) {
                if( !pages[which] ) { mismatches.fetch_add( 1 ); continue; }
                if( pages[which]->channels() != 2 ) { mismatches.fetch_add( 1 ); continue; }
                for( idx_t c = 0; c < 2; ++c ) {
                    const float want =
                        r.source->value( c, pos[which] + 11 ) * (float)( c + 1 );
                    if( !nearly( pages[which]->channelPtr(c)[11], want, 1e-5 ) )
                        mismatches.fetch_add( 1 );
                }
            }
        }
        done.store( true );
    };

    std::future<void> fut = std::async( std::launch::async, body );
    if( fut.wait_for( std::chrono::seconds( 60 ) ) != std::future_status::ready ) {
        check( false, "concurrent slot freezes complete without deadlocking" );
        std::cerr << "=== DEADLOCK: aborting (a hung thread cannot be joined) ==="
                  << std::endl;
        std::cerr.flush();
        std::cout.flush();
        std::_Exit( 1 );
    }
    fut.get();

    check( done.load(), "concurrent slot freezes complete without deadlocking" );
    check( mismatches.load() == 0,
           "every concurrently frozen page carries every channel at the right position" );

    return 0;
}
#ifdef TW_TESTCLAP_PATH

// The real CLAP load path, against the in-repo fixture module (twtestclap.c).
// This is the M1 gate: LoadLibrary/dlopen -> clap_entry -> factory ->
// activate/start_processing -> process -> parameter events -> state blob.
#ifdef TW_TESTCLAP_PATH
// --- proposal 33 M6: the CLAP native editor, with no window system ----------
//
// Everything here runs against tw.test.clap.gui, a fixture that implements
// clap.gui and CREATES NO WINDOW (see twtestclap.c). That is deliberate and it
// is what makes the gate worth having: the substance of M6 is not where a GUI
// is drawn, it is whether an edit the plugin's own interface made reaches the
// host — and CLAP has TWO routes for that, only one of which works while
// something is rendering.
static void testClapEditor()
{
    std::cout << "=== CLAP native editor (proposal 33 M6) ===" << std::endl;

    tw303aEnvironment env;
    auto             &registry = pluginRegistry();

    twPluginDescriptor plain;
    plain.format = "clap";
    plain.uid    = "tw.test.clap.gain";
    plain.path   = TW_TESTCLAP_PATH;
    if( std::unique_ptr<twPlugin> p = registry.instantiate( plain ) ) {
        // The CONTROL, and the reason the GUI fixture is a separate entry point:
        // a plugin with no clap.gui must keep reporting that it has none, or the
        // app would open an empty window instead of the slider list.
        check( !p->supportsNativeEditor(),
               "the plain gain fixture reports NO native editor" );
        check( p->createEditor() == nullptr,
               "...and createEditor() on it returns nothing" );
    }

    twPluginDescriptor d;
    d.format = "clap";
    d.uid    = "tw.test.clap.gui";
    d.path   = TW_TESTCLAP_PATH;
    d.name   = "Smaragd Test GUI";
    std::unique_ptr<twPlugin> plugin = registry.instantiate( d );
    if( !check( plugin != nullptr, "the module exports tw.test.clap.gui" ) )
        return;

    check( plugin->supportsNativeEditor(), "it reports a native editor" );
    plugin->prepare( 48000, twPluginInsert::kChunkFrames );

    std::unique_ptr<twPluginEditor> ed = plugin->createEditor();
    if( !check( ed != nullptr, "createEditor() yields one" ) )
        return;

    {
        // ONE editor per instance: gui.h's create()/destroy() take no handle, so
        // a second one could not tell the two windows apart.
        std::unique_ptr<twPluginEditor> second = plugin->createEditor();
        check( second == nullptr, "a SECOND editor on the same instance is refused" );
    }

    const twEditorCaps caps = ed->caps();
    check( caps.embeddable, "the fixture's api is supported embedded" );
    check( caps.floating, "...and floating, so the D1 fallback has a rung" );
    check( !caps.needsRunLoop,
           "CLAP declares no run loop on any platform (unlike VST3 on X11)" );

    // A handle that is a plain integer. The fixture never dereferences it — it
    // has no window — which is exactly why the whole parameter path below can be
    // gated with QT_QPA_PLATFORM=offscreen and no display at all.
    twEditorHandle h;
    h.api    = ed->api();
    h.handle = reinterpret_cast<void *>( (std::uintptr_t)0x1234 );

    {
        // The api tag is checked, not assumed: a handle from another platform
        // must be refused rather than passed to set_parent as a void*.
        twEditorHandle wrong = h;
        wrong.api = ( h.api == twEditorApi::Win32Hwnd ) ? twEditorApi::X11Window
                                                        : twEditorApi::Win32Hwnd;
        check( !ed->attach( wrong ), "attach() refuses a handle tagged for another api" );
    }

    if( !check( ed->attach( h ), "attach() embeds into the host handle" ) )
        return;

    check( ed->caps().resizable,
           "can_resize() is read AFTER create(), so resizable is known post-attach" );
    const twEditorSize sz = ed->size();
    check( sz.width == 320 && sz.height == 240, "size() is the fixture's 320x240" );
    const twEditorSize adj = ed->constrain( twEditorSize{ 300, 200 } );
    check( adj.width == 288 && adj.height == 192,
           "constrain() goes through adjust_size (300x200 -> 288x192)" );

    // --- ROUTE 1: params->flush(), which is the ONLY way out while nothing
    // renders. The fixture's show() turned the Gain knob to 2.5 and called
    // clap_host_params->request_flush; a host that does not service that
    // request never learns about the edit at all.
    {
        twEditorFeedback fb = ed->poll();
        check( fb.edits.size() == 3,
               "poll() collects the plugin's own gesture: begin, value, end" );
        if( fb.edits.size() == 3 ) {
            check( fb.edits[0].phase == twEditorGesture::Begin, "...bracketed by a Begin" );
            check( fb.edits[1].phase == twEditorGesture::Change &&
                       fb.edits[1].paramId == 0 && nearly( fb.edits[1].value, 2.5 ),
                   "...carrying param 0 at the value the GUI set" );
            check( fb.edits[2].phase == twEditorGesture::End, "...and closed by an End" );
        }
        check( nearly( plugin->getParam( 0 ), 2.5 ),
               "the MIRROR followed, so getParam() agrees with the plugin" );
        check( fb.resized && fb.newSize.width == 300 && fb.newSize.height == 200,
               "clap_host_gui->request_resize reached the host, coalesced" );
        check( !fb.restartRequested, "nothing asked for a restart" );

        check( ed->poll().empty(), "a second poll reports nothing twice" );
    }

    // --- ROUTE 2: an edit queued with NO request_flush. set_size queues one
    // and deliberately does not ask, which is what a processing plugin does
    // (clap/ext/params.h; iPlug2's FlushParamsIfNeeded). It used to come out
    // only through a render -- and this engine renders only a page it has not
    // frozen, so over frozen pages the edit never came out at all (QBX-226).
    // A processing instance is now flushed on every poll (invariant 70).
    {
        check( ed->setSize( twEditorSize{ 400, 300 } ), "setSize() reaches set_size" );
        twEditorFeedback fb = ed->poll();
        check( fb.edits.size() == 3,
               "with no flush requested, a poll of a PROCESSING instance carries the "
               "whole gesture out, no render needed (QBX-226)" );
        if( fb.edits.size() == 3 )
            check( nearly( fb.edits[1].value, 0.75 ), "...with set_size's value" );
        check( nearly( plugin->getParam( 0 ), 0.75 ), "the mirror followed that one too" );
        check( ed->poll().edits.empty(), "...and the next poll reports nothing twice" );
    }

    // --- ROUTE 3: process(), still. A gesture a render reaches first comes out
    // of that render, and the poll after it hands it over exactly once.
    {
        check( ed->setSize( twEditorSize{ 320, 240 } ), "setSize() queues another" );
        const std::uint32_t n = 64;
        std::vector<float>  inA( n, 1.0f ), inB( n, 1.0f ), outA( n ), outB( n );
        const float *ins[2]  = { inA.data(), inB.data() };
        float       *outs[2] = { outA.data(), outB.data() };
        plugin->process( ins, outs, n );

        twEditorFeedback fb = ed->poll();
        check( fb.edits.size() == 3, "...and a render carries the whole gesture out" );
        check( ed->poll().edits.empty(), "...once" );
    }

    // --- the lifetime contract. The count has to come back to zero, or the
    // plugin's teardown would report an editor that outlived it (and, in the
    // app, a window pointing at an unloaded DSO).
    ed->detach();
    ed.reset();
    {
        std::unique_ptr<twPluginEditor> again = plugin->createEditor();
        check( again != nullptr,
               "destroying the editor frees the instance for a new one" );
    }
}
#endif

// --- QBX-226: a knob turned in the editor of a PROCESSING plugin ------------
//
// tw.test.clap.guiproc is tw.test.clap.gui with iPlug2's habit: its show()
// moves Gain to 2.5 at once and asks for a flush ONLY when it is not between
// start_processing() and stop_processing() (IPlugCLAP::FlushParamsIfNeeded).
// This engine starts processing at prepare() and calls process() only to
// freeze a page it has not frozen, so a poll that flushed only on request
// left the edit inside the plugin for as long as no new page was rendered:
// the DSP had moved, the model never heard of it, and nothing staled the
// frozen pages. Invariant 70: an open editor's poll flushes a processing
// instance on every tick.
static void testClapEditorFlushWhileProcessing()
{
    std::cout << "=== CLAP editor of a processing plugin (QBX-226) ===" << std::endl;

    tw303aEnvironment env;
    auto             &registry = pluginRegistry();

    twPluginDescriptor d;
    d.format = "clap";
    d.uid    = "tw.test.clap.guiproc";
    d.path   = TW_TESTCLAP_PATH;
    d.name   = "Smaragd Test GUI Processing";
    std::unique_ptr<twPlugin> plugin = registry.instantiate( d );
    if( !check( plugin != nullptr, "the module exports tw.test.clap.guiproc" ) )
        return;
    plugin->prepare( 48000, twPluginInsert::kChunkFrames );

    std::unique_ptr<twPluginEditor> ed = plugin->createEditor();
    if( !check( ed != nullptr, "createEditor() yields one" ) )
        return;
    twEditorHandle h;
    h.api    = ed->api();
    h.handle = reinterpret_cast<void *>( (std::uintptr_t)0x1234 );
    if( !check( ed->attach( h ), "attach() embeds; show() turns the knob to 2.5" ) )
        return;

    // No process() anywhere in this test: the poll alone must carry it out.
    twEditorFeedback fb = ed->poll();
    check( fb.edits.size() == 3,
           "a poll carries the processing plugin's gesture out with NO render and "
           "no request_flush (QBX-226, inv. 70)" );
    if( fb.edits.size() == 3 )
        check( fb.edits[1].phase == twEditorGesture::Change && fb.edits[1].paramId == 0 &&
                   nearly( fb.edits[1].value, 2.5 ) && nearly( fb.edits[1].previousValue, 1.0 ),
               "...as param 0, 1.0 -> 2.5" );
    check( nearly( plugin->getParam( 0 ), 2.5 ), "the mirror agrees with the DSP" );
    check( ed->poll().edits.empty(), "a second poll reports nothing twice" );

    ed->detach();
    ed.reset();
}

// QBX-450 (plugins CONTRACT inv. 75): clap_host_params::rescan(VALUES) is a
// values report. Raised from the plugin's own GUI it reaches the editor's poll
// as paramValuesChanged, with the mirror RE-READ (getParam() shows the value
// the plugin moved by itself); raised from inside a call the host made -- its
// activation, reset, restart, state load or save -- it answers the host and is
// not reported at all (the inv. 53 livelock shape). Before QBX-450 the rescan
// was recorded and never consumed: nothing reported, getParam() stayed 1.0.
static void testClapParamsRescanValues()
{
    std::cout << "=== CLAP params.rescan(VALUES) (QBX-450) ===" << std::endl;

    tw303aEnvironment env;
    auto             &registry = pluginRegistry();

    auto make = [&]( const char *uid ) {
        twPluginDescriptor d;
        d.format = "clap";
        d.uid    = uid;
        d.path   = TW_TESTCLAP_PATH;
        d.name   = uid;
        return registry.instantiate( d );
    };
    twEditorHandle h;
    h.handle = reinterpret_cast<void *>( (std::uintptr_t)0x1234 );

    // 1. From the plugin's GUI: reported once, with the mirror re-read.
    {
        std::unique_ptr<twPlugin> plugin = make( "tw.test.clap.rescanlevel" );
        if( !check( plugin != nullptr, "the module exports tw.test.clap.rescanlevel" ) )
            return;
        plugin->prepare( 48000, twPluginInsert::kChunkFrames );
        std::unique_ptr<twPluginEditor> ed = plugin->createEditor();
        if( !check( ed != nullptr, "createEditor() yields one" ) )
            return;
        h.api = ed->api();
        check( nearly( plugin->getParam( 0 ), 1.0 ), "Gain reads 1.0 before the window opens" );
        if( !check( ed->attach( h ), "attach(); show() moves Gain to 2.5 and rescans VALUES" ) )
            return;
        const twEditorFeedback fb = ed->poll();
        check( fb.paramValuesChanged, "the poll reports paramValuesChanged" );
        check( !fb.stateDirty && !fb.restartRequested && fb.edits.empty(),
               "...and nothing else: no mark, no restart, no edit" );
        check( nearly( plugin->getParam( 0 ), 2.5 ),
               "the mirror was RE-READ: getParam() shows the plugin's own 2.5" );
        check( !ed->poll().paramValuesChanged, "...once: the next poll reports nothing" );
        ed->detach();
        ed.reset();
    }

    // 2. From inside the host's own calls: never reported.
    {
        std::unique_ptr<twPlugin> plugin = make( "tw.test.clap.rescanreset" );
        if( !check( plugin != nullptr, "the module exports tw.test.clap.rescanreset" ) )
            return;
        plugin->prepare( 48000, twPluginInsert::kChunkFrames );   // activate() rescans
        std::unique_ptr<twPluginEditor> ed = plugin->createEditor();
        if( !check( ed != nullptr, "createEditor() yields one" ) )
            return;
        h.api = ed->api();
        if( !check( ed->attach( h ), "attach() (show() changes nothing)" ) )
            return;
        check( !ed->poll().paramValuesChanged,
               "a rescan answering prepare()'s activate() is not reported" );
        plugin->reset();
        check( !ed->poll().paramValuesChanged, "...nor one answering reset()" );
        plugin->restart();
        check( !ed->poll().paramValuesChanged, "...nor one answering restart()" );
        const std::vector<std::uint8_t> st = plugin->saveState();
        check( plugin->loadState( st ), "the state loads back" );
        check( !ed->poll().paramValuesChanged, "...nor one answering loadState()" );
        ed->detach();
        ed.reset();
    }

    // 3. From every flush (the editor's poll): reported on every poll, which
    //    is the app's debounce-and-compare's problem, not a restart's.
    {
        std::unique_ptr<twPlugin> plugin = make( "tw.test.clap.rescanloop" );
        if( !check( plugin != nullptr, "the module exports tw.test.clap.rescanloop" ) )
            return;
        plugin->prepare( 48000, twPluginInsert::kChunkFrames );
        std::unique_ptr<twPluginEditor> ed = plugin->createEditor();
        if( !check( ed != nullptr, "createEditor() yields one" ) )
            return;
        h.api = ed->api();
        if( !check( ed->attach( h ), "attach()" ) )
            return;
        int reported = 0;
        for( int i = 0; i < 5; ++i )
            if( ed->poll().paramValuesChanged ) ++reported;
        check( reported == 5, "a rescan from each poll's own flush is reported on each poll" );
        ed->detach();
        ed.reset();
    }
}

static int testClapBackend()
{
    std::cout << "=== CLAP backend (" << TW_TESTCLAP_PATH << ") ===" << std::endl;

    tw303aEnvironment env;
    auto             &registry = pluginRegistry();

    // The scanner is M2, so the descriptor is built by hand here — which is
    // exactly the shape M2 will produce.
    twPluginDescriptor desc;
    desc.format = "clap";
    desc.uid    = "tw.test.clap.gain";
    desc.path   = TW_TESTCLAP_PATH;
    desc.name   = "Smaragd Test Gain";

    std::unique_ptr<twPlugin> plugin = registry.instantiate( desc );
    if( !check( plugin != nullptr, "registry instantiates a format=\"clap\" descriptor" ) )
        return 1;

    check( plugin->ioLayout().audioInputs == 2 && plugin->ioLayout().audioOutputs == 2,
           "clap.audio-ports reports the main port as 2-in / 2-out" );
    // THREE since proposal 37 P2: Gain, Report Block Size and the Clip
    // Threshold the fader-move ORDER case needs (id 2 — id 1 was already the
    // block-size reporter; see the fixture's header comment).
    check( plugin->paramCount() == 3, "clap.params reports 3 parameters" );
    check( plugin->paramInfo( 0 ).name == "Gain", "parameter 0 is named Gain" );
    check( plugin->paramInfo( 1 ).isStepped, "parameter 1 is stepped" );
    check( plugin->paramInfo( 2 ).name == "Clip Threshold", "parameter 2 is the clipper" );
    check( nearly( plugin->paramInfo( 2 ).defaultValue, 0.0 ),
           "the clipper defaults to OFF, so no existing render changes" );
    check( nearly( plugin->getParam( 0 ), 1.0 ), "Gain reads its default of 1.0" );
    check( plugin->reportedLatency() == 0, "clap.latency reports 0" );

    // --- paramValueText(): the plugin's own value-to-text formatting -------
    // The fixture's tc_params_value_to_text formats value*100 as an integer, so
    // this proves the ABI virtual reaches clap.params.value_to_text, the buffer
    // round-trips, and the empty/non-empty contract holds — the display path.
    check( plugin->paramValueText( 0, 1.0 ) == "100",
           "paramValueText formats via the plugin's value_to_text" );
    check( plugin->paramValueText( 0, 2.0 ) == "200",
           "paramValueText tracks the passed value" );

    // --- process(): the default unity gain -------------------------------
    const std::uint32_t   n = 512;
    std::vector<float>    inL( n ), inR( n ), outL( n ), outR( n );
    for( std::uint32_t i = 0; i < n; ++i ) {
        inL[i] = 0.25f + 0.001f * (float)i;
        inR[i] = -0.5f;
    }
    const float *ins[2]  = { inL.data(), inR.data() };
    float       *outs[2] = { outL.data(), outR.data() };

    plugin->prepare( 48000, twPluginInsert::kChunkFrames );
    plugin->process( ins, outs, n );
    bool unity = true;
    for( std::uint32_t i = 0; i < n; ++i )
        unity = unity && nearly( outL[i], inL[i] ) && nearly( outR[i], inR[i] );
    check( unity, "process() at unity gain reproduces the input" );

    // --- setParam(): the event ring must reach the plugin ------------------
    // setParam() never calls the plugin; the value has to travel as a
    // CLAP_EVENT_PARAM_VALUE inside the next process() call.
    plugin->setParam( 0, 2.0 );
    check( nearly( plugin->getParam( 0 ), 2.0 ), "getParam reflects the edit immediately" );
    plugin->process( ins, outs, n );
    bool doubled = true;
    for( std::uint32_t i = 0; i < n; ++i )
        doubled = doubled && nearly( outL[i], inL[i] * 2.0f, 1e-5 );
    check( doubled, "a queued CLAP_EVENT_PARAM_VALUE reaches the plugin through process()" );

    // --- clap.state through our versioned 8-byte frame --------------------
    const std::vector<std::uint8_t> saved = plugin->saveState();
    check( saved.size() == 8 + 16, "state blob is our 8-byte header plus the plugin payload" );
    check( saved[0] == 'T' && saved[1] == 'W' && saved[2] == 'C' && saved[3] == 'P',
           "state blob carries the TWCP magic" );

    plugin->setParam( 0, 0.25 );
    plugin->process( ins, outs, n );   // let the edit land in the plugin
    check( plugin->loadState( saved ), "loadState accepts our own blob" );
    check( nearly( plugin->getParam( 0 ), 2.0 ),
           "loadState restores the saved value and refreshes the host mirror" );

    // Version tolerance (CONTRACT invariant 3): a blob from the future is
    // refused rather than misread, and a foreign/truncated blob cannot crash us.
    std::vector<std::uint8_t> future = saved;
    future[4] = 99;
    check( !plugin->loadState( future ), "a newer state version is refused" );
    check( !plugin->loadState( std::vector<std::uint8_t>{ 1, 2, 3 } ),
           "a truncated state blob is refused" );
    std::vector<std::uint8_t> foreign = saved;
    foreign[0] = 'X';
    check( !plugin->loadState( foreign ), "a foreign state magic is refused" );

    // --- host-side chunking through twPluginInsert -------------------------
    // A page is twOutputPage::FRAME_CAPACITY frames; the plugin was activated
    // for kChunkFrames. The fixture returns CLAP_PROCESS_ERROR if it is ever
    // handed more than that, and in "report" mode writes the frame count it saw
    // into every output sample — so the assertion below reads the chunk size the
    // plugin actually observed, not the one we hoped for.
    std::unique_ptr<twPlugin> chunkPlugin = registry.instantiate( desc );
    if( check( chunkPlugin != nullptr, "second CLAP instance shares the loaded module" ) ) {
        twPlugin *raw    = chunkPlugin.get();
        auto      insert = std::make_unique<twPluginInsert>( env, std::move( chunkPlugin ) );
        raw->setParam( 1, 1.0 );   // report-block-size mode

        const length_t pageFrames = (length_t)twOutputPage::FRAME_CAPACITY;
        std::vector<float> seed( (std::size_t)pageFrames, -1.0f );
        // CreateFromBuffer COPIES into a temporary page, so the result has to be
        // read back through the IOVector, not out of `seed`.
        IOVector dv = IOVector::CreateFromBuffer( seed.data(), pageFrames );
        insert->calcOutputTo( dv, 0 );
        const float *got = dv.rawPointer();

        float lo = got[0], hi = got[0];
        for( length_t i = 1; i < pageFrames; ++i ) {
            lo = std::fmin( lo, got[i] );
            hi = std::fmax( hi, got[i] );
        }
        check( nearly( lo, (double)twPluginInsert::kChunkFrames ) &&
                   nearly( hi, (double)twPluginInsert::kChunkFrames ),
               "a 65536-frame page reaches the plugin as kChunkFrames-sized blocks" );
    }

    // --- M3: the second fixture plugin, whose DEFAULT behaviour is per-channel
    // asymmetric. plugin_stereo_chain.qxa depends on exactly this, since a qxa
    // script cannot set a parameter before M5.
    twPluginDescriptor skew = desc;
    skew.uid  = "tw.test.clap.stereoskew";
    skew.name = "Smaragd Test Stereo Skew";
    std::unique_ptr<twPlugin> sp = registry.instantiate( skew );
    if( check( sp != nullptr, "the module also exports tw.test.clap.stereoskew" ) ) {
        check( sp->ioLayout().audioInputs == 2 && sp->ioLayout().audioOutputs == 2,
               "the skew fixture is 2-in / 2-out too" );
        sp->prepare( 48000, twPluginInsert::kChunkFrames );
        sp->process( ins, outs, n );
        bool skewed = true;
        for( std::uint32_t i = 0; i < n; ++i )
            skewed = skewed &&
                     nearly( outL[i], inL[i] * 0.5f + inR[i], 1e-6 ) &&
                     nearly( outR[i], inR[i] * 0.5f, 1e-6 );
        check( skewed,
               "the skew fixture cross-mixes into channel 0 and halves channel 1, "
               "with no parameter set" );

        // The property plugin_stereo_chain.qxa leans on: with two IDENTICAL mono
        // buses (what a track produces) channel 0 comes out at 1.5x — and at
        // 0.5x if input 1 were silent, which is the bug being guarded.
        const float *same[2] = { inL.data(), inL.data() };
        sp->process( same, outs, n );
        bool oneAndAHalf = true;
        for( std::uint32_t i = 0; i < n; ++i )
            oneAndAHalf = oneAndAHalf && nearly( outL[i], inL[i] * 1.5f, 1e-6 );
        check( oneAndAHalf,
               "two identical inputs give channel 0 at 1.5x (0.5x would mean a "
               "silent input 1)" );
    }

    return 0;
}

#endif  // TW_TESTCLAP_PATH

#ifdef TW_TESTVST3_PATH

// The real VST3 load path, against the in-repo fixture module (twtestvst3.cpp).
// This is the M6 gate: LoadLibrary/dlopen -> InitDll -> GetPluginFactory ->
// IComponent/IAudioProcessor/IEditController -> setActive/setProcessing ->
// process -> parameter changes -> the two-chunk state blob.
static int testVst3Backend()
{
    std::cout << "=== VST3 backend (" << TW_TESTVST3_PATH << ") ===" << std::endl;

    tw303aEnvironment env;
    auto             &registry = pluginRegistry();

    // An empty uid means "the first audio-effect class", which is what a
    // one-class module makes unambiguous — and it exercises the path a probe
    // takes before any uid is known.
    twPluginDescriptor desc;
    desc.format = "vst3";
    desc.uid    = "";
    desc.path   = TW_TESTVST3_PATH;
    desc.name   = "TW Test VST3 Gain";

    std::unique_ptr<twPlugin> plugin = registry.instantiate( desc );
    if( !check( plugin != nullptr, "registry instantiates a format=\"vst3\" descriptor" ) )
        return 1;

    check( plugin->ioLayout().audioInputs == 2 && plugin->ioLayout().audioOutputs == 2,
           "the main audio buses report 2-in / 2-out" );
    check( plugin->paramCount() == 1, "IEditController reports 1 parameter" );
    check( plugin->paramInfo( 0 ).name == "Gain", "parameter 0 is named Gain" );
    // VST3 parameters are normalized at the interface and this backend keeps
    // them that way — see the PARAMETER DOMAIN note in twvst3plugin.cc.
    check( nearly( plugin->paramInfo( 0 ).minValue, 0.0 ) &&
               nearly( plugin->paramInfo( 0 ).maxValue, 1.0 ),
           "parameters are exposed in the normalized [0,1] domain" );
    check( nearly( plugin->getParam( 0 ), 1.0 ), "Gain reads its default of 1.0" );
    check( plugin->reportedLatency() == 0, "getLatencySamples reports 0" );

    // --- process(): the default unity gain ---------------------------------
    const std::uint32_t n = 512;
    std::vector<float>  inL( n ), inR( n ), outL( n ), outR( n );
    for( std::uint32_t i = 0; i < n; ++i ) {
        inL[i] = 0.25f + 0.001f * (float)i;
        inR[i] = -0.5f;
    }
    const float *ins[2]  = { inL.data(), inR.data() };
    float       *outs[2] = { outL.data(), outR.data() };

    plugin->prepare( 48000, twPluginInsert::kChunkFrames );
    plugin->process( ins, outs, n );
    bool unity = true;
    for( std::uint32_t i = 0; i < n; ++i )
        unity = unity && nearly( outL[i], inL[i] ) && nearly( outR[i], inR[i] );
    check( unity, "process() at unity gain reproduces the input" );

    // --- setParam(): the ONLY route to the DSP is inputParameterChanges -----
    // The fixture deliberately ignores setParamNormalized, so this assertion
    // fails for a host that writes the controller and stops there — the single
    // most common VST3 host bug, and the reason the fixture is built that way.
    plugin->setParam( 0, 0.5 );
    check( nearly( plugin->getParam( 0 ), 0.5 ), "getParam reflects the edit immediately" );
    plugin->process( ins, outs, n );
    bool halved = true;
    for( std::uint32_t i = 0; i < n; ++i )
        halved = halved && nearly( outL[i], inL[i] * 0.5f, 1e-5 ) &&
                 nearly( outR[i], inR[i] * 0.5f, 1e-5 );
    check( halved,
           "a queued parameter point reaches the processor through "
           "ProcessData::inputParameterChanges" );

    // --- state through our versioned frame ---------------------------------
    // 8-byte header + two length-prefixed chunks (component, controller). The
    // fixture stores 4 bytes of magic and an 8-byte double, and has no separate
    // controller state.
    const std::vector<std::uint8_t> saved = plugin->saveState();
    check( saved[0] == 'T' && saved[1] == 'W' && saved[2] == 'V' && saved[3] == '3',
           "state blob carries the TWV3 magic" );
    // Assert the FRAMING, not a magic total: 8-byte header, then two
    // length-prefixed chunks that must account for every remaining byte.
    if( check( saved.size() >= 8 + 4 + 4, "state blob has room for both chunk headers" ) ) {
        auto u32At = []( const std::vector<std::uint8_t> &b, std::size_t at ) {
            return (std::uint32_t)b[at] | ( (std::uint32_t)b[at + 1] << 8 ) |
                   ( (std::uint32_t)b[at + 2] << 16 ) | ( (std::uint32_t)b[at + 3] << 24 );
        };
        const std::uint32_t compLen = u32At( saved, 8 );
        const std::size_t   ctrlAt  = 8 + 4 + compLen;
        if( check( ctrlAt + 4 <= saved.size(), "the component chunk fits inside the blob" ) ) {
            const std::uint32_t ctrlLen = u32At( saved, ctrlAt );
            check( ctrlAt + 4 + ctrlLen == saved.size(),
                   "the two chunks account for exactly the whole blob" );
            // 4 bytes of magic + an 8-byte double, from twtestvst3.cpp.
            check( compLen == 12, "the component chunk is the fixture's 12-byte payload" );
            // A SINGLE-COMPONENT plugin has no controller state of its own:
            // IComponent::getState and IEditController::getState are the same
            // virtual, so storing it twice would be pure duplication.
            check( ctrlLen == 0, "a single-component plugin stores no controller chunk" );
        }
    }

    plugin->setParam( 0, 0.25 );
    plugin->process( ins, outs, n );   // let the edit land in the plugin
    check( plugin->loadState( saved ), "loadState accepts our own blob" );
    check( nearly( plugin->getParam( 0 ), 0.5 ),
           "loadState restores the saved value and refreshes the host mirror" );

    // Version tolerance (CONTRACT invariant 3): a blob from the future is
    // refused rather than misread, and a foreign/truncated blob cannot crash us.
    std::vector<std::uint8_t> future = saved;
    future[4] = 99;
    check( !plugin->loadState( future ), "a newer state version is refused" );
    check( !plugin->loadState( std::vector<std::uint8_t>{ 1, 2, 3 } ),
           "a truncated state blob is refused" );
    std::vector<std::uint8_t> foreign = saved;
    foreign[0] = 'X';
    check( !plugin->loadState( foreign ), "a foreign state magic is refused" );
    // A CLAP blob must never be readable as a VST3 one, and vice versa: the
    // magics differ precisely so a mis-routed blob is refused, not misread.
    std::vector<std::uint8_t> clapish = saved;
    clapish[2] = 'C';
    clapish[3] = 'P';
    check( !plugin->loadState( clapish ), "a CLAP-framed blob is refused by the VST3 backend" );
    // Truncated CHUNK header (well-formed frame, lying length).
    std::vector<std::uint8_t> shortChunk( saved.begin(), saved.begin() + 8 + 4 + 2 );
    check( !plugin->loadState( shortChunk ), "a blob whose chunk runs past the end is refused" );

    // --- a second instance shares the loaded module -------------------------
    std::unique_ptr<twPlugin> second = registry.instantiate( desc );
    if( check( second != nullptr, "second VST3 instance shares the interned module" ) ) {
        second->prepare( 48000, twPluginInsert::kChunkFrames );
        second->process( ins, outs, n );
        bool independent = true;
        for( std::uint32_t i = 0; i < n; ++i )
            independent = independent && nearly( outL[i], inL[i] );
        check( independent, "the second instance has its own parameter state (unity)" );
    }

    // --- resolving by explicit uid ------------------------------------------
    // What a saved project does: the hex class id round-trips through the
    // descriptor and finds the same class.
    // FOUR audio-effect classes since proposal 55 M3 (the gain effect, the
    // sine instrument, TestSplit and TestDuck); the instrument's separate CONTROLLER
    // class carries kVstComponentControllerClass and must NOT be enumerated as
    // a plugin. FIVE since proposal 60 M1: TestLatency.
    const std::vector<twPluginDescriptor> found = vst3ModuleDescriptors( TW_TESTVST3_PATH );
    check( found.size() == 5, "the module reports exactly five audio-effect classes" );
    const twPluginDescriptor *gainDesc = nullptr;
    const twPluginDescriptor *sineDesc = nullptr;
    for( const twPluginDescriptor &d : found ) {
        if( d.name == "TW Test VST3 Gain" ) gainDesc = &d;
        if( d.name == "TW Test VST3 Sine" ) sineDesc = &d;
    }
    if( check( gainDesc != nullptr, "the gain class is in the descriptor list" ) ) {
        check( gainDesc->format == "vst3", "descriptor format is vst3" );
        check( gainDesc->uid.size() == 32, "uid is a 32-hex-digit class id" );
        check( gainDesc->vendor == "Smaragd", "descriptor carries the vendor" );
        check( !gainDesc->isInstrument, "an Fx subcategory is not an instrument" );
        check( gainDesc->io.audioInputs == 2 && gainDesc->io.audioOutputs == 2,
               "descriptor I/O comes from a live instance" );
        check( !gainDesc->acceptsNotes, "the effect declares no event bus" );
        check( gainDesc->nOutBuses == 1, "the effect has one output bus" );

        twPluginDescriptor byUid = *gainDesc;
        std::unique_ptr<twPlugin> resolved = registry.instantiate( byUid );
        check( resolved != nullptr, "a descriptor resolved by uid instantiates" );
    }
    if( check( sineDesc != nullptr, "the SPLIT instrument class is in the list" ) ) {
        check( sineDesc->isInstrument,
               "an Instrument|Synth subcategory IS an instrument" );
        check( sineDesc->io.audioInputs == 0 && sineDesc->io.audioOutputs == 2,
               "the instrument declares 0 in / stereo out" );
        check( sineDesc->acceptsNotes && sineDesc->eventPortsIn == 1,
               "the scanner records its kEvent input bus (scanner version 2)" );
        check( !sineDesc->emitsNotes, "...and that it emits none" );
    }

    // A path that is not a plugin must fail cleanly, not crash: this is the
    // property the out-of-process probe depends on for corrupt files.
    check( vst3ModuleDescriptors( "definitely-not-a-module.vst3" ).empty(),
           "a missing module yields no descriptors" );

    return 0;
}


// QBX-335: a VST3 edit with NO render after it must be in the processor's
// state chunk (twVst3Plugin::flushQueuedEdits, a zero-sample process() inside
// saveState()), and that flush must never run concurrently with a real
// process(), which processMutex_ supplies. TestGain is the detector for the
// second half: a process() that finds another already inside latches, and
// from then on every process() with audio fails, so the instance passes audio
// through (see the top of twtestvst3.cpp).
static int testVst3ParamFlush()
{
    std::cout << "=== VST3 parameter flush (QBX-335) ===" << std::endl;

    tw303aEnvironment env;
    auto             &registry = pluginRegistry();
    twPluginDescriptor desc;
    desc.format = "vst3";
    desc.uid    = "";
    desc.path   = TW_TESTVST3_PATH;
    desc.name   = "TW Test VST3 Gain";
    std::unique_ptr<twPlugin> plugin = registry.instantiate( desc );
    if( !check( plugin != nullptr, "flush: the VST3 gain instantiates" ) )
        return 1;

    const std::uint32_t n = 512;
    std::vector<float>  inL( n, 0.5f ), inR( n, -0.25f ), outL( n ), outR( n );
    const float *ins[2]  = { inL.data(), inR.data() };
    float       *outs[2] = { outL.data(), outR.data() };
    plugin->prepare( 48000, twPluginInsert::kChunkFrames );
    plugin->process( ins, outs, n );

    // The component chunk's double: 8-byte frame, u32 length, 4-byte magic.
    auto chunkGain = []( const std::vector<std::uint8_t> &b ) {
        double g = -1.0;
        if( b.size() >= 8 + 4 + 12 ) std::memcpy( &g, b.data() + 8 + 4 + 4, sizeof( g ) );
        return g;
    };

    // (a) the unrendered edit is in the chunk.
    plugin->setParam( 0, 0.5 );
    check( nearly( chunkGain( plugin->saveState() ), 0.5 ),
           "flush: a setParam with no process() after it is in the component chunk" );
    plugin->setParam( 0, 0.25 );
    check( nearly( chunkGain( plugin->saveState() ), 0.25 ),
           "flush: and so is the next one" );

    // (b) non-concurrency: one thread renders continuously while this one
    // edits and reads state. Any overlap latches the fixture into failing.
    std::atomic<bool> stop{ false };
    std::thread render( [&]() {
        std::vector<float> l( n, 0.5f ), r( n, -0.25f ), ol( n ), orr( n );
        const float *ri[2] = { l.data(), r.data() };
        float       *ro[2] = { ol.data(), orr.data() };
        while( !stop.load( std::memory_order_acquire ) )
            plugin->process( ri, ro, n );
    } );
    for( int i = 0; i < 2000; ++i ) {
        plugin->setParam( 0, ( i & 1 ) ? 0.5 : 0.25 );
        (void)plugin->saveState();
    }
    stop.store( true, std::memory_order_release );
    render.join();

    plugin->setParam( 0, 0.5 );
    plugin->process( ins, outs, n );
    bool halved = true;
    for( std::uint32_t i = 0; i < n; ++i )
        halved = halved && nearly( outL[i], inL[i] * 0.5f, 1e-5 ) &&
                 nearly( outR[i], inR[i] * 0.5f, 1e-5 );
    check( halved, "flush: no parameter flush ever ran concurrently with a process() "
                   "(the fixture still renders, so it never saw two at once)" );
    return 0;
}

#endif  // TW_TESTVST3_PATH

// ===========================================================================
// Proposal 37 P2 — the EVENT half of the ABI, driven DIRECTLY on twPlugin.
//
// Nothing below goes through twPluginSlotProcessor or twPluginInsert. That is
// deliberate and it is what the phase brief asks for: P2 changes the ABI and
// the backends and NOTHING about the hosting components (proposal 35-B4
// rewrites those, and P3b owns the generator modes). So the harness is a plain
// block pump — 4096-frame calls with an event list — which is exactly the shape
// the processor will use once it exists.
// ===========================================================================

namespace ev36 {

constexpr std::uint32_t kBlock = 4096;
constexpr std::uint32_t kRate  = 48000;

// MIDI velocity 100, normalised — the ABI carries velocity in [0,1]
// (twpluginevents.h), and "velocity 100" in the acceptance criteria is the MIDI
// spelling of it. It is also exactly the 303's accent threshold.
constexpr double kVel100 = 100.0 / 127.0;

// C4. 440 * 2^((60-69)/12) = 261.6256 Hz.
constexpr int    kKeyC4 = 60;
constexpr double kHzC4  = 261.6255653005986;

twEvent noteOn( std::int64_t t, int key, double vel, std::int32_t id )
{
    twEvent e;
    e.time    = t;
    e.kind    = twEventKind::NoteOn;
    e.channel = 0;
    e.key     = (std::int16_t)key;
    e.noteId  = id;
    e.value   = vel;
    return e;
}

twEvent noteOff( std::int64_t t, int key, std::int32_t id )
{
    twEvent e;
    e.time    = t;
    e.kind    = twEventKind::NoteOff;
    e.channel = 0;
    e.key     = (std::int16_t)key;
    e.noteId  = id;   // the host issues the id and the OFF carries the same one
    e.value   = 0.0;
    return e;
}

twEvent paramValue( std::int64_t t, std::uint32_t id, double v )
{
    twEvent e;
    e.time    = t;
    e.kind    = twEventKind::ParamValue;
    e.paramId = id;
    e.value   = v;
    return e;
}

// One rendered take: channel 0 of the main bus, plus whatever the plugin pushed
// back through twEventOut.
struct Take {
    std::vector<float>   mono;
    std::vector<twEvent> out;
    std::uint32_t        dropped = 0;
};

// Render `totalFrames` in kBlock-sized calls, delivering `events` (absolute
// frame times) rebased to each block. This IS the contract under test: the list
// a plugin sees is chunk-relative and sorted.
Take render( twPlugin &p, const std::vector<twEvent> &events,
             std::uint32_t totalFrames, std::uint32_t outChannels = 2 )
{
    Take take;
    take.mono.resize( totalFrames, 0.0f );

    std::vector<std::vector<float>> outBufs( outChannels,
                                             std::vector<float>( kBlock, 0.0f ) );
    std::vector<float *> outPtrs( outChannels );
    for( std::uint32_t c = 0; c < outChannels; ++c ) outPtrs[c] = outBufs[c].data();
    float *const *outBuses[1] = { outPtrs.data() };

    // Host-owned event storage, sized once — never inside the loop, which is
    // the ABI's own rule (no allocation on the render path).
    std::vector<twEvent>      inStore( twEventLimits::kMaxEventsPerBlock );
    std::vector<twEvent>      outStore( twEventLimits::kMaxEventsPerBlock );
    std::vector<std::uint8_t> outArena( 4096 );
    twEventOut               sink;
    sink.setStorage( outStore.data(), (std::uint32_t)outStore.size(),
                     outArena.data(), (std::uint32_t)outArena.size() );

    std::size_t next = 0;
    for( std::uint32_t start = 0; start < totalFrames; start += kBlock ) {
        const std::uint32_t n = std::min( kBlock, totalFrames - start );

        std::uint32_t count = 0;
        while( next < events.size() &&
               events[next].time < (std::int64_t)( start + n ) ) {
            twEvent e = events[next];
            e.time -= (std::int64_t)start;   // CHUNK-RELATIVE, 0..n-1
            inStore[count++] = e;
            ++next;
        }
        twEventList list;
        list.events = inStore.data();
        list.count  = count;

        sink.clear();
        for( std::uint32_t c = 0; c < outChannels; ++c )
            std::fill( outBufs[c].begin(), outBufs[c].end(), 0.0f );

        twProcessContext ctx;
        ctx.position   = (std::int64_t)start;
        ctx.playing    = true;
        ctx.tempoBpm   = 120.0;
        ctx.validFlags = twCtxPosition | twCtxTempo | twCtxTimeSig;

        p.process( nullptr, outBuses, n, list, sink, ctx );

        std::copy( outBufs[0].begin(), outBufs[0].begin() + n,
                   take.mono.begin() + start );
        for( std::uint32_t i = 0; i < sink.count(); ++i ) {
            twEvent e = sink.at( i );
            e.time += (std::int64_t)start;   // back to absolute, for counting
            take.out.push_back( e );
        }
        take.dropped += sink.dropped();
    }
    return take;
}

double peakIn( const std::vector<float> &v, std::size_t from, std::size_t to )
{
    double p = 0.0;
    for( std::size_t i = from; i < to && i < v.size(); ++i )
        p = std::max( p, (double)std::fabs( v[i] ) );
    return p;
}

double rmsIn( const std::vector<float> &v, std::size_t from, std::size_t to )
{
    double sum = 0.0;
    std::size_t n = 0;
    for( std::size_t i = from; i < to && i < v.size(); ++i ) {
        sum += (double)v[i] * (double)v[i];
        ++n;
    }
    return n ? std::sqrt( sum / (double)n ) : 0.0;
}

// Fundamental by autocorrelation over `n` frames, with PARABOLIC INTERPOLATION
// around the peak lag.
//
// The interpolation is not polish: at 48 kHz a 261.6 Hz period is 183.5
// samples, so integer lags alone resolve only to about +/- 0.8 Hz — which would
// sit right on the +/- 1 Hz acceptance band and make the test's verdict depend
// on which side of a sample the period happened to fall. Sub-sample lag makes
// the band mean what it says.
double fundamentalHz( const std::vector<float> &v, std::size_t from, std::size_t n )
{
    if( from + n > v.size() ) return 0.0;
    const std::size_t minLag = kRate / 2000;   // 2 kHz ceiling
    const std::size_t maxLag = kRate / 50;     // 50 Hz floor
    if( n <= maxLag + 2 ) return 0.0;

    auto corr = [&]( std::size_t lag ) {
        double s = 0.0;
        for( std::size_t i = 0; i + lag < n; ++i )
            s += (double)v[from + i] * (double)v[from + i + lag];
        return s;
    };

    std::size_t best = 0;
    double      bestV = -1e30;
    for( std::size_t lag = minLag; lag <= maxLag; ++lag ) {
        const double c = corr( lag );
        if( c > bestV ) { bestV = c; best = lag; }
    }
    if( best <= minLag || best >= maxLag ) return 0.0;

    const double ym = corr( best - 1 ), y0 = bestV, yp = corr( best + 1 );
    const double denom = ( ym - 2.0 * y0 + yp );
    double delta = 0.0;
    if( std::fabs( denom ) > 1e-30 )
        delta = 0.5 * ( ym - yp ) / denom;
    if( delta < -1.0 || delta > 1.0 ) delta = 0.0;
    return (double)kRate / ( (double)best + delta );
}

}  // namespace ev36

// --- AC1 / AC5: one instrument, one protocol -------------------------------
//
// `sineLike` says whether the fixture is one of the ENVELOPE-LESS sine
// instruments, whose steady state has no memory beyond the held-note set. Those
// get the exact assertions: an RMS closed form (+/- 2 %) and EXACT silence after
// the note-off. The 303 has an envelope and filter memory by design, so per
// design D7 it gates PRESENCE and warmth instead — its frequency must be right,
// its level must be real, and its tail must decay.
static void checkInstrument( twPlugin &plugin, const char *label, bool sineLike )
{
    using namespace ev36;

    plugin.prepare( kRate, kBlock );
    plugin.reset();

    check( plugin.capabilities().acceptsNotes,
           std::string( std::string( label ) + ": declares a note input" ).c_str() );

    // AC1. NoteOn(60, vel 100) at offset 1000; NoteOff at 30000.
    const std::uint32_t kOn    = 1000;
    const std::uint32_t kOff   = 30000;
    const std::uint32_t kTotal = kBlock * 12;   // 49152 frames
    std::vector<twEvent> evs = { noteOn( kOn, kKeyC4, kVel100, 7 ),
                                 noteOff( kOff, kKeyC4, 7 ) };

    const Take t = render( plugin, evs, kTotal );

    check( peakIn( t.mono, 0, kOn ) < 1e-6,
           std::string( std::string( label ) + ": EXACT silence before the note-on"
                        ).c_str() );

    // The 303's filter and envelope need a moment to settle into the periodic
    // steady state; the sines are periodic from the first sample.
    const std::size_t anaFrom = kOn + ( sineLike ? 0u : kBlock );
    const double hz = fundamentalHz( t.mono, anaFrom, kBlock );
    check( std::fabs( hz - kHzC4 ) <= 1.0,
           std::string( std::string( label ) + ": fundamental is 261.6 +/- 1 Hz (got "
                        + std::to_string( hz ) + ")" ).c_str() );

    if( sineLike ) {
        // Closed form: one voice, amp = velocity, gain 1 => RMS = vel / sqrt(2).
        const double want = kVel100 / std::sqrt( 2.0 );
        const double got  = rmsIn( t.mono, kOn + 512, kOn + 512 + kBlock * 4 );
        check( std::fabs( got - want ) <= want * 0.02,
               std::string( std::string( label ) + ": RMS is vel/sqrt(2) +/- 2 % (want "
                            + std::to_string( want ) + ", got " + std::to_string( got )
                            + ")" ).c_str() );
        check( peakIn( t.mono, kOff + 1, kTotal ) < 1e-6,
               std::string( std::string( label ) + ": EXACT silence after the note-off"
                            ).c_str() );
    } else {
        // D7: the 303 has an envelope and filter memory, so it gates PRESENCE
        // and warmth rather than an RMS closed form.
        const double held = rmsIn( t.mono, kOn + kBlock, kOn + kBlock * 3 );
        check( held > 0.05,
               std::string( std::string( label ) + ": the held note is audible (RMS "
                            + std::to_string( held ) + " > 0.05)" ).c_str() );
        // Its VCA is a gate with a 6 ms release (the Decay knob sweeps the
        // FILTER, as on the instrument itself), so 512 frames after the note-off
        // the output is exactly zero — the same sharp assertion the sines get,
        // just displaced by the release.
        check( peakIn( t.mono, kOff + 512, kTotal ) < 1e-6,
               std::string( std::string( label ) +
                            ": silence once the 6 ms VCA release has run out"
                            ).c_str() );
    }

    // AC5. reset(), NoteOn at offset 0, 8192 frames, twice => byte-identical.
    // Deterministic reset is a FIXTURE REQUIREMENT, not an observation: every
    // one of these instruments sets phase, voice table and filter state to fixed
    // values in reset(), which is what makes the later render-vs-render byte
    // gates of P3c possible at all.
    const std::vector<twEvent> one = { noteOn( 0, kKeyC4, kVel100, 1 ) };
    plugin.reset();
    const Take a = render( plugin, one, kBlock * 2 );
    plugin.reset();
    const Take b = render( plugin, one, kBlock * 2 );
    check( a.mono.size() == b.mono.size() &&
               std::memcmp( a.mono.data(), b.mono.data(),
                            a.mono.size() * sizeof( float ) ) == 0,
           std::string( std::string( label ) +
                        ": reset + note-on + 8192 frames is byte-identical twice"
                        ).c_str() );
}

// ===========================================================================
// PROPOSAL 37 P3b — the instrument slot: generator modes, the pass-through sum,
// the continuity protocol and the bypass rule.
//
// These drive twPluginSlotProcessor::render() DIRECTLY, at chosen positions and
// with the bypass flag flipped BETWEEN calls. That is deliberate and it is the
// only place the bypass rule can be gated at all: a qxa render always starts
// from the range start, and a page that does not start where the last one ended
// is a REPOSITION (reset + chase + pre-roll), which rebuilds the voices from
// the feed whatever the bypass history was. So "an un-bypass must not resurrect
// stale voices" is only observable across CONTIGUOUS calls with the flag moving
// in between — which a script cannot express and this can. Recorded in the P3b
// PR body as an AC5 deviation, and in plugins/CONTRACT.md.
// ===========================================================================

namespace {

// A 0-in / N-out generator: every note-on adds a DC level of `velocity` to
// every output channel and every note-off takes it away again. DC rather than a
// sine because the questions here are "did the event arrive", "did the sum
// happen" and "was the note-off delivered" — all of which a constant answers
// exactly, with no window, no phase and no tolerance.
class MockGenerator : public twPlugin {
public:
    explicit MockGenerator( int nOut )
    {
        io_.audioInputs  = 0;
        io_.audioOutputs = (std::uint16_t)nOut;
    }

    const twPluginIoLayout &ioLayout() const override { return io_; }
    void prepare( std::uint32_t rate, std::uint32_t maxBlock ) override
    {
        rate_ = rate;
        maxBlock_ = maxBlock;
    }
    void reset() override { level_ = 0.0; notes_ = 0; ++resets_; }

    void process( const float *const *in, float *const *out,
                  std::uint32_t nframes ) override
    {
        const twEventList      none{};
        twEventOut             sink;
        const twProcessContext ctx{};
        float *const *const    buses[1] = { out };
        process( in, buses, nframes, none, sink, ctx );
    }

    void process( const float *const * /*in*/, float *const *const *outBuses,
                  std::uint32_t nframes, const twEventList &events,
                  twEventOut & /*eventsOut*/, const twProcessContext &ctx ) override
    {
        ++calls_;
        lastCtx_ = ctx;
        eventsSeen_ += events.count;
        framesProcessed_ += nframes;
        // QBX-214: WHERE each note-off landed, in project frames, so a test can
        // tell "delivered at its real offset" from "folded to a block start".
        for( std::uint32_t k = 0; k < events.count; ++k )
            if( events.events[k].kind == twEventKind::NoteOff )
                noteOffAt_.push_back( ctx.position + events.events[k].time );
        // QBX-439: and where each note-ON landed - a chase lands at the
        // position the DSP was rebuilt from, which is a held note's PHASE
        // origin on an oscillator that starts at note-on.
        for( std::uint32_t k = 0; k < events.count; ++k )
            if( events.events[k].kind == twEventKind::NoteOn )
                noteOnAt_.push_back( ctx.position + events.events[k].time );
        // QBX-425: the parameter value CHASED at offset 0 of this call, so a
        // test can tell at which timeline position the lanes were evaluated.
        for( std::uint32_t k = 0; k < events.count; ++k )
            if( events.events[k].kind == twEventKind::ParamValue &&
                events.events[k].time == 0 )
                lastParamAt0_ = events.events[k].value;
        std::uint32_t ev = 0;
        float *const *out = ( outBuses ? outBuses[0] : nullptr );
        for( std::uint32_t i = 0; i < nframes; ++i ) {
            while( ev < events.count && events.events[ev].time <= (std::int64_t)i ) {
                const twEvent &e = events.events[ev];
                if( e.kind == twEventKind::NoteOn )  { level_ += e.value; ++notes_; }
                if( e.kind == twEventKind::NoteOff ) {
                    if( notes_ > 0 ) { --notes_; }
                    level_ -= 1.0 * lastOnVelocity_;
                    if( notes_ == 0 ) level_ = 0.0;
                }
                if( e.kind == twEventKind::NoteOn ) lastOnVelocity_ = e.value;
                ++ev;
            }
            if( out ) {
                for( std::uint32_t c = 0; c < io_.audioOutputs; ++c )
                    if( out[c] ) out[c][i] = (float)level_;
            }
        }
        for( ; ev < events.count; ++ev ) {
            const twEvent &e = events.events[ev];
            if( e.kind == twEventKind::NoteOn )  { level_ += e.value; ++notes_; lastOnVelocity_ = e.value; }
            if( e.kind == twEventKind::NoteOff ) { if( notes_ > 0 ) --notes_; if( notes_ == 0 ) level_ = 0.0; }
        }
    }

    std::size_t       paramCount() const override { return 0; }
    twPluginParamInfo paramInfo( std::size_t ) const override { return {}; }
    double            getParam( std::uint32_t ) const override { return 0.0; }
    void              setParam( std::uint32_t, double ) override {}
    std::vector<std::uint8_t> saveState() const override { return {}; }
    bool loadState( const std::vector<std::uint8_t> & ) override { return true; }

    twPluginCapabilities capabilities() const override
    {
        twPluginCapabilities c;
        c.acceptsNotes = true;
        c.isInstrument = true;
        c.notePortsIn  = 1;
        return c;
    }
    std::uint32_t tailFrames() const override { return tail_; }
    void setTail( std::uint32_t t ) { tail_ = t; }

    int  calls() const { return calls_; }
    int  resets() const { return resets_; }
    std::uint32_t eventsSeen() const { return eventsSeen_; }
    std::int64_t  framesProcessed() const { return framesProcessed_; }
    const std::vector<std::int64_t> &noteOffAt() const { return noteOffAt_; }
    const std::vector<std::int64_t> &noteOnAt() const { return noteOnAt_; }
    const twProcessContext &lastCtx() const { return lastCtx_; }
    double lastParamAt0() const { return lastParamAt0_; }

private:
    twPluginIoLayout io_{};
    double           lastParamAt0_ = -1.0;
    std::int64_t     framesProcessed_ = 0;
    std::vector<std::int64_t> noteOffAt_, noteOnAt_;
    std::uint32_t    rate_ = 48000, maxBlock_ = 4096, tail_ = 0;
    double           level_ = 0.0, lastOnVelocity_ = 0.0;
    int              notes_ = 0, calls_ = 0, resets_ = 0;
    std::uint32_t    eventsSeen_ = 0;
    twProcessContext lastCtx_{};
};

// A twEventSource over one hand-built note list, in the MODEL's MIDI domain
// (velocity 0..127) — which is what a real feed carries and what the processor
// has to normalize on its way to the ABI.
class MockEventSource : public twEventSource {
public:
    struct Note {
        std::int64_t start, duration;
        std::int16_t key;
        double       velocity;      // MIDI domain, 0..127
    };

    void add( std::int64_t start, std::int64_t dur, std::int16_t key, double vel )
    {
        notes_.push_back( { start, dur, key, vel } );
    }

    void collect( std::int64_t startPos, std::int64_t len,
                  twEventBlock &out ) const override
    {
        out.clear();
        if( len <= 0 ) return;
        const std::int64_t end = startPos + len;
        for( std::size_t i = 0; i < notes_.size(); ++i ) {
            const Note &n = notes_[i];
            const std::int64_t nEnd = n.start + n.duration;
            // (a) the chase: already sounding at startPos
            if( n.start < startPos && nEnd > startPos ) {
                twHeldNote h;
                h.key = n.key; h.channel = 0; h.velocity = n.velocity;
                h.noteId = (std::int32_t)i; h.start = n.start;
                h.duration = n.duration; h.srcIndex = (std::int64_t)i;
                out.chase.notes.push_back( h );
            }
            // (b) the window's own events, at PAGE-RELATIVE times
            if( n.start >= startPos && n.start < end ) {
                twEvent e;
                e.time = n.start - startPos;
                e.kind = twEventKind::NoteOn;
                e.channel = 0; e.key = n.key; e.noteId = (std::int32_t)i;
                e.value = n.velocity;
                out.events.push_back( e );
            }
            if( nEnd >= startPos && nEnd < end ) {
                twEvent e;
                e.time = nEnd - startPos;
                e.kind = twEventKind::NoteOff;
                e.channel = 0; e.key = n.key; e.noteId = (std::int32_t)i;
                out.events.push_back( e );
            }
        }
        out.chase.sortNotes();
        out.sortEvents();
    }

private:
    std::vector<Note> notes_;
};

// One processor over a MockGenerator, with planar in/out buffers the caller
// owns. No twComponent, no page: render() is the seam under test.
struct GenRig {
    std::shared_ptr<twPluginSlotProcessor> proc;
    MockGenerator                         *gen = nullptr;
    std::shared_ptr<MockEventSource>       feed;
};

GenRig buildGenRig( tw303aEnvironment &env, int nChannels, int nOut )
{
    GenRig r;
    MockGenerator **slot = new MockGenerator *( nullptr );
    r.proc = std::make_shared<twPluginSlotProcessor>(
        env,
        [nOut, slot]() -> std::unique_ptr<twPlugin> {
            MockGenerator *g = new MockGenerator( nOut );
            *slot = g;
            return std::unique_ptr<twPlugin>( g );
        },
        twPluginIoLayout{ 0, (std::uint16_t)nOut } );
    r.proc->setChannelCount( (idx_t)nChannels );
    r.gen = *slot;
    delete slot;
    r.feed = std::make_shared<MockEventSource>();
    r.proc->setEventSource( r.feed );
    return r;
}

// Render `len` frames at `pos`, summing `inLevel` in on every channel.
std::vector<std::vector<float>> renderGen( twPluginSlotProcessor &proc, int nCh,
                                           offset_t pos, length_t len,
                                           float inLevel, int rate,
                                           bool positional = true )
{
    std::vector<std::vector<float>> in( (std::size_t)nCh,
                                        std::vector<float>( (std::size_t)len, inLevel ) );
    std::vector<std::vector<float>> out( (std::size_t)nCh,
                                         std::vector<float>( (std::size_t)len, -99.0f ) );
    std::vector<const float *> inP( (std::size_t)nCh );
    std::vector<float *>       outP( (std::size_t)nCh );
    for( int c = 0; c < nCh; ++c ) {
        inP[(std::size_t)c]  = in[(std::size_t)c].data();
        outP[(std::size_t)c] = out[(std::size_t)c].data();
    }
    proc.render( inP.data(), outP.data(), len, pos, positional, rate );
    return out;
}

}  // namespace

static int testGeneratorSlot()
{
    std::cout << "=== P3b instrument slot: generator modes + continuity ===" << std::endl;

    tw303aEnvironment env;
    env.setSRate( 48000 );
    const int rate = env.getSRate();

    // --- the mapping rows --------------------------------------------------
    {
        GenRig r = buildGenRig( env, 2, 2 );
        check( r.proc->mode() == twPluginSlotMode::DirectGen,
               "0-in/2-out on 2 channels is DirectGen" );
        check( r.proc->isGenerator(), "...and the slot knows it is a generator" );
    }
    {
        GenRig r = buildGenRig( env, 2, 1 );
        check( r.proc->mode() == twPluginSlotMode::MonoSpread,
               "0-in/1-out on 2 channels is MonoSpread" );
    }
    {
        GenRig r = buildGenRig( env, 1, 2 );
        check( r.proc->mode() == twPluginSlotMode::GenFold,
               "0-in/2-out on 1 channel is GenFold" );
    }
    {
        GenRig r = buildGenRig( env, 2, 4 );
        check( r.proc->mode() == twPluginSlotMode::WideGen,
               "0-in/4-out on 2 channels is WideGen (the surplus is aux, P9)" );
    }
    {
        // Narrower than the page but not mono: no defined spread, so refuse.
        GenRig r = buildGenRig( env, 4, 2 );
        check( r.proc->mode() == twPluginSlotMode::Transparent,
               "0-in/2-out on 4 channels has no mapping" );
        check( !r.proc->isGenerator(), "...and is not treated as a generator" );
    }

    // --- the pass-through sum, and its `x + 0.0f == x` corner --------------
    {
        GenRig r = buildGenRig( env, 2, 2 );
        // No notes at all: the output must be the INPUT, bit for bit.
        auto out = renderGen( *r.proc, 2, 0, 8192, 0.25f, rate );
        bool exact = true;
        for( int c = 0; c < 2; ++c )
            for( std::size_t i = 0; i < 8192; ++i )
                if( out[(std::size_t)c][i] != 0.25f ) exact = false;
        check( exact, "an instrument with no notes passes its audio input through "
                      "UNCHANGED (x + 0.0f == x)" );

        // One note at velocity 127 -> 1.0 at the ABI -> level 1.0 on top.
        r.feed->add( 0, 4096, 60, 127.0 );
        r.proc->forgetContinuity();
        out = renderGen( *r.proc, 2, 0, 8192, 0.25f, rate );
        check( nearly( out[0][100], 1.25f, 1e-6 ),
               "...and SUMS the generator onto it while a note sounds" );
        check( nearly( out[1][100], 1.25f, 1e-6 ), "...on every channel" );
        check( nearly( out[0][6000], 0.25f, 1e-6 ),
               "...and only the input remains after the note-off" );
    }

    // --- MonoSpread puts the one voice on every channel --------------------
    {
        GenRig r = buildGenRig( env, 2, 1 );
        r.feed->add( 0, 4096, 60, 127.0 );
        auto out = renderGen( *r.proc, 2, 0, 4096, 0.0f, rate );
        check( nearly( out[0][10], 1.0f, 1e-6 ) && nearly( out[1][10], 1.0f, 1e-6 ),
               "MonoSpread writes the single voice to every page channel" );
    }

    // --- the MIDI -> ABI velocity domain -----------------------------------
    {
        GenRig r = buildGenRig( env, 2, 2 );
        r.feed->add( 0, 4096, 60, 100.0 );      // the model's MIDI domain
        auto out = renderGen( *r.proc, 2, 0, 4096, 0.0f, rate );
        check( nearly( out[0][10], (float)( 100.0 / 127.0 ), 1e-6 ),
               "velocity reaches the ABI NORMALIZED (100 -> 100/127)" );
    }

    // --- the transport context ---------------------------------------------
    {
        GenRig r = buildGenRig( env, 2, 2 );
        twTempoMap map;
        // 150, not 140: tempo is STORED as an integer microseconds-per-quarter
        // (twTempoMap - SMF's own unit), so only a bpm that divides 6e7 exactly
        // comes back exactly. 6e7/150 = 400000. A test that used 140 would be
        // asserting the rounding, not the plumbing.
        map.setBpm( 150.0 );
        r.proc->setTempoMap( map, true );
        renderGen( *r.proc, 2, 96000, 4096, 0.0f, rate );
        const twProcessContext &ctx = r.gen->lastCtx();
        check( ctx.has( twCtxPosition ), "the plugin is told WHERE it is" );
        check( ctx.has( twCtxTempo ) && nearly( ctx.tempoBpm, 150.0, 1e-9 ),
               "...and the project's tempo, because the host actually knows it" );
        check( ctx.has( twCtxPpqPosition ), "...and the quarter-note position" );
    }

    // --- freeze-path only: the legacy pull renders silence ------------------
    {
        GenRig r = buildGenRig( env, 2, 2 );
        r.feed->add( 0, 48000, 60, 127.0 );
        auto out = renderGen( *r.proc, 2, 0, 4096, 0.25f, rate, /*positional=*/false );
        check( out[0][10] == 0.0f,
               "an instrument on the LEGACY PULL is silent by design "
               "(SMARAGD_REVAL_WORKERS=0)" );
    }

    // --- continuity: a reposition rebuilds what a continuous run produced ---
    {
        // A note held from frame 0 to 200000. Render page 2 ([131072, 196608))
        // two ways: continuously from 0, and cold. reset + chase(P-K) + pre-roll
        // must land on the same audio.
        GenRig cont = buildGenRig( env, 2, 2 );
        cont.feed->add( 0, 200000, 60, 127.0 );
        renderGen( *cont.proc, 2, 0, 65536, 0.0f, rate );
        renderGen( *cont.proc, 2, 65536, 65536, 0.0f, rate );
        auto a = renderGen( *cont.proc, 2, 131072, 65536, 0.0f, rate );
        check( cont.gen->resets() == 1,
               "a CONTIGUOUS run resets the plugin exactly once (at its start)" );

        GenRig cold = buildGenRig( env, 2, 2 );
        cold.feed->add( 0, 200000, 60, 127.0 );
        auto b = renderGen( *cold.proc, 2, 131072, 65536, 0.0f, rate );
        bool same = true;
        for( std::size_t i = 0; i < 65536; ++i )
            if( a[0][i] != b[0][i] ) same = false;
        check( same, "a COLD page at 131072 is byte-identical to the continuous "
                     "one: reset + chase + pre-roll rebuilt the held note" );
        check( b[0][0] == a[0][0] && b[0][0] != 0.0f,
               "...and the chased note is sounding from frame 0 of that page" );
    }

    // --- INSTRUMENT BYPASS IS SILENCE, NOT A SHORT-CIRCUIT ------------------
    {
        // A note over [0, 8192). Three CONTIGUOUS 4096-frame calls:
        //   [0, 4096)      unbypassed  -> the note sounds
        //   [4096, 8192)   BYPASSED    -> silent, but the note-off at 8192...
        //   [8192, 12288)  unbypassed  -> ...must have been delivered, so silent
        //
        // A short-circuit bypass (return the input and skip process()) passes
        // the first two and FAILS the third: the voice would still be held.
        GenRig r = buildGenRig( env, 2, 2 );
        r.feed->add( 0, 8192, 60, 127.0 );

        auto a = renderGen( *r.proc, 2, 0, 4096, 0.0f, rate );
        check( nearly( a[0][10], 1.0f, 1e-6 ), "the note sounds before the bypass" );

        r.proc->setBypass( true );
        auto b = renderGen( *r.proc, 2, 4096, 4096, 0.25f, rate );
        check( nearly( b[0][10], 0.25f, 1e-6 ),
               "a bypassed instrument contributes SILENCE - and still passes the "
               "track's own audio through" );

        r.proc->setBypass( false );
        auto c = renderGen( *r.proc, 2, 8192, 4096, 0.0f, rate );
        check( nearly( c[0][10], 0.0f, 1e-6 ),
               "un-bypassing does NOT resurrect the voice: the note-off inside "
               "the bypassed span was delivered" );
        check( r.gen->resets() == 1,
               "...and none of the three calls was a reposition" );
    }

    // --- forgetContinuity() is what the P3c barrier will call ---------------
    {
        GenRig r = buildGenRig( env, 2, 2 );
        r.feed->add( 0, 200000, 60, 127.0 );
        renderGen( *r.proc, 2, 0, 65536, 0.0f, rate );
        const int before = r.gen->resets();
        renderGen( *r.proc, 2, 65536, 65536, 0.0f, rate );
        check( r.gen->resets() == before,
               "a contiguous page does not reset" );
        r.proc->forgetContinuity();
        renderGen( *r.proc, 2, 131072, 65536, 0.0f, rate );
        check( r.gen->resets() == before + 1,
               "forgetContinuity() turns the next page into a reposition (D4)" );
    }

    return gFailures;
}

// ===========================================================================
// QBX-214: a LIVE-OWNED slot that is a little late CATCHES UP, it does not
// reposition.
//
// The live pump renders an armed track block-wise. When it is late by a few
// blocks it used to forget continuity, and an instrument then paid reset +
// chase + pre-roll (a VST3 deactivate/activate cycle, on the live thread) for
// every 256-frame block — heard as garbage on ASIO, where every pump nap was
// late. The slot's half of the fix: a live-owned generator renders the gap with
// its output discarded, which is exactly the state a continuous run would have,
// and a live-owned effect simply carries on. The frozen path is unchanged.
//
// The live-owned half runs on a THREAD OF ITS OWN: markLiveThread() is sticky
// and also sets the render policy to Never, so marking this test's main thread
// would turn every later freezePage in this binary into silence.
// ===========================================================================
static int testLiveCatchUp()
{
    std::cout << "=== QBX-214 live-owned slot: catch-up, not reposition ===" << std::endl;

    tw303aEnvironment env;
    env.setSRate( 48000 );
    const int rate = env.getSRate();
    const length_t gap = twPluginSlotProcessor::kLiveCatchUpMaxFrames;

    // One note over [100, 600) - its note-off falls INSIDE the catch-up gap -
    // and one from 900 that is sounding when the late block arrives.
    auto addNotes = []( MockEventSource &f ) {
        f.add( 100, 500, 60, 127.0 );
        f.add( 900, 1100, 62, 127.0 );
    };

    std::thread live( [&] {
        twRtThreadGuard::markLiveThread();

        // --- a generator, late by three 256-frame blocks -------------------
        GenRig r = buildGenRig( env, 2, 2 );
        addNotes( *r.feed );
        r.proc->setLiveOwned( true );
        renderGen( *r.proc, 2, 0, 256, 0.0f, rate );
        const int          resets0 = r.gen->resets();
        const std::int64_t frames0 = r.gen->framesProcessed();
        auto late = renderGen( *r.proc, 2, 1024, 256, 0.0f, rate );

        check( r.gen->resets() == resets0,
               "QBX-214: a live-owned generator that is 768 frames late is NOT reset" );
        check( r.gen->framesProcessed() - frames0 == 768 + 256,
               "...it renders the gap (768) and the block (256) and nothing else: "
               "no chase, no pre-roll" );
        check( std::find( r.gen->noteOffAt().begin(), r.gen->noteOffAt().end(),
                          (std::int64_t)600 ) != r.gen->noteOffAt().end(),
               "...and the note-off inside the gap reached the plugin at its REAL "
               "position (600)" );

        // The catch-up IS a continuous run, so the late block equals the same
        // frames of an uninterrupted [0, 1280) render.
        GenRig c = buildGenRig( env, 2, 2 );
        addNotes( *c.feed );
        c.proc->setLiveOwned( true );
        auto whole = renderGen( *c.proc, 2, 0, 1280, 0.0f, rate );
        bool same = true;
        for( int ch = 0; ch < 2; ++ch )
            for( std::size_t i = 0; i < 256; ++i )
                if( late[(std::size_t)ch][i] != whole[(std::size_t)ch][1024 + i] )
                    same = false;
        check( same && late[0][0] != 0.0f,
               "...and the late block is byte-identical to a continuous render "
               "(the note from 900 is sounding)" );

        // --- beyond the bound it is a reposition again ---------------------
        GenRig far = buildGenRig( env, 2, 2 );
        addNotes( *far.feed );
        far.proc->setLiveOwned( true );
        renderGen( *far.proc, 2, 0, 256, 0.0f, rate );
        const int farResets = far.gen->resets();
        renderGen( *far.proc, 2, 256 + gap + 1, 256, 0.0f, rate );
        check( far.gen->resets() == farResets + 1,
               "QBX-214: a live-owned generator late by MORE than "
               "kLiveCatchUpMaxFrames repositions (reset + chase + pre-roll)" );

        // --- an effect, late the same way, carries on ----------------------
        MockPlugin **slot = new MockPlugin *( nullptr );
        auto fx = std::make_shared<twPluginSlotProcessor>(
            env,
            [slot]() -> std::unique_ptr<twPlugin> {
                MockPlugin *m = new MockPlugin( 2, 2 );
                *slot = m;
                return std::unique_ptr<twPlugin>( m );
            },
            twPluginIoLayout{ 2, 2 } );
        fx->setChannelCount( 2 );
        MockPlugin *fxPlug = *slot;
        delete slot;
        fx->setLiveOwned( true );
        renderGen( *fx, 2, 0, 256, 0.5f, rate );
        const int fxResets = fxPlug ? fxPlug->resets_ : -1;
        renderGen( *fx, 2, 1024, 256, 0.5f, rate );
        check( fxPlug && fxPlug->resets_ == fxResets,
               "QBX-214: a live-owned EFFECT that is 768 frames late is not reset "
               "(what it did before, when the pump forgot continuity)" );
    } );
    live.join();

    // --- the FROZEN path is unchanged: the same jump is a reposition --------
    {
        GenRig r = buildGenRig( env, 2, 2 );
        addNotes( *r.feed );
        renderGen( *r.proc, 2, 0, 256, 0.0f, rate );
        const int before = r.gen->resets();
        renderGen( *r.proc, 2, 1024, 256, 0.0f, rate );
        check( r.gen->resets() == before + 1,
               "QBX-214: NOT live-owned, the same 768-frame jump still repositions "
               "(plugins inv. 40: a frozen page is a pure function of its position)" );
    }
    {
        MockPlugin **slot = new MockPlugin *( nullptr );
        auto fx = std::make_shared<twPluginSlotProcessor>(
            env,
            [slot]() -> std::unique_ptr<twPlugin> {
                MockPlugin *m = new MockPlugin( 2, 2 );
                *slot = m;
                return std::unique_ptr<twPlugin>( m );
            },
            twPluginIoLayout{ 2, 2 } );
        fx->setChannelCount( 2 );
        MockPlugin *fxPlug = *slot;
        delete slot;
        renderGen( *fx, 2, 0, 256, 0.5f, rate );
        const int before = fxPlug ? fxPlug->resets_ : -1;
        renderGen( *fx, 2, 1024, 256, 0.5f, rate );
        check( fxPlug && fxPlug->resets_ == before + 1,
               "...and a frozen effect still resets on a non-sequential page" );
    }

    return gFailures;
}

// ===========================================================================
// QBX-439: THE FREEZE PATH'S OWN RUN SURVIVES THE PUMP'S DISARM TAIL.
//
// During a disarm tail the pump renders the departing instrument (ownership
// already released) BETWEEN the freeze path's re-frozen pages. Each such page
// used to be a reposition with a fresh pre-roll from max(held note, P - 4 s):
// a note held longer than the cap was chased at another position than on the
// run's previous page - on an oscillator that starts at note-on, a PHASE step
// at the page boundary (measured 0.32 - 0.75 rad in qxa.live_handback_phase).
// Now a frozen page that continues the freeze path's own run REPLAYS the run
// from its origin (resumeFrozenRun_nolock), and every place that forgets
// continuity forgets the run too, so a new run is still a pure function of its
// position (inv. 40).
//
// The pump's blocks run on a thread of their own (markLiveThread is sticky).
// ===========================================================================
static int testFrozenRunResume()
{
    std::cout << "=== QBX-439 the freeze path's run across a pump tail ===" << std::endl;

    tw303aEnvironment env;
    env.setSRate( 48000 );
    const int rate = env.getSRate();
    // A note held from 0 far past the 4 s cap. The run's first page at 262144
    // is chased at 262144 - 192000 = 70144; a fresh page at 327680 would be
    // chased at 135680.
    const offset_t kRunOrigin = 262144 - 192000, kFresh = 327680 - 192000;

    auto pumpBlock = [&]( GenRig &r, offset_t at, int blockRate ) {
        std::thread t( [&] {
            twRtThreadGuard::markLiveThread();
            renderGen( *r.proc, 2, at, 1024, 0.0f, blockRate );
        } );
        t.join();
    };
    // The tail: a frozen page, a pump block, the next frozen page. `between`
    // runs after the first page (a forget site, or nothing). Returns where the
    // last page's DSP was chased.
    auto tail = [&]( const char *what, const std::function<void( GenRig & )> &between,
                     int blockRate, std::int64_t *replayed ) {
        GenRig r = buildGenRig( env, 2, 2 );
        r.feed->add( 0, 1000000, 60, 127.0 );
        renderGen( *r.proc, 2, 262144, 65536, 0.0f, rate );
        between( r );
        pumpBlock( r, 300000, blockRate );
        const std::int64_t f0 = r.gen->framesProcessed();
        const std::size_t  n0 = r.gen->noteOnAt().size();
        renderGen( *r.proc, 2, 327680, 65536, 0.0f, rate );
        if( replayed ) *replayed = r.gen->framesProcessed() - f0 - 65536;
        const std::int64_t at = r.gen->noteOnAt().size() > n0 ? r.gen->noteOnAt().back() : -1;
        std::cout << "     " << what << ": the page at 327680 chased at " << at << std::endl;
        return at;
    };
    auto nothing = []( GenRig & ) {};

    std::int64_t replayed = -1;
    const std::int64_t resumed = tail( "a pump block between two frozen pages", nothing,
                                       rate, &replayed );
    check( resumed == (std::int64_t)kRunOrigin,
           "QBX-439: a frozen page that continues the freeze path's run after a pump "
           "block is chased at the RUN'S origin (70144), not at P - 4 s" );
    check( replayed == 327680 - kRunOrigin,
           "...the run is replayed from its origin to the page, output discarded "
           "(257536 frames), and nothing else" );

    // A page that does NOT continue the run is a reposition as before.
    {
        GenRig r = buildGenRig( env, 2, 2 );
        r.feed->add( 0, 1000000, 60, 127.0 );
        renderGen( *r.proc, 2, 262144, 65536, 0.0f, rate );
        pumpBlock( r, 300000, rate );
        renderGen( *r.proc, 2, 393216, 65536, 0.0f, rate );
        check( r.gen->noteOnAt().back() == 393216 - 192000,
               "QBX-439: a frozen page that skips ahead of its run is a plain "
               "reposition (P - 4 s)" );
    }

    // EVERY FORGET SITE ENDS THE RUN: after it, the next frozen page is a new
    // run, pre-rolled fresh, never the old run replayed.
    check( tail( "forgetContinuity() (the P3c run barrier)",
                 []( GenRig &r ) { r.proc->forgetContinuity(); }, rate, nullptr )
               == (std::int64_t)kFresh,
           "QBX-439: forgetContinuity() ends the freeze path's run" );
    check( tail( "setLiveOwned(true) then (false) (an arm and its hand-back)",
                 []( GenRig &r ) { r.proc->setLiveOwned( true ); r.proc->setLiveOwned( false ); },
                 rate, nullptr ) == (std::int64_t)kFresh,
           "QBX-439: a change of ownership ends the freeze path's run" );
    check( tail( "resetInstances() (the D7 seam)",
                 []( GenRig &r ) { r.proc->resetInstances(); }, rate, nullptr )
               == (std::int64_t)kFresh,
           "QBX-439: resetInstances() ends the freeze path's run" );
    check( tail( "setEventSource() (a new feed)",
                 []( GenRig &r ) {
                     // A new feed object holding the same note (the same object is a no-op).
                     auto f = std::make_shared<MockEventSource>();
                     f->add( 0, 1000000, 60, 127.0 );
                     r.feed = f;
                     r.proc->setEventSource( f );
                 }, rate, nullptr )
               == (std::int64_t)kFresh,
           "QBX-439: a new event source ends the freeze path's run" );
    check( tail( "a legacy (non-positional) pull",
                 [&]( GenRig &r ) { renderGen( *r.proc, 2, 0, 1024, 0.0f, rate, false ); },
                 rate, nullptr ) == (std::int64_t)kFresh,
           "QBX-439: a legacy pull ends the freeze path's run" );
    // The pump block itself at ANOTHER rate re-prepares the plugin: the run
    // ends there, and the page (at that rate from then on) is a new run.
    {
        GenRig r = buildGenRig( env, 2, 2 );
        r.feed->add( 0, 1000000, 60, 127.0 );
        renderGen( *r.proc, 2, 262144, 65536, 0.0f, 44100 );
        pumpBlock( r, 300000, rate );
        renderGen( *r.proc, 2, 327680, 65536, 0.0f, rate );
        check( r.gen->noteOnAt().back() == 327680 - 192000,
               "QBX-439: a rate change (re-prepare) ends the freeze path's run" );
    }
    return gFailures;
}

// ---------------------------------------------------------------------------
// PROPOSAL 60 D10, QBX-425: AN INSTRUMENT'S NOTE FEED AND THE TRANSPORT
// CONTEXT FOLLOW THE MATERIAL. render(..., automationLag = Lin) is what the
// frozen insert hands every page (twPluginInsert::renderPageWide); a folder
// instrument over latent lanes is the generator that sees Lin > 0. The
// generator runs at P - Lin: feed, context, lanes, continuity, chase and
// pre-roll. (The qxa end of it is latency_note_feed_follows.)
// ---------------------------------------------------------------------------
namespace {

std::vector<std::vector<float>> renderGenLag( twPluginSlotProcessor &proc, int nCh,
                                              offset_t pos, length_t len, int rate,
                                              std::uint32_t lag )
{
    std::vector<std::vector<float>> in( (std::size_t)nCh,
                                        std::vector<float>( (std::size_t)len, 0.0f ) );
    std::vector<std::vector<float>> out( (std::size_t)nCh,
                                         std::vector<float>( (std::size_t)len, -99.0f ) );
    std::vector<const float *> inP( (std::size_t)nCh );
    std::vector<float *>       outP( (std::size_t)nCh );
    for( int c = 0; c < nCh; ++c ) {
        inP[(std::size_t)c]  = in[(std::size_t)c].data();
        outP[(std::size_t)c] = out[(std::size_t)c].data();
    }
    proc.render( inP.data(), outP.data(), len, pos, true, rate,
                 nullptr, nullptr, 0, nullptr, 0, lag );
    return out;
}

// A 2-in/2-out EFFECT that copies its input and records the transport
// position of every event-aware call (the automated path).
class CtxEffectMock : public twPlugin {
public:
    CtxEffectMock() { io_.audioInputs = 2; io_.audioOutputs = 2; }
    const twPluginIoLayout &ioLayout() const override { return io_; }
    void prepare( std::uint32_t, std::uint32_t ) override {}
    void reset() override {}
    void process( const float *const *in, float *const *out,
                  std::uint32_t nframes ) override
    {
        for( int c = 0; c < 2; ++c ) std::copy( in[c], in[c] + nframes, out[c] );
    }
    void process( const float *const *in, float *const *const *outBuses,
                  std::uint32_t nframes, const twEventList &events,
                  twEventOut &, const twProcessContext &ctx ) override
    {
        positions.push_back( ctx.position );
        for( std::uint32_t k = 0; k < events.count; ++k )
            if( events.events[k].kind == twEventKind::ParamValue &&
                events.events[k].time == 0 )
                paramAt0.push_back( events.events[k].value );
        process( in, outBuses[0], nframes );
    }
    std::size_t       paramCount() const override { return 1; }
    twPluginParamInfo paramInfo( std::size_t ) const override
    {
        return twPluginParamInfo{ 0, "P", 0.0, 1.0, 0.0, false };
    }
    double getParam( std::uint32_t ) const override { return 0.0; }
    void   setParam( std::uint32_t, double ) override {}
    std::vector<std::uint8_t> saveState() const override { return {}; }
    bool loadState( const std::vector<std::uint8_t> & ) override { return true; }

    std::vector<std::int64_t> positions;
    std::vector<double>       paramAt0;

private:
    twPluginIoLayout io_{};
};

// A linear lane 0 -> 1 over [0, 192000): its value names the frame it was
// read at (v * 192000), so "evaluated at P" and "at P - Lin" differ visibly.
std::map<std::uint32_t, std::shared_ptr<const twAutomationCurve> > rampLane()
{
    std::vector<twCurvePoint> pts;
    pts.push_back( twCurvePoint{ 0,      0.0, twCurveShape::Linear, 0.0 } );
    pts.push_back( twCurvePoint{ 192000, 1.0, twCurveShape::Linear, 0.0 } );
    std::map<std::uint32_t, std::shared_ptr<const twAutomationCurve> > curves;
    curves[0] = std::make_shared<const twAutomationCurve>( pts, 0.0 );
    return curves;
}

bool sameAudio( const std::vector<std::vector<float>> &a,
                const std::vector<std::vector<float>> &b )
{
    if( a.size() != b.size() ) return false;
    for( std::size_t c = 0; c < a.size(); ++c )
        if( a[c] != b[c] ) return false;
    return true;
}

}  // namespace

static int testNoteFeedFollowsMaterial()
{
    std::cout << "=== QBX-425 D10: the note feed and ctx.position at P - Lin ===" << std::endl;

    tw303aEnvironment env;
    env.setSRate( 48000 );
    const int rate = env.getSRate();
    const std::uint32_t lin = 1000;

    // --- inv. 7: Lin 0 is the render it always was --------------------------
    {
        GenRig a = buildGenRig( env, 2, 2 );
        GenRig b = buildGenRig( env, 2, 2 );
        a.feed->add( 5000, 3000, 60, 127.0 );
        b.feed->add( 5000, 3000, 60, 127.0 );
        auto x = renderGen( *a.proc, 2, 0, 16384, 0.0f, rate );
        auto y = renderGenLag( *b.proc, 2, 0, 16384, rate, 0 );
        check( sameAudio( x, y ), "Lin 0: the instrument renders byte for byte as "
                                  "with no lag argument (proposal 60 inv. 7)" );
        check( x[0][4999] == 0.0f && x[0][5000] == 1.0f,
               "...with the note at its own frame" );
    }

    // --- the feed at P - Lin ------------------------------------------------
    {
        GenRig r = buildGenRig( env, 2, 2 );
        r.feed->add( 5000, 3000, 60, 127.0 );
        auto o = renderGenLag( *r.proc, 2, 0, 16384, rate, lin );
        check( o[0][5500] == 0.0f,
               "Lin 1000: the note does NOT sound at its own frame on the page "
               "(the feed at P played it Lin early against the aligned audio)" );
        check( o[0][5999] == 0.0f && o[0][6000] == 1.0f && o[1][6000] == 1.0f,
               "...it starts Lin later on the page, where its material sits" );
        check( o[0][8999] == 1.0f && o[0][9000] == 0.0f,
               "...and its note-off moves with it" );
    }

    // --- ctx.position (and the lanes) at P - Lin, not twice -----------------
    {
        GenRig r = buildGenRig( env, 2, 2 );
        twTempoMap map;
        map.setBpm( 150.0 );
        r.proc->setTempoMap( map, true );
        r.proc->setParamCurves( rampLane() );
        renderGenLag( *r.proc, 2, 96000, 4096, rate, lin );
        const twProcessContext &ctx = r.gen->lastCtx();
        check( ctx.position == 95000,
               "the instrument's transport context is the material's position, "
               "P - Lin (96000 - 1000)" );
        check( nearly( ctx.ppqPos, 95000.0 / 48000.0 * 150.0 / 60.0, 1e-9 ),
               "...and so is the quarter-note position derived from it" );
        check( nearly( r.gen->lastParamAt0(), 95000.0 / 192000.0, 1e-9 ),
               "...and the lanes are read at P - Lin ONCE (95000), not at P and "
               "not at P - 2 Lin" );
    }

    // --- the start of the timeline: P - Lin < 0 -----------------------------
    {
        GenRig r = buildGenRig( env, 2, 2 );
        r.feed->add( 0, 2000, 60, 127.0 );
        auto o = renderGenLag( *r.proc, 2, 0, 4096, rate, lin );
        check( o[0][999] == 0.0f && o[0][1000] == 1.0f,
               "page 0 behind Lin: the first Lin frames are material before the "
               "timeline (silence) and a note at frame 0 sounds at page frame Lin" );
        check( o[0][2999] == 1.0f && o[0][3000] == 0.0f, "...for its full length" );
        check( r.gen->lastCtx().position == -1000,
               "...and the context there is NEGATIVE, the material's own position "
               "(a count-in to the plugin), not clamped to 0" );
    }

    // --- a held note across contiguous pages: one continuous run ------------
    {
        GenRig r = buildGenRig( env, 2, 2 );
        r.feed->add( 2000, 48000, 60, 127.0 );
        renderGenLag( *r.proc, 2, 0, 4096, rate, lin );
        const int resets = r.gen->resets();
        auto o = renderGenLag( *r.proc, 2, 4096, 4096, rate, lin );
        check( r.gen->resets() == resets,
               "contiguous pages at one Lin are contiguous MATERIAL: no reset" );
        bool held = true;
        for( float v : o[0] ) if( v != 1.0f ) held = false;
        check( held, "...and the held note sounds once (1.0), never re-attacked (2.0)" );

        GenRig cold = buildGenRig( env, 2, 2 );
        cold.feed->add( 2000, 48000, 60, 127.0 );
        auto c = renderGenLag( *cold.proc, 2, 4096, 4096, rate, lin );
        check( sameAudio( o, c ), "...and a COLD page there is byte-identical "
                                  "(chase + pre-roll at P - Lin)" );
    }

    // --- the shift moving under a held note (a runtime latency change) ------
    {
        GenRig r = buildGenRig( env, 2, 2 );
        r.feed->add( 0, 100000, 60, 127.0 );
        renderGenLag( *r.proc, 2, 0, 8192, rate, 0 );
        const int resets = r.gen->resets();
        auto o = renderGenLag( *r.proc, 2, 8192, 8192, rate, lin );
        check( r.gen->resets() == resets + 1,
               "Lin moving 0 -> 1000 between pages moves the material back by Lin: "
               "a REPOSITION in the material's domain (reset + chase + pre-roll)" );
        GenRig cold = buildGenRig( env, 2, 2 );
        cold.feed->add( 0, 100000, 60, 127.0 );
        auto c = renderGenLag( *cold.proc, 2, 8192, 8192, rate, lin );
        check( sameAudio( o, c ),
               "...so the page is the cold page at the new Lin, byte for byte, and "
               "the held note is rebuilt once, not doubled" );
        check( o[0][0] == 1.0f && o[0][8191] == 1.0f, "...sounding throughout" );
    }

    // --- a cycle wrap: a page behind the last one ---------------------------
    {
        GenRig r = buildGenRig( env, 2, 2 );
        r.feed->add( 0, 2000, 60, 127.0 );
        r.feed->add( 66000, 2000, 62, 127.0 );
        renderGenLag( *r.proc, 2, 65536, 4096, rate, lin );
        auto o = renderGenLag( *r.proc, 2, 0, 4096, rate, lin );
        GenRig cold = buildGenRig( env, 2, 2 );
        cold.feed->add( 0, 2000, 60, 127.0 );
        cold.feed->add( 66000, 2000, 62, 127.0 );
        auto c = renderGenLag( *cold.proc, 2, 0, 4096, rate, lin );
        check( sameAudio( o, c ),
               "a wrap back to the loop start is a reposition at P - Lin: the page "
               "is the cold one, byte for byte" );
    }

    // --- an EFFECT's transport context ---------------------------------------
    {
        CtxEffectMock *mock = nullptr;
        CtxEffectMock **slot = &mock;
        auto proc = std::make_shared<twPluginSlotProcessor>(
            env,
            [slot]() -> std::unique_ptr<twPlugin> {
                CtxEffectMock *m = new CtxEffectMock();
                *slot = m;
                return std::unique_ptr<twPlugin>( m );
            },
            twPluginIoLayout{ 2, 2 } );
        proc->setChannelCount( 2 );
        proc->setParamCurves( rampLane() );
        renderGenLag( *proc, 2, 96000, 4096, rate, 0 );
        check( mock && mock->positions.size() == 1 && mock->positions[0] == 96000,
               "an automated effect at Lin 0 is told P (inv. 7)" );
        renderGenLag( *proc, 2, 100096, 4096, rate, lin );
        check( mock && mock->positions.size() == 2 && mock->positions[1] == 99096,
               "...and behind Lin 1000 the material's position, P - Lin, where its "
               "lanes are read" );
        check( mock && mock->paramAt0.size() == 2 &&
                   nearly( mock->paramAt0[1], 99096.0 / 192000.0, 1e-9 ),
               "...the lane chased at the same frame as the context names" );
    }

    return gFailures;
}

static int testEventAbi()
{
    using namespace ev36;

    std::cout << "=== proposal 37 P2: events at the twPlugin level ===" << std::endl;

    auto &registry = pluginRegistry();

    // --- AC1/AC5 (a): the in-repo native 303 -------------------------------
    {
        twPluginDescriptor d;
        d.format = "tw";
        d.uid    = "tw.native.303";
        std::unique_ptr<twPlugin> p = registry.instantiate( d );
        if( check( p != nullptr, "the registry instantiates tw.native.303" ) ) {
            check( p->capabilities().isInstrument, "the 303 declares itself an instrument" );
            check( p->ioLayout().audioInputs == 0 && p->ioLayout().audioOutputs == 1,
                   "the 303 is a 0-in / 1-out generator" );
            check( p->audioOutBusCount() == 1, "...with a single output bus" );
            check( p->tailFrames() > 0, "...and reports a tail (its decay)" );
            checkInstrument( *p, "303", /*sineLike=*/false );
        }

        // It is also in the REGISTRY LIST, like twPassThrough — that is how the
        // browser will find it (AC7).
        bool listed = false;
        for( const twPluginDescriptor &e : registry.plugins() )
            if( e.uid == "tw.native.303" ) {
                listed = true;
                check( e.isInstrument, "the registry lists the 303 with isInstrument" );
                check( e.acceptsNotes && e.eventPortsIn == 1,
                       "...and with its event input port" );
                check( e.format == "tw" && e.path.empty(),
                       "...as a linked-in tw plugin with no module path" );
            }
        check( listed, "tw.native.303 is a built-in of the registry" );
    }

#ifdef TW_TESTCLAP_PATH
    // --- AC1/AC5 (b): the CLAP sine instrument -----------------------------
    {
        twPluginDescriptor d;
        d.format = "clap";
        d.uid    = "tw.test.clap.sine";
        d.path   = TW_TESTCLAP_PATH;
        std::unique_ptr<twPlugin> p = registry.instantiate( d );
        if( check( p != nullptr, "the CLAP sine instrument instantiates" ) ) {
            const twPluginCapabilities c = p->capabilities();
            check( c.isInstrument, "clap: the INSTRUMENT feature is read" );
            check( c.acceptsNotes && c.notePortsIn == 1, "clap: one note input port" );
            check( !c.emitsNotes, "clap: the sine emits no notes" );
            // The fixture offers CLAP|MIDI and prefers CLAP; a host that picked
            // MIDI would lose the note ids, so the negotiation is asserted.
            check( c.supportsNoteIds && !c.wantsMidi1Raw,
                   "clap: the CLAP dialect was negotiated (note ids available)" );
            check( c.supportsNoteExpression, "clap: ...so note expressions are too" );
            check( p->audioOutBusCount() == 2,
                   "clap: the main stereo out AND the aux out are discovered" );
            check( p->audioOutBus( 0 ).channels == 2 && p->audioOutBus( 0 ).isMain,
                   "clap: bus 0 is the stereo MAIN out" );
            check( p->audioOutBus( 1 ).channels == 1 && !p->audioOutBus( 1 ).isMain,
                   "clap: bus 1 is the mono aux out" );
            checkInstrument( *p, "clap sine", /*sineLike=*/true );
        }
    }

    // --- QBX-341: the CLAP MIDI 1.0 dialect never writes a velocity-0 Note On
    //
    // tw.test.clap.sine.midi offers ONLY the MIDI dialect, so every note goes
    // out through twClapPlugin's CLAP_EVENT_MIDI writer, and it decodes a Note
    // On at velocity 0 as a Note Off, as a MIDI 1.0 synth must. A note-on
    // whose velocity is below 1 (0.3 in MIDI units here: the model floors
    // its own notes at 1, so only the writer's floor stands between this and
    // the wire) must be written as velocity 1 and sound as the softest note:
    // rms = (1/127)/sqrt(2). Unfloored it was 0x90 60 0 - silence.
    {
        twPluginDescriptor d;
        d.format = "clap";
        d.uid    = "tw.test.clap.sine.midi";
        d.path   = TW_TESTCLAP_PATH;
        std::unique_ptr<twPlugin> p = registry.instantiate( d );
        if( check( p != nullptr, "the MIDI-dialect CLAP sine instantiates" ) ) {
            const twPluginCapabilities c = p->capabilities();
            check( c.acceptsNotes && c.wantsMidi1Raw && !c.supportsNoteIds,
                   "clap midi: the MIDI 1.0 dialect was negotiated" );
            p->prepare( kRate, kBlock );

            auto rmsOf = []( const std::vector<float> &v ) {
                double s = 0.0;
                for( float x : v ) s += (double)x * (double)x;
                return v.empty() ? 0.0 : std::sqrt( s / (double)v.size() );
            };
            const std::uint32_t kTotal = 12 * kBlock;   // ~1 s, ~268 cycles

            p->reset();
            const Take loud = render( *p, { noteOn( 0, kKeyC4, kVel100, 1 ) }, kTotal );
            const double wantLoud = kVel100 / std::sqrt( 2.0 );
            check( std::fabs( rmsOf( loud.mono ) - wantLoud ) < 0.01 * wantLoud,
                   ( "clap midi: control - velocity 100 decodes to (100/127)/sqrt(2) (got "
                     + std::to_string( rmsOf( loud.mono ) ) + ")" ).c_str() );

            p->reset();
            const Take soft = render( *p, { noteOn( 0, kKeyC4, 0.3 / 127.0, 2 ) }, kTotal );
            const double wantSoft = ( 1.0 / 127.0 ) / std::sqrt( 2.0 );
            check( std::fabs( rmsOf( soft.mono ) - wantSoft ) < 0.01 * wantSoft,
                   ( "clap midi: a note-on at velocity 0.3 is written as 0x90 k 1 and "
                     "sounds at (1/127)/sqrt(2) = 0.005568, not as a note-off (got "
                     + std::to_string( rmsOf( soft.mono ) ) + ")" ).c_str() );
        }
    }

    // --- AC4: the arpeggiator's event OUT ----------------------------------
    {
        twPluginDescriptor d;
        d.format = "clap";
        d.uid    = "tw.test.clap.arp";
        d.path   = TW_TESTCLAP_PATH;
        std::unique_ptr<twPlugin> p = registry.instantiate( d );
        if( check( p != nullptr, "the CLAP arpeggiator instantiates" ) ) {
            const twPluginCapabilities c = p->capabilities();
            check( c.acceptsNotes && c.emitsNotes,
                   "arp: note ports in AND out are discovered" );
            check( c.notePortsIn == 1 && c.notePortsOut == 1, "arp: one of each" );

            p->prepare( kRate, kBlock );
            p->reset();

            // ONE held key from frame 0, never released, over 65536 frames.
            const std::uint32_t kTotal = 65536;
            const std::vector<twEvent> held = { noteOn( 0, kKeyC4, 0.8, 42 ) };
            // The arp has no audio ports at all, so there is no output bus to
            // write; only the event lane is under test.
            const Take t = render( *p, held, kTotal, /*outChannels=*/1 );

            // CLOSED FORM. The grid is 4096 frames with a 2048-frame gate, so a
            // key held from frame 0 produces a note-on at 0, 4096, ... and a
            // matching note-off 2048 later; 2048 < 4096, so they never overlap.
            const std::uint32_t kGrid = 4096, kGate = 2048;
            const std::uint32_t wantOn  = ( kTotal + kGrid - 1 ) / kGrid;
            std::uint32_t       wantOff = 0;
            for( std::uint32_t on = 0; on < kTotal; on += kGrid )
                if( on + kGate < kTotal ) ++wantOff;

            std::uint32_t gotOn = 0, gotOff = 0;
            for( const twEvent &e : t.out ) {
                if( e.kind == twEventKind::NoteOn )  ++gotOn;
                if( e.kind == twEventKind::NoteOff ) ++gotOff;
            }
            check( t.dropped == 0, "arp: the host sink never overflowed" );
            check( gotOn == wantOn,
                   ( "arp: note-ons over 65536 frames == ceil(N/grid) == "
                     + std::to_string( wantOn ) + " (got " + std::to_string( gotOn )
                     + ")" ).c_str() );
            check( gotOff == wantOff,
                   ( "arp: every note-on is paired with one note-off ("
                     + std::to_string( wantOff ) + ", got " + std::to_string( gotOff )
                     + ")" ).c_str() );
            // The events come back with the key that was held and a host-visible
            // id, which is what makes them routable later.
            bool keysOk = true;
            for( const twEvent &e : t.out )
                if( e.key != kKeyC4 ) keysOk = false;
            check( keysOk, "arp: every emitted note carries the held key" );
        }
    }

    // --- AC2 (CLAP): a parameter step at EXACTLY the event's frame ----------
    {
        twPluginDescriptor d;
        d.format = "clap";
        d.uid    = "tw.test.clap.gain";
        d.path   = TW_TESTCLAP_PATH;
        std::unique_ptr<twPlugin> p = registry.instantiate( d );
        if( check( p != nullptr, "the CLAP gain effect instantiates" ) ) {
            p->prepare( kRate, kBlock );

            std::vector<float> inA( kBlock, 1.0f ), inB( kBlock, 1.0f );
            std::vector<float> outA( kBlock, 0.0f ), outB( kBlock, 0.0f );
            const float *ins[2]  = { inA.data(), inB.data() };
            float       *outs[2] = { outA.data(), outB.data() };
            float *const *outBuses[1] = { outs };

            twEvent            step = paramValue( 1234, 0, 0.5 );
            twEventList        list;
            list.events = &step;
            list.count  = 1;
            twEventOut         sink;
            twProcessContext   ctx;

            p->process( ins, outBuses, kBlock, list, sink, ctx );

            check( nearly( outA[1233], 1.0, 1e-6 ),
                   "clap: the frame BEFORE the parameter event is still at unity" );
            check( nearly( outA[1234], 0.5, 1e-6 ),
                   "clap: the step lands at EXACTLY frame 1234" );
            check( nearly( outA[kBlock - 1], 0.5, 1e-6 ),
                   "clap: ...and holds to the end of the block" );

            // The clipper (the fixture P3a's ORDER case needs). Gain 2 on a
            // constant 1.0 is 2.0; a threshold of 0.5 hard-clips it AFTER the
            // gain, so the result is the threshold, not 0.5 * input.
            p->setParam( 0, 2.0 );
            p->setParam( 2, 0.5 );
            twEventList none;
            p->process( ins, outBuses, kBlock, none, sink, ctx );
            check( nearly( outA[10], 0.5, 1e-6 ),
                   "clap: clipThreshold hard-clips AFTER the gain (2.0 -> 0.5)" );
            p->setParam( 2, 0.0 );
            p->process( ins, outBuses, kBlock, none, sink, ctx );
            check( nearly( outA[10], 2.0, 1e-6 ),
                   "clap: clipThreshold 0 is OFF, so nothing existing changes" );
        }
    }
#else
    std::cout << "  note CLAP fixtures SKIPPED (built without TW_HAVE_CLAP)" << std::endl;
#endif

#ifdef TW_TESTVST3_PATH
    // --- AC1/AC5 (c) + AC3: the SPLIT VST3 instrument ----------------------
    {
        const std::vector<twPluginDescriptor> all = vst3ModuleDescriptors( TW_TESTVST3_PATH );
        const twPluginDescriptor *sine = nullptr;
        for( const twPluginDescriptor &d : all )
            if( d.name == "TW Test VST3 Sine" ) sine = &d;

        if( check( sine != nullptr, "the VST3 module offers TW Test VST3 Sine" ) ) {
            std::unique_ptr<twPlugin> p = registry.instantiate( *sine );
            if( check( p != nullptr, "the SPLIT VST3 instrument instantiates" ) ) {
                const twPluginCapabilities c = p->capabilities();
                check( c.acceptsNotes && c.notePortsIn == 1,
                       "vst3: the kEvent input bus is discovered" );
                check( c.supportsNoteIds, "vst3: notes carry note ids" );
                check( p->ioLayout().audioOutputs == 2, "vst3: stereo out" );
                checkInstrument( *p, "vst3 sine", /*sineLike=*/true );
            }

            // AC3 — THE TEETH. The same fixture, down a deliberately BROKEN host
            // path: with SMARAGD_VST3_NO_EVENT_BUS=1 the backend does not call
            // activateBus(kEvent, kInput, 0, true), and the plugin — as the spec
            // entitles it to — ignores every note. If this render were NOT
            // silent, the assertion above would be proving nothing.
#if defined( _WIN32 )
            _putenv( (char *)"SMARAGD_VST3_NO_EVENT_BUS=1" );
#else
            setenv( "SMARAGD_VST3_NO_EVENT_BUS", "1", 1 );
#endif
            std::unique_ptr<twPlugin> broken = registry.instantiate( *sine );
            if( check( broken != nullptr, "a second instance for the broken path" ) ) {
                broken->prepare( kRate, kBlock );
                broken->reset();
                const std::vector<twEvent> one = { noteOn( 1000, kKeyC4, kVel100, 3 ) };
                const Take t = render( *broken, one, kBlock * 4 );
                check( peakIn( t.mono, 0, t.mono.size() ) < 1e-6,
                       "vst3: WITHOUT activateBus(kEvent) the instrument is SILENT "
                       "- so the note assertion above has teeth" );
            }
#if defined( _WIN32 )
            _putenv( (char *)"SMARAGD_VST3_NO_EVENT_BUS=" );
#else
            unsetenv( "SMARAGD_VST3_NO_EVENT_BUS" );
#endif
        }
    }

    // --- AC2 (VST3): a parameter point at EXACTLY its sampleOffset ---------
    //
    // The fixture IGNORES setParamNormalized (CONTRACT invariant 22), so only
    // an inputParameterChanges point with the right sampleOffset can move this
    // level. A host that wrote the controller, or that collapsed every point to
    // offset 0, fails here.
    {
        const std::vector<twPluginDescriptor> all = vst3ModuleDescriptors( TW_TESTVST3_PATH );
        const twPluginDescriptor *gain = nullptr;
        for( const twPluginDescriptor &d : all )
            if( d.name == "TW Test VST3 Gain" ) gain = &d;

        if( gain ) {
            std::unique_ptr<twPlugin> p = registry.instantiate( *gain );
            if( check( p != nullptr, "the VST3 gain effect instantiates" ) ) {
                p->prepare( kRate, kBlock );

                std::vector<float> inA( kBlock, 1.0f ), inB( kBlock, 1.0f );
                std::vector<float> outA( kBlock, 0.0f ), outB( kBlock, 0.0f );
                const float *ins[2]  = { inA.data(), inB.data() };
                float       *outs[2] = { outA.data(), outB.data() };
                float *const *outBuses[1] = { outs };

                twEvent          step = paramValue( 1234, 0, 0.5 );
                twEventList      list;
                list.events = &step;
                list.count  = 1;
                twEventOut       sink;
                twProcessContext ctx;

                p->process( ins, outBuses, kBlock, list, sink, ctx );
                check( nearly( outA[1233], 1.0, 1e-6 ),
                       "vst3: the frame BEFORE the parameter point is at unity" );
                check( nearly( outA[1234], 0.5, 1e-6 ),
                       "vst3: the step lands at EXACTLY frame 1234" );
                check( nearly( outA[kBlock - 1], 0.5, 1e-6 ),
                       "vst3: ...and holds to the end of the block" );
            }
        }
    }
#else
    std::cout << "  note VST3 fixtures SKIPPED (built without TW_HAVE_VST3)" << std::endl;
#endif

#ifndef __APPLE__
    // AC1 asks for AU too. AudioUnit hosting is macOS-only (TW_HAVE_AU), so on
    // this platform there is no AU to drive and NOTHING here was verified: the
    // AU event path (aumu/aumi enumeration, MusicDeviceMIDIEvent before the
    // render, AudioUnitScheduleParameters, the output elements) is written to
    // the documented API and has never been compiled, let alone run. Said out
    // loud rather than left as a silent gap.
    std::cout << "  note AU instrument SKIPPED: AudioUnit hosting is macOS-only, and "
                 "this build is not macOS. The AU event path is UNVERIFIED."
              << std::endl;
#endif

    return 0;
}

// ===========================================================================
// PROPOSAL 55 M1: AUX OUTPUT BUSES REACH THE HOST (engine only).
//
// A routed slot renders its aux buses in the SAME process() call as the main
// bus and hangs them on the insert's own page as a SIDE page; a twPluginAuxTap
// reads one bus out of it through an ordinary input plug. These gates hold the
// proposal's AC1.1-AC1.5 to numbers.
// ===========================================================================
namespace {

// A 2-in / 2-out effect with TWO aux buses, counting which overload it is
// driven through. Main = input; aux 1 (stereo) = 3 x input; aux 2 (mono) =
// 5 x input channel 0. Distinct factors, so a tap reading the wrong slice of
// the side page reads a wrong NUMBER rather than a plausible one.
class AuxMock : public twPlugin {
public:
    AuxMock() { io_.audioInputs = 2; io_.audioOutputs = 2; }
    const twPluginIoLayout &ioLayout() const override { return io_; }
    void prepare( std::uint32_t, std::uint32_t ) override { ++prepares_; }
    void process( const float *const *in, float *const *out, std::uint32_t n ) override
    {
        ++legacyCalls_;
        for( int c = 0; c < 2; ++c ) std::memcpy( out[c], in[c], n * sizeof( float ) );
    }
    void process( const float *const *in, float *const *const *outBuses, std::uint32_t n,
                  const twEventList &, twEventOut &, const twProcessContext & ) override
    {
        ++busCalls_;
        for( int c = 0; c < 2; ++c )
            std::memcpy( outBuses[0][c], in[c], n * sizeof( float ) );
        // Read an aux entry only when told it is routed: that is the promise
        // that the array is long enough (twPlugin::setRoutedOutBuses).
        if( ( mask_ & 2u ) && outBuses[1] ) {
            ++aux1Writes_;
            for( int c = 0; c < 2; ++c )
                for( std::uint32_t i = 0; i < n; ++i ) outBuses[1][c][i] = 3.0f * in[c][i];
        }
        if( ( mask_ & 4u ) && outBuses[2] ) {
            for( std::uint32_t i = 0; i < n; ++i ) outBuses[2][0][i] = 5.0f * in[0][i];
        }
    }
    void reset() override { ++resets_; }
    std::size_t       paramCount() const override { return 0; }
    twPluginParamInfo paramInfo( std::size_t ) const override { return {}; }
    double getParam( std::uint32_t ) const override { return 0.0; }
    void   setParam( std::uint32_t, double ) override {}
    std::vector<std::uint8_t> saveState() const override { return {}; }
    bool loadState( const std::vector<std::uint8_t> & ) override { return true; }

    std::size_t audioOutBusCount() const override { return 3; }
    twPluginBusInfo audioOutBus( std::size_t i ) const override
    {
        twPluginBusInfo b;
        if( i == 0 ) { b.channels = 2; b.isMain = true; }
        if( i == 1 ) b.channels = 2;
        if( i == 2 ) b.channels = 1;
        return b;
    }
    void setRoutedOutBuses( std::uint32_t m ) override { mask_ = m; ++maskCalls_; }

    std::atomic<int> legacyCalls_{ 0 }, busCalls_{ 0 }, aux1Writes_{ 0 };
    int              prepares_ = 0, maskCalls_ = 0, resets_ = 0;
    std::uint32_t    mask_ = 0;

private:
    twPluginIoLayout io_{};
};

// A 1-in / 1-out mock with an aux bus: on a stereo page it is DualMono, which
// has no "the plugin's bus 1" (proposal 55 D9).
class MonoAuxMock : public twPlugin {
public:
    MonoAuxMock() { io_.audioInputs = 1; io_.audioOutputs = 1; }
    const twPluginIoLayout &ioLayout() const override { return io_; }
    void prepare( std::uint32_t, std::uint32_t ) override {}
    void process( const float *const *in, float *const *out, std::uint32_t n ) override
    {
        std::memcpy( out[0], in[0], n * sizeof( float ) );
    }
    void reset() override {}
    std::size_t       paramCount() const override { return 0; }
    twPluginParamInfo paramInfo( std::size_t ) const override { return {}; }
    double getParam( std::uint32_t ) const override { return 0.0; }
    void   setParam( std::uint32_t, double ) override {}
    std::vector<std::uint8_t> saveState() const override { return {}; }
    bool loadState( const std::vector<std::uint8_t> & ) override { return true; }
    std::size_t audioOutBusCount() const override { return 2; }
    twPluginBusInfo audioOutBus( std::size_t i ) const override
    {
        twPluginBusInfo b;
        b.channels = 1;
        b.isMain   = ( i == 0 );
        return b;
    }
    void setRoutedOutBuses( std::uint32_t m ) override { told_ = m; }
    std::uint32_t told_ = 0xffffffffu;
private:
    twPluginIoLayout io_{};
};

// A slot over a factory, its insert fed by `source` (or unwired when null).
struct AuxRig {
    std::shared_ptr<twPluginSlotProcessor> proc;
    std::shared_ptr<TestSource>            source;
    std::shared_ptr<twPluginInsert>        insert;
};

AuxRig buildAuxRig( tw303aEnvironment &env, int nChannels, twPluginSlotProcessor::Factory f,
                    twPluginIoLayout io, bool withSource = true )
{
    AuxRig r;
    r.proc = std::make_shared<twPluginSlotProcessor>( env, std::move( f ), io );
    r.proc->setChannelCount( (idx_t)nChannels );
    r.insert = std::make_shared<twPluginInsert>( env, r.proc );
    r.insert->init();
    if( withSource ) {
        r.source = std::make_shared<TestSource>( env, (idx_t)nChannels );
        r.source->init();
        r.insert->setInput( 0, r.source->linkOutput( 0 ) );
    }
    return r;
}

std::shared_ptr<twPluginAuxTap> buildTap( tw303aEnvironment &env,
                                          const std::shared_ptr<twPluginInsert> &insert,
                                          idx_t width, std::uint16_t bus,
                                          std::uint16_t busChannels )
{
    auto tap = std::make_shared<twPluginAuxTap>( env, width, bus, busChannels );
    tap->init();
    tap->setInput( 0, insert->linkOutput( 0 ) );
    return tap;
}

std::shared_ptr<twOutputPage> freezeAt( const std::shared_ptr<twComponent> &c,
                                        offset_t pos, int rate )
{
    return c->requestPage( pos, nullptr, 0, (length_t)twOutputPage::FRAME_CAPACITY,
                           rate, nullptr );
}

bool allZero( const twOutputPage &p, idx_t c, std::size_t n )
{
    const float *s = p.channelPtr( c );
    for( std::size_t i = 0; i < n; ++i )
        if( s[i] != 0.0f ) return false;
    return true;
}

// AC1.1's whole claim, for one backend: a full page at a NON-ZERO position,
// memcmp-equal to the insert's input page on both channels.
void checkSplitCopy( tw303aEnvironment &env, const twPluginDescriptor &desc,
                     const char *label )
{
    auto &registry = pluginRegistry();
    AuxRig r = buildAuxRig( env, 2,
                            [&registry, desc]() { return registry.instantiate( desc ); },
                            twPluginIoLayout{ 2, 2 } );
    check( r.proc->mode() == twPluginSlotMode::Direct,
           ( std::string( label ) + ": a 2->2 split on a stereo page is Direct" ).c_str() );
    r.proc->setRoutedOutBuses( 1u << 1 );
    const std::vector<twAuxBusSlice> lay = r.proc->auxLayout();
    check( lay.size() == 1 && lay[0].bus == 1 && lay[0].offset == 0 && lay[0].channels == 2,
           ( std::string( label ) + ": bus 1 is routed, two channels at offset 0" ).c_str() );

    auto tap = buildTap( env, r.insert, 2, 1, 2 );
    check( tap->mapping() == twPluginAuxTap::Mapping::Copy,
           ( std::string( label ) + ": a 2-channel bus onto a 2-channel page is a COPY" ).c_str() );

    const offset_t pos  = (offset_t)twOutputPage::FRAME_CAPACITY * 3;   // non-zero
    const int      rate = env.getSRate();
    auto tp = freezeAt( tap, pos, rate );
    auto sp = freezeAt( r.source, pos, rate );
    const std::size_t n = twOutputPage::FRAME_CAPACITY;
    bool same = tp && sp && tp->channels() == 2 && tp->validFrames >= n && sp->validFrames >= n;
    for( idx_t c = 0; same && c < 2; ++c )
        same = std::memcmp( tp->channelPtr( c ), sp->channelPtr( c ), n * sizeof( float ) ) == 0;
    check( same, ( std::string( label ) +
                   ": AC1.1 the tap's page is memcmp-EQUAL to the insert's input page, "
                   "both channels, 65536 frames at position 196608" ).c_str() );
    check( !allZero( *tp, 0, n ),
           ( std::string( label ) + ": ...and it is not silence" ).c_str() );
    check( tap->silentRenders() == 0,
           ( std::string( label ) + ": ...and the tap never answered silence" ).c_str() );
}

}  // namespace

static int testAuxBuses()
{
    std::cout << "=== proposal 55 M1: aux output buses reach the host ===" << std::endl;
    tw303aEnvironment env;
    const int rate = env.getSRate();
    const std::size_t N = twOutputPage::FRAME_CAPACITY;

    // ---- AC1.3: an UNROUTED slot is unchanged -------------------------------
    {
        AuxMock *mock = nullptr;
        AuxRig r = buildAuxRig( env, 2,
                                [&mock]() {
                                    auto p = std::make_unique<AuxMock>();
                                    mock = p.get();
                                    return std::unique_ptr<twPlugin>( std::move( p ) );
                                },
                                twPluginIoLayout{ 2, 2 } );
        auto page = freezeInsert( r.insert, 0, rate );
        check( page && !page->aux, "AC1.3 an unrouted slot's page carries NO side page" );
        check( page && page->auxSlices.empty(), "...and no aux layout" );
        const twComponent::PageStats st = r.insert->pageStats();
        check( st.pages == 1 && st.bytes == 2 * twOutputPage::PAGE_SIZE,
               "AC1.3 ...and costs exactly what a 2-channel page cost before: 524288 B" );
        check( mock && mock->legacyCalls_ > 0 && mock->busCalls_ == 0,
               "AC1.3 the processor makes the LEGACY process() call, never the bus-aware one" );
        check( mock && mock->maskCalls_ == 0,
               "AC1.3 ...and never tells the plugin about routing at all" );

        // ---- AC1.4: changing the mask stales the insert's pages ----------
        const std::uint64_t e0 = r.insert->contentEpochNow();
        const int           resets0 = mock ? mock->resets_ : 0;
        r.proc->setRoutedOutBuses( 1u << 1 );
        check( r.insert->contentEpochNow() > e0,
               "AC1.4 setting the mask bumps the insert's content epoch (its pages are stale)" );
        check( mock && mock->mask_ == ( 1u << 1 ) && mock->prepares_ >= 2,
               "AC1.4 ...the plugin learns the mask and is RE-PREPARED, where a format "
               "activates buses" );
        check( mock && mock->resets_ > resets0,
               "QBX-264 ...and RESET: a re-prepare at an unchanged rate resets nothing "
               "in CLAP, so the routing change must say it" );
        auto routed = freezeInsert( r.insert, 0, rate );
        check( routed && routed != page && routed->aux,
               "AC1.4 the next render at the same position is a NEW page, with a side page" );
        check( routed && routed->aux && routed->aux->channels() == 2 &&
                   routed->aux->auxSlices.size() == 1 && routed->aux->auxSlices[0].bus == 1,
               "...two channels wide, stamped with bus 1's slice" );
        check( mock && mock->busCalls_ > 0, "...rendered through the bus-aware call" );
        const twComponent::PageStats st2 = r.insert->pageStats();
        check( st2.bytes == 4 * twOutputPage::PAGE_SIZE,
               "T11 a routed stereo aux costs 256 kB per channel per cached page: 1048576 B "
               "(main + side), counted in the insert's page statistics" );

        // The aux content: 3 x the input, read through a tap.
        auto tap = buildTap( env, r.insert, 2, 1, 2 );
        auto tp  = freezeAt( tap, 0, rate );
        auto sp  = freezeAt( r.source, 0, rate );
        bool exact = tp && sp;
        for( idx_t c = 0; exact && c < 2; ++c )
            for( std::size_t i = 0; exact && i < N; ++i )
                exact = tp->channelPtr( c )[i] == 3.0f * sp->channelPtr( c )[i];
        check( exact, "the tap reads bus 1 (3 x input) out of the side page, both channels" );

        // ...and back to unrouted: no side page again, and the mock is told.
        const std::uint64_t e1 = r.insert->contentEpochNow();
        r.proc->setRoutedOutBuses( 0 );
        check( r.insert->contentEpochNow() > e1, "clearing the mask stales the pages too" );
        auto cleared = freezeInsert( r.insert, 0, rate );
        check( cleared && !cleared->aux, "...and the next page carries no side page" );
        check( mock && mock->mask_ == 0, "...and the plugin is told nothing is routed" );
    }

    // ---- T10: a side page from another mask renders silence, never past it --
    {
        AuxRig r = buildAuxRig( env, 2, []() { return std::make_unique<AuxMock>(); },
                                twPluginIoLayout{ 2, 2 } );
        r.proc->setRoutedOutBuses( 1u << 2 );   // ONLY the mono bus 2
        auto wantBus1 = buildTap( env, r.insert, 2, 1, 2 );
        auto p1 = freezeAt( wantBus1, 0, rate );
        check( p1 && allZero( *p1, 0, N ) && allZero( *p1, 1, N ),
               "T10 a tap for bus 1 over a side page holding only bus 2 renders SILENCE" );
        check( wantBus1->silentRenders() >= 1, "...and counts it" );
        auto wrongWidth = buildTap( env, r.insert, 2, 2, 2 );   // bus 2 IS mono
        auto p2 = freezeAt( wrongWidth, 0, rate );
        check( p2 && allZero( *p2, 0, N ) && wrongWidth->silentRenders() >= 1,
               "T10 a tap built for a width the side page's slice does not have is silent" );
        auto bus2 = buildTap( env, r.insert, 2, 2, 1 );
        auto p3 = freezeAt( bus2, 0, rate );
        auto sp = freezeAt( r.source, 0, rate );
        bool spread = p3 && sp;
        for( std::size_t i = 0; spread && i < N; ++i )
            spread = p3->channelPtr( 0 )[i] == 5.0f * sp->channelPtr( 0 )[i] &&
                     p3->channelPtr( 1 )[i] == p3->channelPtr( 0 )[i];
        check( spread, "D4 MonoSpread: the mono bus 2 (5 x ch0) on both channels of the tap" );

        // A render IN FLIGHT across mask changes: one thread renders the tap
        // while another flips the routed bus between 1 and 2. Every page the
        // tap produces must be either the exact aux (3 x input) or silence --
        // never a mixture, never another bus's samples, never a crash.
        auto tap = buildTap( env, r.insert, 2, 1, 2 );
        std::atomic<bool> stop{ false };
        std::atomic<int>  bad{ 0 }, copies{ 0 }, silences{ 0 };
        std::atomic<int> flips{ 0 };
        std::thread flipper( [&]() {
            // Flips until the renders are done, so every render can race one.
            for( int k = 0; !stop.load(); ++k ) {
                r.proc->setRoutedOutBuses( ( k & 1 ) ? ( 1u << 1 ) : ( 1u << 2 ) );
                ++flips;
                std::this_thread::yield();
            }
        } );
        for( int k = 0; k < 60; ++k ) {
            const offset_t pos = (offset_t)( k & 1 ) * (offset_t)N;
            tap->bumpContentEpoch();
            auto tp = freezeAt( tap, pos, rate );
            auto src = freezeAt( r.source, pos, rate );
            if( !tp || !src ) { ++bad; continue; }
            const bool silent = allZero( *tp, 0, N ) && allZero( *tp, 1, N );
            bool copy = true;
            for( idx_t c = 0; copy && c < 2; ++c )
                for( std::size_t i = 0; copy && i < N; ++i )
                    copy = tp->channelPtr( c )[i] == 3.0f * src->channelPtr( c )[i];
            if( copy ) ++copies; else if( silent ) ++silences; else ++bad;
        }
        stop.store( true );
        flipper.join();
        std::cout << "       T10 race: " << copies.load() << " exact, " << silences.load()
                  << " silent, " << bad.load() << " other, over " << flips.load()
                  << " mask flips" << std::endl;
        check( bad.load() == 0,
               "T10 a render across mask changes is the exact aux or silence, nothing else" );
    }

    // ---- D4: the FOLD row, and the REFUSED row ------------------------------
    {
        AuxRig r = buildAuxRig( env, 2, []() { return std::make_unique<AuxMock>(); },
                                twPluginIoLayout{ 2, 2 } );
        r.proc->setRoutedOutBuses( 1u << 1 );
        auto fold = buildTap( env, r.insert, 1, 1, 2 );   // stereo bus onto mono
        check( fold->mapping() == twPluginAuxTap::Mapping::Fold, "D4 2 -> 1 is the FOLD row" );
        auto fp = freezeAt( fold, 0, rate );
        auto sp = freezeAt( r.source, 0, rate );
        bool mean = fp && sp && fp->channels() == 1;
        for( std::size_t i = 0; mean && i < N; ++i )
            mean = fp->channelPtr( 0 )[i] ==
                   0.5f * ( 3.0f * sp->channelPtr( 0 )[i] + 3.0f * sp->channelPtr( 1 )[i] );
        check( mean, "D4 FOLD: the mono tap is the mean of the stereo bus's pair" );

        auto refused = buildTap( env, r.insert, 4, 1, 2 );   // 2 onto 4: no row
        check( refused->mapping() == twPluginAuxTap::Mapping::Refused,
               "D4 2 -> 4 has no row and is REFUSED" );
        check( refused->describe() == "bus=1|busChannels=2|width=4|mapping=refused",
               "...and describe() says so" );
        auto rp = freezeAt( refused, 0, rate );
        bool silent = rp && rp->channels() == 4;
        for( idx_t c = 0; silent && c < 4; ++c ) silent = allZero( *rp, c, N );
        check( silent, "...and renders silence" );
    }

    // ---- the WIDTH-1 page: the side page is hung on a narrow page too -------
    {
        // A 2->2 plugin on ONE channel is MonoFold (both inputs read the one
        // channel), and at width 1 the page goes through renderPageNarrow.
        AuxRig r = buildAuxRig( env, 1, []() { return std::make_unique<AuxMock>(); },
                                twPluginIoLayout{ 2, 2 } );
        check( r.proc->mode() == twPluginSlotMode::MonoFold, "a 2->2 plugin on 1 channel folds" );
        r.proc->setRoutedOutBuses( 1u << 2 );
        auto page = freezeInsert( r.insert, 0, rate );
        check( page && page->channels() == 1 && page->aux && page->aux->channels() == 1,
               "a width-1 insert page carries its side page (renderPageNarrow)" );
        auto tap = buildTap( env, r.insert, 1, 2, 1 );
        auto tp = freezeAt( tap, 0, rate );
        auto sp = freezeAt( r.source, 0, rate );
        bool exact = tp && sp;
        for( std::size_t i = 0; exact && i < N; ++i )
            exact = tp->channelPtr( 0 )[i] == 5.0f * sp->channelPtr( 0 )[i];
        check( exact, "...and a width-1 tap copies the mono bus out of it" );
    }

    // ---- D9: DualMono cannot route ------------------------------------------
    {
        MonoAuxMock *first = nullptr;
        AuxRig r = buildAuxRig( env, 2,
                                [&first]() {
                                    auto p = std::make_unique<MonoAuxMock>();
                                    if( !first ) first = p.get();
                                    return std::unique_ptr<twPlugin>( std::move( p ) );
                                },
                                twPluginIoLayout{ 1, 1 } );
        check( r.proc->mode() == twPluginSlotMode::DualMono, "a 1->1 plugin on 2 channels is DualMono" );
        r.proc->setRoutedOutBuses( 1u << 1 );
        check( r.proc->routedOutBuses() == ( 1u << 1 ), "D9 the mask is KEPT on a DualMono slot" );
        check( r.proc->auxLayout().empty(), "D9 ...but nothing is routed" );
        check( first && first->told_ == 0xffffffffu,
               "D9 ...and no instance is told to expect a bus array it will not get" );
        auto page = freezeInsert( r.insert, 0, rate );
        check( page && !page->aux, "D9 ...so its pages carry no side page" );
    }

    // ---- AC1.2: the INSTRUMENT row, through tw.test.clap.sine's mono aux ----
#ifdef TW_TESTCLAP_PATH
    {
        auto &registry = pluginRegistry();
        twPluginDescriptor desc;
        desc.format = "clap";
        desc.uid    = "tw.test.clap.sine";
        desc.path   = TW_TESTCLAP_PATH;
        desc.name   = "Smaragd Test Sine";
        AuxRig r = buildAuxRig( env, 2, [&registry, desc]() { return registry.instantiate( desc ); },
                                twPluginIoLayout{ 0, 2 }, /*withSource=*/false );
        auto feed = std::make_shared<MockEventSource>();
        feed->add( 100, 1000000, 69, 100.0 );   // A4, velocity 100, held all page
        r.proc->setEventSource( feed );
        check( r.proc->mode() == twPluginSlotMode::DirectGen,
               "the sine instrument on a stereo page is DirectGen" );
        r.proc->setRoutedOutBuses( 1u << 1 );
        const std::vector<twAuxBusSlice> lay = r.proc->auxLayout();
        check( lay.size() == 1 && lay[0].channels == 1, "its aux bus 1 is mono" );
        auto tap = buildTap( env, r.insert, 2, 1, 1 );
        check( tap->mapping() == twPluginAuxTap::Mapping::Spread, "mono onto stereo is the SPREAD row" );
        auto tp = freezeAt( tap, 0, rate );
        auto ip = freezeInsert( r.insert, 0, rate );
        bool both = tp && ip, half = tp && ip;
        double energy = 0.0;
        for( std::size_t i = 0; tp && ip && i < N; ++i ) {
            const float a = tp->channelPtr( 0 )[i], b = tp->channelPtr( 1 )[i];
            both = both && a == b;
            half = half && a == 0.5f * ip->channelPtr( 0 )[i];
            energy += (double)a * a;
        }
        check( both, "AC1.2 both channels of the tap are equal (MonoSpread)" );
        check( half, "AC1.2 ...and each sample is EXACTLY 0.5 x the insert's main channel 0" );
        check( energy > 1.0, "...and it is not silence" );
    }

    // ---- AC1.1 (CLAP) ------------------------------------------------------
    {
        twPluginDescriptor desc;
        desc.format = "clap";
        desc.uid    = "tw.test.clap.split";
        desc.path   = TW_TESTCLAP_PATH;
        desc.name   = "Smaragd Test Split";
        auto probe = pluginRegistry().instantiate( desc );
        if( check( probe != nullptr, "tw.test.clap.split instantiates" ) ) {
            check( probe->audioOutBusCount() == 2 && probe->audioOutBus( 1 ).channels == 2 &&
                       !probe->audioOutBus( 1 ).isMain,
                   "...with a stereo AUX output as bus 1" );
            check( probe->audioInBusCount() == 1 && probe->audioInBus( 0 ).channels == 2,
                   "...and one stereo input bus" );
            probe.reset();
            checkSplitCopy( env, desc, "CLAP split" );
        }
    }
#endif

    // ---- AC1.1 + AC1.5 (VST3) ---------------------------------------------
#ifdef TW_TESTVST3_PATH
    {
        twPluginDescriptor desc;
        for( const twPluginDescriptor &d : vst3ModuleDescriptors( TW_TESTVST3_PATH ) )
            if( d.name == "TW Test VST3 Split" ) desc = d;
        if( check( !desc.uid.empty(), "TestSplit is in the VST3 fixture module" ) ) {
            checkSplitCopy( env, desc, "VST3 TestSplit" );

            // AC1.5: the routed aux output is ACTIVATED at prepare(), an
            // unrouted one is not. TestSplit reports its activation as one
            // frame of tail (see the fixture), read live from the plugin.
            auto plugin = pluginRegistry().instantiate( desc );
            if( check( plugin != nullptr, "TestSplit instantiates" ) ) {
                plugin->prepare( 48000, twPluginInsert::kChunkFrames );
                check( plugin->tailFrames() == 0, "AC1.5 unrouted: the aux bus is NOT activated" );
                plugin->setRoutedOutBuses( 1u << 1 );
                plugin->prepare( 48000, twPluginInsert::kChunkFrames );
                check( plugin->tailFrames() == 1, "AC1.5 routed: prepare() ACTIVATES the aux bus" );
                plugin->setRoutedOutBuses( 0 );
                plugin->prepare( 48000, twPluginInsert::kChunkFrames );
                check( plugin->tailFrames() == 0, "AC1.5 unrouted again: prepare() deactivates it" );
            }
        }
    }
#endif
    return 0;
}

// ===========================================================================
// Proposal 55 M3: sidechain inputs, engine only.
//
// An insert's OPTIONAL port 1 carries a KEY page; the processor maps it onto
// the plugin's first non-main input bus by D4's key rows and calls the
// bus-aware processBuses(). These gates hold AC3.1-AC3.5 to numbers.
// ===========================================================================
namespace {

// A wide source whose every sample is a pure function of (channel, position).
class FnSource : public twComponent {
public:
    using Fn = std::function<float( idx_t, offset_t )>;
    FnSource( tw303aEnvironment &env, idx_t channels, Fn fn )
        : twComponent( env ), channels_( channels < 1 ? 1 : channels ), fn_( std::move( fn ) ) {}

    idx_t getNInputs() const override  { return 0; }
    idx_t getNOutputs() const override { return 1; }
    idx_t getOutputChannels() const override { return channels_; }
    const char *getInputName( idx_t ) const override  { return nullptr; }
    const char *getOutputName( idx_t ) const override { return nullptr; }
    void createOutputLatches() override
    {
        pOutputLatches_.resize( 1 );
        pOutputLatches_[0] = std::make_shared<twStreamingLatch>( shared_from_this(), 0, 4096 );
    }
    void reset() override {}
    bool isSeekable() const override { return true; }
    bool usesSerialCursor() const override { return true; }
    int  seekTo( offset_t o ) override { pos_ = o; return 0; }
    length_t renderPageWide( twOutputPage &page, length_t frames,
                             const sample_t *, length_t ) override
    {
        length_t n = std::min<length_t>( frames, (length_t)page.channelFrames() );
        for( idx_t c = 0; c < (idx_t)page.channels(); ++c )
            for( length_t i = 0; i < n; ++i ) page.channelPtr( c )[i] = fn_( c, pos_ + i );
        pos_ += n;
        return n;
    }
    length_t renderFrames( sample_t *out, length_t len, const sample_t *, length_t,
                           idx_t ) override
    {
        for( length_t i = 0; i < len; ++i ) out[i] = fn_( 0, pos_ + i );
        pos_ += len;
        return len;
    }
    float value( idx_t c, offset_t p ) const { return fn_( c, p ); }

private:
    idx_t    channels_;
    Fn       fn_;
    offset_t pos_ = 0;
};

constexpr offset_t kKeyOn  = 16384;
constexpr offset_t kKeyOff = 40960;
constexpr offset_t kHold   = 2048;

// AC3.1's material: a constant sine as the main input (channel 1 at a
// different level, so a swapped pair shows), a sine BURST in [16384, 40960)
// as the key, silence elsewhere.
float mainSine( idx_t c, offset_t p )
{
    const double s = std::sin( 2.0 * 3.14159265358979323846 * 440.0 * (double)p / 48000.0 );
    return (float)( ( c == 0 ? 0.5 : 0.3 ) * s );
}
float keyBurst( idx_t, offset_t p )
{
    if( p < kKeyOn || p >= kKeyOff ) return 0.0f;
    return (float)( 0.5 * std::sin( 2.0 * 3.14159265358979323846 * 1000.0 *
                                    (double)( p - kKeyOn ) / 48000.0 ) );
}

double rmsOf( const twOutputPage &pg, idx_t c, offset_t a, offset_t b )
{
    double e = 0.0;
    for( offset_t i = a; i < b; ++i ) {
        const double v = pg.channelPtr( c )[i];
        e += v * v;
    }
    return std::sqrt( e / (double)( b - a ) );
}

std::shared_ptr<FnSource> makeFn( tw303aEnvironment &env, idx_t ch, FnSource::Fn fn )
{
    auto f = std::make_shared<FnSource>( env, ch, std::move( fn ) );
    f->init();
    return f;
}

// A plugin with a configurable main layout and a sidechain bus of S channels
// (S = 0: none). Through processBuses() it writes out[c] = key[c % S] when a
// key is handed, which makes the MAPPING the slot chose directly readable on
// the page; otherwise out = in. It counts which overload it was driven
// through and what it was told.
class KeyMock : public twPlugin {
public:
    KeyMock( int nIn, int nOut, int s ) : s_( s )
    {
        io_.audioInputs  = (std::uint16_t)nIn;
        io_.audioOutputs = (std::uint16_t)nOut;
    }
    const twPluginIoLayout &ioLayout() const override { return io_; }
    void prepare( std::uint32_t, std::uint32_t ) override { ++prepares_; }
    void process( const float *const *in, float *const *out, std::uint32_t n ) override
    {
        ++legacyCalls_;
        copyIn( in, out, n );
    }
    void process( const float *const *in, float *const *const *outBuses, std::uint32_t n,
                  const twEventList &, twEventOut &, const twProcessContext & ) override
    {
        ++eventCalls_;
        copyIn( in, outBuses[0], n );
    }
    void processBuses( const float *const *const *inBuses, float *const *const *outBuses,
                       std::uint32_t n, const twEventList &, twEventOut &,
                       const twProcessContext & ) override
    {
        ++busCalls_;
        float *const *out = outBuses[0];
        // Read bus 1 only when told it is fed: that is the promise.
        const float *const *key = ( ( mask_ & 2u ) && s_ > 0 ) ? inBuses[1] : nullptr;
        if( !key ) { copyIn( inBuses[0], out, n ); return; }
        ++keyedCalls_;
        if( s_ == 2 )
            for( std::uint32_t i = 0; i < n; ++i )
                if( key[0][i] != key[1][i] ) ++keyMismatch_;
        for( int c = 0; c < io_.audioOutputs; ++c )
            std::memcpy( out[c], key[c % s_], n * sizeof( float ) );
    }
    void reset() override {}
    std::size_t       paramCount() const override { return 0; }
    twPluginParamInfo paramInfo( std::size_t ) const override { return {}; }
    double getParam( std::uint32_t ) const override { return 0.0; }
    void   setParam( std::uint32_t, double ) override {}
    std::vector<std::uint8_t> saveState() const override { return {}; }
    bool loadState( const std::vector<std::uint8_t> & ) override { return true; }
    std::size_t audioInBusCount() const override
    {
        return ( io_.audioInputs > 0 || s_ > 0 ? 1u : 0u ) + ( s_ > 0 ? 1u : 0u );
    }
    twPluginBusInfo audioInBus( std::size_t i ) const override
    {
        twPluginBusInfo b;
        if( i == 0 ) { b.channels = io_.audioInputs; b.isMain = true; }
        if( i == 1 && s_ > 0 ) b.channels = (std::uint16_t)s_;
        return b;
    }
    void setRoutedInBuses( std::uint32_t m ) override { mask_ = m; ++maskCalls_; }

    std::atomic<int> legacyCalls_{ 0 }, eventCalls_{ 0 }, busCalls_{ 0 }, keyedCalls_{ 0 };
    std::atomic<long> keyMismatch_{ 0 };
    int              prepares_ = 0, maskCalls_ = 0;
    std::uint32_t    mask_ = 0;

private:
    void copyIn( const float *const *in, float *const *out, std::uint32_t n )
    {
        for( int c = 0; c < io_.audioOutputs; ++c ) {
            if( c < io_.audioInputs && in && in[c] )
                std::memcpy( out[c], in[c], n * sizeof( float ) );
            else
                std::memset( out[c], 0, n * sizeof( float ) );
        }
    }
    twPluginIoLayout io_{};
    int              s_;
};

struct KeyRig {
    std::shared_ptr<twPluginSlotProcessor> proc;
    std::shared_ptr<FnSource>              main, key;
    std::shared_ptr<twPluginInsert>        insert;
    KeyMock                               *mock = nullptr;   // instance 0
};

// A slot of KeyMock(nIn, nOut, S) on a `width` page, its main input a
// position ramp, keyed (when keyWidth > 0) from a source of keyWidth
// channels whose channel c is (c+1) x keyBurst.
KeyRig buildKeyRig( tw303aEnvironment &env, int width, int nIn, int nOut, int S,
                    int keyWidth )
{
    KeyRig r;
    KeyMock **first = &r.mock;
    r.proc = std::make_shared<twPluginSlotProcessor>(
        env,
        [nIn, nOut, S, first]() {
            auto p = std::make_unique<KeyMock>( nIn, nOut, S );
            if( !*first ) *first = p.get();
            return std::unique_ptr<twPlugin>( std::move( p ) );
        },
        twPluginIoLayout{ (std::uint16_t)nIn, (std::uint16_t)nOut } );
    r.proc->setChannelCount( (idx_t)width );
    r.insert = std::make_shared<twPluginInsert>( env, r.proc );
    r.insert->init();
    r.main = makeFn( env, (idx_t)width,
                     []( idx_t c, offset_t p ) { return (float)( c + 1 ) * 0.001f * (float)( p % 97 ); } );
    r.insert->setInput( 0, r.main->linkOutput( 0 ) );
    if( keyWidth > 0 ) {
        r.key = makeFn( env, (idx_t)keyWidth,
                        []( idx_t c, offset_t p ) { return (float)( c + 1 ) * keyBurst( c, p ); } );
        r.insert->setKeySource( r.key );
    }
    return r;
}

struct DuckNumbers {
    double inKey[2]  = { 0, 0 };   // RMS out / RMS dry over [16384+2048, 40960)
    double before[2] = { 0, 0 };   // ...over [0, 16384)
    double after[2]  = { 0, 0 };   // ...over [40960+2048, 65536)
    bool   ok = false;
};

// AC3.1's measurement, for one backend: a 2-channel slot of `desc`, main =
// mainSine, keyed (or not) from a 2-channel keyBurst, one page at 0.
DuckNumbers measureDuck( tw303aEnvironment &env, const twPluginDescriptor &desc,
                         bool keyed, twPlugin **instanceOut = nullptr,
                         std::shared_ptr<twPluginInsert> *insertOut = nullptr )
{
    // The sources outlive this call whenever the insert does: a plug does not
    // keep its producer alive, and a dead producer reads as silence.
    static std::vector<std::shared_ptr<twComponent>> keepAlive;
    DuckNumbers d;
    auto &registry = pluginRegistry();
    auto proc = std::make_shared<twPluginSlotProcessor>(
        env, [&registry, desc]() { return registry.instantiate( desc ); },
        twPluginIoLayout{ 2, 2 } );
    proc->setChannelCount( 2 );
    auto insert = std::make_shared<twPluginInsert>( env, proc );
    insert->init();
    auto main = makeFn( env, 2, mainSine );
    insert->setInput( 0, main->linkOutput( 0 ) );
    auto key = makeFn( env, 2, keyBurst );
    if( keyed ) insert->setKeySource( key );
    if( insertOut ) { keepAlive.push_back( main ); keepAlive.push_back( key ); }
    if( instanceOut ) *instanceOut = proc->plugin();
    if( insertOut ) *insertOut = insert;

    const int rate = env.getSRate();
    auto out = freezeInsert( insert, 0, rate );
    auto dry = main->requestPage( 0, nullptr, 0, (length_t)twOutputPage::FRAME_CAPACITY,
                                  rate, nullptr );
    if( !out || !dry || out->channels() != 2 ||
        out->validFrames < twOutputPage::FRAME_CAPACITY )
        return d;
    const offset_t N = (offset_t)twOutputPage::FRAME_CAPACITY;
    for( idx_t c = 0; c < 2; ++c ) {
        d.inKey[c]  = rmsOf( *out, c, kKeyOn + kHold, kKeyOff ) /
                      rmsOf( *dry, c, kKeyOn + kHold, kKeyOff );
        d.before[c] = rmsOf( *out, c, 0, kKeyOn ) / rmsOf( *dry, c, 0, kKeyOn );
        d.after[c]  = rmsOf( *out, c, kKeyOff + kHold, N ) / rmsOf( *dry, c, kKeyOff + kHold, N );
    }
    d.ok = true;
    return d;
}

void reportDuck( const DuckNumbers &d, const std::string &label )
{
    std::cout << "       " << label << ": out/dry RMS  in-key " << d.inKey[0] << " / "
              << d.inKey[1] << "   before " << d.before[0] << " / " << d.before[1]
              << "   after " << d.after[0] << " / " << d.after[1] << std::endl;
}

bool within( double v, double want, double rel ) { return std::fabs( v / want - 1.0 ) <= rel; }

void checkDuck( tw303aEnvironment &env, const twPluginDescriptor &desc, const std::string &label )
{
    const DuckNumbers d = measureDuck( env, desc, true );
    reportDuck( d, label + " keyed" );
    check( d.ok, ( label + ": the keyed slot renders a full stereo page" ).c_str() );
    check( within( d.inKey[0], 0.25, 0.005 ) && within( d.inKey[1], 0.25, 0.005 ),
           ( label + ": AC3.1 RMS over [18432, 40960) = 0.25 x dry +/-0.5 %, both channels" ).c_str() );
    check( within( d.before[0], 1.0, 0.005 ) && within( d.before[1], 1.0, 0.005 ),
           ( label + ": AC3.1 RMS over [0, 16384) = dry +/-0.5 %" ).c_str() );
    check( within( d.after[0], 1.0, 0.005 ) && within( d.after[1], 1.0, 0.005 ),
           ( label + ": AC3.1 RMS over [43008, 65536) = dry +/-0.5 %" ).c_str() );
}

}  // namespace

static int testSidechain()
{
    std::cout << "=== proposal 55 M3: sidechain inputs ===" << std::endl;
    tw303aEnvironment env;
    env.setSRate( 48000 );
    const int rate = env.getSRate();
    const std::size_t N = twOutputPage::FRAME_CAPACITY;

    // ---- AC3.2: an UNKEYED slot is today's insert ---------------------------
    {
        KeyRig r = buildKeyRig( env, 2, 2, 2, 2, 0 );
        check( !r.insert->keyWired(), "AC3.2 port 1 starts unwired" );
        check( r.proc->keyMapping() == twKeyMapping::None, "...and the slot reports no key" );
        check( r.insert->planPage( 0 ).deps.size() == 1,
               "AC3.2 an unkeyed insert plans exactly ONE dependency (its main input)" );
        auto page = freezeInsert( r.insert, 0, rate );
        auto dry  = freezeAt( r.main, 0, rate );
        bool same = page && dry && page->channels() == 2;
        for( idx_t c = 0; same && c < 2; ++c )
            same = std::memcmp( page->channelPtr( c ), dry->channelPtr( c ), N * sizeof( float ) ) == 0;
        check( same, "AC3.2 the unkeyed page is byte-identical to the input (the mock copies)" );
        check( r.mock && r.mock->legacyCalls_ > 0 && r.mock->busCalls_ == 0 &&
                   r.mock->eventCalls_ == 0,
               "AC3.2 the processor makes the LEGACY process() call, never processBuses()" );
        check( r.mock && r.mock->maskCalls_ == 0,
               "AC3.2 ...and never tells the plugin about a sidechain at all" );
        const twComponent::PageStats st = r.insert->pageStats();
        check( st.pages == 1 && st.bytes == 2 * twOutputPage::PAGE_SIZE,
               "AC3.2 ...and its page costs exactly what it did: 524288 B" );

        // Keying stales the insert, plans the key, and switches the call.
        const std::uint64_t e0 = r.insert->contentEpochNow();
        auto key = makeFn( env, 2, []( idx_t c, offset_t p ) { return (float)( c + 1 ) * keyBurst( c, p ); } );
        r.insert->setKeySource( key );
        check( r.insert->contentEpochNow() > e0, "keying the slot bumps the insert's content epoch" );
        check( r.insert->keyWired() && r.proc->keyChannels() == 2 &&
                   r.proc->keyMapping() == twKeyMapping::Copy,
               "...port 1 is wired, the key is 2 channels and the mapping is COPY" );
        check( r.mock && r.mock->mask_ == 2u && r.mock->prepares_ >= 2,
               "...the plugin learns input bus 1 is fed and is RE-PREPARED" );
        check( r.insert->planPage( 0 ).deps.size() == 2,
               "a keyed insert plans the KEY as a second dependency (base planPage)" );
        auto keyed = freezeInsert( r.insert, 0, rate );
        check( keyed && keyed != page, "the next render at the same position is a NEW page" );
        check( r.mock && r.mock->busCalls_ > 0 && r.mock->keyedCalls_ > 0,
               "...rendered through processBuses() with the key in hand" );

        // ...and back: unkeyed again is the legacy call again.
        const std::uint64_t e1 = r.insert->contentEpochNow();
        const int legacyBefore = r.mock ? r.mock->legacyCalls_.load() : 0;
        const int busBefore    = r.mock ? r.mock->busCalls_.load() : 0;
        r.insert->setKeySource( nullptr );
        check( r.insert->contentEpochNow() > e1 && !r.insert->keyWired() &&
                   r.proc->keyMapping() == twKeyMapping::None,
               "unkeying stales the pages and unwires port 1" );
        check( r.mock && r.mock->mask_ == 0, "...and the plugin is told nothing is fed" );
        auto back = freezeInsert( r.insert, 0, rate );
        bool backSame = back && dry;
        for( idx_t c = 0; backSame && c < 2; ++c )
            backSame = std::memcmp( back->channelPtr( c ), dry->channelPtr( c ), N * sizeof( float ) ) == 0;
        check( backSame && r.mock && r.mock->legacyCalls_ > legacyBefore &&
                   r.mock->busCalls_ == busBefore,
               "...and renders through the legacy call, byte-identical to the input" );
    }

    // ---- AC3.4 + D4: the key rows ------------------------------------------
    {
        // COPY: a 2-channel key into a stereo sidechain, channel for channel.
        KeyRig r = buildKeyRig( env, 2, 2, 2, 2, 2 );
        check( r.proc->describeKey() == "keyChannels=2|busChannels=2|mapping=copy",
               "D4 2 -> 2 is the COPY row (describeKey)" );
        auto pg = freezeInsert( r.insert, 0, rate );
        auto kp = freezeAt( r.key, 0, rate );
        bool same = pg && kp;
        for( idx_t c = 0; same && c < 2; ++c )
            same = std::memcmp( pg->channelPtr( c ), kp->channelPtr( c ), N * sizeof( float ) ) == 0;
        check( same, "D4 COPY: the plugin's sidechain carries the key page byte for byte" );
        check( !allZero( *pg, 1, N ), "...and it is not silence" );
    }
    {
        // MEAN: a stereo key into a MONO sidechain bus averages.
        KeyRig r = buildKeyRig( env, 2, 2, 2, 1, 2 );
        check( r.proc->keyMapping() == twKeyMapping::Mean, "AC3.4 2 -> 1 is the MEAN row" );
        auto pg = freezeInsert( r.insert, 0, rate );
        auto kp = freezeAt( r.key, 0, rate );
        bool mean = pg && kp;
        for( std::size_t i = 0; mean && i < N; ++i ) {
            const float want = ( kp->channelPtr( 0 )[i] + kp->channelPtr( 1 )[i] ) / 2.0f;
            mean = pg->channelPtr( 0 )[i] == want && pg->channelPtr( 1 )[i] == want;
        }
        check( mean, "AC3.4 a stereo key into a mono sidechain bus is the MEAN of the pair" );
        check( pg && !allZero( *pg, 0, N ), "...and it is not silence" );
    }
    {
        // DUPLICATE (Direct): a mono key into a stereo sidechain on a mono page.
        KeyRig r = buildKeyRig( env, 1, 1, 1, 2, 1 );
        check( r.proc->mode() == twPluginSlotMode::Direct &&
                   r.proc->keyMapping() == twKeyMapping::Duplicate,
               "AC3.4 1 -> 2 is the DUPLICATE row (a 1->1 plugin on one channel is Direct)" );
        auto pg = freezeInsert( r.insert, 0, rate );
        auto kp = freezeAt( r.key, 0, rate );
        bool dup = pg && kp &&
                   std::memcmp( pg->channelPtr( 0 ), kp->channelPtr( 0 ), N * sizeof( float ) ) == 0;
        check( dup && r.mock && r.mock->keyedCalls_ > 0 && r.mock->keyMismatch_ == 0,
               "AC3.4 a mono key into a stereo sidechain DUPLICATES: both inputs carry it" );
        check( pg && !allZero( *pg, 0, N ), "...and it is not silence" );
    }
    {
        // DUPLICATE under MonoFold: the other single-instance effect row.
        KeyRig r = buildKeyRig( env, 1, 2, 2, 2, 1 );
        check( r.proc->mode() == twPluginSlotMode::MonoFold &&
                   r.proc->keyMapping() == twKeyMapping::Duplicate,
               "a 2->2 plugin with a stereo sidechain on one channel folds, keyed by DUPLICATE" );
        auto pg = freezeInsert( r.insert, 0, rate );
        auto kp = freezeAt( r.key, 0, rate );
        bool fold = pg && kp;
        for( std::size_t i = 0; fold && i < N; ++i )
            fold = pg->channelPtr( 0 )[i] ==
                   0.5f * ( kp->channelPtr( 0 )[i] + kp->channelPtr( 0 )[i] );
        check( fold && r.mock && r.mock->keyMismatch_ == 0,
               "...and the MonoFold path hands the plugin the key (out = fold of key, key)" );
    }
    {
        // A GENERATOR keyed: bus 0 is null, bus 1 the key, plus the
        // pass-through sum of an unwired (silent) main input.
        KeyRig r = buildKeyRig( env, 2, 0, 2, 2, 2 );
        check( r.proc->mode() == twPluginSlotMode::DirectGen &&
                   r.proc->keyMapping() == twKeyMapping::Copy,
               "a 0->2 generator with a stereo sidechain is keyable (DirectGen, COPY)" );
        r.insert->setInput( 0, nullptr );
        auto pg = freezeInsert( r.insert, 0, rate );
        auto kp = freezeAt( r.key, 0, rate );
        bool same = pg && kp;
        for( idx_t c = 0; same && c < 2; ++c )
            same = std::memcmp( pg->channelPtr( c ), kp->channelPtr( c ), N * sizeof( float ) ) == 0;
        check( same, "...and the generator path hands it the key, byte for byte" );
    }
    {
        // REFUSED: no row (2 -> 3), and no sidechain bus at all.
        KeyRig r = buildKeyRig( env, 2, 2, 2, 3, 2 );
        check( r.proc->describeKey() == "keyChannels=2|busChannels=3|mapping=refused",
               "D4 2 -> 3 has no row and is REFUSED (describeKey says so)" );
        auto pg = freezeInsert( r.insert, 0, rate );
        auto dry = freezeAt( r.main, 0, rate );
        bool same = pg && dry;
        for( idx_t c = 0; same && c < 2; ++c )
            same = std::memcmp( pg->channelPtr( c ), dry->channelPtr( c ), N * sizeof( float ) ) == 0;
        check( same && r.mock && r.mock->busCalls_ == 0 && r.mock->maskCalls_ == 0,
               "...the plugin is never told and never keyed: its sidechain is silent" );
        KeyRig n = buildKeyRig( env, 2, 2, 2, 0, 2 );
        check( n.proc->describeKey() == "keyChannels=2|busChannels=0|mapping=refused",
               "a plugin with NO sidechain bus refuses the key" );
    }
    {
        // D9: DualMono has no "the plugin's sidechain".
        KeyRig r = buildKeyRig( env, 2, 1, 1, 1, 2 );
        check( r.proc->mode() == twPluginSlotMode::DualMono &&
                   r.proc->keyMapping() == twKeyMapping::Unroutable,
               "D9 a keyed DualMono slot is UNROUTABLE" );
        check( r.proc->keyChannels() == 2, "D9 ...but the key is KEPT" );
        auto pg = freezeInsert( r.insert, 0, rate );
        check( pg && r.mock && r.mock->busCalls_ == 0 && r.mock->maskCalls_ == 0,
               "D9 ...and no instance is keyed or told" );
    }
    {
        // A key gathered under ANOTHER width than the mapping was decided for
        // (a rewire racing a render) is fed as silence, never mis-mapped.
        KeyRig r = buildKeyRig( env, 2, 2, 2, 2, 2 );
        std::vector<float> in0( 4096, 0.25f ), in1( 4096, 0.5f ), o0( 4096 ), o1( 4096 );
        std::vector<float> k0( 4096, 0.75f ), k1( 4096, 0.75f ), k2( 4096, 0.75f );
        const float *inP[2]  = { in0.data(), in1.data() };
        float       *outP[2] = { o0.data(), o1.data() };
        const float *k3[3]   = { k0.data(), k1.data(), k2.data() };
        r.proc->render( inP, outP, 4096, 0, true, rate, nullptr, k3, 3 );
        bool silent = true;
        for( std::size_t i = 0; silent && i < 4096; ++i ) silent = o0[i] == 0.0f && o1[i] == 0.0f;
        check( silent, "a key of the wrong width reaches the plugin as SILENCE" );
        r.proc->render( inP, outP, 4096, 4096, true, rate, nullptr, k3, 2 );
        bool fed = true;
        for( std::size_t i = 0; fed && i < 4096; ++i ) fed = o0[i] == 0.75f && o1[i] == 0.75f;
        check( fed, "...and the same buffers at the decided width reach it as the key" );
    }
    {
        // A REBUILT slot keeps its key (setFactory, the reload path of
        // proposal 08 M4): the new instance is told BEFORE its first prepare()
        // and the next render is keyed again.
        KeyRig r = buildKeyRig( env, 2, 2, 2, 2, 2 );
        r.proc->setFactory( []() { return std::unique_ptr<twPlugin>( new KeyMock( 2, 2, 2 ) ); } );
        KeyMock *fresh = static_cast<KeyMock *>( r.proc->plugin() );
        // (Not compared with the old pointer: the allocator may hand the new
        // instance the old one's address.)
        check( fresh && fresh->maskCalls_ == 1 && fresh->prepares_ == 1 && fresh->mask_ == 2u &&
                   r.proc->keyMapping() == twKeyMapping::Copy,
               "a rebuilt slot KEEPS its key: the new instance is told input bus 1 is fed" );
        auto pg = freezeInsert( r.insert, 0, rate );
        auto kp = freezeAt( r.key, 0, rate );
        bool same = pg && kp && fresh && fresh->keyedCalls_ > 0;
        for( idx_t c = 0; same && c < 2; ++c )
            same = std::memcmp( pg->channelPtr( c ), kp->channelPtr( c ), N * sizeof( float ) ) == 0;
        check( same, "...and renders keyed" );
    }
    {
        // setKeySource must not disturb the MAIN input's teardown bookkeeping.
        // twComponent::setInput() records the producer of whatever it installs
        // as the teardown "parent" and clears it on an unwire; teardown then
        // calls parent->removeInput(myInputIndex_). Observed through a main
        // producer that HAS an input: a wire + unwire of the key must leave
        // teardown still reaching the main producer.
        KeyRig a = buildKeyRig( env, 2, 2, 2, 2, 0 );
        KeyRig b = buildKeyRig( env, 2, 2, 2, 2, 0 );
        b.insert->setInput( 0, a.insert->linkOutput( 0 ) );
        check( a.insert->getInputPlug( 0 ) != nullptr, "(the upstream insert is wired)" );
        auto key = makeFn( env, 2, keyBurst );
        b.insert->setKeySource( key );
        b.insert->setKeySource( nullptr );
        b.insert->teardown();
        check( a.insert->getInputPlug( 0 ) == nullptr,
               "a key wired and unwired leaves teardown's bookkeeping on the MAIN input's producer" );
    }
    {
        // The chain's series wiring is port 0 only: a rebuild (add, reorder)
        // leaves port 1 alone. (Re-asserting the key after a SLOT rebuild is
        // the model's job, proposal 55 M4.)
        KeyRig a = buildKeyRig( env, 2, 2, 2, 2, 2 );
        KeyRig b = buildKeyRig( env, 2, 2, 2, 2, 0 );
        auto chain = std::make_shared<twPluginChain>( env, 2 );
        chain->init();
        chain->setInput( 0, a.main->linkOutput( 0 ) );
        chain->addPlugin( a.insert );
        chain->addPlugin( b.insert );
        twLatchOutput *plug = a.insert->getInputPlug( twPluginInsert::kKeyPort );
        chain->reorderPlugin( 0, 1 );
        check( a.insert->keyWired() && a.insert->getInputPlug( twPluginInsert::kKeyPort ) == plug &&
                   a.proc->keyMapping() == twKeyMapping::Copy,
               "T4 (engine half) a chain reorder leaves an insert's key port wired" );
        check( !b.insert->keyWired(), "...and wires no key into the other insert" );
    }

#ifdef TW_TESTCLAP_PATH
    // ---- AC3.1 (CLAP) + AC3.2 on a real effect ------------------------------
    {
        twPluginDescriptor desc;
        desc.format = "clap";
        desc.uid    = "tw.test.clap.duck";
        desc.path   = TW_TESTCLAP_PATH;
        desc.name   = "Smaragd Test Duck";
        auto probe = pluginRegistry().instantiate( desc );
        if( check( probe != nullptr, "tw.test.clap.duck instantiates" ) ) {
            check( probe->audioInBusCount() == 2 && probe->audioInBus( 1 ).channels == 2 &&
                       !probe->audioInBus( 1 ).isMain && probe->audioInBus( 0 ).isMain,
                   "...with a stereo SIDECHAIN input as bus 1" );
            check( probe->audioOutBusCount() == 1, "...and one output bus" );
            probe.reset();
            checkDuck( env, desc, "CLAP duck" );

            const DuckNumbers u = measureDuck( env, desc, false );
            reportDuck( u, "CLAP duck unkeyed" );
            check( u.ok && u.inKey[0] == 1.0 && u.inKey[1] == 1.0,
                   "AC3.2 the same slot with port 1 UNWIRED does not duck: out/dry = 1 exactly" );
            // ...byte for byte.
            std::shared_ptr<twPluginInsert> ins;
            measureDuck( env, desc, false, nullptr, &ins );
            auto pg  = freezeInsert( ins, 0, rate );
            auto src = makeFn( env, 2, mainSine );
            auto dry = freezeAt( src, 0, rate );
            bool same = pg && dry;
            for( idx_t c = 0; same && c < 2; ++c )
                same = std::memcmp( pg->channelPtr( c ), dry->channelPtr( c ), N * sizeof( float ) ) == 0;
            check( same, "AC3.2 ...its page is byte-identical to its input (the duck is an identity)" );

            // Keyed, then UNKEYED: CLAP's prepare() is idempotent at one rate,
            // so nothing re-points the sidechain port but process() itself.
            // It must get its silent scratch back, never the last key. The key
            // here is LOUD to the very last chunk, so a port left pointing at
            // it would duck the whole unkeyed page.
            auto key = makeFn( env, 2, []( idx_t, offset_t ) { return 0.5f; } );
            ins->setKeySource( key );
            auto keyedPg = freezeInsert( ins, 0, rate );
            check( keyedPg && within( rmsOf( *keyedPg, 0, kHold, (offset_t)N ) /
                                          rmsOf( *dry, 0, kHold, (offset_t)N ), 0.25, 0.005 ),
                   "(keyed by a constant key, the same CLAP slot ducks the whole page)" );
            ins->setKeySource( nullptr );
            auto unkeyedPg = freezeInsert( ins, 0, rate );
            bool back = unkeyedPg && dry;
            for( idx_t c = 0; back && c < 2; ++c )
                back = std::memcmp( unkeyedPg->channelPtr( c ), dry->channelPtr( c ),
                                    N * sizeof( float ) ) == 0;
            check( back, "unkeyed AGAIN, the CLAP sidechain port is back on its silent scratch: "
                         "an identity, byte for byte" );
        }
    }
#endif

#ifdef TW_TESTVST3_PATH
    // ---- AC3.1 + AC3.3 (VST3) ------------------------------------------------
    {
        twPluginDescriptor desc;
        for( const twPluginDescriptor &d : vst3ModuleDescriptors( TW_TESTVST3_PATH ) )
            if( d.name == "TW Test VST3 Duck" ) desc = d;
        if( check( !desc.uid.empty(), "TestDuck is in the VST3 fixture module" ) ) {
            checkDuck( env, desc, "VST3 TestDuck" );

            // AC3.3: the aux INPUT is activated only when keyed. TestDuck
            // reports its activation as one frame of tail, read live.
            twPlugin *inst = nullptr;
            std::shared_ptr<twPluginInsert> ins;
            measureDuck( env, desc, false, &inst, &ins );
            check( inst && inst->tailFrames() == 0, "AC3.3 unkeyed: the sidechain bus is NOT activated" );
            auto key = makeFn( env, 2, keyBurst );
            ins->setKeySource( key );
            check( inst && ins->getPlugin() == inst && inst->tailFrames() == 1,
                   "AC3.3 keyed: prepare() ACTIVATES the sidechain bus" );
            ins->setKeySource( nullptr );
            check( inst && inst->tailFrames() == 0, "AC3.3 unkeyed again: prepare() deactivates it" );

            // AC3.3 THE TEETH: the same keyed slot down a deliberately BROKEN
            // host path that hands TestDuck the key but never activates the
            // bus. TestDuck must then NOT duck, or the activation above would
            // be proving nothing.
#if defined( _WIN32 )
            _putenv( (char *)"SMARAGD_VST3_NO_SIDECHAIN_BUS=1" );
#else
            setenv( "SMARAGD_VST3_NO_SIDECHAIN_BUS", "1", 1 );
#endif
            twPlugin *broken = nullptr;
            std::shared_ptr<twPluginInsert> brokenIns;   // keeps `broken` alive
            const DuckNumbers b = measureDuck( env, desc, true, &broken, &brokenIns );
#if defined( _WIN32 )
            _putenv( (char *)"SMARAGD_VST3_NO_SIDECHAIN_BUS=" );
#else
            unsetenv( "SMARAGD_VST3_NO_SIDECHAIN_BUS" );
#endif
            reportDuck( b, "VST3 TestDuck keyed, bus NOT activated" );
            check( b.ok && b.inKey[0] == 1.0 && b.inKey[1] == 1.0,
                   "AC3.3 keyed but NOT activated, TestDuck does not duck - so the "
                   "activation is load-bearing" );
            check( broken && broken->tailFrames() == 0, "...and it reports the bus inactive" );
        }
    }
#endif
    return 0;
}

#ifdef TW_TESTCLAP_PATH
// ===========================================================================
// QBX-264: a change of routed aux outputs RESETS the plugin, as a key change
// does (proposal 55 "M3 as built"). The re-prepare it also does is a no-op in
// CLAP at an unchanged rate, and the change clears haveLastEnd_, which on the
// effect path means the next page is NOT treated as a discontinuity -- so
// without an explicit reset the DSP state of the last render runs straight
// into the first frames of the next one.
//
// tw.test.clap.splittail's main out is a decaying peak envelope (0.999 per
// frame). Its input is silent over [0, 16384) and a sine after it, so a render
// ends with the envelope near its peak; a reset plugin renders the silent head
// as exact zeros, a carried one as a tail.
// ===========================================================================
namespace {

constexpr offset_t kTailSilent = 16384;

float tailInput( idx_t c, offset_t p )
{
    if( p < kTailSilent ) return 0.0f;
    return mainSine( c, p );
}

struct HeadNumbers {
    double      peak    = 0.0;   // max |s| over [0, kTailSilent), both channels
    std::size_t nonZero = 0;     // samples != 0 there, both channels
};

HeadNumbers headOf( const twOutputPage &pg )
{
    HeadNumbers h;
    for( idx_t c = 0; c < 2; ++c )
        for( offset_t i = 0; i < kTailSilent; ++i ) {
            const float v = pg.channelPtr( c )[i];
            if( v != 0.0f ) ++h.nonZero;
            h.peak = std::max( h.peak, (double)std::fabs( v ) );
        }
    return h;
}

bool sameMain( const twOutputPage &a, const twOutputPage &b )
{
    for( idx_t c = 0; c < 2; ++c )
        if( std::memcmp( a.channelPtr( c ), b.channelPtr( c ),
                         twOutputPage::FRAME_CAPACITY * sizeof( float ) ) != 0 )
            return false;
    return true;
}

}  // namespace

// ---------------------------------------------------------------------------
// QBX-400: A LATENT EFFECT IS PRE-ROLLED ON AN OUT-OF-ORDER PAGE (inv. 40).
//
// A pure N-frame delay line that REPORTS N, the shape of a linear-phase EQ or a
// lookahead limiter with everything but the latency taken out. Before QBX-400
// a page that did not continue the last one reset it and rendered at once, so
// the line was empty and the page started with N frames of silence. The
// author's ruling: pre-roll by the latency, capped at the instruments' 4 s.
class DelayMock : public twPlugin {
public:
    explicit DelayMock( std::uint32_t latency ) : lat_( latency )
    {
        io_.audioInputs  = 2;
        io_.audioOutputs = 2;
        for( auto &b : buf_ ) b.assign( latency, 0.0f );
    }
    const twPluginIoLayout &ioLayout() const override { return io_; }
    void prepare( std::uint32_t, std::uint32_t ) override {}
    void process( const float *const *in, float *const *out,
                  std::uint32_t nframes ) override
    {
        for( std::uint32_t i = 0; i < nframes; ++i ) {
            for( int c = 0; c < 2; ++c ) {
                if( lat_ == 0 ) { out[c][i] = in[c][i]; continue; }
                const float d = buf_[c][pos_];
                buf_[c][pos_] = in[c][i];
                out[c][i] = d;
            }
            if( lat_ ) pos_ = ( pos_ + 1 ) % lat_;
        }
        sinceReset_ += nframes;
    }
    void reset() override
    {
        for( auto &b : buf_ ) std::fill( b.begin(), b.end(), 0.0f );
        pos_ = 0;
        sinceReset_ = 0;
        ++resets_;
    }
    std::uint32_t reportedLatency() const override { return lat_; }
    std::size_t       paramCount() const override { return 0; }
    twPluginParamInfo paramInfo( std::size_t ) const override { return {}; }
    double getParam( std::uint32_t ) const override { return 0.0; }
    void   setParam( std::uint32_t, double ) override {}
    std::vector<std::uint8_t> saveState() const override { return {}; }
    bool loadState( const std::vector<std::uint8_t> & ) override { return true; }

    std::uint64_t sinceReset_ = 0;   // frames processed since the last reset()
    int           resets_     = 0;

private:
    twPluginIoLayout                 io_{};
    std::uint32_t                    lat_;
    std::uint32_t                    pos_ = 0;
    std::array<std::vector<float>, 2> buf_;
};

struct DelayRig {
    Rig        rig;
    DelayMock *mock = nullptr;
};

static DelayRig buildDelayRig( tw303aEnvironment &env, std::uint32_t latency )
{
    DelayRig d;
    auto mockOut = std::make_shared<DelayMock *>( nullptr );
    d.rig.proc = std::make_shared<twPluginSlotProcessor>(
        env,
        [latency, mockOut]() -> std::unique_ptr<twPlugin> {
            auto p = std::make_unique<DelayMock>( latency );
            *mockOut = p.get();
            return p;
        },
        twPluginIoLayout{ 2, 2 } );
    d.rig.proc->setChannelCount( 2 );
    d.mock = *mockOut;
    d.rig.source = std::make_shared<TestSource>( env, 2 );
    d.rig.source->init();
    d.rig.insert = std::make_shared<twPluginInsert>( env, d.rig.proc );
    d.rig.insert->init();
    d.rig.insert->setInput( 0, d.rig.source->linkOutput( 0 ) );
    return d;
}

// Every frame of `page` is the source `latency` frames earlier; a frame whose
// source position is before `silentBefore` must be silence (nothing was there
// for the line to hold). Returns the first mismatching frame, or -1.
static long long firstDelayMismatch( const std::shared_ptr<twOutputPage> &page,
                              const TestSource &src, offset_t pos,
                              std::uint32_t latency, offset_t silentBefore )
{
    if( !page || page->channels() != 2 ) return 0;
    const std::size_t N = twOutputPage::FRAME_CAPACITY;
    for( idx_t c = 0; c < 2; ++c ) {
        const sample_t *x = page->channelPtr( c );
        for( std::size_t i = 0; i < N; ++i ) {
            const offset_t from = pos + (offset_t)i - (offset_t)latency;
            const float want = ( from < silentBefore ) ? 0.0f : src.value( c, from );
            if( x[i] != want ) return (long long)i;
        }
    }
    return -1;
}

static int testEffectPreRoll()
{
    std::cout << "=== QBX-400: a latent effect is pre-rolled on an out-of-order page ==="
              << std::endl;
    tw303aEnvironment env;
    env.setSRate( 48000 );
    const int rate = env.getSRate();
    const offset_t N = (offset_t)twOutputPage::FRAME_CAPACITY;

    // ---- latency 1000: the QBX-369 measurement, at unit scale ----------------
    {
        DelayRig d = buildDelayRig( env, 1000 );
        check( d.mock && d.rig.proc->effectLatencyFrames() == 1000,
               "the slot caches the effect's reported latency (1000)" );

        // The plan names the pre-roll's input, ahead of the page's own.
        twPagePlan plan = d.rig.insert->planPage( 2 * N );
        check( plan.deps.size() == 2 && plan.deps[0].pageStart == N &&
               plan.deps[1].pageStart == 2 * N &&
               plan.deps[0].producer.get() == d.rig.source.get(),
               "a latent insert plans the upstream page BEFORE P, then P" );
        check( d.rig.insert->planPage( 0 ).deps.size() == 1,
               "...but not before frame 0 (nothing there to pre-roll)" );

        // A FRESH page at a page start (QBX-369: 'playing from 131072').
        auto p2 = freezeInsert( d.rig.insert, 2 * N, rate );
        long long bad = firstDelayMismatch( p2, *d.rig.source, 2 * N, 1000, 0 );
        if( bad >= 0 ) std::cerr << "    first mismatch at frame " << bad << std::endl;
        check( bad < 0, "a fresh page at 131072 plays the source 1000 frames late, "
                        "with NO silent head" );
        check( d.mock->sinceReset_ == 1000u + (std::uint64_t)N,
               "...pre-rolled by EXACTLY the latency (1000 frames), not a fixed length" );

        // The next page continues: no reset, no pre-roll.
        const int resetsBefore = d.mock->resets_;
        auto p3 = freezeInsert( d.rig.insert, 3 * N, rate );
        check( firstDelayMismatch( p3, *d.rig.source, 3 * N, 1000, 0 ) < 0 &&
               d.mock->resets_ == resetsBefore &&
               d.mock->sinceReset_ == 1000u + 2u * (std::uint64_t)N,
               "a contiguous page carries on: no reset, no pre-roll" );

        // A REPOSITION (QBX-369: the hole at 131072 when played on from 96000).
        auto p1 = freezeInsert( d.rig.insert, N, rate );
        bad = firstDelayMismatch( p1, *d.rig.source, N, 1000, 0 );
        if( bad >= 0 ) std::cerr << "    first mismatch at frame " << bad << std::endl;
        check( bad < 0 && d.mock->resets_ == resetsBefore + 1 &&
               d.mock->sinceReset_ == 1000u + (std::uint64_t)N,
               "a reposition to 65536 resets, pre-rolls 1000 and has NO hole" );

        // Page 0: K is clamped to P, so the head IS silent - by content.
        auto p0 = freezeInsert( d.rig.insert, 0, rate );
        check( firstDelayMismatch( p0, *d.rig.source, 0, 1000, 0 ) < 0 &&
               d.mock->sinceReset_ == (std::uint64_t)N,
               "page 0 is not pre-rolled; its first 1000 frames are the empty line" );

        // QBX-476 (plugins inv. 73): A RESTART WHILE THE INSERT GATHERS ITS
        // INPUT. A run is started at 7N; page 8N continues it, so the insert
        // asks for no pre-roll. While it renders the upstream page the
        // latency poll honours a restart (here: the reset and forgotten run
        // it ends in), which empties the line. Before QBX-476 the page
        // rendered without a pre-roll and started with 1000 frames of
        // silence (live_flip_staying_latent: 9600 at 262144). Now the
        // processor hands the page back, the insert gathers [P - 1000, P)
        // and renders it again.
        {
            check( firstDelayMismatch( freezeInsert( d.rig.insert, 7 * N, rate ),
                                       *d.rig.source, 7 * N, 1000, 0 ) < 0 &&
                   d.rig.proc->effectPreRollFrames( 8 * N, rate ) == 0,
                   "QBX-476: a run at 7N, so page 8N continues it (no pre-roll asked)" );
            const std::uint64_t retries0 = twPluginSlotProcessor::preRollRetries();
            const int resets0 = d.mock->resets_;
            bool fired = false;
            d.rig.source->onRender = [&]( offset_t at ) {
                if( at == 8 * N && !fired ) { fired = true; d.rig.proc->resetInstances(); }
            };
            auto p8 = freezeInsert( d.rig.insert, 8 * N, rate );
            d.rig.source->onRender = nullptr;
            check( fired, "QBX-476: the restart landed while the insert rendered its input" );
            bad = firstDelayMismatch( p8, *d.rig.source, 8 * N, 1000, 0 );
            if( bad >= 0 ) std::cerr << "    first mismatch at frame " << bad << std::endl;
            check( bad < 0, "QBX-476: a page whose run a restart reset after the insert asked "
                            "for no pre-roll has NO silent head (pre-rolled after all)" );
            if( twPluginSlotProcessor::preRollRetries() != retries0 + 1 )
                std::cerr << "    deferred renders: "
                          << ( twPluginSlotProcessor::preRollRetries() - retries0 ) << std::endl;
            check( twPluginSlotProcessor::preRollRetries() == retries0 + 1,
                   "QBX-476: ...by exactly one deferred render, counted" );
            check( d.mock->resets_ == resets0 + 1 &&
                   d.mock->sinceReset_ == 1000u + (std::uint64_t)N,
                   "QBX-476: ...the restart's reset alone (not a second one), then 1000 "
                   "frames of pre-roll and the page" );
            auto p9 = freezeInsert( d.rig.insert, 9 * N, rate );
            check( firstDelayMismatch( p9, *d.rig.source, 9 * N, 1000, 0 ) < 0 &&
                   twPluginSlotProcessor::preRollRetries() == retries0 + 1,
                   "QBX-476: ...and the next page carries on, with no deferral" );
        }

        // A length decided before a racing render moved lastEnd_ is ignored:
        // the page renders as it always did (reset, no pre-roll).
        std::vector<float> a( (std::size_t)N ), b( (std::size_t)N ), pre( 999, 0.5f );
        std::vector<float> o0( (std::size_t)N ), o1( (std::size_t)N );
        const sample_t *in[2]  = { a.data(), b.data() };
        sample_t       *out[2] = { o0.data(), o1.data() };
        const sample_t *preIn[2] = { pre.data(), pre.data() };
        d.rig.proc->render( in, out, (length_t)N, 5 * N, true, rate, nullptr,
                            nullptr, 0, preIn, 999 );
        check( d.mock->sinceReset_ == (std::uint64_t)N,
               "a pre-roll input of the WRONG length is not used" );
    }

    // ---- latency 0: nothing changes -------------------------------------------
    {
        DelayRig d = buildDelayRig( env, 0 );
        check( d.rig.proc->effectLatencyFrames() == 0 &&
               d.rig.insert->planPage( 2 * N ).deps.size() == 1,
               "a zero-latency effect plans exactly the base plan" );
        freezeInsert( d.rig.insert, 2 * N, rate );
        check( d.mock->resets_ == 0 && d.mock->sinceReset_ == (std::uint64_t)N,
               "a zero-latency effect's fresh page: no reset, no pre-roll (as before)" );
        freezeInsert( d.rig.insert, N, rate );
        check( d.mock->resets_ == 1 && d.mock->sinceReset_ == (std::uint64_t)N,
               "...and a reposition is a bare reset (as before)" );
    }

    // ---- latency 5 s: THE CAP ---------------------------------------------------
    {
        const std::uint32_t lat = 5u * (std::uint32_t)rate;      // 240000
        const offset_t      cap = (offset_t)twPluginSlotProcessor::kMaxPreRollSeconds * rate;
        DelayRig d = buildDelayRig( env, lat );
        const offset_t P = 6 * N;                                 // 393216
        twPagePlan plan = d.rig.insert->planPage( P );
        check( plan.deps.size() == 4 && plan.deps[0].pageStart == 3 * N &&
               plan.deps[3].pageStart == P,
               "a 5 s latency plans only the 4 s the cap reads (3 pages + P)" );
        auto p = freezeInsert( d.rig.insert, P, rate );
        check( d.mock->sinceReset_ == (std::uint64_t)cap + (std::uint64_t)N,
               "the pre-roll is CAPPED at 4 s (192000 frames), not the 240000 latency" );
        long long bad = firstDelayMismatch( p, *d.rig.source, P, lat, P - cap );
        if( bad >= 0 ) std::cerr << "    first mismatch at frame " << bad << std::endl;
        check( bad < 0, "...so the head past the cap is silent (48000 frames) and the "
                        "rest is the source 5 s late" );

        // Near the start the cap is P itself.
        DelayRig e = buildDelayRig( env, lat );
        freezeInsert( e.rig.insert, 2 * N, rate );
        check( e.mock->sinceReset_ == 2u * (std::uint64_t)N + (std::uint64_t)N,
               "...and never reaches before frame 0 (K = P = 131072)" );
    }
    return gFailures;
}

static int testRoutedOutReset()
{
    std::cout << "=== QBX-264: a routed-output change resets the plugin ===" << std::endl;
    tw303aEnvironment env;
    const int rate = env.getSRate();

    twPluginDescriptor desc;
    desc.format = "clap";
    desc.uid    = "tw.test.clap.splittail";
    desc.path   = TW_TESTCLAP_PATH;
    desc.name   = "Smaragd Test Split Tail";

    // The fixture first: it HAS state, and reset() clears it. Without this, a
    // fixture that silently lost its envelope would pass the gate below.
    {
        auto p = pluginRegistry().instantiate( desc );
        if( !check( p != nullptr, "tw.test.clap.splittail instantiates" ) ) return 0;
        check( p->audioOutBusCount() == 2 && p->audioOutBus( 1 ).channels == 2,
               "...with the split's stereo AUX output as bus 1" );
        p->prepare( (std::uint32_t)rate, twPluginInsert::kChunkFrames );
        const std::uint32_t n = 256;
        std::vector<float> loud( n, 0.5f ), quiet( n, 0.0f ), o0( n ), o1( n );
        const float *in[2]  = { loud.data(), loud.data() };
        float       *out[2] = { o0.data(), o1.data() };
        p->process( in, out, n );
        const float *qin[2] = { quiet.data(), quiet.data() };
        p->process( qin, out, n );
        check( o0[0] > 0.49f && o0[n - 1] > 0.0f,
               "fixture: silence after a loud block is a DECAYING TAIL, not silence" );
        p->reset();
        p->process( qin, out, n );
        bool zero = true;
        for( std::uint32_t i = 0; i < n; ++i ) zero = zero && o0[i] == 0.0f && o1[i] == 0.0f;
        check( zero, "fixture: ...and after reset() the same silence is exact zeros" );
    }

    auto &registry = pluginRegistry();
    auto proc = std::make_shared<twPluginSlotProcessor>(
        env, [&registry, desc]() { return registry.instantiate( desc ); },
        twPluginIoLayout{ 2, 2 } );
    proc->setChannelCount( 2 );
    auto insert = std::make_shared<twPluginInsert>( env, proc );
    insert->init();
    auto src = makeFn( env, 2, tailInput );
    insert->setInput( 0, src->linkOutput( 0 ) );
    check( proc->mode() == twPluginSlotMode::Direct,
           "a 2->2 split tail on a stereo page is Direct" );

    auto fresh = freezeInsert( insert, 0, rate );
    if( !check( fresh && fresh->validFrames >= twOutputPage::FRAME_CAPACITY,
                "the fresh render is a full page" ) )
        return 0;
    const HeadNumbers h0 = headOf( *fresh );
    check( h0.nonZero == 0, "a FRESH instance renders the silent head as exact zeros" );
    const float endLevel = fresh->channelPtr( 0 )[twOutputPage::FRAME_CAPACITY - 1];
    std::cout << "       fresh: envelope at the page's last frame " << endLevel << std::endl;
    check( endLevel > 0.4f, "...and ends the page with the envelope near its 0.5 peak" );

    // Route bus 1: the applied mask changes, the slot re-prepares (a no-op in
    // CLAP at this rate) and must reset.
    proc->setRoutedOutBuses( 1u << 1 );
    auto routed = freezeInsert( insert, 0, rate );
    check( routed && routed != fresh && routed->aux, "routed: a NEW page at 0, with a side page" );
    if( routed ) {
        const HeadNumbers h = headOf( *routed );
        std::cout << "       routed: silent head peak " << h.peak << ", non-zero samples "
                  << h.nonZero << " of " << 2 * kTailSilent << std::endl;
        check( h.nonZero == 0,
               "QBX-264 routing an aux bus RESETS the plugin: the silent head is exact "
               "zeros, no tail carried from the render before it" );
        check( sameMain( *routed, *fresh ),
               "QBX-264 ...and the whole main page is byte-identical to the fresh render" );
    }

    // ...and back: unrouting is the same kind of change.
    proc->setRoutedOutBuses( 0 );
    auto unrouted = freezeInsert( insert, 0, rate );
    check( unrouted && unrouted != routed && !unrouted->aux,
           "unrouted: a NEW page at 0, with no side page" );
    if( unrouted ) {
        const HeadNumbers h = headOf( *unrouted );
        std::cout << "       unrouted: silent head peak " << h.peak << ", non-zero samples "
                  << h.nonZero << " of " << 2 * kTailSilent << std::endl;
        check( h.nonZero == 0,
               "QBX-264 unrouting the aux bus RESETS the plugin too: exact zeros" );
        check( sameMain( *unrouted, *fresh ),
               "QBX-264 ...and the whole main page is byte-identical to the fresh render" );
    }
    return 0;
}

// ---------------------------------------------------------------------------
// Proposal 60 M1 (QBX-406): own(c), the graph's latency vocabulary.
//
// twComponent::ownLatencyFrames() is 0 for every component but a plugin insert
// (its slot's CACHED latency, read where the instances were prepared) and a
// plugin chain (the series sum of its inserts). Nothing aligns on it yet; this
// gates the value assert-path-latency reports, at the engine.
static int testOwnLatency()
{
    std::cout << "=== proposal 60 M1: own latency of an insert and a chain ===" << std::endl;
    tw303aEnvironment env;
    env.setSRate( 48000 );

    DelayRig a = buildDelayRig( env, 1000 );
    DelayRig b = buildDelayRig( env, 300 );
    DelayRig z = buildDelayRig( env, 0 );
    check( a.rig.insert->ownLatencyFrames() == 1000,
           "an insert's own latency is its slot's cached latency (1000)" );
    check( z.rig.insert->ownLatencyFrames() == 0, "...0 for a zero-latency effect" );
    check( a.rig.source->ownLatencyFrames() == 0, "a source's own latency is 0" );

    auto chain = std::make_shared<twPluginChain>( env, 2 );
    chain->init();
    check( chain->ownLatencyFrames() == 0, "an empty chain's own latency is 0" );
    chain->setInput( 0, a.rig.source->linkOutput( 0 ) );
    chain->addPlugin( a.rig.insert );
    chain->addPlugin( z.rig.insert );
    chain->addPlugin( b.rig.insert );
    check( chain->ownLatencyFrames() == 1300,
           "a chain's own latency is the SERIES sum of its inserts' (1000 + 0 + 300)" );
    chain->removePlugin( b.rig.insert );
    check( chain->ownLatencyFrames() == 1000, "...and follows a removal" );

    // The real fixture through the real backend: the slot caches what
    // clap.latency reported at prepare, and the insert answers it.
    {
        twPluginDescriptor desc;
        desc.format = "clap";
        desc.uid    = "tw.test.clap.latency";
        desc.path   = TW_TESTCLAP_PATH;
        desc.name   = "Smaragd Test Latency";
        auto proc = std::make_shared<twPluginSlotProcessor>(
            env, [desc]() { return pluginRegistry().instantiate( desc ); },
            twPluginIoLayout{ 2, 2 } );
        proc->setChannelCount( 2 );
        auto ins = std::make_shared<twPluginInsert>( env, proc );
        ins->init();
        twPlugin *p = proc->plugin();
        if( check( p != nullptr, "tw.test.clap.latency instantiates through the registry" ) ) {
            check( p->reportedLatency() == 1000, "...and reports its default Latency, 1000" );
            check( proc->effectLatencyFrames() == 1000 && ins->ownLatencyFrames() == 1000,
                   "...which the slot caches and the insert's own latency answers" );
        }
    }
    return gFailures;
}

// ---------------------------------------------------------------------------
// Proposal 60 M3 (QBX-407): the latency cache follows REAL changes, and only
// real ones (D7, trap T1).
//
// WatchMock is iPlug2's habit reduced to what a host can observe: it asks for a
// RESTART on EVERY reset whether or not its latency moved (CLAP
// request_restart), answers every activation with a LOOK (clap.latency
// changed()), and counts the format restarts the host performs on it.
// `strict` is a SPEC-FOLLOWING CLAP plugin: a new latency (`pending`) is
// reported only after the restart it asked for. `hold` makes process() wait,
// so a render can be held inside the processor's lock while the main thread
// polls.
class WatchMock : public twPlugin {
public:
    WatchMock( std::uint32_t latency, bool generator ) : lat_( latency )
    {
        io_.audioInputs  = generator ? 0 : 2;
        io_.audioOutputs = 2;
    }
    const twPluginIoLayout &ioLayout() const override { return io_; }
    void prepare( std::uint32_t, std::uint32_t ) override {}
    void process( const float *const *in, float *const *out,
                  std::uint32_t nframes ) override
    {
        inProcess.store( true, std::memory_order_release );
        while( hold.load( std::memory_order_acquire ) )
            std::this_thread::yield();
        for( int c = 0; c < 2; ++c )
            for( std::uint32_t i = 0; i < nframes; ++i )
                out[c][i] = io_.audioInputs ? in[c][i] : 0.0f;
        inProcess.store( false, std::memory_order_release );
    }
    void reset() override { asked.store( true, std::memory_order_release ); }
    std::uint32_t reportedLatency() const override
    {
        ++queries;
        return lat_.load( std::memory_order_acquire );
    }
    std::uint32_t takeRestartRequest() override
    {
        std::uint32_t r = kRestartRequestNone;
        if( asked.exchange( false, std::memory_order_acq_rel ) ) r |= kRestartRequestRestart;
        if( looked.exchange( false, std::memory_order_acq_rel ) ) r |= kRestartRequestLook;
        return r;
    }
    void restart() override
    {
        ++restarts;
        if( strict ) lat_.store( pending.load() );
        looked.store( true );   // changed() inside the activation: an echo
        asked.store( true );    // ...and iPlug2's re-report from it: an echo too
    }
    std::size_t       paramCount() const override { return 3; }
    twPluginParamInfo paramInfo( std::size_t ) const override { return {}; }
    double getParam( std::uint32_t ) const override { return 0.0; }
    void   setParam( std::uint32_t, double ) override {}
    std::vector<std::uint8_t> saveState() const override { return {}; }
    bool loadState( const std::vector<std::uint8_t> & ) override { return true; }

    std::atomic<std::uint32_t> lat_;
    std::atomic<bool>          asked{ false };    // request_restart
    std::atomic<bool>          looked{ false };   // clap.latency changed()
    bool                       strict = false;
    std::atomic<std::uint32_t> pending{ 0 };
    std::atomic<bool>          hold{ false };
    std::atomic<bool>          inProcess{ false };
    mutable int                queries  = 0;
    int                        restarts = 0;

private:
    twPluginIoLayout io_{};
};

static int testLatencyCache()
{
    std::cout << "=== proposal 60 M3: the latency cache follows real changes only ==="
              << std::endl;
    tw303aEnvironment env;
    env.setSRate( 48000 );
    using LR = twPluginSlotProcessor::LatencyRead;

    auto makeProc = [&env]( std::uint32_t lat, bool gen, WatchMock **out ) {
        auto hold = std::make_shared<WatchMock *>( nullptr );
        auto proc = std::make_shared<twPluginSlotProcessor>(
            env,
            [lat, gen, hold]() -> std::unique_ptr<twPlugin> {
                auto p = std::make_unique<WatchMock>( lat, gen );
                *hold = p.get();
                return p;
            },
            twPluginIoLayout{ (std::uint16_t)( gen ? 0 : 2 ), 2 } );
        proc->setChannelCount( 2 );
        *out = *hold;
        return proc;
    };

    // ---- an effect: re-reports change nothing, a real change moves it once ----
    {
        WatchMock *m = nullptr;
        auto proc = makeProc( 1000, false, &m );
        if( !check( m != nullptr, "the watch mock instantiates" ) ) return gFailures;
        check( proc->latencyFrames() == 1000 && proc->effectLatencyFrames() == 1000,
               "prepare caches the effect's latency (1000) in both reads" );

        const int q0 = m->queries;
        LR r = proc->pollLatency( false );
        check( !r.requested && !r.contended && m->queries == q0,
               "no request: the poll does not even ask the plugin" );

        // FIFTY RESETS, each re-reporting the same value with an external
        // restart request (iPlug2's habit, trap T1). The author's ruling
        // (clap-request-restart-honoured-echoes-ignored): each is HONOURED --
        // one restart apiece -- and the echoes each restart raises (a look and
        // a request_restart from the activation, another from the reset) are
        // drained unanswered, so the count is exactly fifty, not a runaway.
        int looked = 0, changed = 0, restarted = 0, echoesAnswered = 0;
        for( int i = 0; i < 50; ++i ) {
            proc->resetInstances();
            r = proc->pollLatency( false );
            if( r.requested ) ++looked;
            if( r.changed )   ++changed;
            if( r.restarted ) ++restarted;
            if( proc->pollLatency( false ).requested ) ++echoesAnswered;
        }
        check( looked == 50 && restarted == 50 && m->restarts == 50,
               "fifty resets: fifty external restart requests, fifty restarts" );
        check( echoesAnswered == 0,
               "...and not one echo of those restarts was answered (no loop)" );
        check( changed == 0 && proc->latencyFrames() == 1000,
               "...and none changed the cache" );

        // A LOOK at an unchanged value changes nothing and restarts nothing.
        m->looked.store( true );
        r = proc->pollLatency( false );
        check( r.requested && !r.external && !r.changed && !r.restarted && m->restarts == 50,
               "a look at an unchanged latency: compared, not restarted" );

        // A REAL change found by a look: the plugin reports 480 and asks.
        m->lat_.store( 480 );
        m->looked.store( true );
        r = proc->pollLatency( false );
        check( r.requested && r.changed && r.before == 1000 && r.now == 480,
               "a real change: the look reports 1000 -> 480" );
        check( m->restarts == 51, "...the format's restart runs exactly once" );
        check( proc->latencyFrames() == 480 && proc->effectLatencyFrames() == 480,
               "...and the cache takes the value read after it" );
        r = proc->pollLatency( false );
        check( !r.requested,
               "the requests raised by our own restart are echoes, drained unanswered" );

        // A forced look with nothing changed (an editor's report).
        r = proc->pollLatency( true );
        check( r.requested && !r.changed && m->restarts == 51,
               "a forced look at an unchanged plugin changes nothing" );

        // The blocking re-read after a state load.
        m->lat_.store( 96 );
        m->looked.store( true );
        r = proc->rereadLatency();
        check( r.changed && r.now == 96 && m->restarts == 52 && proc->latencyFrames() == 96,
               "rereadLatency(): a state that set the latency moves the cache" );
        r = proc->pollLatency( false );
        check( !r.requested, "...and answers the request outstanding when it looked" );
    }

    // ---- a SPEC-FOLLOWING CLAP plugin: the new latency only across a restart --
    //
    // It keeps reporting 1000 while active and asks for a restart; only the
    // restart applies 2048. Comparing first (the M3 head before the ruling)
    // reads 1000 == cache and never restarts: the change is never seen.
    {
        WatchMock *m = nullptr;
        auto proc = makeProc( 1000, false, &m );
        m->strict = true;
        m->pending.store( 2048 );
        m->asked.store( true );
        LR r = proc->pollLatency( false );
        check( r.external && r.restarted && m->restarts == 1,
               "a spec-following plugin's restart request is honoured" );
        check( r.changed && r.before == 1000 && r.now == 2048 && proc->latencyFrames() == 2048,
               "...and the latency it applied across the restart reaches the cache" );
        r = proc->pollLatency( false );
        check( !r.requested && m->restarts == 1, "...its activation's echoes are not answered" );
    }

    // ---- the poll never waits for a render ----------------------------------
    {
        WatchMock *m = nullptr;
        auto proc = makeProc( 1000, false, &m );
        const offset_t N = (offset_t)twOutputPage::FRAME_CAPACITY;
        std::vector<float> a( (std::size_t)N, 0.25f ), b( (std::size_t)N, 0.25f );
        std::vector<float> o0( (std::size_t)N ), o1( (std::size_t)N );
        m->hold.store( true );
        m->lat_.store( 480 );
        m->asked.store( true );
        std::thread render( [&]() {
            const sample_t *in[2]  = { a.data(), b.data() };
            sample_t       *out[2] = { o0.data(), o1.data() };
            proc->render( in, out, (length_t)N, 0, true, 48000 );
        } );
        while( !m->inProcess.load( std::memory_order_acquire ) )
            std::this_thread::yield();
        LR r = proc->pollLatency( false );
        check( r.contended && !r.requested && m->asked.load(),
               "a render holds the processor: the poll returns at once, request kept" );
        m->hold.store( false );
        render.join();
        r = proc->pollLatency( false );
        check( r.requested && r.changed && proc->latencyFrames() == 480,
               "...and the next poll takes it" );
    }

    // ---- an instrument's latency is the slot's, not the effect pre-roll's ----
    {
        WatchMock *m = nullptr;
        auto proc = makeProc( 500, true, &m );
        check( proc->isGenerator() && proc->latencyFrames() == 500 &&
               proc->effectLatencyFrames() == 0,
               "an instrument: the slot's latency is 500, the effect pre-roll's 0" );
        auto ins = std::make_shared<twPluginInsert>( env, proc );
        ins->init();
        check( ins->ownLatencyFrames() == 500, "...and the insert's own latency is 500" );
    }

    // ---- the real fixtures: each format asks, and the processor follows -----
    const std::uint32_t n = 512;
    std::vector<float>  inL( n, 0.5f ), inR( n, -0.25f ), outL( n ), outR( n );
    const float *ins[2]  = { inL.data(), inR.data() };
    float       *outs[2] = { outL.data(), outR.data() };
#ifdef TW_TESTCLAP_PATH
    {
        twPluginDescriptor desc;
        desc.format = "clap";
        desc.uid    = "tw.test.clap.latency";
        desc.path   = TW_TESTCLAP_PATH;
        desc.name   = "Smaragd Test Latency";
        std::unique_ptr<twPlugin> p = pluginRegistry().instantiate( desc );
        if( check( p != nullptr, "CLAP: tw.test.clap.latency instantiates" ) ) {
            check( !p->takeRestartRequest(), "CLAP: nothing asked before activation" );
            p->prepare( 48000, twPluginInsert::kChunkFrames );
            check( p->takeRestartRequest() == twPlugin::kRestartRequestLook,
                   "CLAP: the host vends clap.latency, and changed() inside activate() "
                   "is recorded as a LOOK" );
            check( !p->takeRestartRequest(), "CLAP: ...once (the take consumes it)" );
            p->reset();
            check( p->takeRestartRequest() == twPlugin::kRestartRequestRestart,
                   "CLAP: a reset re-reports (request_restart), recorded as a RESTART" );
            p->setParam( 1, 480.0 );
            p->process( ins, outs, n );
            check( p->reportedLatency() == 480 &&
                   p->takeRestartRequest() == twPlugin::kRestartRequestRestart,
                   "CLAP: a Latency value reaching process() reports 480 and asks for a restart" );
            p->restart();
            check( p->takeRestartRequest() == twPlugin::kRestartRequestLook &&
                   p->reportedLatency() == 480,
                   "CLAP: restart() re-activates (changed() again), latency kept" );
        }
    }
#endif
#ifdef TW_TESTVST3_PATH
    {
        twPluginDescriptor desc;
        desc.format = "vst3";
        desc.uid    = "455457545453535654334C4154000000";
        desc.path   = TW_TESTVST3_PATH;
        desc.name   = "TW Test VST3 Latency";
        std::unique_ptr<twPlugin> p = pluginRegistry().instantiate( desc );
        if( check( p != nullptr, "VST3: TestLatency instantiates" ) ) {
            p->prepare( 48000, twPluginInsert::kChunkFrames );
            check( !p->takeRestartRequest(),
                   "VST3: a kLatencyChanged raised inside our own setActive is not "
                   "recorded (inv. 53)" );
            p->reset();
            check( !p->takeRestartRequest(), "VST3: ...nor one raised inside reset()" );
            p->setParam( 1, 480.0 / 96000.0 );
            p->process( ins, outs, n );
            check( p->reportedLatency() == 480 &&
                   p->takeRestartRequest() == twPlugin::kRestartRequestLook,
                   "VST3: a Latency value reaching process() reports 480, and its "
                   "kLatencyChanged is recorded for the slot" );
            check( !p->takeRestartRequest(), "VST3: ...once" );
            p->restart();
            check( !p->takeRestartRequest() && p->reportedLatency() == 480,
                   "VST3: restart() re-activates inside the host-call window, latency kept" );
        }
    }
#endif
    return gFailures;
}
#endif

// ---------------------------------------------------------------------------
// Proposal 60 M8 (QBX-413): A REAL CHANGE STALES EXACTLY WHAT MOVED. The
// latency walk counts an insert's OWN latency moving as a move of its output:
// the insert and everything after it on the walk get a new content epoch, and
// what lies BEFORE it (its source) keeps its pages. A re-publication of an
// unchanged graph moves nothing. Without the own-latency term a graph whose
// only path is the latent one moves no align, and nothing would stale at all:
// the root's epoch would not move, and a running transport's flip
// (AudioEngine::setReadAhead) would take the OLD pages at the new offset.
static int testRealChangeStalesWhatMoved()
{
    std::cout << "=== proposal 60 M8: a real latency change stales exactly what moved ==="
              << std::endl;
    tw303aEnvironment env;
    env.setSRate( 48000 );
    auto makeProc = [&env]( std::uint32_t lat, WatchMock **out ) {
        auto hold = std::make_shared<WatchMock *>( nullptr );
        auto proc = std::make_shared<twPluginSlotProcessor>(
            env,
            [lat, hold]() -> std::unique_ptr<twPlugin> {
                auto p = std::make_unique<WatchMock>( lat, false );
                *hold = p.get();
                return p;
            },
            twPluginIoLayout{ 2, 2 } );
        proc->setChannelCount( 2 );
        *out = *hold;
        return proc;
    };
    WatchMock *latent = nullptr, *after = nullptr;
    auto procA = makeProc( 1000, &latent );
    auto procB = makeProc( 0, &after );
    if( !check( latent && after, "M8: the watch mocks instantiate" ) ) return gFailures;

    auto source = std::make_shared<TestSource>( env, 2 );
    source->init();
    auto insA = std::make_shared<twPluginInsert>( env, procA );
    insA->init();
    insA->setInput( 0, source->linkOutput( 0 ) );
    auto insB = std::make_shared<twPluginInsert>( env, procB );
    insB->init();
    insB->setInput( 0, insA->linkOutput( 0 ) );

    check( twComponent::publishPathLatency( insB ) == 1000, "M8: the path through the latent insert is 1000" );
    const uint64_t s0 = source->contentEpochNow();
    const uint64_t a0 = insA->contentEpochNow();
    const uint64_t b0 = insB->contentEpochNow();
    twComponent::publishPathLatency( insB );
    check( source->contentEpochNow() == s0 && insA->contentEpochNow() == a0 &&
           insB->contentEpochNow() == b0,
           "M8: re-publishing an unchanged graph moves no epoch" );

    // The plugin reports 480 and asks to be looked at: a real change.
    latent->lat_.store( 480 );
    latent->looked.store( true );
    const twPluginSlotProcessor::LatencyRead r = procA->pollLatency( false );
    check( r.changed && procA->latencyFrames() == 480, "M8: the cache moves 1000 -> 480" );
    check( twComponent::publishPathLatency( insB ) == 480, "M8: the path follows, 480" );
    check( insA->contentEpochNow() > a0, "M8: the latent insert's pages are stale (its OWN latency moved)" );
    check( insB->contentEpochNow() > b0, "M8: ...and so are those of what follows it" );
    check( source->contentEpochNow() == s0, "M8: ...and NOT those before it" );
    const uint64_t a1 = insA->contentEpochNow(), b1 = insB->contentEpochNow();
    twComponent::publishPathLatency( insB );
    check( insA->contentEpochNow() == a1 && insB->contentEpochNow() == b1,
           "M8: publishing again moves nothing (a re-report never re-stales)" );
    return gFailures;
}

int testPluginInsert()
{
    testBuiltinPlugin();
    testChannelPolicy();
    testMissingAndReload();
    testChainAudio();
    testConcurrentSlotFreeze();
    testEventAbi();
    testGeneratorSlot();
    testLiveCatchUp();
    testFrozenRunResume();
    testNoteFeedFollowsMaterial();
    testAuxBuses();
    testSidechain();
#ifdef TW_TESTCLAP_PATH
    testClapBackend();
    testClapEditor();
    testClapEditorFlushWhileProcessing();
    testClapParamsRescanValues();
    testRoutedOutReset();
    testEffectPreRoll();
    testOwnLatency();
    testLatencyCache();
    testRealChangeStalesWhatMoved();
#else
    std::cout << "=== CLAP backend: SKIPPED (built without TW_HAVE_CLAP) ===" << std::endl;
#endif
#ifdef TW_TESTVST3_PATH
    testVst3Backend();
    testVst3ParamFlush();
#else
    std::cout << "=== VST3 backend: SKIPPED (built without TW_HAVE_VST3) ===" << std::endl;
#endif

    if( gFailures ) {
        std::cerr << "=== " << gFailures << " check(s) failed ===" << std::endl;
        return 1;
    }
    std::cout << "=== All tests passed ===" << std::endl;
    return 0;
}

}  // namespace audio

// Entry point for standalone test (if invoked directly).
#if defined(TEST_PLUGIN_INSERT_MAIN)
int main() {
    return audio::testPluginInsert();
}
#endif
