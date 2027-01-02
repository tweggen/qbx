#include <cstdlib>
// QBX-498, PLAN 61 M0: THE LIVE-LANE INTERLEAVING SWEEP.
//
// (plan/proposed/61_LIVE_LANE_OWNERSHIP.md §3.4, §5, §8 row M0; playback
// CONTRACT inv. 37.) A generated family of cells on QBX-453's virtual device
// clock. Each cell puts the TARGET track of the fixture in one OWNER STATE
// (the first event), reaches one WORKER PHASE of that state, lands a SECOND
// EVENT there, plays on, and judges what the RT consumed with the oracle:
//
//   P1 one renderer: every call that advances a processor's run (the
//      twPluginSlotProcessor observer, twSlotCall) is made by the party that
//      owns the processor at that point, judged in call order around the
//      owner as the product's own state shows it before and after each
//      party's step (the pump's own render of a departing member inside its
//      tail restart is the pump's by inv. 34);
//   P2 only the affected track waits: a STAYING track never goes without
//      (outside a block the RT missed as a whole - the pump's class), is
//      never faded and never reset (a seek or a wrap resets every track,
//      inv. 24, and may cost the pump's blocks);
//   P3 every seam a crossfade: no frame-to-frame step above 0.01 on any
//      track outside the pump's class;
//   P4 no doubled or dropped material: each track's QBX-490 material tag
//      (0.25 + 1e-5 x (material mod 500)), decoded per track at the RT's
//      output, keeps its offset to the position between two ADJACENT frames
//      at level, and no track ever plays above its level (a doubled copy).
//      An offset change across a crossfade (the D12 repeat) or across a gap
//      (a fade, a re-chase) is a counted transition, not a failure.
//
// THE PER-TRACK TEST TAP is the RT's output itself: every track of the
// fixture plays on a channel of its own (channel k = track k, every plan
// four channels wide), so channel k of what mixStream() consumed IS track k
// after its fader, observed once (O9's one observation point).
//
// THE BASELINE: each cell's signature (reached, P1-P4, the pump's wake
// blocked other than in a counted wait, waits that timed out) is pinned in
// live_sweep_baseline.inc and asserted exactly. O9's miss account (absent
// frames per track ROLE and class) is printed and measured only.
//
// Run: playback_test --sweep <context>.<event>   (one ctest entry each)
//      playback_test --sweep all [--print]        (the whole table)
#include "tw/playback/twliveclock.h"
#include "tw/playback/twliveplan.h"
#include "tw/playback/twlivepump.h"
#include "tw/playback/twlivejob.h"
#include "tw/playback/twlivering.h"
#include "tw/playback/twlivetail.h"
#include "tw/plugins/twplugin.h"
#include "tw/plugins/twpluginevents.h"
#include "tw/plugins/twpluginslotproc.h"
#include "tw/events/tweventsource.h"
#include "tw/graph/tw303aenv.h"
#include "tw/graph/tw_freeze_context.h"
#include "tw/graph/twcomponent.h"
#include "tw/pages/tw_output_page.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using audio::twLiveRole;
using audio::twLiveRoleScope;
using audio::twPlugin;
using audio::twPluginIoLayout;
using audio::twPluginSlotProcessor;
using audio::twSlotCall;

namespace {

// ---------------------------------------------------------------- constants

constexpr int      kCh      = 4;      // channels per track = tracks with a tap
constexpr length_t kBlock   = 1024;
constexpr float    kLevel   = 0.25f;
constexpr float    kTagUnit = 1e-5f;
constexpr int      kTagMod  = 500;
constexpr std::int64_t kStart = 480000;   // play from 10 s; every note held since 0
constexpr int      kHangMs  = 2000;       // the cell's one real-time bound (§3.4)
constexpr std::uint32_t kGrow  = 4800;    // a lag or alignDelay grow
constexpr std::uint32_t kShrink = 2400;   // ... and shrink
constexpr std::uint32_t kBase  = 2400;
// THE RT MODEL (QBX-498 round 2): the ring's and the engine's seam crossfade
// (twSpeaker's liveCrossfadeFrames, 2.5 ms), and how long a re-wired root
// takes to re-freeze before its pages are served (the model's page latency).
constexpr std::uint32_t kRtFade      = 120;
constexpr std::int64_t  kRefreezeLag = 8 * 1024;    // every movable lag / alignDelay starts here

// Sabotage switches (plan 61 M0 arms (e) and (f)): the mid-render park, and
// the pump's wake on a SECOND thread. Both are true in the product's gate.
constexpr bool kParkEnabled       = true;
constexpr bool kWakeOnSecondThread = true;

enum Chan { cStay = 0, cHeavy = 1, cLat = 2, cKid = 3 };
const char *const kChanName[kCh] = { "stay", "heavy", "lat", "kid" };

// ---------------------------------------------------------------- the cells

enum Ctx { kPump, kArriving, kRechased, kDeparting, kReleased, kTakenBack, kFull, kFrozen, kCtxN };
enum Phase { kSteady, kPosted, kInBlock, kComplete, kReopened, kCancelled, kPhaseN };
enum Ev { kArm, kDisarm, kLagGrow, kLagShrink, kAlignGrow, kAlignShrink, kSeek, kWrap,
          kShrinkGrow, kSeekAlignGrow, kSeekBack, kToOutput, kEvN };

const char *const kCtxName[kCtxN]     = { "pump", "arriving", "rechased", "departing",
                                          "released", "takenback", "full", "frozen" };
const char *const kPhaseName[kPhaseN] = { "steady", "posted", "inblock", "complete",
                                          "reopened", "cancelled" };
const char *const kEvName[kEvN]       = { "arm", "disarm", "laggrow", "lagshrink",
                                          "aligngrow", "alignshrink", "seek", "wrap",
                                          "shrinkgrow", "seekaligngrow", "seekback",
                                          "tooutput" };

struct CellSpec {
    Ctx   ctx;
    Phase ph;
    Ev    ev;
    bool  forceTimeout = false;   // the wake's wait takes its timeout path (forced)
    std::string id() const
    {
        std::string s = std::string( kCtxName[ctx] ) + "." + kPhaseName[ph] + "." + kEvName[ev];
        if( forceTimeout ) s += ".timeout";
        return s;
    }
};

// The phases a context has (§3.4's owner state x worker phase), and the
// events that apply to it. A combination left out is not a cell; the reason
// is in the comment.
std::vector<Phase> phasesOf( Ctx c )
{
    switch( c ) {
    case kPump: case kReleased: case kTakenBack: case kFull: case kFrozen: return { kSteady };
    case kArriving: case kRechased: return { kPosted, kInBlock, kComplete, kReopened, kCancelled };
    case kDeparting: return { kPosted, kInBlock, kComplete };
    default: return {};
    }
}
bool applies( Ctx c, Ev e )
{
    // QBX-541 (playback inv. 29): a job that holds kMaxMembers members meets
    // one more arrival - the arm is the only event that makes one.
    if( c == kFull ) return e == kArm;
    // QBX-541 (playback inv. 22): the departing member carries frozen inputs
    // - the disarm is the event that hands it to the tail.
    if( c == kFrozen ) return e == kDisarm;
    // QBX-541 (playback inv. 29, NC-29.7): a plan that puts a CANCELLED
    // member's processor on the output track (cellsOf(): the cancelled
    // phase alone).
    if( e == kToOutput ) return c == kArriving;
    // The shrink-then-grow cell is a re-chase's (§3.2, A5, M4b).
    if( e == kShrinkGrow ) return c == kRechased;
    // QBX-509: a seek, then an alignDelay grow of G within G frames (the
    // always-running alignment line may replay pre-seek material).
    if( e == kSeekAlignGrow ) return c == kPump;
    // QBX-538 (inv. 34 (5)): a seek BACK by less than the pump's lead plus a
    // block, announced as the product does (the request before the jump):
    // with no tail (the pump context) and with a tail in flight.
    if( e == kSeekBack ) return c == kPump || c == kDeparting;
    // A second hand-back after a claim waits, in the monitor, until the
    // first is served (one tail per plan): monitor-side, live_* qxa only.
    if( e == kDisarm && ( c == kReleased || c == kTakenBack ) ) return false;
    return true;
}
std::vector<CellSpec> cellsOf( Ctx c, Ev e )
{
    std::vector<CellSpec> v;
    if( !applies( c, e ) ) return v;
    for( Phase p : phasesOf( c ) ) {
        if( e == kToOutput && p != kCancelled ) continue;
        v.push_back( { c, p, e, false } );
        // The pump's restart of a tail at a seek or a wrap, taken from a
        // worker inside its block, with the wait forced onto its timeout
        // path (QBX-481's worker restart instead of QBX-485's).
        if( c == kDeparting && p == kInBlock && ( e == kSeek || e == kWrap ) )
            v.push_back( { c, p, e, true } );
    }
    return v;
}

// ---------------------------------------------------------------- fixture

thread_local int t_step = -1;   // the party step running on this thread

struct Sim;

// A GENERATOR WITH A MATERIAL TAG on ONE channel (the per-track tap). It
// sounds kLevel + 1e-5 x (material mod 500) while a note is held, at the
// material position the slot hands it, and charges its cost (frames / speed)
// to the virtual clock of the party rendering it (QBX-453's HeavyGen; speed 0
// costs nothing). `hook` runs at the top of every process(): the mid-render
// park's way in.
class TagGen : public twPlugin {
public:
    TagGen( int ch, double speed, std::function<void( double )> charge )
        : ch_( ch ), speed_( speed ), charge_( std::move( charge ) )
    { io_.audioInputs = 0; io_.audioOutputs = kCh; }

    std::function<void()> hook;

