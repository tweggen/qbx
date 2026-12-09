// latency_fixture_test - proposal 60 M1 (QBX-406): the PDC fixture, driven by a
// RAW host.
//
// tw.test.clap.latency and its VST3 twin exist to make a host's latency
// handling testable: a runtime Latency parameter, a real delay line of exactly
// that many frames, and a re-report on every reset, unconditionally, the way
// iPlug2 plugins do (trap T1, the restart livelock). This test gates THE
// FIXTURE, not qbx's handling of it, so it talks to the plugin through the
// format's own ABI with a host of its own that COUNTS what the plugin asks
// for. qbx's backends would hide the very thing measured here: twClapPlugin
// records request_restart as a flag only an editor drains, and
// twVst3ComponentHandler drops a restartComponent raised inside a call the
// host made (QBX-219's guard) -- which is every reset.
//
// The gates (ticket QBX-406):
//   * the reported value follows the parameter, through every route a value
//     can reach the plugin by, and the delay line delays by exactly that;
//   * a reset re-requests a restart, EVERY time, also when nothing changed.

#include "twclapmodule.h"

#include <clap/clap.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

#ifdef TW_TESTVST3_PATH
#include "twvst3host.h"
#include "twvst3module.h"

#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#endif

namespace {

int g_failures = 0;

bool check( bool cond, const std::string &what )
{
    std::cout << ( cond ? "  [PASS] " : "  [FAIL] " ) << what << std::endl;
    if( !cond ) ++g_failures;
    return cond;
}

constexpr std::uint32_t kBlock = 512;

// Where the impulse fed at `inFrame` of block 0 came out, over `blocks` blocks
// of output, and whether everything else was exactly zero. -1 = nowhere.
struct Impulse {
    long long at    = -1;
    float     value = 0.0f;
    bool      clean = true;   // exactly one non-zero sample on the channel
};

Impulse findImpulse( const std::vector<float> &out )
{
    Impulse r;
    for( std::size_t i = 0; i < out.size(); ++i ) {
        if( out[i] == 0.0f ) continue;
        if( r.at >= 0 ) r.clean = false;
        else { r.at = (long long)i; r.value = out[i]; }
    }
    return r;
}

// ============================================================================
// CLAP
// ============================================================================

struct ClapHost {
    clap_host_t         host{};
    clap_host_latency_t latency{};
    bool                vendLatency = true;
    int                 restarts    = 0;   // request_restart calls
    int                 changed     = 0;   // clap_host_latency::changed calls

    explicit ClapHost( bool vend ) : vendLatency( vend )
    {
        host.clap_version     = CLAP_VERSION_INIT;
        host.host_data        = this;
        host.name             = "latency_fixture_test";
        host.vendor           = "qbx";
        host.url              = "";
        host.version          = "1";
        host.get_extension    = &ClapHost::getExtension;
        host.request_restart  = &ClapHost::requestRestart;
        host.request_process  = &ClapHost::nop;
        host.request_callback = &ClapHost::nop;
        latency.changed       = &ClapHost::latencyChanged;
    }
    static ClapHost *self( const clap_host_t *h ) { return (ClapHost *)h->host_data; }
    static const void *getExtension( const clap_host_t *h, const char *id )
    {
        if( self( h )->vendLatency && id && !std::strcmp( id, CLAP_EXT_LATENCY ) )
            return &self( h )->latency;
        return nullptr;
    }
    static void requestRestart( const clap_host_t *h ) { ++self( h )->restarts; }
    static void latencyChanged( const clap_host_t *h ) { ++self( h )->changed; }
    static void nop( const clap_host_t * ) {}
};

// A one-event (or empty) input list and a sink for anything the plugin emits.
struct ClapEvents {
    clap_event_param_value_t ev{};
    bool                     has = false;
    clap_input_events_t      in{};
    clap_output_events_t     out{};

