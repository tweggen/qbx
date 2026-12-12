#include "app/shell/saudiorecorder.h"

#include <algorithm>
#include <cstdlib>
#include <string>
#include <vector>

#include <QDateTime>
#include <QPair>
#include <QSet>
#include <functional>
#include <QHash>
#include <QTime>
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>
#include <QTimer>
#include <QUndoStack>

#include "app/actions/sactionhistory.h"
#include "app/model/slink.h"
#include "app/model/seditgroups.h"
#include "app/model/sobjectpath.h"
#include "app/model/splacements.h"
#include "app/model/sproject.h"
#include "app/model/srecordingfiles.h"
#include "app/model/sarrangements.h"
#include "app/model/sprojectprops.h"
#include "app/objects/cut/scut.h"
#include "app/objects/cut/splacerecordingaction.h"
#include "app/objects/recplan/srecordplanner.h"
#include "app/objects/track/srecordmode.h"
#include "app/objects/track/strack.h"
#include "app/objects/wave/srecordingcontent.h"
#include "app/shell/sapplication.h"
#include "app/shell/slivemonitor.h"
#include "app/shell/srecordrange.h"
#include "app/servicesui/soptions.h"
#include "app/shell/ssettings.h"
#include "app/shell/ssamplerwiring.h"
#include "app/objects/sampler/ssamplerprogram.h"
#include "app/objects/sampler/ssamplerrecordactions.h"

#include "tw/core/twlog.h"
#include "tw/devices/audio_backend.h"
#include "tw/graph/tw303aenv.h"
#include "tw/playback/twspeaker.h"
#include "tw/record/capture_bridge.h"

namespace {

// The UI tick. 10 Hz is design D7's "growth emits durationChanged at ~10 Hz",
// and it is also fast enough that the anchor is taken within a tenth of a
// second of the first publication.
constexpr int kTickMs = 100;

// Depth-first, root-relative paths. The ORDER is the contract between the
// capture (one WAV sink per armed track, in this order) and the placement
// (one place-recording per armed track, in this order), so both sides call
// this one function -- exactly as SMainWindow's old helper did.
void collectArmed( SObject *container, const QList<int> &path,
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
            // A MIDI-armed track belongs to SMidiRecorder (proposal 21 L4).
            // The split is by TRACK INPUT, not by two record buttons - and it
            // matters here in particular, because without it a MIDI-armed
            // track would get an audio WAV sink and a growing audio clip out
            // of an input device it never asked for.
            //
            // EXCEPT A TRACK WHOSE NASSAUDIGITAL INSTANCE HAS A RECORD INPUT
            // (proposal 56 Q6, the Q-1 answer): that track records AUDIO into
            // the instrument from the instance's own input, whatever the
            // track's own input is, and the MIDI recorder still takes its
            // MIDI half.
            if( t->isArmedForRecording() &&
                ( !t->hasMidiTrackInput() || ssamplerwiring::recordTargetOf( t, nullptr ) ) )
                out.push_back( { t, p } );
        }
        collectArmed( child, p, out );
    }
}

}  // namespace

SAudioRecorder::SAudioRecorder( SApplication *app, QObject *parent )
    : QObject( parent ), app_( app )
{
    timer_ = new QTimer( this );
    timer_->setInterval( kTickMs );
    connect( timer_, &QTimer::timeout, this, &SAudioRecorder::poll );
}

SAudioRecorder::~SAudioRecorder()
{
    if( active_ || pending_ ) stop();
}

double SAudioRecorder::projectRate_() const
{
    const int r = ( app_ && app_->get303aEnvironment() )
                      ? app_->get303aEnvironment()->getSRate() : 48000;
    return r > 0 ? (double) r : 48000.0;
}

// ---------------------------------------------------------------- regions --

// The project has ONE range, and what it means to a take is decided by the
// Cycle AND Punch flags (QBX-174): the LOOP with Cycle on, the PUNCH region
// with Cycle off and Punch on, nothing otherwise. srecrange::resolve() is the
// whole table, shared with SMidiRecorder -- one press drives both, and they
// may not disagree about the markers -- and with the transport's readout,
// which shows the same answer before the press.

bool SAudioRecorder::cycleRegion_( offset_t &in, offset_t &out ) const
{
    const srecrange::Answer r =
        srecrange::resolve( app_ ? app_->getCurrentProject() : nullptr );
    if( r.reading != srecrange::Reading::Loop ) return false;
    in  = r.in;
    out = r.out;
    return true;
}

bool SAudioRecorder::punchRegion_( offset_t &in, offset_t &out ) const
{
    const srecrange::Answer r =
        srecrange::resolve( app_ ? app_->getCurrentProject() : nullptr );
    if( r.reading != srecrange::Reading::Punch ) return false;
    in  = r.in;
    out = r.out;
    return true;
}

// ------------------------------------------------------------------ start --

bool SAudioRecorder::collectArmed_()
{
    armed_.clear();
    SProject *project = app_ ? app_->getCurrentProject() : nullptr;
    if( !project ) return false;
    skips_.clear();
    // EVERY ROOT, the master first and then the arrangements by name
    // (proposal 58, QBX-247), exactly as SMidiRecorder::collectArmed_ looks:
    // `arm-track` arms a track in whatever root its path names.
    for( const srecroots::Root &r : srecroots::all( project ) ) {
        std::vector<std::pair<STrack *, QList<int> > > found;
        collectArmed( r.obj, QList<int>(), found );
        // AN ARRANGEMENT NO PLACEMENT REACHES CAN NEVER BE HEARD (answer 10):
        // its lanes are left out WITH A REASON. Not a take INTO AN INSTRUMENT
        // (proposal 56 Q6): that lands in the instance and is placed on no
        // timeline, so where the arrangement is heard does not matter to it.
        const bool unplaced = !r.name.isEmpty()
                              && !splayhead::reachable( project, r.name );
        for( const auto &pr : found ) {
            Armed a;
            a.track   = pr.first;
            a.path    = pr.second;
            a.root    = r.name;
            a.rootObj = r.obj;
            a.mask    = pr.first->getRecordingChannels();
            int slot = -1;
            if( SSamplerProgram *prog = ssamplerwiring::recordTargetOf( pr.first, &slot ) ) {
                a.sampler     = prog;
                a.samplerSlot = slot;
                a.mask        = prog->recordInputMask();
            }
            if( unplaced && !a.sampler ) {
                const QString why = srecroots::notPlacedReason( r.name );
                TW_LOGW( "shell", "[REC] armed track skipped: %s",
                         why.toStdString().c_str() );
                if( !skips_.contains( why ) ) skips_.append( why );
                continue;
            }
            armed_.push_back( a );
        }
    }
    return !armed_.empty();
}