    const twPluginIoLayout &ioLayout() const override { return io_; }
    void prepare( std::uint32_t, std::uint32_t ) override {}
    void reset() override { notes_ = 0; resets_.fetch_add( 1 ); }
    void process( const float *const *in, float *const *out, std::uint32_t n ) override
    {
        const audio::twEventList      none{};
        audio::twEventOut             sink;
        const audio::twProcessContext ctx{};
        float *const *const buses[1] = { out };
        process( in, buses, n, none, sink, ctx );
    }
    void process( const float *const *, float *const *const *outBuses, std::uint32_t n,
                  const audio::twEventList &events, audio::twEventOut &,
                  const audio::twProcessContext &ctx ) override
    {
        if( hook ) hook();
        for( std::uint32_t k = 0; k < events.count; ++k ) {
            if( events.events[k].kind == twEventKind::NoteOn ) ++notes_;
            if( events.events[k].kind == twEventKind::NoteOff && notes_ > 0 ) --notes_;
        }
        float *const *out = outBuses ? outBuses[0] : nullptr;
        if( out ) {
            for( int c = 0; c < kCh; ++c )
                if( out[c] ) std::fill( out[c], out[c] + n, 0.0f );
            if( out[ch_] && notes_ > 0 ) {
                const bool pos = ctx.has( audio::twCtxPosition );
                for( std::uint32_t i = 0; i < n; ++i ) {
                    const std::int64_t m = ctx.position + (std::int64_t)i;
                    out[ch_][i] = kLevel + ( pos ? kTagUnit * (float)( ( m % kTagMod + kTagMod ) % kTagMod ) : 0.0f );
                }
            }
        }
        if( charge_ && speed_ > 0.0 ) charge_( (double)n / speed_ );
    }
    std::size_t paramCount() const override { return 0; }
    audio::twPluginParamInfo paramInfo( std::size_t ) const override { return {}; }
    double getParam( std::uint32_t ) const override { return 0.0; }
    void   setParam( std::uint32_t, double ) override {}
    std::vector<std::uint8_t> saveState() const override { return {}; }
    bool loadState( const std::vector<std::uint8_t> & ) override { return true; }
    audio::twPluginCapabilities capabilities() const override
    {
        audio::twPluginCapabilities c;
        c.acceptsNotes = true;
        c.isInstrument = true;
        c.notePortsIn  = 1;
        return c;
    }
    int resets() const { return resets_.load(); }

private:
    twPluginIoLayout             io_{};
    int                          ch_;
    double                       speed_;
    std::function<void( double )> charge_;
    int                          notes_ = 0;
    std::atomic<int>             resets_{ 0 };
};

// A LATENT EFFECT (the arithmetic of tw.test.clap.latency as a unit
// processor): a pure delay of `lat` frames on every channel, reporting it.
class LatFx : public twPlugin {
public:
    explicit LatFx( std::uint32_t lat ) : lat_( lat )
    {
        io_.audioInputs = kCh; io_.audioOutputs = kCh;
        reset();
    }
    const twPluginIoLayout &ioLayout() const override { return io_; }
    void prepare( std::uint32_t, std::uint32_t ) override {}
    void reset() override
    {
        for( int c = 0; c < kCh; ++c ) ring_[c].assign( lat_ + 1, 0.0f );
        at_ = 0;
    }
    void process( const float *const *in, float *const *out, std::uint32_t n ) override
    {
        for( std::uint32_t i = 0; i < n; ++i ) {
            for( int c = 0; c < kCh; ++c ) {
                const float x = ( in && in[c] ) ? in[c][i] : 0.0f;
                ring_[c][at_] = x;
                const std::size_t rd = ( at_ + 1 ) % ring_[c].size();
                if( out && out[c] ) out[c][i] = ring_[c][rd];
            }
            at_ = ( at_ + 1 ) % ring_[0].size();
        }
    }
    std::uint32_t reportedLatency() const override { return lat_; }
    std::size_t paramCount() const override { return 0; }
    audio::twPluginParamInfo paramInfo( std::size_t ) const override { return {}; }
    double getParam( std::uint32_t ) const override { return 0.0; }
    void   setParam( std::uint32_t, double ) override {}
    std::vector<std::uint8_t> saveState() const override { return {}; }
    bool loadState( const std::vector<std::uint8_t> & ) override { return true; }

private:
    twPluginIoLayout   io_{};
    std::uint32_t      lat_;
    std::vector<float> ring_[kCh];
    std::size_t        at_ = 0;
};

// QBX-541 (playback inv. 22): A FROZEN INPUT - an unarmed child's frozen
// pages under the track that reads it (SLivePlanBuilder's frozenInputs).
// Every frame carries the heavy channel's material tag of its own position
// (material = the page's position); the other channels are silent. The
// cell freezes its pages over [first, last) only: a read past `last` finds
// no page, which is the try-lock lookup's miss (silence, counted).
class FrozenTag : public twComponent {
public:
    explicit FrozenTag( tw303aEnvironment &e ) : twComponent( e ) {}
    idx_t getOutputChannels() const override { return (idx_t)kCh; }
    bool  isSeekable() const override { return true; }
    int   seekTo( offset_t ) override { return 0; }
    void  reset() override {}
    length_t renderPageWide( twOutputPage &page, length_t frames, const sample_t *,
                             length_t ) override
    {
        length_t n = frames;
        if( n > (length_t)page.channelFrames() ) n = (length_t)page.channelFrames();
        for( idx_t c = 0; c < (idx_t)page.channels(); ++c ) {
            sample_t *dst = page.channelPtr( c );
            for( length_t i = 0; i < n; ++i ) {
                const std::int64_t m = (std::int64_t)page.startPosition + (std::int64_t)i;
                dst[i] = c == cHeavy ? kLevel + kTagUnit * (float)( ( m % kTagMod + kTagMod ) % kTagMod )
                                     : 0.0f;
            }
        }
        return n;
    }
    length_t renderFrames( sample_t *out, length_t n, const sample_t *, length_t, idx_t ) override
    {
        for( length_t i = 0; i < n; ++i ) out[i] = 0.0f;
        return n;
    }
    void createOutputLatches() override {}
    idx_t getNInputs() const override { return 0; }
    idx_t getNOutputs() const override { return 1; }
    const char *getInputName( idx_t ) const override { return nullptr; }
    const char *getOutputName( idx_t ) const override { return "frozentag"; }
};

class HeldNote : public twEventSource {
public:
    HeldNote( std::int16_t key, std::int32_t id ) : key_( key ), id_( id ) {}
    void collect( std::int64_t startPos, std::int64_t, twEventBlock &out ) const override
    {
        out.clear();
        if( startPos > 0 ) {
            twHeldNote h;
            h.channel = 0; h.key = key_; h.noteId = id_; h.velocity = 100.0;
            h.start = 0; h.duration = 0;
            out.chase.notes.push_back( h );
        } else {
            twEvent e;
            e.time = -startPos; e.kind = twEventKind::NoteOn; e.channel = 0;
            e.key = key_; e.noteId = id_; e.value = 100.0; e.duration = 0;
            out.events.push_back( e );
        }
        out.sortEvents();
    }
private:
    std::int16_t key_;
    std::int32_t id_;
};

// QBX-541: a feed with no note - a generator that sounds nothing of its
// own (the frozen context's heavy: what it plays is its frozen input, which
// the slot sums onto the generator's output).
class NoNotes : public twEventSource {
public:
    void collect( std::int64_t, std::int64_t, twEventBlock &out ) const override { out.clear(); }
};

// THE DEVICE, THE WORKERS' VIRTUAL CLOCKS AND THE TAP (QBX-486's Sim, four
// channels wide, with the position and the ring's silence per frame).
// THE FROZEN LANE, AS THE RT SEES IT (QBX-498 round 2). Each root epoch holds
// a set of tracks (a channel mask: the tracks the frozen sum has, i.e. the
// ones not live-owned at that wiring) and becomes servable kRefreezeLag
// device frames after its bump. A served page is an IDEAL copy: each held
// track's exact material at the live lane's offset for it, so any seam the
// RT gets right is seamless and what remains is the live lane's own. The
// engine's rules (AudioEngine::setLiveHoldEpoch / setLiveSeam, QBX-438/439/
// 444/485): pages older than a hold are kept; a change of page that crosses
// the disarm cut, the arm epoch the pull plays, or a retake window's edge is
// crossfaded over kRtFade from the page in hand, any other change is hard,
// and a jump in position drops the page in hand (no fade).
struct RootModel {
    struct Ep { std::uint64_t e; std::uint8_t mask; std::int64_t availAt; };
    std::vector<Ep> eps;
    std::uint64_t latest = 1;
    long          dF[kCh] = { 0, 0, 0, 0 };
    std::uint64_t served = 0, from = 0;
    std::int64_t  nextPos = -1;
    std::uint32_t fadeDone = 0, fadeN = 0;
    std::uint64_t armFades = 0, seamFades = 0, hardFlips = 0;
    std::uint8_t maskOf( std::uint64_t e ) const
    {
        std::uint8_t m = 0;
        for( const Ep &x : eps ) if( x.e <= e ) m = x.mask;
        return m;
    }
    std::uint64_t newest( std::int64_t dev ) const
    {
        std::uint64_t r = 0;
        for( const Ep &x : eps ) if( x.availAt <= dev ) r = x.e;
        return r;
    }
};

struct Sim {
    twEngineClock &clock;
    twLiveMixRing &ring;
    double         t  = 0.0;   // the device
    double         tj = 0.0;   // the join worker
    double         tt = 0.0;   // the tail worker
    std::int64_t   played = 0;
    bool           recOn  = false;
    std::mutex     m;          // a wake on a second thread pulls too
    twLiveMixReader rd;
    twLiveMixState  st;
    std::vector<float>        o[kCh];
    std::vector<float>        rec[kCh];
    std::vector<std::int64_t> pos;      // per frame: the position the RT delivered
    std::vector<std::uint8_t> pumpBlk;  // per frame: a block the RT went (partly) without
    std::uint64_t             silentFrames = 0;
    std::uint64_t             gatedBlocks  = 0;   // pulls in which the gate refused an entry
    // QBX-538: pulls in which the RT met THE FUTURE - the ring's head is
    // for a position past the one it wants (mixStream's notYet): it had the
    // pump's material, but for a timeline the clock has moved back from.
    std::uint64_t             futurePulls  = 0;
    bool                      futureIsMiss = false;   // QBX-538: set for the seekback cells
    RootModel                 root;
    std::int64_t              dev = 0;   // device frames pulled, monotone
    Sim( twEngineClock &c, twLiveMixRing &r ) : clock( c ), ring( r )
    {
        for( int k = 0; k < kCh; ++k ) o[k].assign( (std::size_t)kBlock, 0.0f );
        st.fadeFrames = kRtFade;
    }
    static float tagAt( long d, std::int64_t pos )
    {
        const std::int64_t m = pos - (std::int64_t)d;
        return kLevel + kTagUnit * (float)( ( m % kTagMod + kTagMod ) % kTagMod );
    }
    // twSpeaker's frozen half, before the ring is summed onto it: the hold,
    // the seams, the page served; true when the engine began an ARM seam
    // (the ring's fade-in then restarts, as twSpeaker does).
    bool frozen( std::int64_t p )
    {
        const std::int64_t to = p + (std::int64_t)kBlock;
        const std::uint64_t hold = twlive::pageHoldFor( ring, rd, p, to );
        const std::uint64_t armE = twlive::armSeamFor( ring, p, to );
        const std::uint64_t cut  = ring.disarmCutEpoch();
        std::uint64_t rf = 0, rt = 0;
        ring.newestRetake( rf, rt );
        RootModel &R = root;
        std::uint64_t target = R.newest( dev );
        if( hold != 0 && target >= hold && R.served != 0 && R.served < hold ) target = R.served;
        bool armStarted = false;
        if( R.nextPos != p || R.served == 0 ) {
            R.served = target;
            R.fadeN  = 0;
        } else if( target != R.served ) {
            auto crosses = [&]( std::uint64_t e ) { return e != 0 && R.served < e && target >= e; };
            const bool a = crosses( armE );
            if( a || crosses( cut ) || crosses( rf ) || crosses( rt ) ) {
                R.from = R.served; R.fadeDone = 0; R.fadeN = kRtFade;
                if( a ) { armStarted = true; ++R.armFades; } else ++R.seamFades;
            } else {
                ++R.hardFlips;
                R.fadeN = 0;
            }
            R.served = target;
        }
        R.nextPos = to;
        const std::uint8_t mN = R.maskOf( R.served ), mO = R.maskOf( R.from );
        for( int c = 0; c < kCh; ++c )
            for( length_t i = 0; i < kBlock; ++i ) {
                const std::int64_t at = p + (std::int64_t)i;
                float v = ( mN >> c & 1 ) ? tagAt( R.dF[c], at ) : 0.0f;
                const std::uint32_t k = R.fadeDone + (std::uint32_t)i;
                if( R.fadeN != 0 && k < R.fadeN ) {
                    const float ov = ( mO >> c & 1 ) ? tagAt( R.dF[c], at ) : 0.0f;
                    const float t  = (float)k / (float)R.fadeN;
                    v = ov + t * ( v - ov );
                }
                o[c][i] = v;
            }
        if( R.fadeN != 0 ) {
            R.fadeDone += (std::uint32_t)kBlock;
            if( R.fadeDone >= R.fadeN ) R.fadeN = 0;
        }
        ring.noteServedRoot( R.served );
        return armStarted;
    }
    void start( std::int64_t nf )
    {
        played = nf;
        t      = (double)( nf - kBlock );
        if( tj < t ) tj = t;
        if( tt < t ) tt = t;
        clock.stamp( nf - kBlock, nf, 0 );
    }
    void pull( std::int64_t p )
    {
        float *outs[kCh];
        for( int k = 0; k < kCh; ++k ) outs[k] = o[k].data();
        const bool armSeam = frozen( p );
        dev += (std::int64_t)kBlock;
        twLiveMixGate g; g.wantPos = p; g.haveRoot = true; g.enginePos = true;
        g.rootEpoch = root.served;
        if( armSeam ) st.restartFadeIn();
        twLiveStreamStats stats;
        twlive::mixStream( outs, kCh, (std::size_t)kBlock, p, g, ring, rd, st, stats );
        if( !recOn ) return;
        // The PUMP class is a block the ring had nothing for (a gap, a
        // starvation): framesSilent also counts what the epoch GATE refused,
        // and a refusal is the RT's verdict, never excused as a pump miss.
        // QBX-538: in a seekback cell, nor is a gap in front of the FUTURE
        // (the ring held the pump's material for a position past the one
        // wanted: the timeline the clock moved back from, a seek the pump did
        // not make - its decision, not its lateness), so P2 counts it. Only
        // there: the tail contexts' unannounced wraps meet such gaps too
        // (futurePulls), pinned as they are.
        const bool without = stats.starved > 0 ||
                             ( stats.framesSilent > 0 && stats.gated == 0 &&
                               !( futureIsMiss && stats.notYet > 0 ) );
        gatedBlocks += stats.gated > 0 ? 1 : 0;
        futurePulls += stats.notYet > 0 ? 1 : 0;
        silentFrames += stats.framesSilent;
        for( int k = 0; k < kCh; ++k ) rec[k].insert( rec[k].end(), o[k].begin(), o[k].end() );
        for( length_t i = 0; i < kBlock; ++i ) {
            pos.push_back( p + (std::int64_t)i );
            pumpBlk.push_back( without ? 1 : 0 );
        }
    }
    void advance( double dt )
    {
        std::lock_guard<std::mutex> lk( m );
        t += dt;
        while( t >= (double)played ) {
            pull( played );
            clock.stamp( played, played + kBlock, 0 );
            played += kBlock;
        }
    }
    void idle() { advance( (double)played - t ); }
    void charge( double dt )
    {
        switch( twLiveRoleScope::current() ) {
        case twLiveRole::Join: tj += dt; break;
        case twLiveRole::Tail: tt += dt; break;
        case twLiveRole::Pump: advance( dt ); break;
        default: break;   // the freeze path runs beside the device
        }
    }
};

// What a cell measures.
struct TrackAcc {
    std::int64_t absentW = 0, absentP = 0, wait = 0, fade = 0, over = 0, steps = 0,
                 pumpSteps = 0, jumps = 0, blend = 0, xfadeSeams = 0, gapSeams = 0;
    std::int64_t foreign = 0;   // a stable run at an offset no published shape gives
    std::int64_t stale   = 0;   // ...of which decodes as material from before a jump
    std::int64_t firstSound = -1, lastSound = -1;
    int          resets = 0;
};

struct Result {
    bool        reached = false;
    std::string unreachedWhy;
    int         p1 = 0, untagged = 0;
    std::string p1First;
    std::int64_t stayMiss = 0, stayFade = 0;
    int         stayResets = 0;
    std::int64_t p3 = 0, p4 = 0;
    int         lockBlocked = 0;            // the pump's wake blocked other than in a counted wait
    std::uint64_t timeouts = 0;              // waits that ran out (bounded) or hung (unbounded)
    std::uint64_t forced = 0, blockedWaits = 0;
    std::int64_t observed = 0;               // observer calls in the window (arm (d))
    bool        observerSilent = false;
    // QBX-499 (plan 61 M1): the owner table's shadow disagreements with the
    // jobs' membership over the whole cell (must be 0), the edges it
    // mirrored, and P5 - the pump's blocking takes of a slot mutex
    // (twSlotCall::isLock()) in the window on a processor its table does not
    // give the pump (must be 0 since M2, QBX-500: O8, inv. 40, not pinned),
    // with those on a processor the held plan does not name apart.
    std::uint64_t shadow = 0, transfers = 0, idDups = 0, conflicts = 0;
    int           pumpBlock = 0, pumpBlockGone = 0, pumpLocks = 0;
    std::string   pumpBlockFirst;
    // QBX-501 (plan 61 M3, P6): the second arrival (kid, the arm event's
    // track): the role of its first run advance (its reposition: reset +
    // chase) and the pump's early chases of it. Not pinned: where a job
    // runs at the event, the join worker must make it and the pump none.
    int           kidFirstRole = 0, kidPumpChases = 0;
    // QBX-541 (the full context, inv. 29): the job as the second arrival
    // met it - jobs posted, hand-ins accepted, claims, live members - and
    // the jobs and hand-ins at the cell's end. Held, not pinned.
    std::uint64_t fullJobs = 0, fullHandIns = 0, fullClaims = 0, endJobs = 0, endHandIns = 0;
    int           fullMembers = -1;
    // QBX-541 (the frozen context, inv. 22): the tail's frozen-input misses,
    // the count its blocks' reads past the last frozen page make, the
    // pump's, and the tail record's heavy channel: frames held at level
    // before the expected silence, silent after it, and any other.
    std::uint64_t tailFrozenMisses = 0, tailFrozenMissesWant = 0, pumpFrozenMisses = 0;
    std::int64_t  tailAtLevel = 0, tailSilent = 0, tailOther = 0, tailSilenceAt = -1;
    bool          tailSeen = false;
    std::int64_t  frames = 0;   // the window's length at the tap
    TrackAcc    acc[kCh];
    const char *role[kCh] = { "-", "-", "-", "-" };
    std::uint64_t pumpMissFrames = 0;
    std::uint64_t futurePulls = 0;   // QBX-538: see Sim::futurePulls
    std::uint64_t gatedPulls = 0, armFades = 0, seamFades = 0, hardFlips = 0;
    int           finishesBeforeEvent = 0;
    std::string sig() const
    {
        if( !reached ) return "UNREACHED";
        char b[256];
        snprintf( b, sizeof b, "P1=%d P2=%lld/%lld/%d P3=%lld P4=%lld lock=%d to=%llu",
                  p1 + untagged, (long long)stayMiss, (long long)stayFade, stayResets,
                  (long long)p3, (long long)p4, lockBlocked, (unsigned long long)timeouts );
        return b;
    }
};

// ---------------------------------------------------------------- the rig

// The plan's shape: who is in it, at which lag and alignDelay, and who
// departs under the tail.
struct Shape {
    bool          heavyIn = true, kidIn = false;
    std::uint32_t heavyLag = kBase, heavyAlign = kBase, latLag = kBase, latAlign = kBase;
    bool          heavyDeparts = false, latDeparts = false;
    bool          latIn = true;
    // QBX-541: the extra untapped tracks x0..x<extras-1> (the full context),
    // heavy reading a frozen input (the frozen context).
    int           extras = 0;
    bool          heavyFrozen = false, heavyOnOut = false;
};

enum Owner { oNone = 0, oPump, oJoin, oTail, oFreeze };
const char *const kOwnerName[] = { "none", "pump", "join", "tail", "freeze" };

struct Proc {
    const char                            *name;
    std::shared_ptr<twPluginSlotProcessor> slot;
    TagGen                                *gen = nullptr;
    int                                    chan;
    bool                                   lat = false;   // the lat track's processors
};

struct Logged {
    twSlotCall call;
    int        step;
    bool       inTailRestart;
};

// The departing (or arriving) members as a channel mask, and their flux tag
// (SLivePlanBuilder::fluxTagOf's role: one name per set).
inline std::uint8_t departMask( const Shape &s )
{
    return (std::uint8_t)( ( s.heavyDeparts ? 1u << cHeavy : 0u ) | ( s.latDeparts ? 1u << cLat : 0u ) );
}
inline std::uint64_t tagOf( std::uint8_t mask ) { return 100u + mask; }

class Rig {
public:
    Rig( tw303aEnvironment &env, const CellSpec &spec );
    Result run();

private:
    // -- plans
    std::shared_ptr<twLivePlan> build( const Shape &s );
    void publish( const Shape &s, bool kept, std::uint64_t flipEpoch = 0,
                  std::uint64_t flipPrime = 0, int armChan = -1,
                  std::uint8_t windowMask = 0 );
    // QBX-521: the top-level members whose arm page the RT has not served
    // (SLiveMonitor::armWindowFlux_()), as a channel mask.
    std::uint8_t armWindowMask() const;
    // -- the model monitor's protocol (SLiveMonitor, shell inv. 97/104)
    void bump( std::uint8_t set, std::uint8_t clear );
    void armTrack( Shape s, int chan );
    void completePreRender( bool republish );
    void finishDisarm();
    void takeBack();
    void seekRepublish();
    void publishShape( const Shape &s, bool kept );
    // -- parties
    template <class F> auto party( twLiveRole role, F &&fn ) -> decltype( fn() );
    bool pumpOnce();
    bool runJoin();
    bool runTail();
    bool runWorkers();
    void step();
    void boundary();
    // -- the cell
    void firstEvent();
    void secondEvent();
    void pendingEvents();
    void applyEvent( Ev e );
    void seekTo( std::int64_t to, bool announced );
    void monitorPoll();
    void freezeRender();
    void park( twLiveRole role );
    void wakeBody();
    // -- the oracle
    Owner auth( const Proc &p ) const;
    void  snapshot( std::vector<Owner> &v ) const;
    void  judge( int step, const std::vector<Owner> &before, const std::vector<Owner> &after );
    static void observeCb( const twSlotCall &c, void *ctx );
    Result oracle();
    int  procIndex( const twPluginSlotProcessor *p ) const;
    bool departs( const Proc &p ) const;