    ClapEvents()
    {
        in.ctx       = this;
        in.size      = []( const clap_input_events_t *l ) -> uint32_t {
            return ( (ClapEvents *)l->ctx )->has ? 1u : 0u;
        };
        in.get       = []( const clap_input_events_t *l, uint32_t ) -> const clap_event_header_t * {
            return &( (ClapEvents *)l->ctx )->ev.header;
        };
        out.ctx      = this;
        out.try_push = []( const clap_output_events_t *, const clap_event_header_t * ) {
            return true;
        };
    }
    void set( clap_id id, double value, uint32_t time = 0 )
    {
        ev = clap_event_param_value_t{};
        ev.header.size     = sizeof( ev );
        ev.header.time     = time;
        ev.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
        ev.header.type     = CLAP_EVENT_PARAM_VALUE;
        ev.param_id        = id;
        ev.note_id         = -1;
        ev.port_index      = -1;
        ev.channel         = -1;
        ev.key             = -1;
        ev.value           = value;
        has                = true;
    }
    void clear() { has = false; }
};

struct ClapInstance {
    const clap_plugin_t         *p      = nullptr;
    const clap_plugin_latency_t *lat    = nullptr;
    const clap_plugin_params_t  *params = nullptr;
    const clap_plugin_state_t   *state  = nullptr;

    std::uint32_t latency() const { return lat ? lat->get( p ) : 0xffffffffu; }

    // The main-thread route: params.flush with one value event.
    void flush( clap_id id, double value )
    {
        ClapEvents e;
        e.set( id, value );
        params->flush( p, &e.in, &e.out );
    }