bool SAudioRecorder::start()
{
    if( active_ ) return true;
    error_.clear();
    trimmed_ = 0;
    lastPassCount_ = 0;
    lastFiles_.clear();
    placement_ = SRecordPlacement();

    SProject *project = app_ ? app_->getCurrentProject() : nullptr;
    if( !project ) { error_ = QStringLiteral( "no project" ); return false; }
    if( !collectArmed_() ) {
        error_ = skips_.isEmpty() ? QStringLiteral( "no armed tracks" )
                                  : skips_.first();
        TW_LOGW( "shell", "[REC] start refused: %s", error_.toStdString().c_str() );
        return false;
    }
    grow_.clear();

    recordStart_ = app_->getGlobalLocatorPos();
    wasPlaying_  = app_->isPlaying();
    punch_ = punchRegion_( punchIn_, punchOut_ );
    cycle_ = cycleRegion_( cycleIn_, cycleOut_ );

    // 1. THE INPUT. One pump, borrowed from the monitor (design D7).
    //
    // THE DEVICE NAME IS RESOLVED THE WAY THE MONITOR RESOLVES IT, and in the
    // same order: the armed track's own `trackInput` device first, then
    // whatever the monitor already has open, then the settings default. Asking
    // for the settings default unconditionally is what the first draft did,
    // and it CLOSED AND REOPENED THE DEVICE at every record start on a track
    // whose input was named explicitly -- a monitoring gap in exactly the case
    // "one input pump" exists to prevent, plus a device-change fight with the
    // monitor for the rest of the take.
    SLiveMonitor *mon = app_->liveMonitor();
    deviceName_.clear();
    // A take INTO A SAMPLER asks for the instance's own record input device
    // (proposal 56 Q6) where a lane take asks for the track's.
    if( !armed_.empty() && armed_.front().sampler )
        deviceName_ = armed_.front().sampler->recordInputDevice();
    else if( !armed_.empty() && armed_.front().track )
        deviceName_ = armed_.front().track->trackInputAudioDevice();
    if( deviceName_.isEmpty() && mon ) deviceName_ = mon->inputDeviceId();
    if( deviceName_.isEmpty() )
        deviceName_ = SSettings::instance().audioInputDeviceId();
    if( deviceName_.isEmpty() ) deviceName_ = QStringLiteral( "default" );
    // THE SAME NAME KEYS THE USER'S CALIBRATION, further down: the offset is
    // read as `audio/recordingOffsetMs/<deviceName_>`, which is exactly what
    // SOptionsDialog::applyAudioPage() writes under (the input combo's device
    // id). Log it -- a lookup that misses returns 0.0, which is
    // indistinguishable from a calibration of zero, so without this line a
    // take that silently used the wrong key looks exactly like an uncalibrated
    // device.
    TW_LOGI( "shell", "[REC] input device '%s' (recordingOffsetMs key)",
             deviceName_.toStdString().c_str() );
    bridge_ = mon ? mon->acquireBridge( deviceName_ ) : nullptr;
    if( !bridge_ ) {
        error_ = QStringLiteral( "input device would not open" );
        TW_LOGW( "shell", "[REC] start refused: %s",
                 error_.toStdString().c_str() );
        return false;
    }

    // 2. THE FILES: one per armed track, named by wall clock, written where a
    //    test can find them and where a -j run cannot collide (the test output
    //    dir when there is one, then the project's own directory).
    QString dir = app_->testOutputDir();
    if( dir.isEmpty() ) dir = project->projectDir();
    if( dir.isEmpty() )
        dir = QStandardPaths::writableLocation( QStandardPaths::DocumentsLocation );
    QDir().mkpath( dir );

    const QString stamp =
        QDateTime::currentDateTime().toString( QStringLiteral( "yyyyMMdd_HHmmss_zzz" ) );
    std::vector<audio::CaptureWavSink> sinks;
    for( std::size_t i = 0; i < armed_.size(); ++i ) {
        // THE NAME CONVENTION IS srecfiles' (plan 53 §6.3): the Unused
        // recordings scan has to RECOGNISE what this line WRITES, and two
        // copies of one format string would drift silently -- orphan files
        // simply not reported.
        armed_[i].file = QStringLiteral( "%1/%2" ).arg( dir ).arg(
            srecfiles::captureName( stamp, (int) i ) );
        audio::CaptureWavSink s;
        s.path        = armed_[i].file.toStdString();
        s.channelMask = armed_[i].mask;
        sinks.push_back( s );
    }
    if( !bridge_->beginCapture( sinks ) ) {
        error_ = QString::fromUtf8( bridge_->errorMessage() );
        TW_LOGW( "shell", "[REC] beginCapture failed: %s",
                 error_.toStdString().c_str() );
        if( mon ) mon->releaseBridge();
        bridge_ = nullptr;
        return false;
    }
    // THE PROJECT REMEMBERS WHAT WAS WRITTEN FOR IT, by path (QBX-315): an
    // undone take's WAV stays on the Unused recordings list because the scan
    // reads the disk for these, not because the take's objects are still
    // alive. Noted after beginCapture, so a press that never opened a file
    // notes nothing; the scan checks existence anyway.
    for( const Armed &a : armed_ ) project->noteCaptureFile( a.file );

    // 3. THE PLACEMENT TERMS that are known now. P0 and the output latency
    //    both arrive with the anchor (see tryAnchor_).
    //
    //    THE INPUT LATENCY is THE one input-latency conversion, the function
    //    the latency readout (latencyReport(), the status bar) reads -- the
    //    bridge's reported device frames at inputRate() scaled into project
    //    frames. bridge_ IS the live monitor's bridge (acquireBridge() hands
    //    out its own), so both read the same device. The recorder used to
    //    scale its own copy here while the readout showed the device number
    //    unscaled; QBX-417 merged them, measured equal in every rate pairing
    //    first (shell inv. 22, 36). Gate: record_rate_input_readout.
    placement_.inputLatencyProj =
        (std::int64_t) app_->inputLatencyFramesProject();
    placement_.outputLatencyProj = 0;   // read with the anchor, see tryAnchor_
    placement_.backingDelayProj  = 0;   // likewise (proposal 60 M11)
    placement_.setUserOffsetMs(
        SSettings::instance().recordingOffsetMs( deviceName_ ), projectRate_() );

    startPublishSeq_ = app_->locatorPublishSeq();

    // 4. THE GROWING CLIPS.
    content_ = new SRecordingContent( project, bridge_->source(), 0 );
    placeGrowingClips_();

    active_ = true;
    app_->setRecordingStartFrame( recordStart_ );

    // 5. THE TRANSPORT, through the ONE funnel (design D7). LAST, and after
    //    active_ is set, for two reasons: everything that cares that a run
    //    began — the MIDI-out pump's anchor, the automation recorder's pass
    //    bounds, the live monitor's feed policy — learns about it here and
    //    nowhere else (the old path set isPlaying_ directly and told none of
    //    them); and monitor AUTO is "input while stopped OR RECORDING" (design
    //    D9), so the plan has to be built with isRecordingActive() already
    //    true or Play would take the input away from the take.
    if( !wasPlaying_ ) app_->setPlaybackRunning( true );
    else               app_->liveLanesChanged();
    timer_->start();

    TW_LOGI( "shell", "[REC] started at %lld: %u track(s), inLat=%lld outLat=%lld "
                      "userOff=%lld frames%s%s",
             (long long) recordStart_, (unsigned) armed_.size(),
             (long long) placement_.inputLatencyProj,
             (long long) placement_.outputLatencyProj,
             (long long) placement_.userOffsetProj,
             cycle_ ? " [cycle]" : "", punch_ ? " [punch]" : "" );
    return true;
}

void SAudioRecorder::placeGrowingClips_()
{
    SProject *project = app_->getCurrentProject();
    for( Armed &a : armed_ ) {
        // A take into a sampler grows in no lane: it lands in the instrument,
        // and only when it stops (DESIGN §7: "the sample is playable when
        // recording stops").
        if( a.sampler ) continue;
        // `placementLaneAt`, not `laneAt`, FOR SYMMETRY WITH THE VERB (plan 53
        // B6). `place-recording` already refuses a lane that does not accept
        // clips, and announces it; the growing clip is the same question asked
        // half a second earlier, so asking it the same way means the preview
        // and the placement can never disagree about where a pass may land.
        //
        // NO REACHABLE GATE, and it is worth saying rather than inventing one:
        // `arm-track` already refuses a system lane
        // (`splacements::refuseSystemLane`, proposal 45 AC5.2), so `armed_`
        // cannot hold one, and `acceptsClips()` is true for every other lane.
        // This is correctness against the next lane kind, not a fix for
        // something a case can reach today.
        SObject *lane = splacements::placementLaneAt( a.rootObj, a.path,
                                                      "place-recording" );
        if( !lane ) continue;
        // AN ARRANGEMENT LANE GROWS ONLY WHILE ITS PLACEMENTS ARE HELD
        // (proposal 58 answer 8). A clip added inside the arrangement is an
        // edit of it, and a placement that is NOT held on its last good
        // capture (QBX-283) would re-render the master mid-take -- with the
        // take in it. Then the lane grows nothing, and says so.
        if( !a.root.isEmpty() && !arrangementHeld_( a.root ) ) {
            TW_LOGI( "shell", "[REC] no growing clip in '%s': a placement of "
                              "it is not held, and growing one would "
                              "re-render the master",
                     a.root.toStdString().c_str() );
            continue;
        }
        SCut *cut = new SCut( project, *content_ );
        cut->setSName( QStringLiteral( "Recording" ) );
        SLink *link = new SLink( *cut, NULL );
        // An arrangement lane's clip is SEATED by the first tick that has a
        // pass to show (growArrangements_); until then it is empty.
        link->setStartTime( a.root.isEmpty() ? recordStart_ : (offset_t) 0 );
        if( !a.root.isEmpty() ) cut->setDuration( 0 );
        link->setParent( lane );
        a.cut  = cut;
        a.link = link;
    }
}

void SAudioRecorder::removeGrowingClips_()
{
    // A press whose every armed track records INTO a sampler (Q6) grew no
    // cut, so no content link ever owned the growing content: release it
    // here through the refcount's own path (deleteLater), or it and its
    // capture pages would live as long as the project.
    bool anyCut = false;
    for( const Armed &a : armed_ ) if( a.link ) anyCut = true;
    if( !anyCut && content_ && content_->refCount() == 0 ) {
        content_->addRef();
        content_->removeRef();
    }
    for( Armed &a : armed_ ) {
        if( !a.link ) continue;
        // setParent(nullptr) first: ~SLink must not run its childRemoved
        // notification through a half-torn vtable (the delete-a-clip freeze).
        a.link->setParent( nullptr );
        delete a.link;
        a.link = nullptr;
        a.cut  = nullptr;
    }
    content_ = nullptr;   // the last cut's content link released it
}