    tw303aEnvironment &env_;
    CellSpec           spec_;
    int                rate_;
    twEngineClock      clock_;
    twLiveMixRing      ring_;
    Sim                sim_;
    std::unique_ptr<LiveGraphPump> pump_;
    std::vector<Proc>  procs_;
    std::shared_ptr<twLiveTail>       tail_;
    std::shared_ptr<const twLivePlan> cur_;
    Shape              shape_;
    // the observer's log
    std::mutex          logM_;
    std::vector<Logged> log_;
    int                 nextStep_ = 0;
    bool                window_   = false;
    std::int64_t        observed_ = 0;
    int                 p1_ = 0, untagged_ = 0;
    std::string         p1First_;
    // QBX-499: P5, counted in the observer (the pump's own thread).
    std::atomic<int>    pumpBlock_{ 0 }, pumpBlockGone_{ 0 }, pumpLocks_{ 0 };
    // QBX-501 (plan 61 M3): who made the second arrival's (kid's) first run
    // advance in the window - its chase (twLiveRole as an int, 0 = none) -
    // and the pump's early chases of it.
    std::atomic<int>    kidFirstRole_{ 0 }, kidPumpChases_{ 0 };
    std::string         pumpBlockFirst_;
    // the cell's progress
    std::int64_t t0_ = 0;
    bool  first_ = false, second_ = false, reached_ = false;
    std::string unreachedWhy_;
    bool  released_ = false, takenBack_ = false, reopenAsked_ = false;
    std::int64_t claimAt_ = -1, takeBackAt_ = -1, lastFreeze_ = -1;
    bool  parkArmed_ = false, parkFired_ = false;
    twLiveRole parkRole_ = twLiveRole::None;
    std::thread wake_;
    int   lockBlocked_ = 0;
    std::uint64_t joinBlocksAtPost_ = 0;
    int   guard_ = 0;
    std::int64_t pendingGrowAt_ = -1, pendingAlignAt_ = -1, pendingSeekAt_ = -1;
    // QBX-538: the seek back's jump, made once the pump has woken on the
    // seek's request (SApplication::setGlobalLocatorPos(): the monitor, then
    // requestSeek(), which the RT adopts at its next callback).
    std::int64_t pendingBackBy_ = 0, pendingBackTo_ = 0;
    std::uint64_t seekTickets_ = 0, backTicket_ = 0;
    int          pumpWakes_ = 0, pumpWakesAtBack_ = 0;
    std::vector<Shape> shapes_;   // every shape published in the window (P4's legal offsets)
    std::vector<std::int64_t> jumpsBy_;   // each seek's or wrap's distance (stale material)
    // The model monitor's state: SLiveMonitor's tailStage_, disarmEpoch_,
    // planGen_ and armEpochOf_ (heavy's).
    int           tailStage_   = 0;   // 0 none, 1 pre-render, 2 hand-back
    std::uint64_t disarmEpoch_ = 0, gen_ = 0, heavyArmEpoch_ = 0, kidArmEpoch_ = 0;
public:
    int finishes_ = 0, finishesBeforeEvent_ = 0;
private:
    int   resets0_[kCh] = { 0, 0, 0, 0 };
    bool  seekLike_ = false;
    // QBX-541: the full context's arrivals (extras armed so far, the
    // counters at the window's start, when the job became full) and the
    // frozen context's input and last tail.
    void armExtra( int x );
    void fullStep();
    int           fullArmed_ = 0;
    std::int64_t  fullAt_ = -1;
    std::uint64_t claims0_ = 0, jobs0_ = 0, handIns0_ = 0;
    std::uint64_t fullJobs_ = 0, fullHandIns_ = 0, fullClaims_ = 0;
    int           fullMembers_ = -1;
    std::shared_ptr<FrozenTag>  frozen_;
    int                         heavyFx_ = -1;   // the tooutput cell's effect on heavy
    std::shared_ptr<twLiveTail> lastTail_;
};

// QBX-541: the frozen context's pages end here: a read at or past it misses.
// Page-aligned, past every frame of the tail the RT plays (the tail is
// claimed once it has rendered its 4 s; the root serves the member some
// 8 blocks later) and well inside the 4 s the tail renders.
inline offset_t frozenEnd() { return 11 * (offset_t)twOutputPage::FRAME_CAPACITY; }

Rig::Rig( tw303aEnvironment &env, const CellSpec &spec )
    : env_( env ), spec_( spec ), rate_( (int)env.getSRate() ), sim_( clock_, ring_ )
{
    sim_.futureIsMiss = spec.ev == kSeekBack;
    seekLike_ = spec.ev == kSeek || spec.ev == kWrap || spec.ev == kSeekAlignGrow || spec.ev == kSeekBack ||
                spec.ctx == kTakenBack ||
                spec.ph == kCancelled;
    Sim *sim = &sim_;
    auto make = [&]( const char *name, int chan, double speed, bool lat ) {
        auto slotp = std::make_shared<TagGen *>( nullptr );   // outlives a re-instantiation
        auto slot = std::make_shared<twPluginSlotProcessor>(
            env_,
            [slotp, chan, speed, sim]() -> std::unique_ptr<twPlugin> {
                TagGen *g = new TagGen( chan, speed, [sim]( double dt ) { sim->charge( dt ); } );
                *slotp = g;
                return std::unique_ptr<twPlugin>( g );
            },
            twPluginIoLayout{ 0, kCh } );
        slot->setChannelCount( kCh );
        Proc p{ name, slot, *slotp, chan, lat };
        slot->setEventSource( std::make_shared<HeldNote>( (std::int16_t)( 60 + chan ), chan + 1 ) );
        procs_.push_back( p );
    };
    make( "stay", cStay, 0.0, false );
    make( "heavy", cHeavy, 20.0, false );
    make( "latgen", cLat, 0.0, true );
    {
        auto fx = std::make_shared<twPluginSlotProcessor>(
            env_, []() -> std::unique_ptr<twPlugin> { return std::unique_ptr<twPlugin>( new LatFx( 1000 ) ); },
            twPluginIoLayout{ kCh, kCh } );
        fx->setChannelCount( kCh );
        procs_.push_back( Proc{ "latfx", fx, nullptr, cLat, true } );
    }
    make( "kid", cKid, 0.0, false );
    if( spec.ctx == kFull ) {
        // QBX-541: the job's members - untapped tracks x0..x15, each a
        // generator with no feed (silence, whoever renders it). x0 is the
        // ANCHOR: 2 s of chain pre-roll (its alignDelay) at half real time,
        // so its member runs some 90 blocks while the others - costing
        // nothing - arrive, catch up, are handed back and leave the pump's
        // member table (every member gets one block per turn: an anchor as
        // slow as real time would hold the light ones level with the pump).
        static const char *const kX[16] = { "x0", "x1", "x2", "x3", "x4", "x5", "x6", "x7",
                                            "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15" };
        for( int x = 0; x < 16; ++x ) {
            const double speed = x == 0 ? 2.0 : 0.0;
            auto slotp = std::make_shared<TagGen *>( nullptr );
            auto slot = std::make_shared<twPluginSlotProcessor>(
                env_,
                [slotp, speed, sim]() -> std::unique_ptr<twPlugin> {
                    TagGen *g = new TagGen( cStay, speed, [sim]( double dt ) { sim->charge( dt ); } );
                    *slotp = g;
                    return std::unique_ptr<twPlugin>( g );
                },
                twPluginIoLayout{ 0, kCh } );
            slot->setChannelCount( kCh );
            slot->setEventSource( std::make_shared<NoNotes>() );
            procs_.push_back( Proc{ kX[x], slot, *slotp, -1, false } );
        }
    }
    if( spec.ev == kToOutput ) {
        // heavy carries a pass-through EFFECT after its generator, a
        // processor of its arriving member that the event moves.
        auto fx = std::make_shared<twPluginSlotProcessor>(
            env_, []() -> std::unique_ptr<twPlugin> { return std::unique_ptr<twPlugin>( new LatFx( 0 ) ); },
            twPluginIoLayout{ kCh, kCh } );
        fx->setChannelCount( kCh );
        heavyFx_ = (int)procs_.size();
        procs_.push_back( Proc{ "heavyfx", fx, nullptr, cHeavy, false } );
    }
    if( spec.ctx == kFrozen ) {
        // QBX-541: heavy plays its FROZEN INPUT (an unarmed child's pages)
        // and no note of its own; it stays a generator, so its tail ends at
        // the cap, not on silence.
        procs_[1].slot->setEventSource( std::make_shared<NoNotes>() );
        frozen_ = std::make_shared<FrozenTag>( env_ );
        frozen_->init();
        // On a thread of its own: an earlier cell's pump marked this one a
        // live thread, where freezePage() refuses to render (a defused page).
        std::thread fz( [this] {
            for( offset_t ps = 0; ps < frozenEnd(); ps += (offset_t)twOutputPage::FRAME_CAPACITY )
                frozen_->freezePage( ps, nullptr, 0, (length_t)twOutputPage::FRAME_CAPACITY, rate_, nullptr );
        } );
        fz.join();
    }
}

// Track order (children before parents): stay, heavy, lat, kid, fold, out.
std::shared_ptr<twLivePlan> Rig::build( const Shape &s )
{
    auto plan = std::make_shared<twLivePlan>();
    plan->blockFrames = kBlock;
    plan->sampleRate  = rate_;
    plan->transport.playing = true;
    auto track = [&]( const char *name, std::uint64_t key ) {
        twLiveTrackPlan t;
        t.name = name; t.channels = kCh; t.key = key;
        return t;
    };
    std::vector<int> outKids;
    int heavyIdx = -1, latIdx = -1;
    {
        twLiveTrackPlan t = track( "stay", 11 );
        t.inserts.push_back( procs_[0].slot ); t.insertLin.push_back( 0 );
        outKids.push_back( (int)plan->tracks.size() );
        plan->tracks.push_back( std::move( t ) );
    }
    if( s.heavyIn ) {
        twLiveTrackPlan t = track( "heavy", 12 );
        t.inserts.push_back( procs_[1].slot ); t.insertLin.push_back( s.heavyLag );
        t.alignDelay = s.heavyAlign;
        if( heavyFx_ >= 0 && !s.heavyOnOut ) {
            t.inserts.push_back( procs_[(std::size_t)heavyFx_].slot ); t.insertLin.push_back( s.heavyLag );
        }
        if( s.heavyFrozen && frozen_ ) {
            // Read at pos - lag, so the material lands at the generator's
            // own offset (lag + alignDelay) at the output: the frozen copy
            // the root model serves after the claim is seamless with it.
            t.frozenInputs.push_back( frozen_ );
            t.frozenOffsets.push_back( -(std::int64_t)s.heavyLag );
        }
        heavyIdx = (int)plan->tracks.size();
        outKids.push_back( heavyIdx );
        plan->tracks.push_back( std::move( t ) );
    }
    if( s.latIn ) {
        twLiveTrackPlan t = track( "lat", 13 );
        t.inserts.push_back( procs_[2].slot ); t.insertLin.push_back( s.latLag );
        t.inserts.push_back( procs_[3].slot ); t.insertLin.push_back( s.latLag );
        t.alignDelay = s.latAlign;
        // QBX-513: the chain's own latency, as computeLatency() sets it in
        // the product (LatFx's 1000): the pump's pre-roll need (inv. 24).
        t.ownLatency = 1000;
        latIdx = (int)plan->tracks.size();
        outKids.push_back( latIdx );
        plan->tracks.push_back( std::move( t ) );
    }
    if( s.kidIn ) {
        twLiveTrackPlan kid = track( "kid", 15 );
        kid.inserts.push_back( procs_[4].slot ); kid.insertLin.push_back( 0 );
        const int kidIdx = (int)plan->tracks.size();
        plan->tracks.push_back( std::move( kid ) );
        twLiveTrackPlan fold = track( "fold", 14 );
        fold.liveChildren.push_back( kidIdx );
        plan->tracks[(std::size_t)kidIdx].parent = (int)plan->tracks.size();
        outKids.push_back( (int)plan->tracks.size() );
        plan->tracks.push_back( std::move( fold ) );
    }
    for( int x = 0; x < s.extras && 5 + x < (int)procs_.size(); ++x ) {
        twLiveTrackPlan t = track( procs_[(std::size_t)( 5 + x )].name, 100 + (std::uint64_t)x );
        t.inserts.push_back( procs_[(std::size_t)( 5 + x )].slot ); t.insertLin.push_back( 0 );
        if( x == 0 ) t.alignDelay = (std::uint32_t)( 2 * rate_ );   // the anchor's pre-roll
        outKids.push_back( (int)plan->tracks.size() );
        plan->tracks.push_back( std::move( t ) );
    }
    twLiveTrackPlan out = track( "out", 16 );
    if( s.heavyIn && s.heavyOnOut && heavyFx_ >= 0 ) {
        // heavy's effect on the OUTPUT track (move-plugin onto the master
        // lane's chain in the product; an instrument may not go there).
        out.inserts.push_back( procs_[(std::size_t)heavyFx_].slot ); out.insertLin.push_back( 0 );
    }
    const int outIdx = (int)plan->tracks.size();
    for( int k : outKids ) {
        plan->tracks[(std::size_t)k].parent = outIdx;
        out.liveChildren.push_back( k );
    }
    plan->tracks.push_back( std::move( out ) );
    plan->outputTrack = outIdx;
    if( s.heavyDeparts || s.latDeparts ) {
        if( s.heavyDeparts && heavyIdx >= 0 ) plan->tailTracks.push_back( heavyIdx );
        if( s.latDeparts ) plan->tailTracks.push_back( latIdx );
        plan->fluxTracks = plan->tailTracks;
        plan->fluxTag    = tagOf( departMask( s ) );
        plan->tail       = tail_;
    }
    return plan;
}

void Rig::publish( const Shape &s, bool kept, std::uint64_t flipEpoch,
                   std::uint64_t flipPrime, int armChan, std::uint8_t windowMask )
{
    auto p = build( s );
    p->generation     = ++gen_;
    p->flipEpoch      = flipEpoch;
    // A tail plan carries the disarm epoch once it is handed back
    // (SLiveMonitor::publishWithTail_), and every later one.
    p->flipEpochPrime = flipPrime != 0 ? flipPrime
                                       : ( departMask( s ) != 0 ? disarmEpoch_ : 0 );
    if( armChan >= 0 ) {
        // THE ARM FLUX (QBX-438): the arriving top-level member's share.
        const char *top = armChan == cKid ? "fold" : "heavy";
        for( std::size_t i = 0; i < p->tracks.size(); ++i )
            if( p->tracks[i].name == top ) p->fluxTracks = { (int)i };
        p->fluxTag = tagOf( (std::uint8_t)( 1u << armChan ) );
    } else if( windowMask != 0 ) {
        // QBX-521: a republish inside an arm's window carries the members
        // whose arm page is not served yet as its flux.
        p->fluxTracks.clear();
        for( std::size_t i = 0; i < p->tracks.size(); ++i ) {
            const std::string &n = p->tracks[i].name;
            if( ( n == "heavy" && ( windowMask & ( 1u << cHeavy ) ) ) ||
                ( n == "fold"  && ( windowMask & ( 1u << cKid ) ) ) )
                p->fluxTracks.push_back( (int)i );
        }
        if( !p->fluxTracks.empty() ) p->fluxTag = tagOf( windowMask );
    }
    {
        std::lock_guard<std::mutex> lk( sim_.m );
        sim_.root.dF[cStay]  = 0;
        sim_.root.dF[cHeavy] = (long)s.heavyLag + (long)s.heavyAlign;
        sim_.root.dF[cLat]   = (long)s.latLag + (long)s.latAlign + 1000;
        sim_.root.dF[cKid]   = 0;
    }
    if( !p->finalize( cur_.get() ) ) {
        printf( "FAIL sweep: a plan did not finalize\n" );
        return;
    }
    shape_ = s;
    cur_   = p;
    if( window_ ) shapes_.push_back( s );
    pump_->setPlan( p, kept );
}

// ---------------------------------------------------------------- parties

template <class F>
auto Rig::party( twLiveRole role, F &&fn ) -> decltype( fn() )
{
    std::vector<Owner> before, after;
    int id;
    {
        std::lock_guard<std::mutex> lk( logM_ );
        id = nextStep_++;
    }
    snapshot( before );
    const int was = t_step;
    t_step = id;
    struct Restore { int was; ~Restore() { t_step = was; } } restore{ was };
    twLiveRoleScope scope( role );
    if( role == twLiveRole::Pump ) ++pumpWakes_;
    auto r = fn();
    snapshot( after );
    judge( id, before, after );
    return r;
}

bool Rig::pumpOnce()
{
    ++guard_;
    joinBlocksAtPost_ = pump_->joinWorkerBlocks();   // the posted phase's witness
    return party( twLiveRole::Pump, [&] { return pump_->renderOneBlock(); } );
}

bool Rig::runJoin()
{
    bool did = false;
    while( sim_.tj <= sim_.t && guard_ < 2000000 ) {
        // A wake that waited for this block is joined inside the step, so
        // the step's owner snapshot is taken with the pump at rest.
        const int n = party( twLiveRole::Join, [&] {
            const int k = pump_->stepJoinWorkerForTest( 1 );
            if( wake_.joinable() ) wake_.join();
            return k;
        } );
        ++guard_;
        boundary();
        if( n == 0 ) { sim_.tj = sim_.t; break; }
        did = true;
    }
    return did;
}

bool Rig::runTail()
{
    bool did = false;
    while( sim_.tt <= sim_.t && guard_ < 2000000 ) {
        const int n = party( twLiveRole::Tail, [&] {
            const int k = pump_->stepTailWorkerForTest( 1 );
            if( wake_.joinable() ) wake_.join();
            return k;
        } );
        ++guard_;
        boundary();
        if( n == 0 ) { sim_.tt = sim_.t; break; }
        did = true;
    }
    return did;
}

bool Rig::runWorkers()
{
    const bool a = runJoin();
    const bool b = runTail();
    return a || b;
}

void Rig::step()
{
    const bool r = pumpOnce();
    boundary();
    if( r ) { runWorkers(); return; }
    if( runWorkers() ) return;
    sim_.idle();
    runWorkers();
}

// ---------------------------------------------------------------- the cell

void Rig::seekTo( std::int64_t to, bool announced )
{
    // The monitor is told of an announced seek before the engine jumps
    // (aboutToSeek()): a tail it has not claimed is held for the seek; a
    // claimed one is TAKEN BACK first (re-owned, retake(), republished).
    if( announced && tail_ ) {
        const twLiveTail::State s = tail_->state();
        if( s == twLiveTail::State::Running || s == twLiveTail::State::Complete )
            tail_->holdForSeek();
        if( tailStage_ == 2 && s == twLiveTail::State::Released ) takeBack();
    }
    {
        std::lock_guard<std::mutex> lk( sim_.m );
        jumpsBy_.push_back( to - sim_.played );   // the window may open at this jump
        sim_.start( to );
    }
    // SLiveMonitor's seek handler: with no tail in flight the plan is
    // republished gated on the root's epoch; with one, the tail plan. An
    // announced seek reaches it before the jump; a wrap only after the RT
    // has jumped (two blocks later here, pendingEvents()).
    if( announced ) seekRepublish();
    else            pendingSeekAt_ = sim_.played + 2 * (std::int64_t)kBlock;
}

// A SHAPE-ONLY CHANGE (a latency or an alignment, no member moved):
// SLiveMonitor::refresh()'s fast path republishes the plan gated on the
// root's epoch with no flux, or the tail plan while a tail is in flight.
void Rig::publishShape( const Shape &s, bool kept )
{
    if( tailStage_ == 0 ) publish( s, kept, sim_.root.latest, 0, -1, armWindowMask() );
    else                  publish( s, kept );
}

std::uint8_t Rig::armWindowMask() const
{
    const std::uint64_t served = ring_.servedRootEpoch();
    std::uint8_t m = 0;
    if( shape_.heavyIn && !shape_.heavyDeparts && heavyArmEpoch_ > served ) m |= (std::uint8_t)( 1u << cHeavy );
    if( shape_.kidIn && kidArmEpoch_ > served ) m |= (std::uint8_t)( 1u << cKid );
    return m;
}

void Rig::seekRepublish()
{
    if( tailStage_ == 0 ) publish( shape_, false, sim_.root.latest, 0, -1, armWindowMask() );
    else                  publish( shape_, false );
    pump_->requestReposition();
}

void Rig::applyEvent( Ev e )
{
    Shape s = shape_;
    // The target of a latency event or a second departure: heavy while it
    // is live, lat once heavy departs (a tail context).
    const bool heavyGone = s.heavyDeparts || !s.heavyIn;
    switch( e ) {
    case kArm:
        armTrack( s, cKid );
        break;
    case kDisarm: {
        // A second disarm while a tail is in flight finishes the first one
        // synchronously (SLiveMonitor::reconcile), then starts its own.
        if( tailStage_ != 0 ) {
            finishDisarm();
            ++finishesBeforeEvent_;
            s = shape_;
        }
        const bool heavyLeaves = s.heavyIn && !s.heavyDeparts;
        tail_ = std::make_shared<twLiveTail>( kCh, (length_t)rate_ * 4, 120, false, (length_t)rate_ );
        lastTail_ = tail_;
        if( heavyLeaves ) s.heavyDeparts = true; else s.latDeparts = true;
        // QBX-485: the arm window - pages older than the member's arm hold it.
        if( heavyLeaves && heavyArmEpoch_ > 1 )
            ring_.setRetake( 1, heavyArmEpoch_, tagOf( departMask( s ) ) );
        tailStage_   = 1;
        disarmEpoch_ = 0;
        publish( s, false );
        break;
    }
    case kLagGrow: case kLagShrink: case kShrinkGrow: {
        std::uint32_t &lag = heavyGone ? s.latLag : s.heavyLag;
        lag = e == kLagGrow ? lag + kGrow : ( lag > kShrink ? lag - kShrink : 0u );
        publishShape( s, true );
        break;
    }
    case kAlignGrow: case kAlignShrink: {
        std::uint32_t &al = heavyGone ? s.latAlign : s.heavyAlign;
        al = e == kAlignGrow ? al + kGrow : ( al > kShrink ? al - kShrink : 0u );
        publishShape( s, false );
        break;
    }
    // Seek and wrap distances are not multiples of the tag's period (500),
    // so material from before the jump decodes to a FOREIGN offset (P4).
    case kSeek:
        seekTo( sim_.played + 2 * rate_ + 137, true );
        break;
    case kWrap:
        seekTo( sim_.played - 3 * rate_ - 211, false );
        break;
    case kSeekAlignGrow:
        seekTo( sim_.played + 2 * rate_ + 137, true );
        pendingAlignAt_ = sim_.played + (std::int64_t)kGrow / 2;   // within G frames
        break;
    case kSeekBack:
        // QBX-538 (plan 61 §3.7): back by 437 frames - under the pump's
        // lead (2 blocks) plus a block from where the pump stands whatever it
        // has queued, and not a multiple of the tag's period - in the
        // product's order: the monitor first (the hold, or the take-back),
        // then the engine's request numbered by its TICKET, then the pump's
        // request with the target and the ticket (SLiveMonitor::seeked()),
        // and the jump at the RT's next callback after the pump's next wake
        // (pendingEvents()), which adopts the seek run.
        if( tail_ ) {
            const twLiveTail::State st = tail_->state();
            if( st == twLiveTail::State::Running || st == twLiveTail::State::Complete )
                tail_->holdForSeek();
            if( tailStage_ == 2 && st == twLiveTail::State::Released ) takeBack();
        }
        pendingBackTo_   = sim_.played - 437;
        backTicket_      = ++seekTickets_;
        if( tailStage_ == 0 ) publish( shape_, false, sim_.root.latest, 0, -1, armWindowMask() );
        else                  publish( shape_, false );
        pump_->requestSeekTo( (offset_t)pendingBackTo_, backTicket_ );
        pendingBackBy_   = 437;
        pumpWakesAtBack_ = pumpWakes_;
        break;
    case kToOutput:
        // the republish that moves heavy's effect - a cancelled member's
        // processor - onto the OUTPUT track, the run kept.
        s.heavyOnOut = true;
        publishShape( s, true );
        break;
    default: break;
    }
}

void Rig::firstEvent()
{
    first_ = true;
    Shape s = shape_;
    switch( spec_.ctx ) {
    case kPump: break;
    case kArriving:
        armTrack( s, cHeavy );
        break;
    case kRechased:
        s.heavyLag += kGrow;
        publishShape( s, true );
        break;
    case kDeparting: case kReleased: case kTakenBack:
        applyEvent( kDisarm );
        break;
    default: break;   // kFull: fullStep() arms the members; kFrozen: as the pump
    }
}

// QBX-541 (the full context): an untapped member track arrives - live-owned,
// then a shape republish on the kept run (no flux: it sounds nothing, so
// neither its arm seam nor its frozen copy carries a sample).
void Rig::armExtra( int x )
{
    procs_[(std::size_t)( 5 + x )].slot->setLiveOwned( true );
    Shape s = shape_;
    s.extras = x + 1;
    publishShape( s, true );
}

// The full context's stages, at every boundary before the second event:
// x<k> arrives once the job's worker has CLAIMED the k arrivals before it
// (so none is combined in the slot: 16 hand-ins accepted, the job full);
// then, once the light members are handed back (their slots in the pump's
// member table free again, so the job's own limit is what refuses), the
// second event - kid's arm, the 17th arrival.
void Rig::fullStep()
{
    const std::uint64_t claims = pump_->joinClaimsForTest() - claims0_;
    const int kMax = (int)twLiveJob::kMaxMembers;
    if( fullArmed_ < kMax ) {
        if( claims >= (std::uint64_t)fullArmed_ ) armExtra( fullArmed_++ );
        return;
    }
    if( claims < (std::uint64_t)kMax ) return;
    if( fullAt_ < 0 ) fullAt_ = sim_.played;
    if( sim_.played < fullAt_ + 8 * (std::int64_t)kBlock ) return;
    fullJobs_    = pump_->joinJobs() - jobs0_;
    fullHandIns_ = pump_->joinHandIns() - handIns0_;
    fullClaims_  = claims;
    fullMembers_ = pump_->joinMembersForTest();
    secondEvent();
}

void Rig::secondEvent()
{
    second_ = true;
    reached_ = true;
    applyEvent( spec_.ev );
    // The shrink's grow back past it, inside the history, 4 blocks later.
    if( spec_.ev == kShrinkGrow ) pendingGrowAt_ = sim_.played + 4 * (std::int64_t)kBlock;
}

// The later halves of the two-step events, at the first boundary past their
// time (sim positions: after a seek they count from the new position).
void Rig::pendingEvents()
{
    if( pendingBackBy_ > 0 && pumpWakes_ > pumpWakesAtBack_ ) {
        pendingBackBy_ = 0;
        std::lock_guard<std::mutex> lk( sim_.m );
        jumpsBy_.push_back( pendingBackTo_ - sim_.played );
        // The RT's callback that adopts the seek: the jump, the clock's
        // stamp, then (twSpeaker::adoptLiveSeek_()) the ring's adoption.
        sim_.start( pendingBackTo_ );
        ring_.adoptSeek( backTicket_, clock_.read().seq );
    }
    if( pendingSeekAt_ >= 0 && sim_.played >= pendingSeekAt_ ) {
        pendingSeekAt_ = -1;
        seekRepublish();
    }
    if( pendingGrowAt_ >= 0 && sim_.played >= pendingGrowAt_ ) {
        pendingGrowAt_ = -1;
        Shape s = shape_;
        std::uint32_t &lag = s.heavyDeparts ? s.latLag : s.heavyLag;
        lag += 2 * kGrow;   // past the shrink (kShrink) by more than it
        publishShape( s, true );
    }
    if( pendingAlignAt_ >= 0 && sim_.played >= pendingAlignAt_ ) {
        pendingAlignAt_ = -1;
        Shape s = shape_;
        s.heavyAlign += kGrow;
        publishShape( s, false );
    }
}

// THE MODEL MONITOR (§3.4): the claim of a finished tail and the hand-back
// of its members (setLiveOwned(false), the tail plan republished), the
// answer to the pump's ask for them back (re-owned, retake()), as
// SLiveMonitor drives the tail's own API. Its epochs, the flux layer and the
// served page are not modelled (live_* qxa cases only).
// THE MODEL MONITOR'S PROTOCOL (SLiveMonitor, shell invs. 97 and 104), the
// RT-facing half: what it publishes to the ring before each root bump.
void Rig::bump( std::uint8_t set, std::uint8_t clear )
{
    std::lock_guard<std::mutex> lk( sim_.m );
    RootModel &R = sim_.root;
    const std::uint8_t m = (std::uint8_t)( ( R.maskOf( R.latest ) | set ) & ~clear );
    R.eps.push_back( { R.latest + 1, m, sim_.dev + kRefreezeLag } );
    ++R.latest;
}

// AN ARM (SLiveMonitor::reconcile's arm half): a tail in flight is finished
// first, synchronously (an arrival ends it); the page hold before the bump;
// the bump (the root lacks the member from it on); the plan gated on that
// epoch with the member's flux.
void Rig::armTrack( Shape s, int chan )
{
    if( tailStage_ != 0 ) {
        finishDisarm();
        ++finishesBeforeEvent_;
        s.heavyIn = shape_.heavyIn; s.heavyDeparts = shape_.heavyDeparts;
        s.latIn = shape_.latIn; s.latDeparts = shape_.latDeparts;
    }
    for( Proc &p : procs_ ) if( p.chan == chan && ( chan != cHeavy || !p.lat ) ) p.slot->setLiveOwned( true );
    ring_.setPageHold( sim_.root.latest + 1, gen_ + 1 );
    bump( 0, (std::uint8_t)( 1u << chan ) );
    if( chan == cKid ) s.kidIn = true;
    if( chan == cHeavy ) s.heavyIn = true;
    const std::uint64_t A = sim_.root.latest;
    if( chan == cHeavy ) heavyArmEpoch_ = A;
    if( chan == cKid )   kidArmEpoch_   = A;
    publish( s, true, A, 0, chan );
}

// THE HAND-BACK (SLiveMonitor::completePreRender_): claimed or cancelled,
// awaited; ownership released; the cut and the page hold before the bump;
// the bump (the root holds the members again); the tail plan again, gated
// on the disarm epoch.
void Rig::completePreRender( bool republish )
{
    if( !tail_ ) return;
    if( !tail_->claimForHandBack() ) tail_->cancel();
    (void)tail_->waitIdle( 50 );
    for( Proc &p : procs_ ) if( departs( p ) ) p.slot->setLiveOwned( false );
    const std::uint8_t dm = departMask( shape_ );
    const std::uint64_t T = sim_.root.latest + 1;
    ring_.setDisarmCut( T, gen_ + 1, tagOf( dm ) );
    ring_.setPageHold( T, gen_ + 1 );
    bump( dm, 0 );
    disarmEpoch_ = T;
    tailStage_   = 2;
    released_    = true;
    claimAt_     = sim_.played;
    if( republish ) publish( shape_, false, 0, T );
}

// THE END OF A HAND-BACK (SLiveMonitor::finishDisarm): a pre-render still
// running is handed back now; then the members leave the plan.
void Rig::finishDisarm()
{
    if( tailStage_ == 1 ) completePreRender( false );
    Shape s = shape_;
    if( s.heavyDeparts ) { s.heavyIn = false; s.heavyDeparts = false; }
    if( s.latDeparts )   { s.latIn = false;   s.latDeparts = false; }
    tailStage_   = 0;
    disarmEpoch_ = 0;
    released_    = false;
    ++finishes_;
    publish( s, true );   // the queued run kept (SLiveMonitor::finishDisarm, QBX-443)
    tail_.reset();
}

// THE TAKE-BACK (SLiveMonitor::takeBackTail_): re-owned; the retake window
// and the page hold before the bump; the bump (the root lacks them again);
// back to the pre-render, the tail plan republished.
void Rig::takeBack()
{
    for( Proc &p : procs_ ) if( departs( p ) ) p.slot->setLiveOwned( true );
    (void)tail_->retake( -1 );
    const std::uint8_t dm = departMask( shape_ );
    const std::uint64_t T2 = sim_.root.latest + 1;
    ring_.setRetake( disarmEpoch_, T2, tagOf( dm ) );
    ring_.setPageHold( T2, gen_ + 1 );
    bump( 0, dm );
    tailStage_ = 1;
    released_  = false;
    takenBack_ = true;
    publish( shape_, false );
}

void Rig::monitorPoll()
{
    if( !tail_ ) return;
    if( tailStage_ == 1 && tail_->finished() ) {
        // In a departing cell the claim waits for the second event (the
        // cell's state is "not claimed").
        const bool mayClaim = spec_.ctx != kDeparting || second_;
        if( mayClaim && tail_->claimForHandBack() ) completePreRender( true );
        return;
    }
    if( tailStage_ != 2 ) return;
    if( tail_->state() == twLiveTail::State::Released && tail_->takeBackWanted() >= 0 ) {
        takeBack();
        return;
    }
    // THE EVIDENCE (QBX-437): the RT served a root page at least as new as
    // the un-wire. A context that needs the hand-back stage for its second
    // event keeps it until the event was made.
    const bool mayFinish = ( spec_.ctx != kReleased && spec_.ctx != kTakenBack ) || second_;
    if( mayFinish && sim_.root.served >= disarmEpoch_ ) finishDisarm();
}

// THE MODEL FREEZE RENDERER (QBX-454 gate (5)): every 8 blocks after the
// claim, two pages of the released members from a NON-live thread, ahead of
// the clock, between the pump's blocks.
void Rig::freezeRender()
{
    if( !released_ || claimAt_ < 0 ) return;
    if( lastFreeze_ >= 0 && sim_.played < lastFreeze_ + 8 * (std::int64_t)kBlock ) return;
    lastFreeze_ = sim_.played;
    std::vector<Proc *> rel;
    for( Proc &p : procs_ )
        if( p.gen && departs( p ) && !p.slot->liveOwned() ) rel.push_back( &p );
    if( rel.empty() ) return;
    party( twLiveRole::Freeze, [&] {
        const int sid = t_step;
        std::thread fz( [&, sid] {
            t_step = sid;
            twLiveRoleScope scope( twLiveRole::Freeze );
            std::vector<float> buf( (std::size_t)kCh * 4096 );
            float *outs[kCh];
            for( int c = 0; c < kCh; ++c ) outs[c] = buf.data() + (std::size_t)c * 4096;
            const offset_t pg = ( ( sim_.played / 65536 ) + 1 ) * 65536;
            for( Proc *p : rel ) p->slot->render( nullptr, outs, 4096, pg, true, rate_ );
        } );
        fz.join();
        return 0;
    } );
}

// THE MID-RENDER PARK (§3.4). Called from inside the target's process() on
// the worker's thread (the worker inside its block, the slot's lock held):
// the pump's wake runs on a REAL SECOND THREAD and makes the second event;
// the worker is released when the wake returns, or reports itself blocked
// in a counted wait (twLiveTail::blockedWaitsForTest()); a wake that does
// neither within the hang limit is blocked on something else (a lock the
// worker holds: P5's class) and is counted, then released.
void Rig::park( twLiveRole role )
{
    (void)role;
    std::atomic<bool> done{ false };
    const std::uint64_t b0 = twLiveTail::blockedWaitsForTest();
    if( !kWakeOnSecondThread ) {   // sabotage (f): the wake on the worker's own thread
        wakeBody();
        return;
    }
    wake_ = std::thread( [this, &done] {
        wakeBody();
        done.store( true );
    } );
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds( kHangMs );
    for( ;; ) {
        if( done.load() ) { wake_.join(); return; }
        if( twLiveTail::blockedWaitsForTest() > b0 ) return;   // the runner joins it
        if( std::chrono::steady_clock::now() >= until ) { ++lockBlocked_; return; }
        std::this_thread::sleep_for( std::chrono::microseconds( 50 ) );
    }
}

void Rig::wakeBody()
{
    if( spec_.ph == kCancelled ) {
        // The job cancelled by a seek while the worker is inside its last
        // block (A6's window); the second event lands at the next wake.
        seekTo( sim_.played + 2 * rate_, true );
        party( twLiveRole::Pump, [&] { return pump_->renderOneBlock(); } );
        if( pump_->joinStateForTest() != 3 ) {
            unreachedWhy_ = "the seek did not cancel the job";
            return;
        }
    }
    secondEvent();
    party( twLiveRole::Pump, [&] { return pump_->renderOneBlock(); } );
    if( spec_.ev == kToOutput ) {
        // the worker's last block is a LONG one (a heavy chase): the device
        // plays on and the pump renders its blocks meanwhile.
        for( int k = 0; k < 4; ++k ) {
            sim_.advance( (double)kBlock );
            party( twLiveRole::Pump, [&] { return pump_->renderOneBlock(); } );
        }
    }
}

// At every boundary between two parties' steps: the phase triggers, the
// model monitor and the model freeze renderer.
void Rig::boundary()
{
    if( !first_ ) return;
    if( second_ ) { pendingEvents(); monitorPoll(); freezeRender(); return; }
    pendingEvents();
    // Context stages before the phase (a claim, a take-back).
    if( spec_.ctx == kReleased || spec_.ctx == kTakenBack ) {
        monitorPoll();
        freezeRender();
        if( spec_.ctx == kReleased && released_ && sim_.played >= claimAt_ + 4 * (std::int64_t)kBlock ) {
            secondEvent();
            return;
        }
        if( spec_.ctx == kTakenBack ) {
            if( released_ && takeBackAt_ < 0 && sim_.played >= claimAt_ + 12 * (std::int64_t)kBlock ) {
                takeBackAt_ = sim_.played;
                applyEvent( kSeek );   // the monitor takes the claimed tail back
                return;
            }
            if( takeBackAt_ >= 0 && takenBack_ && pump_->tailTakeBacks() + pump_->tailPumpRestarts() > 0 ) {
                secondEvent();
                return;
            }
        }
        return;
    }
    if( spec_.ctx == kFull ) { fullStep(); return; }
    const bool job  = spec_.ctx == kArriving || spec_.ctx == kRechased;
    const bool tail = spec_.ctx == kDeparting;
    switch( spec_.ph ) {
    case kPosted:
        // Right after the pump step that posted the job (handed the tail
        // off), before the worker's first step: the event and one more wake.
        if( job && pump_->joinActiveForTest() && pump_->joinWorkerBlocks() == joinBlocksAtPost_ ) {
            secondEvent();
            pumpOnce();
        } else if( tail && tail_ && tail_->state() != twLiveTail::State::Pending &&
                   tail_->written() == 0 ) {
            secondEvent();
            pumpOnce();
        }
        break;
    case kComplete:
        if( job && pump_->joinActiveForTest() && pump_->joinStateForTest() == 2 ) secondEvent();
        else if( tail && tail_ && tail_->state() == twLiveTail::State::Complete ) secondEvent();
        break;
    case kReopened:
        if( !reopenAsked_ && pump_->joinActiveForTest() && pump_->joinStateForTest() == 2 ) {
            reopenAsked_ = true;
            Shape s = shape_;
            s.heavyLag += kGrow;   // a retarget of a Complete job reopens it (QBX-490/492)
            publishShape( s, false );
        } else if( reopenAsked_ && pump_->joinReopens() > 0 ) {
            secondEvent();
        }
        break;
    default: break;   // inblock / cancelled: the park makes the event
    }
}

// ---------------------------------------------------------------- oracle P1

int Rig::procIndex( const twPluginSlotProcessor *p ) const
{
    for( std::size_t i = 0; i < procs_.size(); ++i )
        if( procs_[i].slot.get() == p ) return (int)i;
    return -1;
}

bool Rig::departs( const Proc &p ) const
{
    if( p.chan == cHeavy ) return shape_.heavyDeparts;
    if( p.lat ) return shape_.latDeparts;
    return false;
}

// Who owns `p` now, as the product's own state shows it.
Owner Rig::auth( const Proc &p ) const
{
    if( !p.slot->liveOwned() ) return oFreeze;
    if( tail_ && departs( p ) ) {
        const twLiveTail::State s = tail_->state();
        if( s != twLiveTail::State::Pending && s != twLiveTail::State::Cancelled ) {
            if( tail_->joinHeld() && pump_->isJobProcessorForTest( p.slot.get() ) ) return oJoin;
            return oTail;
        }
    }
    if( pump_->isJobProcessorForTest( p.slot.get() ) ) return oJoin;
    return oPump;
}

void Rig::snapshot( std::vector<Owner> &v ) const
{
    v.resize( procs_.size() );
    for( std::size_t i = 0; i < procs_.size(); ++i ) v[i] = auth( procs_[i] );
}

void Rig::observeCb( const twSlotCall &c, void *ctx )
{
    Rig *r = static_cast<Rig *>( ctx );
    // QBX-499 (plan 61 M1, P5): a blocking take of a slot's mutex, joined
    // against the pump's owner table at the moment of the call - never
    // logged (not a run advance; P1 judges those).
    if( twSlotCall::isLock( c.method ) ) {
        if( !r->window_ || c.role != twLiveRole::Pump || !r->pump_ ) return;
        if( r->procIndex( c.proc ) < 0 ) return;
        r->pumpLocks_.fetch_add( 1 );
        twLiveOwnerEntry e;
        if( !r->pump_->ownerOfForTest( c.proc, e ) ) {
            r->pumpBlockGone_.fetch_add( 1 );
            return;
        }
        if( e.owner == twLiveOwner::Pump ) return;
        if( r->pumpBlock_.fetch_add( 1 ) == 0 ) {
            char b[160];
            snprintf( b, sizeof b, "%s method %d owned by %s",
                      r->procs_[(std::size_t)r->procIndex( c.proc )].name, (int)c.method,
                      twLiveOwnerName( e.owner ) );
            r->pumpBlockFirst_ = b;
        }
        return;
    }
    if( r->window_ && ( c.method == twSlotCall::Chase || c.method == twSlotCall::Render ||
                        c.method == twSlotCall::CatchUp ) ) {
        const int pi = r->procIndex( c.proc );
        if( pi >= 0 && r->procs_[(std::size_t)pi].chan == cKid ) {
            int none = 0;
            r->kidFirstRole_.compare_exchange_strong( none, (int)c.role );
            if( c.method == twSlotCall::Chase && c.role == twLiveRole::Pump )
                r->kidPumpChases_.fetch_add( 1 );
        }
    }
    std::lock_guard<std::mutex> lk( r->logM_ );
    r->log_.push_back( { c, t_step, LiveGraphPump::inTailRestartForTest() } );
}

// The calls of step `id`: each made by the owner before or after the step
// (a transfer inside the step is judged in call order by the party that
// makes it: the pump's fade-out before its post, the tail's take-over at
// the join's frontier), or by the pump inside its own tail restart.
void Rig::judge( int id, const std::vector<Owner> &before, const std::vector<Owner> &after )
{
    std::vector<Logged> mine;
    {
        std::lock_guard<std::mutex> lk( logM_ );
        auto it = std::stable_partition( log_.begin(), log_.end(),
                                         [id]( const Logged &l ) { return l.step != id; } );
        mine.assign( it, log_.end() );
        log_.erase( it, log_.end() );
    }
    if( !window_ ) return;
    for( const Logged &l : mine ) {
        const int pi = procIndex( l.call.proc );
        if( pi < 0 ) continue;
        ++observed_;
        if( l.call.method == twSlotCall::Refused ) continue;
        Owner r = oNone;
        switch( l.call.role ) {
        case twLiveRole::Pump:   r = oPump; break;
        case twLiveRole::Join:   r = oJoin; break;
        case twLiveRole::Tail:   r = oTail; break;
        case twLiveRole::Freeze: r = oFreeze; break;
        default: break;
        }
        if( r == oNone ) { ++untagged_; continue; }
        const Owner b = before[(std::size_t)pi], a = after[(std::size_t)pi];
        if( r == b || r == a ) continue;
        if( r == oPump && l.inTailRestart && ( b == oTail || a == oTail ) ) continue;
        if( ++p1_ == 1 ) {
            char buf[200];
            snprintf( buf, sizeof buf, "%s by %s (owner %s -> %s) method %d at %lld+%lld",
                      procs_[(std::size_t)pi].name, kOwnerName[r], kOwnerName[b], kOwnerName[a],
                      (int)l.call.method, (long long)l.call.from, (long long)l.call.len );
            p1First_ = buf;
        }
    }
}

// ---------------------------------------------------------------- run

Result Rig::run()
{
    twLiveTail::resetWaitCountersForTest();
    twLiveTail::setUnboundedWaitsForTest( true );
    twPluginSlotProcessor::setObserverForTest( &Rig::observeCb, this );

    // The context's starting shape.
    Shape s;
    s.heavyIn = spec_.ctx != kArriving;
    s.heavyFrozen = spec_.ctx == kFrozen;
    for( Proc &p : procs_ )
        p.slot->setLiveOwned( p.chan == cStay || p.lat || ( p.chan == cHeavy && s.heavyIn ) );
    auto p0 = build( s );
    p0->generation = ++gen_;
    if( !p0->finalize() ) { Result r; r.unreachedWhy = "p0"; return r; }
    // The starting root holds what is not live: kid, and heavy until it arrives.
    sim_.root.eps.push_back( { 1, (std::uint8_t)( ( 1u << cKid ) | ( s.heavyIn ? 0u : 1u << cHeavy ) ), 0 } );
    sim_.root.latest = 1;
    sim_.root.dF[cHeavy] = (long)s.heavyLag + (long)s.heavyAlign;
    sim_.root.dF[cLat]   = (long)s.latLag + (long)s.latAlign + 1000;
    ring_.reset( kCh, (std::uint32_t)kBlock, p0->requiredRingDepth() + 2 );
    pump_.reset( new LiveGraphPump( ring_, clock_ ) );
    pump_->setJoinStepForTest( true );
    shape_ = s;
    cur_   = p0;

    // The park's way in: the target's process() on the worker of the cell.
    if( spec_.ph == kInBlock || spec_.ph == kCancelled ) {
        parkRole_  = spec_.ctx == kDeparting ? twLiveRole::Tail : twLiveRole::Join;
        parkArmed_ = kParkEnabled;
        procs_[1].gen->hook = [this] {
            if( !parkArmed_ || parkFired_ || !first_ || second_ ) return;
            if( twLiveRoleScope::current() != parkRole_ ) return;
            parkFired_ = true;
            if( spec_.forceTimeout ) twLiveTail::forceWaitTimeoutForTest( 1 );
            park( parkRole_ );
        };
    }

    sim_.start( kStart );
    pump_->setPlan( p0 );
    while( sim_.played < kStart + 3 * rate_ && guard_ < 2000000 ) step();

    // The window: from the first event on.
    t0_ = sim_.played;
    {
        std::lock_guard<std::mutex> lk( sim_.m );
        sim_.recOn = true;
    }
    for( int k = 0; k < kCh; ++k ) {
        const Proc *p = nullptr;
        for( const Proc &q : procs_ ) if( q.chan == k && q.gen ) { p = &q; break; }
        resets0_[k] = p ? p->gen->resets() : 0;
    }
    pump_->resetStats();
    window_ = true;
    shapes_.push_back( shape_ );
    joinBlocksAtPost_ = pump_->joinWorkerBlocks();
    claims0_  = pump_->joinClaimsForTest();
    jobs0_    = pump_->joinJobs();
    handIns0_ = pump_->joinHandIns();
    firstEvent();
    if( spec_.ctx == kPump || spec_.ctx == kFrozen ) secondEvent();
    const std::int64_t end = t0_ + 7 * rate_;
    while( sim_.played < end && guard_ < 2000000 ) step();
    if( wake_.joinable() ) wake_.join();

    Result r = oracle();
    twPluginSlotProcessor::setObserverForTest( nullptr, nullptr );
    twLiveTail::setUnboundedWaitsForTest( false );
    twLiveTail::forceWaitTimeoutForTest( 0 );
    return r;
}

// ---------------------------------------------------------------- oracle P2-P4

Result Rig::oracle()
{
    Result r;
    r.reached = reached_ && unreachedWhy_.empty();
    if( !reached_ && unreachedWhy_.empty() ) {
        if( ( spec_.ph == kInBlock || spec_.ph == kCancelled ) && !parkFired_ )
            unreachedWhy_ = "the worker never rendered the target inside a block (no park)";
        else
            unreachedWhy_ = "the phase never came";
    }
    r.unreachedWhy = unreachedWhy_;
    r.p1 = p1_; r.untagged = untagged_; r.p1First = p1First_;
    r.lockBlocked = lockBlocked_;
    r.timeouts = twLiveTail::waitTimeoutsForTest() + twLiveTail::waitHangsForTest();
    r.forced = twLiveTail::forcedTimeoutsForTest();
    r.blockedWaits = twLiveTail::blockedWaitsForTest();
    r.observed = observed_;
    r.observerSilent = observed_ == 0;
    r.shadow         = pump_->ownerShadowDisagreements();
    r.transfers      = pump_->ownerTransfers();
    r.idDups         = pump_->ownerIdentityDuplicates();
    r.conflicts      = pump_->ownerPredicateConflicts();
    r.pumpBlock      = pumpBlock_.load();
    r.kidFirstRole   = kidFirstRole_.load();
    r.kidPumpChases  = kidPumpChases_.load();
    r.pumpBlockGone  = pumpBlockGone_.load();
    r.pumpLocks      = pumpLocks_.load();
    r.pumpBlockFirst = pumpBlockFirst_;
    r.pumpMissFrames = sim_.silentFrames;
    r.futurePulls = sim_.futurePulls;
    r.gatedPulls = sim_.gatedBlocks;
    r.armFades = sim_.root.armFades; r.seamFades = sim_.root.seamFades;
    r.hardFlips = sim_.root.hardFlips; r.finishesBeforeEvent = finishesBeforeEvent_;
    r.fullJobs = fullJobs_; r.fullHandIns = fullHandIns_; r.fullClaims = fullClaims_;
    r.fullMembers = fullMembers_;
    r.endJobs = pump_->joinJobs() - jobs0_; r.endHandIns = pump_->joinHandIns() - handIns0_;
    r.pumpFrozenMisses = pump_->frozenInputMisses();
    if( spec_.ctx == kFrozen && lastTail_ ) {
        // The tail's record, frame by frame on heavy's channel: its blocks
        // read the frozen input at p - lag, delayed by the alignment, so
        // the pages' end is heard from frozenEnd() + lag + alignDelay on;
        // every block whose read reaches past the end is one miss.
        const twLiveTail &T = *lastTail_;
        const offset_t lo = T.startPos(), hi = lo + (offset_t)T.written();
        const std::int64_t x = -(std::int64_t)kBase;
        r.tailSeen = T.written() > 0;
        r.tailFrozenMisses = T.frozenMisses();
        for( offset_t b = lo; b < hi; b += (offset_t)kBlock )
            if( (std::int64_t)b + x + (std::int64_t)kBlock > (std::int64_t)frozenEnd() )
                ++r.tailFrozenMissesWant;
        r.tailSilenceAt = (std::int64_t)frozenEnd() + (std::int64_t)kBase + (std::int64_t)kBase;
        std::vector<float> buf( (std::size_t)kCh * kBlock );
        for( offset_t b = lo; b < hi; b += (offset_t)kBlock ) {
            const length_t nn = (length_t)std::min<offset_t>( (offset_t)kBlock, hi - b );
            std::fill( buf.begin(), buf.end(), -1.0f );
            const length_t got = T.record().readAhead( b, nn, buf.data(), (std::size_t)kBlock, kCh,
                                                       lo, hi, false );
            for( length_t i = 0; i < nn; ++i ) {
                const float v = i < got ? buf[(std::size_t)cHeavy * kBlock + i] : -1.0f;
                const bool before = (std::int64_t)( b + i ) < r.tailSilenceAt;
                // The cap's last fadeFrames are faded: past the silence anyway.
                if( before && v >= kLevel - 1e-6f && v <= kLevel + kTagUnit * kTagMod ) ++r.tailAtLevel;
                else if( !before && std::fabs( v ) < 1e-6f ) ++r.tailSilent;
                else ++r.tailOther;
            }
        }
    }

    // Roles: who is the target of what (O9's attribution, P2's staying set).
    const bool tailCtx = spec_.ctx == kDeparting || spec_.ctx == kReleased || spec_.ctx == kTakenBack;
    const bool evOnTarget = spec_.ev != kArm && spec_.ev != kSeek && spec_.ev != kWrap &&
                            spec_.ev != kSeekBack;
    bool staying[kCh] = { true, true, true, false };
    r.role[cStay] = "staying";
    switch( spec_.ctx ) {
    case kPump: case kFull: case kFrozen:
        r.role[cHeavy] = evOnTarget ? "target" : "staying"; staying[cHeavy] = !evOnTarget; break;
    case kArriving: r.role[cHeavy] = "arriving"; staying[cHeavy] = false; break;
    case kRechased: r.role[cHeavy] = "rechased"; staying[cHeavy] = false; break;
    default: r.role[cHeavy] = "departing"; staying[cHeavy] = false; break;
    }
    r.role[cLat] = ( tailCtx && evOnTarget ) ? "target" : "staying";
    staying[cLat] = !( tailCtx && evOnTarget );
    r.role[cKid] = spec_.ev == kArm ? "arriving" : "-";

    const std::size_t n = sim_.rec[0].size();
    r.frames = (std::int64_t)n;
    // Triage aid: SWEEP_DUMP=<chan>:<from>:<to> prints the tap's frames.
    const char *dcell = getenv( "SWEEP_DUMPCELL" );
    if( const char *d = getenv( "SWEEP_DUMP" ); d && ( !dcell || spec_.id() == dcell ) ) {
        int dc = 0; long f0 = 0, f1 = 0;
        if( sscanf( d, "%d:%ld:%ld", &dc, &f0, &f1 ) == 3 && dc >= 0 && dc < kCh )
            for( long i = std::max( 0L, f0 ); i < f1 && i < (long)n; ++i )
                printf( "      dump c%d i=%ld pos=%lld x=%.7f pumpBlk=%d\n", dc, i,
                        (long long)sim_.pos[(std::size_t)i], sim_.rec[dc][(std::size_t)i],
                        (int)sim_.pumpBlk[(std::size_t)i] );
    }
    for( int c = 0; c < kCh; ++c ) {
        TrackAcc &a = r.acc[c];
        const std::vector<float> &v = sim_.rec[c];
        if( c == cKid && spec_.ev != kArm ) continue;
        const Proc *pp = nullptr;
        for( const Proc &q : procs_ ) if( q.chan == c && q.gen ) { pp = &q; break; }
        a.resets = pp ? pp->gen->resets() - resets0_[c] : 0;
        // The offsets (position - material) mod 500 this track may legally
        // play at: each published shape's lag + alignDelay (+ lat's 1000).
        std::vector<long> legal;
        for( const Shape &sh : shapes_ ) {
            long d = 0;
            if( c == cHeavy ) d = (long)sh.heavyLag + (long)sh.heavyAlign;
            if( c == cLat )   d = (long)sh.latLag + (long)sh.latAlign + 1000;
            legal.push_back( d % kTagMod );
        }
        // Material from before a jump by J decodes at a legal offset + J.
        std::vector<long> staleOff;
        for( long d : legal )
            for( std::int64_t J : jumpsBy_ )
                staleOff.push_back( (long)( ( ( d + J ) % kTagMod + kTagMod ) % kTagMod ) );
        long prevOff = -1; std::int64_t prevIdx = -1;
        int  run = 0;   // frames in a row at one decoded offset
        long stableOff = -1;   // the last offset held two frames or more
        bool gapSince = false, blendSince = false, oddSince = false;
        for( std::size_t i = 0; i < n; ++i ) {
            const float x = v[i];
            const bool pumpCls = sim_.pumpBlk[i] != 0 || ( i >= kBlock && sim_.pumpBlk[i - kBlock] != 0 );
            const bool atLevel = x >= kLevel - 1e-6f && x <= kLevel + kTagUnit * (kTagMod - 1) + 1e-6f;
            const bool absent  = std::fabs( x ) < 1e-3f;
            if( x > kLevel + kTagUnit * kTagMod + 1e-4f ) ++a.over;
            if( !absent ) {
                if( a.firstSound < 0 ) a.firstSound = (std::int64_t)i;
                a.lastSound = (std::int64_t)i;
            }
            if( i > 0 ) {
                const float st = std::fabs( x - v[i - 1] );
                if( st > 0.01f ) {
                    const bool pc = pumpCls || sim_.pumpBlk[i - 1] != 0;
                    if( pc ) ++a.pumpSteps; else ++a.steps;
                }
            }
            if( !atLevel ) {
                if( !absent ) ++a.fade;
                gapSince = true;
                continue;
            }
            const float kf = ( x - kLevel ) / kTagUnit;
            const long  k  = std::lround( kf );
            if( std::fabs( kf - (float)k ) > 0.05f ) { ++a.blend; blendSince = true; continue; }
            const long off = (long)( ( ( sim_.pos[i] - k ) % kTagMod + kTagMod ) % kTagMod );
            // A crossfade's mixed tag decodes to a different offset every
            // frame; material (stale or misplaced) holds one. Count a frame
            // foreign only inside a run of two or more at one offset.
            run = ( prevIdx == (std::int64_t)i - 1 && off == prevOff ) ? run + 1 : 1;
            if( std::find( legal.begin(), legal.end(), off ) == legal.end() && run >= 2 ) {
                const std::int64_t add = run == 2 ? 2 : 1;
                a.foreign += add;
                if( std::find( staleOff.begin(), staleOff.end(), off ) != staleOff.end() ) a.stale += add;
            }
            // A SEAM is judged between STABLE runs (two frames or more at one
            // offset): a fade's last frames pass the level test scaled, and a
            // single one decodes to a bogus offset. What lay between the two
            // runs (a gap, a blend, or nothing) names the seam.
            if( run == 2 ) {
                if( stableOff >= 0 && off != stableOff ) {
                    if( gapSince ) ++a.gapSeams;
                    else if( blendSince || oddSince ) ++a.xfadeSeams;
                    else ++a.jumps;
                }
                stableOff = off;
                gapSince = blendSince = oddSince = false;
            } else if( run == 1 && prevIdx >= 0 ) {
                oddSince = oddSince || ( prevIdx == (std::int64_t)i - 1 && off != prevOff &&
                                         prevOff != stableOff );
            }
            prevOff = off; prevIdx = (std::int64_t)i;
        }
        // Absent frames: a staying track's anywhere in the window; another's
        // between its first and last sound (before: waiting; after: ended).
        for( std::size_t i = 0; i < n; ++i ) {
            if( std::fabs( v[i] ) >= 1e-3f ) continue;
            const bool pumpCls = sim_.pumpBlk[i] != 0 || ( i >= kBlock && sim_.pumpBlk[i - kBlock] != 0 );
            if( !staying[c] ) {
                if( a.firstSound < 0 || (std::int64_t)i < a.firstSound ) { ++a.wait; continue; }
                if( (std::int64_t)i > a.lastSound ) continue;
            }
            if( pumpCls ) ++a.absentP; else ++a.absentW;
        }
        if( staying[c] ) {
            r.stayMiss += a.absentW;
            r.stayFade += a.fade;
            if( !seekLike_ ) r.stayResets += a.resets;
        }
        r.p3 += a.steps;
        r.p4 += a.jumps + a.over + a.foreign;
    }
    return r;
}

// ---------------------------------------------------------------- baseline

struct Pin { const char *cell; const char *sig; };
const Pin kBaseline[] = {
#include "live_sweep_baseline.inc"
    { nullptr, nullptr }
};

const char *pinned( const std::string &id )
{
    for( const Pin &p : kBaseline ) if( p.cell && id == p.cell ) return p.sig;
    return nullptr;
}

void show( const CellSpec &c, const Result &r )
{
    printf( "  %-34s %s\n", c.id().c_str(), r.sig().c_str() );
    if( !r.reached ) printf( "      unreached: %s\n", r.unreachedWhy.c_str() );
    if( r.p1 ) printf( "      P1 first: %s\n", r.p1First.c_str() );
    for( int k = 0; k < kCh; ++k ) {
        const TrackAcc &a = r.acc[k];
        if( !strcmp( r.role[k], "-" ) ) continue;
        printf( "      %-5s %-9s O9 miss=%lld pump=%lld wait=%lld fade=%lld | steps=%lld "
                "pumpSteps=%lld jumps=%lld over=%lld foreign=%lld(stale %lld) xfade=%lld gap=%lld "
                "blend=%lld resets=%d sound=[%lld,%lld]\n",
                kChanName[k], r.role[k], (long long)a.absentW, (long long)a.absentP,
                (long long)a.wait, (long long)a.fade, (long long)a.steps, (long long)a.pumpSteps,
                (long long)a.jumps, (long long)a.over, (long long)a.foreign, (long long)a.stale,
                (long long)a.xfadeSeams,
                (long long)a.gapSeams, (long long)a.blend, a.resets, (long long)a.firstSound,
                (long long)a.lastSound );
    }
    printf( "      observed=%lld blockedWaits=%llu forced=%llu ringSilent=%llu futurePulls=%llu gatedPulls=%llu "
            "root: armFades=%llu seamFades=%llu hardFlips=%llu finishesBeforeEvent=%d\n",
            (long long)r.observed, (unsigned long long)r.blockedWaits,
            (unsigned long long)r.forced, (unsigned long long)r.pumpMissFrames,
            (unsigned long long)r.futurePulls,
            (unsigned long long)r.gatedPulls, (unsigned long long)r.armFades,
            (unsigned long long)r.seamFades, (unsigned long long)r.hardFlips, r.finishesBeforeEvent );
    if( c.ctx == kFull )
        printf( "      full: at the arrival jobs=%llu handIns=%llu claims=%llu members=%d; end jobs=%llu "
                "handIns=%llu; kid first role=%d pumpChases=%d\n", (unsigned long long)r.fullJobs,
                (unsigned long long)r.fullHandIns, (unsigned long long)r.fullClaims, r.fullMembers,
                (unsigned long long)r.endJobs, (unsigned long long)r.endHandIns, r.kidFirstRole,
                r.kidPumpChases );
    if( c.ctx == kFrozen )
        printf( "      frozen: tail misses=%llu (want %llu) pump misses=%llu record atLevel=%lld "
                "silent=%lld other=%lld (silence from %lld)\n", (unsigned long long)r.tailFrozenMisses,
                (unsigned long long)r.tailFrozenMissesWant, (unsigned long long)r.pumpFrozenMisses,
                (long long)r.tailAtLevel, (long long)r.tailSilent, (long long)r.tailOther,
                (long long)r.tailSilenceAt );
    printf( "      owners: shadow=%llu transfers=%llu idDups=%llu conflicts=%llu | P5 pumpBlock=%d "
            "(gone %d) of %d pump locks%s%s\n",
            (unsigned long long)r.shadow, (unsigned long long)r.transfers,
            (unsigned long long)r.idDups, (unsigned long long)r.conflicts, r.pumpBlock,
            r.pumpBlockGone, r.pumpLocks, r.pumpBlock ? ": first " : "", r.pumpBlockFirst.c_str() );
}

}  // namespace

