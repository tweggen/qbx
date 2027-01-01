

#include <QTimer>
#include <QPointer>
#include <QMetaObject>
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>

#include <algorithm>

#include "app/shell/srecordroots.h"
#include <memory>

#include "smaragd_version.h"
#include "tw/graph/tw303aenv.h"
#include "tw/graph/tw_freeze_context.h"
#include "tw/core/twlog.h"
#include "tw/plugins/twplugindescriptor.h"
#include "tw/plugins/twpluginsearchpaths.h"
#include "tw/sampler/twsamplerregistry.h"
#include "app/shell/ssamplerwiring.h"
#include "tw/sidecar/twsidecarstore.h"
#include "tw/devices/audio_backend.h"
#include "tw/devices/audio_input.h"
#include "tw/devices/keyboard_midi.h"
#include "tw/playback/twspeaker.h"
#include "tw/schedule/capture_revalidator.h"
#include "tw/record/capture_bridge.h"
#include "tw/dsp/twwhitenoise.h"
#include "tw/dsp/twconstant.h"

#include "app/model/sautofade.h"
#include "app/model/sobject.h"
#include "app/model/slink.h"
#include "app/shell/sapplication.h"
#include <QUndoStack>
#include "app/model/sproject.h"
#include "app/model/splacements.h"
#include "app/objects/mixer/sstdmixer.h"
#include "app/objects/track/strack.h"
#include "app/objects/track/spluginchain.h"
#include "app/objects/track/spluginslot.h"
#include <QSet>
#include "app/model/sprojectprops.h"
#include "app/shell/ssettings.h"
#include "app/shell/svault.h"
#include "app/shell/svaultindex.h"
#include "app/shell/svaultmediasource.h"
#include "app/shell/smidiinputhub.h"
#include "app/shell/smidioutpump.h"
#include "app/shell/saudiorecorder.h"
#include "app/shell/smidirecorder.h"
#include "app/shell/ssamplerkeytaps.h"
#include "app/shell/skeyaudition.h"
#include "app/shell/slivemonitor.h"
#include "app/shell/sautomationrecorder.h"
#include "app/shell/smediaaccountmanager.h"
#include "app/servicesui/soptions.h"
#include "app/actions/sactionhistory.h"
#include "app/actions/saction.h"
#include "app/selection/sselectionmanager.h"
#include "app/selection/ssetselectionaction.h"
#include "app/selection/saddtoselectionaction.h"
#include "app/selection/sremovefromselectionaction.h"
#include "app/selection/sclearselectionaction.h"
#include "app/selection/stoggleselectionaction.h"
#include "app/objects/track/sinstrumenttracks.h"
#include "app/objects/track/strack.h"
#include "app/objects/track/spluginslot.h"
#include "app/objects/track/strackpath.h"
#include "app/objects/cut/saddsampleaction.h"
#include "app/objects/cut/stakestack.h"
#include "app/media/smediacache.h"
#include "app/media/smediadrop.h"
#include "app/model/splacements.h"

#include <cmath>
#include <limits>
#include <vector>

SApplication *SApplication::singleton_ = NULL;

SProject *SApplication::getCurrentProject() const
{
    return currentProject_;
}

/**
 * The per-user solo scope (QBX-256), pushed onto the current project.
 *
 * `app/model` may not read SSettings and `ssolorules.h` is asked from twelve
 * places in five modules, so the project carries the answer and this is the
 * one place that decides it. An unrecognised string reads as the default
 * rather than as the other mode: a hand-edited INI must not silently change
 * what the user hears.
 */
/**
 * QBX-472 (shell inv. 110): what an edge move on a take column shows in the
 * region it reveals, the per-user `takes/extendReveals`. `app/objects/cut`
 * may not read SSettings, so it asks through this reader, AT THE EDIT (the
 * press of an edge drag, the first apply of a resize-clip); nothing is pushed
 * and nothing already edited changes when the option does. Anything but
 * `silence` reads as the default, prior material: a hand-edited INI must not
 * silently turn a lane's material into silence.
 */
static bool takeRevealSilencePreferred()
{
    return SSettings::instance()
        .value( SOpt::TakesExtendReveals, SOpt::def( SOpt::TakesExtendReveals ) )
        .toString() == QLatin1String( "silence" );
}

void SApplication::pushSoloScope()
{
    if( !currentProject_ ) return;
    const QString v = SSettings::instance()
        .value( SOpt::SoloScope, SOpt::def( SOpt::SoloScope ) ).toString();
    currentProject_->setSoloScope(
        v == QLatin1String( "arrangement" ) ? SProject::SoloScope::Arrangement
                                            : SProject::SoloScope::Global );
}

/**
 * Change modality for a new project.
 * Here we currently:
 * - Rewire the main output speaker for a new project.
 */
void SApplication::setCurrentProject( SProject *cp )
{
    // A pending media placement is made AGAINST a project (proposal 38 §B.5):
    // closing OR switching drops it, and a close is one case of a change rather
    // than the only one -- which is why this sits on the setter and not on a
    // close handler.
    if( currentProject_ != cp ) smediadrop::projectChanged();
    // THE LIVE LANES COME DOWN BEFORE THE POINTER MOVES, not in
    // projectChanged() below. Their teardown reaches the closure's tracks and
    // the project's mixer through getCurrentProject(); once it answers for the
    // next project (or for none) there is nothing left to hand back, and the
    // pump and the demand tick go on reading tracks the caller is about to
    // delete - the File -> Close SIGSEGV in appendTrackSignature. Guarded on a
    // real change: a load calls this a second time with the same project.
    // QBX-434: the keyboard audition lets go of the document being left
    // first - its keys, its MIDI-out notes and its holds - so the teardown
    // below finds no hold naming a track it is about to free.
    if( currentProject_ != cp && keyAudition_ ) keyAudition_->projectChanged( nullptr );
    if( currentProject_ != cp && liveMonitor_ ) liveMonitor_->projectAboutToChange();
    // EVERY ROOT'S SELECTION BELONGS TO THE PROJECT BEING LEFT. `selections_`
    // is keyed by arrangement NAME, outside the object tree, so without this
    // the next document inherits the previous one's entries under the names it
    // re-registers -- freed SLink pointers included. SProject's own
    // clearArrangements() states the rule for registries of this kind
    // (proposal 09 M1). This is the SECOND defence: purgeDestroyedLink()
    // already removes each link as it dies, and this removes the whole
    // registry at the document boundary. QBX-230.
    if( currentProject_ != cp ) clearAllSelections();
    currentProject_ = cp;
    // The NassauDigital key taps follow the project (proposal 56 Q6).
    if( samplerKeyTaps_ ) samplerKeyTaps_->projectChanged( cp );
    // The per-user solo scope is runtime state ON the project (QBX-256), so
    // every project that becomes current gets it -- including the one a load
    // hands us, which is why this sits here and not only at startup.
    pushSoloScope();
    // Push the project's sample rate / candidate set into the engine. For a
    // loaded project this runs again after the loader has populated these from
    // XML (see SMainWindow::fileOpen), so the engine ends up on the saved rate.
    if( cp && t3Env_ ) {
        t3Env_->setSRate( cp->getSRate() );
        t3Env_->setCandidateRates( cp->candidateRates() );
        t3Env_->setDeviceAtProjectRate(
            cp->prop( SProjectProps::DeviceAtProjectRate,
                      SProjectProps::deviceAtProjectRateDefault() ).toBool() );
    }
    // Stage 5: the playback readahead consumes the project's page scheduler
    // (demands instead of pulling freezes). Null (no project / workers=0)
    // keeps the legacy pull. Takes effect on the next startOutput().
    if( t3Speaker_ )
        t3Speaker_->setPageScheduler( cp ? cp->getRevalidator() : nullptr );
    rewireSpeaker();
    // The live set for the project now current. A track that arrived ARMED out
    // of a project file is an ordinary arm (QBX-382): an instrument track goes
    // live here, and an audio-input one was disarmed by the load, so loading a
    // project still never opens the microphone.
    if( liveMonitor_ ) liveMonitor_->projectChanged();
    if( keyAudition_ ) keyAudition_->projectChanged( cp );
    // THE METRONOME SWITCH IS A PLAN-REBUILD TRIGGER (proposal 21 L5, design
    // section 3). It is a project PROPERTY, so the only signal it raises is
    // propertyChanged; one connection here turns it into the same
    // liveLanesChanged() every arm verb calls. UniqueConnection because
    // setCurrentProject runs again after a load — and it MUST be a real
    // pointer-to-member-function for that flag to do anything at all (see
    // onProjectPropertyChangedForLive()'s comment: a lambda here made
    // Qt::UniqueConnection silently refuse the connection, so nothing ever
    // watched the property and toggling the metronome off mid-playback did
    // not stop the click).
    // AN UNREGISTERED ARRANGEMENT TAKES ITS SELECTION WITH IT, and a load is
    // the case that matters: clearArrangements() unregisters every name and
    // createObjects() then re-registers them, so an entry left behind is
    // inherited by the NEXT root of the same name. Measured before this wire
    // existed: after a save/load the "Drums" entry still held the previous
    // document's link, which resolved to the empty path "Drums:" -- the link
    // was alive but no longer reachable in the registered tree, because the
    // open tab's addRef keeps the old root alive. Stale state, therefore, and
    // not a use-after-free: a DESTROYED link would have been purged by
    // purgeDestroyedLink() and the entry would have been empty.
    // arrangementUnregistered has been declared and emitted since the first
    // commit with nothing connected to it; this is its first listener.
    // Pointer-to-member and not a lambda, or UniqueConnection silently
    // refuses the connection -- see the next connect()'s comment. QBX-230.
    if( cp )
        connect( cp, &SProject::arrangementUnregistered, this,
                 &SApplication::onArrangementUnregistered,
                 Qt::UniqueConnection );
    // ...AND THE MASTER ROOT NEEDS THE BOUNDARY ITSELF (QBX-234). The wire
    // above is keyed by NAME, and the master's key is QString(): it is never
    // registered, so it is never unregistered, so nothing above ever clears
    // it. The other boundary -- setCurrentProject calling clearAllSelections
    // on a real pointer change -- does not fire either, because a load goes
    // INTO this same SProject and the pointer never changes.
    //
    // So after opening a project the master root still held the PREVIOUS
    // document's link: alive but orphaned (clearArrangements only
    // removeRef()s, and an open tab holds a ref), resolving to the empty path
    // "". Stale state rather than a use-after-free -- a destroyed link would
    // have been purged by purgeDestroyedLink -- but the app believed a clip
    // from the closed document was selected, and anything acting on the
    // selection acted on an orphan.
    //
    // clearAllSelections() and not a master-only clear: it is the same answer
    // the pointer-change boundary gives, and one function for both boundaries
    // cannot drift. The named roots are already empty by the time this runs,
    // so clearing them again costs a hash walk and keeps one rule.
    if( cp )
        connect( cp, &SProject::arrangementsCleared, this,
                 &SApplication::clearAllSelections,
                 Qt::UniqueConnection );
    if( cp )
        connect( cp, &SProject::propertyChanged, this,
                 &SApplication::onProjectPropertyChangedForLive,
                 Qt::UniqueConnection );
    // A load INTO this project (`load-project`) rebuilds the live set too
    // (QBX-382): see onProjectLoadedForLive().
    if( cp )
        connect( cp, &SProject::loaded, this,
                 &SApplication::onProjectLoadedForLive,
                 Qt::UniqueConnection );
    // A SOLO FLIP IS A PLAN-REBUILD TRIGGER (QBX-307). SLivePlanBuilder asks
    // ssolo::isLaneAudible which unarmed children join the plan as frozen
    // inputs, so the plan's MEMBERSHIP is a function of the solo topology --
    // and a plan is a snapshot. The mixers heard the flip (applyAudibility
    // fixes what THEY sum); the pump does not read their sum, it reads the
    // frozen inputs it was handed, so a solo that silenced a sibling of an
    // armed lane went on sounding through the ring until something unrelated
    // rebuilt the plan.
    //
    // TWO signals, because neither covers the other: soloSetChanged is the
    // flag moving, in EITHER scope (in `arrangement` scope it is the only one
    // raised), and soloTopologyChanged also carries the SCOPE changing
    // (setSoloScope), where no flag moved at all. In `global` scope a flip
    // raises both and the plan is rebuilt twice; the second finds the same
    // set and only republishes (refreshPlan_'s `sameSet` path). Pointer-to-
    // member, not a lambda, so UniqueConnection holds across the reload.
    // Gate: solo_rebuilds_live_plan.
    if( cp )
        connect( cp, &SProject::soloSetChanged, this,
                 &SApplication::liveLanesChanged, Qt::UniqueConnection );
    if( cp )
        connect( cp, &SProject::soloTopologyChanged, this,
                 &SApplication::liveLanesChanged, Qt::UniqueConnection );
    // A MUTE FLIP IS ONE TOO (QBX-311), for the same reason: isLaneAudible
    // reads isMuted(), and a user lane's mute lives in its summing parent, not
    // in the root pages the pump reads a frozen input from -- so a stale plan
    // went on summing a muted sibling at full level (measured: RMS 0.3591, the
    // sum, in the muted window). One signal suffices: mute has no scope and no
    // topology half. Raised by SStdMixer::trackMuteChanged (a root child) and
    // STrack::childTrackMuteChanged (a nested lane). Gate:
    // mute_rebuilds_live_plan.
    if( cp )
        connect( cp, &SProject::muteSetChanged, this,
                 &SApplication::liveLanesChanged, Qt::UniqueConnection );
}

void SApplication::onProjectLoadedForLive()
{
    // A loaded instrument arm is LIVE at once (QBX-382, shell CONTRACT 11b);
    // the audio-input arms are already cleared, by the load's own post-load
    // pass.
    //
    // QUEUED, and only for the project still current then: File -> Open's
    // second setCurrentProject() (which pushes the loaded project's rate) runs
    // between the emit and this, so there it finds the set projectChanged()
    // just built; after a `load-project` it is the only rebuild there is.
    //
    // It is ALSO what releases the live state of the document a
    // `load-project` replaced: its refresh() finds the old tracks leaving and
    // disarms them. Without any rebuild that state dangled, and the next
    // project switch's teardown read the freed tracks (measured: SIGSEGV in
    // releaseLiveEntry at the next open-project). A synchronous
    // projectAboutToChange() here was tried and gated NOTHING: the replaced
    // root was still alive at this rebuild in every run, with and without an
    // arranger holding it and under glibc's perturb, so it was dropped.
    QPointer<SProject> loadedProject( qobject_cast<SProject *>( sender() ) );
    QMetaObject::invokeMethod( this, [this, loadedProject]() {
        if( !loadedProject || loadedProject.data() != currentProject_ ) return;
        TW_LOGD( "shell", "[LIVE] project loaded: rebuilding the live set" );
        liveLanesChanged();
    }, Qt::QueuedConnection );
}

