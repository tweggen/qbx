#include "app/shell/smidirecorder.h"

#include <QTime>

#include <algorithm>
#include <map>

#include <QPair>
#include <QSet>

#include <QTimer>
#include <QUndoStack>

#include "app/actions/sactionhistory.h"
#include "app/model/seditgroups.h"
#include "app/model/slink.h"
#include "app/model/sobjectpath.h"
#include "app/model/splacements.h"
#include "app/model/sproject.h"
#include "app/model/sprojectprops.h"
#include "app/objects/midi/smidirecordactions.h"
#include "app/objects/midi/smidisequence.h"
#include "app/objects/recplan/srecordplanner.h"
#include "app/objects/track/strack.h"
#include "app/objects/track/srecordmode.h"
#include "app/servicesui/soptions.h"
#include "app/shell/sapplication.h"
#include "app/shell/smidiinputhub.h"
#include "app/shell/srecordrange.h"
#include "app/shell/srecordroots.h"
#include "app/shell/ssettings.h"

#include "tw/core/twlog.h"
#include "tw/devices/midi_out_scheduler.h"
#include "tw/events/twtempomap.h"
#include "tw/graph/tw303aenv.h"

namespace {

// Depth-first, root-relative paths - the same walk SAudioRecorder does, with
// the opposite half of the filter. The ORDER is the contract between the
// capture and the placement, so both sides read this one list.
void collectArmedMidi( SObject *container, const QList<int> &path,
                       std::vector<std::pair<STrack *, QList<int> > > &out )
{
    if( !container ) return;
    for( int i = 0; i < container->childCount(); ++i ) {
        SLink *lk = container->childAt( i );
        if( !lk ) continue;
        SObject *child = &lk->getSObject();
        if( !child->isLane() ) continue;
        QList<int> p = path;
        p.append( i );
        if( STrack *t = dynamic_cast<STrack *>( child ) ) {
            if( t->isArmedForRecording() && t->hasMidiTrackInput() )
                out.push_back( { t, p } );
        }
        collectArmedMidi( child, p, out );
    }
}

}  // namespace

SMidiRecorder::SMidiRecorder( SApplication *app, QObject *parent )
    : QObject( parent ), app_( app )
{
    timer_ = new QTimer( this );
    timer_->setInterval( kTickMs );
    // PRECISE, like the MIDI-out pump's: Qt may coalesce a coarse timer by 5 %
    // of its interval, and on Windows a coarse timer rounds to the system
    // tick. What is at stake here is not a due time but ring HEADROOM, and the
    // headroom is 1024 messages either way - but the two timers are siblings
    // and a difference between them would be a difference nobody chose.
    timer_->setTimerType( Qt::PreciseTimer );
    connect( timer_, &QTimer::timeout, this, &SMidiRecorder::poll );
}

SMidiRecorder::~SMidiRecorder()
{
    if( active_ || pending_ ) stop();
}

double SMidiRecorder::projectRate_() const
{
    const int r = ( app_ && app_->get303aEnvironment() )
                      ? app_->get303aEnvironment()->getSRate() : 48000;
    return r > 0 ? (double) r : 48000.0;
}

bool SMidiRecorder::punchRegion_( offset_t &in, offset_t &out ) const
{
    // ONE RANGE, and the Cycle and Punch flags decide what it means (QBX-174)
    // -- through srecrange::resolve(), the function `SAudioRecorder` asks,
    // because one press drives both recorders and they may not disagree about
    // what the markers mean.
    const srecrange::Answer r =
        srecrange::resolve( app_ ? app_->getCurrentProject() : nullptr );
    if( r.reading != srecrange::Reading::Punch ) return false;
    in  = r.in;
    out = r.out;
    return true;
}

bool SMidiRecorder::cycleRegion_( offset_t &in, offset_t &out ) const
{
    const srecrange::Answer r =
        srecrange::resolve( app_ ? app_->getCurrentProject() : nullptr );
    if( r.reading != srecrange::Reading::Loop ) return false;
    in  = r.in;
    out = r.out;
    return true;
}

// ------------------------------------------------------------------ start --

bool SMidiRecorder::collectArmed_()
{
    armed_.clear();
    ports_.clear();
    SProject *project = app_ ? app_->getCurrentProject() : nullptr;
    if( !project ) return false;
    skips_.clear();
    // EVERY ROOT, the master first and then the arrangements by name
    // (proposal 58, QBX-247): `arm-track` arms a track in whatever root its
    // path names, so the collection has to look in every one of them, and in
    // an order that does not depend on a QHash.
    for( const srecroots::Root &r : srecroots::all( project ) ) {
        std::vector<std::pair<STrack *, QList<int> > > found;
        collectArmedMidi( r.obj, QList<int>(), found );
        // AN ARRANGEMENT NO PLACEMENT REACHES CAN NEVER BE HEARD (answer 10), so
        // every note played into it would be dropped: the lane is left out WITH A
        // REASON rather than recording nothing in silence.
        if( !found.empty() && !r.name.isEmpty()
            && !splayhead::reachable( project, r.name ) ) {
            const QString why = srecroots::notPlacedReason( r.name );
            TW_LOGW( "shell", "[MREC] %u armed track(s) skipped: %s",
                     (unsigned) found.size(), why.toStdString().c_str() );
            skips_.append( why );
            continue;
        }
        for( const auto &pr : found ) {
            Armed a;
            a.track   = pr.first;
            a.path    = pr.second;
            a.root    = r.name;
            a.rootObj = r.obj;
            a.channel = pr.first->trackInputMidiChannel();
            a.portIndex = portIndexFor_( pr.first->trackInputMidiPort() );
            if( a.portIndex < 0 ) {
                TW_LOGW( "shell", "[MREC] no MIDI input port '%s' for an armed track",
                         pr.first->trackInputMidiPort().toStdString().c_str() );
                continue;
            }
            armed_.push_back( a );
        }
    }
    return !armed_.empty();
}