    // One block: `impulseAt` (< 0 = none) of 1.0 on the left, 0.5 on the
    // right, everything else 0; the output appended to outL/outR.
    bool process( long long impulseAt, std::vector<float> &outL, std::vector<float> &outR,
                  ClapEvents *events = nullptr )
    {
        std::vector<float> inL( kBlock, 0.0f ), inR( kBlock, 0.0f );
        std::vector<float> oL( kBlock, -9.0f ), oR( kBlock, -9.0f );
        if( impulseAt >= 0 && impulseAt < (long long)kBlock ) {
            inL[(std::size_t)impulseAt] = 1.0f;
            inR[(std::size_t)impulseAt] = 0.5f;
        }
        float *ins[2]  = { inL.data(), inR.data() };
        float *outs[2] = { oL.data(), oR.data() };
        clap_audio_buffer_t ib{}, ob{};
        ib.data32 = ins;   ib.channel_count = 2;
        ob.data32 = outs;  ob.channel_count = 2;
        ClapEvents none;
        ClapEvents *ev = events ? events : &none;
        clap_process_t pr{};
        pr.steady_time         = -1;
        pr.frames_count        = kBlock;
        pr.audio_inputs        = &ib;
        pr.audio_outputs       = &ob;
        pr.audio_inputs_count  = 1;
        pr.audio_outputs_count = 1;
        pr.in_events           = &ev->in;
        pr.out_events          = &ev->out;
        const clap_process_status st = p->process( p, &pr );
        outL.insert( outL.end(), oL.begin(), oL.end() );
        outR.insert( outR.end(), oR.begin(), oR.end() );
        return st != CLAP_PROCESS_ERROR;
    }
};

ClapInstance makeClap( const clap_plugin_factory_t *f, ClapHost &host )
{
    ClapInstance i;
    i.p = f->create_plugin( f, &host.host, "tw.test.clap.latency" );
    if( !i.p || !i.p->init( i.p ) ) { i.p = nullptr; return i; }
    i.lat    = (const clap_plugin_latency_t *)i.p->get_extension( i.p, CLAP_EXT_LATENCY );
    i.params = (const clap_plugin_params_t *)i.p->get_extension( i.p, CLAP_EXT_PARAMS );
    i.state  = (const clap_plugin_state_t *)i.p->get_extension( i.p, CLAP_EXT_STATE );
    return i;
}

// An impulse fed at frame 100 of the first block must come out at exactly
// 100 + expect on both channels, at its own level, and nowhere else.
void checkDelay( ClapInstance &inst, std::uint32_t expect, const std::string &what )
{
    std::vector<float> L, R;
    bool ok = true;
    const std::uint32_t blocks = ( 100 + expect ) / kBlock + 2;
    for( std::uint32_t b = 0; b < blocks; ++b )
        ok = inst.process( b == 0 ? 100 : -1, L, R ) && ok;
    const Impulse l = findImpulse( L ), r = findImpulse( R );
    check( ok && l.at == (long long)( 100 + expect ) && l.clean && l.value == 1.0f &&
               r.at == (long long)( 100 + expect ) && r.clean && r.value == 0.5f,
           what + ": an impulse at frame 100 leaves at exactly " +
               std::to_string( 100 + expect ) + " (got " + std::to_string( l.at ) + "/" +
               std::to_string( r.at ) + ")" );
}

void testClap()
{
    std::cout << "=== tw.test.clap.latency, raw CLAP host (" << TW_TESTCLAP_PATH << ") ==="
              << std::endl;
    std::shared_ptr<audio::twClapModule> mod = audio::twClapModule::open( TW_TESTCLAP_PATH );
    const clap_plugin_factory_t *f = mod ? mod->factory() : nullptr;
    if( !check( f != nullptr, "the module opens and has a plugin factory" ) ) return;

    bool listed = false;
    for( uint32_t k = 0; k < f->get_plugin_count( f ); ++k ) {
        const clap_plugin_descriptor_t *d = f->get_plugin_descriptor( f, k );
        if( d && d->id && !std::strcmp( d->id, "tw.test.clap.latency" ) ) listed = true;
    }
    check( listed, "the factory lists tw.test.clap.latency" );

    ClapHost     host( true );
    ClapInstance a = makeClap( f, host );
    if( !check( a.p && a.lat && a.params && a.state,
                "it instantiates, and offers clap.latency, clap.params and clap.state" ) )
        return;

    // --- the parameter --------------------------------------------------------
    check( a.params->count( a.p ) == 2, "two parameters: Gain and Latency" );
    clap_param_info_t info{};
    if( check( a.params->get_info( a.p, 1, &info ), "parameter index 1 exists" ) ) {
        check( info.id == 1 && std::string( info.name ) == "Latency",
               "...it is id 1, \"Latency\"" );
        check( info.min_value == 0.0 && info.max_value == 96000.0 &&
                   info.default_value == 1000.0,
               "...0..96000 frames, default 1000" );
        check( ( info.flags & CLAP_PARAM_IS_STEPPED ) && ( info.flags & CLAP_PARAM_IS_AUTOMATABLE ),
               "...stepped and automatable" );
    }
    check( a.latency() == 1000, "an unedited instance reports its default, 1000" );

    // --- activation: changed() where the host vends clap.latency -------------
    check( a.p->activate( a.p, 48000.0, 1, kBlock ), "activate()" );
    check( host.changed == 1, "activate() calls clap_host_latency::changed() once" );
    check( host.restarts == 0, "...and requests no restart" );
    a.p->start_processing( a.p );

    // --- THE RESET GATE: a re-report every time, also of an unchanged value ---
    a.p->reset( a.p );
    check( host.restarts == 1, "reset() requests a restart" );
    check( a.latency() == 1000, "...re-reporting an UNCHANGED 1000" );
    for( int k = 0; k < 49; ++k ) a.p->reset( a.p );
    check( host.restarts == 50, "fifty resets request fifty restarts (no compare, as iPlug2)" );

    // --- the value follows the parameter, through flush() --------------------
    const int before = host.restarts;
    a.flush( 1, 480.0 );
    check( a.latency() == 480, "params.flush(Latency = 480): clap.latency reports 480" );
    double v = -1.0;
    check( a.params->get_value( a.p, 1, &v ) && v == 480.0, "...and get_value reads 480" );
    check( host.restarts == before + 1, "...and the change requests a restart" );
    a.flush( 1, 480.0 );
    check( host.restarts == before + 2, "the SAME value again requests one again (unconditional)" );
    a.flush( 1, 200000.0 );
    check( a.latency() == 96000, "a value above the range is clamped to 96000" );
    a.flush( 1, 479.6 );
    check( a.latency() == 480, "a fractional value steps to the nearest frame" );

    // --- the delay line delays by exactly the reported value -----------------
    a.p->reset( a.p );
    checkDelay( a, 480, "Latency 480" );

    // ...and through process(): an event at frame 0 of a block.
    {
        const int r0 = host.restarts;
        a.p->reset( a.p );
        ClapEvents e;
        e.set( 1, 1000.0 );
        std::vector<float> L, R;
        a.process( -1, L, R, &e );
        check( a.latency() == 1000, "a Latency event inside process() moves the report to 1000" );
        check( host.restarts == r0 + 2, "...the reset and the change each requested a restart" );
        a.p->reset( a.p );
        checkDelay( a, 1000, "Latency 1000" );
    }

    a.flush( 1, 0.0 );
    a.p->reset( a.p );
    check( a.latency() == 0, "Latency 0 reports 0" );
    checkDelay( a, 0, "Latency 0 (an identity)" );

    // --- the gain is applied before the line ----------------------------------
    {
        a.flush( 1, 64.0 );
        a.flush( 0, 2.0 );
        a.p->reset( a.p );
        std::vector<float> L, R;
        a.process( 10, L, R );
        const Impulse l = findImpulse( L );
        check( l.at == 74 && l.clean && l.value == 2.0f, "Gain 2 then Latency 64: 2.0 at frame 74" );
        a.flush( 0, 1.0 );
    }

    // --- state: Gain and Latency, and a load re-reports ----------------------
    {
        a.flush( 1, 4321.0 );
        std::vector<std::uint8_t> blob;
        clap_ostream_t os{};
        os.ctx   = &blob;
        os.write = []( const clap_ostream_t *s, const void *buf, uint64_t n ) -> int64_t {
            auto *b = (std::vector<std::uint8_t> *)s->ctx;
            b->insert( b->end(), (const std::uint8_t *)buf, (const std::uint8_t *)buf + n );
            return (int64_t)n;
        };
        check( a.state->save( a.p, &os ) && blob.size() == 16,
               "clap.state saves 16 bytes (Gain, Latency)" );

        ClapHost     host2( false );
        ClapInstance b = makeClap( f, host2 );
        struct Rd { const std::vector<std::uint8_t> *b; std::size_t at; } rd{ &blob, 0 };
        clap_istream_t is{};
        is.ctx  = &rd;
        is.read = []( const clap_istream_t *s, void *buf, uint64_t n ) -> int64_t {
            Rd *r = (Rd *)s->ctx;
            const std::size_t left = r->b->size() - r->at;
            const std::size_t k    = n < left ? (std::size_t)n : left;
            std::memcpy( buf, r->b->data() + r->at, k );
            r->at += k;
            return (int64_t)k;
        };
        if( check( b.p != nullptr, "a second instance, on a host WITHOUT clap.latency" ) ) {
            check( b.state->load( b.p, &is ) && b.latency() == 4321,
                   "loading the blob restores Latency 4321" );
            check( host2.restarts == 1, "...and the load re-reports it (a restart request)" );
            check( b.p->activate( b.p, 48000.0, 1, kBlock ) && host2.changed == 0,
                   "activate() on a host that vends no clap.latency calls nothing there" );
            b.p->reset( b.p );
            check( host2.restarts == 2, "...and its reset() still requests a restart" );
            b.p->deactivate( b.p );
            b.p->destroy( b.p );
        }
    }

    a.p->stop_processing( a.p );
    a.p->deactivate( a.p );
    a.p->destroy( a.p );

    // The existing ids are untouched: tw.test.clap.gain still reports 0.
    {
        ClapHost g( true );
        const clap_plugin_t *gp = f->create_plugin( f, &g.host, "tw.test.clap.gain" );
        if( check( gp && gp->init( gp ), "tw.test.clap.gain instantiates" ) ) {
            auto *gl = (const clap_plugin_latency_t *)gp->get_extension( gp, CLAP_EXT_LATENCY );
            gp->activate( gp, 48000.0, 1, kBlock );
            gp->reset( gp );
            check( gl && gl->get( gp ) == 0 && g.restarts == 0 && g.changed == 0,
                   "...reports 0, and neither its activate() nor its reset() reports anything" );
            gp->deactivate( gp );
        }
        if( gp ) gp->destroy( gp );
    }
}

// ============================================================================
// VST3
// ============================================================================

#ifdef TW_TESTVST3_PATH
using namespace Steinberg;

struct Vst3Block {
    std::vector<float> inL, inR, outL, outR;
    float *ins[2], *outs[2];
    Vst::AudioBusBuffers in{}, out{};
    Vst::ProcessData     data{};