// ------------------------------------------------------------------- tick --

void SAudioRecorder::tryAnchor_()
{
    if( placement_.anchored || !bridge_ ) return;
    const std::int64_t h0 = bridge_->captureStartHostNs();
    if( h0 == 0 ) return;                       // no frames yet

    std::shared_ptr<twSpeaker> spk = app_->getSpeaker();
    if( !spk ) return;
    const twEnginePosition anchor = spk->engineClock().read();
    // A publication from THIS run. The counter is process-global and monotone,
    // so a stale one from the previous run would anchor on a playhead that no
    // longer exists -- the same trap SMidiOutPump::resetRun records.
    if( !anchor.valid() || anchor.seq <= startPublishSeq_ ) return;

    // THE OUTPUT LATENCY, read HERE and not at start(): a take begun from a
    // STOPPED transport opens the device as part of starting, so at start()
    // there is no backend to ask and the term would silently be 0. By the time
    // the clock has published, the device is open by construction.
    //
    // It is THE HEARD CONVERSION, SApplication::heardLatency(), the same
    // function the meters, the drawn playhead and the MIDI clock
    // (SPlayheadClock) read -- its ungated form (heardLatencyFrames() answers 0
    // unless isPlaying_). Two terms:
    //  * the device's output latency, scaled into project frames by THE one
    //    output-latency conversion. The recorder used to restate the scaling
    //    here; proposal 60 M9 (QBX-408) merged it, measured equal in every
    //    rate pairing first. Gate: record_rate_44k_on_48k_device (1024 device
    //    frames -> 941).
    //  * D, the live lane's backing delay (proposal 60 M11, D4): the backing
    //    the performer plays to is read D late while a latent chain is
    //    monitored, so the take is placed D earlier. Read HERE for the same
    //    reason as the output term: the transport edge that publishes the
    //    plan this take runs under comes after start() (inv. 24), and by the
    //    first publication of the run it has happened. Constant for the take.
    //    Gate: record_heard_backing_delay (D 10240 placed 10240 earlier; 0
    //    with constrain on).
    const SApplication::HeardLatency heard = app_->heardLatency();
    placement_.outputLatencyProj = (std::int64_t) heard.output;
    placement_.backingDelayProj  = (std::int64_t) heard.backingDelay;

    placement_.p0 = srecord::projectFrameAtHostNs( anchor, h0, projectRate_() );
    placement_.anchored = true;

    // The frames whose placement lands before THE TRANSPORT START are TRIMMED
    // (design D6). See `wasPlaying_`: the floor is the record start only when
    // this take started the transport — in which case it is normal for the
    // trim to be large, because every frame captured while the readahead
    // primed lands before the playhead began to move.
    const std::int64_t floor = wasPlaying_ ? 0 : (std::int64_t) recordStart_;
    const std::int64_t first = placement_.placementFrame( 0 );
    trimmed_ = ( first < floor ) ? ( floor - first ) : 0;

    TW_LOGI( "shell", "[REC] anchored: P0=%lld (anchor frame=%lld host=%lld, "
                      "capture host=%lld) comp=%lld trim=%lld backingDelay=%lld",
             (long long) placement_.p0, (long long) anchor.deliveredFrame,
             (long long) anchor.hostNs, (long long) h0,
             (long long) placement_.compensationFrames(),
             (long long) trimmed_, (long long) placement_.backingDelayProj );
    reseatClips_();
}

void SAudioRecorder::reseatClips_()
{
    // Issue g (fix/loop-behaviour): this is the RECORD-START anchor, and it
    // is valid only for the non-cycle case. While cycling, every growing
    // clip's timeline position is CYCLE_IN — poll()'s per-tick pass window
    // below is what seats it there, once anchored, and reseating here to
    // placementFrame(trimmed_) would yank it back to the (pre-loop) record
    // start on the very tick the anchor lands.
    if( cycle_ ) return;
    const offset_t at = (offset_t) std::max<std::int64_t>(
        placement_.placementFrame( trimmed_ ), 0 );
    for( Armed &a : armed_ )
        if( a.link && a.root.isEmpty() ) a.link->setStartTime( at );
}

void SAudioRecorder::poll()
{
    if( !active_ ) return;

    tryAnchor_();

    if( content_ ) {
        const length_t len = content_->publishGrowth();
        const length_t shown =
            ( len > (length_t) trimmed_ ) ? ( len - (length_t) trimmed_ ) : 0;

        // Issue g (fix/loop-behaviour): while recording a loop, the growing
        // preview must never overshoot the cycle region -- it wraps and
        // restarts at cycleIn_ instead, redrawing the CURRENT pass in place
        // of the previous one (self-overwriting: one link per armed track,
        // reused for every pass, exactly as the non-cycle path already
        // reuses it). This mirrors, LIVE, the SAME pass arithmetic
        // commitPlacement_() applies once at stop() -- loopLen = cycleOut_ -
        // cycleIn_, rel = (firstPlace + consumed) - cycleIn_ clamped to >= 0,
        // inLoop = rel mod loopLen -- so at every instant the growing clip
        // shows exactly what THIS pass would commit as if the take stopped
        // right now: a leading silence (via a possibly-negative source
        // offset) for a pass that started mid-cycle (the record_loop_late_
        // start shape, G5), filling in with real audio as it streams in.
        //
        // Only reachable once ANCHORED: firstPlace needs P0. Before that,
        // the clip stays at recordStart_ (placeGrowingClips_'s seat) and
        // grows plainly, same as the non-cycle path -- there is no pass to
        // compute yet.
        //
        // cycleIn_/cycleOut_ are READ ONCE AT start() and never refreshed
        // here, matching this class's existing policy for punch_ (see the
        // header comment on punchIn_/punchOut_): a cycle-marker edit mid-take
        // must not move the goalposts under a take already in flight.
        if( cycle_ && placement_.anchored && cycleOut_ > cycleIn_ ) {
            const std::int64_t loopLen  = (std::int64_t) ( cycleOut_ - cycleIn_ );
            const std::int64_t firstPlace = placement_.placementFrame( trimmed_ );
            std::int64_t rel = firstPlace + (std::int64_t) shown
                              - (std::int64_t) cycleIn_;
            if( rel < 0 ) rel = 0;
            std::int64_t inLoop = rel % loopLen;
            if( inLoop < 0 ) inLoop = 0;                 // defensive
            if( inLoop > loopLen ) inLoop = loopLen;      // defensive (see above)
            const offset_t passSrcOffset = (offset_t) ( (std::int64_t) trimmed_
                                                        + (std::int64_t) shown
                                                        - inLoop );
            for( Armed &a : armed_ ) {
                if( !a.link || !a.cut || !a.root.isEmpty() ) continue;
                if( a.link->getStartTime() != (offset_t) cycleIn_ )
                    a.link->setStartTime( (offset_t) cycleIn_ );
                if( a.cut->getSrcStart() != Fraction( passSrcOffset ) )
                    a.cut->setStartOffset( passSrcOffset );
                if( (length_t) inLoop != a.cut->getDuration() )
                    a.cut->setDuration( (length_t) inLoop );
            }
        } else if( shown > 0 ) {
            for( Armed &a : armed_ )
                if( a.cut && a.root.isEmpty() ) a.cut->setDuration( shown );
        }
        growArrangements_( shown );
    }

    // PUNCH-OUT. The take ends by itself once its placement passes the out
    // point; there is no reason to keep filling pages that will be discarded.
    //
    // IT ENDS THE CAPTURE AND NOTHING ELSE (QBX-190). The commit belongs to
    // the PRESS: a mixed press's MIDI half punched out on ITS clock, about one
    // input latency earlier, and a commit here would be a second undo step.
    // SApplication commits every half in one scope once none is capturing.
    if( punch_ && placement_.anchored && content_ ) {
        const std::int64_t end =
            placement_.placementFrame( (std::int64_t) content_->availableFrames() );
        if( end >= (std::int64_t) punchOut_ ) {
            TW_LOGI( "shell", "[REC] punch-out at %lld", (long long) punchOut_ );
            endCapture_();
            app_->recorderPunchedOut();
        }
    }
}

double SAudioRecorder::recordedSeconds() const
{
    if( !content_ ) return 0.0;
    return (double) content_->availableFrames() / projectRate_();
}

// -------------------------------------------------------------------- stop --