void SApplication::onProjectPropertyChangedForLive( const QString &key,
                                                     const QVariant &value )
{
    // QBX-296: takes effect at the next device open. The device closes at
    // every Stop unless the live lane holds it, so nothing is re-opened here:
    // that would cut off a performer who is being monitored.
    if( key == QLatin1String( SProjectProps::DeviceAtProjectRate ) && t3Env_ )
        // Invalid = the key was REMOVED (an undo, QBX-326): its default.
        t3Env_->setDeviceAtProjectRate(
            value.isValid() ? value.toBool()
                            : SProjectProps::deviceAtProjectRateDefault() );
    if( key == QLatin1String( SProjectProps::Metronome ) )
        liveLanesChanged();
    // THE PLAYBACK AUTO-FADE IS A PLAN-REBUILD TRIGGER TOO (plan 53 P5).
    // Nothing else would notice it: it is a project property, so no clip
    // changed and no arrangement changed, and the fade lengths live in the
    // mix's per-clip entries where only STrack::refreshClipGainCurves writes
    // them. Without this, changing the auto-fade was inaudible until some
    // unrelated edit happened to bump the chain.
    if( key == QLatin1String( SProjectProps::AutoFadeMs ) )
        sautofade::reapplyAll( currentProject_ );
}

void SApplication::rewireSpeaker()
{
    // Drop any prior wiring first.
    getSpeaker()->setInput( 0, NULL );
    // check_root_resolution: master -- the speaker is wired to the master alone
    if( !currentProject_ || !currentProject_->masterRoot() ) return;

    // ONE plug (proposal 36 B5). There used to be a second, wired to
    // root->linkOutput(1) when the root reported more than one output, from the
    // days when a track was N parallel mono wires. Since B4 the graph is one
    // wire N channels wide, and the speaker's plug carries no audio in any case
    // — it supplies the WIRE FORMAT that startOutput() opens the device with.
    //
    // twRewire (the rewire root inside SStdMixer) returns NULL from
    // linkOutput() when nothing has been wired into it yet, so this call
    // is only meaningful once the graph has at least one track.
    // check_root_resolution: master -- the speaker is wired to the master alone
    std::shared_ptr<twComponent> root = currentProject_->masterRoot()->getRootComponent();
    getSpeaker()->setInput( 0, root->linkOutput( 0 ) );
}

bool SApplication::isPlaying() const
{
    return isPlaying_;
}

void SApplication::setStatusMode( const QString &mode )
{
    if( mode == statusMode_ ) return;
    statusMode_ = mode;
    emit statusModeChanged( statusMode_ );
}

void SApplication::setPlaying( bool f )
{
    const bool wasPlaying = isPlaying_;

    // HOLD AT PLAY (QBX-424, the author's rule; shell inv. 6). The drawn
    // position never goes below the position the run starts from: it waits
    // there until the sound arrives, rather than stepping back by out + D.
    if( f && !wasPlaying ) {
        holdFloor_      = globalLocatorPos_.load( std::memory_order_relaxed );
        lastPolledRaw_  = holdFloor_;
        playStartFloor_ = holdFloor_;
    }

    // SETTLE AT STOP (QBX-424). The speaker has stopped (every caller stops
    // output first), so the published locator is final. One last poll WHILE
    // STILL PLAYING draws its heard position, and the locator then settles
    // THERE: the cursor does not step forward by out + D, and the next Play
    // resumes where the user heard it stop. Not while a take is still running
    // (the transport stopped before record-stop): a recorder reads the locator
    // for its own stop frame, and the settle must not move where a take ends.
    // record-stop ends the takes first, and locatorAfterRecord / MIDI-only's
    // return to the record start set the locator AFTER this, so they still win.
    if( !f && wasPlaying && locatorTimer_ ) {
        pumpLocator();
        drawnAtStop_ = lastShownLocator_;
    }

    // WHERE THE AUTOMATION PASS ENDS (QBX-427, at-the-playhead-means-heard-
    // position): the position HEARD at the stop, asked of the one edit
    // function while the transport still runs, so a Latch/Write pass holds
    // its last value to where the user heard it stop, not out + D past it.
    // That is the drawn position the settle below moves the locator to (the
    // same function after the same poll). QBX-424 left it at the raw stop
    // position. Asked here, before isPlaying_ drops, and only at a real stop:
    // anywhere else there is no pass to end and the locator is all a
    // transportStopped() can be told.
    const offset_t passEnd = ( !f && wasPlaying )
                           ? playheadEditPos()
                           : globalLocatorPos_.load( std::memory_order_relaxed );

    isPlaying_ = f;

    if( !f && wasPlaying ) {
        settledAtStop_ = locatorTimer_ && !isRecordingActive();
        if( settledAtStop_ ) {
            globalLocatorPos_.store( drawnAtStop_ );
            lastDrawnFrom_ = drawnAtStop_;
            lastPolledRaw_ = drawnAtStop_;
        }
        locatorAfterStop_ = globalLocatorPos_.load( std::memory_order_relaxed );
    }

    // Run the playhead poll while playing; on stop, pumpLocator() emits one final
    // update and self-stops the timer (unless recording is still driving it).
    // At the Play edge it is polled at once too, so the first drawn position of
    // the run is the held start, before any publication (the seam's
    // playStartStep).
    if( locatorTimer_ ) {
        if( f ) {
            if( !locatorTimer_->isActive() ) locatorTimer_->start();
            if( !wasPlaying ) {
                pumpLocator();
                playStartDrawn_ = lastShownLocator_;
            }
        }
        else pumpLocator();
    }
    // Meters: start on play; on stop leave the pump running so the bars decay to
    // the floor (pumpMeters counts the tail down and stops itself).
    if( f ) startMetering();

    // MIDI out (proposal 37 P7b). NOT a fold into the metering pump: the meters
    // deliberately keep ticking after a stop so the bars can decay, whereas
    // MIDI-out must go silent - and send its all-notes-off - at the instant the
    // transport does. A render never gets here (it does not set isPlaying_),
    // which is what makes "renders emit nothing" true by construction.
    if( midiOutPump_ ) {
        if( f ) midiOutPump_->start();
        else    midiOutPump_->stop();
    }

    // Automation write passes (proposal 37 P6) are bounded by the TRANSPORT:
    // Write's overwrite window opens where the run did, and Latch holds its
    // last value until the run ends. A stop therefore commits whatever pass is
    // open - one action, here, on the main thread. The pass starts at the raw
    // locator Play took, which IS the heard position there (the hold makes
    // the drawn position the start, QBX-424), and ends at the heard stop
    // position (QBX-427, above).
    if( automationRecorder_ ) {
        if( f ) automationRecorder_->transportStarted( getGlobalLocatorPos() );
        else    automationRecorder_->transportStopped( passEnd );
    }

    // The live lane (proposal 21 L1b). The transport decides the FEED POLICY
    // and the automation hold (design D2), and under monitor Auto it decides
    // whether there is a live lane at all - tape style, the input gives way to
    // the track's own material on plain Play. So a transport edge is a plan
    // REBUILD plus exactly one explicit reposition.
    if( liveMonitor_ ) liveMonitor_->transportChanged();

    if( f != wasPlaying ) emit transportRunningChanged( f );
}

const SSelectionList &SApplication::getSelectionList() const
{
    return *selectionList_;
}

// Point selectionList_ / currentSelectedSLink_ at `root`'s entry, creating it
// on first use. Everything else in this file reads those two, so switching the
// active tab switches what every menu, the transport and the delete key see --
// which is the whole of proposal 09 §3.
void SApplication::setActiveSelectionRoot( const QString &root )
{
    if( activeSelectionRoot_ == root && selectionList_ ) return;
    activeSelectionRoot_ = root;
    SSelectionEntry &e = selections_[ root ];
    selectionList_ = &e.list;
    currentSelectedSLink_ = e.current;
}

const SSelectionList &SApplication::selectionListFor( const QString &root ) const
{
    static const SSelectionList empty;
    auto it = selections_.constFind( root );
    return it == selections_.constEnd() ? empty : it->list;
}

void SApplication::addSelectedSLink( SLink *lk, const QString &root )
{
    const QString keep = activeSelectionRoot_;
    setActiveSelectionRoot( root );
    addSelectedSLink( lk );
    selections_[ root ].current = currentSelectedSLink_;
    setActiveSelectionRoot( keep );
}

void SApplication::unselectSLink( SLink *lk, const QString &root )
{
    const QString keep = activeSelectionRoot_;
    setActiveSelectionRoot( root );
    unselectSLink( lk );
    setActiveSelectionRoot( keep );
}

void SApplication::clearSelection( const QString &root )
{
    const QString keep = activeSelectionRoot_;
    setActiveSelectionRoot( root );
    clearSelection();
    selections_[ root ].current = currentSelectedSLink_;
    setActiveSelectionRoot( keep );
}

bool SApplication::isSelectionEmpty() const
{
    return selectionList_->count()==0;
}

bool SApplication::isSLinkSelected( SLink *lk ) const
{
    return selectionList_->contains( lk )>0; 
}

/**
 * Add the given slink to the selection list, if not already there.
 * If this is the first link selected, set the selectedSLink_ pointer.
 */
void SApplication::addSelectedSLink( SLink *lk )
{
    if( !lk ) return;
    // "IF NOT ALREADY THERE" IS NOW TRUE. The comment above said so from the
    // first commit; the code did not check, and a duplicate was appended AND
    // connected twice. On destruction the first purge's disconnect then
    // dropped BOTH connections -- Qt skips a connection disconnected during
    // emission -- stranding the second copy as a dangling pointer. QBX-230.
    if( selectionList_->contains( lk ) ) return;
    // If this is not the first one in selection, we have no single 
    // currentSelectedSLink.
    if( selectionList_->count() ) {
        currentSelectedSLink_ = NULL;
    } else {
        currentSelectedSLink_ = lk;
    }
    selectionList_->append( lk );    
    // UniqueConnection as well as the guard above: the guard covers one root,
    // and the wire is per link across all of them.
    QObject::connect( lk, SIGNAL( destroyed() ), 
                      this, SLOT( unselectSLink() ),
                      Qt::UniqueConnection );
    selections_[ activeSelectionRoot_ ].current = currentSelectedSLink_;
}

/**
 * Unselect the given SLink, removing it from the selection list.
 */
void SApplication::unselectSLink( SLink *lk )
{
    bool wasFound = selectionList_->removeOne( lk );
    if( wasFound ) {
        // THE LINK IS ALIVE HERE -- this is the user-level deselect, so the
        // destroyed() wire has to go with it. But only once NO root carries
        // the link any more: the wire is per link, not per root, so dropping
        // it while another root still holds this link would strand that root
        // with a pointer nothing purges (QBX-230, the same shape by hand).
        if( !isSLinkSelectedAnywhere( lk ) ) {
            QObject::disconnect( 
                lk, SIGNAL( destroyed() ), 
                this, SLOT( unselectSLink() ) );        
        }
        syncCurrentForActiveRoot();
    }
}

bool SApplication::selectionCurrentIsConsistent( QString *offending ) const
{
    for( auto it = selections_.constBegin(); it != selections_.constEnd(); ++it ) {
        // contains() compares pointer VALUES and never dereferences, which is
        // the whole reason this check is safe on a stranded entry (QBX-230).
        if( it->current && !it->list.contains( it->current ) ) {
            if( offending ) *offending = it.key();
            return false;
        }
    }
    return true;
}

bool SApplication::isSLinkSelectedAnywhere( const SLink *lk ) const
{
    for( auto it = selections_.constBegin(); it != selections_.constEnd(); ++it )
        if( it->list.contains( const_cast<SLink *>( lk ) ) ) return true;
    return false;
}

void SApplication::syncCurrentForActiveRoot()
{
    if( !selectionList_ ) return;
    currentSelectedSLink_ = ( selectionList_->count() == 1 )
                          ? selectionList_->first()
                          : NULL;
    selections_[ activeSelectionRoot_ ].current = currentSelectedSLink_;
}

/**
 * Remove a DYING link from EVERY root. See the header: a destroyed() handler
 * may not consult the active root, because a sibling handler on the same dying
 * object can move it first -- and one does. QBX-230.
 */
void SApplication::purgeDestroyedLink( SLink *lk )
{
    if( !lk ) return;
    for( auto it = selections_.begin(); it != selections_.end(); ++it ) {
        // removeAll, not removeOne: a pre-existing duplicate must not survive
        // the purge that frees it. Pointer comparison only, no dereference.
        it->list.removeAll( lk );
        if( it->current == lk ) {
            it->current = ( it->list.count() == 1 ) ? it->list.first() : NULL;
        }
    }
    // NO QObject::disconnect HERE. The connection dies with the object, and
    // calling disconnect() on a link already freed is exactly what faulted in
    // QBX-230 -- reached when the list had outlived the link.
    if( currentSelectedSLink_ == lk ) {
        currentSelectedSLink_ = selectionList_
                              ? selections_[ activeSelectionRoot_ ].current
                              : NULL;
    }
}

void SApplication::onArrangementUnregistered( const QString &name )
{
    // The ROOT may well outlive its registration -- an open tab holds a ref,
    // so unregisterArrangement()'s removeRef() need not reach zero -- but the
    // NAME has stopped denoting it, and the entry is keyed by the name. Clear
    // rather than erase: selectionList_ points INTO the active entry, and
    // erasing the active one would leave that pointer dangling. Pointer
    // values only; nothing on the links is touched. QBX-230.
    auto it = selections_.find( name );
    if( it == selections_.end() ) return;
    it->list.clear();
    it->current = NULL;
    if( name == activeSelectionRoot_ ) currentSelectedSLink_ = NULL;
}

void SApplication::clearAllSelections()
{
    // Pointer values only: the links may be gone already. Disconnecting is
    // neither needed nor safe here for the same reason.
    for( auto it = selections_.begin(); it != selections_.end(); ++it ) {
        it->list.clear();
        it->current = NULL;
    }
    currentSelectedSLink_ = NULL;
}

/**
 * Clears the selection list.
 */
void SApplication::clearSelection()
{
    currentSelectedSLink_ = NULL;
    while( selectionList_->count() ) {
        unselectSLink( selectionList_->first() );
    }
    selections_[ activeSelectionRoot_ ].current = NULL;
}

/**
 * Returns the currently selected slink or NULL, if many have been selected.
 */
SLink *SApplication::getCurrentSelectedSLink() const
{
    return currentSelectedSLink_;
}