int SMidiRecorder::portIndexFor_( const QString &portName )
{
    for( std::size_t i = 0; i < ports_.size(); ++i )
        if( ports_[i].name == portName ) return (int) i;
    SMidiInputHub *hub = app_ ? app_->midiInputHub() : nullptr;
    if( !hub ) return -1;
    audio::MidiInFanout::Sink *sink = hub->recorderSink( portName );
    if( !sink ) return -1;
    PortIn p;
    p.name = portName;
    p.sink = sink;
    p.offsetProj = (qint64) ( SSettings::instance().midiInputOffsetMs( portName )
                                  * projectRate_() / 1000.0 + 0.5 );
    ports_.push_back( p );
    return (int) ports_.size() - 1;
}

void SMidiRecorder::beginPreCapture()
{
    if( active_ || preCapture_ ) return;
    if( !app_ || !app_->getCurrentProject() ) return;
    // The armed set is collected HERE so the sinks exist while the click runs.
    // `start()` collects it again - arming can change during a count-in - and
    // the buffer is carried across that by port NAME.
    if( !collectArmed_() ) return;

    // DRAINED ONCE, and discarded: this is the instant the button went down,
    // so whatever is in the ring is genuinely from before the gesture. Same
    // reasoning the drain in `start()` used to carry for every take, and the
    // same comment applies - popping is the consumer side and always safe,
    // while `MidiInRing::clear()` is not.
    for( PortIn &p : ports_ ) {
        audio::MidiInMessage m;
        int dropped = 0;
        while( p.sink && p.sink->pop( m ) ) ++dropped;
        p.msgs.clear();
        if( dropped )
            TW_LOGD( "shell", "[MREC] pre-capture dropped %d message(s) from "
                              "before the button on '%s'",
                     dropped, p.name.toStdString().c_str() );
    }

    preCapture_ = true;
    timer_->start();
    TW_LOGI( "shell", "[MREC] pre-capture on %u port(s): a preamble is in "
                      "front of the take",
             (unsigned) ports_.size() );
}

void SMidiRecorder::cancelPreCapture()
{
    if( !preCapture_ ) return;
    preCapture_ = false;
    if( !active_ ) timer_->stop();
    armed_.clear();
    ports_.clear();
    TW_LOGI( "shell", "[MREC] pre-capture cancelled with the preamble" );
}

bool SMidiRecorder::start()
{
    if( active_ ) return true;
    error_.clear();

    // THE PRE-CAPTURE HARVEST COMES FIRST, because `collectArmed_()` below
    // CLEARS `ports_` and the buffer lives in it (QBX-213). One last drain
    // picks up the final tick's worth, and the messages are then carried over
    // by port NAME - an index would not survive a re-collect.
    std::vector<PreMsgs> harvested;
    const bool wasPreCapturing = preCapture_;
    if( wasPreCapturing ) {
        drainRings_();
        for( PortIn &p : ports_ )
            if( !p.msgs.empty() ) {
                for( Msg &m : p.msgs ) m.pre = true;
                harvested.push_back( PreMsgs{ p.name, std::move( p.msgs ) } );
            }
        preCapture_ = false;
    }

    lastPassCount_ = lastPlacements_ = lastNotes_ = lastEvents_ = 0;
    lastTracks_ = 0;
    captured_ = clamped_ = preMsgs_ = uncaught_ = 0;

    SProject *project = app_ ? app_->getCurrentProject() : nullptr;
    if( !project ) {
        error_ = QStringLiteral( "no project" );
        if( wasPreCapturing ) timer_->stop();
        return false;
    }
    if( !collectArmed_() ) {
        error_ = skips_.isEmpty() ? QStringLiteral( "no armed MIDI tracks" )
                                  : skips_.first();
        if( wasPreCapturing ) timer_->stop();
        return false;
    }

    recordStart_ = app_->getGlobalLocatorPos();
    cycle_       = cycleRegion_( cycleIn_, cycleOut_ );
    punch_       = punchRegion_( punchIn_, punchOut_ );
    stopping_    = false;

    // WHAT THE PREAMBLE COLLECTED IS THE TAKE'S, and is put back on the ports
    // it came from (QBX-213). This is the retrospective-capture buffer
    // `SMidiInputHub::recorderSink()` was already keeping the ring alive for -
    // "a recorder that acquired and released per pass would lose whatever
    // arrived between passes" - and which this very function used to throw
    // away, three lines further down, for the reason below.
    if( wasPreCapturing ) {
        for( PortIn &p : ports_ )
            for( PreMsgs &h : harvested )
                if( h.port == p.name ) {
                    p.msgs = std::move( h.msgs );
                    preMsgs_ += (int) p.msgs.size();
                    captured_ += (int) p.msgs.size();
                    break;
                }
        if( preMsgs_ )
            TW_LOGI( "shell", "[MREC] %d message(s) came from the preamble",
                     preMsgs_ );
    } else {
        // NO PREAMBLE: the button and the take are the same instant, so the
        // rings are DRAINED, never cleared - `MidiInRing::clear()` is only
        // safe while the producer is known to be idle, and a performer's
        // finger is not. Popping is the consumer side and is always safe.
        // Whatever was in there belongs to before the button was pressed.
        //
        // THIS IS STILL THE RULE, and a case gates it: a key pressed before
        // the record button must not appear inside the take. QBX-213 did not
        // widen that - it noticed that with a count-in the button is N bars
        // EARLIER than this line, so the click's notes are not "before the
        // button" at all, and `beginPreCapture()` is where the drain belongs
        // for those takes.
        for( PortIn &p : ports_ ) {
            audio::MidiInMessage m;
            int dropped = 0;
            while( p.sink && p.sink->pop( m ) ) ++dropped;
            p.msgs.clear();
            if( dropped )
                TW_LOGD( "shell", "[MREC] dropped %d stale message(s) on '%s'",
                         dropped, p.name.toStdString().c_str() );
        }
    }

    // Read ONCE: a settings change mid-take must not make the commit
    // inconsistent with what was captured.
    //
    // THE PROJECT IS THE AUTHORITY, not `SOpt::MidiRecordMode` (plan 53 P3).
    // This read the INI directly, in proposal 21 L4's own three-value
    // vocabulary, which made the MIDI half of a press able to disagree with
    // the audio half about the mode of the same gesture and left
    // `takes-split` unreachable for MIDI. `srecmode` is the one resolver now,
    // the same one `SAudioRecorder` asks; the INI key still seeds a brand-new
    // project (`srecmodeseed.cpp`), which is how a user's preference reaches a
    // project at all.
    mode_ = srecmode::projectMode( app_->getCurrentProject() );
    quantize_ = SSettings::instance().value(
        SOpt::MidiRecordQuantize,
        SOpt::def( SOpt::MidiRecordQuantize ) ).toString();
    // THE CATCH RANGE (QBX-213), in frames, read once with its neighbours and
    // for the same reason: a change made mid-take must not leave the commit
    // disagreeing with the capture. Clamped to 0..1000 ms here rather than
    // trusted, because it comes out of the INI.
    {
        int ms = SSettings::instance().value(
            SOpt::MidiRecordCatchRangeMs,
            SOpt::def( SOpt::MidiRecordCatchRangeMs ) ).toInt();
        if( ms < 0 )    ms = 0;
        if( ms > 1000 ) ms = 1000;
        catchFrames_ = (qint64) ( (double) ms * projectRate_() / 1000.0 + 0.5 );
    }

    lastPos_  = (qint64) recordStart_;
    playIter_ = 0;
    clock_.beginRun( (qint64) recordStart_, app_->locatorPublishSeq() );
    takeHeard_ = -1;          // read with the first anchor (proposal 60 M11)
    takeBackingDelay_ = 0;

    active_ = true;
    timer_->start();
    TW_LOGI( "shell", "[MREC] started at %lld: %u track(s) on %u port(s), "
                      "mode=%s quantize=%s%s%s",
             (long long) recordStart_, (unsigned) armed_.size(),
             (unsigned) ports_.size(),
             mode_.toStdString().c_str(),
             quantize_.toStdString().c_str(), cycle_ ? " [cycle]" : "",
             // ...and the punch, as the audio recorder's start line says it
             // (QBX-174): a case reads each half's reading of the range here.
             punch_ ? " [punch]" : "" );
    return true;
}