void SAudioRecorder::endCapture_()
{
    if( !active_ ) return;
    active_ = false;
    timer_->stop();

    // The capture ends FIRST: endCapture() finalises every file out of the
    // pages (tw/record invariant 3), so the paths place-recording is about to
    // resolve are complete files by the time it looks at them.
    if( bridge_ ) bridge_->endCapture();
    if( content_ ) content_->freeze();
    if( !placement_.anchored ) {
        // Never published: the device produced nothing, or the run was shorter
        // than a device buffer. Place at the record start and say so.
        TW_LOGW( "shell", "[REC] stopped with no clock anchor; placing at the "
                          "record start" );
        placement_.p0 = (std::int64_t) recordStart_
                      - placement_.compensationFrames();
        placement_.anchored = true;
        trimmed_ = 0;
    }
    pending_ = true;
}

void SAudioRecorder::stop()
{
    // Phase 1, unless the punch-out already ran it (QBX-190); then phase 2.
    if( active_ ) endCapture_();
    if( !pending_ ) return;
    pending_ = false;

    commitPlacement_();

    if( SLiveMonitor *mon = app_->liveMonitor() ) mon->releaseBridge();
    bridge_ = nullptr;

    if( app_->isPlaying() ) app_->setPlaybackRunning( false );

    // WHERE THE PLAYHEAD ENDS UP (plan 53 Q12, decision: the user's, per-user).
    //
    // `return` (the default) lines the playhead up with what was just placed:
    // the take advanced it, and the thing a user almost always wants next is to
    // hear back what they just played, from where it starts.
    //
    // `stay` leaves it where the take STOPPED, which is what a user punching in
    // one phrase after another wants: stop, arm the next spot, go again, with
    // no travel back. The TRANSPORT still stops either way -- `stay` is about
    // the locator and nothing else, and the standing limitation recorded in
    // shell/CONTRACT.md is unchanged by it.
    //
    // Read HERE and not at start(), unlike the record mode and the quantise
    // setting: those two must not change under a running take, because the
    // commit would then disagree with the capture. This one is consumed once,
    // after everything is committed, so reading it late is both harmless and
    // what lets a user change their mind during a take.
    const QString after =
        SSettings::instance().value( SOpt::LocatorAfterRecord,
                                     SOpt::def( SOpt::LocatorAfterRecord ) )
            .toString();
    if( after != QLatin1String( "stay" ) )
        app_->setGlobalLocatorPos( recordStart_ );
}

// -------------------------------------------------------- the pass-wide snap --

std::int64_t SAudioRecorder::snapWindowFrames_() const
{
    // 10 ms is the floor, and one device buffer the other candidate: a take
    // cannot be placed more accurately than the buffer the device hands over
    // in one go, so anything inside it is quantisation noise rather than
    // intent. Never a setting (plan 53 §3.5) -- a user who could widen it
    // could make the snap swallow real material.
    const double rate = projectRate_();
    std::int64_t n = (std::int64_t)( rate * 0.010 + 0.5 );
    if( std::shared_ptr<twSpeaker> spk = app_ ? app_->getSpeaker() : nullptr ) {
        if( audio::AudioBackend *b = spk->getBackend() ) {
            const std::uint32_t devBuf  = b->getConfig().bufferFrames;
            const std::uint32_t devRate = b->getConfig().sampleRate;
            // Scaled to PROJECT frames, exactly as the output-latency term is.
            const std::int64_t buf =
                ( devRate > 0 )
                    ? (std::int64_t)( (double) devBuf * rate / (double) devRate
                                      + 0.5 )
                    : (std::int64_t) devBuf;
            n = std::max( n, buf );
        }
    }
    return n;
}

void SAudioRecorder::snapPassWide_( std::int64_t *a, std::int64_t *b ) const
{
    if( !a || !b ) return;
    const std::int64_t n = snapWindowFrames_();
    if( n <= 0 ) return;

    SProject *project = app_ ? app_->getCurrentProject() : nullptr;
    if( !project ) return;

    // Every child edge on every ARMED lane -- AND, in a takes mode, on the
    // un-armed members of an armed lane's edit group (plan 53 §3.5, §8 M5,
    // QBX-182). A member's edges count because P4 makes the pass EDIT that
    // member: its children are split at `C_g`'s edges and folded into the
    // same column, so a landing a few frames inside a member's clip edge is
    // the same quantisation noise there as on the armed lane.
    //
    // `overdub` and `replace` never touch an un-armed lane (G9), so their
    // members contribute nothing.
    QList<SObject *> lanes;
    for( const Armed &arm : armed_ ) {
        if( arm.sampler ) continue;    // its lane gains nothing (Q6)
        // THE MASTER'S PLAIN PASS ONLY (proposal 58): the snap is about the
        // device clock's quantisation of the record START, in master frames.
        // An arrangement's passes are cut at exact model positions (a
        // placement's edge, a loop's wrap) by the walk and are not snapped.
        if( !arm.root.isEmpty() ) continue;
        SObject *mixer = arm.rootObj;
        SObject *lane = splacements::laneAt( mixer, arm.path );
        if( !lane ) continue;
        if( !lanes.contains( lane ) ) lanes.append( lane );
        const int gid = lane->getEditGroup();
        if( gid == 0 ) continue;
        const srecplan::Mode m = srecplan::modeFromString(
            srecmode::resolveMode( mixer, arm.track, project ) );
        if( m != srecplan::Mode::Takes && m != srecplan::Mode::TakesSplit )
            continue;
        QList<SObject *> members;
        seditgroups::membersOf( mixer, gid, members );
        for( SObject *mem : members )
            if( mem && !lanes.contains( mem ) ) lanes.append( mem );
    }

    std::vector<std::int64_t> edges;
    for( SObject *lane : lanes ) {
        for( int i = 0; i < lane->childCount(); ++i ) {
            SLink *lk = lane->childAt( i );
            if( !lk ) continue;
            SObject &obj = lk->getSObject();
            if( obj.isLane() ) continue;
            // A GROWING CLIP IS NOT AN EDGE, whichever recorder owns it. Ours
            // are gone by now (removeGrowingClips_ runs first); another
            // recorder's are not.
            if( obj.isLiveRecording() ) continue;
            if( !obj.hasDuration() ) continue;
            const std::int64_t s = (std::int64_t) lk->getStartTime();
            const std::int64_t d = (std::int64_t) obj.getDurationBlocking();
            if( d == 0 ) continue;
            edges.push_back( s );
            edges.push_back( s + d );
        }
    }
    if( edges.empty() ) return;

    // One pass per endpoint, and the two are decided SEPARATELY: a pass whose
    // head agrees and whose tail does not gets its head snapped.
    const char *names[2] = { "a", "b" };
    std::int64_t *vals[2] = { a, b };
    for( int k = 0; k < 2; ++k ) {
        std::vector<std::int64_t> near;
        for( std::int64_t e : edges )
            if( std::llabs( e - *vals[k] ) <= n ) near.push_back( e );
        if( near.empty() ) continue;
        const std::int64_t first = near.front();
        bool unanimous = true;
        for( std::int64_t e : near ) if( e != first ) { unanimous = false; break; }
        if( !unanimous ) {
            // Logged with the candidates, because "no snap" and "nothing was
            // near" are different answers and only one of them is a lane
            // disagreeing with another.
            std::string list;
            for( size_t i = 0; i < near.size(); ++i ) {
                if( i ) list += ", ";
                list += std::to_string( (long long) near[i] );
            }
            TW_LOGI( "shell", "[REC] no snap for %s: candidates %s",
                     names[k], list.c_str() );
            continue;
        }
        if( first == *vals[k] ) continue;      // already there; nothing to say
        // A SNAP MAY NEVER EMPTY THE PASS. `a` and `b` are decided
        // independently, and on a pass shorter than N an edge near `b` can sit
        // at or below `a` -- the segment would then be dropped for having no
        // length and the recorded audio would be GONE, which is not something
        // a recorder may do. Refusing the snap leaves a sliver; applying it
        // loses the take.
        if( k == 1 && first <= *vals[0] ) {
            TW_LOGI( "shell", "[REC] no snap for b: %lld would not leave a "
                              "pass after a=%lld",
                     (long long) first, (long long) *vals[0] );
            continue;
        }
        TW_LOGI( "shell", "[REC] snap %s by %+lld to %lld (%u candidate(s) agree)",
                 names[k], (long long)( first - *vals[k] ), (long long) first,
                 (unsigned) near.size() );
        *vals[k] = first;
    }
}