/**
 * Clears the selection and adds one slink.
 */
void SApplication::setSelectedSLink( SLink *newSelection )
{
    clearSelection();
    addSelectedSLink( newSelection );
}

/**
 * Slot invoked, if any of the selected slinks become destroyed.
 */
void SApplication::unselectSLink()
{
    SLink *sendingLink = (SLink *) (const SLink *) sender();
    if( sendingLink ) {
        // The sender is MID-DESTRUCTION: its pointer value is a key and
        // nothing on it may be touched. Purge it from every root rather than
        // from the active one, which this very cascade may already have moved
        // (QBX-230).
        purgeDestroyedLink( sendingLink );
    } else {
        qWarning( "SApplication::unselectSLink(): Warning: "
                  "Sending object was unset.\n" );
    }
}

SApplication &SApplication::app()
{
    return *singleton_;
}

std::shared_ptr<twSpeaker> SApplication::getSpeaker() const
{
    return t3Speaker_;
}

tw303aEnvironment *SApplication::get303aEnvironment() const
{
    return t3Env_;
}

void SApplication::setGlobalLocatorPos( offset_t o )
{
    // UI-thread setter: store and repaint immediately. Safe to emit here.
    // What is EMITTED is the drawn (heard) position of the new locator
    // (proposal 60 M11, shell inv. 6), so a locate while playing does not draw
    // the cursor at the raw value for one tick and then snap back by out + D.
    // While stopped it is `o` itself.
    globalLocatorPos_.store( o );
    const offset_t old = lastShownLocator_;
    // HOLD AT A LOCATE (QBX-424): while playing, the cursor waits at the new
    // position until its sound arrives, as at Play.
    if( isPlaying_ ) holdFloor_ = o;
    lastPolledRaw_    = o;
    lastDrawnFrom_    = o;
    lastShownLocator_ = heardPositionOf( o );
    emit globalLocatorMoved( lastShownLocator_, old );

    // If the engine is live, reposition PLAYBACK too — the playback position is
    // owned by the AudioEngine, not the component graph, so a click/transport
    // seek that only moved the locator would leave audio playing from the old
    // spot. requestSeek is RT-safe and a no-op when nothing is playing.
    // QBX-485 (playback inv. 34): the live lane FIRST, before the engine can
    // jump - a disarm tail in flight is held for the seek or, already handed
    // back, taken back, so the pump restarts it at `o` in time for the first
    // block there.
    if( isPlaying_ && liveMonitor_ ) liveMonitor_->aboutToSeek();
    // QBX-538 (plan 61 §3.7): the seek's ticket travels to the live lane
    // with its target (seeked() below), so the pump's seek run is adopted by
    // the callback that makes this jump.
    std::uint64_t seekTicket = 0;
    if( isPlaying_ && t3Speaker_ )
        seekTicket = t3Speaker_->requestSeek( o );

    // A locate while running: the MIDI queue describes a playhead that no
    // longer exists, so it is dropped, every sounding note is released and the
    // chase is re-issued at the new position (D6). Told EXPLICITLY rather than
    // inferred from a jump in the atomic - a forward seek of less than a tick
    // is indistinguishable from ordinary advance.
    if( isPlaying_ && midiOutPump_ ) midiOutPump_->locate( o );

    // The live pump renders every block AT A POSITION, and while STOPPED that
    // position is a virtual counter from the LOCATOR (design D2). A seek moves
    // the anchor and the automation hold, so it is a plan rebuild plus one
    // explicit reposition - drift detection alone would make the first block
    // after the seek a race.
    if( liveMonitor_ ) liveMonitor_->seeked( o, seekTicket );
}

void SApplication::setGlobalLocatorPosRealtime( offset_t o )
{
    // Audio-thread setter: atomic stores ONLY. No emit (see header rationale).
    globalLocatorPos_.store( o, std::memory_order_relaxed );
    // The publication COUNTER, not just the value: a position that has not
    // moved is still evidence that the device asked for a block, which is what
    // the MIDI-out pump anchors its clock on (see locatorPublishSeq).
    locatorPublishSeq_.fetch_add( 1, std::memory_order_relaxed );
}

void SApplication::pumpLocator()
{
    // Main thread: reflect the audio/record thread's advance into the playhead.
    // The playhead is DRAWN where the material is HEARD (proposal 60 M11, D6,
    // shell inv. 6): the published locator less the device latency and the
    // live lane's backing delay D while the transport runs. The SAME function
    // the metering pump uses, so the cursor and the meters agree.
    const offset_t raw = globalLocatorPos_.load( std::memory_order_relaxed );
    // HOLD AT A CYCLE WRAP (QBX-424): the engine jumped from the cycle's end
    // back to its start, so the cursor waits at the start until that sound
    // arrives, as at Play. A wrap is a backwards move into the region whose
    // span across the jump is small; a locate has set lastPolledRaw_ itself.
    if( isPlaying_ && raw < lastPolledRaw_ ) {
        offset_t cs = 0, ce = 0;
        const offset_t rate = t3Env_ && t3Env_->getSRate() > 0
                            ? (offset_t) t3Env_->getSRate() : 48000;
        if( cycleRegion_( cs, ce ) && raw >= cs && raw < ce
            && ( ce - lastPolledRaw_ ) + ( raw - cs ) <= rate ) {
            holdFloor_ = cs;
            ++wrapHolds_;
        }
    }
    lastPolledRaw_ = raw;
    const offset_t now = heardPositionOf( raw );
    lastDrawnFrom_ = raw;
    if( now != lastShownLocator_ ) {
        offset_t old = lastShownLocator_;
        lastShownLocator_ = now;
        emit globalLocatorMoved( now, old );
        // Advance under playback/recording only (this poll never runs for a
        // manual seek) — the view-follows-playhead feature keys off this.
        emit locatorAdvanced( now, old );
    }
    // Self-stop once nothing is driving the locator anymore (playback stopped and
    // recording finished). Recording ends asynchronously on the worker thread, so
    // this poll is where we notice it.
    if( locatorTimer_ && !isPlaying_ && !isRecordingActive() )
        locatorTimer_->stop();
}

// ------------------------------------------------ level metering (prop. 34) ---

bool SApplication::isMeteringActive() const
{
    return meterTimer_ && meterTimer_->isActive();
}

offset_t SApplication::heardLatencyFrames() const
{
    // Only the live output path has a device buffer sitting between the position
    // the RT thread published and the sound the ear gets. A render publishes
    // positions faster than realtime and is not metered at all (startMetering).
    if( !isPlaying_ ) return 0;
    return heardLatencyFramesProject();
}

offset_t SApplication::heardPositionOf( offset_t pos ) const
{
    if( !isPlaying_ ) return pos;
    offset_t h = pos - heardLatencyFrames();
    if( h < holdFloor_ ) h = holdFloor_;   // the hold (QBX-424)
    return h < 0 ? 0 : h;
}

offset_t SApplication::playheadEditPos() const
{
    // THE ONE FUNCTION (QBX-427): every edit made "at the playhead" acts at
    // the heard position, the number the playhead is drawn at, so while the
    // transport runs it lands where the user heard it. Stopped, it is the
    // locator. The raw value it converted is kept beside the answer for the
    // seam, never recomputed there.
    const offset_t raw = globalLocatorPos_.load( std::memory_order_relaxed );
    const offset_t pos = heardPositionOf( raw );
    lastEditFrom_ = raw;
    lastEditPos_  = pos;
    return pos;
}

QString SApplication::describePlayheadEdit() const
{
    QString s = QStringLiteral( "editFrom=%1|editPos=%2|editLag=%3|playing=%4|" )
        .arg( (qlonglong) lastEditFrom_ )
        .arg( (qlonglong) lastEditPos_ )
        .arg( (qlonglong) ( lastEditFrom_ - lastEditPos_ ) )
        .arg( isPlaying_ ? 1 : 0 );
    if( automationRecorder_ ) s += automationRecorder_->describeLastPass();
    return s;
}

bool SApplication::cycleRegion_( offset_t &start, offset_t &end ) const
{
    SProject *proj = currentProject_;
    if( !proj ) return false;
    if( !proj->prop( SProjectProps::Cycle, false ).toBool() ) return false;
    if( !proj->prop( SProjectProps::RangeValid, false ).toBool() ) return false;
    start = (offset_t) proj->prop( SProjectProps::RangeStart, (qulonglong) 0 ).toULongLong();
    end   = (offset_t) proj->prop( SProjectProps::RangeEnd, (qulonglong) 0 ).toULongLong();
    return end > start;
}

QString SApplication::describeHeardHold() const
{
    return QStringLiteral( "holdFloor=%1|drawn=%2|playStartStep=%3|stopStep=%4|"
                           "settled=%5|wrapHolds=%6|" )
        .arg( (qlonglong) holdFloor_ )
        .arg( (qlonglong) lastShownLocator_ )
        .arg( (qlonglong) ( playStartDrawn_ - playStartFloor_ ) )
        .arg( (qlonglong) ( locatorAfterStop_ - drawnAtStop_ ) )
        .arg( settledAtStop_ ? 1 : 0 )
        .arg( wrapHolds_ );
}

// THE HEARD CONVERSION (proposal 60 M11, D4, D6). Two terms, one function:
//
//   * the device's output latency, `outputLatencyFramesProject()` (M9's one
//     scaling from device frames at the device rate);
//   * D, the live lane's backing delay (M10, shell inv. 97): while a latent
//     chain is monitored the backing is read D late at every point it enters
//     the live mix, so the material the performer hears at host time t is D
//     older than what the device position says. D is the value the last plan
//     PUBLISHED to the speaker (SLiveMonitor::publishPlan() ->
//     twSpeaker::setLiveBackingDelay()), the number the RT reads the root
//     with; 0 under constrain (inv. 98) and with no live lane.
//
// Nothing else adds D: the recorder's placement (inv. 19, 22), the MIDI clock
// (inv. 25), the meters and the drawn playhead (inv. 6) all come here.
SApplication::HeardLatency SApplication::heardLatency() const
{
    HeardLatency h;
    h.output       = outputLatencyFramesProject();
    h.backingDelay = liveBackingDelayFrames();
    return h;
}

offset_t SApplication::liveBackingDelayFrames() const
{
    if( !t3Speaker_ ) return 0;
    const std::int64_t d = t3Speaker_->liveBackingDelay();
    return d > 0 ? (offset_t) d : 0;
}

QString SApplication::describeHeardPosition() const
{
    const HeardLatency h = heardLatency();
    return QStringLiteral( "out=%1|backingDelay=%2|heard=%3|meterLag=%4|"
                           "drawnLag=%5|playing=%6|" )
        .arg( (qlonglong) h.output )
        .arg( (qlonglong) h.backingDelay )
        .arg( (qlonglong) h.total() )
        .arg( (qlonglong) ( lastMeterFrom_ - lastMeterPos_ ) )
        .arg( (qlonglong) ( lastDrawnFrom_ - lastShownLocator_ ) )
        .arg( isPlaying_ ? 1 : 0 );
}

// The same conversion WITHOUT the transport gate (proposal 21 L5). The latency
// READOUT has to show a number while the transport is stopped - it describes
// the device, not the playhead - while a COMPENSATION applied at a standstill
// would shift a position nobody is playing.
//
// THE ONE OUTPUT-LATENCY CONVERSION (proposal 60 M9, QBX-408): nothing else
// scales the device's output latency. It is the device term of heardLatency()
// (M11), which adds the live lane's backing delay D beside it, once, for the
// recorder's placement (SAudioRecorder::tryAnchor_, shell inv. 22), the MIDI
// clock, the meters and the drawn playhead.
offset_t SApplication::outputLatencyFramesProject() const
{
    if( !t3Speaker_ ) return 0;

    audio::AudioBackend *backend = t3Speaker_->getBackend();
    if( !backend ) return 0;

    const std::uint32_t devLatency = backend->getLatencyFrames();
    if( devLatency == 0 ) return 0;   // backend does not know — do not guess

    // outputLatencyFrames is in DEVICE frames at the DEVICE rate, but the locator
    // counts PROJECT frames. Skipping this conversion mis-compensates by the rate
    // ratio — ~9% for a 44.1 kHz project on a 48 kHz device.
    const std::uint32_t devRate  = backend->getConfig().sampleRate;
    const int           projRate = t3Env_ ? t3Env_->getSRate() : 0;
    if( devRate == 0 || projRate <= 0 ) return (offset_t) devLatency;

    return (offset_t) ( ( (double) devLatency * (double) projRate )
                        / (double) devRate + 0.5 );
}

offset_t SApplication::outputBufferFramesProject() const
{
    if( !t3Speaker_ ) return 0;
    audio::AudioBackend *backend = t3Speaker_->getBackend();
    if( !backend ) return 0;
    const std::uint32_t devBuffer = backend->getConfig().bufferFrames;
    if( devBuffer == 0 ) return 0;
    const std::uint32_t devRate  = backend->getConfig().sampleRate;
    const int           projRate = t3Env_ ? t3Env_->getSRate() : 0;
    if( devRate == 0 || projRate <= 0 ) return (offset_t) devBuffer;
    return (offset_t) ( ( (double) devBuffer * (double) projRate )
                        / (double) devRate + 0.5 );
}

// THE ONE INPUT-LATENCY CONVERSION (QBX-417, the input-side twin of proposal
// 60 M9). The bridge DELIVERS at the target rate (the project's), but the
// latency it REPORTS is the input device's own number, in DEVICE frames at
// inputRate() -- CaptureBridge::start() stores input_->getLatencyFrames()
// as it comes. So it is scaled by projectRate / inputRate, like the output
// side. The audio recorder's placement (SAudioRecorder::start, shell inv. 22)
// reads THIS function, so the readout (latencyReport(), the status bar) and
// the input term a take is placed with cannot disagree. Until QBX-417 the
// readout returned the device number unscaled (4800 shown where 5224 was
// placed, for a 44.1 kHz input in a 48 kHz project) while the recorder scaled
// its own copy.
//
// The fallbacks are the recorder's, kept exactly: an unknown project rate
// reads 48000 (SAudioRecorder::projectRate_()), and so does an unknown input
// rate, so moving the recorder onto this function changed no placement.
offset_t SApplication::inputLatencyFramesProject() const
{
    if( !liveMonitor_ ) return 0;
    audio::CaptureBridge *br = liveMonitor_->bridge();
    if( !br ) return 0;
    const int    r        = t3Env_ ? t3Env_->getSRate() : 0;
    const double projRate = r > 0 ? (double) r : 48000.0;
    const std::uint32_t inRate = br->inputRate() ? br->inputRate() : 48000u;
    return (offset_t) ( (double) br->inputLatencyFrames() * projRate
                        / (double) inRate + 0.5 );
}