    Vst3Block( int32 n, long long impulseAt, audio::twVst3ParamChanges *changes )
        : inL( (std::size_t)n, 0.0f ), inR( (std::size_t)n, 0.0f ),
          outL( (std::size_t)n, -9.0f ), outR( (std::size_t)n, -9.0f )
    {
        if( impulseAt >= 0 && impulseAt < n ) {
            inL[(std::size_t)impulseAt] = 1.0f;
            inR[(std::size_t)impulseAt] = 0.5f;
        }
        ins[0]  = inL.data();  ins[1]  = inR.data();
        outs[0] = outL.data(); outs[1] = outR.data();
        in.numChannels       = 2;
        in.channelBuffers32  = ins;
        out.numChannels      = 2;
        out.channelBuffers32 = outs;
        data.processMode           = Vst::kRealtime;
        data.symbolicSampleSize    = Vst::kSample32;
        data.numSamples            = n;
        data.numInputs             = n > 0 ? 1 : 0;
        data.numOutputs            = n > 0 ? 1 : 0;
        data.inputs                = n > 0 ? &in : nullptr;
        data.outputs               = n > 0 ? &out : nullptr;
        data.inputParameterChanges = changes;
    }
};

void testVst3()
{
    std::cout << "=== TW Test VST3 Latency, raw VST3 host (" << TW_TESTVST3_PATH << ") ==="
              << std::endl;
    std::shared_ptr<audio::twVst3Module> mod = audio::twVst3Module::open( TW_TESTVST3_PATH );
    IPluginFactory *f = mod ? mod->factory() : nullptr;
    if( !check( f != nullptr, "the module opens and has a factory" ) ) return;

    TUID cid{};
    bool found = false;
    for( int32 k = 0; k < f->countClasses(); ++k ) {
        PClassInfo ci;
        if( f->getClassInfo( k, &ci ) == kResultOk &&
            std::string( ci.name ) == "TW Test VST3 Latency" ) {
            std::memcpy( cid, ci.cid, sizeof( TUID ) );
            found = true;
        }
    }
    if( !check( found, "the factory lists \"TW Test VST3 Latency\"" ) ) return;
    std::cout << "       its uid: " << audio::vst3UidFromTuid( cid ) << std::endl;

    Vst::IComponent *comp = nullptr;
    if( !check( f->createInstance( cid, Vst::IComponent::iid, (void **)&comp ) == kResultOk && comp,
                "createInstance yields an IComponent" ) )
        return;
    comp->initialize( nullptr );
    Vst::IAudioProcessor *proc = nullptr;
    Vst::IEditController *ctrl = nullptr;
    comp->queryInterface( Vst::IAudioProcessor::iid, (void **)&proc );
    comp->queryInterface( Vst::IEditController::iid, (void **)&ctrl );
    if( !check( proc && ctrl, "...single component: IAudioProcessor and IEditController" ) ) {
        if( proc ) proc->release();
        if( ctrl ) ctrl->release();
        comp->release();
        return;
    }

    audio::twVst3ComponentHandler handler;
    ctrl->setComponentHandler( &handler );

    check( ctrl->getParameterCount() == 2, "two parameters" );
    Vst::ParameterInfo pi{};
    if( check( ctrl->getParameterInfo( 1, pi ) == kResultOk, "parameter index 1 exists" ) )
        check( pi.id == 1 && pi.stepCount == 96000 &&
                   std::fabs( pi.defaultNormalizedValue * 96000.0 - 1000.0 ) < 1e-6,
               "...id 1, stepped over 0..96000, default 1000" );
    check( proc->getLatencySamples() == 1000, "an unedited instance reports 1000" );

    Vst::SpeakerArrangement st = Vst::SpeakerArr::kStereo;
    proc->setBusArrangements( &st, 1, &st, 1 );
    Vst::ProcessSetup setup{ Vst::kRealtime, Vst::kSample32, (int32)kBlock, 48000.0 };
    proc->setupProcessing( setup );
    handler.takeRestartFlags();   // whatever setup said, start from nothing

    // --- THE RESET GATE: setActive(true) is VST3's reset ---------------------
    comp->setActive( true );
    check( ( handler.takeRestartFlags() & Vst::kLatencyChanged ) != 0,
           "setActive(true) raises restartComponent(kLatencyChanged)" );
    comp->setActive( false );
    check( handler.takeRestartFlags() == 0, "setActive(false) raises nothing" );
    comp->setActive( true );
    check( ( handler.takeRestartFlags() & Vst::kLatencyChanged ) != 0 &&
               proc->getLatencySamples() == 1000,
           "...and again on the next activation, re-reporting an UNCHANGED 1000" );
    proc->setProcessing( true );

    audio::twVst3ParamChanges changes;
    changes.reserve( 2, 4 );
    auto setParam = [&]( Vst::ParamID id, double normalized ) {
        changes.clearAll();
        int32 qi = 0, pidx = 0;
        if( Vst::IParamValueQueue *q = changes.addParameterData( id, qi ) )
            q->addPoint( 0, normalized, pidx );
        Vst3Block flush( 0, -1, &changes );
        proc->process( flush.data );
        changes.clearAll();
    };

    // --- the value follows the parameter (the host's numSamples == 0 flush) --
    setParam( 1, 480.0 / 96000.0 );
    check( proc->getLatencySamples() == 480, "a Latency point of 480 moves the report to 480" );
    check( ( handler.takeRestartFlags() & Vst::kLatencyChanged ) != 0,
           "...and raises kLatencyChanged" );
    setParam( 1, 480.0 / 96000.0 );
    check( ( handler.takeRestartFlags() & Vst::kLatencyChanged ) != 0,
           "the SAME value again raises it again (unconditional)" );

    // --- the delay line delays by exactly that --------------------------------
    comp->setActive( false );
    comp->setActive( true );
    handler.takeRestartFlags();
    {
        std::vector<float> L, R;
        for( int b = 0; b < 3; ++b ) {
            Vst3Block blk( (int32)kBlock, b == 0 ? 100 : -1, nullptr );
            proc->process( blk.data );
            L.insert( L.end(), blk.outL.begin(), blk.outL.end() );
            R.insert( R.end(), blk.outR.begin(), blk.outR.end() );
        }
        const Impulse l = findImpulse( L ), r = findImpulse( R );
        check( l.at == 580 && l.clean && l.value == 1.0f && r.at == 580 && r.clean &&
                   r.value == 0.5f,
               "Latency 480: an impulse at frame 100 leaves at exactly 580 (got " +
                   std::to_string( l.at ) + "/" + std::to_string( r.at ) + ")" );
    }

    proc->setProcessing( false );
    comp->setActive( false );
    ctrl->setComponentHandler( nullptr );
    comp->terminate();
    ctrl->release();
    proc->release();
    comp->release();
}
#endif

}  // namespace

int main()
{
    testClap();
#ifdef TW_TESTVST3_PATH
    testVst3();
#else
    std::cout << "=== VST3 half SKIPPED: no twtestvst3 fixture in this build ===" << std::endl;
#endif
    std::cout << ( g_failures ? "FAILED: " : "OK: " ) << g_failures << " failure(s)" << std::endl;
    return g_failures ? 1 : 0;
}