void SAudioRecorder::commitPlacement_()
{
    // PER PASS, like snapDeltaA_: the report describes the pass that just
    // ended, never an accumulation over the session. A punch-out reaches here
    // through its own path and gets its own report.
    skipped_.clear();

    SProject *project = app_ ? app_->getCurrentProject() : nullptr;
    const std::int64_t total =
        content_ ? (std::int64_t) content_->availableFrames() : 0;
    const std::int64_t placeable = total - trimmed_;

    // The growing clips go FIRST and outside the macro's undo record: they are
    // transient UI state (like the arm flag), they are about to be replaced by
    // the real thing, and leaving them in place would make place-recording see
    // them as covering columns and stack a take on them.
    removeGrowingClips_();

    lastArrangements_.clear();
    lastFiles_.clear();
    for( const Armed &a : armed_ ) lastFiles_.append( a.file );
    // The lanes this pass actually placed on; Q11's auto-expand reads it after
    // the commit scope closes.
    QList<int> landed;                 // indices into armed_
    // Reset per pass: a cycle or punch pass is never snapped and must report
    // 0 rather than the previous plain pass's delta.
    snapDeltaA_ = 0;

    if( !project || placeable <= 0 ) {
        lastPassCount_ = 0;
        TW_LOGW( "shell", "[REC] nothing to place (captured %lld, trimmed %lld)",
                 (long long) total, (long long) trimmed_ );
        // Arm state is untouched (item e): a take placing nothing is not a
        // reason to disarm the track the user still has armed. The growing
        // clip is already gone (removeGrowingClips_() above), which is what
        // clears the "recording in progress" visual — the head's translucent
        // overlay is gated on SApplication::isRecordingActive(), already
        // false by the time stop() reaches here, not on arm state.
        armed_.clear();
        return;
    }

    // The take's span in PROJECT frames, unwrapped: capture frame
    // `trimmed_ + i` lands at `firstPlace + i`.
    const std::int64_t firstPlace = placement_.placementFrame( trimmed_ );

    // Plan the segments: (project position, source offset, length). One
    // segment normally; one per LOOP PASS when cycling (design D7: "loop record
    // = one take per pass ... proposal 17's phase 5 falls out"); the intersection
    // with the punch region when punching.
    // `extent` is the TAKE's extent where the recorder knows it is wider than
    // the material (plan 53 §3.1 step 5, QBX-180): the cycle length, so a pass
    // that stopped mid-cycle still covers the same bars as the full passes
    // beside it. 0 everywhere else, which is "the placed span".
    struct Seg { offset_t at; offset_t srcOffset; length_t len;
                 length_t extent = 0; };
    std::vector<Seg> segs;

    if( cycle_ ) {
        // ONE TAKE PER PASS, AND EVERY TAKE SPANS THE WHOLE CYCLE REGION.
        //
        // The cycle region is the take region -- what Reaper, Logic and Cubase
        // all do -- so a pass is the unit and the takes on the resulting column
        // are ALTERNATIVES for the same bars, which is the only thing comping
        // between them can mean.
        //
        // IT USED TO CHOP THE PERFORMANCE AT EVERY WRAP and place each piece at
        // its wrapped position, so pieces landing on the same spot became
        // "takes" that were really CONSECUTIVE FRAGMENTS OF ONE PERFORMANCE.
        // Reported from a real session and reproduced: a 4-bar cycle recorded
        // from its LAST bar for just over one pass gave a 2-take column in that
        // last bar -- "one time from the beginning plus the tail" -- and the
        // middle of the performance as a PLAIN CLIP that could not be comped at
        // all. Recording from the loop START never showed it, because there
        // every pass is a whole one; that is the case the suite had.
        //
        // A pass that starts mid-cycle carries a NEGATIVE source offset, which
        // is leading silence (proposal 23), and one that ends early simply runs
        // past the end of the capture, which is silence too. Both halves of a
        // partial pass are therefore the same mechanism.
        const std::int64_t loopLen = (std::int64_t) ( cycleOut_ - cycleIn_ );
        std::int64_t consumed = 0;
        while( consumed < placeable && loopLen > 0 ) {
            const std::int64_t unwrapped = firstPlace + consumed;
            std::int64_t rel = unwrapped - (std::int64_t) cycleIn_;
            if( rel < 0 ) rel = 0;              // before the loop: one flat pass
            const std::int64_t inLoop = rel % loopLen;
            segs.push_back( { (offset_t) cycleIn_,
                              (offset_t) ( trimmed_ + consumed - inLoop ),
                              (length_t) loopLen, (length_t) loopLen } );
            consumed += loopLen - inLoop;       // this pass runs to the wrap
        }
    } else if( punch_ ) {
        const std::int64_t a = std::max<std::int64_t>( firstPlace, punchIn_ );
        const std::int64_t b = std::min<std::int64_t>( firstPlace + placeable,
                                                       punchOut_ );
        if( b > a )
            segs.push_back( { (offset_t) a,
                              (offset_t) ( trimmed_ + ( a - firstPlace ) ),
                              (length_t) ( b - a ) } );
    } else {
        // THE PLAIN PASS IS THE ONLY ONE THAT IS SNAPPED (plan 53 §3.5 rule
        // 3): a punch or cycle span is the markers, and those are exact.
        //
        // The snap moves the WINDOW, so both terms follow from the moved
        // endpoints and nothing re-reads the capture: `a` later by d means d
        // more frames of the file stay hidden in the head handle
        // (srcOffset += d), `a` earlier means d fewer (srcOffset -= d, into
        // the pre-roll handle the trim left, or -- when the handle is shorter
        // than d -- into at most N frames of leading silence, which is a
        // negative source offset and legal since proposal 23).
        std::int64_t a = std::max<std::int64_t>( firstPlace, 0 );
        const std::int64_t unsnappedA = a;
        std::int64_t b = a + placeable;
        snapPassWide_( &a, &b );
        snapDeltaA_ = a - unsnappedA;
        if( b > a )
            segs.push_back( { (offset_t) a,
                              (offset_t) ( trimmed_ + ( a - firstPlace ) ),
                              (length_t) ( b - a ) } );
    }
    lastPassCount_ = (int) segs.size();

    // ONE UNDO STEP for the whole PRESS, and it is no longer opened here
    // (plan 53 §5.4, QBX-165). SApplication::stopRecording arms the scope and
    // the first submitAction inside it opens the macro, so this recorder and
    // the MIDI one land in the SAME step and a pass that places nothing leaves
    // the undo stack untouched. Opening a macro here as well would nest
    // correctly for the count but would re-create the empty-macro problem one
    // level down -- this function returns early, above, whenever placeable
    // <= 0.
    //
    // place-recording still plans each segment against the lane it lands on --
    // a take on every covered column, plain cuts for the gaps -- so a second
    // loop pass over the first one's clip becomes a take by the verb's own
    // rules and needs no special case here.
    // Open the press scope from HERE too (QBX-165). stop() is reached without
    // SApplication::stopRecording() on the punch-out path above, so relying on
    // that function alone would leave a punch-out's placements unwrapped --
    // one undo step per segment per track. The scope is re-entrant, so when
    // stopRecording DID call us this just nests.
    // ---- RECORDING INTO AN ARRANGEMENT (proposal 58, QBX-247) ------------
    //
    // `segs` above is the MASTER's plan, and a master lane keeps exactly it.
    // An arrangement lane is planned in ITS root's frames: the capture's
    // master span is cut into the arrangement's PASSES -- one per traversal
    // of its region, whatever caused it (answers 2-5) -- by the walk the
    // arrangement tab's cursor takes, and every pass is one segment.
    //
    // WHERE A PASS LANDS. Where it was first HEARD -- the punch-in rule
    // (answer 9) -- and a pass bounded by a LOOP keeps the loop's end as its
    // extent, so the passes of one loop are alternatives for the same bars.
    // It does NOT land at the loop start the way an event pass does
    // (srecroots::landingOf): the capture frames in front of where it was
    // first heard were played while the arrangement was NOT heard, and
    // input there is dropped (answer 2).
    //
    // A PASS THROUGH A STRETCH OR A WARP CANNOT BE PLACED LINEARLY: a frame of
    // the master is not a frame of the arrangement there. It is not placed,
    // and the lane says why (answer 7).
    const srecroots::MasterCycle cyc = masterCycle_();
    std::int64_t uA = firstPlace, uB = firstPlace + placeable;
    if( punch_ && !cycle_ ) {
        uA = std::max<std::int64_t>( uA, (std::int64_t) punchIn_ );
        uB = std::min<std::int64_t>( uB, (std::int64_t) punchOut_ );
    }
    struct RootPlan {
        std::vector<Seg> segs;
        bool             stretched = false;
        bool             heard     = false;
    };
    QHash<QString, RootPlan> rootPlans;
    for( const Armed &a : armed_ ) {
        if( a.root.isEmpty() || a.sampler || rootPlans.contains( a.root ) )
            continue;
        RootPlan rp;
        const QList<srecroots::Pass> ps =
            uB > uA ? srecroots::passes( project, a.root, cyc, uA, uB )
                    : QList<srecroots::Pass>();
        for( const srecroots::Pass &p : ps ) {
            rp.heard = true;
            if( !p.unitRate ) { rp.stretched = true; continue; }
            Seg sg;
            sg.at        = p.pos;
            sg.srcOffset = (offset_t) ( trimmed_ + ( p.ua - firstPlace ) );
            sg.len       = (length_t) ( p.ub - p.ua );
            sg.extent    = ( p.loops && p.regionB > p.regionA )
                               ? (length_t) ( p.regionB - p.pos ) : 0;
            rp.segs.push_back( sg );
        }
        TW_LOGI( "shell", "[REC] '%s': %u pass(es) from the capture's "
                          "[%lld, %lld)%s",
                 a.root.toStdString().c_str(), (unsigned) rp.segs.size(),
                 (long long) uA, (long long) uB,
                 rp.stretched ? " (stretched passes not placed)" : "" );
        rootPlans.insert( a.root, rp );
    }
    // THE PASS COUNT a press reports is the one its lanes were given: the
    // master's plan for a master lane, an arrangement's for an arrangement
    // lane (the larger, when a press holds both).
    {
        int n = 0;
        for( const Armed &a : armed_ ) {
            if( a.sampler ) continue;
            n = std::max( n, a.root.isEmpty()
                                 ? (int) segs.size()
                                 : (int) rootPlans.value( a.root ).segs.size() );
        }
        lastPassCount_ = n;
    }
    const std::vector<Seg> noSegs;
    auto segsFor = [&]( const Armed &a ) -> const std::vector<Seg> & {
        if( a.root.isEmpty() ) return segs;
        auto it = rootPlans.constFind( a.root );
        return it == rootPlans.constEnd() ? noSegs : it.value().segs;
    };

    // THE TAKE'S NAME CARRIES THE WALL-CLOCK MINUTE (plan 53 §8 P4, QBX-182),
    // taken ONCE for the whole press so that every lane of a band take agrees.
    // It is also decision D5's origin marker: it is what tells `cleanup-takes`
    // a take came from a recording, and what `select-take take="newest"` reads
    // to decide which takes are candidates at all.
    const QString stamp =
        QTime::currentTime().toString( QStringLiteral( "HH:mm" ) );

    // ---- EDIT GROUPS: `C_g`, and the members this press did NOT arm -------
    //
    // Plan 53 §3.4's un-armed-members bullet with decision D4 (a), and §5.3's
    // "from P4 on": the recorder is the only party that sees every armed lane
    // of the pass, so the GROUP EXTENT is its to compute -- the union of the
    // armed members' own column extents `C`, from `srecplan::columnExtentFor`
    // rather than from a second copy of §3.1's rule living here.
    //
    // COMPUTED BEFORE ANYTHING IS SUBMITTED, because the first thing the plan
    // does is change the lanes it was computed from.
    //
    // A GROUP IS A GROUP IN ONE ROOT (proposal 58): its id is looked up, and
    // its members enumerated, in the root that holds the armed lane, and it
    // is planned over THAT root's segments.
    struct GroupPlan {
        srecplan::GroupExtent ext;
        QString               mode;     ///< the armed lanes' mode (see below)
        QString               file;     ///< an armed member's capture
        QString               root;     ///< the root the group lives in
        SObject              *rootObj = nullptr;
        const std::vector<Seg> *segs = nullptr;
        QList<QList<int>>     unarmed;
    };
    QHash<QPair<QString, int>, GroupPlan> groups;
    for( const Armed &a : armed_ ) {
        if( a.sampler ) continue;      // lands in the instrument (Q6)
        if( !QFileInfo( a.file ).exists() ) continue;
        SObject *mixer = a.rootObj;
        SObject *lane = splacements::laneAt( mixer, a.path );
        const int gid = lane ? lane->getEditGroup() : 0;
        if( gid == 0 ) continue;
        const QString mode = srecmode::resolveMode( mixer, a.track, project );
        const srecplan::Mode m = srecplan::modeFromString( mode );
        // TAKES MODES ONLY (§3.4). `overdub` and `replace` never touch an
        // un-armed lane (G9) and produce no column, so they contribute no bars
        // to a group extent and enumerate no members --
        // `record_mode_replace_group` is the gate for exactly that.
        if( m != srecplan::Mode::Takes && m != srecplan::Mode::TakesSplit )
            continue;
        GroupPlan &gp = groups[ qMakePair( a.root, gid ) ];
        gp.root    = a.root;
        gp.rootObj = mixer;
        gp.segs    = &segsFor( a );
        if( gp.mode.isEmpty() ) { gp.mode = mode; gp.file = a.file; }
        else if( gp.mode != mode ) {
            // TWO ARMED MEMBERS OF ONE GROUP IN DIFFERENT MODES. Each plans
            // its own lane under its own mode -- that is unchanged -- but the
            // un-armed members can only be given one, and giving them the
            // first armed member's keeps the group's structure defined. Said
            // out loud because the result is then not symmetric in the group.
            TW_LOGW( "shell", "[REC] edit group %d has armed lanes in modes "
                              "'%s' and '%s'; its un-armed members follow "
                              "'%s'", gid,
                     gp.mode.toStdString().c_str(), mode.toStdString().c_str(),
                     gp.mode.toStdString().c_str() );
        }
        srecplan::Context ctx;
        ctx.mode = m;
        ctx.kind = SContentKind::Audio;
        const srecplan::LaneSnapshot snap = srecplan::snapshot( lane, a.path );
        for( const Seg &sg : segsFor( a ) ) {
            srecplan::Span sp;
            sp.a      = sg.at;
            sp.b      = sg.at + (offset_t) sg.len;
            sp.extent = sg.extent;
            const srecplan::GroupExtent c =
                srecplan::columnExtentFor( snap, sp, ctx );
            if( c.present() ) gp.ext.unite( c.a, c.b );
        }
    }
    for( auto it = groups.begin(); it != groups.end(); ++it ) {
        if( !it.value().ext.present() ) continue;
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

    app_->beginRecordCommit();
    for( const Armed &a : armed_ ) {
        if( !QFileInfo( a.file ).exists() ) {
            // The capture file never arrived. The lane gets nothing, and
            // saying so is the whole of plan 53 B6 (QBX-164): this used to be
            // this log line and nothing else, which from the user's side is
            // identical to the take never having been recorded.
            TW_LOGW( "shell", "[REC] no file for track: %s",
                     a.file.toStdString().c_str() );
            skipped_.append( { a.path, a.file,
                               QStringLiteral( "its capture file was never "
                                               "written" ), a.root } );
            continue;
        }

        // ---- RECORDING INTO THE INSTRUMENT (proposal 56 Q6, §4.10) --------
        //
        // Not a lane pass: `place-sampler-recording` lands the take IN the
        // instance by DESIGN §7's rule, read from the instance's view, pad and
        // last key played NOW, and registers the file as an asset (Q-4).
        // Inside the same commit scope as every lane of the press (Q6.q1: one
        // undo for the press). The span is the whole kept capture: frames
        // before the transport start are trimmed as for a lane, and the
        // cycle and punch regions, which are positions on a timeline, do not
        // apply to a sample (one recording per press).
        if( a.sampler ) {
            SActionHistory *hist = app_->actionHistory();
            const int rejectedBefore = hist ? hist->rejectedCount() : 0;
            // THE RECORDER SAYS IT (QBX-176): its skipped-lane notice is the
            // report, so the history logs and records but does not announce.
            SActionHistory::CallerReports ownReport( hist );
            app_->submitAction( new SPlaceSamplerRecordingAction(
                splacements::specOf( project, a.track ), a.samplerSlot, a.file,
                (qint64) trimmed_, (qint64) placeable ) );
            const int rejectedAfter = hist ? hist->rejectedCount() : rejectedBefore;
            if( rejectedAfter > rejectedBefore ) {
                TW_LOGW( "shell", "[REC] the instrument refused the recording: %s",
                         a.file.toStdString().c_str() );
                skipped_.append( { a.path, a.file,
                                   QStringLiteral( "the instrument refused the recording" ),
                                   a.root } );
            } else {
                TW_LOGI( "shell", "[REC] recorded into NassauDigital slot %d: %s "
                                  "[%lld, +%lld)",
                         a.samplerSlot, a.file.toStdString().c_str(),
                         (long long) trimmed_, (long long) placeable );
            }
            continue;
        }
        // THE RECORDER RESOLVES THE MODE, per armed lane, and submits the
        // verb with the answer (plan 53 §5.3). `place-recording` cannot
        // resolve one: `objects/cut` may not depend on `objects/track`, where
        // the folder walk lives (srecordmode.h says so at length).
        SObject *mixer = a.rootObj;
        const QString mode = srecmode::resolveMode( mixer, a.track, project );

        // AN ARRANGEMENT LANE THAT GOT NO PASS (proposal 58) says why: every
        // pass went through a stretch (answer 7), or the arrangement was not
        // heard at all while the take ran (answer 2: that input is dropped).
        if( !a.root.isEmpty() ) {
            const RootPlan rp = rootPlans.value( a.root );
            QString why;
            if( rp.stretched ) why = srecroots::stretchedReason( a.root );
            else if( !rp.heard )
                why = QStringLiteral( "'%1' was not heard while recording" )
                          .arg( a.root );
            if( !why.isEmpty() ) {
                TW_LOGW( "shell", "[REC] lane skipped: %s",
                         why.toStdString().c_str() );
                skipped_.append( { a.path, a.file, why, a.root } );
            }
            if( rp.segs.empty() ) continue;
        }

        // THE GROUP EXTENT GOVERNS THE ARMED LANES TOO (plan 53 §3.4's "ONE
        // rule for EVERY member, armed or not"): an armed lane whose own `C`
        // is smaller than the group's folds in children that were R0 for its
        // own span but lie inside `C_g`, and every member then holds a column
        // of the SAME extent -- which is what `correspondingClip` matches on.
        SObject *lane = splacements::laneAt( mixer, a.path );
        const int gid = lane ? lane->getEditGroup() : 0;
        const QPair<QString, int> gk( a.root, gid );
        const GroupPlan *gp = ( gid != 0 && groups.contains( gk ) )
                                  ? &groups[ gk ] : nullptr;
        const offset_t gStart = gp ? gp->ext.a : 0;
        const length_t gLen   = gp ? gp->ext.length() : 0;

        // DID THE LANE TAKE THE PASS? `submitAction` returns void and the
        // planner's refusal (plan 53 §5.1, reachable since QBX-172 gave
        // `takes-split` and `replace` the wrapped-column rule) travels no
        // further than a `qWarning`, so the recorder cannot be told directly.
        //
        // Sampling `rejectedCount()` around the submit is how this codebase
        // already answers that question: `SActionHistory`'s own header says
        // "the test runner samples this around each submit to detect rejected
        // actions ... which previously vanished silently". Doing the same here
        // needs no new seam in `actions/` and no second mechanism to keep in
        // step with the first.
        //
        // Finishing `SActionHistory::onRejected_`'s "TODO: Log error and
        // notify UI" is the general answer, and it is QBX-176 -- an app-wide
        // change in another module, which is why this lane-level report does
        // not wait for it.
        SActionHistory *hist = app_->actionHistory();
        const int rejectedBefore = hist ? hist->rejectedCount() : 0;
        // ONE REPORT, THE RECORDER'S (QBX-176). The skipped-lane notice
        // below is what the user reads for this lane, so the history logs
        // and records the refusal but does not put a second message on the
        // status bar.
        SActionHistory::CallerReports ownReport( hist );
        for( const Seg &s : segsFor( a ) ) {
            SAction *act = new SPlaceRecordingAction(
                a.path, a.file, s.at, s.srcOffset, s.len, mode, s.extent,
                true, gStart, gLen, stamp );
            // THE ROOT THE LANE IS IN (QBX-249: it lives in pathRoot_, and the
            // verb, its inverse and the undo all read it from there).
            act->setPathRoot( a.root );
            app_->submitAction( act );
        }
        const int rejectedAfter = hist ? hist->rejectedCount() : rejectedBefore;
        // WHICH LANES GAINED A TAKE (plan 53 Q11). Same sampling, same reason
        // as the refusal below it reads -- a lane that refused is exactly a
        // lane that gained nothing, so the two answers come from one
        // measurement rather than from two that could disagree.
        if( rejectedAfter == rejectedBefore && lane ) {
            landed.append( (int) ( &a - armed_.data() ) );
            if( !a.root.isEmpty() && !lastArrangements_.contains( a.root ) )
                lastArrangements_.append( a.root );
        }
        if( rejectedAfter > rejectedBefore ) {
            // The mode is named because it is the actionable half: the same
            // lane under `takes` would have taken the pass, and the user's way
            // out is `set-track-record-mode`.
            const QString why =
                QStringLiteral( "the lane refused the pass in record mode "
                                "'%1'" ).arg( mode.isEmpty()
                                                  ? QStringLiteral( "takes" )
                                                  : mode );
            TW_LOGW( "shell", "[REC] lane refused the pass: %s (mode '%s')",
                     a.file.toStdString().c_str(),
                     mode.toStdString().c_str() );
            skipped_.append( { a.path, a.file, why, a.root } );
        }
    }
    // ---- THE UN-ARMED EDIT-GROUP MEMBERS (plan 53 §3.4, D4 (a)) ----------
    //
    // SAME SPAN, SAME GROUP EXTENT, `armed="0"`: the takes planners turn that
    // into the structure-only plan -- mode A gives the member the same column
    // `C_g` with no new take on it (§4.2's union placeholder), mode B gives it
    // the same EDGES. Inside the same commit scope, so the whole press is one
    // undo step.
    //
    // IT CARRIES AN ARMED MEMBER'S CAPTURE PATH, which looks odd and is right:
    // `place-recording` reads the file for the pass's LENGTH -- the span the
    // plan is about -- and the un-armed plan places nothing from it. Passing
    // no file would make the verb refuse before it could plan anything.
    //
    // NO STAMP: a member gained no take, so there is nothing to name.
    for( auto it = groups.cbegin(); it != groups.cend(); ++it ) {
        const GroupPlan &gp = it.value();
        if( !gp.ext.present() || gp.unarmed.isEmpty() ) continue;
        SActionHistory *hist = app_->actionHistory();
        const int before = hist ? hist->rejectedCount() : 0;
        for( const QList<int> &mp : gp.unarmed )
            for( const Seg &s : *gp.segs ) {
                SAction *act = new SPlaceRecordingAction(
                    mp, gp.file, s.at, s.srcOffset, s.len, gp.mode, s.extent,
                    false, gp.ext.a, gp.ext.length(), QString() );
                act->setPathRoot( gp.root );
                app_->submitAction( act );
            }
        const int after = hist ? hist->rejectedCount() : before;
        if( after > before )
            // NOT in `skipped_`: that list is about capture files nobody used,
            // and this press's file IS used -- by the armed lane. A member out
            // of step with its twins is a structural surprise, so it is logged
            // rather than reported as an unused recording.
            TW_LOGW( "shell", "[REC] %d un-armed edit-group member(s) of group "
                              "%d did not take the structure (mode '%s')",
                     after - before, it.key().second,
                     gp.mode.toStdString().c_str() );
    }

    app_->endRecordCommit();

    // ---- WHAT THE USER SEES WHEN A TAKE LANDS (plan 53 Q11) -------------
    //
    // A recorded take goes onto a COLUMN, and a collapsed track shows a column
    // as one clip: the pass is there, it plays, and nothing on screen says a
    // second take arrived. The take lanes are one keystroke away, but only if
    // you know they exist. So a landing either OPENS them or SAYS what it did.
    //
    // THE CUT-OFF IS TWO TRACKS, and it is about the arranger rather than
    // about taste: expanding a track adds one row per take, so a band pass
    // across eight lanes would rearrange the whole arranger under the user at
    // the moment they are reaching for stop. Two is what fits beside what you
    // were just looking at.
    //
    // `never` | `landing` | `armed` is the user's (SOpt::TakesExpandOnLanding).
    // `armed` expands every lane that was armed, landed or not, which is what
    // someone punching the same phrase repeatedly wants: the lanes stay open
    // across passes. `landing` -- the default -- expands only what actually
    // gained a take, so an armed lane that refused does not open to show
    // nothing.
    {
        int perLane = 0;
        for( int i : landed )
            perLane = std::max( perLane,
                                (int) segsFor( armed_[(std::size_t) i] ).size() );
        applyLandingFeedback_( landed, perLane );
    }

    // ONE REPORT PER PASS, never one per lane: a band punch across eight lanes
    // that all refuse must not produce eight of anything. Logged always, and
    // handed to the UI through the app, which is where the one-dialog-per-
    // session precedent for this shape lives (notifyAudioOutputUnavailable).
    if( !skipped_.isEmpty() ) {
        TW_LOGW( "shell", "[REC] %d of %d armed lane(s) did not take the pass; "
                          "%d capture file(s) unused",
                 (int) skipped_.size(), (int) armed_.size(),
                 (int) unusedRecordings().size() );
        app_->notifyRecordingLanesSkipped( (int) skipped_.size(),
                                           skipped_.first().why );
    }

    // Arm state is deliberately untouched (item e): the armed track(s) stay
    // armed after a take is placed, ready for the next one. The
    // "recording in progress" visual (the head's translucent overlay,
    // SMVActualView::paintEvent) is already gone by the time we get here —
    // it is gated on SApplication::isRecordingActive(), which stop() cleared
    // at its very top, not on the arm flag this used to also clear.

    TW_LOGI( "shell", "[REC] placed %u segment(s) x %u track(s) from frame %lld "
                      "(captured %lld, trimmed %lld)",
             (unsigned) segs.size(), (unsigned) armed_.size(),
             (long long) firstPlace, (long long) total, (long long) trimmed_ );
    armed_.clear();
}

void SAudioRecorder::applyLandingFeedback_( const QList<int> &landed,
                                            int takesPerLane )
{
    SProject *project = app_ ? app_->getCurrentProject() : nullptr;
    if( !project ) return;

    const QString how =
        SSettings::instance().value( SOpt::TakesExpandOnLanding,
                                     SOpt::def( SOpt::TakesExpandOnLanding ) )
            .toString();
    // `never` means NOTHING, hint included. A user who turned this off is not
    // asking to be told about it in other words.
    if( how == QLatin1String( "never" ) ) return;

    // `armed` keeps the lanes the user armed open across passes, landed or
    // not, which is what punching one phrase repeatedly wants. `landing` --
    // the default -- opens only what gained a take, so a lane that refused the
    // pass does not open to show nothing.
    // THE LANES, AS TRACKS (proposal 58): a path alone does not say which
    // root it is in, so each one is resolved in its own entry's root here.
    QList<STrack *> want;
    auto add = [&]( const Armed &a ) {
        STrack *t = dynamic_cast<STrack *>(
            splacements::laneAt( a.rootObj, a.path ) );
        if( t && !want.contains( t ) ) want.append( t );
    };
    if( how == QLatin1String( "armed" ) ) {
        for( const Armed &a : armed_ ) add( a );
    } else {
        for( int i : landed )
            if( i >= 0 && i < (int) armed_.size() ) add( armed_[(std::size_t) i] );
    }
    if( want.isEmpty() ) return;

    const int tracks = (int) want.size();
    const int takes  = tracks * ( takesPerLane > 0 ? takesPerLane : 1 );

    if( tracks <= kMaxAutoExpandTracks ) {
        int opened = 0;
        for( STrack *t : want ) {
            if( t->takesExpanded() ) continue;
            t->setTakesExpanded( true );
            ++opened;
        }
        // `setTakesExpanded` is a plain model write with NO signal of its own,
        // so nothing would rebuild the take rows. This is the signal
        // `SStdMixerView::onArrangementChangedRows` already exists for -- its
        // own comment names "add-take / remove-take / stack split" as the
        // class of change that moves a row count with no track-structure
        // signal, and this is one more of them.
        if( opened > 0 ) project->notifyArrangementChanged();
        app_->notifyTakesLanded( takes, tracks, opened > 0 );
    } else {
        app_->notifyTakesLanded( takes, tracks, false );
    }
}

QStringList SAudioRecorder::unusedRecordings() const
{
    // DISTINCT, in pass order. Two lanes of one pass can share a capture file
    // (a mono source armed on both), and reporting it twice would overstate
    // what the user has to deal with.
    QStringList out;
    for( const SkippedLane &sl : skipped_ )
        if( !sl.file.isEmpty() && !out.contains( sl.file ) )
            out.append( sl.file );
    return out;
}

// ------------------------------------------- recording into an arrangement --

srecroots::MasterCycle SAudioRecorder::masterCycle_() const
{
    srecroots::MasterCycle c;
    c.on  = cycle_ && cycleOut_ > cycleIn_;
    c.in  = (std::int64_t) cycleIn_;
    c.out = (std::int64_t) cycleOut_;
    return c;
}

bool SAudioRecorder::arrangementHeld_( const QString &root ) const
{
    return srecroots::held( app_ ? app_->getCurrentProject() : nullptr, root );
}

void SAudioRecorder::growArrangements_( length_t shown )
{
    // THE GROWING CLIP OF AN ARRANGEMENT LANE (proposal 58 answer 8): the
    // pass being recorded NOW, in the arrangement's frames, seated where that
    // pass was first heard and overwritten at each new pass -- the master's
    // cycle preview above, with the arrangement's passes for the cycle's.
    // The passes are walked INCREMENTALLY, one tick's worth at a time, and a
    // pass the tick boundary cut in two is joined again.
    if( !placement_.anchored || !content_ ) return;
    SProject *project = app_ ? app_->getCurrentProject() : nullptr;
    if( !project ) return;
    const std::int64_t firstPlace = placement_.placementFrame( trimmed_ );
    const std::int64_t uEnd = firstPlace + (std::int64_t) shown;
    const srecroots::MasterCycle cyc = masterCycle_();
    for( Armed &a : armed_ ) {
        if( a.root.isEmpty() || !a.cut || !a.link ) continue;
        Grow &g = grow_[ a.root ];
        if( !g.started ) { g.started = true; g.grownTo = firstPlace; }
        if( uEnd > g.grownTo ) {
            QList<srecroots::Pass> np =
                srecroots::passes( project, a.root, cyc, g.grownTo, uEnd );
            if( !g.passes.isEmpty() && !np.isEmpty() ) {
                srecroots::Pass &last = g.passes.last();
                const srecroots::Pass &f = np.first();
                if( last.ub == f.ua && last.masterPass == f.masterPass
                    && last.unitRate && f.unitRate
                    && f.pos == last.pos + (offset_t) ( last.ub - last.ua ) ) {
                    last.ub = f.ub;
                    np.removeFirst();
                }
            }
            g.passes += np;
            g.grownTo = uEnd;
        }
        // Nothing heard yet, or heard through a stretch (answer 7: that pass
        // will not be placed, so it is not previewed either).
        if( g.passes.isEmpty() || !g.passes.last().unitRate ) {
            if( a.cut->getDuration() != 0 ) a.cut->setDuration( 0 );
            continue;
        }
        const srecroots::Pass &p = g.passes.last();
        const offset_t at  = p.pos;
        const offset_t src = (offset_t) ( trimmed_ + ( p.ua - firstPlace ) );
        const length_t len = (length_t) ( p.ub - p.ua );
        if( a.link->getStartTime() != at ) a.link->setStartTime( at );
        if( a.cut->getSrcStart() != Fraction( src ) ) a.cut->setStartOffset( src );
        if( a.cut->getDuration() != len ) a.cut->setDuration( len );
    }
}

QString SAudioRecorder::describe() const
{
    // `skipped`/`unused` are here because `describe()` is the only surface a
    // .qxa can read the recorder through (`assert-recorded-clip contains=`),
    // and a report nothing can assert is a report that will quietly stop
    // working. The UI half -- the dialog -- is interactive-only by the same
    // rule that governs notifyAudioOutputUnavailable, so it is NOT gated, and
    // the PR says so.
    return QStringLiteral( "rec=%1 start=%2 p0=%3 anchored=%4 inLat=%5 outLat=%6 "
                           "userOff=%7 comp=%8 trim=%9 passes=%10 dev=%11 "
                           "snapA=%12 skipped=%13 unused=%14 into=%15 "
                           "skips=%16" )
        .arg( active_ ? "on" : "off" )
        .arg( (qlonglong) recordStart_ )
        .arg( (qlonglong) placement_.p0 )
        .arg( placement_.anchored ? 1 : 0 )
        .arg( (qlonglong) placement_.inputLatencyProj )
        .arg( (qlonglong) placement_.outputLatencyProj )
        .arg( (qlonglong) placement_.userOffsetProj )
        .arg( (qlonglong) placement_.compensationFrames() )
        .arg( (qlonglong) trimmed_ )
        .arg( lastPassCount_ )
        .arg( deviceName_.isEmpty() ? QStringLiteral( "-" ) : deviceName_ )
        .arg( (qlonglong) snapDeltaA_ )
        .arg( (int) skipped_.size() )
        .arg( (int) unusedRecordings().size() )
        // Proposal 58, APPENDED: the arrangements the last commit placed a
        // take into, and why armed lanes were left out at the collection.
        .arg( lastArrangements_.join( QLatin1Char( ',' ) ) )
        .arg( skips_.join( QStringLiteral( "; " ) ) )
        // Proposal 60 M11, APPENDED: D, the backing delay the take was placed
        // with (read with the anchor; part of comp= above).
        + QStringLiteral( " backingDelay=%1" )
              .arg( (qlonglong) placement_.backingDelayProj );
}