QString SApplication::latencyReport() const
{
    const int rate = t3Env_ && t3Env_->getSRate() > 0 ? t3Env_->getSRate() : 48000;
    const offset_t in  = inputLatencyFramesProject();
    const offset_t out = outputLatencyFramesProject();
    auto ms = [rate]( offset_t f ) {
        return QString::number( 1000.0 * (double) f / (double) rate, 'f', 1 );
    };
    return QStringLiteral( "in %1 fr (%2 ms) | out %3 fr (%4 ms) | "
                           "round trip %5 fr (%6 ms)" )
        .arg( (qlonglong) in ).arg( ms( in ) )
        .arg( (qlonglong) out ).arg( ms( out ) )
        .arg( (qlonglong) ( in + out ) ).arg( ms( in + out ) );
}

void SApplication::startMetering()
{
    // A render drives the locator through renderSession_->onPosition, faster than
    // realtime, so metering one would sweep the bars at whatever speed the render
    // happens to run. Recording IS metered: monitoring playback is live.
    if( isRenderingActive() || !meterTimer_ ) return;

    if( !meterClock_.isValid() ) meterClock_.start();
    meterTailTicks_ = METER_TAIL_TICKS;
    emit meterReset();
    if( !meterTimer_->isActive() ) meterTimer_->start();
}

bool SApplication::masterLevel( offset_t pos, twLevelSample &out )
{
    // Re-bind every call rather than on a project-change hook: setTap() no-ops
    // when the component is unchanged and resets the probe when it is not, so a
    // new project / rewired graph is picked up without another lifecycle edge to
    // keep in step.
    masterProbe_.setTap( rootComponent() );
    return masterProbe_.advanceTo( pos, out );
}

bool SApplication::masterLevel( offset_t pos, twLevelSampleSet &out, int wantLanes )
{
    masterProbe_.setTap( rootComponent() );
    return masterProbe_.advanceTo( pos, out, wantLanes );
}

int SApplication::masterChannels()
{
    // The mixer root's declared width IS the project's (SStdMixer takes it from
    // SProject::channels() since B4), so deriving it here cannot drift from what
    // the graph actually produces the way a copied number can — the same reason
    // RenderParams::channels = 0 means "ask the graph".
    std::shared_ptr<twComponent> root = rootComponent();
    const int n = root ? (int) root->getOutputChannels() : 1;
    return n > 0 ? n : 1;
}

void SApplication::pumpMeters()
{
    // A LIVE LANE keeps the meters alive too (design D9): monitoring an input
    // with the transport stopped is exactly the case where a decaying bar would
    // be a lie about a signal that is still there.
    const bool live = isPlaying_ || isRecordingActive()
                      || ( liveMonitor_ && liveMonitor_->active() );

    // THE HEARD POSITION (proposal 60 M11, shell inv. 6): the published
    // locator less the device latency and the backing delay D, through the
    // function the playhead poll calls too. Each meter's probe then reads its
    // tap at pos + path(tap) (M6), which is what is heard at pos.
    const offset_t raw = globalLocatorPos_.load( std::memory_order_relaxed );
    const offset_t pos = heardPositionOf( raw );
    lastMeterFrom_ = raw;
    lastMeterPos_  = pos;

    emit meterTick( pos, meterClock_.elapsed(), live );

    // Keep ticking for a while after the transport stops so the bars can DECAY to
    // the floor. Stopping the moment playback ends would leave them frozen
    // mid-level, which reads as a rendering bug rather than as "stopped".
    if( live ) {
        meterTailTicks_ = METER_TAIL_TICKS;
    } else if( meterTailTicks_ > 0 ) {
        --meterTailTicks_;
    } else if( meterTimer_ ) {
        meterTimer_->stop();
    }
}

// ---------------------------------------------- plugin discovery (08 M2) ----

void SApplication::initPluginRegistry()
{
    audio::twPluginRegistry &reg = audio::pluginRegistry();
    SSettings               &s   = SSettings::instance();

    // NassauDigital (proposal 56 B2, invariant 2): a built-in that lives in a
    // module ABOVE tw_plugins, so the registry is told about it here, by call,
    // before the first scan and before any project can name it — never by a
    // static initializer. Every --test-case run comes through here too.
    audio::registerNassauDigital( reg );
    // ...and its model (Q1): the sampler verbs find a slot's program, and a
    // program is bound to its slot, through two hooks only the shell can
    // install (Q-6: objects/sampler does not depend on objects/track).
    ssamplerwiring::install();

    // The cache lives next to smaragd.ini, not in the sidecar store: the
    // sidecar store keys on a content hash of audio PCM and caps itself with an
    // LRU, which would silently evict the plugin table.
    //
    // The NAME carries the scanner version (twPluginRegistry::cacheFileName),
    // because the config dir is shared by every build this user runs while
    // kScannerVersion is a source constant. Two builds at different versions
    // sharing one file meant each rejected the other's records on every launch.
    //
    // SMARAGD_PLUGIN_CACHE_DIR=<dir> puts the cache THERE instead (QBX-194).
    // The suite gives every qxa case a private config dir (SMARAGD_CONFIG_DIR,
    // main.cpp) so that no case reads or writes another's settings -- but the
    // scan cache is not a setting, and private copies of it would make every
    // case's first run cold-probe every plugin on the machine (the reason
    // QBX-127 gave for NOT redirecting the INI) and finish its startup scan
    // late enough to re-attach inserts mid-case (QBX-302). So the suite points
    // this knob at ONE directory of its own: shared and warm, as it always
    // was, and still never the developer's.
    const QByteArray cacheDirEnv = qgetenv( "SMARAGD_PLUGIN_CACHE_DIR" );
    const QString cacheDir = cacheDirEnv.isEmpty()
        ? s.configDir() : QString::fromLocal8Bit( cacheDirEnv );
    if( !cacheDirEnv.isEmpty() ) QDir().mkpath( cacheDir );
    reg.setCachePath( QDir( cacheDir )
                          .filePath( QString::fromStdString(
                              audio::twPluginRegistry::cacheFileName() ) )
                          .toStdString() );

    // The APP supplies the probe path, so the registry stays dumb and headlessly
    // testable — and on macOS the executable lives inside the .app bundle next
    // to the main binary, which only the app can know.
    const QString probe = QDir( applicationDirPath() ).filePath(
#ifdef Q_OS_WIN
        QStringLiteral( "smaragd_pluginprobe.exe" )
#else
        QStringLiteral( "smaragd_pluginprobe" )
#endif
    );
    if( QFileInfo::exists( probe ) ) {
        reg.setProbeExecutable( probe.toStdString() );
    } else {
        // Not fatal: the registry falls back to probing in-process. That is
        // still safe against a corrupt file, but a plugin that crashes while
        // being instantiated would then take the app with it.
        TW_LOGW( "plugins", "[app] no plugin probe executable at '%s'; plugin "
                 "scanning will run IN-PROCESS, without crash isolation",
                 probe.toUtf8().constData() );
    }

    pushPluginSearchPaths();

    pluginScanTimer_ = new QTimer( this );
    pluginScanTimer_->setInterval( 200 );
    connect( pluginScanTimer_, &QTimer::timeout, this, &SApplication::pumpPluginScan );
    // QBX-302: a scan that finishes after the project loaded re-attaches the
    // inserts it found a plugin for.
    connect( this, &SApplication::pluginScanFinished,
             this, &SApplication::onPluginScanFinished_ );

    if( s.pluginScanOnStartup() ) startPluginScan_( false, /*startup*/ true );
}

void SApplication::pushPluginSearchPaths()
{
    std::vector<std::string> dirs;
    for( const QString &d : SSettings::instance().pluginSearchPaths() ) {
        const QString t = d.trimmed();
        if( !t.isEmpty() ) dirs.push_back( t.toStdString() );
    }
    audio::pluginRegistry().setSearchPaths( std::move( dirs ) );
}

void SApplication::rescanPlugins( bool force )
{
    startPluginScan_( force, /*startup*/ false );
}

void SApplication::startPluginScan_( bool force, bool startup )
{
    // Re-read the list first: the options dialog may have just changed it.
    pushPluginSearchPaths();
    if( !audio::pluginRegistry().rescanAsync( force ) ) return;
    noteScanStarted_( startup );
    if( pluginScanTimer_ ) pluginScanTimer_->start();
}

namespace {
// Every STrack of every root the project holds: the master tree, each
// arrangement, and the lanes a mixer keeps OUTSIDE its child links (its send
// lanes and its master lane). Depth-first, folders included.
void collectTracks( SObject *o, QList<STrack *> &out, QSet<SObject *> &seen )
{
    if( !o || seen.contains( o ) ) return;
    seen.insert( o );
    if( STrack *t = dynamic_cast<STrack *>( o ) ) out.append( t );
    if( SStdMixer *m = dynamic_cast<SStdMixer *>( o ) ) {
        for( STrack *lane : m->sendLanes() ) collectTracks( lane, out, seen );
        collectTracks( m->masterLane(), out, seen );
    }
    for( SLink *lk : o->childLinks() )
        if( lk && lk->getSObject().isLane() ) collectTracks( &lk->getSObject(), out, seen );
}
}  // namespace

int SApplication::reattachLatePlugins( bool announce )
{
    SProject *project = getCurrentProject();
    if( !project ) return 0;

    QList<STrack *> tracks;
    QSet<SObject *> seen;
    // check_root_resolution: master -- EVERY root is walked, the master first and each arrangement below; no slot may be missed
    collectTracks( splacements::rootContainer( project ), tracks, seen );
    for( SObject *root : project->arrangements() ) collectTracks( root, tracks, seen );

    int n = 0;
    for( STrack *t : tracks ) {
        SPluginChain *chain = t->getPluginChain();
        if( !chain ) continue;
        for( int i = 0; i < chain->getSlotCount(); ++i ) {
            SPluginSlot *slot = chain->getSlotAt( i );
            if( slot && slot->reattachIfAvailable() ) {
                ++n;
                TW_LOGI( "plugins", "[app] re-attached '%s' on '%s': the plugin "
                         "became available after the project loaded",
                         slot->getSName().toUtf8().constData(),
                         t->getSName().toUtf8().constData() );
            }
        }
    }
    if( n > 0 && announce ) emit latePluginsReattached( latePluginNotice( n ) );
    return n;
}

QString SApplication::latePluginNotice( int n )
{
    return n == 1
        ? QStringLiteral( "1 plugin insert became available and was re-attached" )
        : QStringLiteral( "%1 plugin inserts became available and were re-attached" )
              .arg( n );
}

void SApplication::simulatePluginScanForTest( bool startup,
                                              const QList<ScannedPluginForTest> &found )
{
    audio::twPluginRegistry &reg = audio::pluginRegistry();
    reg.waitForScan( -1 );
    noteScanStarted_( startup );
    for( const ScannedPluginForTest &f : found ) {
        audio::twPluginDescriptor d;
        d.format = f.format.toStdString();
        d.uid    = f.uid.toStdString();
        d.name   = f.name.toStdString();
        d.vendor = f.vendor.toStdString();
        d.path   = SPluginSlot::resolveModulePath( nullptr, f.path ).toStdString();
        d.io.audioInputs  = (std::uint16_t) f.nIn;
        d.io.audioOutputs = (std::uint16_t) f.nOut;
        d.isInstrument    = f.isInstrument;
        if( f.nIn > 0 )  { d.nInBuses = 1;  d.inBusChannels  = { (std::uint16_t) f.nIn }; }
        if( f.nOut > 0 ) { d.nOutBuses = 1; d.outBusChannels = { (std::uint16_t) f.nOut }; }
        reg.publishScannedForTest( d );
    }
    pumpPluginScan();
}

void SApplication::onPluginScanFinished_()
{
    // The FIRST scan after startup is silent, every later one is announced
    // (convention late-plugin-reattach). Consumed here, so the label never
    // outlives the scan it describes.
    const bool startup = pluginScanIsStartup_;
    pluginScanIsStartup_ = false;

    // Which path judged the modules, and with which probe (QBX-404, convention
    // ship-plugin-probe-on-every-platform). Logged HERE, on the main thread
    // after the scan, rather than where initPluginRegistry() picks the probe:
    // that runs inside SApplication's constructor, before main() sizes the log
    // ring (which clears it) and turns the console on, so a line logged there
    // reaches neither the console nor the log file. This one reaches both, and
    // is what tests/run_install_probe.cmake reads from the INSTALLED app.
    {
        const audio::twPluginRegistry  &reg = audio::pluginRegistry();
        const audio::twPluginScanStats  st  = reg.scanStats();
        const std::string               pe  = reg.probeExecutable();
        TW_LOGI( "plugins", "[app] plugin scan finished: %d module(s) probed out "
                 "of process, %d in process; probe '%s'",
                 st.modulesOutOfProcess, st.modulesInProcess,
                 pe.empty() ? "(none)" : pe.c_str() );
    }

    reattachLatePlugins( /*announce*/ !startup );
}

bool SApplication::isPluginScanActive() const
{
    return audio::pluginRegistry().isScanning();
}

void SApplication::pumpPluginScan()
{
    if( audio::pluginRegistry().isScanning() ) return;
    if( pluginScanTimer_ ) pluginScanTimer_->stop();
    // Emitted from the main thread, which is the whole point of this poll.
    emit pluginScanFinished();
}

QString SApplication::pluginScanStatusText() const
{
    audio::twPluginRegistry  &reg = audio::pluginRegistry();
    const audio::twPluginScanStats st = reg.scanStats();

    if( reg.isScanning() ) {
        return QString( "Scanning %1 module(s)…" ).arg( st.modulesFound );
    }
    if( st.modulesFound == 0 && st.pluginsFound == 0 ) {
        return QString( "%1 plugin(s); no plugin modules found in the "
                        "directories above." )
            .arg( (int) reg.plugins().size() );
    }
    QString txt = QString( "%1 plugin(s) from %2 module(s) — %3 probed, %4 cached" )
        .arg( st.pluginsFound ).arg( st.modulesFound )
        .arg( st.modulesProbed ).arg( st.modulesCached );
    if( st.modulesSkipped > 0 )
        txt += QString( ", %1 skipped (previously failed)" ).arg( st.modulesSkipped );
    if( st.modulesFailed > 0 )
        txt += QString( ", %1 failed" ).arg( st.modulesFailed );
    return txt;
}

offset_t SApplication::getGlobalLocatorPos() const
{
    return globalLocatorPos_.load( std::memory_order_relaxed );
}

#include <QChildEvent>
#include <QEvent>
#include <QWidget>