// Entry point from playback_test's main(): `--sweep <ctx>.<ev> | all [--print]`.
int runLiveSweep( int argc, char **argv )
{
    const std::string which = argc > 2 ? argv[2] : "all";
    bool print = false;
    for( int i = 3; i < argc; ++i ) if( !strcmp( argv[i], "--print" ) ) print = true;
    tw303aEnvironment env;
    int failures = 0, cells = 0, pass = 0, failing = 0, unreached = 0;
    std::vector<std::string> printed;
    std::uint64_t shadowAll = 0;
    std::vector<std::string> p5cells;
    for( int c = 0; c < kCtxN; ++c )
        for( int e = 0; e < kEvN; ++e ) {
            const std::string pair = std::string( kCtxName[c] ) + "." + kEvName[e];
            if( which != "all" && which != pair ) continue;
            for( const CellSpec &spec : cellsOf( (Ctx)c, (Ev)e ) ) {
                Rig rig( env, spec );
                const Result r = rig.run();
                ++cells;
                show( spec, r );
                const std::string sig = r.sig();
                if( !r.reached ) ++unreached;
                else if( sig.find( "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" ) == 0 ) ++pass;
                else ++failing;
                printed.push_back( "    { \"" + spec.id() + "\", \"" + sig + "\" }," );
                shadowAll += r.shadow;
                if( r.pumpBlock ) p5cells.push_back( spec.id() + " P5=" + std::to_string( r.pumpBlock ) );
                // QBX-499 (plan 61 M1): the owner table agrees with the jobs' membership
                // in every cell, and every plan's identities are unique.
                if( r.shadow != 0 || r.idDups != 0 ) {
                    printf( "FAIL %s: owner table shadow disagreements %llu, identity duplicates %llu\n",
                            spec.id().c_str(), (unsigned long long)r.shadow,
                            (unsigned long long)r.idDups );
                    ++failures;
                }
                // QBX-500 (plan 61 M2, O8 / inv. 40): the pump never takes a
                // slot mutex on a processor it does not own - held, not only
                // counted, in every cell.
                if( r.pumpBlock != 0 ) {
                    printf( "FAIL %s: P5 the pump blocked on %d slot lock(s) it does not own (%s)\n",
                            spec.id().c_str(), r.pumpBlock, r.pumpBlockFirst.c_str() );
                    ++failures;
                }
                // QBX-501 (plan 61 M3, P6; inv. 29): A SECOND ARRIVAL JOINS
                // THE RUNNING JOIN. Where a job runs at the arm (the
                // arriving and re-chased contexts, every phase - a cancelled
                // job's tracks are taken over), the arm's track is chased by
                // the join worker, never by the pump - held, not pinned.
                if( spec.ev == kArm && ( spec.ctx == kArriving || spec.ctx == kRechased ) &&
                    r.reached && ( r.kidPumpChases != 0 || r.kidFirstRole != (int)twLiveRole::Join ) ) {
                    printf( "FAIL %s: P6 the second arrival's first render was by role %d (2 = the "
                            "join worker), early chases by the pump %d\n", spec.id().c_str(),
                            r.kidFirstRole, r.kidPumpChases );
                    ++failures;
                }
                // QBX-541 (inv. 29): AN ARRIVAL WHEN THE JOB HOLDS
                // kMaxMembers STAYS ON THE PUMP (full()). The second event
                // met ONE job that had accepted 16 hand-ins (the anchor's
                // post and 15 more), all claimed, with fewer than 16 members
                // live (so the pump's member table had room: the job's own
                // limit refused); the arrival was chased by the pump, in no
                // new job and in no hand-in, and sounds from there to the
                // window's end - held, not pinned.
                if( spec.ctx == kFull && r.reached &&
                    ( r.fullJobs != 1 || r.fullHandIns != twLiveJob::kMaxMembers - 1 ||
                      r.fullClaims != twLiveJob::kMaxMembers || r.fullMembers < 1 ||
                      r.fullMembers >= (int)twLiveJob::kMaxMembers || r.endJobs != 1 ||
                      r.endHandIns != twLiveJob::kMaxMembers - 1 ||
                      r.kidFirstRole != (int)twLiveRole::Pump || r.kidPumpChases < 1 ||
                      r.acc[cKid].absentW != 0 || r.acc[cKid].lastSound + 1 != r.frames ) ) {
                    printf( "FAIL %s: full() - at the arrival jobs %llu hand-ins %llu claims %llu "
                            "live members %d; at the end jobs %llu hand-ins %llu; the arrival's "
                            "first render by role %d (1 = the pump), pump chases %d, sounding to "
                            "%lld of %lld, absent %lld\n", spec.id().c_str(), (unsigned long long)r.fullJobs,
                            (unsigned long long)r.fullHandIns, (unsigned long long)r.fullClaims,
                            r.fullMembers, (unsigned long long)r.endJobs,
                            (unsigned long long)r.endHandIns, r.kidFirstRole, r.kidPumpChases,
                            (long long)r.acc[cKid].lastSound + 1, (long long)r.frames,
                            (long long)r.acc[cKid].absentW );
                    ++failures;
                }
                // QBX-541 (inv. 22): A DEPARTING MEMBER WITH FROZEN INPUTS.
                // The tail reads them (the pump's try-lock lookup): its record
                // holds heavy's frozen material up to the pages' end and
                // silence from exactly there, each block that read past the
                // end counted once on the TAIL (frozenMisses()), none on the
                // pump; the RT hears heavy without a gap - held, not pinned.
                if( spec.ctx == kFrozen && r.reached &&
                    ( !r.tailSeen || r.tailFrozenMissesWant == 0 ||
                      r.tailFrozenMisses != r.tailFrozenMissesWant || r.pumpFrozenMisses != 0 ||
                      r.tailAtLevel == 0 || r.tailSilent == 0 || r.tailOther != 0 ||
                      r.acc[cHeavy].absentW != 0 || r.acc[cHeavy].absentP != 0 ) ) {
                    printf( "FAIL %s: frozen inputs - tail seen %d, misses %llu (want %llu), pump "
                            "misses %llu; record at level %lld, silent %lld, other %lld (silence "
                            "from %lld); heavy absent %lld + pump %lld\n", spec.id().c_str(),
                            (int)r.tailSeen, (unsigned long long)r.tailFrozenMisses,
                            (unsigned long long)r.tailFrozenMissesWant,
                            (unsigned long long)r.pumpFrozenMisses, (long long)r.tailAtLevel,
                            (long long)r.tailSilent, (long long)r.tailOther,
                            (long long)r.tailSilenceAt, (long long)r.acc[cHeavy].absentW,
                            (long long)r.acc[cHeavy].absentP );
                    ++failures;
                }
                // QBX-538 (inv. 34 (e)): A SEEK BACK BY LESS THAN THE LEAD
                // PLUS A BLOCK IS A SEEK. The seek run is adopted at the jump,
                // so the RT never meets the future (the queued run of the
                // timeline it left, silent until the clock reaches it) - held
                // beside the pin, whose P2 counts that gap in these cells.
                if( spec.ev == kSeekBack && r.reached && r.futurePulls != 0 ) {
                    printf( "FAIL %s: the seek back was not repositioned - the RT met the "
                            "queued future in %llu pull(s), %llu frame(s) silent\n",
                            spec.id().c_str(), (unsigned long long)r.futurePulls,
                            (unsigned long long)r.pumpMissFrames );
                    ++failures;
                }
                if( r.observerSilent ) {
                    printf( "FAIL %s: the observer saw no call (the oracle would be vacuous)\n",
                            spec.id().c_str() );
                    ++failures;
                }
                if( !r.reached ) {
                    printf( "FAIL %s: unreached (%s)\n", spec.id().c_str(), r.unreachedWhy.c_str() );
                    ++failures;
                    continue;
                }
                if( spec.forceTimeout ? r.forced != 1 : r.forced != 0 ) {
                    printf( "FAIL %s: forced timeouts %llu\n", spec.id().c_str(),
                            (unsigned long long)r.forced );
                    ++failures;
                }
                if( r.timeouts != 0 ) {
                    printf( "FAIL %s: a wait took its timeout path (%llu)\n", spec.id().c_str(),
                            (unsigned long long)r.timeouts );
                    ++failures;
                }
                const char *pin = pinned( spec.id() );
                if( !pin ) {
                    printf( "FAIL %s: not pinned in live_sweep_baseline.inc (measured \"%s\")\n",
                            spec.id().c_str(), sig.c_str() );
                    ++failures;
                } else if( sig != pin ) {
                    printf( "FAIL %s: measured \"%s\", pinned \"%s\"\n", spec.id().c_str(),
                            sig.c_str(), pin );
                    ++failures;
                } else {
                    printf( "ok   %s matches its pinned baseline\n", spec.id().c_str() );
                }
            }
        }
    if( cells == 0 ) {
        printf( "FAIL sweep: no cell named \"%s\"\n", which.c_str() );
        return 1;
    }
    printf( "\nsweep %s: %d cells, %d pass, %d failing (pinned), %d unreached\n", which.c_str(),
            cells, pass, failing, unreached );
    printf( "owner table (QBX-499): %llu shadow disagreement(s); P5 pump-blocking in %zu cell(s)%s\n",
            (unsigned long long)shadowAll, p5cells.size(), p5cells.empty() ? "" : ":" );
    for( const std::string &l : p5cells ) printf( "    %s\n", l.c_str() );
    if( print )
        for( const std::string &l : printed ) printf( "%s\n", l.c_str() );
    printf( "%s: %d failure(s)\n", failures ? "FAILED" : "PASSED", failures );
    return failures ? 1 : 0;
}