// ------------------------------------------------------------------- tick --

void SMidiRecorder::drainRings_()
{
    for( PortIn &p : ports_ ) {
        if( !p.sink ) continue;
        audio::MidiInMessage m;
        while( p.sink->pop( m ) ) {
            if( m.size == 0 ) continue;
            Msg out;
            out.hostNs = m.hostTimeNs;
            out.size   = m.size;
            for( int i = 0; i < (int) m.size && i < 16; ++i )
                out.bytes[i] = m.bytes[i];
            p.msgs.push_back( out );
            ++captured_;
        }
    }
}

void SMidiRecorder::poll()
{
    if( !active_ ) {
        // THE PREAMBLE'S TICK (QBX-213). Take the messages off the rings and
        // nothing else: there is no run on the clock yet, no playhead to
        // offer it and no pass to belong to. Draining here rather than only
        // at `start()` is what keeps a long count-in from overflowing a
        // 1024-slot ring - the same headroom argument the tick already makes
        // for a take.
        if( preCapture_ ) drainRings_();
        return;
    }
    SApplication &app = *app_;
    tw303aEnvironment *env = app.get303aEnvironment();
    const qint64 rate = env ? (qint64) env->getSRate() : 0;
    if( rate <= 0 ) return;

    const qint64 now = audio::MidiOutScheduler::hostNowNs();
    const qint64 pos = (qint64) app.getGlobalLocatorPos();

    // Wrap counting, so every frame this class computes is UNWRAPPED and
    // monotone - which is what makes the loop-pass arithmetic at the commit a
    // division rather than a search. Identical in shape to SMidiOutPump's.
    const qint64 cycleLen = cycle_ ? (qint64) ( cycleOut_ - cycleIn_ ) : 0;
    if( pos < lastPos_ && cycle_ && pos >= (qint64) cycleIn_
        && pos < (qint64) cycleOut_ && lastPos_ <= (qint64) cycleOut_ + cycleLen )
        ++playIter_;
    lastPos_ = pos;

    // THE HEARD LATENCY (proposal 60 M11, shell inv. 25): out + D, through
    // the one heard conversion, READ WITH THE TAKE'S FIRST ANCHOR and held
    // for the take (see takeHeard_), as the audio recorder reads its
    // placement terms (inv. 22). Before the first anchor it is read afresh
    // on every tick, because the anchor may be taken on any of them.
    const bool hadAnchor = clock_.hasAnchor();
    qint64 heard = takeHeard_;
    qint64 backingDelay = takeBackingDelay_;
    if( !hadAnchor ) {
        // heardLatencyFrames()'s own gate: 0 unless the transport runs.
        const SApplication::HeardLatency h =
            app.isPlaying() ? app.heardLatency() : SApplication::HeardLatency();
        heard        = (qint64) h.total();
        backingDelay = (qint64) h.backingDelay;
    }
    if( clock_.observe( now, pos, app.locatorPublishSeq(), rate,
                        (qint64) app.outputBufferFramesProject(),
                        heard,
                        (qint64) playIter_ * cycleLen )
        && !hadAnchor ) {
        takeHeard_        = heard;
        takeBackingDelay_ = backingDelay;
    }

    // The rings are drained WHATEVER the clock says. A message that arrived
    // before the first publication is exactly the retrospective case (design
    // D6): its host time is kept and mapped at the stop, backwards through
    // whatever anchor exists by then.
    drainRings_();

    stopFrame_ = (offset_t) std::max<qint64>(
        (qint64) recordStart_, pos + (qint64) playIter_ * cycleLen );

    // PUNCH-OUT, LAST, and on this class's own tick: the take ends by itself
    // once the playhead passes the out point, exactly as
    // SAudioRecorder::poll() ends its own. It has to happen HERE rather than
    // at the `record-stop`, because the audio half's punch-out stops the
    // TRANSPORT and this recorder's clock is only valid while the RT is
    // publishing -- see the note on punchRegion_ for what the take looked like
    // before: nothing placed at all.
    //
    // IT ENDS THE CAPTURE AND NOTHING ELSE (QBX-190). The commit belongs to
    // the PRESS: a mixed press's audio half is still capturing here (it ends
    // one input latency later, when its MATERIAL passes the out point), and a
    // commit on this tick was a second undo step. SApplication commits every
    // half in one scope once none is capturing - at once, when this recorder
    // was the press's only half.
    if( punch_ && !stopping_ && pos >= (qint64) punchOut_ ) {
        TW_LOGI( "shell", "[MREC] punch-out at %lld", (long long) punchOut_ );
        endCapture_();
        app_->recorderPunchedOut();
    }
}