namespace {

// See the constructor for WHY. This only sets an attribute; it never consumes an
// event, and it deliberately does not care whether the widget has a layout yet.
class SWidgetRectPolicy : public QObject {
public:
    explicit SWidgetRectPolicy( QObject *parent ) : QObject( parent ) {}

    bool eventFilter( QObject *o, QEvent *e ) override
    {
        if( e->type() == QEvent::ChildAdded ) {
            if( QWidget *c = qobject_cast<QWidget *>(
                    static_cast<QChildEvent *>( e )->child() ) )
                c->setAttribute( Qt::WA_LayoutUsesWidgetRect );
        } else if( e->type() == QEvent::Polish ) {
            if( QWidget *w = qobject_cast<QWidget *>( o ) )
                w->setAttribute( Qt::WA_LayoutUsesWidgetRect );
        }
        return false;   // never consume: this is policy, not handling
    }
};

}  // namespace

SApplication::SApplication( int &argc, char **argv )
    : QApplication( argc, argv ),
      actionHistory_( NULL ),
      currentSelectedSLink_( NULL ),
      globalLocatorPos_( 0 ),
      isPlaying_( false ),
      renderSession_( nullptr ),
      currentProject_( NULL ),
      audioRecorder_( nullptr )
{
    setOrganizationName( "Smaragd" );  // check_product_name: allow -- frozen identity key, plan 51 §2
    setApplicationName( "smaragd" );  // check_product_name: allow -- frozen identity key, plan 51 §2
    // The USER-VISIBLE name, and the only one that is meant to change
    // (QBX-137, plan 51). Qt's own property for exactly this distinction, so
    // every call site can read it back without a qbx-specific accessor.
    //
    // MEASURED, because the plan would not take it on trust: setting this
    // changes neither QWidget::windowTitle(), nor QMessageBox's default
    // caption, nor -- the one that matters -- applicationName(). So no
    // QStandardPaths location moves, and the sidecar store and media cache
    // roots above stay exactly where the user's data already is.
    setApplicationDisplayName( QStringLiteral( SMARAGD_PRODUCT_NAME ) );

    // Plan 50 M5. The version Qt reports is the SUITE's, not this component's,
    // because D5 makes the suite version the only user-facing one -- it is what
    // a bug report should quote. smaragd's own version follows in parentheses
    // as the developer/forensics number, and the suite commit identifies the
    // exact pin set. A build that did not come through nassau-suite says
    // "dev (unknown)", which is honest rather than a lie about being a release.
    setApplicationVersion(
        QStringLiteral( NASSAU_SUITE_VERSION )
        + QStringLiteral( " (smaragd " SMARAGD_VERSION ", suite "
                          NASSAU_SUITE_COMMIT ")" ) );

    // QBX-118: EVERY WIDGET LAYS OUT BY ITS OWN RECT, NOT THE STYLE'S LAYOUT
    // ITEM RECT. One line of policy, and it is the difference between the
    // layout gates meaning the same thing on macOS as they do on Windows and
    // the macOS suite being permanently red.
    //
    // Qt lets a style report a "layout item rect" SMALLER than the widget rect,
    // so a control with decorative margins (an Aqua push button's shadow, a
    // slider's groove surround) can be packed as tightly as its visible body
    // rather than its frame. QWidgetItem then reserves the SMALL rect and
    // setGeometry() expands the widget back out to the large one. On the Fusion
    // and Windows styles the two rects are equal and none of this is visible.
    // QMacStyle reports real margins, and the consequences were measured:
    //
    //   mixer strip, macOS, before | item 0 min=20x8 max=20x8  widgetGeom 20x20
    //
    // A 20 px M/S/R button given an 8 px cell. The three buttons landed 12 px
    // apart, overlapping by 8 px each, and `assert-mixer-layout` reported 24-28
    // overlapping pairs with `crushed=0` — nothing was being squeezed, the CELLS
    // were simply too small for the widgets in them. It also silently broke
    // every arrangement promise those tickets gated (`msrColumn`,
    // `msrBesideFader`, `narrowUnderMsr` all read 0 on macOS and 1 on Windows).
    //
    // `Qt::WA_LayoutUsesWidgetRect` is Qt's own documented switch for this, and
    // its documentation names macOS as the reason it exists. Applied
    // UNCONDITIONALLY rather than under Q_OS_MACOS: where the two rects are
    // already equal it changes nothing, and an `#ifdef` here would be two code
    // paths of which only one can ever be gated on a given machine — which is
    // how this discrepancy survived in the first place.
    //
    // Both hooks are needed. Polish is the documented "about to be laid out"
    // moment and is the only one a parentless top-level gets; ChildAdded catches
    // a widget as it is parented, which is before any layout can measure it and
    // covers the scratch widget trees the layout gates build and never show.
    installEventFilter( new SWidgetRectPolicy( this ) );

    // Proposal 33 M1. The one place in the process that is unambiguously the Qt
    // main thread: QApplication's own constructor runs on it by definition.
    // Marking it here — rather than at the first editor call, which would mark
    // whichever thread happened to get there first — is what makes
    // twRtThreadGuard::onMainThread() mean something. It does NOT change the
    // render policy: the main thread may render, and still does.
    twRtThreadGuard::markMainThread();

    singleton_ = this;
    // ~30 Hz playhead poll: the audio thread stores its position lock-free; this
    // main-thread timer turns that into globalLocatorMoved repaints while playing
    // so the realtime thread never touches Qt. Started/stopped by setPlaying().
    locatorTimer_ = new QTimer( this );
    locatorTimer_->setInterval( 33 );
    connect( locatorTimer_, SIGNAL( timeout() ), this, SLOT( pumpLocator() ) );
    // Proposal 34: the metering pump. Same 33 ms as the playhead so meters and
    // playhead stay visually locked, but its OWN timer — see pumpMeters().
    meterTimer_ = new QTimer( this );
    meterTimer_->setInterval( 33 );
    connect( meterTimer_, &QTimer::timeout, this, &SApplication::pumpMeters );
    // Proposal 37 P7b: the MIDI-out pump. Built here, before any project
    // exists, because its enumeration probe port must be the FIRST MidiOutput
    // this process constructs (see SMidiOutPump's constructor). Its own timer
    // only runs between play and stop.
    midiOutPump_.reset( new SMidiOutPump( this ) );
    // The live lane (proposal 21 L1b). A sibling of the MIDI-out pump in every
    // respect that matters: constructed with the app, destroyed FIRST, and the
    // owner of a std::thread whose join must happen on the main thread.
    // The MIDI input ports (proposal 21 L2), BEFORE the live monitor that
    // acquires sinks from them and before any project can arm a track. Its own
    // enumeration probe must also be constructed before any listening port, so
    // that a headless case's `midi-in-event` reaches the port the live lane
    // drains rather than the probe (see SMidiInputHub's constructor).
    midiInputHub_.reset( new SMidiInputHub() );
    // THE PORTS FOLLOW THE DEVICES (QBX-386, shell inv. 95): a port that
    // failed to open, or whose device was unplugged, is re-opened when the
    // device is back, and the armed tracks re-attach by themselves. A POLL on
    // every backend, never a backend notification - WinMM has none, and one
    // mechanism that is gated headless beats three of which two are compiled
    // nowhere this repository's CI runs. Its cost is one port listing.
    midiPortTimer_ = new QTimer( this );
    midiPortTimer_->setInterval( SMidiInputHub::kPollMs );
    connect( midiPortTimer_, &QTimer::timeout, this, &SApplication::pollMidiInputs );
    midiPortTimer_->start();
    // The Nextcloud accounts model (proposal 38 GATE 5b). No ordering
    // dependency on anything around it -- it only touches SSettings (always
    // usable) and SMediaRegistry (a lazily-constructed static) -- but it is
    // constructed here, close to the other machine-local per-app services,
    // rather than lazily on first Options-dialog open, so a project reopened
    // with a saved `sourceId="nextcloud:..."` finds its source already
    // registered.
    mediaAccounts_.reset( new SMediaAccountManager( this ) );
    liveMonitor_.reset( new SLiveMonitor( this ) );
    automationRecorder_.reset( new SAutomationRecorder( this ) );
    // AFTER the monitor: the recorder borrows the monitor's bridge (design D7,
    // one input pump) and must be destroyed BEFORE it, which the reverse
    // construction order in the destructor below gives.
    audioRecorder_.reset( new SAudioRecorder( this ) );
    // The MIDI half of a record start (proposal 21 L4). After the input hub,
    // whose recorder SINKS it acquires, and destroyed before it.
    midiRecorder_.reset( new SMidiRecorder( this ) );
    samplerKeyTaps_.reset( new SSamplerKeyTaps( this ) );
    // QBX-434: after the monitor and the MIDI-out pump it sends through.
    keyAudition_ = new SKeyAudition( this );
    // QBX-274: a NassauDigital asset bounce over a live-owned (armed) track
    // waits for the disarm; the hook asks the monitor built above.
    ssamplerwiring::installLiveOwnership( this );
    // The MASTER's entry, and the active one until a tab says otherwise.
    activeSelectionRoot_ = QString();
    selectionList_ = &selections_[ activeSelectionRoot_ ].list;
    t3Env_ = new tw303aEnvironment;
    t3Env_->setBufferSize( 4096 );
    SAppContext::setInstance( this );        // core modules reach us only via this
    t3Speaker_ = std::make_shared<twSpeaker>( *t3Env_ );
    t3Speaker_->setPlaybackContext( this );   // app services; we outlive the speaker
    t3Speaker_->init();
    actionHistory_ = new SActionHistory( this );

    // QBX-472: the reader the take column asks at an edge move.
    STakeStack::setRevealSilencePolicy( &takeRevealSilencePreferred );

    // THE SOLO SCOPE FOLLOWS THE OPTION, LIVE (QBX-256). One connection for
    // the whole app: the value is per-user, the rule that consumes it is in
    // `app/model`, and the project is where the two meet. The dialog writes
    // the key on Apply/OK and `set-option` writes it from a .qxa, so both
    // arrive here the same way.
    QObject::connect( &SSettings::instance(), &SSettings::changed,
                      this, [this]( const QString &key ) {
                          if( key == QLatin1String( SOpt::SoloScope ) )
                              pushSoloScope();
                          // QBX-260: the policy changes the live SET, not a
                          // property of a member, so planSignature() cannot
                          // see it and the 40 ms pumpEdits() tick will not
                          // republish. refresh() is the one rebuild trigger;
                          // it compares the closure and rewires only on a
                          // difference, so a key written with nothing armed
                          // costs one walk of the lane tree.
                          if( key == QLatin1String( SOpt::MonitorArming ) )
                              liveLanesChanged();
                          // QBX-141 (shell inv. 99): the default monitoring
                          // moves the mode of every Default track at once,
                          // which no action and no model edit announces, so
                          // the same one trigger: refresh() re-derives the
                          // set, and liveLanesMayHaveChanged() tells the
                          // track heads to redraw what their speakers resolve.
                          if( key == QLatin1String( SOpt::DefaultMonitorMode ) )
                              liveLanesChanged();
                      } );

    // Restore the audio output device chosen in a previous session.
    QString devId = SSettings::instance().audioDeviceId();
    if( !devId.isEmpty() ) t3Speaker_->setOutputDevice( devId.toStdString() );

    // If the currently selected INPUT device's channel count is not cached
    // yet — an ASIO driver reports channels=0 from listDevices() alone (no
    // driver loaded to ask it) until something opens it once — probe it here,
    // at startup, rather than leaving the arm button's channel menu showing
    // only "All Channels" until the user happens to visit Options -> Audio.
    // `createAudioInput()` already honours SMARAGD_AUDIO_INPUT_BACKEND, which
    // main.cpp defaults to "null" for a --test-case run, so this is a no-op
    // under the headless suite exactly the way the Options page's own probe
    // is (main/servicesui/src/soptionsdialog.cpp, onAudioInputDeviceSelected).
    QString inDevId = SSettings::instance().audioInputDeviceId();
    if( !inDevId.isEmpty() && inDevId != QStringLiteral( "default" )
            && SSettings::instance().audioInputChannelCount( inDevId ) == 0 ) {
        std::unique_ptr<audio::AudioInput> inProbe = audio::createAudioInput();
        // Rate 0 == "no preference": this probe is counting channels, and
        // asking for a rate would make an ASIO driver SET it (AsioDevice's
        // acquire calls setSampleRate for any non-zero preferredRate).
        if( inProbe && inProbe->openDevice( inDevId.toStdString(), 0 ) == 0 ) {
            // deviceInputChannels(), never getConfig().channels — the latter
            // is the width as OPENED, which on ASIO is one channel until
            // something demands more, and a picker sized from it offers
            // exactly one channel forever.
            const uint32_t inChannels = inProbe->deviceInputChannels();
            if( inChannels > 0 )
                SSettings::instance().setAudioInputChannelCount( inDevId, inChannels );
        }
    }

    // Proposal 27: app-global derived-data sidecar store (content-addressed,
    // safe to delete wholesale). SMARAGD_SIDECAR_DIR=off disables it,
    // =<path> relocates it; default is the per-user cache location.
    QByteArray sidecarDir = qgetenv( "SMARAGD_SIDECAR_DIR" );
    if( sidecarDir != "off" ) {
        QString root = sidecarDir.isEmpty()
            ? QStandardPaths::writableLocation( QStandardPaths::CacheLocation )
                  + "/sidecars"
            : QString::fromLocal8Bit( sidecarDir );
        twSidecarStore::instance().setRoot( root.toStdString() );
    }

    // Plan 59 V0 (QBX-356): the user vault -- where it is and which one it is.
    // SMARAGD_VAULT_DIR=off disables it and =<path> relocates it, in the
    // pattern of the two blocks above; otherwise the INI's vault/path, OPENED
    // and never created here. With nothing configured this touches no file
    // (plan 59 inv. 9), and it never asks: the first-use dialog is for the
    // first thing that NEEDS the vault (SVaultDialog::request), not for start.
    SVault::instance().init();
    // Plan 59 V1 (QBX-357): the vault's per-machine index. It re-binds on
    // SVault::changed(); with no vault it is inert and touches no file. Its
    // startup scan runs from the event loop, never on this stack.
    SVaultIndex::instance().bind();
    // Plan 59 V6 (QBX-358): the work-style preferences follow the vault --
    // its `.prefs/<group>.json` answers before the INI from here on, and a
    // first use copies the INI's values into it once. Bound before anything
    // below reads a preference; main() reads the log and theme keys after
    // this constructor returns. With no vault, nothing changes (inv. 9).
    SSettings::instance().attachVault();
    // Plan 59 V2 (QBX-359): vault references in a project resolve through the
    // index, by hash, before anything downstream sees them.
    SVaultIndex::installResolver();
    // Plan 59 V5 (QBX-362): the media browser's "Vault" source, registered
    // while the index is bound to a vault and absent otherwise (inv. 9). It
    // follows SVault::changed() from here on; owned by the application.
    ( new SVaultMediaSource( this ) )->followVault();

    // Proposal 38 gate 3: the media cache's root and cap, and the two hooks
    // the media layer places through. Before the plugin scan for no reason
    // other than symmetry with the sidecar store above.
    initMediaLayer();

    // Proposal 08 M2: plugin discovery. Last, because it may start a background
    // scan and everything above it must already be in place.
    initPluginRegistry();
}

// Proposal 38 gate 3 (§B.5/§B.6). Two things the media layer cannot do for
// itself, both for the same reason: app/media is app_core.
//
//   * The CACHE ROOT and CAP live next to smaragd.ini and in SOpt, and neither
//     SSettings nor SOpt is visible from app_core -- exactly the shape
//     initPluginRegistry() already uses for the plugin scan cache.
//   * THE PLACEMENT ITSELF. SAddSampleAction is app_objects, one LAYER up from
//     app/media, so nothing there can construct one; no edit to
//     tools/check_layering.py would change that. The shell is the only module
//     that sees both.
void SApplication::initMediaLayer()
{
    SSettings &s = SSettings::instance();
    SMediaCache &cache = SMediaCache::instance();
    cache.setRoot( QDir( s.configDir() ).filePath(
        QStringLiteral( "mediacache" ) ) );
    cache.setCapMB( s.value( SOpt::MediaCacheCapMB,
                             SOpt::def( SOpt::MediaCacheCapMB ) ).toLongLong() );

    smediadrop::setPlacementHook(
        []( SObject *track, const QString &localPath, offset_t timePos ) -> bool {
            SApplication &app = SApplication::app();
            SProject *project = app.getCurrentProject();
            if( !project || !track ) return false;
            // RE-RESOLVED HERE, at completion, from the track's own identity --
            // never from an index-path captured at drop time (§B.5, T18). An
            // empty spelling means the track is no longer in ANY tree, and the
            // only safe answer to that is to place nothing.
            //
            // specOf(), not pathOf( rootContainer() ) (QBX-245/QBX-231): the
            // master answers only for its own tracks, so a drop onto an
            // arrangement's lane came back with an empty path and the drop was
            // silently discarded. The spelling carries the root, and the
            // action is STAMPED with it -- a bare path plus no pathRoot would
            // resolve against the master, which is the same index in a
            // different tree and so an edit that SUCCEEDS on the wrong lane.
            const QString spec = splacements::specOf( project, track );
            if( spec.isEmpty() ) return false;
            const strackpath::QualifiedPath q = strackpath::parseQualified( spec );
            if( q.idx.isEmpty() ) return false;
            SAddSampleAction *add =
                new SAddSampleAction( q.idx, localPath, timePos );
            add->setPathRoot( q.root );
            app.submitAction( add );
            return true;
        } );
}

SApplication::~SApplication()
{
    // Stop and join the scan worker BEFORE anything else goes away: it holds a
    // QProcess and writes the cache, and the registry outlives us (it is a
    // static). stopScan(), not waitForScan(): a scan still walking this
    // machine's installed modules must not hold the process open for minutes,
    // and it must not still be alive (and logging) once static destruction
    // starts -- see plan/STATE.md 2026-08-16. It is BOUNDED and it LOGS when
    // the bound expires, so a worker that will not stop leaves a message here
    // naming the module it was on instead of a silent hang.
    audio::pluginRegistry().stopScan();
    // The MIDI scheduler threads join HERE, on the main thread, while the log
    // sink is still alive - not during static destruction, which is where this
    // repo has already recorded a teardown hang of exactly that shape.
    // The live lane goes first: it stops and JOINS the pump thread and closes
    // the input device, and both of those must happen before the speaker it
    // hands audio to is destroyed.
    samplerKeyTaps_.reset();
    // QBX-434: before the monitor its holds live in.
    delete keyAudition_;
    keyAudition_ = nullptr;
    midiRecorder_.reset();
    audioRecorder_.reset();
    liveMonitor_.reset();
    // AFTER the live monitor: it holds fan-out sinks and a thru route into a
    // scheduler, and both belong to ports this owns.
    midiInputHub_.reset();
    midiOutPump_.reset();
    mediaAccounts_.reset();
    automationRecorder_.reset();
    DTOR_DEL( actionHistory_ );
    t3Speaker_.reset();
    DTOR_DEL( t3Env_ );
    selectionList_ = nullptr;      // owned by selections_, never new'd
}

SActionHistory *SApplication::actionHistory() const
{
    return actionHistory_;
}

void SApplication::markProjectModified()
{
    if( SActionHistory *hist = actionHistory() ) hist->markModified();
}

void SApplication::beginRecordCommit()
{
    // Arms the scope and opens NOTHING. See the header: an empty Qt macro is
    // still a command on the stack, so the macro waits for a first action.
    ++recordCommitDepth_;
}

void SApplication::endRecordCommit()
{
    if( recordCommitDepth_ <= 0 ) return;
    if( --recordCommitDepth_ > 0 ) return;      // an inner scope; keep it open
    if( recordMacroOpen_ ) {
        if( QUndoStack *undo = actionHistory_ ? actionHistory_->undoStack()
                                              : nullptr )
            undo->endMacro();
        recordMacroOpen_ = false;
    }
}

void SApplication::submitAction(SAction *action)
{
    // THE FIRST action of a record press opens the press's macro (QBX-165).
    // Everything after it joins the same step, and a press that submits
    // nothing leaves the stack untouched.
    if( recordCommitDepth_ > 0 && !recordMacroOpen_ ) {
        if( QUndoStack *undo = actionHistory_ ? actionHistory_->undoStack()
                                              : nullptr ) {
            undo->beginMacro( QStringLiteral( "Recording" ) );
            recordMacroOpen_ = true;
        }
    }
    if (actionHistory_) {
        actionHistory_->submit(action);
    }
}

// audio::PlaybackContext: root of the component graph to play (null when no
// project is open). Shared by the speaker, the render path, and monitoring.
std::shared_ptr<twComponent> SApplication::rootComponent()
{
    if (!currentProject_) return nullptr;
    // check_root_resolution: master -- the app's root component IS the master; only it reaches the device
    SObject *root = currentProject_->masterRoot();
    return root ? root->getRootComponent() : nullptr;
}

audio::RenderSession *SApplication::renderSession() const
{
    return renderSession_.get();
}

bool SApplication::isRenderingActive() const
{
    return renderSession_ && renderSession_->isRunning();
}

// Proposal 37 D4 / 4.4 - see the header for WHY and for the call-site rules.
void SApplication::beginRun( offset_t pos )
{
    if( !currentProject_ ) return;
    // check_root_resolution: master -- the transport runs the master
    SObject *root = currentProject_->masterRoot();
    if( !root ) return;

    std::vector<STrack *> tracks;
    sinstruments::collectInstrumentTracks( root, tracks );
    if( tracks.empty() ) return;      // no instrument => no barrier, no cost

    int n = 0;
    for( STrack *tr : tracks ) {
        SPluginSlot *slot = tr->instrumentSlot();
        if( !slot ) continue;
        // ORDER MATTERS (header): forget first, bump second.
        slot->forgetContinuity();
        tr->invalidateRenderPathRange( pos,
                                       std::numeric_limits<offset_t>::max() );
        ++n;
    }
    TW_LOGI( "app", "run barrier at %lld: %d instrument track(s) reset and "
                    "invalidated to the end", (long long) pos, n );
}

bool SApplication::startRender(const audio::RenderParams &params, QString *error)
{
    // Always recreate for reproducibility
    renderSession_ = std::make_unique<audio::RenderSession>();

    if (isPlaying_) {
        t3Speaker_->stopOutput();
        isPlaying_ = false;
    }

    // A RENDER SUSPENDS EVERY LIVE LANE for its duration (proposal 21 D4).
    // Export ignores the split, as in Cubase; the practical requirement is
    // harder than the aesthetic one: `beginRun` below walks instrument tracks
    // and the render's own demands freeze the whole graph, so a live-owned
    // processor would answer silence to both. Suspending BEFORE beginRun is
    // what makes "the barrier never meets a live-owned track" true by order
    // rather than by luck. It comes back afterwards as a FRESH arm.
    if (liveMonitor_) liveMonitor_->suspendForRender();

    // Get the synth output component
    std::shared_ptr<twComponent> synthOutput = rootComponent();
    if (!synthOutput) {
        // Nothing has been paused yet (the scheduler's background lane is
        // paused further down), but the live lane WAS suspended above: undo
        // exactly that, or every live lane stays down until restart (QBX-145).
        resumeLiveAfterRender();
        if (error) *error = QStringLiteral("No synth output component");
        TW_LOGW( "app", "startRender: no synth output component" );
        return false;
    }

    // THE SAMPLER SETTLE (proposal 56 B8, DESIGN §6.1 rule 3): an OFFLINE
    // render starts only when no NassauDigital generation is outstanding. It
    // waits here, synchronously and bounded, installs what it waited for, and
    // runs BEFORE the barrier so the barrier's invalidation covers the
    // installs. A job that does not finish inside the bound refuses the render
    // with the reason (QBX-145): never a render of the older generation
    // pretending to be current. Playback does not settle (see beginRun).
    //
    // PROPOSAL 60 M7 (QBX-412), D8: FIRST publish every root's path latency.
    // The render session publishes only its OWN root, and an asset capture or
    // a sampler bounce reads an ARRANGEMENT's root ahead by that root's
    // published path. A latency change with no edit since (M3: the cache
    // follows a plugin's report with no invalidation) would otherwise leave a
    // capture, or the settle's bounce key, at the old read-ahead. The
    // publication's latencyPublished() recaptures what moved
    // (SCut::onLatencyPublished), and the settle below then keys each bounce
    // with the path just published.
    if (currentProject_) currentProject_->publishLatency();
    {
        QString why;
        if (!ssamplerwiring::settleBeforeRender(currentProject_, &why)) {
            resumeLiveAfterRender();
            if (error) *error = why;
            TW_LOGW( "app", "startRender: render did not start: %s", qPrintable(why) );
            return false;
        }
    }

    // THE RUN BARRIER (proposal 37 D4), on the MAIN thread and BEFORE the
    // render worker exists - so it is ordered ahead of the run's first demand
    // by construction, not by a race we would have to reason about. This is the
    // determinism hole F4: without it, a render started after in-process
    // playback continues the playback run's synth voices and produces different
    // bytes from the same render in a fresh process.
    // The position is the render RANGE start, computed exactly as
    // RenderSession does (llround of the seconds), so the barrier covers the
    // first page the render will ask for.
    {
        const int rate = t3Env_ ? t3Env_->getSRate() : 48000;
        beginRun( (offset_t) std::llround( params.startTimeSec * (double) rate ) );
    }

    // Playhead tracking: the render thread publishes positions through this
    // callback (realtime-safe atomic store; the engine has no app knowledge).
    renderSession_->onPosition = [this](std::uint64_t pos) {
        setGlobalLocatorPosRealtime((offset_t) pos);
    };

    // Proposal 19 dataflow stage 4: the render is a scheduler CONSUMER — it
    // demands watermarks and waits at the edge; the shared worker pool
    // executes the page DAG (bound inputs, serial cursors, dedup). The old
    // render-quiesce pause() must NOT run on this path: pausing the
    // revalidator would gate the very workers the render's demands execute
    // on. Coordination IS the scheduler now (the Inv-3 retirement the
    // proposal anticipated). The pause remains only for the legacy pull path
    // (no revalidator available, e.g. SMARAGD_REVAL_WORKERS=0).
    SProject *proj = currentProject_;
    CaptureRevalidator *sched = proj ? proj->getRevalidator() : nullptr;
    if (sched) {
        renderSession_->setScheduler(sched);
        // Background aspect jobs (preview recomputation etc.) mutate shared
        // component state and made the render NONDETERMINISTIC when they
        // overlapped it (goldens diverged run-to-run). Quiesce THEM for the
        // render's lifetime while the render's own graph demands keep
        // executing on the pool — the background-only variant of the old
        // full pause ("offline renders stay exact").
        sched->pauseBackground();
        renderSession_->onComplete =
            [this, sched](bool /*success*/, const char * /*error*/) {
                sched->resumeBackground();
                // The session thread is Qt-free by contract, so the live lane
                // is re-armed by a QUEUED call that runs on the main thread.
                QMetaObject::invokeMethod( this, "resumeLiveAfterRender",
                                           Qt::QueuedConnection );
            };
    } else if (proj) {
        proj->pauseRevalidation();
        renderSession_->onComplete =
            [this, proj](bool /*success*/, const char * /*error*/) {
                proj->resumeRevalidation();
                QMetaObject::invokeMethod( this, "resumeLiveAfterRender",
                                           Qt::QueuedConnection );
            };
    }

    // Start rendering
    int sampleRate = t3Env_ ? t3Env_->getSRate() : 48000;
    bool started = renderSession_->start(synthOutput, params,
                                         static_cast<std::uint32_t>(sampleRate));
    if (!started) {
        // Render never launched → onComplete will not fire; resume now.
        if (sched) sched->resumeBackground();
        else if (proj) proj->resumeRevalidation();
        resumeLiveAfterRender();
        // ...and SAY so (QBX-145). This used to return void, and the GUI
        // opened a progress dialog for a render that never ran, which sat at
        // "0%" forever (an MP3 export whose writer failed to open).
        const QString why = QString::fromUtf8(renderSession_->errorMessage());
        TW_LOGW( "app", "startRender: render did not start: %s", qPrintable(why) );
        if (error) *error = why;
        return false;
    }
    return true;
}

void SApplication::resumeLiveAfterRender()
{
    if( liveMonitor_ ) liveMonitor_->resumeAfterRender();
}

void SApplication::keyboardNoteOn( int key, int velocity, int channel )
{
    if( audio::KeyboardMidiInput *kb = audio::KeyboardMidiInput::active() )
        kb->noteOn( key, velocity, channel );
}

void SApplication::keyboardNoteOff( int key, int channel )
{
    if( audio::KeyboardMidiInput *kb = audio::KeyboardMidiInput::active() )
        kb->noteOff( key, channel );
}

void SApplication::pollMidiInputs()
{
    if( !midiInputHub_ ) return;
    const SMidiInputHub::PollResult r = midiInputHub_->poll();
    if( !r.changed() ) return;
    if( !r.gone.isEmpty() || !r.back.isEmpty() ) {
        // A port that came back with sinks on it is heard already (they sit on
        // its fan-out); one that was NEVER open has no consumer yet, and the
        // re-attach is what asks for it again. A port that WENT is announced
        // too, so the live lane releases what its device can no longer send
        // the note-offs for and the heads say why.
        liveLanesChanged();
        if( samplerKeyTaps_ ) samplerKeyTaps_->sync();
    }
    emit midiInputPortsChanged();
}