// -------------------------------------------------------------------- stop --

void SMidiRecorder::stop()
{
    // A STOP THAT ARRIVES WHILE ONLY THE PREAMBLE'S BUFFER IS FILLING ends
    // that too (QBX-213). Nothing was recorded, so nothing is kept - the same
    // answer `cancelRecordPreamble()` gives, given here as well so that
    // "safe to call when not recording" does not quietly mean "and leaves the
    // pre-capture running". No caller takes this route today, because
    // `SApplication::stopRecording()` cancels the preamble before it reaches
    // either recorder; the invariant should not depend on that staying true.
    if( !active_ && !pending_ ) { cancelPreCapture(); return; }
    if( stopping_ ) return;
    // Phase 1, unless the punch-out already ran it (QBX-190); then phase 2.
    if( active_ ) endCapture_();
    stopping_ = true;
    pending_ = false;
    commit_();

    TW_LOGI( "shell", "[MREC] stopped: %s", describe().toStdString().c_str() );
    armed_.clear();
    for( PortIn &p : ports_ ) p.msgs.clear();
    stopping_ = false;
}

void SMidiRecorder::endCapture_()
{
    if( !active_ ) return;
    stopping_ = true;           // pollFinal_ re-enters poll(), which punches out
    active_ = false;
    timer_->stop();

    // One last drain and one last look at the clock, BEFORE the transport is
    // stopped by whoever owns it: the anchor is only valid while the RT is
    // publishing, and every host time captured this run is mapped through it.
    pollFinal_();
    stopping_ = false;
    pending_ = true;
}

void SMidiRecorder::pollFinal_()
{
    active_ = true;      // poll() is guarded on it; this IS the last tick
    poll();
    active_ = false;
}

namespace {

/// An open note-on waiting for its release.
struct OpenNote {
    int    key = 0;
    int    channel = 0;
    qint64 startFrame = 0;
    double velocity = 100.0;
    /// Was the note-on captured during the PREAMBLE (QBX-213)? Only such a
    /// note is measured against the catch range.
    bool   pre = false;
};

}  // namespace