void SApplication::applyOutputDevice( const QString &id )
{
    if( id.isEmpty() || !t3Speaker_ ) return;
    // A genuinely different choice gets its own first chance at the "audio
    // device unavailable" dialog (notifyAudioOutputUnavailable). Applying the
    // SAME device again must not reset it, or a user stuck on a still-broken
    // device could re-trigger the dialog by opening and closing Options with
    // no actual change.
    if( QString::fromStdString( t3Speaker_->outputDevice() ) != id )
        clearAudioOutputFailureNotice();
    t3Speaker_->setOutputDevice( id.toStdString() );
    // The speaker only STORES the id. A device the live lane holds open would
    // otherwise stay the old one until every armed track was disarmed.
    if( liveMonitor_ ) liveMonitor_->outputDeviceChanged();
}

void SApplication::liveLanesChanged()
{
    if( liveMonitor_ ) liveMonitor_->refresh();
    // AFTER the rebuild, never before: a reader that asks the model what is
    // armed must see the state the rebuild acted on, not the one it was about
    // to replace. See the signal's own comment for why it says "may".
    emit liveLanesMayHaveChanged();
}

// PROPOSAL 60 M8 (D12). Every publication, whatever caused it, reaches the
// running engine: a latent plugin inserted while playing moves path(root) as
// surely as a plugin changing its latency. The speaker compares, so an
// unchanged path costs one walk and nothing else. Stopped: no engine, nothing
// to do; the next startOutput() reads the path.
void SApplication::pathLatencyPublished()
{
    if( t3Speaker_ ) t3Speaker_->followPathLatency();
}

void SApplication::pluginLatencyChanged()
{
    if( liveMonitor_ ) liveMonitor_->pluginLatencyChanged();
    emit liveLanesMayHaveChanged();
}

void SApplication::setPlaybackRunning( bool play )
{
    // BEFORE the frozen lane moves (see SLiveMonitor::transportAboutToChange):
    // startOutput() starts the readahead immediately, and a track that monitor
    // Auto is about to release must stop being live-owned first.
    if( liveMonitor_ ) liveMonitor_->transportAboutToChange( play );
    if( !t3Speaker_ ) return;
    if( play ) {
        // fix/loop-behaviour, issue h: re-sync the speaker's cycle state from
        // the project's CURRENT properties, immediately before starting
        // output. SMainWindow::syncCyclePlayback() does the same push on
        // every `Cycle`/`RangeStart`/`RangeEnd`/`RangeValid` property change
        // AND again right before its own Play handler calls startOutput() —
        // but this entry point (every PROGRAMMATIC transport start:
        // toggle-playback, record-start, the count-in/pre-roll preamble) is
        // the ONLY one of the two, and the property-change push alone is not
        // enough: it silently no-ops whenever `getSpeaker()` returns null at
        // the moment the property is set (found via a headless `--test-case`
        // run — cycle-enable followed immediately by toggle-playback left
        // `t3Speaker_`'s cycle atomics at their construction-time false/0/0,
        // so the engine startOutput() is about to create never saw the
        // region at all). A user's real Play BUTTON was never affected, only
        // this programmatic path — but every testkit/record/count-in start
        // goes through exactly this function, so the gap was total for
        // anything not clicked by hand. Read the SAME four properties
        // syncCyclePlayback() reads, in the SAME "cycle && haveRange" shape.
        if( SProject *proj = getCurrentProject() ) {
            const bool cycle = proj->prop( SProjectProps::Cycle, false ).toBool();
            const bool haveRange = proj->prop( SProjectProps::RangeValid, false ).toBool();
            const offset_t start = (offset_t) proj->prop(
                SProjectProps::RangeStart, (qulonglong) 0 ).toULongLong();
            const offset_t end = (offset_t) proj->prop(
                SProjectProps::RangeEnd, (qulonglong) 0 ).toULongLong();
            t3Speaker_->setCycle( cycle && haveRange, start, end );
        }
        // Run barrier immediately before startOutput(), which performs the
        // engine's pre-readahead seekTo(locator) + startReadahead() on THIS
        // thread - so the barrier precedes the readahead's first demand (D4).
        beginRun( getGlobalLocatorPos() );
        // FALL BACK TO NO OUTPUT on a failed open: only claim isPlaying when
        // the device actually started. A caller that flipped isPlaying_
        // regardless is exactly the bug this guards against — the transport
        // would then look like it is running while nothing is being pulled
        // from the graph at all. notifyAudioOutputUnavailable() is a no-op
        // under --test-case, so this reaches no dialog from any testkit
        // action (toggle-playback, recording) — it only logs.
        if( t3Speaker_->startOutput() ) {
            setPlaying( true );
        } else {
            notifyAudioOutputUnavailable();
        }
    } else {
        t3Speaker_->stopOutput();
        setPlaying( false );
    }
}

void SApplication::notifyAudioOutputUnavailable()
{
    TW_LOGW( "ui.shell",
             "audio output device '%s' could not be opened; falling back to "
             "no output (silent)",
             t3Speaker_ ? t3Speaker_->outputDevice().c_str() : "?" );

    // Interactive only (see isTestCaseMode()'s doc comment) and at most once
    // per session per device choice: a user who keeps pressing Play against
    // the same unavailable device must not be nagged on every attempt, and a
    // headless --test-case run must never see a modal nobody can dismiss.
    if( testCaseMode_ || audioDeviceFailureNotified_ ) return;
    audioDeviceFailureNotified_ = true;
    emit audioOutputDeviceFailed();
}

void SApplication::notifyRecordingLanesSkipped( int laneCount,
                                                const QString &firstWhy )
{
    if( laneCount <= 0 ) return;
    TW_LOGW( "ui.shell",
             "%d armed lane(s) did not take the recorded pass: %s",
             laneCount, qPrintable( firstWhy ) );
    // Emitted even under --test-case: the listener writes a status-bar line
    // and blocks nothing. See the header for why this differs from
    // notifyAudioOutputUnavailable.
    emit recordingLanesSkipped( laneCount, firstWhy );
}

void SApplication::notifyTakesLanded( int takeCount, int trackCount,
                                      bool expanded )
{
    if( takeCount <= 0 || trackCount <= 0 ) return;
    // THE LOG LINE IS THE GATE, so its shape is load-bearing: the counts and
    // the word `expanded` / `collapsed` are what takes_auto_expand.qxa matches
    // on, and the status-bar text below is free to be phrased for a human.
    TW_LOGI( "ui.shell",
             "[REC] %d take(s) landed on %d track(s); take lanes %s",
             takeCount, trackCount, expanded ? "expanded" : "left collapsed" );
    emit takesLanded( takeCount, trackCount, expanded );
}

bool SApplication::isRecordingActive() const
{
    return ( audioRecorder_ && audioRecorder_->isActive() )
        || ( midiRecorder_ && midiRecorder_->isActive() );
}


// ------------------------------------------- count-in / pre-roll (21 L5) ---
//
// The reading taken is stated in sapplication.h beside recordPreambleActive().
// In short: the count-in is BEFORE the record position and the pre-roll ROLLS
// into it, and in both cases the take begins AT THE LOCATOR - so neither knob
// can silently move the user's recording.

QString SApplication::recordPreambleState() const
{
    if( preamblePhase_ == 1 && liveMonitor_ )
        return QStringLiteral( "countIn %1" )
                   .arg( (qlonglong) liveMonitor_->countInRemainingFrames() );
    if( preamblePhase_ == 2 )
        return QStringLiteral( "preRoll at %1" ).arg( (qlonglong) preambleTarget_ );
    return QStringLiteral( "off" );
}

// Bars -> frames through THE tempo authority (37 D2), never through a BPM
// double: SLiveMonitor::barFrames() reads the project's twTempoMap, which is
// the same object the click's own grid comes from, so the count-in cannot end
// half a frame off the beat it counted.
static offset_t sBarsToFrames( SLiveMonitor *mon, int bars )
{
    if( !mon || bars <= 0 ) return 0;
    const offset_t bar = mon->barFrames();
    return bar > 0 ? bar * (offset_t) bars : (offset_t) 0;
}

void SApplication::pumpRecordPreamble()
{
    if( preamblePhase_ == 0 ) { if( preambleTimer_ ) preambleTimer_->stop(); return; }

    // THE WATCHDOG. A device that refused to open (or a live lane the master
    // shape refused) delivers no frames at all, and a count-in measured in
    // delivered frames would then never end. Past the deadline the take starts
    // anyway: a missing preamble is a nuisance, a transport that never starts
    // is a hang.
    const bool expired = preambleClock_.isValid()
                         && preambleClock_.elapsed() > preambleDeadlineMs_;

    if( preamblePhase_ == 1 ) {
        const offset_t left = liveMonitor_ ? liveMonitor_->countInRemainingFrames()
                                           : (offset_t) 0;
        if( left > 0 && !expired ) return;
        if( expired )
            TW_LOGW( "shell", "[TRANSPORT] count-in watchdog fired with %lld "
                              "frames to go; starting the take anyway",
                     (long long) left );
        const int preRollBars = SSettings::instance()
                                    .value( SOpt::PreRollBars,
                                            SOpt::def( SOpt::PreRollBars ) ).toInt();
        const offset_t preRoll = sBarsToFrames( liveMonitor_.get(), preRollBars );
        if( preRoll > 0 ) {
            beginPreRoll_( preRoll );
            return;
        }
        finishRecordPreamble_();
        return;
    }

    // PHASE 2, the pre-roll: the transport is rolling from `locator - N bars`
    // and the take begins when the PUBLISHED playhead reaches the locator.
    // Published rather than heard, deliberately: the recorder's own conversion
    // is what turns the button press into a placement, and asking for the heard
    // frame here would apply the output latency twice.
    if( !expired && getGlobalLocatorPos() < preambleTarget_ ) return;
    if( expired )
        TW_LOGW( "shell", "[TRANSPORT] pre-roll watchdog fired at %lld (target "
                          "%lld); starting the take anyway",
                 (long long) getGlobalLocatorPos(), (long long) preambleTarget_ );
    finishRecordPreamble_();
}

void SApplication::beginPreRoll_( offset_t preRoll )
{
    preamblePhase_ = 2;
    if( liveMonitor_ ) liveMonitor_->endCountIn();
    offset_t from = preambleTarget_ - preRoll;
    if( from < 0 ) from = 0;
    setGlobalLocatorPos( from );
    TW_LOGI( "shell", "[TRANSPORT] pre-roll: rolling from %lld to the record "
                      "position %lld",
             (long long) from, (long long) preambleTarget_ );
    if( !isPlaying_ ) setPlaybackRunning( true );
}

void SApplication::finishRecordPreamble_()
{
    const int phase = preamblePhase_;
    preamblePhase_ = 0;
    if( preambleTimer_ ) preambleTimer_->stop();
    // The locator goes back to the record position for a COUNT-IN (the playhead
    // never moved, but a seek in between must not be silently honoured) and
    // stays where the roll put it for a PRE-ROLL, which is already there.
    if( phase == 1 ) setGlobalLocatorPos( preambleTarget_ );
    // THE CLICK STOPS FIRST, THE LANE LAST. Both orders matter and both were
    // paid for by a failing gate - SLiveMonitor::muteCountIn() has the two
    // reasons written out.
    if( liveMonitor_ ) liveMonitor_->muteCountIn();
    startRecordingNow_();
    if( liveMonitor_ ) liveMonitor_->endCountIn();
}

void SApplication::cancelRecordPreamble()
{
    if( preamblePhase_ == 0 ) return;
    preamblePhase_ = 0;
    if( preambleTimer_ ) preambleTimer_->stop();
    if( liveMonitor_ ) liveMonitor_->endCountIn();
    // Nothing was recorded, so what the preamble collected is dropped rather
    // than carried into whatever take comes next (QBX-213).
    if( midiRecorder_ ) midiRecorder_->cancelPreCapture();
}

// THE ENTRY POINT for a record start, and since proposal 21 L5 it has a
// PREAMBLE in front of it: a count-in and / or a pre-roll, either of which
// defers the actual take to `startRecordingNow_()` from `pumpRecordPreamble()`.
// The reading taken for both is stated in sapplication.h.
bool SApplication::startRecording()
{
    // A PREAMBLE ALREADY IN FLIGHT owns this start. Without this guard a second
    // press during a count-in would begin the take immediately AND leave the
    // poll to begin it a second time when the click ran out.
    if( preamblePhase_ != 0 ) return true;

    // A new press: what the last take's recorders did no longer describes
    // this one (recordingError() must not report a take that has not begun).
    audioInTake_ = false;
    midiInTake_  = false;

    // COUNT-IN / PRE-ROLL (proposal 21 L5). Only from a STOPPED transport:
    // punching in while the tape is rolling has no count-in in any DAW, and a
    // pre-roll would mean seeking backwards under a running take.
    if( !isPlaying_ ) {
        const int countInBars = SSettings::instance()
                                    .value( SOpt::CountInBars,
                                            SOpt::def( SOpt::CountInBars ) ).toInt();
        const int preRollBars = SSettings::instance()
                                    .value( SOpt::PreRollBars,
                                            SOpt::def( SOpt::PreRollBars ) ).toInt();
        const offset_t countIn = sBarsToFrames( liveMonitor_.get(), countInBars );
        const offset_t preRoll = sBarsToFrames( liveMonitor_.get(), preRollBars );
        if( countIn > 0 || preRoll > 0 ) {
            preambleTarget_ = getGlobalLocatorPos();
            preambleClock_.restart();
            // Twice the preamble plus two seconds: long enough that a healthy
            // but slow device finishes, short enough that a dead one does not
            // hang the transport.
            const double rate = ( t3Env_ && t3Env_->getSRate() > 0 )
                                    ? t3Env_->getSRate() : 48000.0;
            preambleDeadlineMs_ =
                (qint64) ( 2000.0 + 2000.0 * (double) ( countIn + preRoll ) / rate );
            if( !preambleTimer_ ) {
                preambleTimer_ = new QTimer( this );
                preambleTimer_->setInterval( 5 );
                connect( preambleTimer_, &QTimer::timeout, this,
                         &SApplication::pumpRecordPreamble );
            }
            preambleTimer_->start();
            // THE MIDI RECORDER STARTS CAPTURING NOW, N BARS BEFORE ITS OWN
            // start() (QBX-213). The record GESTURE is here; the take is at
            // the far end of the preamble, and a note played to the count-in
            // click falls in between. Before this it was lost twice over -
            // never captured on the first take of a session (no recorder sink
            // existed yet) and captured-then-drained on every later one - and
            // the user saw their first note missing from the take.
            //
            // It does NOT make the recorder active: isRecordingActive(), the
            // monitor state and the transport edge are all untouched until
            // startRecordingNow_(). This is a buffer filling.
            if( midiRecorder_ ) midiRecorder_->beginPreCapture();
            if( countIn > 0 ) {
                preamblePhase_ = 1;
                TW_LOGI( "shell", "[TRANSPORT] count-in: %d bar(s) = %lld frames "
                                  "before the record position %lld",
                         countInBars, (long long) countIn,
                         (long long) preambleTarget_ );
                if( liveMonitor_ ) liveMonitor_->beginCountIn( countIn );
                // SPEND THE COUNT-IN PRIMING THE FROZEN LANE.
                //
                // A count-in is dead time of known length in front of a start
                // position that is already known, and without this the whole
                // readahead is built AFTER it - so the click counts the bars
                // in and the music then arrives late by however long the
                // graph takes to freeze `AudioEngine::primingFrames()`
                // (measured at ~2.3 s on a real project, and reported as a
                // deal-breaker: the click promises a tempo the music does not
                // keep). The warm-up is the readahead's own work, done during
                // the click instead of after it.
                //
                // The position warmed is the one the TRANSPORT will start
                // from, which is the pre-roll's own start when a pre-roll
                // follows the count-in and the record position otherwise -
                // NOT necessarily preambleTarget_.
                if( t3Speaker_ )
                    t3Speaker_->warmFrozenLane(
                        preRoll > 0 ? std::max<offset_t>( preambleTarget_ - preRoll, 0 )
                                    : preambleTarget_ );
            } else {
                beginPreRoll_( preRoll );
            }
            return true;
        }
    }
    return startRecordingNow_();
}

// Everything a record start MEANS lives in the two recorders: the audio half in
// SAudioRecorder (proposal 21 L3b) - the transport edge through
// setPlaybackRunning(), the capture segment on the app's ONE input pump, the
// growing clip, the placement conversion, the one-macro commit - and the MIDI
// half in SMidiRecorder (L4).
//
// THE MIDI RECORDER GOES FIRST AND DOES NOT TOUCH THE TRANSPORT. Two reasons,
// both load-bearing: monitor AUTO is "input while stopped OR RECORDING" (design
// D9), so isRecordingActive() has to be true BEFORE the live plan is rebuilt by
// the transport edge; and the audio recorder owns that edge whenever it has a
// take of its own, so only a MIDI-ONLY run starts the transport here.
bool SApplication::startRecordingNow_()
{
    const bool midiOk  = midiRecorder_  ? midiRecorder_->start()  : false;
    const bool audioOk = audioRecorder_ ? audioRecorder_->start() : false;
    midiOwnsTransport_ = ( midiOk && !audioOk );
    audioInTake_ = audioOk;
    midiInTake_  = midiOk;
    if( midiOk ) midiTakeClock_.start();
    if( !midiOk && !audioOk ) return false;
    if( midiOwnsTransport_ ) {
        setRecordingStartFrame( midiRecorder_->recordStartFrame() );
        if( !isPlaying_ ) setPlaybackRunning( true );
        else              liveLanesChanged();
    }
    return true;
}

double SApplication::recordedSeconds() const
{
    if( audioInTake_ && audioRecorder_ && audioRecorder_->isActive() )
        return audioRecorder_->recordedSeconds();
    if( midiInTake_ && midiRecorder_ && midiRecorder_->isActive()
        && midiTakeClock_.isValid() )
        return midiTakeClock_.elapsed() / 1000.0;
    return 0.0;
}

QString SApplication::recordingError() const
{
    if( audioInTake_ && audioRecorder_ && !audioRecorder_->errorMessage().isEmpty() )
        return audioRecorder_->errorMessage();
    if( midiInTake_ && midiRecorder_ && !midiRecorder_->errorMessage().isEmpty() )
        return midiRecorder_->errorMessage();
    return QString();
}

QString SApplication::recordRefusal() const
{
    const QString a = audioRecorder_ ? audioRecorder_->errorMessage() : QString();
    const QString m = midiRecorder_ ? midiRecorder_->errorMessage() : QString();
    // The two recorders' own words for "nothing was armed for me".
    const bool aReal = !a.isEmpty() && a != QLatin1String( "no armed tracks" );
    const bool mReal = !m.isEmpty() && m != QLatin1String( "no armed MIDI tracks" );
    if( aReal && mReal ) return a + QStringLiteral( "; " ) + m;
    if( aReal ) return a;
    if( mReal ) return m;
    return a.isEmpty() ? ( m.isEmpty() ? QStringLiteral( "no armed tracks" ) : m )
                       : a;
}

void SApplication::notifyRecordedIntoArrangements( const QStringList &roots )
{
    if( roots.isEmpty() ) return;
    QStringList quoted;
    for( const QString &r : roots ) quoted << QStringLiteral( "'%1'" ).arg( r );
    const QString msg =
        QStringLiteral( "recorded into %1; disarm to hear it in the master" )
            .arg( quoted.join( QStringLiteral( ", " ) ) );
    // THE LOG LINE IS THE GATE (arr_record_held), as for takesLanded.
    TW_LOGI( "ui.shell", "[REC] %s", qPrintable( msg ) );
    emit recordedIntoArrangements( msg );
}

void SApplication::recorderPunchedOut()
{
    // The press ends with its LAST half (QBX-190). A half that is still
    // capturing will call here itself when it reaches the out point; a user's
    // stop before that goes through stopRecording() directly and commits the
    // pending half with it.
    if( isRecordingActive() ) {
        TW_LOGI( "shell", "[REC] punch-out: one half ended, the press waits "
                          "for the other" );
        return;
    }
    stopRecording();
}

void SApplication::stopRecording()
{
    // A preamble in flight is CANCELLED rather than stopped: nothing has been
    // recorded, so there is nothing to commit and nothing to undo.
    if( preamblePhase_ != 0 ) {
        cancelRecordPreamble();
        return;
    }
    // The MIDI recorder stops FIRST, while the transport is still running:
    // every host time it captured is mapped through the playhead clock's
    // anchor, and that anchor is only valid while the RT thread is publishing
    // (SPlayheadClock). The audio recorder's stop() is what ends the transport
    // when the take had an audio half.
    //
    // A half that ended ITSELF at the punch-out (QBX-190) arrives here PENDING:
    // its capture is over and its stop() only commits. That is how a punched
    // press reaches this function - recorderPunchedOut(), once the last half
    // has ended - and what keeps it one step.
    const bool wasMidiOnly = midiOwnsTransport_;
    const offset_t midiStart =
        midiRecorder_ ? midiRecorder_->recordStartFrame() : (offset_t) 0;
    // ONE UNDO STEP FOR THE PRESS (plan 53 §5.4, QBX-165), around BOTH
    // recorders. Each used to open its own macro, so a project with an armed
    // audio track and an armed MIDI track cost two undos -- and the count
    // varied with what was captured, because the audio recorder returns before
    // its macro when it has nothing placeable.
    beginRecordCommit();
    if( midiRecorder_ ) midiRecorder_->stop();
    if( audioRecorder_ ) audioRecorder_->stop();
    endRecordCommit();
    // Proposal 58 answer 11: the arrangements this press recorded into, once.
    // The recorders leave every arm as it was, so each of them is still held.
    {
        QStringList into;
        if( midiRecorder_ ) into = midiRecorder_->lastArrangements();
        if( audioRecorder_ )
            for( const QString &r : audioRecorder_->lastArrangements() )
                if( !into.contains( r ) ) into.append( r );
        std::sort( into.begin(), into.end() );
        // ...that are HELD: only of those is "the master hears it after the
        // disarm" true (QBX-283 holds a placement whose content hears a
        // live-owned track; an armed track that is not monitored owns nothing).
        QStringList heldInto;
        for( const QString &r : into )
            if( srecroots::held( currentProject_, r ) ) heldInto.append( r );
        notifyRecordedIntoArrangements( heldInto );
    }
    if( wasMidiOnly ) {
        midiOwnsTransport_ = false;
        if( isPlaying_ ) setPlaybackRunning( false );
        // Line the playhead up with what was just placed (it advanced during
        // the take), exactly as SAudioRecorder::stop() does for its own.
        setGlobalLocatorPos( midiStart );
    }
}


void SApplication::setSelectionFromPaths(const QList<QList<int>> &paths)
{
    clearSelection();
    addSelectionFromPaths(paths);
}

void SApplication::setSelectionFromPathsFor(const QList<QList<int>> &paths,
                                            const QString &root)
{
    clearSelection( root );
    SSelectionManager mgr;
    SSelectionList links = mgr.pathsToLinks( paths, currentProject_, root );
    for( SLink *link : links ) {
        if( link ) addSelectedSLink( link, root );
    }
}

QList<QList<int>> SApplication::getCurrentSelectionPathsFor(const QString &root) const
{
    SSelectionManager mgr;
    return mgr.linksToPaths( selectionListFor( root ), currentProject_, root );
}

void SApplication::addSelectionFromPaths(const QList<QList<int>> &paths)
{
    SSelectionManager mgr;
    SSelectionList addedLinks = mgr.pathsToLinks(paths, currentProject_);
    for (SLink *link : addedLinks) {
        if (link && !isSLinkSelected(link)) {
            addSelectedSLink(link);
        }
    }
}

void SApplication::removeSelectionFromPaths(const QList<QList<int>> &paths)
{
    SSelectionManager mgr;
    SSelectionList removedLinks = mgr.pathsToLinks(paths, currentProject_);
    for (SLink *link : removedLinks) {
        if (link && isSLinkSelected(link)) {
            unselectSLink(link);
        }
    }
}

void SApplication::toggleSelectionFromPaths(const QList<QList<int>> &paths)
{
    SSelectionManager mgr;
    SSelectionList toggleLinks = mgr.pathsToLinks(paths, currentProject_);
    for (SLink *link : toggleLinks) {
        if (link) {
            if (isSLinkSelected(link)) {
                unselectSLink(link);
            } else {
                addSelectedSLink(link);
            }
        }
    }
}

// toggle-selection's root-carrying form (QBX-328). The paths resolve in
// `root` and the links toggle in `root`'s OWN list: the bare form above
// resolves against the master and toggles in the ACTIVE list, so a toggle
// over "Drums:1,0" driven from the master tab toggled the master's own 1,0.
void SApplication::toggleSelectionFromPathsFor(const QList<QList<int>> &paths,
                                               const QString &root)
{
    SSelectionManager mgr;
    const SSelectionList links = mgr.pathsToLinks( paths, currentProject_, root );
    for( SLink *link : links ) {
        if( !link ) continue;
        if( selectionListFor( root ).contains( link ) ) unselectSLink( link, root );
        else                                             addSelectedSLink( link, root );
    }
}

// add-to-selection / remove-from-selection's root-carrying forms (QBX-334),
// the same rule as toggleSelectionFromPathsFor above: resolve in `root`, edit
// `root`'s OWN list. The bare forms resolve against the master and edit the
// ACTIVE list, so an add of "Drums:1,0" from the master tab selected the
// master's own 1,0.
void SApplication::addSelectionFromPathsFor(const QList<QList<int>> &paths,
                                            const QString &root)
{
    SSelectionManager mgr;
    const SSelectionList links = mgr.pathsToLinks( paths, currentProject_, root );
    for( SLink *link : links ) {
        if( link && !selectionListFor( root ).contains( link ) )
            addSelectedSLink( link, root );
    }
}

void SApplication::removeSelectionFromPathsFor(const QList<QList<int>> &paths,
                                               const QString &root)
{
    SSelectionManager mgr;
    const SSelectionList links = mgr.pathsToLinks( paths, currentProject_, root );
    for( SLink *link : links ) {
        if( link && selectionListFor( root ).contains( link ) )
            unselectSLink( link, root );
    }
}

QList<QList<int>> SApplication::getCurrentSelectionPaths() const
{
    SSelectionManager mgr;
    return mgr.linksToPaths(*selectionList_, currentProject_);
}

// THE ROOT THAT HOLDS THE CLIP (QBX-328), the same rule a widget follows for a
// track (QBX-231/245): specOf() qualifies the clip's path with whichever root
// reaches it, and the qualifier becomes the action's pathRoot_, so the action
// -- and the inverse that inherits its root -- resolve in that root and edit
// that root's list. Mapping against the master, as these did before, gave an
// arrangement clip the EMPTY path, which set-selection accepted as valid: a
// click in an arrangement tab selected nothing there and CLEARED the master's
// selection. False, submitting nothing, when no root reaches the clip.
static bool clipSelectionSpec_( SProject *project, SLink *link,
                                QList<QList<int>> &paths, QString &root )
{
    paths.clear();
    root.clear();
    if( !project || !link ) return false;
    const QString spec = splacements::specOf( project, &link->getSObject() );
    if( spec.isEmpty() ) return false;
    const strackpath::QualifiedPath q = strackpath::parseQualified( spec );
    if( q.idx.isEmpty() ) return false;
    root = q.root;
    paths << q.idx;
    return true;
}

void SApplication::submitSetSelectionAction(SLink *link)
{
    QList<QList<int>> paths;
    QString root;
    if( !clipSelectionSpec_( currentProject_, link, paths, root ) ) return;
    SAction *action = new SSetSelectionAction(paths);
    action->setPathRoot( root );
    submitAction(action);
}

void SApplication::submitAddSelectionAction(SLink *link)
{
    if (!link) return;
    SSelectionManager mgr;
    QList<QList<int>> paths = mgr.linksToPaths({link}, currentProject_);
    SAction *action = new SAddToSelectionAction(paths);
    submitAction(action);
}

void SApplication::submitToggleSelectionAction(SLink *link)
{
    QList<QList<int>> paths;
    QString root;
    if( !clipSelectionSpec_( currentProject_, link, paths, root ) ) return;
    SAction *action = new SToggleSelectionAction(paths);
    action->setPathRoot( root );
    submitAction(action);
}

void SApplication::submitClearSelectionAction()
{
    SAction *action = new SClearSelectionAction();
    submitAction(action);
}

void SApplication::setTestOutputDir(const QString &path)
{
    testOutputDir_ = path;
}

QString SApplication::testOutputDir() const
{
    return testOutputDir_;
}

bool SApplication::ensureOutputDirExists() const
{
    if (testOutputDir_.isEmpty()) {
        return false;
    }

    QDir dir(testOutputDir_);
    if (dir.exists()) {
        return true;
    }

    return dir.mkpath(".");
}