void SMidiRecorder::commit_()
{
    SProject *project = app_ ? app_->getCurrentProject() : nullptr;
    if( !project ) return;
    const qint64 rate = (qint64) projectRate_();
    const twTempoMap &map = project->tempoMap();

    const qint64 loopLen = cycle_ ? (qint64) ( cycleOut_ - cycleIn_ ) : 0;
    const qint64 stopAbs = (qint64) stopFrame_;

    // armed index -> pass -> the events of that pass, in the PASS WINDOW's
    // ticks. Both keys are ordered, so the commit below walks tracks in the
    // collection order and passes in time order without sorting anything.
    std::map<std::size_t, std::map<qint64, std::vector<SEvent> > > byTrackPass;

    // The pass a wrap-counted project frame belongs to, and where that pass
    // starts. ARITHMETIC, never wrap detection (design D7's rule, restated for
    // events): the mapping is linear in host time, so the pass is a division.
    auto passOf = [&]( qint64 f ) -> qint64 {
        if( !cycle_ || loopLen <= 0 ) return 0;
        if( f < (qint64) cycleIn_ ) return 0;
        return ( f - (qint64) cycleIn_ ) / loopLen;
    };
    // UNDER A PUNCH THE WINDOW IS THE MARKERS, exactly (plan 53 P3). Not
    // `stopAbs`: the take ends at the out point however late this tick is, and
    // the in point is where it began if the locator was before it. That is
    // what `record_punch` already pins for audio, and the two halves of one
    // press must agree on the window or the band's take and the keyboard's
    // take are over different bars.
    const qint64 punchA = punch_
        ? std::max<qint64>( (qint64) recordStart_, (qint64) punchIn_ )
        : 0;
    auto passStart = [&]( qint64 pass ) -> qint64 {
        if( cycle_ && loopLen > 0 ) return (qint64) cycleIn_ + pass * loopLen;
        return punch_ ? punchA : (qint64) recordStart_;
    };
    auto passEnd = [&]( qint64 pass ) -> qint64 {
        if( cycle_ && loopLen > 0 ) return passStart( pass ) + loopLen;
        if( punch_ ) return (qint64) punchOut_;
        return std::max( stopAbs, (qint64) recordStart_ );
    };
    // WHERE THE PASS IS PLACED, which is NOT where it started. `passStart` is
    // wrap-counted and therefore unbounded (pass 2 of a 2 s cycle starts at
    // 192000); the timeline position every pass lands on is the LOOP START, so
    // that pass 2 stacks a take on pass 1's column instead of appearing three
    // loops further to the right. Same rule SAudioRecorder's segment planner
    // applies with its modulo - the split here is already at the boundaries,
    // so the modulo is a constant.
    auto passPlacement = [&]( qint64 ) -> qint64 {
        if( cycle_ && loopLen > 0 ) return (qint64) cycleIn_;
        return punch_ ? punchA : (qint64) recordStart_;
    };

    // ---- RECORDING INTO AN ARRANGEMENT (proposal 58, QBX-247) ------------
    //
    // Everything above this line is in the MASTER's frames, and a master
    // lane's events keep exactly that path. An arrangement lane's events go
    // one step further: through the PASSES of its root -- one per traversal
    // of the arrangement's region, whatever caused it (answers 2-5) -- which
    // `srecroots::passes` cuts with the walk the arrangement tab's cursor
    // takes. A note played while the arrangement was not heard belongs to no
    // pass and is DROPPED (answer 2), and counted.
    //
    // WHERE A PASS LANDS: a pass bounded by the loop of the window that holds
    // the root lands at the LOOP START and spans the loop, as a cycle pass
    // spans the cycle (plan 53 §3.1 step 5), so the passes become takes on
    // one column; any other pass lands where it was first heard -- the
    // punch-in rule (answer 9) -- and spans what it traversed.
    srecroots::MasterCycle cyc;
    cyc.on  = cycle_ && loopLen > 0;
    cyc.in  = (int64_t) cycleIn_;
    cyc.out = (int64_t) cycleOut_;
    const qint64 takeA = std::min<qint64>(
        punch_ ? punchA : (qint64) recordStart_, passStart( 0 ) );
    const qint64 takeB = std::max<qint64>( takeA, passEnd( passOf( stopAbs ) ) );
    QHash<QString, QList<srecroots::Pass> > rootPasses;
    QHash<QString, QList<srecroots::Landing> > rootLandings;
    dropped_ = 0;
    for( const Armed &a : armed_ ) {
        if( a.root.isEmpty() || rootPasses.contains( a.root ) ) continue;
        const QList<srecroots::Pass> ps =
            srecroots::passes( project, a.root, cyc, takeA, takeB );
        QList<srecroots::Landing> ls;
        for( const srecroots::Pass &p : ps )
            ls.append( srecroots::landingOf( project, a.root, cyc, p ) );
        rootPasses.insert( a.root, ps );
        rootLandings.insert( a.root, ls );
    }

    for( std::size_t ai = 0; ai < armed_.size(); ++ai ) {
        const Armed &a = armed_[ai];
        if( a.portIndex < 0 || a.portIndex >= (int) ports_.size() ) continue;
        const PortIn &port = ports_[(std::size_t) a.portIndex];
        const QList<srecroots::Pass> *arrPasses =
            a.root.isEmpty() ? nullptr : &rootPasses[ a.root ];
        const QList<srecroots::Landing> *arrLandings =
            a.root.isEmpty() ? nullptr : &rootLandings[ a.root ];
        // An arrangement event at unwrapped master frames [startF, endF):
        // its pass, and its position in that pass's window. False = dropped.
        auto toArrangement = [&]( qint64 startF, qint64 endF, qint64 &pass,
                                  offset_t &relStart, length_t &len ) -> bool {
            const int pi = srecroots::passIndexOf( *arrPasses, startF );
            if( pi < 0 ) { ++dropped_; return false; }
            const srecroots::Pass &p = (*arrPasses)[ pi ];
            if( endF > p.ub ) endF = p.ub;
            if( endF < startF ) endF = startF;
            const offset_t s = srecroots::arrangementFrame( project, a.root,
                                                            cyc, p, startF );
            offset_t e = s;
            if( endF > startF )
                e = p.unitRate
                    ? p.pos + (offset_t) ( endF - p.ua )
                    : std::max<offset_t>(
                          srecroots::arrangementFrame( project, a.root, cyc,
                                                       p, endF - 1 ) + 1, s );
            pass     = pi;
            relStart = s - (*arrLandings)[ pi ].at;
            len      = (length_t) ( e - s );
            return true;
        };

        std::vector<OpenNote> open;
        auto emit_ = [&]( qint64 startF, qint64 endF, int key, int ch,
                          double vel, double relVel, bool pre ) {
            qint64 pass = passOf( startF );
            qint64 ps   = passStart( pass );
            qint64 pe   = passEnd( pass );
            if( startF < ps ) {
                // THE CATCH RANGE, and only for a note the PREAMBLE captured
                // (QBX-213). A performer plays to the count-in click and
                // anticipates the downbeat; that note is the take's, and it is
                // clamped to the start while KEEPING ITS END - shortened,
                // never moved.
                //
                // TWO CONDITIONS, and the second is not a detail. A caught
                // note must have begun within the range AND must still be
                // SOUNDING when the take begins:
                //
                //   - outside the range it was a different note, played
                //     during the click rather than at the top of the take,
                //     and mashing it onto beat 1 is worse than dropping it;
                //   - a note that began AND ENDED during the click was never
                //     an anticipation of the downbeat at all. Admitting it
                //     would clamp both its ends to the same frame and store a
                //     note of ZERO LENGTH at the take's start, which is junk
                //     the performer never played. "Anticipated the downbeat"
                //     means the finger was still down when the downbeat came,
                //     and that is exactly `endF > ps`.
                //
                // A note captured INSIDE the take keeps the old, unbounded
                // clamp: that one is latency compensation, not anticipation,
                // and a punch-in's lead-in has always clamped to the in point.
                if( pre && ( ps - startF > catchFrames_ || endF <= ps ) ) {
                    ++uncaught_;
                    return;
                }
                startF = ps;
                ++clamped_;
            }
            if( startF >= pe ) return;
            if( endF > pe ) endF = pe;                       // held across a wrap
            if( endF < startF ) endF = startF;
            if( arrPasses ) {
                qint64 ap = 0; offset_t rel = 0; length_t ln = 0;
                if( !toArrangement( startF, endF, ap, rel, ln ) ) return;
                SEvent e;
                e.kind    = twEventKind::NoteOn;
                e.channel = ch;
                e.key     = key;
                e.value   = vel;
                e.value2  = relVel;
                e.t   = map.framesToTickLen( rel, (int) rate ).ticks().floorToInt();
                e.dur = map.framesToTickLen( ln, (int) rate ).ticks().floorToInt();
                byTrackPass[ai][ap].push_back( e );
                return;
            }
            SEvent e;
            e.kind    = twEventKind::NoteOn;
            e.channel = ch;
            e.key     = key;
            e.value   = vel;
            e.value2  = relVel;
            e.t   = map.framesToTickLen( startF - ps, (int) rate ).ticks().floorToInt();
            e.dur = map.framesToTickLen( endF - startF, (int) rate ).ticks().floorToInt();
            byTrackPass[ai][pass].push_back( e );
        };

        for( const Msg &m : port.msgs ) {
            if( m.size < 2 ) continue;
            const int status = m.bytes[0] & 0xF0;
            const int ch     = m.bytes[0] & 0x0F;
            if( m.bytes[0] >= 0xF0 ) continue;      // system / sysex: not P8b
            if( a.channel >= 0 && ch != a.channel ) continue;

            // THE MAPPING, design D6, verbatim: the project frame that was
            // being HEARD when this byte arrived, minus the port's own
            // correction (POSITIVE ms = EARLIER).
            const qint64 f = clock_.frameAtHostNs( m.hostNs, rate )
                             - port.offsetProj;

            if( status == 0x90 && m.size >= 3 && m.bytes[2] > 0 ) {
                open.push_back( { (int) m.bytes[1], ch, f,
                                  (double) m.bytes[2], m.pre } );
                continue;
            }
            if( status == 0x80 || ( status == 0x90 && m.size >= 3
                                    && m.bytes[2] == 0 ) ) {
                const int key = (int) m.bytes[1];
                // The LAST matching note-on: a re-attack of a held key before
                // its release is two notes, and the release ends the newer one.
                for( int i = (int) open.size() - 1; i >= 0; --i ) {
                    if( open[(std::size_t) i].key != key
                        || open[(std::size_t) i].channel != ch ) continue;
                    const OpenNote on = open[(std::size_t) i];
                    open.erase( open.begin() + i );
                    emit_( on.startFrame, f, key, ch, on.velocity,
                           m.size >= 3 ? (double) m.bytes[2] : 64.0, on.pre );
                    break;
                }
                continue;
            }

            // Everything else that is a channel-voice message is kept as it
            // was played: CC (sustain included), bend, program, pressure.
            SEvent e;
            e.channel = ch;
            switch( status ) {
            case 0xA0: e.kind = twEventKind::PolyPressure;
                       e.key = (int) m.bytes[1];
                       e.value = m.size >= 3 ? (double) m.bytes[2] : 0.0; break;
            case 0xB0: e.kind = twEventKind::ControlChange;
                       e.paramId = (quint32) m.bytes[1];
                       e.value = m.size >= 3 ? (double) m.bytes[2] : 0.0; break;
            case 0xC0: e.kind = twEventKind::ProgramChange;
                       e.value = (double) m.bytes[1]; break;
            case 0xD0: e.kind = twEventKind::ChannelPressure;
                       e.value = (double) m.bytes[1]; break;
            case 0xE0: e.kind = twEventKind::PitchBend;
                       e.value = m.size >= 3
                           ? (double) ( ( (int) m.bytes[2] << 7 )
                                        | (int) m.bytes[1] ) - 8192.0
                           : 0.0; break;
            default: continue;
            }
            // A CONTROLLER FROM THE PREAMBLE IS KEPT WHATEVER THE CATCH
            // RANGE SAYS, and that asymmetry with notes is deliberate
            // (QBX-213). A CC, a bend or a program change is the
            // instrument's STATE, not an event: a sustain pedal pressed
            // during the count-in and still down at the downbeat belongs to
            // the take, and dropping it would record the take with the pedal
            // up while the performer has their foot on it. So the clamp to 0
            // below stays unbounded. A NOTE is an event and is bounded,
            // because a note mashed onto beat 1 is audibly wrong.
            const qint64 pass = passOf( f );
            qint64 at = f - passStart( pass );
            if( at < 0 ) at = 0;
            if( f >= passEnd( pass ) ) continue;
            if( arrPasses ) {
                qint64 ap = 0; offset_t rel = 0; length_t ln = 0;
                const qint64 fa = passStart( pass ) + at;
                if( !toArrangement( fa, fa, ap, rel, ln ) ) continue;
                e.t = map.framesToTickLen( rel, (int) rate ).ticks().floorToInt();
                byTrackPass[ai][ap].push_back( e );
                continue;
            }
            e.t = map.framesToTickLen( at, (int) rate ).ticks().floorToInt();
            byTrackPass[ai][pass].push_back( e );
        }

        // A note still held at the stop is closed THERE. A recording with an
        // unterminated note is not a recording.
        for( const OpenNote &on : open )
            emit_( on.startFrame, std::max( stopAbs, on.startFrame ), on.key,
                   on.channel, on.velocity, 64.0, on.pre );
    }

    // ONE UNDO STEP for the whole PRESS, opened by SApplication rather than
    // here (plan 53 §5.4, QBX-165): the audio half and this one belong to the
    // same gesture, and a press that places nothing must leave the undo stack
    // untouched -- which an empty Qt macro does not.
    //
    // Loop record is still one place-midi-recording per pass, exactly as loop
    // AUDIO record is one place-recording per pass; they now share the step.
    int placements = 0, notes = 0, others = 0, passes = 0;
    // THE TAKE'S NAME CARRIES THE WALL-CLOCK MINUTE (plan 53 §8 P4, QBX-182),
    // taken ONCE for the whole press, exactly as the audio recorder does -- so
    // the two halves of a mixed press stamp the same minute. It is decision
    // D5's origin marker, which `cleanup-takes` (P6) reads to tell a recorded
    // take from one that came from the user's arrangement; an audio-only
    // marker would make every recorded MIDI take look like arrangement.
    const QString stamp =
        QTime::currentTime().toString( QStringLiteral( "HH:mm" ) );

    // A pass's window, as the verb will see it: WHERE it lands and its length
    // in TICKS, with the same frame conversion `place-midi-recording` applies
    // (THE tempo map, floored), so the span `columnExtentFor` is asked about
    // below is the span the planner then plans. A master lane's pass is the
    // master's pass; an arrangement lane's is its root's (proposal 58), which
    // lands in the ARRANGEMENT's frames.
    auto passAt = [&]( std::size_t ai, qint64 pass ) -> offset_t {
        if( armed_[ai].root.isEmpty() ) return (offset_t) passPlacement( pass );
        return rootLandings[ armed_[ai].root ][ (int) pass ].at;
    };
    auto passTicks = [&]( std::size_t ai, qint64 pass ) -> qint64 {
        qint64 frames = 0;
        if( armed_[ai].root.isEmpty() )
            frames = passEnd( pass ) - passStart( pass );
        else
            frames = (qint64) rootLandings[ armed_[ai].root ][ (int) pass ].len;
        return map.framesToTickLen( std::max<qint64>( frames, 1 ),
                                    (int) rate ).ticks().floorToInt();
    };
    auto spanOf = [&]( std::size_t ai, qint64 pass ) -> srecplan::Span {
        qint64 ticks = passTicks( ai, pass );
        if( ticks <= 0 ) ticks = map.barTicks();    // the verb's own default
        srecplan::Span sp;
        sp.a = passAt( ai, pass );
        sp.b = sp.a + (offset_t)
            map.ticksToFrames( TickLen( Fraction( ticks, 1 ) ), (int) rate )
               .floorToInt();
        return sp;
    };

    // ---- EDIT GROUPS: `C_g`, and the members this press did NOT arm -------
    //
    // The event half of SAudioRecorder::commitPlacement_()'s block of the same
    // name (plan 53 §3.4's un-armed-members bullet, D4 (a); QBX-191), and the
    // same rule: the recorder is the only party that sees every armed lane of
    // the pass, so the GROUP EXTENT is its to compute -- the union of the armed
    // members' own column extents `C`, from `srecplan::columnExtentFor` rather
    // than from a second copy of §3.1's rule living here.
    //
    // A GROUP IS A GROUP IN ONE ROOT (proposal 58): its id is looked up, and
    // its members enumerated, in the root that holds the armed lane.
    //
    // COMPUTED BEFORE ANYTHING IS SUBMITTED, because the first thing the plan
    // does is change the lanes it was computed from.
    //
    // ONLY PASSES THAT PLACE SOMETHING COUNT. A pass with no events is never
    // submitted for the armed lane (below), so it widens nothing and must not
    // restructure a member either.
    //
    // THE KIND FILTER COMES FROM THE PLANNER, not from here (plan 53 §3.4: "a
    // MIDI-armed member of an audio lane's group is a no-op for the audio
    // recorder, and the reverse"). A member is enumerated whatever it holds;
    // `columnsFor` classifies its audio clips as `OtherKind`, which the takes
    // planners leave alone, so an audio member gains nothing from an event
    // pass. `takes_group_record_unarmed_midi` asserts it.
    struct GroupPlan {
        srecplan::GroupExtent ext;
        QString               mode;     ///< the armed lanes' mode
        QString               root;     ///< the root the group lives in
        SObject              *rootObj = nullptr;
        /// the passes that placed, in order: where each lands and its ticks
        std::vector<std::pair<offset_t, qint64> > spans;
        QList<QList<int>>     unarmed;
    };
    QHash<QPair<QString, int>, GroupPlan> groups;
    for( std::size_t ai = 0; ai < armed_.size(); ++ai ) {
        auto it = byTrackPass.find( ai );
        if( it == byTrackPass.end() ) continue;
        SObject *root = armed_[ai].rootObj;
        SObject *lane = splacements::laneAt( root, armed_[ai].path );
        const int gid = lane ? lane->getEditGroup() : 0;
        if( gid == 0 ) continue;
        const QString mode =
            srecmode::resolveMode( root, armed_[ai].track, project );
        const srecplan::Mode m = srecplan::modeFromString( mode );
        // TAKES MODES ONLY (§3.4). `overdub` and `replace` never touch an
        // un-armed lane (G9) -- and for events they do not even go through the
        // planner -- so they contribute no bars and enumerate no members.
        if( m != srecplan::Mode::Takes && m != srecplan::Mode::TakesSplit )
            continue;
        GroupPlan &gp = groups[ qMakePair( armed_[ai].root, gid ) ];
        gp.root = armed_[ai].root;
        gp.rootObj = root;
        if( gp.mode.isEmpty() ) gp.mode = mode;
        else if( gp.mode != mode ) {
            // Same answer as the audio recorder, and logged for the same
            // reason: the members can only be given one mode.
            TW_LOGW( "shell", "[MIDI-REC] edit group %d has armed lanes in "
                              "modes '%s' and '%s'; its un-armed members "
                              "follow '%s'", gid,
                     gp.mode.toStdString().c_str(), mode.toStdString().c_str(),
                     gp.mode.toStdString().c_str() );
        }
        srecplan::Context ctx;
        ctx.mode = m;
        ctx.kind = SContentKind::Event;
        const srecplan::LaneSnapshot snap =
            srecplan::snapshot( lane, armed_[ai].path );
        for( const auto &pp : it->second ) {
            if( pp.second.empty() ) continue;
            const srecplan::GroupExtent c =
                srecplan::columnExtentFor( snap, spanOf( ai, pp.first ), ctx );
            if( c.present() ) gp.ext.unite( c.a, c.b );
            const std::pair<offset_t, qint64> sp(
                passAt( ai, pp.first ), passTicks( ai, pp.first ) );
            if( std::find( gp.spans.begin(), gp.spans.end(), sp )
                == gp.spans.end() )
                gp.spans.push_back( sp );
        }
    }
    for( auto it = groups.begin(); it != groups.end(); ++it ) {
        if( !it.value().ext.present() ) continue;
        std::sort( it.value().spans.begin(), it.value().spans.end() );
        QList<SObject *> members;
        seditgroups::membersOf( it.value().rootObj, it.key().second, members );
        for( SObject *m : members ) {
            const QList<int> mp = strackpath::pathOf( it.value().rootObj, m );
            if( mp.isEmpty() ) continue;
            bool isArmed = false;
            for( const Armed &a : armed_ )
                if( a.root == it.value().root && a.path == mp ) {
                    isArmed = true;
                    break;
                }
            if( isArmed ) continue;        // it submits for itself, below
            it.value().unarmed.append( mp );
        }
    }

    // As in the audio recorder: open the scope here as well, so a commit that
    // did not come through SApplication::stopRecording() is still one step
    // (QBX-165). Re-entrant, so the common path just nests.
    QSet<QString> seen;
    lastArrangements_.clear();
    app_->beginRecordCommit();
    for( std::size_t ai = 0; ai < armed_.size(); ++ai ) {
        auto it = byTrackPass.find( ai );
        if( it == byTrackPass.end() ) continue;
        SObject *root = armed_[ai].rootObj;
        for( auto &pp : it->second ) {
            const qint64 pass = pp.first;
            std::vector<SEvent> &ev = pp.second;
            if( ev.empty() ) continue;
            std::stable_sort( ev.begin(), ev.end() );
            const qint64 len = passTicks( ai, pass );
            for( const SEvent &e : ev )
                ( e.kind == twEventKind::NoteOn ? notes : others ) += 1;
            // PER ARMED LANE (plan 53 §5.3, P3), exactly as the audio
            // recorder does it: the lane's own mode, else its nearest ancestor
            // folder's, else the project's. `place-midi-recording` cannot
            // resolve one itself -- `objects/midi` may not depend on
            // `objects/track`, where the folder walk lives -- so the recorder
            // submits the verb with the answer already in it.
            const QString laneMode =
                srecmode::resolveMode( root, armed_[ai].track, project );
            // THE GROUP EXTENT GOVERNS THE ARMED LANES TOO (§3.4's "ONE rule
            // for EVERY member, armed or not"), as on the audio side.
            SObject *lane = splacements::laneAt( root, armed_[ai].path );
            const int gid = lane ? lane->getEditGroup() : 0;
            const QPair<QString, int> gk( armed_[ai].root, gid );
            const GroupPlan *gp = ( gid != 0 && groups.contains( gk ) )
                                      ? &groups[ gk ] : nullptr;
            const offset_t gStart = gp ? gp->ext.a : 0;
            const length_t gLen   = gp ? gp->ext.length() : 0;
            SAction *act = new SPlaceMidiRecordingAction(
                armed_[ai].path, passAt( ai, pass ), len, ev,
                laneMode, quantize_,
                QStringLiteral( "MIDI Recording" ), stamp, true, gStart,
                gLen );
            // THE ROOT THE LANE IS IN (QBX-249: it lives in pathRoot_, and the
            // verb, its inverse and the undo all read it from there).
            act->setPathRoot( armed_[ai].root );
            app_->submitAction( act );
            ++placements;
            if( !armed_[ai].root.isEmpty()
                && !lastArrangements_.contains( armed_[ai].root ) )
                lastArrangements_.append( armed_[ai].root );
            const QString key = armed_[ai].root + QLatin1Char( '#' )
                              + QString::number( pass );
            if( !seen.contains( key ) ) {
                seen.insert( key );
                ++passes;
            }
        }
    }
    // ---- THE UN-ARMED EDIT-GROUP MEMBERS (plan 53 §3.4, D4 (a)) ----------
    //
    // SAME PASS WINDOW, SAME GROUP EXTENT, `armed="0"`, NO EVENTS: the takes
    // planners turn that into the structure-only plan -- mode A gives the
    // member the same column `C_g` with no new take on it, mode B the same
    // EDGES -- and never call `placePass`, so the member's call needs no notes
    // (the audio side has to pass an armed lane's FILE for the same call; an
    // event pass has nothing to read). Inside the same commit scope, so the
    // whole press is one undo step. No stamp and no quantise: the member
    // gained no take, and `place-midi-recording` quantises nothing for it.
    int memberCalls = 0;
    for( auto it = groups.cbegin(); it != groups.cend(); ++it ) {
        const GroupPlan &gp = it.value();
        if( !gp.ext.present() || gp.unarmed.isEmpty() ) continue;
        SActionHistory *hist = app_->actionHistory();
        const int before = hist ? hist->rejectedCount() : 0;
        for( const QList<int> &mp : gp.unarmed )
            for( const auto &sp : gp.spans ) {
                SAction *act = new SPlaceMidiRecordingAction(
                    mp, sp.first, sp.second,
                    std::vector<SEvent>(), gp.mode, quantize_,
                    QStringLiteral( "MIDI Recording" ), QString(), false,
                    gp.ext.a, gp.ext.length() );
                act->setPathRoot( gp.root );
                app_->submitAction( act );
                ++memberCalls;
            }
        const int after = hist ? hist->rejectedCount() : before;
        if( after > before )
            TW_LOGW( "shell", "[MIDI-REC] %d un-armed edit-group member(s) of "
                              "group %d did not take the structure (mode '%s')",
                     after - before, it.key().second,
                     gp.mode.toStdString().c_str() );
    }

    app_->endRecordCommit();

    lastPlacements_ = placements;
    lastNotes_      = notes;
    lastEvents_     = others;
    lastPassCount_  = passes;
    lastTracks_     = (int) armed_.size();
    lastGroupMembers_ = memberCalls;

    // Arm state is deliberately untouched (item e, mirrors SAudioRecorder):
    // the armed track(s) stay armed once the take is placed, ready for the
    // next one. There is no growing-clip visual on the MIDI side to clear —
    // an event clip is placed only at the stop — so nothing else here needs
    // to change.
}

QString SMidiRecorder::describe() const
{
    return QStringLiteral( "rec=%1 start=%2 stop=%3 tracks=%4 ports=%5 mode=%6 "
                           "quantize=%7 msgs=%8 placements=%9 passes=%10 "
                           "notes=%11 events=%12 clamped=%13 anchored=%14 "
                           "pre=%15 uncaught=%16 catch=%17 members=%18 "
                           "dropped=%19 into=%20 skipped=%21" )
        .arg( active_ ? "on" : "off" )
        .arg( (qlonglong) recordStart_ )
        .arg( (qlonglong) stopFrame_ )
        .arg( active_ ? (int) armed_.size() : lastTracks_ )
        .arg( (int) ports_.size() )
        .arg( mode_ )
        .arg( quantize_ )
        .arg( captured_ )
        .arg( lastPlacements_ )
        .arg( lastPassCount_ )
        .arg( lastNotes_ )
        .arg( lastEvents_ )
        .arg( clamped_ )
        .arg( clock_.hasAnchor() ? 1 : 0 )
        // QBX-213: what the preamble contributed, what the catch range
        // refused, and the range itself in frames - so a case can assert the
        // mechanism and not just its result.
        .arg( preMsgs_ )
        .arg( uncaught_ )
        .arg( (qlonglong) catchFrames_ )
        // QBX-191, APPENDED (never inserted -- assert-* match substrings):
        // the un-armed edit-group member calls of the last commit.
        .arg( lastGroupMembers_ )
        // Proposal 58, APPENDED: notes and events dropped because the
        // arrangement was not heard when they were played (answer 2), the
        // arrangements the last commit placed a take into, and the reasons
        // armed lanes were left out at the collection (answer 10).
        .arg( dropped_ )
        .arg( lastArrangements_.join( QLatin1Char( ',' ) ) )
        .arg( skips_.join( QStringLiteral( "; " ) ) )
        // Proposal 60 M11, APPENDED: the heard latency the take is mapped
        // with (out + D, read with its first anchor; -1 before one) and D.
        + QStringLiteral( " heard=%1 backingDelay=%2" )
              .arg( (qlonglong) takeHeard_ )
              .arg( (qlonglong) takeBackingDelay_ );
}
