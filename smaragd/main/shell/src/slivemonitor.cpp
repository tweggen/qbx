#include "app/shell/slivemonitor.h"

#include "app/objects/cut/scut.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

#include <QPointer>
#include <QStringList>
#include <QTimer>

#include "app/model/slink.h"
#include "app/model/sproject.h"
#include "app/model/sprojectprops.h"
#include "app/servicesui/soptions.h"
#include "app/objects/mixer/sstdmixer.h"
#include "app/objects/track/spluginchain.h"
#include "app/objects/track/spluginslot.h"
#include "app/objects/track/strack.h"
#include "app/shell/sapplication.h"
#include "app/shell/smidiinputhub.h"
#include "app/shell/smidioutpump.h"
#include "app/shell/sliveinputsource.h"
#include "app/shell/ssettings.h"
#include "tw/core/twlog.h"
#include "tw/devices/audio_input.h"
#include "tw/record/capture_bridge.h"
#include "tw/graph/twcomponent.h"
#include "tw/mix/twmixer.h"
#include "tw/mix/twrewire.h"
#include "tw/mix/twtrackmix.h"
#include "tw/plugins/twpluginchain.h"
#include "tw/pages/tw_output_page.h"
#include "tw/devices/midi_out_scheduler.h"
#include "tw/playback/twliveeventclock.h"
#include "tw/playback/twlivepump.h"
#include "tw/playback/twlivetail.h"
#include "tw/playback/twspeaker.h"
#include "tw/plugins/twpluginslotproc.h"
#include "tw/schedule/capture_revalidator.h"

namespace {

// The frozen-input roots of a plan, de-duplicated. One demand handle per root
// is design D3's rule; two folders sharing a child would otherwise get two.
std::vector<std::shared_ptr<twComponent> >
frozenRootsOf( const std::shared_ptr<const twLivePlan> &plan )
{
    std::vector<std::shared_ptr<twComponent> > out;
    if( !plan ) return out;
    for( const twLiveTrackPlan &t : plan->tracks )
        for( const std::shared_ptr<twComponent> &c : t.frozenInputs )
            if( c && std::find( out.begin(), out.end(), c ) == out.end() )
                out.push_back( c );
    return out;
}

// QBX-260's policy, read where every other per-user option this file consults
// is read, and converted in ONE place so the two computeClosure call sites
// cannot disagree about what the INI says. An unrecognised value is
// `armed-only`, the default (SOpt::MonitorArming).
// PROPOSAL 60 M10 (D3, D15): the constrain switch, read where every other
// per-user option this file consults is read. Off by default.
bool constrainDelayCompensationOption()
{
    return SSettings::instance()
        .value( SOpt::ConstrainDelayCompensation,
                SOpt::def( SOpt::ConstrainDelayCompensation ) )
        .toBool();
}

sliveplan::MonitorArming monitorArmingOption()
{
    const QString v = SSettings::instance()
        .value( SOpt::MonitorArming, SOpt::def( SOpt::MonitorArming ) )
        .toString();
    return v == QLatin1String( "any" ) ? sliveplan::MonitorArming::Any
                                       : sliveplan::MonitorArming::ArmedOnly;
}

}  // namespace

// QBX-141: THE ONE READER of the per-user default monitoring. Every place
// that resolves a Default track -- the live closure below, the track head's
// speaker and menu, the testkit -- asks here, so none of them parses the
// stored string and two of them cannot disagree about what the INI (or the
// vault) says. An unrecognised value is `auto`, the option's default.
STrack::MonitorMode SLiveMonitor::defaultMonitorMode()
{
    const QString v = SSettings::instance()
        .value( SOpt::DefaultMonitorMode, SOpt::def( SOpt::DefaultMonitorMode ) )
        .toString();
    if( v == QLatin1String( "on" ) )  return STrack::MonitorMode::On;
    if( v == QLatin1String( "off" ) ) return STrack::MonitorMode::Off;
    return STrack::MonitorMode::Auto;
}

// QBX-451's test seam (setArmInterleaveForTest). Complete before the
// destructor, which disarms one left armed.
struct SLiveMonitor::ArmInterleaveSeam {
    bool             armed  = false;
    bool             replan = false;
    bool             retry  = false;   // QBX-477: a verify hold, no pause
    QPointer<STrack> track;
    offset_t         pos    = 0;
    std::shared_ptr<CaptureRevalidator::GraphDemand> demand;
    // The witness, read and reset by armInterleaveReportForTest().
    int           fired       = 0;
    bool          completed   = false;
    int           notProduced = -1;
    std::uint64_t refusals    = 0;
    std::int64_t  skips       = -1;  // QBX-477: retiredRefetchSkips while it ran
};

SLiveMonitor::SLiveMonitor( SApplication *app )
    : QObject( app ), app_( app )
{
    // QBX-437: the tail is POLLED - it ends when the re-summed root page is
    // being served (checkDisarmTail_), not after a fixed time.
    disarmTimer_ = new QTimer( this );
    disarmTimer_->setSingleShot( false );
    disarmTimer_->setInterval( kDisarmPollMs );
    connect( disarmTimer_, &QTimer::timeout, this, &SLiveMonitor::checkDisarmTail_ );

    demandTimer_ = new QTimer( this );
    demandTimer_->setInterval( kDemandTickMs );
    connect( demandTimer_, &QTimer::timeout, this, &SLiveMonitor::pumpDemands );
    connect( demandTimer_, &QTimer::timeout, this, &SLiveMonitor::pumpEdits );
    // QBX-387: an output device picked while the frozen lane held the device
    // lands as soon as nothing does. transportChanged() asks at the stop; the
    // tick is the belt for every other way the hold can end.
    connect( demandTimer_, &QTimer::timeout, this,
             [this]() { reconcileOutputDevice_( false ); } );
    // QBX-465: and a deferred input channel set, on the same terms.
    connect( demandTimer_, &QTimer::timeout, this,
             [this]() { reconcileInputChannels_(); } );
}

SLiveMonitor::~SLiveMonitor()
{
    // The pump is a std::thread. Joining it HERE, on the main thread and while
    // the log sink is alive, is the same discipline SMidiOutPump's scheduler
    // threads follow -- a join during static destruction is the deadlock this
    // project has already paid for once.
    armInterleaveReportForTest( nullptr );   // a seam left armed resumes the graph
    stopPump();
    detachLiveEvents( current_ );
    detachLiveEvents( departing_ );
    setClosureOwned( current_, false );
    setClosureOwned( departing_, false );
    bridgeHolds_ = 0;
    closeBridge();
    if( liveOpened_ ) {
        if( std::shared_ptr<twSpeaker> spk = app_ ? app_->getSpeaker()
                                                  : std::shared_ptr<twSpeaker>() )
            spk->closeLive();
        liveOpened_ = false;
    }
}

// --- helpers ----------------------------------------------------------------

SStdMixer *SLiveMonitor::rootMixer() const
{
    SProject *p = app_ ? app_->getCurrentProject() : nullptr;
    // check_root_resolution: master -- the live monitor taps the master mixer's rewire
    return p ? dynamic_cast<SStdMixer *>( p->masterRoot() ) : nullptr;
}

std::vector<std::pair<QString, SStdMixer *> > SLiveMonitor::arrangementMixers() const
{
    std::vector<std::pair<QString, SStdMixer *> > out;
    SProject *p = app_ ? app_->getCurrentProject() : nullptr;
    if( !p ) return out;
    QList<QString> names = p->arrangementNames();
    std::sort( names.begin(), names.end() );
    for( const QString &n : names )
        if( SStdMixer *m = dynamic_cast<SStdMixer *>( p->arrangement( n ) ) )
            out.emplace_back( n, m );
    return out;
}

SLiveClosure SLiveMonitor::computeLiveClosure( bool playing, bool recording ) const
{
    // THE MASTER FIRST, then every arrangement root (QBX-286). Each root is
    // walked on its own, so a MIDI track's consumer, a folder's members and a
    // skip reason are that root's - and an arrangement's members never meet
    // the master's folders.
    const STrack::MonitorMode userDefault = defaultMonitorMode();
    // QBX-434: the keyboard audition's holds, asked of every root alike.
    SLiveClosure out = sliveplan::computeClosure(
        rootMixer(), playing, recording, monitorArmingOption(), userDefault,
        auditionHolds_ );
    for( const auto &a : arrangementMixers() )
        sliveplan::mergeArrangement(
            out, a.second, a.first,
            sliveplan::computeClosure( a.second, playing, recording,
                                       monitorArmingOption(), userDefault,
                                       auditionHolds_ ) );
    return out;
}

std::uint64_t SLiveMonitor::rootEpoch() const
{
    SStdMixer *m = rootMixer();
    if( !m ) return 0;
    const std::shared_ptr<twRewire> r = m->masterRewireComponent();
    return r ? r->contentEpochNow() : 0;
}

// QBX-521 (shell inv. 97 item 3 (g) as amended): THE ARM WINDOW'S FLUX. A
// plan republished on the playing timeline (refresh()'s fast path - a
// latency, a fader, a transport edge - or a seek) gates its entries on the
// root's epoch, and inside a top-level arm's re-freeze window that epoch is
// at least the arm's: the root page the RT serves is older, still HOLDS the
// arriving members, and the gate refuses. With no flux it refused the whole
// entry - every member that stays was silent until the arm's page landed.
// So such a republish carries, as its flux, every top-level member whose arm
// page the RT has not served yet: the refusal then takes only them (the page
// in hand has them), and the members that stay are summed throughout.
std::vector<const STrack *> SLiveMonitor::armWindowFlux_()
{
    std::vector<const STrack *> flux;
    std::shared_ptr<twSpeaker> spk = app_ ? app_->getSpeaker() : nullptr;
    if( !spk ) return flux;
    const std::uint64_t served = spk->liveRing().servedRootEpoch();
    for( const STrack *t : current_.topLevel ) {
        auto it = armEpochOf_.find( t );
        if( it != armEpochOf_.end() && it->second > served ) flux.push_back( t );
    }
    if( !flux.empty() ) ++armWindowCarries_;
    return flux;
}

void SLiveMonitor::applyExclusion( const SLiveClosure &affected )
{
    SStdMixer *m = rootMixer();
    if( !m ) return;
    // ONE top-down pass, exactly as a solo flip gets: the mixer nulls a
    // top-level member's plug, a folder setClipMuted's a nested one. Then the
    // whole render chain is staled -- rewiring only changes what FUTURE
    // freezes produce, and the pages already frozen still contain (or still
    // lack) the track (the mute precedent, sstdmixer.cpp).
    m->applyAudibility();
    // ...and the same pass on every ARRANGEMENT root (QBX-286): an armed
    // track there is nulled in its own mixer, so no freeze of the arrangement
    // runs the processors the pump now owns. Its PLACED capture is not rebuilt
    // while it is owned (QBX-283 Option A), so its clips go on sounding.
    for( const auto &a : arrangementMixers() ) a.second->applyAudibility();
    // ...including one that has just been UNREGISTERED with members still
    // live: it is no longer listed, but its plugs must be given back.
    for( const SLiveClosure::Arrangement &a : affected.arrangements )
        if( a.mixer ) a.mixer->applyAudibility();

    // AND IT HAS TO BE PER MEMBER, not one call on the mixer. `SObject::
    // invalidateRenderPath()` walks from the project ROOT and stales every
    // chain CONTAINING the object it is called on - so calling it on the mixer
    // stales the mixer and the root rewire and NOTHING BELOW THEM. The member
    // tracks' own pages would keep being served, and a page frozen while the
    // member was still live-owned is SILENCE for that track: measured as a
    // folder that went quiet at the disarm and never came back.
    for( STrack *t : affected.ordered ) t->invalidateRenderPath();
    if( affected.ordered.empty() ) m->invalidateRenderPath();
}

void SLiveMonitor::retireClosureNodes( const SLiveClosure &closure )
{
    SProject *p = app_ ? app_->getCurrentProject() : nullptr;
    CaptureRevalidator *sched = p ? p->getRevalidator() : nullptr;
    if( !sched || closure.empty() ) return;

    std::vector<const twComponent *> comps;
    // The chain's INSERTS have nodes of their own since the chain plans its
    // last insert (fix/stateful-insert-retry): an insert node left queued here
    // would run after setLiveOwned(true) and trip the slot's ownership guard.
    // Held as shared_ptrs until the retire returns.
    std::vector<std::shared_ptr<twComponent> > inserts;
    for( STrack *t : closure.ordered ) {
        if( t->trackMixComponent() )    comps.push_back( t->trackMixComponent().get() );
        if( t->pluginChainComponent() ) {
            comps.push_back( t->pluginChainComponent().get() );
            for( const auto &ins : t->pluginChainComponent()->snapshotPlugins() )
                if( ins ) { comps.push_back( ins.get() ); inserts.push_back( ins ); }
        }
        if( t->gainStageComponent() )   comps.push_back( t->gainStageComponent().get() );
        if( t->getRootComponent() )     comps.push_back( t->getRootComponent().get() );
    }
    sched->retireComponentNodes( comps );
    // An arrangement's master lane is rendered by the pump as that
    // arrangement's node (QBX-286), so its queued nodes go the same way.
    for( const SLiveClosure::Arrangement &a : closure.arrangements )
        retireMasterLaneNodes( a.mixer );
    armInterleaveAfterDrain_();   // QBX-451 test seam; nothing unless armed
}

void SLiveMonitor::retireMasterLaneNodes( SStdMixer *mixer )
{
    // THE IN-FLIGHT ROOT FREEZE IS THE RACE THIS EXISTS FOR, and a qxa case
    // found it rather than a reading: monitor_master_flip_midplay failed its
    // ENTERING-flip assertion in 5 runs of 8 before this call.
    //
    // Re-rooting the frozen lane (AC3.1) stops the readahead DEMANDING root
    // pages, but it cannot un-queue the ones already demanded. (Nor, by
    // itself, a demand from a readahead pass that copied the old root before
    // the re-root and issues it after this retirement: that one the scheduler
    // refuses under its expansion lock, QBX-336 - playback CONTRACT, "The
    // frozen lane RE-ROOTS", property 10. A node already RUNNING here is not a
    // hole: retireComponentNodes() waits for it.) Those nodes are
    // sitting in the scheduler at priority 9, and they execute on worker
    // threads AFTER the re-rooting -- freezing REWIRE pages, which runs the
    // master lane's processors, which by then are live-owned. The guard fires,
    // the frames come back silence, and the counter climbs.
    //
    // The same shape and the same fix as retireClosureNodes(): the exclusion
    // has always had to retire a departing member's queued nodes for exactly
    // this reason. The master lane's getRootComponent() is the MIXER's rewire
    // (D12), so the root freeze is retired by naming the lane's own components.
    SProject *p = app_ ? app_->getCurrentProject() : nullptr;
    CaptureRevalidator *sched = p ? p->getRevalidator() : nullptr;
    if( !sched || !mixer ) return;
    STrack *lane = mixer->masterLane();
    if( !lane ) return;

    std::vector<const twComponent *> comps;
    // The lane's inserts too, for the reason retireClosureNodes() gives: they
    // are scheduler nodes of their own now, and they are exactly the
    // components whose processors the flip makes live-owned.
    std::vector<std::shared_ptr<twComponent> > inserts;
    if( lane->trackMixComponent() )    comps.push_back( lane->trackMixComponent().get() );
    if( lane->pluginChainComponent() ) {
        comps.push_back( lane->pluginChainComponent().get() );
        for( const auto &ins : lane->pluginChainComponent()->snapshotPlugins() )
            if( ins ) { comps.push_back( ins.get() ); inserts.push_back( ins ); }
    }
    if( lane->gainStageComponent() )   comps.push_back( lane->gainStageComponent().get() );
    if( lane->getRootComponent() )     comps.push_back( lane->getRootComponent().get() );
    if( mixer->masterRewireComponent() )
        comps.push_back( mixer->masterRewireComponent().get() );
    sched->retireComponentNodes( comps );
}

void SLiveMonitor::endMasterClosure()
{
    // EVERY route out of a Closure comes through here, and it must, for a
    // reason the pre-existing code did not have to care about. The speaker's
    // `closureLive` is `liveOn && liveMasterClosure()`, so a STALE flag left on
    // a closed lane is harmless -- liveOn is false and the frozen lane resumes
    // by itself. AC3.1's re-rooting has no such gate: it lives on the ENGINE,
    // and an engine left rooted at the bus sum keeps reading pages that stop
    // short of the master chain, so an ordinary playback would lose the
    // master's inserts and fader entirely, silently, for the rest of the
    // session.
    //
    // Ownership is released BEFORE the flag and the root, because the guard
    // fires on whoever is not the pump: re-rooting back above the master while
    // its processors are still owned makes the next root freeze refuse.
    SStdMixer *mixer = rootMixer();
    setMasterLaneOwned( mixer, false );
    if( std::shared_ptr<twSpeaker> spk = app_ ? app_->getSpeaker()
                                              : std::shared_ptr<twSpeaker>() )
        spk->setLiveMasterClosure( false, std::shared_ptr<twComponent>() );
}

void SLiveMonitor::setMasterLaneOwned( SStdMixer *mixer, bool owned )
{
    // AC3.1 / D4b: under a Closure the PUMP renders the master lane's own
    // processors, so they are live-owned exactly as an armed track's are. That
    // is what turns `liveOwnedRefusals == 0` from a vacuous assertion into a
    // real one: with the re-rooting in place nobody else renders them, and
    // WITHOUT it a revalidation worker freezing a root page does -- and is
    // counted, by name, at the one guard that already exists for this.
    if( !mixer ) return;
    STrack *lane = mixer->masterLane();
    if( !lane ) return;
    SPluginChain *chain = lane->getPluginChain();
    if( !chain ) return;
    const int n = chain->getSlotCount();
    for( int i = 0; i < n; ++i ) {
        SPluginSlot *slot = chain->getSlotAt( i );
        if( !slot ) continue;
        const std::shared_ptr<audio::twPluginSlotProcessor> &proc = slot->getProcessor();
        if( !proc ) continue;
        if( !owned ) proc->forgetContinuity();
        proc->setLiveOwned( owned );
    }
}

// --- the owned set (QBX-385, shell inv. 94) ---------------------------------

std::vector<SLiveMonitor::WantedProc>
SLiveMonitor::wantOwned_( const std::vector<STrack *> &members,
                          const std::vector<SLiveClosure::Arrangement> &arrs ) const
{
    std::vector<WantedProc> out;
    auto addChain = [&out]( STrack *t, STrack *holder, SStdMixer *lane ) {
        SPluginChain *chain = t ? t->getPluginChain() : nullptr;
        if( !chain ) return;
        const int n = chain->getSlotCount();
        for( int i = 0; i < n; ++i ) {
            SPluginSlot *slot = chain->getSlotAt( i );
            if( !slot ) continue;
            const std::shared_ptr<audio::twPluginSlotProcessor> &proc = slot->getProcessor();
            if( !proc ) continue;
            out.push_back( { proc, holder, lane } );
        }
    };
    for( STrack *t : members ) addChain( t, t, nullptr );
    // An arrangement's MASTER LANE is its node in the plan (QBX-286), so its
    // processors are the pump's exactly as long as one of its tracks is.
    for( const SLiveClosure::Arrangement &a : arrs )
        if( a.mixer ) addChain( a.mixer->masterLane(), nullptr, a.mixer );
    return out;
}

bool SLiveMonitor::isOwned_( const audio::twPluginSlotProcessor *p ) const
{
    // The ADDRESS alone is not the processor: one that died and whose
    // address a new one took is not owned. The weak handle says which.
    for( const OwnedProc &o : owned_ )
        if( o.key == p && !o.proc.expired() ) return true;
    return false;
}

bool SLiveMonitor::releaseOwnedExcept_( const std::vector<WantedProc> &keep )
{
    bool any = false;
    for( auto it = owned_.begin(); it != owned_.end(); ) {
        const bool kept = !it->proc.expired()
                          && std::find_if( keep.begin(), keep.end(),
                                           [&]( const WantedProc &w ) {
                                               return w.proc.get() == it->key;
                                           } ) != keep.end();
        if( kept ) { ++it; continue; }
        // A processor that died has nothing left to hand back.
        if( const std::shared_ptr<audio::twPluginSlotProcessor> p = it->proc.lock() ) {
            p->forgetContinuity();
            p->setLiveOwned( false );
        }
        it = owned_.erase( it );
        any = true;
    }
    return any;
}

void SLiveMonitor::acquireOwned_( const std::vector<WantedProc> &want )
{
    SLiveClosure retire;           // the members whose chains gained one
    std::vector<SStdMixer *> lanes;
    std::vector<const WantedProc *> fresh;
    for( const WantedProc &w : want ) {
        if( isOwned_( w.proc.get() ) ) continue;
        if( std::find_if( fresh.begin(), fresh.end(), [&]( const WantedProc *f ) {
                return f->proc == w.proc; } ) != fresh.end() )
            continue;
        fresh.push_back( &w );
        if( w.holder && !retire.contains( w.holder ) ) retire.ordered.push_back( w.holder );
        if( w.lane && std::find( lanes.begin(), lanes.end(), w.lane ) == lanes.end() )
            lanes.push_back( w.lane );
    }
    if( fresh.empty() ) return;
    // THE ARM ORDER (design D3), for exactly the processors that are new:
    // their queued scheduler nodes are retired first, so no worker is on its
    // way to a processor about to be the pump's...
    retireClosureNodes( retire );
    for( SStdMixer *m : lanes ) retireMasterLaneNodes( m );
    // ...and (QBX-283) every asset capture is asked BEFORE the processors
    // flip, so a capture that hears these tracks is held before any build
    // could freeze them; a build already past its before-check is the
    // after-check's.
    if( !retire.ordered.empty() ) {
        std::vector<SObject *> arriving( retire.ordered.begin(), retire.ordered.end() );
        SCut::recheckLiveHoldEverywhere( arriving );
    }
    for( const WantedProc *w : fresh ) {
        w->proc->setLiveOwned( true );
        owned_.push_back( { w->proc, w->proc.get() } );
    }
    armInterleaveAfterOwn_();     // QBX-451 test seam; nothing unless armed
}

void SLiveMonitor::setClosureOwned( const SLiveClosure &closure, bool owned )
{
    if( owned ) {
        // QBX-283: an ARM asks every asset capture about the arriving TRACKS
        // before anything flips - all of them, including one with no
        // processor at all (an audio input's track is live-owned as a LANE,
        // and a capture that hears it must hold). acquireOwned_() asks again
        // for the holders of the processors it takes, which here is a subset.
        if( !closure.ordered.empty() ) {
            std::vector<SObject *> arriving( closure.ordered.begin(), closure.ordered.end() );
            SCut::recheckLiveHoldEverywhere( arriving );
        }
        acquireOwned_( wantOwned_( closure.ordered, closure.arrangements ) );
        return;
    }
    // A RELEASE gives back everything the members that STAY do not hold:
    // `closure` is what leaves, `current_` what was live. Keyed by the
    // processors owned, never by the leaving members' chains as they stand
    // now - a plugin MOVED out of a member is in another chain by the time
    // the member leaves, and a release that walked the member's chain left it
    // live-owned under a track the pump never renders (measured: its clips
    // rendered silent, `liveOwnedRefusals` counting).
    std::vector<STrack *> stay;
    for( STrack *t : current_.ordered )
        if( !closure.contains( t ) ) stay.push_back( t );
    std::vector<SLiveClosure::Arrangement> stayArr;
    for( const SLiveClosure::Arrangement &a : current_.arrangements ) {
        bool leaving = false;
        for( const SLiveClosure::Arrangement &b : closure.arrangements )
            if( b.mixer == a.mixer ) leaving = true;
        if( !leaving ) stayArr.push_back( a );
    }
    const bool any = releaseOwnedExcept_( wantOwned_( stay, stayArr ) );
    // ...and a RELEASE (a disarm, a render's suspension, monitor Auto on
    // Play) asks them AFTER the flip: the freed recapture what is there now.
    if( any || !closure.ordered.empty() ) SCut::recheckLiveHoldEverywhere();
}

void SLiveMonitor::syncOwned_( const SLiveClosure &closure )
{
    std::vector<WantedProc> want = wantOwned_( closure.ordered, closure.arrangements );
    // QBX-454: a hand-back's departing members stay OWNED while their tail is
    // pre-rendered - the tail worker renders them, and only a live-owned
    // processor is safe from the freeze path. completePreRender_() releases
    // them once the worker is done.
    if( tailStage_ == TailStage::PreRender ) {
        const std::vector<WantedProc> keep = wantOwned_( tailLeaving_.ordered,
                                                         tailLeaving_.arrangements );
        want.insert( want.end(), keep.begin(), keep.end() );
    }
    if( releaseOwnedExcept_( want ) ) SCut::recheckLiveHoldEverywhere();
    acquireOwned_( want );
}

bool SLiveMonitor::ensureInput( STrack *track )
{
    if( !track ) return false;
    QString want = track->trackInputAudioDevice();
    if( want.isEmpty() ) want = SSettings::instance().audioInputDeviceId();
    if( want.isEmpty() ) want = QStringLiteral( "default" );
    // The track's own recording channels travel with the request: on ASIO the
    // device opens exactly what has been asked for (proposal 35 Phase 3), and
    // because that set is grow-only, arming tracks one at a time accumulates
    // the union without anyone having to compute it.
    //
    // ...AND THE CHANNELS IT MONITORS (QBX-465, inv. 107): the mask of its
    // `audio:<device>:<mask>`, which is what SLiveAudioInputSource reads. The
    // two are written by different code - the input verb carries the second,
    // the head's recording channels the first, and only the head's menu keeps
    // them equal, AFTER its first verb has already armed the lane - so asking
    // for the recording channels alone opened the device on input 1 (the
    // default) for a track that listens on input 3: silence on ASIO, where a
    // channel nobody asked for never reaches the stream, while the device
    // could still change its set. The later, wider request then met a driver
    // the live output was running, and was deferred for good.
    std::uint64_t mask = (std::uint64_t) track->getRecordingChannels();
    if( track->hasAudioTrackInput() ) {
        const std::uint64_t listens = (std::uint64_t) track->trackInputChannelMask();
        mask |= listens ? listens : 1u;   // mask 0 means channel 0 (the source's rule)
    }
    return ensureBridge( want, mask );
}

bool SLiveMonitor::ensureBridge( const QString &want, std::uint64_t channelMask )
{
    bool reopenForChannels = false;
    if( bridge_ && bridge_->isRunning() && inputDeviceId_ == want ) {
        const std::uint64_t union_ = openChannelMask_ | channelMask;
        if( channelMask == 0 || union_ == openChannelMask_ ) {
            // Already open and already covers every bit asked for — the
            // common case once a session is warm. Nothing to do.
            bridge_->setLiveEnabled( true );
            return true;
        }
        // A bit this bridge has never been asked for. `requestInputChannels`
        // alone would just DEFER on ASIO (its driver is running, and growing
        // its channel set needs disposeBuffers+createBuffers, which needs it
        // stopped) — and nothing forces that stop within one continuous
        // session, so the deferred grow could sit forever and the new
        // channel would silently never arrive. Reopen the bridge itself, with
        // the UNION of every mask asked for so far, so the selection takes
        // effect now rather than waiting for a start that may never come.
        reopenForChannels = true;
        channelMask = union_;
    }
    if( bridge_ ) {
        if( bridgeHolds_ > 0 ) {
            // A take is running on the device that is open. Reopening it —
            // whether for a device change or a wider channel set — would
            // throw the take away; keep what we have and say so.
            TW_LOGW( "shell", "[LIVE] input %s to '%s' deferred: a recording "
                              "holds '%s'",
                     reopenForChannels ? "channel mask change" : "device change",
                     want.toStdString().c_str(),
                     inputDeviceId_.toStdString().c_str() );
            // It lands at the transport stop that ends every take: its
            // refresh() runs after the recorder released the bridge
            // (measured, QBX-387).
            return true;
        }
        // THE PUMP STOPS BEFORE THE BRIDGE GOES (QBX-387). Every live input
        // source holds a RAW pointer to the bridge it was built on, and the
        // pump keeps rendering the plan that holds those sources until it
        // adopts the next one - so closing the bridge under a running pump
        // is a use-after-free on the pump thread. Every route here is
        // followed by a republish that restarts it with sources on the NEW
        // bridge: publishPlan() itself, refresh()'s step 7, and for
        // acquireBridge() the transport edge the recorder's start makes.
        stopPump();
        closeBridge();
    }

    // ONE input pump (design D7). The bridge owns the device, its capture
    // thread and the ring drain; monitoring pops its live ring and a recording
    // opens a capture segment on it. Selected by SMARAGD_AUDIO_INPUT_BACKEND
    // ahead of the platform (L0), so a headless case replays a WAV through the
    // same capture thread and ring a device uses.
    const int rate = app_->get303aEnvironment() ? app_->get303aEnvironment()->getSRate()
                                                : 48000;
    audio::CaptureBridgeParams p;
    p.inputDeviceId = want.toStdString();
    p.targetRate    = (std::uint32_t) rate;
    // NO PAGES for a monitor-only session: they are the record of a RECORDING,
    // and growing them here would leak the user's RAM for audio nobody asked
    // to keep. beginCapture() opens a segment when a take starts.
    p.capturePages  = false;
    p.liveEnabled   = true;
    p.inputChannelMask = channelMask;

    std::unique_ptr<audio::CaptureBridge> br( new audio::CaptureBridge() );
    if( !br->start( p ) ) {
        TW_LOGW( "shell", "[LIVE] input device '%s' would not open: %s",
                 want.toStdString().c_str(), br->errorMessage() );
        return false;
    }
    bridge_          = std::move( br );
    inputDeviceId_   = want;
    openChannelMask_ = channelMask;
    // QBX-465: a set the device took as DEFERRED is not in the stream; the
    // reconcile re-opens the lane for it (inv. 107).
    inputChannelsPending_ = bridge_->inputChannelsDeferred();
    if( inputChannelsPending_ )
        TW_LOGI( "shell", "[LIVE] input '%s': channels 0x%llx are not open yet - the "
                          "device is running and changes its channel set only when "
                          "stopped; the live lane re-opens it",
                 want.toStdString().c_str(), (unsigned long long) channelMask );
    TW_LOGI( "shell", "[LIVE] input open: device='%s' %u ch @ %u Hz -> %u Hz, "
                      "reported latency %u frames",
             want.toStdString().c_str(), bridge_->inputChannels(),
             bridge_->inputRate(), bridge_->targetRate(),
             bridge_->inputLatencyFrames() );
    return true;
}

void SLiveMonitor::closeBridge()
{
    if( !bridge_ ) return;
    bridge_->stop();
    bridge_.reset();
    inputDeviceId_.clear();
    openChannelMask_ = 0;
    inputChannelsPending_ = false;
}

audio::CaptureBridge *SLiveMonitor::acquireBridge( const QString &deviceId )
{
    QString want = deviceId;
    if( want.isEmpty() ) want = SSettings::instance().audioInputDeviceId();
    if( want.isEmpty() ) want = QStringLiteral( "default" );
    if( !ensureBridge( want ) ) return nullptr;
    ++bridgeHolds_;
    // needsInput(), not empty(): a recording with monitoring off has nothing
    // popping the live ring, and neither has a lane that exists only because
    // the metronome is on. Leaving the push on would fill the ring once and
    // then count every frame of the take as an overrun.
    bridge_->setLiveEnabled( current_.needsInput() || departing_.needsInput() );
    return bridge_.get();
}

void SLiveMonitor::releaseBridge()
{
    if( bridgeHolds_ > 0 ) --bridgeHolds_;
    closeInputIfUnused();
}

void SLiveMonitor::closeInputIfUnused()
{
    // Again needsInput() rather than empty(): a lane that exists only because
    // the metronome is on must not hold the machine's microphone open.
    if( current_.needsInput() || departing_.needsInput() ) {
        if( bridge_ ) bridge_->setLiveEnabled( true );
        return;
    }
    if( bridgeHolds_ > 0 ) return;         // a take still owns the device
    closeBridge();
    inputRetriedMask_ = 0;   // QBX-465: the device is let go; its next open is fresh
}

void SLiveMonitor::ensurePump()
{
    if( pump_ ) return;
    std::shared_ptr<twSpeaker> spk = app_->getSpeaker();
    if( !spk ) return;
    pump_.reset( new LiveGraphPump( spk->liveRing(), spk->engineClock() ) );
}

std::int64_t SLiveMonitor::inputStreamStartHostNs() const
{
    return bridge_ ? bridge_->inputStreamStartHostNs() : 0;
}

std::uint32_t SLiveMonitor::inputStreamRate() const
{
    return bridge_ ? bridge_->inputRate() : 0u;
}

void SLiveMonitor::stopPump()
{
    if( !pump_ ) return;
    pump_->stop();
    pump_.reset();
    // Proposal 60 M10: no pump, no live lane to wait for: the backing is not
    // delayed.
    if( std::shared_ptr<twSpeaker> spk = app_ ? app_->getSpeaker()
                                              : std::shared_ptr<twSpeaker>() )
        spk->setLiveBackingDelay( 0 );
}

// --- live instruments (proposal 21 L2, design D2/D4/D8) ---------------------

void SLiveMonitor::attachLiveEvents( const SLiveClosure &closure )
{
    SMidiInputHub *hub = app_ ? app_->midiInputHub() : nullptr;
    if( !hub ) return;

    // THE CLOCK, once. It reads the ENGINE clock (the atomic the RT callback
    // stamps), and there is exactly one of those, so there is exactly one of
    // these. `playing` is republished here rather than polled because the
    // sources run on the PUMP and may not ask the app anything.
    const int rate = app_->get303aEnvironment()
                         ? app_->get303aEnvironment()->getSRate() : 48000;
    if( !eventClock_ ) {
        if( std::shared_ptr<twSpeaker> spk = app_->getSpeaker() )
            eventClock_ = std::make_shared<twLiveEventClock>( spk->engineClock(), rate );
    }
    if( eventClock_ ) {
        eventClock_->setSampleRate( rate );
        const bool playing = ( pendingPlaying_ >= 0 ) ? ( pendingPlaying_ != 0 )
                                                      : app_->isPlaying();
        eventClock_->setPlaying( playing );
    }

    // THE FEED EACH CONSUMER IS ATTACHED FOR: the first one naming it. Two
    // armed children bubbling into one folder share ONE source (an SPSC ring
    // has one reader), and it listens where the first of them does.
    auto primaryFeed = [&closure]( const STrack *consumer ) -> const SLiveMidiFeed * {
        for( const SLiveMidiFeed &f : closure.midiFeeds )
            if( f.consumer == consumer ) return &f;
        return nullptr;
    };

    // PRUNE FIRST. A consumer can stay in the closure (an audio input of its
    // own, or a second armed child) while the feed that put it there is gone;
    // keeping its source alive would keep draining a ring nobody asked for.
    //
    // ...AND AN ENTRY WHOSE SINK LISTENS IN THE WRONG PLACE GOES TOO (QBX-385,
    // shell inv. 94): a port or channel that moved is a different sink on a
    // different fan-out (or with a different mask), so the entry is released
    // here and attached afresh below, with its chase. Its held notes cannot
    // follow - the new sink never saw their note-ons - so the processor's
    // voices are RESET (forgetContinuity makes the pump's next block a
    // reposition): a key down under the old feed must not hang.
    for( auto it = midiLive_.begin(); it != midiLive_.end(); ) {
        const SLiveMidiFeed *f = primaryFeed( it->feed.consumer );
        // QBX-434: an entry that exists for an audition hold alone stays while
        // the hold does and no port feed has claimed its consumer since.
        if( it->auditionOnly && !f && closure.isAuditionConsumer( it->feed.consumer ) ) {
            ++it;
            continue;
        }
        if( !it->auditionOnly && f && f->port == it->feed.port
            && f->channel == it->feed.channel ) {
            ++it;
            continue;
        }
        if( f )
            TW_LOGI( "shell", "[LIVE] instrument '%s': its MIDI input moved "
                              "(%s:%d -> %s:%d), re-attached",
                     f->consumer->getSName().toStdString().c_str(),
                     it->feed.port.toStdString().c_str(), it->feed.channel,
                     f->port.toStdString().c_str(), f->channel );
        const std::shared_ptr<audio::twPluginSlotProcessor> was = it->proc.lock();
        releaseLiveEntry( *it );
        if( f && was ) was->forgetContinuity();
        it = midiLive_.erase( it );
    }

    for( const SLiveMidiFeed &feed : closure.midiFeeds ) {
        if( primaryFeed( feed.consumer ) != &feed ) continue;
        auto it = std::find_if( midiLive_.begin(), midiLive_.end(),
                                [&]( const MidiLive &m ) {
                                    return m.feed.consumer == feed.consumer;
                                } );
        if( it != midiLive_.end() ) {
            // Already live. A source is deliberately NOT rebuilt on a
            // republish: it holds the ring cursor and the HELD-NOTE TABLE, and
            // rebuilding it under a finger would drop the note being played.
            if( it->source ) it->source->setSampleRate( rate );
            it->feed = feed;   // the armed track may differ; nothing it keys

            // THE PROCESSOR IT IS ON (QBX-385, shell inv. 94). The entry was
            // keyed by the consumer TRACK, so an instrument swapped under a
            // live consumer kept the source on the old processor - silent,
            // while describe() said live. The SAME source moves to the new
            // one, with a chase: its ring and its held-note table survive, so
            // a key held across the swap sounds on the new instrument. The new
            // processor is live-owned already - syncOwned_() ran first, and a
            // live source on a processor the freeze path owns would be
            // collected by a freeze worker (design D4).
            SPluginSlot *slot = feed.consumer ? feed.consumer->instrumentSlot() : nullptr;
            const std::shared_ptr<audio::twPluginSlotProcessor> now =
                slot ? slot->getProcessor() : nullptr;
            const std::shared_ptr<audio::twPluginSlotProcessor> was = it->proc.lock();
            if( now != was ) {
                if( was ) was->setLiveEventSource( nullptr );
                it->proc.reset();
                if( now && it->source ) {
                    now->setLiveEventSource( it->source );
                    it->source->requestChase();
                    it->proc = now;
                    TW_LOGI( "shell", "[LIVE] instrument '%s': its instrument "
                                      "changed, the live input moved onto it",
                             feed.consumer->getSName().toStdString().c_str() );
                }
            }
            if( !now )
                attachSkips_.push_back( { feed.armed, QStringLiteral(
                    "its instrument is not running (slot 0 has no active processor)" ) } );

            // THE THRU ROUTE FOLLOWS THE MODEL TOO (QBX-385; it was resolved
            // once, at the arm, as a stated limitation). Moving it panics the
            // OLD port - a key held there must not stick on the hardware - and
            // routes the fan-out to the new one.
            QString thruPort;
            int     thruChannel = -1;
            thruRouteFor_( feed, thruPort, thruChannel );
            if( thruPort != it->thruPort || thruChannel != it->thruChannel ) {
                if( it->fanout ) it->fanout->clearThru();
                if( it->thru )   it->thru->panic();
                it->thru = nullptr;
                if( !thruPort.isEmpty() && app_->midiOutPump() && it->fanout ) {
                    if( audio::MidiOutScheduler *sched =
                            app_->midiOutPump()->thruSchedulerFor( thruPort ) ) {
                        if( it->fanout->setThru( sched, thruChannel ) ) it->thru = sched;
                    }
                }
                it->thruPort    = thruPort;
                it->thruChannel = thruChannel;
                TW_LOGI( "shell", "[LIVE] instrument '%s': thru now %s",
                         feed.consumer->getSName().toStdString().c_str(),
                         it->thru ? thruPort.toStdString().c_str() : "off" );
            }
            // ITS DEVICE WENT AWAY (QBX-386, shell inv. 95). The entry stays:
            // its sink is on the port's fan-out, which the hub keeps and feeds
            // again when the device is back - no re-arm. Meanwhile the head
            // says why, and the held notes are RELEASED: the device that would
            // have sent their note-offs is gone, so a key down at the unplug
            // would otherwise sound until the next disarm. Asking again on a
            // later refresh while it is still gone is harmless - nothing can
            // have been played since.
            if( !hub->isOpen( feed.port ) ) {
                if( it->source ) it->source->requestAllNotesOff();
                attachSkips_.push_back( { feed.armed, QStringLiteral(
                    "its MIDI input '%1' went away; it plays again when the "
                    "device is back" ).arg( feed.port ) } );
            }
            continue;
        }

        SPluginSlot *slot = feed.consumer ? feed.consumer->instrumentSlot() : nullptr;
        const std::shared_ptr<audio::twPluginSlotProcessor> proc =
            slot ? slot->getProcessor() : nullptr;
        if( !proc ) {
            attachSkips_.push_back( { feed.armed, QStringLiteral(
                "its instrument is not running (slot 0 has no active processor)" ) } );
            continue;
        }

        MidiLive live;
        live.feed   = feed;
        live.fanout = hub->fanoutFor( feed.port );
        if( !live.fanout ) {
            attachSkips_.push_back( { feed.armed, QStringLiteral(
                "its MIDI input '%1' is not open" ).arg( feed.port ) } );
            continue;
        }

        const std::uint16_t mask =
            ( feed.channel < 0 ) ? (std::uint16_t) 0xFFFF
                                 : (std::uint16_t)( 1u << feed.channel );
        live.sink = live.fanout->acquire(
            mask, feed.consumer->getSName().toStdString().c_str() );
        if( !live.sink ) {
            attachSkips_.push_back( { feed.armed, QStringLiteral(
                "its MIDI input '%1' has no free consumer slot" ).arg( feed.port ) } );
            continue;
        }

        live.source = std::make_shared<audio::twLiveEventSource>( live.sink, rate );
        live.source->setClock( eventClock_ );
        // The input latency, in PROJECT frames. It is the USER's per-port
        // correction and nothing else: MidiInput has no latency to report -
        // no MIDI API this app hosts offers one - so the number a "play a
        // click, look at where it landed, type the difference" calibration
        // produces is the whole of it. POSITIVE means the byte arrived that
        // much AFTER the key went down, so the source subtracts it.
        const double offsetMs =
            SSettings::instance().midiInputOffsetMs( feed.port );
        live.source->setLatencyFrames(
            (offset_t) llround( offsetMs * rate / 1000.0 ) );
        // The one chase at live start: whatever is already held gets re-attacked
        // in the first block the processor renders.
        live.source->requestChase();

        // THE SECOND SOURCE (design D2). Never setEventSource.
        proc->setLiveEventSource( live.source );
        live.proc = proc;

        // MIDI-THRU (design D8): thruRouteFor_() says where.
        QString thruPort;
        int     thruChannel = -1;
        thruRouteFor_( feed, thruPort, thruChannel );
        live.thruPort    = thruPort;
        live.thruChannel = thruChannel;
        if( !thruPort.isEmpty() && app_->midiOutPump() ) {
            if( audio::MidiOutScheduler *sched =
                    app_->midiOutPump()->thruSchedulerFor( thruPort ) ) {
                if( live.fanout->setThru( sched, thruChannel ) )
                    live.thru = sched;
            }
        }

        TW_LOGI( "shell", "[LIVE] instrument armed: track='%s' port='%s' ch=%d "
                          "thru=%s",
                 feed.consumer->getSName().toStdString().c_str(),
                 feed.port.toStdString().c_str(), feed.channel,
                 live.thru ? thruPort.toStdString().c_str() : "off" );
        midiLive_.push_back( std::move( live ) );
    }

    // QBX-434: THE AUDITION HOLDS. A held consumer no port feed reaches gets
    // an entry of its own, whose source's only sink is a private audition
    // sink - no port, no fan-out, no thru (the audition sends MIDI out
    // itself), and no attach skip (SKeyAudition says why nothing sounds).
    for( const SLiveClosure::Audition &a : closure.auditions ) {
        auto it = std::find_if( midiLive_.begin(), midiLive_.end(),
                                [&]( const MidiLive &m ) {
                                    return m.feed.consumer == a.consumer;
                                } );
        SPluginSlot *slot = a.consumer ? a.consumer->instrumentSlot() : nullptr;
        const std::shared_ptr<audio::twPluginSlotProcessor> proc =
            slot ? slot->getProcessor() : nullptr;
        if( it != midiLive_.end() ) {
            if( !it->auditionOnly ) continue;   // a port feed's entry: side sink
            // The instrument moved under the hold: the same source follows it
            // with a chase, as a port feed's does.
            const std::shared_ptr<audio::twPluginSlotProcessor> was = it->proc.lock();
            if( proc != was ) {
                if( was ) was->setLiveEventSource( nullptr );
                it->proc.reset();
                if( proc && it->source ) {
                    proc->setLiveEventSource( it->source );
                    it->source->requestChase();
                    it->proc = proc;
                }
            }
            continue;
        }
        if( !proc ) continue;
        MidiLive live;
        live.feed.armed    = a.edited;
        live.feed.consumer = a.consumer;
        live.auditionOnly  = true;
        live.audition = auditionPool_.acquire( 0xFFFF, "audition" );
        if( !live.audition ) continue;
        live.source = std::make_shared<audio::twLiveEventSource>( live.audition, rate );
        live.source->setClock( eventClock_ );
        live.source->requestChase();
        proc->setLiveEventSource( live.source );
        live.proc = proc;
        TW_LOGI( "shell", "[LIVE] instrument held for an audition: track='%s'",
                 a.consumer->getSName().toStdString().c_str() );
        midiLive_.push_back( std::move( live ) );
    }
}

void SLiveMonitor::attachAuditionSink_( MidiLive &m )
{
    if( m.audition || !m.source ) return;
    m.audition = auditionPool_.acquire( 0xFFFF, "audition" );
    if( m.audition ) m.source->setSideSink( m.audition );
}

// The teardown half of ONE entry, in design D4's order. Called from the disarm
// path (before ownership is released) and from the prune in attachLiveEvents.
void SLiveMonitor::releaseLiveEntry( MidiLive &m )
{
    // 1. THE FLUSH. The source turns its held-note table into note-offs at
    //    offset 0 of whatever block the pump renders next. The hand-back
    //    GUARANTEES the rest: setLiveOwned(false) forgets continuity, so the
    //    freeze path's first render resets every instance and no voice can
    //    survive the disarm whatever the pump did or did not get to do.
    if( m.source ) m.source->requestAllNotesOff();

    // 2. Detach the SECOND SOURCE, before ownership goes (design D4) - from
    //    the processor it is ON, which is not necessarily the one the
    //    consumer's slot 0 holds now (QBX-385): an instrument moved out of
    //    the consumer took the source with it, and the consumer may hold
    //    another processor, or none.
    if( const std::shared_ptr<audio::twPluginSlotProcessor> proc = m.proc.lock() )
        proc->setLiveEventSource( nullptr );
    m.proc.reset();

    // 3. THRU stops, and the port PANICS: a key held when the user disarmed
    //    would otherwise be a stuck note on their hardware synth, which is the
    //    one failure mode a performer never forgives.
    if( m.fanout ) m.fanout->clearThru();
    if( m.thru )   m.thru->panic();
    if( m.fanout && m.sink ) m.fanout->release( m.sink );
    // 4. QBX-434: the private audition sink goes back to its pool, off the
    //    source first. An audition-only entry's source has no other sink.
    if( m.audition ) {
        if( m.source && !m.auditionOnly ) m.source->setSideSink( nullptr );
        auditionPool_.release( m.audition );
        m.audition = nullptr;
    }
    m.sink   = nullptr;
    m.fanout = nullptr;
    m.thru   = nullptr;
    m.source.reset();
}

void SLiveMonitor::detachLiveEvents( const SLiveClosure &leaving )
{
    for( auto it = midiLive_.begin(); it != midiLive_.end(); ) {
        if( !leaving.contains( it->feed.consumer ) ) { ++it; continue; }
        releaseLiveEntry( *it );
        it = midiLive_.erase( it );
    }
}

void SLiveMonitor::thruRouteFor_( const SLiveMidiFeed &feed, QString &port, int &channel )
{
    // MIDI-THRU (design D8). The ARMED track's port first - it is the one
    // being played - and the consumer's as the fallback, which is the
    // folder-drum-machine shape where the child has no port of its own.
    port.clear();
    channel = -1;
    if( !feed.armed || !feed.consumer ) return;
    const bool ownPort = !feed.armed->getMidiOutPort().isEmpty();
    port    = ownPort ? feed.armed->getMidiOutPort() : feed.consumer->getMidiOutPort();
    channel = ownPort ? feed.armed->getMidiOutChannel() : feed.consumer->getMidiOutChannel();
}

void SLiveMonitor::requestLiveChase()
{
    for( MidiLive &m : midiLive_ )
        if( m.source ) m.source->requestChase();
}

// --- the metronome and the count-in (proposal 21 L5) ------------------------

bool SLiveMonitor::metronomeEnabled() const
{
    SProject *p = app_ ? app_->getCurrentProject() : nullptr;
    return p && p->prop( SProjectProps::Metronome, false ).toBool();
}

std::uint64_t SLiveMonitor::ringFramesDelivered() const
{
    std::shared_ptr<twSpeaker> spk = app_ ? app_->getSpeaker()
                                          : std::shared_ptr<twSpeaker>();
    return spk ? spk->liveRing().framesDelivered() : 0ull;
}

// The click's SNAPSHOT, rebuilt only when it actually moved. A plan is
// republished for a fader move and for every transport edge, and the source
// carries two rendered click waveforms -- so comparing the config is what keeps
// a monitoring session from re-synthesising them thirty times a minute.
std::shared_ptr<twLiveInputSource> SLiveMonitor::ensureMetronome( bool want )
{
    if( !want ) { metronome_.reset(); return nullptr; }

    twMetronomeConfig cfg;
    if( SProject *p = app_ ? app_->getCurrentProject() : nullptr )
        cfg.tempo = p->tempoMap();          // THE tempo authority (37 D2)
    cfg.sampleRate = app_ && app_->get303aEnvironment()
                         ? app_->get303aEnvironment()->getSRate() : 48000;
    double level = SSettings::instance()
                       .value( SOpt::MetronomeLevel,
                               SOpt::def( SOpt::MetronomeLevel ) ).toDouble();
    if( !( level > 0.0 ) ) level = 0.0;
    if( level > 1.0 )      level = 1.0;
    // The downbeat (2 kHz square) is relative amplitude 1.0; every other beat
    // (1 kHz square) is 0.7 of it - twmetronome.h's tone spec.
    cfg.accentLevel = (float) level;
    cfg.beatLevel   = (float) ( level * 0.7 );
    if( countInActive_ ) {
        // THE COUNT-IN GRID IS ANCHORED AT THE RECORD POSITION and counts N
        // bars forward from it, over the stopped lane's ordinary virtual
        // counter. It is heard BEFORE the take because the transport has not
        // started yet -- the playhead does not move at all during a count-in --
        // so "N bars of click, then recording begins at the locator" holds
        // without any position ever going negative (see sliveplanbuilder.cpp).
        //
        // The RANGE is what makes the count exact: the pump renders one to two
        // blocks ahead, so a plain "stop clicking now" would always let the
        // downbeat past the end through (twmetronome.h).
        cfg.gridOrigin = countInAnchor_;
        cfg.rangeStart = countInAnchor_;
        cfg.rangeEnd   = countInAnchor_ + countInTotal_;
    }

    if( !metronome_ || metronomeCfg_ != cfg ) {
        metronomeCfg_ = cfg;
        metronome_    = std::make_shared<twMetronomeSource>( cfg );
    }
    return metronome_;
}

offset_t SLiveMonitor::barFrames() const
{
    SProject *p = app_ ? app_->getCurrentProject() : nullptr;
    if( !p ) return 0;
    const int rate = app_->get303aEnvironment() ? app_->get303aEnvironment()->getSRate()
                                                : 48000;
    const offset_t n = (offset_t) p->tempoMap().barFrames( rate ).floorToInt();
    return n > 0 ? n : 0;
}

void SLiveMonitor::beginCountIn( offset_t frames )
{
    const HeardScope heard( this );   // QBX-143: monitoredInputsChanged
    if( frames <= 0 || !app_ ) return;
    countInTotal_  = frames;
    countInAnchor_ = app_->getGlobalLocatorPos();
    countInActive_ = true;
    // The click joins the plan and the lane opens; the stopped lane's virtual
    // counter runs FORWARD from the locator and the click's range covers
    // `[locator, locator + frames)`. THE BASELINE IS TAKEN AFTER refresh(),
    // because openLive() resets the ring - and its counters - when it opens the
    // device.
    refresh();
    if( pump_ ) pump_->requestReposition();
    countInBase_ = ringFramesDelivered();
}

void SLiveMonitor::muteCountIn()
{
    const HeardScope heard( this );   // QBX-143: monitoredInputsChanged
    if( !countInActive_ || countInTotal_ == 0 ) return;
    countInTotal_ = 0;          // an EMPTY click range; see the header
    refresh();
}

void SLiveMonitor::endCountIn()
{
    const HeardScope heard( this );   // QBX-143: monitoredInputsChanged
    if( !countInActive_ ) return;
    countInActive_ = false;
    countInTotal_  = 0;
    refresh();
}

offset_t SLiveMonitor::countInRemainingFrames() const
{
    if( !countInActive_ ) return 0;
    const std::uint64_t d = ringFramesDelivered();
    // A ring reset under us (a device re-open) restarts the count rather than
    // wrapping the subtraction into an eternity of remaining frames.
    if( d < countInBase_ ) countInBase_ = d;
    const offset_t done = (offset_t) ( d - countInBase_ );
    return countInTotal_ > done ? ( countInTotal_ - done ) : (offset_t) 0;
}

// --- the plan ---------------------------------------------------------------

void SLiveMonitor::publishPlan( const SLiveClosure &closure,
                                std::uint64_t flipEpoch,
                                std::uint64_t flipEpochPrime,
                                const std::vector<const STrack *> &flux,
                                bool keptReposition,
                                TailMode tailMode )
{
    // QBX-493: free what the pump retired before building the next plan, so
    // finalize() finds their rings back in the pool.
    if( pump_ ) pump_->drainRetired();
    std::shared_ptr<twSpeaker> spk = app_->getSpeaker();
    if( !spk ) return;

    // NO EXCLUSION, NO EPOCH GATE (proposal 21 L5). `flipEpoch` exists so the
    // RT does not sum a ring entry onto a root page that still CONTAINS the
    // armed track. A lane with no track members - a metronome-only one - nulled
    // no plug and bumped nothing, so there is nothing for the page to be too
    // old for, and passing an epoch here would gate the click off until an
    // unrelated re-freeze happened to land.
    //
    // The same holds for a lane whose members are ALL held by arrangements
    // (QBX-286): the master's root page never contained them and never will,
    // so there is no page to wait for. topLevel is master-only, so an empty
    // one covers both.
    if( closure.topLevel.empty() ) { flipEpoch = 0; flipEpochPrime = 0; }

    SLivePlanBuilder::Params p;
    p.mixer       = rootMixer();
    p.sampleRate  = app_->get303aEnvironment() ? app_->get303aEnvironment()->getSRate()
                                               : 48000;
    p.width       = (idx_t) app_->masterChannels();
    p.playing     = app_->isPlaying();
    p.recording   = app_->isRecordingActive();
    p.locator     = app_->getGlobalLocatorPos();
    p.flipEpoch      = flipEpoch;
    p.flipEpochPrime = flipEpochPrime;
    p.flux           = flux;
    // QBX-454: the departing members of a hand-back are the tail's.
    if( tailMode != TailMode::None ) p.tail = flux;
    if( audio::AudioBackend *b = spk->getBackend() )
        p.blockFrames = (length_t) b->getConfig().bufferFrames;
    if( p.blockFrames <= 0 ) p.blockFrames = 1024;

    // PROPOSAL 60 M10: the constrain switch, the crossfade the pump uses when a
    // delay moves (the RT's own 2.5 ms, at the device rate, which the live
    // lane requires to be the project rate), and the plan being replaced, so
    // its delay lines can hand over their history.
    p.constrain  = constrainDelayCompensationOption();
    if( const std::uint32_t f = spk->liveCrossfadeFrames() ) p.fadeFrames = f;
    const std::shared_ptr<const twLivePlan> previous = pump_ ? pump_->plan() : nullptr;
    p.previous   = previous.get();

    // THE CLICK (proposal 21 L5). A synthetic plan track at the output; it owns
    // no STrack and live-owns nothing, so nothing above this line changes.
    p.metronome = ensureMetronome( closure.metronome );

    // One source object per source track, rebuilt with the plan: the scratch
    // and the channel map are sized HERE, on the main thread, so the pump's
    // pull() allocates nothing.
    //
    // ...and ONE FAN-OUT PER BRIDGE for all of them (QBX-401): the bridge's
    // live ring is a pop, so every armed track of a device must read the one
    // block the fan-out took, never pop the ring itself -- two tracks on one
    // input used to split the stream between them. Keyed by the bridge, so a
    // build that reopened the device mid-way starts a fresh one.
    sources_.clear();
    std::shared_ptr<SLiveInputFanout> fanout;
    SLivePlanBuilder::SourceFn fn =
        [this, &closure, &p, &fanout]( STrack *t ) -> std::shared_ptr<twLiveInputSource> {
            if( !ensureInput( t ) ) return nullptr;
            if( !fanout || fanout->bridge() != bridge_.get() )
                fanout = std::make_shared<SLiveInputFanout>( bridge_.get(), p.blockFrames );
            auto src = std::make_shared<SLiveAudioInputSource>(
                fanout, t->trackInputChannelMask(), (idx_t) t->getChannels() );
            sources_.push_back( src );
            return src;
        };

    std::shared_ptr<twLivePlan> plan = SLivePlanBuilder::build( closure, p, fn );
    // QBX-454: THE TAIL. A new hand-back makes its buffer here, on the main
    // thread, at the width of the sum the pump plays it into (the departing
    // members' parent, or the output when one of them IS the output): the
    // 4 s tail cap (twPluginSlotProcessor::kMaxPreRollSeconds, the shell's
    // kDisarmTailMaxMs), ~1.5 MB for a stereo project whatever the number of
    // departing members (it holds their sum). It may end early on silence
    // only when nothing it renders is fed by events (no instrument): a held
    // or sequenced note is never "silent for good".
    if( plan && tailMode != TailMode::None ) {
        if( plan->tailTracks.empty() ) {
            if( tailMode == TailMode::NewTail ) tail_.reset();
        } else if( tailMode == TailMode::NewTail ) {
            const int at = plan->tailParent >= 0 ? plan->tailParent : plan->outputTrack;
            const idx_t ch = ( at >= 0 && at < (int)plan->tracks.size() )
                                 ? plan->tracks[(std::size_t)at].channels : p.width;
            bool anyGenerator = false;
            for( const WantedProc &w : wantOwned_( tailLeaving_.ordered, {} ) )
                if( w.proc && w.proc->isGenerator() ) anyGenerator = true;
            tail_ = std::make_shared<twLiveTail>(
                ch, (length_t)p.sampleRate * (length_t)audio::twPluginSlotProcessor::kMaxPreRollSeconds,
                p.fadeFrames, !anyGenerator, (length_t)p.sampleRate );
            plan->tail = tail_;
        } else if( tail_ ) {
            plan->tail = tail_;
        }
    }
    // QBX-437: the generation the ring entries carry, which the disarm cut
    // compares against. Every publication, built or not, takes a number, so
    // a cut taken as "everything published so far" is exactly that.
    ++planGen_;
    if( plan ) plan->generation = planGen_;
    // QBX-528: every Closure plan handed to the pump, and those that carried
    // a disarm prime (which the ring would honour on the whole master).
    if( plan && !plan->masterLinear ) {
        ++closurePlans_;
        if( plan->flipEpochPrime != 0 ) ++closurePrimes_;
    }
    if( !plan ) {
        if( pump_ ) pump_->setPlan( nullptr );
        spk->setLiveBackingDelay( 0 );   // proposal 60 M10: no lane, no D
        return;
    }
    // PROPOSAL 60 M10 (D3, D12, trap T4): THE BACKING DELAY reaches the RT
    // BEFORE the pump adopts the plan that assumes it, and before a closure
    // re-root below (whose seek then reads the root at path - D). A running
    // engine retargets under M8's flip; the epoch it flips on is the master's
    // content epoch after the path was re-published (an arm re-wired the
    // master, so path(root) may have moved too). The ring's gate must open on
    // THAT page and no earlier: an entry built for the new D summed onto a
    // root read at the old offset is exactly T4. So a plan that gates at all
    // gates on the newer epoch.
    spk->setLiveBackingDelay( plan->backingDelay,
                              plan->masterLinear ? plan->flipEpoch : 0 );
    if( plan->masterLinear )
        plan->flipEpoch = twlive::ringGateEpoch( plan->flipEpoch, rootEpoch() );
    ensurePump();
    if( !pump_ ) return;
    // THE SPEAKER LEARNS THE MODE WITH THE PLAN, and BEFORE the pump starts
    // producing for it. The other order has a window in which the ring already
    // carries the whole master while the RT is still adding the frozen root
    // page -- the doubling, for as long as one callback.
    //
    // AC3.1's ENGINE HALF travels with it. Under a Closure the frozen lane is
    // RE-ROOTED to the mixer's bus sum -- BELOW the master chain -- so that
    // freezing a root page stops running the master lane's processors on a
    // revalidation worker while the pump renders those same instances (design
    // D4b option 1). The speaker holds the root rather than the engine, so an
    // engine minted later by a transport start inherits it.
    const bool closureNow = !plan->masterLinear;
    SStdMixer *rootMix = rootMixer();
    if( std::shared_ptr<twSpeaker> spk = app_ ? app_->getSpeaker()
                                              : std::shared_ptr<twSpeaker>() ) {
        std::shared_ptr<twComponent> underMaster;
        if( closureNow && rootMix ) underMaster = rootMix->masterMixComponent();
        // LEAVING a closure releases OWNERSHIP FIRST, because the guard fires
        // on whoever is not the pump: re-rooting back above the master while
        // its processors are still owned would make the next root freeze
        // refuse and count. Entering is the mirror image and is handled inside
        // setLiveMasterClosure, which pushes the root before raising the flag.
        if( !closureNow ) setMasterLaneOwned( rootMix, false );
        spk->setLiveMasterClosure( closureNow, underMaster );
        if( closureNow ) {
            // BETWEEN the re-rooting and the ownership, never outside it: the
            // re-root stops new root demands and this kills the ones already
            // queued, so that by the time the processors are owned there is no
            // worker on its way to them. See retireMasterLaneNodes.
            retireMasterLaneNodes( rootMix );
            setMasterLaneOwned( rootMix, true );
        }
    }
    pump_->setPlan( plan, keptReposition );
    pump_->start();
    publishedSignature_ = planSignature();
    ++plansPublished_;
}

// PROPOSAL 60 M8: a plugin's real latency change is a plan input like a solo
// or a fader. refresh() is THE rebuild trigger; it republishes when a live
// lane exists and does nothing otherwise.
void SLiveMonitor::pluginLatencyChanged()
{
    const quint64 before = plansPublished_;
    refresh();
    if( plansPublished_ > before ) ++latencyRepublishes_;
}

// --- the triggers -----------------------------------------------------------

bool SLiveMonitor::masterShapeRefusesMonitoring()
{
    SStdMixer *mixer = rootMixer();
    if( !mixer ) return false;

    // THE MASTER-SHAPE PRECONDITION (design D3).
    //
    // "root(unarmed) + ring" is exact only while the master is a unity sum
    // followed by an identity map. Since proposal 45 M3 the OTHER mode is
    // wired for one class of reason and still refused for the other, and the
    // split is `twMasterShape::fromMasterLane`:
    //
    //  * THE MASTER LANE doing something -- an insert, a fader, a mute, an
    //    automation lane -- is RENDERABLE. The plan builder gives the pump's
    //    master node that lane's inserts and gain envelope (AC3.2), the pump
    //    reads the unarmed tracks as per-track `frozenInputs`, and twSpeaker
    //    stops adding the frozen root page (setLiveMasterClosure). The
    //    arrangement is heard once, through the master, from the ring.
    //
    //  * THE MIXER's own sum -- a non-unity input level, a non-identity
    //    channel map, a width disagreement -- is still REFUSED, because the
    //    pump has NO per-input level anywhere: a plan built for that shape
    //    would silently drop it. One log line naming the reason, and the
    //    arrangement keeps playing untouched.
    {
        const twlive::twMasterShape shape = twlive::checkMasterShape(
            mixer->masterMixComponent().get(),
            mixer->masterRewireComponent().get(),
            (idx_t) app_->masterChannels(),
            sliveplan::masterChainStateOf( mixer ) );
        // PROPOSAL 45 M3 / D4b: a LANE-CAUSED non-linear master is renderable
        // as a CLOSURE -- the pump renders the whole arrangement through the
        // master lane's own chain and gain -- while a MIXER-CAUSED one (a
        // non-unity sum, a non-identity map) is not, and is still refused.
        // Hence the two-part condition rather than `!shape.linear()`.
        //
        // GETTING HERE COST TWO ROUNDS OF DIAGNOSIS AND THE FIRST ROUND'S
        // FINDINGS WERE ALL WRONG. The write-up is in
        // plan/proposed/45_SYSTEM_LANES.md, M3; what a reader needs here is
        // the one structural fact it turned up:
        //
        //   AC3.1 CANNOT BE "STOP PULLING THE FROZEN LANE". twSpeaker
        //   publishes the transport position from engine->currentPosition()
        //   AFTER the frozen pull, so suppressing the pull stops the playhead
        //   -- measured, the demand position stayed at 0 for a whole 5.2 s run
        //   and the unarmed track went silent. The suppression drops the SUM
        //   and keeps the pull; see the comment at twspeaker.cc's
        //   `frozenPlaying`.
        //
        // Measured with that in place, over [168000, 216000) -- past the
        // priming lag AND inside the material, both of which a first attempt
        // got wrong -- with an unarmed track at -12 dB carrying
        // test_autosaw.wav and an armed, monitored track on the paced file
        // input through a 0.25 gain, master insert 2.0x:
        //
        //   ring alone, Closure                0.164143   closed form 0.164142
        //   root + ring, LINEAR                0.101661   closed form 0.100505
        //   root + ring, Closure               0.201039   closed form 0.201010
        //   root at -6 dB + ring, Closure      0.283832   closed form 0.283790
        //
        // and the root-presence discriminator (raise the unarmed track 6 dB,
        // watch the output) reads 1.4118 against a closed form of 1.4118. It
        // read 1.0046 -- the arrangement absent -- before the AC3.1 rebuild.
        //
        // HEADROOM IS PART OF THE MEASUREMENT, not housekeeping: an earlier
        // probe put a 2.0x master over full-scale sources and clipped the
        // 16-bit capture at peak exactly 1.0000, which read as an
        // unexplained ~11 % shortfall and was very nearly written up as one.
        if( !shape.linear() && !shape.fromMasterLane ) {
            if( lastRefusal_.isEmpty() ) {
                lastRefusal_ = QStringLiteral(
                    "the master is not a unity sum with an identity map (%1); "
                    "live monitoring is off" ).arg( QString::fromUtf8( shape.reason ) );
                TW_LOGW( "shell", "[LIVE] %s", lastRefusal_.toStdString().c_str() );
            }
            return true;
        }
    }
    return false;
}

void SLiveMonitor::refresh()
{
    const HeardScope heard( this );   // QBX-143: monitoredInputsChanged
    planSkips_.clear();
    attachSkips_.clear();
    if( refreshPlan_() ) reportSkips_();
    // What this refresh acted on, for onModelChanged() to compare with. Read
    // AFTER the rebuild and from the model, so a refresh that refused (a
    // master shape, a device rate) is not asked again until something moves.
    //
    // THE TRANSPORT STATE IT WAS COMPUTED FOR IS KEPT WITH IT, and the
    // comparison is made for that state, never for the flags as they stand
    // at the edit. A transport edge is the transport triggers' business: a
    // take's own placement is an action, submitted by SAudioRecorder::stop()
    // after the capture went inactive and BEFORE the transport stops, and
    // compared against the live flags it read as "monitor Auto, playing, not
    // recording" - a disarm, the input closed under the recorder's hold, and
    // an arm again a moment later at the stop.
    if( app_ ) {
        appliedPlaying_   = ( pendingPlaying_ >= 0 ) ? ( pendingPlaying_ != 0 )
                                                     : app_->isPlaying();
        appliedRecording_ = app_->isRecordingActive();
    }
    appliedDerivation_ = derivationNow_();
    // QBX-465 (inv. 107): THE REBUILD MAY HAVE ASKED THE DEVICE FOR A CHANNEL
    // IT CANNOT OPEN WHILE RUNNING - an input picked or changed on an armed
    // track, a second armed track on another input. Landed here, after the
    // rebuild, so it re-opens the lane this refresh just published.
    reconcileInputChannels_();
}

// --- re-deriving after an edit (QBX-384/385, shell inv. 94) -----------------

bool SLiveMonitor::sameLiveShape( const SLiveClosure &a, const SLiveClosure &b )
{
    // THE SHAPE, not only the membership (QBX-384): a member that changed
    // ROOT (extract-arrangement takes the same STrack into a new arrangement)
    // or became top-level keeps every pointer in `ordered` and still needs a
    // different plan - an `arrangement` node, a different exclusion.
    if( a.ordered != b.ordered || a.sources != b.sources || a.midiFeeds != b.midiFeeds
        || a.heldOnly != b.heldOnly
        || a.topLevel != b.topLevel || a.outsideMaster != b.outsideMaster
        || a.arrangements.size() != b.arrangements.size() )
        return false;
    for( std::size_t i = 0; i < a.arrangements.size(); ++i )
        if( a.arrangements[i].mixer != b.arrangements[i].mixer
            || a.arrangements[i].topLevel != b.arrangements[i].topLevel )
            return false;
    return true;
}

std::vector<std::uintptr_t> SLiveMonitor::derivationOf_( const SLiveClosure &c ) const
{
    std::vector<std::uintptr_t> sig;
    auto put = [&sig]( std::uintptr_t v ) { sig.push_back( v ); };
    auto str = [&put]( const QString &s ) { put( (std::uintptr_t) qHash( s ) ); };
    put( 0xA1 ); for( STrack *t : c.ordered )       put( (std::uintptr_t) t );
    put( 0xA2 ); for( STrack *t : c.sources )       put( (std::uintptr_t) t );
    put( 0xA3 ); for( STrack *t : c.topLevel )      put( (std::uintptr_t) t );
    put( 0xA4 ); for( STrack *t : c.outsideMaster ) put( (std::uintptr_t) t );
    put( 0xA5 );
    for( const SLiveClosure::Arrangement &a : c.arrangements ) {
        put( (std::uintptr_t) a.mixer );
        for( STrack *t : a.topLevel ) put( (std::uintptr_t) t );
        put( 0xA6 );
    }
    // Each feed with WHAT IT ATTACHES TO: the consumer's slot-0 processor and
    // the thru route - the key attachLiveEvents() compares (QBX-385).
    put( 0xA7 );
    for( const SLiveMidiFeed &f : c.midiFeeds ) {
        put( (std::uintptr_t) f.armed );
        put( (std::uintptr_t) f.consumer );
        str( f.port );
        put( (std::uintptr_t)( f.channel + 1 ) );
        SPluginSlot *slot = f.consumer ? f.consumer->instrumentSlot() : nullptr;
        put( (std::uintptr_t) ( slot ? slot->getProcessor().get() : nullptr ) );
        QString thruPort;
        int     thruChannel = -1;
        thruRouteFor_( f, thruPort, thruChannel );
        str( thruPort );
        put( (std::uintptr_t)( thruChannel + 1 ) );
    }
    // QBX-434: each audition hold with the processor it attaches to.
    put( 0xA8 );
    for( const SLiveClosure::Audition &a : c.auditions ) {
        put( (std::uintptr_t) a.edited );
        put( (std::uintptr_t) a.consumer );
        SPluginSlot *slot = a.consumer ? a.consumer->instrumentSlot() : nullptr;
        put( (std::uintptr_t) ( slot ? slot->getProcessor().get() : nullptr ) );
    }
    // NOT the skip reasons: a reason is diagnostics and never republishes a
    // plan (item 11). onModelChanged() re-reports them on its own.
    // The owned set, so a plugin added to, removed from or moved out of a
    // live member is noticed though nothing above moved.
    put( 0xA9 );
    for( const WantedProc &w : wantOwned_( c.ordered, c.arrangements ) )
        put( (std::uintptr_t) w.proc.get() );
    return sig;
}

SLiveClosure SLiveMonitor::closureNow_() const
{
    // For the transport state the last refresh() acted on (see refresh()):
    // only the MODEL is compared here.
    if( !app_ || !rootMixer() ) return SLiveClosure();
    return computeLiveClosure( appliedPlaying_, appliedRecording_ );
}

std::vector<std::uintptr_t> SLiveMonitor::derivationNow_() const
{
    if( !app_ || !rootMixer() ) return {};
    return derivationOf_( closureNow_() );
}

void SLiveMonitor::onModelChanged()
{
    const HeardScope heard( this );   // QBX-143: monitoredInputsChanged
    // A render's suspension comes back as a fresh arm (resumeAfterRender), and
    // a signal from any project but the current one says nothing about it.
    if( !app_ || suspendedForRender_ ) return;
    SProject *p = app_->getCurrentProject();
    if( !p || sender() != p ) return;
    // SYNCHRONOUS, from inside the action chokepoint, and that is the point:
    // a removed track is still pinned by the inverse the edit just produced,
    // so the disarm path below reaches a live object. A tick 40 ms later
    // could find it freed by a queued delete (the rejected design: see the
    // contract, inv. 94).
    if( !rootMixer() ) return;
    const SLiveClosure c = closureNow_();
    const std::vector<std::uintptr_t> now = derivationOf_( c );
    if( now != appliedDerivation_ ) {
        if( !sameLiveShape( c, current_ ) || current_.empty() || !departing_.empty() ) {
            // THE LIVE SET OR ITS SHAPE MOVED: the whole arm/disarm protocol,
            // THROUGH liveLanesChanged(), the one arm trigger, so every reader
            // of liveLanesMayHaveChanged() (the arm buttons, the sampler key
            // taps) hears the same re-derivation an arm verb would raise.
            TW_LOGD( "shell", "[LIVE] the model moved under the live path: re-deriving" );
            app_->liveLanesChanged();
            return;
        }
        // NO MEMBER MOVED; A CHAIN DID (a plugin added to, removed from or
        // swapped in a live member). The owned set and the sources follow,
        // and the plan is republished the way pumpEdits() republishes a fader
        // move: with NO epoch gate. Nothing joined or left the frozen sum, so
        // there is no root page to wait for, and gating on the epoch this
        // edit bumped would cut the monitored signal while the root re-freezes
        // - mid-take, with monitoring on.
        TW_LOGD( "shell", "[LIVE] a live chain moved: re-attaching" );
        if( masterShapeRefusesMonitoring() ) {
            tearDownLiveForRefusal();
        } else {
            attachSkips_.clear();
            current_.auditions = c.auditions;   // QBX-434, as refresh()'s fast path
            syncOwned_( current_ );
            attachLiveEvents( current_ );
            publishPlan( current_, 0, 0 );
            planSkips_ = c.skipped;
            reportSkips_();
        }
        appliedDerivation_ = now;
        return;
    }
    // ONLY A REASON MAY HAVE MOVED (an armed track that is not live, whose
    // reason an edit changed). Re-reported, never a plan rebuild (item 11).
    auto sameSkips = []( const std::vector<SLiveSkip> &a, const std::vector<SLiveSkip> &b ) {
        if( a.size() != b.size() ) return false;
        for( std::size_t i = 0; i < a.size(); ++i )
            if( a[i].track != b[i].track || a[i].reason != b[i].reason ) return false;
        return true;
    };
    if( !sameSkips( c.skipped, planSkips_ ) ) {
        planSkips_ = c.skipped;
        reportSkips_();
    }
}

// The plan half of refresh(). False when no plan was computed (no app, a
// render in flight, no mixer): the reasons last reported then stand.
bool SLiveMonitor::refreshPlan_()
{
    if( !app_ || suspendedForRender_ ) return false;
    SStdMixer *mixer = rootMixer();
    if( !mixer ) {
        // NO MIXER MEANS NO PROJECT, and whatever the live state still names
        // belonged to the one that went away. projectAboutToChange() has
        // normally emptied it already; if anything survived, it is FORGOTTEN
        // here rather than torn down, because those tracks may be freed by now.
        // A bare `return` was the File -> Close SIGSEGV: the pump and the
        // demand tick lived on and read the dead tracks 40 ms later.
        forgetLiveState();
        return false;
    }

    const bool playing = ( pendingPlaying_ >= 0 ) ? ( pendingPlaying_ != 0 )
                                                  : app_->isPlaying();
    SLiveClosure want = computeLiveClosure( playing, app_->isRecordingActive() );
    planSkips_ = want.skipped;
    // A LIVE LANE EXISTS IFF armed u monitor u metronome (design D9), where
    // the monitor half needs `mixer/monitorArming=any` since QBX-260 and is
    // empty on the default. The metronome owns no track, so it joins as a
    // FLAG and leaves the whole arm/disarm protocol below untouched.
    const bool clickWhileRecording = SSettings::instance()
        .value( SOpt::ClickWhileRecording,
                SOpt::def( SOpt::ClickWhileRecording ) ).toBool();
    want.metronome = sliveplan::metronomeWanted(
        metronomeEnabled(), playing, app_->isRecordingActive(), countInActive_,
        clickWhileRecording );

    const bool sameSet = sameLiveShape( want, current_ )
                         && ( want.metronome == current_.metronome );
    if( sameSet ) {
        // Nothing structural moved: only the transport, the fader or an insert
        // did. Rebuild and republish -- a plan is a SNAPSHOT, so a fader move
        // on a closure member is only heard once a new one is built (design
        // section 3's rebuild triggers).
        //
        // The live sources are re-offered too, and it is NOT a no-op: the
        // transport half of the clock lives there, and a Play/Stop with the
        // same closure is exactly the case where the mapping changes and the
        // set does not.
        // empty() accounts for the metronome, so a click-only lane republishes
        // here too - which is what a tempo edit while playing needs.
        if( !current_.empty() ) {
            // THE SHAPE IS RE-ASKED HERE, and this is the whole point of the
            // extraction: an insert, a fader, a mute or an automation lane on
            // the master moves NO membership, so this is the ONLY route a
            // master change reaches while a track is already monitoring - and
            // for a track whose monitor mode is ON it is also the route ARMING
            // takes, because such a track was in the live set before it was
            // armed.
            if( masterShapeRefusesMonitoring() ) {
                tearDownLiveForRefusal();
                return true;
            }
            // NO MEMBER MOVED, BUT THEIR CHAINS MAY HAVE (QBX-385): a plugin
            // added to a live member is the pump's from now on, one removed
            // or moved out of it is handed back - before the attach, which
            // may move a live source onto a new processor.
            // QBX-434: a hold on a consumer that is a source already (an
            // armed audio-input instrument) moves no member; it is taken here.
            current_.auditions = want.auditions;
            syncOwned_( current_ );
            attachLiveEvents( current_ );
            // QBX-454: a tail in flight keeps the tail plan (a fader move or a
            // transport edge republishes it; a stop's reposition cancels the
            // tail in the pump, and checkDisarmTail_ finishes the hand-back).
            if( tailStage_ != TailStage::None ) publishWithTail_();
            else publishPlan( current_, rootEpoch(), 0, armWindowFlux_() );
        }
        return true;
    }

    // --- the DISARM half, first: members that are leaving ------------------
    SLiveClosure leaving;
    for( STrack *t : current_.ordered )
        if( !want.contains( t ) ) leaving.ordered.push_back( t );
    // An arrangement whose LAST member leaves takes its master lane with it
    // (QBX-286); one that keeps a member keeps the lane owned.
    auto holdsMixer = []( const SLiveClosure &c, const SStdMixer *m ) {
        for( const SLiveClosure::Arrangement &a : c.arrangements )
            if( a.mixer == m ) return true;
        return false;
    };
    for( const SLiveClosure::Arrangement &a : current_.arrangements )
        if( !holdsMixer( want, a.mixer ) ) leaving.arrangements.push_back( a );
    // QBX-436: does the ROOT PAGE's content change? Only when a TOP-LEVEL
    // member of the master leaves it (the page takes that member back) or
    // joins it (the page loses it). A child of a folder that stays live was
    // never in the root page - its folder is nulled there - so the epoch gates
    // have nothing to wait for and would cut the whole folder while the root
    // re-freezes. An arrangement member is not in `topLevel` either (QBX-286).
    auto inTop = []( const SLiveClosure &c, const STrack *t ) {
        return std::find( c.topLevel.begin(), c.topLevel.end(), t ) != c.topLevel.end();
    };
    bool topLeaving = false, topArriving = false;
    // QBX-438: WHICH top-level members flip - the flux of the flip's plan.
    std::vector<const STrack *> topLeavingSet, topArrivingSet;
    for( STrack *t : current_.topLevel )
        if( !inTop( want, t ) ) { topLeaving = true; topLeavingSet.push_back( t ); }
    for( STrack *t : want.topLevel )
        if( !inTop( current_, t ) ) { topArriving = true; topArrivingSet.push_back( t ); }
    // The ring is summed onto the root page only over a LINEAR master; under
    // a Closure the RT plays the ring alone and there is nothing to double.
    const std::shared_ptr<const twLivePlan> held = pump_ ? pump_->plan() : nullptr;
    const bool linearNow = !held || held->masterLinear;

    // QBX-454: does anything ARRIVE in this pass (computed again below, as the
    // arm half's `arriving`)? A hand-back's pre-rendered tail is only for a
    // pass that only takes members away; and a tail still in flight is
    // finished FIRST when something arrives - an arriving member may be a
    // departing one (a re-arm), whose processors the tail worker may still
    // be rendering.
    bool arrivingNow = false;
    for( STrack *t : want.ordered )
        if( !current_.contains( t ) ) arrivingNow = true;
    for( const SLiveClosure::Arrangement &a : want.arrangements )
        if( !holdsMixer( current_, a.mixer ) ) arrivingNow = true;
    if( arrivingNow && tailStage_ != TailStage::None && disarmTimer_->isActive() ) {
        disarmTimer_->stop();
        finishDisarm();
    }

    bool tailNow = false;
    if( !leaving.ordered.empty() ) {
        // A second disarm while a tail is in flight finishes the first one
        // synchronously: two overlapping tails would race over setLiveOwned.
        if( disarmTimer_->isActive() ) { disarmTimer_->stop(); finishDisarm(); }

        retireClosureNodes( leaving );
        // THE LIVE EVENT SOURCE GOES FIRST (design D4's disarm order): the
        // all-notes-off flush is asked for while the processor still HAS the
        // source, and the source is detached before ownership - never after,
        // because setLiveOwned(false) drops it anyway and the flush would then
        // have nowhere to land.
        detachLiveEvents( leaving );
    }

    // QBX-454 (design S; the author's handback-tail-is-pre-rendered-no-
    // second-renderer; shell inv. 97 item 3 (k)): A HAND-BACK WHILE PLAYING
    // PRE-RENDERS THE DEPARTING MEMBERS' TAIL. They stay live-owned and wired
    // out; the tail plan names them as its tail, so the pump hands them to
    // its worker at its next block and plays what the worker renders ahead.
    // The release, the cut, the page hold and the un-wire below are DEFERRED
    // to completePreRender_(), once the worker is done (checkDisarmTail_):
    // from then on the freeze path has the instances to itself - no pump
    // tail block between its pages (QBX-445's ring-side step, QBX-439 (j)'s
    // resumes) and no re-pre-roll on the live thread (QBX-440's starved
    // staying track). When members STAY they get the tail too (QBX-440): the
    // tail plan stays published until the re-summed page is served.
    // For a top-level member (the root page, or under a Closure the master
    // node's frozen input, takes it back), while playing, with a running pump,
    // and in a pass that takes members away only; otherwise the disarm hands
    // back at once, as before.
    // QBX-527 (the author's closure-handback-is-pre-rendered-too; shell inv. 97
    // item 3 (k) as amended): UNDER A CLOSURE TOO. Handed back at once, the
    // departing track became a frozen input of the master node in the same
    // pass, and the pump's first read of it - within its lead - met a root
    // page the freeze path was only starting to render: one block of that
    // track silent (frozenInputMisses), ~1 run in 15. The tail worker renders
    // it into the tail's buffer, the pump sums that at the master node
    // (tailParent, before the master chain), and the plan that reads the
    // frozen root waits until its pages are there (checkDisarmTail_).
    const bool preRender = !leaving.ordered.empty() && topLeaving &&
                           !arrivingNow && app_->isPlaying() && liveOpened_ &&
                           pump_ && pump_->running();
    if( preRender ) {
        tailClosure_    = !linearNow;
        departing_      = current_;
        tailLeaving_    = leaving;
        tailLeavingTop_ = topLeavingSet;
        tailStage_      = TailStage::PreRender;
        disarmEpoch_    = 0;   // read when the members are un-wired
        tailReleasedAtStart_ = audio::twPluginSlotProcessor::liveReleasedRenders();
        // QBX-485: THE ARM WINDOW - pages older than the members' arm hold
        // them; their tail must not be summed over one (see armEpochOf_).
        {
            std::uint64_t A = 0;
            for( const STrack *t : topLeavingSet ) {
                auto it = armEpochOf_.find( t );
                if( it != armEpochOf_.end() ) A = std::max( A, it->second );
            }
            // QBX-527: not under a Closure - no root page is summed under the
            // ring there, and a window gates an entry that is the whole master.
            if( A > 1 && !tailClosure_ )
                if( std::shared_ptr<twSpeaker> spk = app_->getSpeaker() )
                    spk->liveRing().setRetake( 1, A, SLivePlanBuilder::fluxTagOf( topLeavingSet ) );
            TW_LOGD( "shell", "[LIVE] disarm tail: arm window [1, %llu) (tag %llu, root epoch %llu)",
                     (unsigned long long) A,
                     (unsigned long long) SLivePlanBuilder::fluxTagOf( topLeavingSet ),
                     (unsigned long long) rootEpoch() );
        }
        publishPlan( current_, 0, 0, topLeavingSet, false, TailMode::NewTail );
        if( tail_ ) {
            ++tailPreRenders_;
            tailPlanLive_  = true;
            tailStartedMs_ = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch() ).count();
            TW_LOGI( "shell", "[LIVE] disarm while playing: %d departing member(s) pre-rendered "
                     "by the pump's tail worker; the hand-back follows when it is done",
                     (int)topLeavingSet.size() );
        } else {
            // No tail could be built for this plan (the departing members do
            // not share one sum): hand back at once, as a disarm always did.
            completePreRender_( /*republish=*/true );
            tailPlanLive_ = true;
        }
    } else if( !leaving.ordered.empty() ) {
        // OWNERSHIP IS RELEASED BEFORE THE RE-WIRE, and that order is the
        // whole correctness of the hand-back.
        //
        // Releasing it AFTER looks safer and is wrong: the freeze path would
        // regain the chain while the processors were still live-owned, the
        // very next root page would be frozen as SILENCE for those tracks, and
        // the epoch gate would flip the RT onto it - measured as a folder that
        // went quiet for the whole tail. Releasing it here, while the
        // exclusion is still applied, means no freeze can reach the chain yet
        // (planPage skips a nulled plug), so the release is safe AND the first
        // re-summed page carries real audio.
        setClosureOwned( leaving, false );
        for( STrack *t : leaving.ordered ) t->setLiveOwnedLane( false );
        // THE DISARM CUT (QBX-437), BEFORE the un-wire's bump. Every entry
        // already queued - up to a lead of them, built by the previous plan
        // with an ARM gate or none - holds the departing track as surely as a
        // tail entry does. Left alone, a re-summed page landing inside the lead
        // had them summed on top of it: the track doubled for one or two
        // blocks (measured on main: rms 0.223 = 2 x 0.111 for 1024 frames).
        // T is the first epoch the un-wire can produce; published before the
        // bump, no page that new can be served before the RT sees the cut.
        //
        // QBX-438: and THE PAGE HOLD, on the same terms. Those queued entries
        // are right over the page they were queued for (it lacks the departing
        // track); the RT keeps that page until it reaches the first entry of a
        // later plan - the tail, whose flux layer (the departing members
        // alone) the gate takes, or, when members stay, the plan without the
        // departing ones - so a member that STAYS is never cut with them. The
        // cut stays as the fallback for a hold the engine could not keep (no
        // older page covering the position): it gates a queued entry's flux
        // when that flux is the departing members' (`fluxTag`), and the entry
        // whole otherwise.
        const std::uint64_t flipPrime = topLeaving ? rootEpoch() + 1 : 0;
        if( flipPrime && linearNow ) {
            if( std::shared_ptr<twSpeaker> spk = app_->getSpeaker() ) {
                spk->liveRing().setDisarmCut( flipPrime, planGen_ + 1,
                                              SLivePlanBuilder::fluxTagOf( topLeavingSet ) );
                if( app_->isPlaying() )
                    spk->liveRing().setPageHold( flipPrime, planGen_ + 1 );
            }
        }
        applyExclusion( leaving );

        // THE TAIL: the departing members are STILL RENDERED by the pump (on
        // processors it no longer owns exclusively, which is safe for exactly
        // the length of the tail and is the price of a gap-free hand-back),
        // and every entry carries flipEpochPrime - so the RT keeps summing the
        // ring while the root page it serves still LACKS them, and stops the
        // moment the re-summed one lands (design D2).
        //
        // QBX-528: UNDER A CLOSURE THE TAIL PLAN CARRIES NO PRIME. The RT plays
        // the ring alone there, so there is no page for a departing member to
        // be doubled on - and an entry is the WHOLE master: gated by the prime
        // once the served bus sum reached it, every channel dropped for the
        // rest of the block (measured: ~900 frames, ring gated:1). The cut
        // and disarmEpoch_ were linear-only already; the prime was not.
        departing_   = current_;
        disarmEpoch_ = linearNow ? flipPrime : 0;
        publishPlan( current_, 0, linearNow ? flipPrime : 0, topLeavingSet );
        tailPlanLive_ = true;
        // THE TAIL IS ONLY FOR A HAND-BACK THAT SOMEBODY IS LISTENING TO.
        // While the frozen lane is not PLAYING there is no root page being
        // served, so there is nothing for the ring to cover and no reason to
        // hold a processor the freeze path is about to want - and holding it
        // is exactly what would count `liveOwnedRefusals` for no benefit.
        tailNow = !app_->isPlaying();
        // ...and only for a member the root page will take back. A track held
        // by an arrangement never left the master's page, so the epoch the
        // tail waits for is already there and the ring would be cut at once
        // - silencing every master member still live (QBX-286); a child of a
        // folder that stays live is the same case (QBX-436).
        if( !topLeaving ) tailNow = true;
    }

    // --- the ARM half ------------------------------------------------------
    SLiveClosure arriving;
    for( STrack *t : want.ordered )
        if( !current_.contains( t ) ) arriving.ordered.push_back( t );
    for( const SLiveClosure::Arrangement &a : want.arrangements )
        if( !holdsMixer( current_, a.mixer ) ) arriving.arrangements.push_back( a );

    // `current_` MUST be the new set before finishDisarm() runs: that function
    // computes what is really gone as "departing minus current", and closes the
    // device when `current_` is empty. Finishing the tail against the OLD set
    // released nothing and left the device open - which then made every phase
    // of a case share one capture session.
    current_ = want;

    if( !leaving.ordered.empty() ) {
        if( tailNow ) finishDisarm();
        else {
            disarmStartedMs_ = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch() ).count();
            disarmTimer_->start();
        }
    }

    if( want.empty() ) {
        demandTimer_->stop();
        demands_.clear();
        // A METRONOME-ONLY LANE LEAVES THROUGH NO DISARM PATH. It live-owned
        // nothing and nulled no plug, so `leaving` is empty and finishDisarm()
        // will never run - which before L5 could not happen, because the only
        // way to reach an empty set was for a track to have left. Without this
        // the pump would keep clicking off the old plan forever.
        if( leaving.ordered.empty() && departing_.empty() ) {
            stopPump();
            ensureMetronome( false );
            closeInputIfUnused();
            if( liveOpened_ ) {
                if( std::shared_ptr<twSpeaker> spk = app_->getSpeaker() ) {
                    // Clear the mode BEFORE closing: a stale "closure" left on
                    // the speaker would suppress the frozen lane for a project
                    // that is merely playing, which is silence.
                    endMasterClosure();
                    spk->closeLive();
                }
                liveOpened_ = false;
            }
        }
        return true;
    }

    // THE MASTER-SHAPE PRECONDITION, asked on this route AND on the `sameSet`
    // fast path above (see masterShapeRefusesMonitoring's declaration for what
    // asking on only one of them cost).
    if( masterShapeRefusesMonitoring() ) {
        // Nothing is armed on this path, but a PREVIOUS pass may have left
        // live sources attached (the master can only stop being linear while
        // something is already monitoring). Dropping the closure without
        // dropping them would leave a ring being drained for a lane nobody
        // renders.
        detachLiveEvents( current_ );
        current_ = SLiveClosure();
        return true;
    }

    if( !arriving.ordered.empty() || !arriving.arrangements.empty() ) {
        // 1. wire + bump, 2. drain, 3. own, 4. read the epoch (below).
        //
        // QBX-451: THE EXCLUSION FIRST, the mirror of inv. 13's disarm (shell
        // inv. 104). Drained and owned before it, a freeze still reached the
        // chain through the ROOT: the drain releases a dropped node's
        // dependents to run with that input unbound (schedule inv. 10), and
        // the root mixer's node for a page in flight then pulled the
        // arriving top-level member through the legacy fallback - into a
        // slot the arm had just taken, answered with silence and counted
        // (live_folder_child_flip under load, `liveOwnedRefusals 1`). The
        // drain also completes the readahead's demand, so a re-demand inside
        // the window planned the chain afresh. With the plugs nulled first a
        // released node reads nothing of the member and planPage() skips it.
        //
        // The asset captures are still asked BEFORE anything flips (QBX-283):
        // the exclusion's per-member invalidate is what sets a build off, so
        // the hold has to be in place before it, as it was when the
        // ownership's own ask came first. setClosureOwned() asks again.
        if( !arriving.ordered.empty() ) {
            std::vector<SObject *> asked( arriving.ordered.begin(), arriving.ordered.end() );
            SCut::recheckLiveHoldEverywhere( asked );
        }
        for( STrack *t : arriving.ordered ) t->setLiveOwnedLane( true );
        // QBX-438: THE PAGE HOLD for an arm, before the bump. The pump keeps
        // what it has queued (step 7) - entries that LACK the arriving track,
        // right only over a page that still HAS it - so the RT keeps that page
        // until it reaches this plan's first entry. The first epoch the bump
        // can produce, as for the disarm epoch: no page that new can be served
        // before the hold is visible.
        if( topArriving && linearNow && liveOpened_ && app_->isPlaying() ) {
            if( std::shared_ptr<twSpeaker> spk = app_->getSpeaker() )
                spk->liveRing().setPageHold( rootEpoch() + 1, planGen_ + 1 );
        }
        applyExclusion( arriving );
        // ...then the drain, then the ownership: from here on no plan holds
        // the chain, so what the drain lets go of cannot reach it.
        retireClosureNodes( arriving );
        setClosureOwned( arriving, true );
    }
    // ...and only THEN the second event source (design D4): a live source
    // installed on a processor the freeze path still owns would be collected
    // by a freeze worker, which is the one reader it may not have. Outside the
    // `arriving` guard on purpose - a feed can change (a different port, a
    // different channel, a new armed child) while the closure does not.
    // The owned set first (QBX-385): a member that STAYED may have gained a
    // processor (it is taken) or lost one (it is handed back).
    syncOwned_( want );
    attachLiveEvents( want );
    // QBX-436: the arm gate only when a TOP-LEVEL member joins - the root page
    // then still contains it until the re-summed page lands. Otherwise the
    // root page's content did not change and a gate on the epoch this pass
    // bumped would silence the WHOLE live lane until the root re-froze.
    const std::uint64_t flipEpoch = topArriving ? rootEpoch() : 0;

    // 5. THE INPUT DEVICE, BEFORE the output one. The capture backend clears
    //    its recording at DEVICE start, and FileAudioInput anchors its pacing
    //    at startCapture(), so opening the input second would put a slice of
    //    leading silence into every monitored recording and make it look like
    //    monitoring latency. Opening it first costs nothing and makes
    //    `assert-monitor-latency` measure the thing it is named after.
    // QBX-434: never for an audition hold's member - it opens no microphone.
    for( STrack *t : current_.sources )
        if( !current_.isHeldOnly( t ) ) ensureInput( t );

    // 6. the output device. openLive() REFUSES a device rate that is not the project
    //    rate: the ring is stamped in PROJECT frames and the RT sums it
    //    straight into the device buffer, so the two only line up while the
    //    rates are equal. Refusing loudly beats monitoring at the wrong pitch.
    if( !liveOpened_ && !openLiveOrRefuse_() ) return true;

    // 7. publish, then one explicit reposition.
    //
    //    QBX-436: when no TOP-LEVEL member joined, onto the timeline already
    //    playing, KEEPING what the pump has queued - the root page did not
    //    change, so the queued blocks are as right as they were, and dropping
    //    them left the RT nothing until this plan's first block came back from
    //    its chase and pre-roll (a whole block of the lane at exactly 0).
    //    A top-level ARRIVAL still starts over at the clock's next frame: the
    //    queued blocks lack the arriving track, and the root page that lacks it
    //    too can land inside them (measured: the arriving track missing for
    //    1024 frames when they were kept).
    //
    //    QBX-438: a top-level ARRIVAL keeps the queued run too, now: the page
    //    hold above keeps the root page that still has the arriving track
    //    under the queued entries that lack it, and this plan's entries carry
    //    the arriving members as their FLUX, so the gate refuses only them on
    //    that page and the members already live are summed throughout. The
    //    new run it used to open made the RT drop the queue and starve a block
    //    while the pump pre-rolled (measured on main: the staying track
    //    silent for exactly 1024 frames at every arm, ring dropped:3
    //    starved:1, gated:0).
    //    QBX-443: the plan and its kept reposition reach the pump TOGETHER
    //    (publishPlan's keptReposition), so the pump that adopts the plan
    //    chases a processor whose mapping moved right there, a lead ahead of
    //    the clock, and never meets the plan in a block before the request.
    // QBX-454: while a hand-back's tail is in flight (this pass started it, or
    // a shape-only change came through here with nothing arriving - an
    // arrival finished it above), the plan the pump holds is the TAIL plan
    // and stays so: a plan without the departing members would cut their
    // tail and hand the pump a run the worker may still be rendering.
    if( tailStage_ != TailStage::None ) {
        if( !preRender ) publishWithTail_();
    } else {
        publishPlan( current_, flipEpoch, 0, topArrivingSet, /*keptReposition=*/true );
        tailPlanLive_ = false;
        if( flipEpoch != 0 )
            for( const STrack *t : topArrivingSet ) armEpochOf_[t] = flipEpoch;   // QBX-485
    }
    requestLiveChase();
    if( !demandTimer_->isActive() ) demandTimer_->start();
    pumpDemands();
    // Meters keep ticking while a live lane is ON, at a standing playhead.
    app_->startMetering();
    return true;
}

bool SLiveMonitor::openLiveOrRefuse_()
{
    std::shared_ptr<twSpeaker> spk = app_->getSpeaker();
    const int rate = app_->get303aEnvironment()
                         ? app_->get303aEnvironment()->getSRate() : 48000;
    if( spk && spk->openLive( (std::uint32_t) rate,
                              (idx_t) app_->masterChannels() ) == 0 ) {
        liveOpened_ = true;
        lastRefusal_.clear();
        return true;
    }
    lastRefusal_ = QStringLiteral(
        "the audio device will not run at the project rate (%1 Hz); "
        "monitoring is off" ).arg( rate );
    TW_LOGW( "shell", "[LIVE] %s", lastRefusal_.toStdString().c_str() );
    // The exclusion stays UNDONE: a track nobody can monitor must keep
    // being heard from its own clips.
    for( STrack *t : current_.ordered ) t->setLiveOwnedLane( false );
    detachLiveEvents( current_ );
    setClosureOwned( current_, false );
    applyExclusion( current_ );
    current_ = SLiveClosure();
    return false;
}

void SLiveMonitor::outputDeviceChanged()
{
    const HeardScope heard( this );   // QBX-143: monitoredInputsChanged
    // No lane up: nothing holds a device for the live path. refresh() is the
    // one arm trigger, and with nothing armed it costs a closure walk; with a
    // track armed that is NOT live because its last openLive() was refused,
    // it is that track's next chance, on the device just chosen.
    if( !liveOpened_ ) { refresh(); return; }
    reconcileOutputDevice_( true );
}

void SLiveMonitor::reconcileOutputDevice_( bool fromApply )
{
    if( !app_ || !liveOpened_ || suspendedForRender_ ) return;
    std::shared_ptr<twSpeaker> spk = app_->getSpeaker();
    if( !spk ) return;
    const std::string open = spk->openOutputDevice();
    const std::string want = spk->outputDevice();
    if( open.empty() || open == want ) return;

    // THE TAKE-IN-PROGRESS SAFETY. While the FROZEN lane is on the device -
    // playing, recording, a count-in about to become a take - re-opening it
    // would cut the arrangement (and the take's playback) mid-run. The stop
    // reconciles it: transportChanged() and the demand tick ask again.
    const bool held = app_->isPlaying() || pendingPlaying_ == 1
                      || app_->isRecordingActive() || countInActive_
                      || spk->getOutputState() != OutputState::STOPPED;
    if( held ) {
        if( fromApply )
            TW_LOGI( "shell", "[LIVE] output device '%s' -> '%s' deferred: the "
                              "transport holds the device until it stops",
                     open.c_str(), want.c_str() );
        return;
    }

    // A tail in flight is finished against the device it was rendered for;
    // if it took the last lane with it, the device is closed and the next arm
    // opens the new one.
    if( disarmTimer_->isActive() ) { disarmTimer_->stop(); finishDisarm(); }
    if( !liveOpened_ ) return;

    TW_LOGI( "shell", "[LIVE] output device '%s' -> '%s': re-opening the live "
                      "lane on it", open.c_str(), want.c_str() );
    // THE DISARM ORDER, THEN THE ARM ORDER (design D3), for the DEVICE only:
    // the closure, its ownership and its exclusion are unchanged, so none of
    // that is undone. The pump stops first - closeLive() requires it, and
    // openLive() resets the ring the pump writes - and the master-closure flag
    // is cleared before the close, as every route out of the lane does.
    stopPump();
    endMasterClosure();
    spk->closeLive();
    liveOpened_ = false;
    if( !openLiveOrRefuse_() ) {
        // Refused (the new device will not open, or not at the project rate):
        // the closure went back to the frozen lane. Picking a device that
        // works is a refresh() away - outputDeviceChanged() - not a re-arm.
        demandTimer_->stop();
        demands_.clear();
        closeInputIfUnused();
        return;
    }
    publishPlan( current_, rootEpoch(), 0 );
    if( pump_ ) pump_->requestReposition();
    requestLiveChase();
    pumpDemands();
}

void SLiveMonitor::reconcileInputChannels_()
{
    if( !inputChannelsPending_ || !app_ || !bridge_ || suspendedForRender_ ) return;
    // A take holds the device: re-opening it would throw the take away. The
    // transport stop that ends every take refreshes, and asks again.
    if( bridgeHolds_ > 0 ) return;
    std::shared_ptr<twSpeaker> spk = app_->getSpeaker();
    if( !spk ) return;
    // THE TAKE-IN-PROGRESS SAFETY of inv. 96, verbatim: while the FROZEN lane
    // is on the device, re-opening it would cut the arrangement mid-run. The
    // stop lands it (transportChanged -> refresh, and the demand tick).
    const bool held = app_->isPlaying() || pendingPlaying_ == 1
                      || app_->isRecordingActive() || countInActive_
                      || spk->getOutputState() != OutputState::STOPPED;
    if( held ) return;
    // ONE re-open per set: if the device defers it even then, something else
    // holds the driver (another application, a playback engine this lane does
    // not own), and re-opening every 40 ms would only chop the monitor up.
    if( openChannelMask_ == inputRetriedMask_ ) return;
    if( disarmTimer_->isActive() ) { disarmTimer_->stop(); finishDisarm(); }
    if( !bridge_ || !inputChannelsPending_ ) return;

    const QString       device = inputDeviceId_;
    const std::uint64_t mask   = openChannelMask_;
    inputRetriedMask_ = mask;
    ++inputReopens_;
    TW_LOGI( "shell", "[LIVE] input '%s': re-opening the device and the live lane "
                      "for channels 0x%llx", device.toStdString().c_str(),
             (unsigned long long) mask );
    // THE DISARM ORDER, THEN THE ARM ORDER, for the DEVICES only (inv. 96's
    // re-open): the closure, its ownership and its exclusion stay. The pump
    // first (closeLive() requires it, and every live source holds a raw
    // pointer to the bridge - inv. 96 row 5), the master-closure flag before
    // the close, then BOTH ends of the device, so the driver really stops and
    // the next start builds the set that was asked for.
    stopPump();
    if( liveOpened_ ) {
        endMasterClosure();
        spk->closeLive();
        liveOpened_ = false;
    }
    closeBridge();
    if( current_.empty() ) return;
    // The input BEFORE the output, as refresh()'s steps 5 and 6.
    if( !ensureBridge( device, mask ) )
        TW_LOGW( "shell", "[LIVE] input '%s' would not re-open", device.toStdString().c_str() );
    // LANDED: the guard is for a set the device keeps deferring, not for the
    // next one that happens to be spelled the same (a later project's, or the
    // same set asked again after the lane let the device go).
    else if( !inputChannelsPending_ )
        inputRetriedMask_ = 0;
    else
        TW_LOGW( "shell", "[LIVE] input '%s': channels 0x%llx still deferred after a "
                          "re-open - something else holds the device running; they "
                          "arrive when it stops", device.toStdString().c_str(),
                 (unsigned long long) mask );
    if( !openLiveOrRefuse_() ) {
        demandTimer_->stop();
        demands_.clear();
        closeInputIfUnused();
        return;
    }
    publishPlan( current_, rootEpoch(), 0 );
    if( pump_ ) pump_->requestReposition();
    requestLiveChase();
    pumpDemands();
}

void SLiveMonitor::checkDisarmTail_()
{
    if( departing_.empty() ) { disarmTimer_->stop(); return; }
    const qint64 now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch() ).count();
    // QBX-454: THE PRE-RENDER STAGE ends when the worker lets go of the
    // departing members - its buffer complete (the cap, or silence), or the
    // tail cancelled (a seek, a wrap or a transport edge in the pump, a
    // run-out). Then the hand-back proper (completePreRender_()) and the
    // wait for the re-summed page below. Stopped: the whole hand-back ends.
    if( tailStage_ == TailStage::PreRender ) {
        if( !app_ || !app_->isPlaying() ) {
            disarmTimer_->stop();
            finishDisarm();
            return;
        }
        // QBX-485: a seek's claim hold the pump never made a restart for (a
        // locate onto the timeline being played) is dropped after a bound.
        if( tail_ && tail_->seekHeld() && now - seekHoldMs_ >= kSeekHoldMaxMs ) {
            tail_->dropSeekHold();
            ++tailHoldExpiries_;
        }
        // QBX-481: CLAIMED, not merely finished - a seek or a wrap the pump
        // takes for a restart races this claim from Complete, and the one
        // that wins decides whether the worker renders the members again or
        // the freeze path gets them (never both). QBX-485: and a seek the
        // monitor was told of holds it until the pump has made its restart.
        if( !tail_ || ( tail_->finished() && tail_->claimForHandBack() ) ) {
            completePreRender_( /*republish=*/true );
            return;
        }
        if( now - tailStartedMs_ >= kDisarmTailMaxMs ) {
            // The worker never finished (its pump never adopted the tail plan,
            // or a renderer slower than realtime): hand back anyway.
            ++tailTimeouts_;
            TW_LOGW( "shell", "[LIVE] disarm tail: the pre-render did not finish in %d ms - "
                     "handing back anyway", kDisarmTailMaxMs );
            tail_->cancel();
            completePreRender_( /*republish=*/true );
        }
        return;
    }
    // QBX-485 (inv. 34): A SEEK OR A WRAP AFTER THE CLAIM. The pump asked
    // for the departing members back (it saw the reposition with the tail
    // Released; a wrap reaches nothing else): take them back, before the
    // served page is weighed - a page served at the position left says
    // nothing about the new one.
    if( tail_ && tail_->takeBackWanted() >= 0 && takeBackTail_() ) return;
    const qint64 elapsed = now - disarmStartedMs_;
    bool done = false;
    if( tailClosure_ ) {
        // QBX-527: THE EVIDENCE UNDER A CLOSURE. The plan without the
        // departing members reads their roots as frozen inputs of the master
        // node from the end of the queued run on; it is published once the
        // pages there are current (pumpDemands() demands them). A lane that
        // closes reads none: it ends as the tail is handed back.
        if( current_.empty() || !app_ || !app_->isPlaying() ) done = true;
        else if( closureHandbackPagesReady_() ) {
            done = true;
            TW_LOGI( "shell", "[LIVE] disarm tail (Closure): the departing members' frozen pages "
                     "are current %lld ms after the hand-back; the plan without them follows",
                     (long long)elapsed );
        } else if( elapsed >= kDisarmTailMaxMs ) {
            ++tailTimeouts_;
            ++closurePageTimeouts_;
            TW_LOGW( "shell", "[LIVE] disarm tail (Closure): the departing members' frozen "
                     "pages were not current after %d ms - handing back anyway",
                     kDisarmTailMaxMs );
            done = true;
        }
    } else if( disarmEpoch_ == 0 ) {
        // A tail with nothing to wait for on the root page (a Closure): the
        // fixed time it always had.
        done = elapsed >= kDisarmTailMs;
    } else {
        std::shared_ptr<twSpeaker> spk = app_ ? app_->getSpeaker() : nullptr;
        // THE EVIDENCE (QBX-437): the RT has served a root page at least as
        // new as the un-wire. From then on the tail entries are refused (the
        // page holds the departing track), so the pump may stop rendering
        // them. A fixed 250 ms used to end the tail whether or not that page
        // had landed, and the track was silent until it did.
        if( !spk || !app_->isPlaying() || spk->liveRing().servedRootEpoch() >= disarmEpoch_ )
            done = true;
        else if( elapsed >= kDisarmTailMaxMs ) {
            ++tailTimeouts_;
            TW_LOGW( "shell", "[LIVE] disarm tail: no root page of epoch %llu served "
                     "after %d ms - handing back anyway",
                     (unsigned long long) disarmEpoch_, kDisarmTailMaxMs );
            done = true;
        }
    }
    if( !done ) return;
    disarmTimer_->stop();
    finishDisarm();
}

void SLiveMonitor::completePreRender_( bool republish )
{
    if( tailStage_ != TailStage::PreRender ) return;
    // THE WORKER LETS GO FIRST. Done already when it finished; otherwise the
    // tail is cancelled and the worker's block in flight (one block) awaited,
    // so that from the release below no live thread renders these members.
    if( tail_ ) {
        // QBX-481: claimed for the hand-back, or cancelled (a forced end: a
        // stop, a timeout, an arrival) - either way the pump can no longer
        // restart it, and the worker is awaited.
        if( !tail_->claimForHandBack() ) tail_->cancel();
        if( !tail_->waitIdle( 2000 ) )
            TW_LOGW( "shell", "[LIVE] disarm tail: the tail worker did not let go in 2 s; "
                     "handing back anyway" );
    }
    const SLiveClosure leaving = tailLeaving_;
    // THE HAND-BACK, in the disarm's own order (inv. 97 item 3 (b), (c), (h)):
    // ownership released while the exclusion still holds, the disarm epoch
    // read before the re-wire, the cut and the page hold published before its
    // bump, then the un-wire. Exactly what the disarm did at once before
    // QBX-454 - only later, when nothing renders the members any more.
    setClosureOwned( leaving, false );
    for( STrack *t : leaving.ordered ) t->setLiveOwnedLane( false );
    // QBX-527: UNDER A CLOSURE no epoch, no cut, no page hold (QBX-528's
    // rule): the RT plays the ring alone, every entry is the whole master,
    // and the evidence the hand-back ends on is the departing roots' own
    // pages (closureHandbackPagesReady_()), not a served root epoch.
    const std::uint64_t flipPrime = tailClosure_ ? 0 : rootEpoch() + 1;
    if( std::shared_ptr<twSpeaker> spk = app_ ? app_->getSpeaker() : nullptr ) {
        if( flipPrime ) {
            spk->liveRing().setDisarmCut( flipPrime, planGen_ + 1,
                                          SLivePlanBuilder::fluxTagOf( tailLeavingTop_ ) );
            if( app_->isPlaying() ) spk->liveRing().setPageHold( flipPrime, planGen_ + 1 );
        }
    }
    applyExclusion( leaving );
    disarmEpoch_ = flipPrime;
    tailStage_   = TailStage::Handback;
    if( tailClosure_ ) {
        ++closureHandbacks_;
        pumpDemands();   // the departing roots' pages, now the freeze path's
    }
    disarmStartedMs_ = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch() ).count();
    if( tail_ )
        TW_LOGI( "shell", "[LIVE] disarm tail: pre-render %s (%llu frames rendered, %llu played "
                 "so far); departing members handed back at epoch %llu",
                 tail_->state() == twLiveTail::State::Released ? "complete" : "cancelled",
                 (unsigned long long)tail_->framesRendered(),
                 (unsigned long long)tail_->framesPlayed(), (unsigned long long)flipPrime );
    // The tail plan again, carrying the disarm epoch: its entries are summed
    // while the served root page still lacks the departing members and
    // refused from the re-summed one on (D2); the buffer plays on.
    if( republish ) publishWithTail_();
}

void SLiveMonitor::publishWithTail_()
{
    if( departing_.empty() ) return;
    publishPlan( departing_, 0, disarmEpoch_, tailLeavingTop_, false,
                 tail_ ? TailMode::KeepTail : TailMode::None );
}

void SLiveMonitor::foldTailStats_()
{
    if( !tail_ ) return;
    tailFramesRendered_ += tail_->framesRendered();
    tailFramesPlayed_   += tail_->framesPlayed();
    tailWaits_          += tail_->waits();
    tailRunOuts_        += tail_->runOutFades() + tail_->starved();
    const twLiveTail::State st = tail_->state();
    if( st == twLiveTail::State::Complete || st == twLiveTail::State::Released ) ++tailCompletes_;
    else                                                                        ++tailCancels_;
    tailRestarts_ += tail_->restarts() - tail_->rerenders();
    tailPumpRestarts_ += tail_->pumpRestarts();
    tailPumpFrames_   += tail_->pumpFrames();
    tailWrapHolds_     += tail_->wrapHolds();
    tailWrapAsks_      += tail_->wrapAsks();
    tailWrapNoShows_   += tail_->wrapNoShows();
    tailLateTakeBacks_ += tail_->lateTakeBacks();
    tailJoinHandOvers_ += tail_->joinHandOvers();
    tailJoinLate_      += tail_->joinLateHandOvers();
}

void SLiveMonitor::finishDisarm()
{
    const HeardScope heard( this );   // QBX-143: monitoredInputsChanged
    if( departing_.empty() ) return;
    // QBX-454: a hand-back still pre-rendering is handed back now (the worker
    // cancelled and awaited first); then the tail is over.
    if( tailStage_ == TailStage::PreRender ) completePreRender_( /*republish=*/false );
    if( tailStage_ != TailStage::None )
        tailReleasedRenders_ += audio::twPluginSlotProcessor::liveReleasedRenders() - tailReleasedAtStart_;
    foldTailStats_();
    tailStage_ = TailStage::None;
    tailClosure_ = false;   // QBX-527
    tailLeaving_ = SLiveClosure();
    // QBX-485: the take-back windows (and the arm window) were this
    // hand-back's.
    for( const STrack *t : tailLeavingTop_ ) armEpochOf_.erase( t );
    tailLeavingTop_.clear();
    if( std::shared_ptr<twSpeaker> spk = app_ ? app_->getSpeaker() : nullptr )
        spk->liveRing().clearRetakes();
    SLiveClosure gone;
    for( STrack *t : departing_.ordered )
        if( !current_.contains( t ) ) gone.ordered.push_back( t );
    departing_ = SLiveClosure();

    // The tail is over: the pump stops rendering the departing chain. Their
    // ownership was already released when the disarm was requested, so there
    // is nothing to hand back here - only the plan to drop.
    if( current_.empty() ) {
        stopPump();
    } else if( tailPlanLive_ ) {
        // The departing members are back in the root page (that is what
        // ended the tail), the staying ones never were: no gate (QBX-436),
        // and the queued run is kept.
        publishPlan( current_, 0, 0, {}, /*keptReposition=*/true );   // QBX-443
        requestLiveChase();
    }
    // ...and when the rebuild that started the tail already published the
    // plan without them (members stayed), there is nothing to republish: a
    // second publication repositioned every staying processor for nothing
    // (main: the staying track lost a block 250 ms after a disarm).
    tailPlanLive_ = false;
    // QBX-454: the plan without the tail is published (or the pump stopped),
    // so nothing plays it any more.
    tail_.reset();
    detachLiveEvents( gone );          // idempotent
    setClosureOwned( gone, false );   // idempotent; the belt to the braces above

    if( current_.empty() ) {
        demandTimer_->stop();
        demands_.clear();
        closeInputIfUnused();
        if( liveOpened_ ) {
            endMasterClosure();
            if( std::shared_ptr<twSpeaker> spk = app_->getSpeaker() ) spk->closeLive();
            liveOpened_ = false;
        }
    }
}

void SLiveMonitor::transportAboutToChange( bool playing )
{
    const HeardScope heard( this );   // QBX-143: monitoredInputsChanged
    pendingPlaying_ = playing ? 1 : 0;
    refresh();
}

void SLiveMonitor::transportChanged()
{
    const HeardScope heard( this );   // QBX-143: monitoredInputsChanged
    pendingPlaying_ = -1;
    refresh();
    if( pump_ ) pump_->requestReposition();
    requestLiveChase();
    // QBX-387: an output device chosen while the transport held the device
    // lands at the stop.
    reconcileOutputDevice_( false );
}

void SLiveMonitor::seeked( offset_t target, std::uint64_t ticket )
{
    // QBX-538 (plan 61 §3.7): the pump's request names the seek's target and
    // ticket, so the seek run it pre-renders is adopted by the callback that
    // makes this jump; without a ticket it is the plain reposition.
    auto requestSeekReposition = [&] {
        if( ticket != 0 && target >= 0 && app_ && app_->isPlaying() )
            pump_->requestSeekTo( target, ticket );
        else
            pump_->requestReposition();
    };
    const HeardScope heard( this );   // QBX-143: monitoredInputsChanged
    // QBX-481 (shell inv. 97 item 3 (k) as amended; playback inv. 31): A SEEK
    // WHILE THE TAIL IS STILL PRE-RENDERED RESTARTS IT. The worker still holds
    // the departing members, so the pump restarts their tail at the new
    // position (decideTail()) and they keep sounding there through the page
    // latency; the tail plan is what is republished (never the plan without
    // them), and the hand-back follows when the restarted tail is done, as
    // any. A seek AFTER the hand-back (the members are the freeze path's)
    // ends it, as QBX-454 did: the tail cancelled, the members handed back
    // now, their pages bringing them back at the new position, as every
    // track's do.
    // QBX-485 (inv. 34): aboutToSeek() made it so before the engine was told -
    // the claim HELD (a pre-render still running or complete, even one the
    // pump has not handed off yet), or a claimed tail TAKEN BACK (back to the
    // pre-render) - so the pump restarts it at the new position on its own
    // thread, from the first block there. Done here too for a caller that
    // did not announce the seek.
    if( tailStage_ == TailStage::Handback ) (void)takeBackTail_();
    if( tailStage_ == TailStage::PreRender && tail_ && disarmTimer_->isActive() &&
        app_ && app_->isPlaying() && pump_ ) {
        ++tailSeekRestarts_;
        if( !tail_->seekHeld() && tail_->state() != twLiveTail::State::Restart ) {
            tail_->holdForSeek();
            seekHoldMs_ = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch() ).count();
            ++tailSeekHolds_;
        }
        publishWithTail_();
        requestSeekReposition();
        requestLiveChase();
        return;
    }
    if( tailStage_ != TailStage::None && disarmTimer_->isActive() ) {
        if( tail_ ) tail_->cancel();
        disarmTimer_->stop();
        finishDisarm();
    }
    if( !pump_ ) return;
    // A seek changes the position the pump must render at, and while STOPPED it
    // also changes the anchor and the automation hold -- both live in the plan.
    if( !current_.empty() ) publishPlan( current_, rootEpoch(), 0, armWindowFlux_() );
    requestSeekReposition();
    requestLiveChase();
}

void SLiveMonitor::aboutToSeek()
{
    const HeardScope heard( this );   // QBX-143: monitoredInputsChanged
    if( !tail_ || !disarmTimer_->isActive() || !app_ || !app_->isPlaying() || !pump_ ) return;
    if( tailStage_ == TailStage::Handback ) {
        // Claimed already: take the members back NOW, before the RT can jump
        // (inv. 34) - the pump then restarts the tail at the new position,
        // on its thread, in time for the first block there.
        (void)takeBackTail_();
        return;
    }
    if( tailStage_ == TailStage::PreRender && tail_->state() != twLiveTail::State::Cancelled ) {
        // Not claimed yet: no claim until the pump has made this seek's
        // restart (a cheap tail completes in ~10 ms, before the RT's jump
        // reaches the pump - CI: the members handed back, the tail ended).
        tail_->holdForSeek();
        seekHoldMs_ = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch() ).count();
        ++tailSeekHolds_;
    }
}

bool SLiveMonitor::takeBackTail_()
{
    if( tailStage_ != TailStage::Handback || !tail_ || departing_.empty() ) return false;
    if( !app_ || !app_->isPlaying() || !pump_ || !pump_->running() || !liveOpened_ ) return false;
    if( tail_->state() != twLiveTail::State::Released || disarmEpoch_ == 0 ) return false;
    std::shared_ptr<twSpeaker> spk = app_->getSpeaker();
    if( !spk ) return false;
    const SLiveClosure leaving = tailLeaving_;
    // THE ARM ORDER (shell inv. 104, the mirror of the hand-back), for
    // members coming back: the asset captures asked first...
    if( !leaving.ordered.empty() ) {
        std::vector<SObject *> asked( leaving.ordered.begin(), leaving.ordered.end() );
        SCut::recheckLiveHoldEverywhere( asked );
    }
    for( STrack *t : leaving.ordered ) t->setLiveOwnedLane( true );
    // ...THE RETAKE WINDOW before the bump (twLiveMixRing::setRetake): root
    // pages of [T, T2) hold the members, from T2 they lack them again - no
    // page that new is served before the RT can see it. And the page hold,
    // as an arm's: entries queued before this are played over the page they
    // were queued for.
    const std::uint64_t T  = disarmEpoch_;
    const std::uint64_t T2 = rootEpoch() + 1;
    spk->liveRing().setRetake( T, T2, SLivePlanBuilder::fluxTagOf( tailLeavingTop_ ) );
    spk->liveRing().setPageHold( T2, planGen_ + 1 );
    // ...the exclusion (the plugs nulled, the chains staled), the drain,
    // then the ownership: setLiveOwned() takes each slot's own lock, so a
    // freeze render of the member in flight has ended when it returns, and
    // none can start after it (the ownership guard, plugins inv. 45). From
    // here the tail is the only renderer, as in the pre-render.
    applyExclusion( leaving );
    retireClosureNodes( leaving );
    setClosureOwned( leaving, true );
    tailStage_   = TailStage::PreRender;
    disarmEpoch_ = 0;   // the retake window gates the tail's entries now
    tailStartedMs_ = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch() ).count();
    ++tailTakeBacks_;
    // The pump names the position (its own ask, or the seek's jump).
    const bool moved = tail_->retake( -1 );
    TW_LOGI( "shell", "[LIVE] disarm tail: the departing members TAKEN BACK at a seek or a wrap "
             "after the hand-back (retake window [%llu, %llu)); the pump restarts the tail%s",
             (unsigned long long)T, (unsigned long long)T2, moved ? "" : " (it was cancelled meanwhile)" );
    publishWithTail_();
    return true;
}

void SLiveMonitor::suspendForRender()
{
    const HeardScope heard( this );   // QBX-143: monitoredInputsChanged
    if( suspendedForRender_ || ( current_.empty() && departing_.empty() ) ) {
        suspendedForRender_ = true;
        return;
    }
    // A render suspends every live lane for its duration (design D4): export
    // ignores the split, as in Cubase, and `beginRun` therefore never meets a
    // live-owned track. Everything is undone, in the disarm order, and NOW --
    // a render must not start while a tail is still in flight.
    if( disarmTimer_->isActive() ) { disarmTimer_->stop(); finishDisarm(); }

    suspended_ = current_;
    stopPump();
    detachLiveEvents( current_ );
    setClosureOwned( current_, false );
    for( STrack *t : current_.ordered ) t->setLiveOwnedLane( false );
    SLiveClosure was = current_;
    current_ = SLiveClosure();
    // Only when something was WIRED. A metronome-only lane nulled no plug and
    // live-owned nothing, so there is nothing to undo - and applyExclusion's
    // empty-set fallback would stale the master chain for a render that is
    // about to freeze it, for no reason at all.
    if( !was.ordered.empty() ) applyExclusion( was );
    demandTimer_->stop();
    demands_.clear();
    closeInputIfUnused();
    if( liveOpened_ ) {
        endMasterClosure();
        if( std::shared_ptr<twSpeaker> spk = app_->getSpeaker() ) spk->closeLive();
        liveOpened_ = false;
    }
    suspendedForRender_ = true;
}

void SLiveMonitor::resumeAfterRender()
{
    const HeardScope heard( this );   // QBX-143: monitoredInputsChanged
    if( !suspendedForRender_ ) return;
    suspendedForRender_ = false;
    suspended_ = SLiveClosure();
    // A FRESH arm, never a resume: the closure is recomputed from the model as
    // it now stands, and the whole retire/own/wire/epoch sequence runs again.
    refresh();
}

void SLiveMonitor::projectAboutToChange()
{
    const HeardScope heard( this );   // QBX-143: monitoredInputsChanged
    // THE SAME TEARDOWN AS suspendForRender(), IN THE SAME ORDER, and it has
    // to happen NOW: this is the last moment the closure's tracks are alive
    // and rootMixer() still answers for the project they belong to. Every
    // step below that touches a track or the mixer is in this half; the rest
    // is forgetLiveState(), which touches neither.
    //
    // THE COUNT-IN IS DROPPED, NOT ENDED. endCountIn() re-runs refresh(),
    // which would recompute - and could re-arm, or start a fresh disarm tail
    // for - a project that is about to stop existing.
    countInActive_ = false;
    countInTotal_  = 0;

    // A tail in flight is finished while its tracks can still be handed back.
    if( disarmTimer_->isActive() ) { disarmTimer_->stop(); finishDisarm(); }

    // THE PUMP STOPS FIRST: it renders the closure's processors, and the
    // playback contract requires it stopped before closeLive().
    stopPump();
    detachLiveEvents( current_ );
    detachLiveEvents( departing_ );
    // Any entry left over has a consumer outside both closures; it is still
    // a live source on a processor of THIS project, so it goes too.
    for( MidiLive &m : midiLive_ ) releaseLiveEntry( m );
    midiLive_.clear();
    setClosureOwned( current_, false );
    setClosureOwned( departing_, false );
    for( STrack *t : current_.ordered )   t->setLiveOwnedLane( false );
    for( STrack *t : departing_.ordered ) t->setLiveOwnedLane( false );
    SLiveClosure was = current_;
    current_   = SLiveClosure();
    departing_ = SLiveClosure();
    // Only when something was WIRED - see suspendForRender() for why a
    // metronome-only lane must not reach applyExclusion's empty-set fallback.
    if( !was.ordered.empty() ) applyExclusion( was );

    // endMasterClosure() inside still finds this project's mixer, so the
    // master lane's processors are handed back as well, not merely forgotten.
    forgetLiveState();
}

void SLiveMonitor::forgetLiveState()
{
    stopPump();   // joins the tail worker too (QBX-454)
    disarmTimer_->stop();
    foldTailStats_();
    tail_.reset();
    tailStage_ = TailStage::None;
    tailLeaving_ = SLiveClosure();
    tailLeavingTop_.clear();
    demandTimer_->stop();
    demands_.clear();

    // The MIDI half without the consumer: releaseLiveEntry() reaches the
    // processor through the track, which is exactly what may not be read here.
    // The fanout, the thru scheduler and the sink belong to the app, not the
    // project, so they are released properly; the processor holding the
    // source dies with its track.
    for( MidiLive &m : midiLive_ ) {
        // The processor is reached through the entry's weak handle, never the
        // track: a processor still alive is safe to detach from.
        if( const std::shared_ptr<audio::twPluginSlotProcessor> p = m.proc.lock() )
            p->setLiveEventSource( nullptr );
        if( m.fanout ) m.fanout->clearThru();
        if( m.thru )   m.thru->panic();
        if( m.fanout && m.sink ) m.fanout->release( m.sink );
        if( m.audition ) auditionPool_.release( m.audition );   // QBX-434
    }
    midiLive_.clear();
    // QBX-434: a hold names a track of the document that is going.
    auditionHolds_.clear();
    // ...and the owned set the same way (QBX-385): whatever processor is
    // still alive is handed back, whoever holds it now.
    releaseOwnedExcept_( {} );
    appliedDerivation_.clear();

    current_   = SLiveClosure();
    departing_ = SLiveClosure();
    suspended_ = SLiveClosure();
    skips_.clear();
    planSkips_.clear();
    attachSkips_.clear();
    sources_.clear();
    metronome_.reset();
    publishedSignature_.clear();
    countInActive_  = false;
    countInTotal_   = 0;
    pendingPlaying_ = -1;
    lastRefusal_.clear();
    // QBX-465: the re-opens describe() counts are this project's.
    inputRetriedMask_ = 0;
    inputReopens_     = 0;

    // bridgeHolds_ is NOT zeroed: a hold belongs to a take, and the take
    // releases it. With both closures empty this closes the input unless one
    // is still running.
    closeInputIfUnused();
    if( liveOpened_ ) {
        // Safe with no project: setMasterLaneOwned() returns on a null mixer,
        // and the speaker's stale closure flag is cleared either way.
        endMasterClosure();
        if( std::shared_ptr<twSpeaker> spk = app_ ? app_->getSpeaker()
                                                  : std::shared_ptr<twSpeaker>() )
            spk->closeLive();
        liveOpened_ = false;
    }
}

QString SLiveMonitor::skipReason( const STrack *track ) const
{
    const auto it = skips_.find( track );
    return it == skips_.end() ? QString() : it->second;
}

// QBX-292: every armed track the live path leaves out, with its reason, ONE
// [LIVE] line per track whose reason is new or changed (never one per
// refresh). Two sources: the plan's (monitor, no input, no
// instrument), attachLiveEvents' (no processor, no port, no sink). A third,
// "it is in an arrangement", went with QBX-286: the plan walks every root now.
void SLiveMonitor::reportSkips_()
{
    std::map<const STrack *, QString> next;
    auto add = [&next]( const STrack *t, const QString &reason ) {
        if( t && next.find( t ) == next.end() ) next.emplace( t, reason );
    };
    for( const SLiveSkip &s : planSkips_ ) add( s.track, s.reason );
    for( const SLiveSkip &s : attachSkips_ ) add( s.track, s.reason );
    for( const auto &e : next ) {
        const auto old = skips_.find( e.first );
        if( old != skips_.end() && old->second == e.second ) continue;
        TW_LOGI( "shell", "[LIVE] '%s' is armed but not live: %s",
                 e.first->getSName().toStdString().c_str(),
                 e.second.toStdString().c_str() );
    }
    const bool changed = ( next != skips_ );
    skips_.swap( next );
    if( changed ) {
        // QBX-300: WHO this reaches, counted and never dereferenced. Every
        // listener is an arranger head, which reads its track through a
        // reference; a head whose track has died must have left already. Read
        // by live_skip_reasons right after open-project, where this emit runs
        // after the old project is deleted and before anything shows the new
        // one, so the only right count there is 0.
        TW_LOGD( "shell", "[LIVE] skipsChanged reaches %d listener(s)",
                 receivers( SIGNAL( skipsChanged() ) ) );
        emit skipsChanged();
    }
}

void SLiveMonitor::projectChanged()
{
    const HeardScope heard( this );   // QBX-143: monitoredInputsChanged
    // A LOADED ARM IS AN ARM (QBX-382, the author's decision of 2026-12-06,
    // replacing design D9's "a loaded arm is inert until armed again"). An
    // instrument track saved armed is live as soon as the project is: this
    // refresh() finds it armed and monitors it, with no re-arm. An AUDIO-input
    // track saved armed never reaches here armed -- the load disarmed it (the
    // post-load pass in objects/track/sliveinputactions.cpp), so a loaded
    // project still opens no microphone, and its R button shows off rather
    // than lit over a silent track.
    if( SProject *p = app_ ? app_->getCurrentProject() : nullptr ) {
        connect( p, &SProject::arrangementUnregistered, this,
                 &SLiveMonitor::onArrangementUnregistered, Qt::UniqueConnection );
        // EVERY EDIT RE-DERIVES THE LIVE PATH (QBX-384, shell inv. 94).
        // arrangementChanged() is raised by the action chokepoint after every
        // applied action, undo and redo included, and once by a load after
        // its post-load passes (so a loaded audio arm is already cleared when
        // it is read, QBX-382). Pointer-to-member, so UniqueConnection holds
        // across the second setCurrentProject() of a File -> Open.
        connect( p, &SProject::arrangementChanged, this,
                 &SLiveMonitor::onModelChanged, Qt::UniqueConnection );
    }
    refresh();
}

void SLiveMonitor::onArrangementUnregistered( const QString & )
{
    const HeardScope heard( this );   // QBX-143: monitoredInputsChanged
    // The root is out of the dictionary already and still alive (its
    // removeRef() comes after this signal, and a delete is deferred), so the
    // recompute sees its members leave and the disarm path can still reach
    // them. A REGISTRATION is deliberately not followed HERE: a load registers
    // arrangements mid-load, before its post-load passes have disarmed the
    // audio-input arms that came out of the file (QBX-382), and a refresh then
    // would open their input. The rebuild comes once the load is done:
    // projectChanged() on a switch, SApplication::onProjectLoadedForLive after
    // a load into the current project. An arrangement made by an EDIT
    // (extract-arrangement, its undo) is followed by onModelChanged(), which
    // the action chokepoint raises after the verb (QBX-384).
    if( !current_.arrangements.empty() || !departing_.arrangements.empty() ) refresh();
}

// --- the re-rooted horizon demands (design D3) ------------------------------

void SLiveMonitor::pumpDemands()
{
    const HeardScope heard( this );   // QBX-143: monitoredInputsChanged
    // QBX-493: the plans the pump retired since the last tick are freed
    // HERE, on the main thread - their rings go back to the pool - never on
    // the pump (LiveGraphPump::drainRetired()).
    if( pump_ ) pump_->drainRetired();
    if( !pump_ || current_.empty() ) return;
    SProject *p = app_ ? app_->getCurrentProject() : nullptr;
    CaptureRevalidator *sched = p ? p->getRevalidator() : nullptr;
    if( !sched ) return;

    const std::shared_ptr<const twLivePlan> plan = pump_->plan();
    const std::vector<std::shared_ptr<twComponent> > roots = frozenRootsOf( plan );
    // QBX-527: A CLOSURE HAND-BACK'S departing roots, demanded where the plan
    // that follows will read them (closureReadAt_()), once the freeze path
    // has them (Handback: released and un-wired). Their own handles, after
    // the plan's.
    std::vector<std::shared_ptr<twComponent> > handback;
    if( tailClosure_ && tailStage_ == TailStage::Handback )
        for( const std::shared_ptr<twComponent> &r : closureDepartingRoots_() )
            if( std::find( roots.begin(), roots.end(), r ) == roots.end() )
                handback.push_back( r );
    if( roots.empty() && handback.empty() ) { demands_.clear(); return; }

    // Every UNARMED sibling under an excluded folder is rendered by the PUMP
    // from its frozen root pages, and the pump never demands (threading table,
    // section 4). So the horizon is re-rooted here: one handle per root, on the
    // main thread, superseded per handle by replacing it.
    const offset_t page = (offset_t) twOutputPage::FRAME_CAPACITY;
    const offset_t pos  = app_->getGlobalLocatorPos();

    // PROPOSAL 60 M10: the pump reads a frozen input at pos + its plan offset
    // (path(input) + the latency above its sum - D), so the horizon starts at
    // the EARLIEST page any of its reads names.
    demands_.resize( roots.size() );
    for( std::size_t i = 0; i < roots.size(); ++i ) {
        std::int64_t off = 0;
        bool         any = false;
        for( const twLiveTrackPlan &t : plan->tracks )
            for( std::size_t k = 0; k < t.frozenInputs.size(); ++k ) {
                if( t.frozenInputs[k] != roots[i] ) continue;
                const std::int64_t x = k < t.frozenOffsets.size() ? t.frozenOffsets[k] : 0;
                off = any ? std::min( off, x ) : x;
                any = true;
            }
        offset_t at = pos + (offset_t) off;
        if( at < 0 ) at = 0;
        const offset_t start = ( at / page ) * page;
        demands_[i] = sched->requestGraphPages( roots[i], start, kDemandPages, 9 );
    }
    for( const std::shared_ptr<twComponent> &r : handback ) {
        offset_t at = closureReadAt_( *plan, *r );
        if( at < 0 ) at = 0;
        demands_.push_back( sched->requestGraphPages( r, ( at / page ) * page, kDemandPages, 9 ) );
    }
}

offset_t SLiveMonitor::closureReadAt_( const twLivePlan &plan, const twComponent &root ) const
{
    // Where the plan without the departing members reads `root` first: the
    // pump goes on from the end of what it has queued (a kept reposition),
    // which is past the tail block it plays now; the read is at that
    // position plus the frozen input's offset at the master node (path(root)
    // + S(node) - D, twLivePlan::computeLatency()), taken from the tail plan
    // the pump holds - the plan that follows differs from it only by the
    // departing members (a D they set is crossfaded, M8).
    offset_t base = tail_ ? tail_->pumpAt() : -1;
    if( base < 0 && app_ ) base = app_->getGlobalLocatorPos();
    std::int64_t S = 0;
    const int n = (int)plan.tracks.size();
    int at = plan.tailParent >= 0 ? plan.tailParent : plan.outputTrack;
    for( int guard = 0; at >= 0 && at < n && guard < n; ++guard ) {
        const twLiveTrackPlan &t = plan.tracks[(std::size_t)at];
        S += (std::int64_t)t.ownLatency + (std::int64_t)t.alignDelay;
        at = t.parent > at ? t.parent : -1;
    }
    return base + (offset_t)( (std::int64_t)root.pathLatencyFrames() + S -
                              (std::int64_t)plan.backingDelay );
}

std::vector<std::shared_ptr<twComponent> > SLiveMonitor::closureDepartingRoots_() const
{
    // The departing TOP-LEVEL members' roots (the master node's frozen inputs
    // once they are gone), de-duplicated.
    std::vector<std::shared_ptr<twComponent> > out;
    for( STrack *t : tailLeaving_.ordered ) {
        if( !t || std::find( tailLeavingTop_.begin(), tailLeavingTop_.end(), t ) ==
                      tailLeavingTop_.end() ) continue;
        std::shared_ptr<twComponent> r = t->getRootComponent();
        if( r && std::find( out.begin(), out.end(), r ) == out.end() ) out.push_back( r );
    }
    return out;
}

bool SLiveMonitor::closureHandbackPagesReady_() const
{
    // QBX-527: every departing top-level root CURRENT (frozen at its content
    // epoch now, as twSpeaker's re-root warm-up asks) over the page the plan
    // that follows reads first and the one it reads kClosureReadyFrames on,
    // so a read near a page's end finds the next one too.
    const std::shared_ptr<const twLivePlan> plan = pump_ ? pump_->plan() : nullptr;
    if( !plan ) return true;
    const offset_t page = (offset_t) twOutputPage::FRAME_CAPACITY;
    auto current = []( twComponent &r, offset_t ps ) {
        const std::uint64_t now = r.contentEpochNow();
        for( const auto &pg : r.getPagesInRange( ps, ps + 1 ) )
            if( pg && pg->startPosition == ps && pg->validAspects != 0 &&
                pg->contentEpoch.load() >= now )
                return true;
        return false;
    };
    for( const std::shared_ptr<twComponent> &r : closureDepartingRoots_() ) {
        offset_t a = closureReadAt_( *plan, *r );
        if( a < 0 ) a = 0;
        const offset_t p0 = ( a / page ) * page;
        const offset_t p1 = ( ( a + kClosureReadyFrames ) / page ) * page;
        if( !current( *r, p0 ) || ( p1 != p0 && !current( *r, p1 ) ) ) return false;
    }
    return true;
}

void SLiveMonitor::pumpEdits()
{
    // The rest of design section 3's rebuild triggers, asked rather than
    // wired: a fader move, an insert added / removed / reordered, or an input
    // device change on a closure member all show up as a different signature,
    // and everything else costs one vector compare.
    // NOT while a disarm tail is in flight: the tail plan was published for the
    // OLD closure, so its signature differs from the new one by construction
    // and republishing here would cut the tail short - which is the one thing
    // it exists to prevent.
    if( current_.empty() || suspendedForRender_ || !departing_.empty() ) return;
    const std::vector<std::uintptr_t> sig = planSignature();
    if( sig == publishedSignature_ ) return;
    // THE REFUSAL IS RE-ASKED HERE, not only on arm/disarm/transport. An edit
    // that changes the signature can also change whether monitoring is LEGAL
    // at all -- a mixer-caused non-linear master (a non-unity input level, a
    // non-identity channel map) has no representable plan, so republishing one
    // would hand the pump a shape it silently mis-renders.
    //
    // NOT GATED, and it is the one half of this fix that is not: no verb in
    // this repo can set a master input level or a channel map, so the
    // mixer-caused branch is unreachable from a script. What the new case
    // master_insert_while_monitoring bites is the OTHER half, the signature
    // below.
    if( masterShapeRefusesMonitoring() ) { tearDownLiveForRefusal(); return; }
    // A PROCESSOR THAT CHANGED UNDER A LIVE MEMBER with no edit behind it (a
    // plugin restart rebuilding its instance) moves no action through the
    // chokepoint onModelChanged() listens to, but it does move this
    // signature. The owned set and the live sources follow it here, before
    // the plan that renders them (QBX-385).
    attachSkips_.clear();
    syncOwned_( current_ );
    attachLiveEvents( current_ );
    publishPlan( current_, 0, 0 );
    reportSkips_();
}

void SLiveMonitor::tearDownLiveForRefusal()
{
    endMasterClosure();
    detachLiveEvents( current_ );
    current_ = SLiveClosure();
}

// --- state ------------------------------------------------------------------

bool SLiveMonitor::active() const
{
    return !current_.empty() && pump_ && pump_->running();
}

std::vector<STrack *> SLiveMonitor::liveOwnedTracks() const
{
    // NOT suspended_ (the author, 2026-11-04, "render bounces fresh"): a
    // render's suspension really releases the processors, so an asset bounce
    // during the render's settle is correct, and a render must be the same
    // bytes in this session as in a fresh process.
    return current_.ordered;
}

bool SLiveMonitor::isLive( const STrack *track ) const
{
    return track && current_.contains( track ) && pump_ && pump_->running();
}

// QBX-143. The monitor speaker's lit state. ONE answer, read off the
// PUBLISHED closure: the pump is running, and the plan hears this track's
// input (SLiveClosure::monitorsInput). Never the monitor rule worked out again
// -- the closure is where `{armed && monitorEffective}`, the monitorArming
// option and every skip (no input, no instrument) were already applied.
bool SLiveMonitor::isInputMonitored( const STrack *track ) const
{
    return track && pump_ && pump_->running() && current_.monitorsInput( track );
}

std::vector<const STrack *> SLiveMonitor::heardNow_() const
{
    std::vector<const STrack *> out;
    if( !pump_ || !pump_->running() ) return out;
    for( const STrack *t : current_.sources )
        if( current_.monitorsInput( t ) ) out.push_back( t );
    for( const SLiveMidiFeed &f : current_.midiFeeds )
        if( std::find( out.begin(), out.end(), f.armed ) == out.end() )
            out.push_back( f.armed );
    return out;
}

// Compared by POINTER VALUE only, never dereferenced: a track in heard_ may
// have died since (QBX-300's lesson), and nothing here may touch it.
void SLiveMonitor::noteHeard_()
{
    std::vector<const STrack *> now = heardNow_();
    if( now == heard_ ) return;
    heard_.swap( now );
    emit monitoredInputsChanged();
}

double SLiveMonitor::inputPeak( const STrack *track ) const
{
    for( std::size_t i = 0; i < current_.sources.size() && i < sources_.size(); ++i )
        if( current_.sources[i] == track && sources_[i] )
            return sources_[i]->peekPeak();
    return 0.0;
}

double SLiveMonitor::takeInputPeak( const STrack *track )
{
    for( std::size_t i = 0; i < current_.sources.size() && i < sources_.size(); ++i )
        if( current_.sources[i] == track && sources_[i] )
            return sources_[i]->takePeak();
    return 0.0;
}

// The non-clearing twin — see the header. Exactly one mount may TAKE.
double SLiveMonitor::peekInputPeak( const STrack *track ) const
{
    for( std::size_t i = 0; i < current_.sources.size() && i < sources_.size(); ++i )
        if( current_.sources[i] == track && sources_[i] )
            return sources_[i]->peekPeak();
    return 0.0;
}

// ONE SPELLING OF "what about this track can make a published plan stale",
// used for a closure member and for the MASTER LANE alike. It was inlined in
// planSignature() and the master lane simply was not asked; a second, hand-
// written copy for the master would be the same bug waiting on a third
// property being added to only one of them.
static void appendTrackSignature( std::vector<std::uintptr_t> &sig, STrack *t )
{
    if( !t ) { sig.push_back( 0u ); return; }
    sig.push_back( (std::uintptr_t) t );
    sig.push_back( (std::uintptr_t) t->getChannels() );
    if( SPluginChain *chain = t->getPluginChain() ) {
        const int n = chain->getSlotCount();
        for( int i = 0; i < n; ++i ) {
            SPluginSlot *slot = chain->getSlotAt( i );
            sig.push_back( slot ? (std::uintptr_t) slot->getProcessor().get() : 0u );
        }
    }
    if( t->gainStageComponent() ) {
        // The fader, as bits: the pump replays an Envelope SNAPSHOT, so a
        // gain that moved is a plan that is out of date.
        const twGainStage::Envelope e = t->gainStageComponent()->envelope();
        std::uintptr_t bits = 0;
        std::memcpy( &bits, &e.base, sizeof( bits ) < sizeof( e.base )
                                          ? sizeof( bits ) : sizeof( e.base ) );
        sig.push_back( bits );
        sig.push_back( e.muted ? 1u : 0u );
        sig.push_back( (std::uintptr_t) e.vol.get() );
        sig.push_back( (std::uintptr_t) e.mute.get() );
    }
    sig.push_back( 0xFFFFu );   // a member separator, so two shapes cannot alias
}

std::vector<std::uintptr_t> SLiveMonitor::planSignature() const
{
    std::vector<std::uintptr_t> sig;
    for( STrack *t : current_.ordered )
        appendTrackSignature( sig, t );

    // THE MASTER LANE, WHICH IS NOT A CLOSURE MEMBER AND WAS THEREFORE INVISIBLE
    // HERE. D2 keeps the master lane out of childLinks(), so it is in no
    // closure and the loop above never reaches it -- which meant an insert, a
    // fader move, a mute or an automation lane on the MASTER changed nothing
    // in this signature and pumpEdits() never fired. The live plan then kept
    // whatever master shape it was built with for the whole life of the arm.
    //
    // Under the LINEAR split that is not cosmetic: the freeze path applies the
    // new master insert to the frozen root page while the ring bypasses it, and
    // the RT adds the two together. The halves stop belonging to the same
    // signal -- the mismatch D4a's shape check exists to prevent, undetected
    // because nothing re-asked. Gate: master_insert_while_monitoring.
    sig.push_back( 0xEEEEu );
    if( SStdMixer *mixer = rootMixer() )
        appendTrackSignature( sig, mixer->masterLane() );
    // Each live arrangement's master lane is a node of the plan (QBX-286).
    for( const SLiveClosure::Arrangement &a : current_.arrangements )
        if( a.mixer ) appendTrackSignature( sig, a.mixer->masterLane() );
    // THE CLICK, so a TEMPO or TIME-SIGNATURE edit republishes (design section
    // 3's rebuild triggers). Asked rather than wired, exactly like the fader:
    // `set-tempo` re-derives every beats-timebase link in the project and would
    // otherwise have to know about the live lane as well.
    // PROPOSAL 60 M10: the constrain switch is a plan input (it moves D), and
    // asking it here republishes on every way it can be written -- the
    // transport toggle, the Options page, set-option, a vault delivery.
    sig.push_back( 0xC0D5u );
    sig.push_back( constrainDelayCompensationOption() ? 1u : 0u );
    sig.push_back( current_.metronome ? 1u : 0u );
    if( current_.metronome ) {
        if( SProject *p = app_ ? app_->getCurrentProject() : nullptr ) {
            sig.push_back( (std::uintptr_t) p->tempoMap().usPerQuarter() );
            sig.push_back( (std::uintptr_t) p->tempoMap().numerator() );
            sig.push_back( (std::uintptr_t) p->tempoMap().denominator() );
        }
        sig.push_back( (std::uintptr_t) llround(
            1000.0 * SSettings::instance()
                         .value( SOpt::MetronomeLevel,
                                 SOpt::def( SOpt::MetronomeLevel ) ).toDouble() ) );
    }
    return sig;
}

std::uint64_t SLiveMonitor::liveOwnedRefusals()
{
    return audio::twPluginSlotProcessor::liveOwnedRefusals();
}

std::uint64_t SLiveMonitor::liveReleasedRenders()
{
    return audio::twPluginSlotProcessor::liveReleasedRenders();
}

std::uint64_t SLiveMonitor::tailFramesPlayedTotal()
{
    return twLiveTail::totalFramesPlayed();
}

std::uint64_t SLiveMonitor::tailRunOutsTotal()
{
    return twLiveTail::totalRunOuts();
}

void SLiveMonitor::setTailCapForTest( qint64 frames )
{
    twLiveTail::setCapForTest( (length_t)( frames < 0 ? 0 : frames ) );
}

void SLiveMonitor::setTailPaceForTest( double speed )
{
    twLiveTail::setPaceForTest( speed );
}

std::uint64_t SLiveMonitor::rateRefusals() const
{
    std::shared_ptr<twSpeaker> spk = app_ ? app_->getSpeaker()
                                          : std::shared_ptr<twSpeaker>();
    return spk ? spk->liveRateRefusals() : 0;
}

std::uint64_t SLiveMonitor::pumpResyncFrames() const
{
    return pump_ ? pump_->resyncFrames() : 0;
}

std::uint64_t SLiveMonitor::pumpCatchUpResyncFrames() const
{
    return pump_ ? pump_->catchUpResyncFrames() : 0;
}

std::uint64_t SLiveMonitor::pumpCatchUps() const
{
    return pump_ ? pump_->catchUps() : 0;
}

std::uint64_t SLiveMonitor::pumpForcedLateCatchUpFrames() const
{
    return pump_ ? pump_->forcedLateCatchUpFrames() : 0;
}

std::uint64_t SLiveMonitor::inputDiscardedFrames() const
{
    return bridge_ ? bridge_->stats().liveDiscarded : 0;
}

bool SLiveMonitor::deferPumpSeekForTest( int ms )
{
    if( !pump_ ) return false;
    pump_->deferNextSeekForTest( ms );
    return true;
}

bool SLiveMonitor::forcePumpLateForTest( qint64 frames )
{
    if( !pump_ ) return false;
    pump_->forceLateForTest( (std::int64_t)frames );
    return true;
}

std::uint64_t SLiveMonitor::pumpEarlyChases() const
{
    return pump_ ? pump_->earlyChases() : 0;
}

std::uint64_t SLiveMonitor::pumpChaseMisses() const
{
    return pump_ ? pump_->chaseMisses() : 0;
}

std::uint64_t SLiveMonitor::pumpChaseMissFrames() const
{
    return pump_ ? pump_->chaseMissFrames() : 0;
}

std::uint64_t SLiveMonitor::pumpPreRollTracks() const
{
    return pump_ ? pump_->preRollTracks() : 0;
}

std::uint64_t SLiveMonitor::pumpExcusedCatchUps() const
{
    return pump_ ? pump_->excusedCatchUps() : 0;
}

std::uint64_t SLiveMonitor::pumpRepositions() const
{
    return pump_ ? pump_->repositions() : 0;
}

std::uint64_t SLiveMonitor::pumpJoins() const
{
    return pump_ ? pump_->joins() : 0;
}

std::uint64_t SLiveMonitor::pumpJoinHandBacks() const
{
    return pump_ ? pump_->joinHandBacks() : 0;
}

std::uint64_t SLiveMonitor::pumpJoinLate() const
{
    return pump_ ? pump_->joinLate() : 0;
}

std::uint64_t SLiveMonitor::pumpJoinCancels() const
{
    return pump_ ? pump_->joinCancels() : 0;
}

std::uint64_t SLiveMonitor::pumpRechases() const
{
    return pump_ ? pump_->rechases() : 0;
}

std::uint64_t SLiveMonitor::pumpRechaseFadeOuts() const
{
    return pump_ ? pump_->rechaseFadeOuts() : 0;
}

std::uint64_t SLiveMonitor::pumpRechaseFadeIns() const
{
    return pump_ ? pump_->rechaseFadeIns() : 0;
}

std::uint64_t SLiveMonitor::pumpRechaseGapFrames() const
{
    return pump_ ? pump_->rechaseGapFrames() : 0;
}

std::uint64_t SLiveMonitor::pumpTailDeferrals() const
{
    return pump_ ? pump_->tailDeferrals() : 0;
}

std::uint64_t SLiveMonitor::pumpJoinGrows() const
{
    return pump_ ? pump_->joinGrows() : 0;
}

std::uint64_t SLiveMonitor::pumpJoinReopens() const
{
    return pump_ ? pump_->joinReopens() : 0;
}

std::uint64_t SLiveMonitor::pumpJoinDrops() const
{
    return pump_ ? pump_->joinDrops() : 0;
}

std::uint64_t SLiveMonitor::pumpJoinArrivalMoves() const
{
    return pump_ ? pump_->joinArrivalMoves() : 0;
}

std::uint64_t SLiveMonitor::pumpJoinNewChildren() const
{
    return pump_ ? pump_->joinNewChildren() : 0;
}

std::uint64_t SLiveMonitor::pumpJoinHandIns() const
{
    return pump_ ? pump_->joinHandIns() : 0;
}

std::uint64_t SLiveMonitor::pumpJoinCombines() const
{
    return pump_ ? pump_->joinCombines() : 0;
}

std::uint64_t SLiveMonitor::pumpJoinTakeOvers() const
{
    return pump_ ? pump_->joinTakeOvers() : 0;
}

std::uint64_t SLiveMonitor::pumpJoinMaxClaimLagSteps() const
{
    return pump_ ? pump_->joinMaxClaimLagSteps() : 0;
}

std::uint64_t SLiveMonitor::pumpAlignGrows() const
{
    return pump_ ? pump_->alignGrows() : 0;
}

std::uint64_t SLiveMonitor::pumpAlignHoles() const
{
    return pump_ ? pump_->alignHoles() : 0;
}

qint64 SLiveMonitor::pumpBlockFrames() const
{
    std::shared_ptr<const twLivePlan> plan = pump_ ? pump_->plan() : nullptr;
    return plan ? (qint64)plan->blockFrames : 0;
}

void SLiveMonitor::delayLiveChasesForTest( int ms, int count )
{
    audio::twPluginSlotProcessor::delayLiveChasesForTest( ms, count );
}

void SLiveMonitor::delayFrozenPagesForTest( int ms )
{
    CaptureRevalidator::delayPagesForTest( ms );   // QBX-527
}

// --- TEST SEAM (QBX-451): the arm's freeze window ---------------------------

namespace {
CaptureRevalidator *currentRevalidator( SApplication *app )
{
    SProject *p = app ? app->getCurrentProject() : nullptr;
    return p ? p->getRevalidator() : nullptr;
}
}  // namespace

void SLiveMonitor::armInterleaveDemand_()
{
    // Stale the track's render path over the one page FIRST, so every chain
    // from the root down to the track has to be rendered there: a current
    // page is a cache hit, and the case would pass without reaching a slot.
    ArmInterleaveSeam &s = *armInterleave_;
    CaptureRevalidator *sched = currentRevalidator( app_ );
    SStdMixer *mix = rootMixer();
    const std::shared_ptr<twRewire> root = mix ? mix->masterRewireComponent()
                                               : std::shared_ptr<twRewire>();
    if( !sched || !root ) return;
    if( s.track )
        s.track->invalidateRenderPathRange(
            s.pos, s.pos + (offset_t)twOutputPage::FRAME_CAPACITY );
    s.demand = sched->requestGraphPages( root, s.pos, 1, 9 );
}

bool SLiveMonitor::setArmInterleaveForTest( STrack *track, qint64 pagePos, int mode )
{
    CaptureRevalidator *sched = currentRevalidator( app_ );
    if( !sched || !track || !rootMixer() || pagePos < 0 ) return false;
    if( !armInterleave_ ) armInterleave_ = std::make_unique<ArmInterleaveSeam>();
    ArmInterleaveSeam &s = *armInterleave_;
    if( s.armed ) return false;
    const bool replan = mode == ArmInterleaveReplan;
    const offset_t cap = (offset_t)twOutputPage::FRAME_CAPACITY;
    if( mode == ArmInterleaveRetry ) {
        // QBX-477: hold the node that CONSUMES the track after its first
        // render: one whose dep is the track's OUTPUT (its root component).
        // Only a consumer outside the track names that; a node of the track's
        // own chain would be in the arm's retire set, which waits for it.
        std::vector<const twComponent *> deps;
        if( track->getRootComponent() ) deps.push_back( track->getRootComponent().get() );
        s.armed       = true;
        s.replan      = false;
        s.retry       = true;
        s.track       = track;
        s.pos         = ( (offset_t)pagePos / cap ) * cap;
        s.demand.reset();
        s.completed   = false;
        s.notProduced = -1;
        s.refusals    = 0;
        sched->setVerifyHoldForTest( deps, s.pos );
        armInterleaveDemand_();
        if( !sched->waitVerifyHoldReachedForTest( std::chrono::milliseconds( 2000 ) ) ) {
            sched->releaseVerifyHoldForTest();
            s.armed = false;
            s.retry = false;
            TW_LOGW( "shell", "[LIVE] TEST SEAM (QBX-477): no node consuming the track's chain "
                     "at %lld reached its verify within 2 s - not armed", (long long)s.pos );
            return false;
        }
        TW_LOGW( "shell", "[LIVE] TEST SEAM (QBX-477): armed - a node consuming the track at "
                 "root page %lld is held before its verify-at-publish; released once the next "
                 "arm owns its processors", (long long)s.pos );
        return true;
    }
    s.armed       = true;
    s.retry       = false;
    s.replan      = replan;
    s.track       = track;
    s.pos         = ( (offset_t)pagePos / cap ) * cap;
    s.demand.reset();
    s.completed   = false;
    s.notProduced = -1;
    s.refusals    = 0;
    // Nothing the demand plans may run before the arm has taken its
    // processors: that is the whole window.
    sched->pause();
    if( !replan ) armInterleaveDemand_();
    TW_LOGW( "shell", "[LIVE] TEST SEAM (QBX-451): armed - revalidator paused, root page %lld "
             "demanded %s the next arm's drain; it resumes once the arm owns its processors",
             (long long)s.pos, replan ? "right AFTER" : "BEFORE" );
    return true;
}

void SLiveMonitor::armInterleaveAfterDrain_()
{
    if( !armInterleave_ || !armInterleave_->armed || !armInterleave_->replan ) return;
    if( !armInterleave_->demand ) armInterleaveDemand_();
}

void SLiveMonitor::armInterleaveAfterOwn_()
{
    if( !armInterleave_ || !armInterleave_->armed ) return;
    ArmInterleaveSeam &s = *armInterleave_;
    s.armed = false;
    const std::uint64_t before = liveOwnedRefusals();
    CaptureRevalidator *sched = currentRevalidator( app_ );
    const std::uint64_t skipsBefore = sched ? sched->graphStats().retiredRefetchSkips : 0;
    if( sched ) {
        if( s.retry ) sched->releaseVerifyHoldForTest();
        else          sched->resume();
    }
    s.completed   = s.demand && s.demand->waitFor( std::chrono::milliseconds( 2000 ) );
    s.notProduced = s.demand ? s.demand->notProduced() : -1;
    s.refusals    = liveOwnedRefusals() - before;
    s.skips       = sched ? (std::int64_t)( sched->graphStats().retiredRefetchSkips - skipsBefore )
                          : -1;
    ++s.fired;
    TW_LOGW( "shell", "[LIVE] TEST SEAM (QBX-451/477): fired - root page %lld %s, notProduced=%d, "
             "liveOwnedRefusals while it ran=%llu, retired deps kept by a retry=%lld",
             (long long)s.pos, s.completed ? "completed" : "NOT completed",
             s.notProduced, (unsigned long long)s.refusals, (long long)s.skips );
}

QString SLiveMonitor::armInterleaveReportForTest( int *fired )
{
    if( !armInterleave_ ) {
        if( fired ) *fired = 0;
        return QStringLiteral( "fired=0 completed=0 notProduced=-1 refusals=0 retry=0 skips=-1" );
    }
    ArmInterleaveSeam &s = *armInterleave_;
    // THE SAFETY: an armed seam whose arm never came would leave the
    // revalidator paused for the rest of the run.
    if( s.armed ) {
        s.armed = false;
        if( CaptureRevalidator *sched = currentRevalidator( app_ ) ) {
            if( s.retry ) sched->releaseVerifyHoldForTest();
            else          sched->resume();
        }
    }
    const QString out = QStringLiteral( "fired=%1 completed=%2 notProduced=%3 refusals=%4 "
                                        "retry=%5 skips=%6" )
                            .arg( s.fired ).arg( s.completed ? 1 : 0 ).arg( s.notProduced )
                            .arg( (qulonglong)s.refusals ).arg( s.retry ? 1 : 0 )
                            .arg( (qlonglong)s.skips );
    if( fired ) *fired = s.fired;
    s.fired = 0;
    return out;
}

QString SLiveMonitor::describe() const
{
    QString s = QStringLiteral( "live=%1 tracks=%2 sources=%3" )
                    .arg( active() ? "on" : "off" )
                    .arg( current_.ordered.size() )
                    .arg( current_.sources.size() );
    if( bridge_ )
        s += QStringLiteral( " input=%1 inCh=%2 inLat=%3" )
                 .arg( inputDeviceId_ )
                 .arg( bridge_->inputChannels() )
                 .arg( bridge_->inputLatencyFrames() );
    if( pump_ )
        s += QStringLiteral( " blocks=%1 repositions=%2 catchUps=%3 misses=%4 shortfalls=%5" )
                 .arg( pump_->blocks() ).arg( pump_->repositions() ).arg( pump_->catchUps() )
                 .arg( pump_->frozenInputMisses() ).arg( pump_->inputShortfalls() );
    if( !midiLive_.empty() ) {
        s += QStringLiteral( " midi=%1" ).arg( midiLive_.size() );
        for( const MidiLive &m : midiLive_ ) {
            // proc= (QBX-385): is the source on the processor the consumer's
            // slot 0 holds NOW, live-owned and carrying it? `stale` is the
            // entry that says live over a silent track; `none` a consumer
            // with no running instrument.
            SPluginSlot *slot = m.feed.consumer ? m.feed.consumer->instrumentSlot()
                                                : nullptr;
            const std::shared_ptr<audio::twPluginSlotProcessor> now =
                slot ? slot->getProcessor() : nullptr;
            const std::shared_ptr<audio::twPluginSlotProcessor> on = m.proc.lock();
            const char *proc = !now ? "none"
                             : ( now == on && now->liveOwned() && now->hasLiveEventSource() )
                                   ? "ok" : "stale";
            s += QStringLiteral( " [%1<-%2:%3 held=%4 late=%5 thru=%6 proc=%7]" )
                     .arg( m.feed.consumer ? m.feed.consumer->getSName()
                                           : QStringLiteral( "?" ) )
                     .arg( m.auditionOnly ? QStringLiteral( "audition" ) : m.feed.port )
                     .arg( m.feed.channel < 0 ? QStringLiteral( "any" )
                                              : QString::number( m.feed.channel ) )
                     .arg( m.source ? (qulonglong) m.source->heldNotes() : 0ull )
                     .arg( m.source ? (qulonglong) m.source->lateClamped() : 0ull )
                     .arg( m.thru ? QStringLiteral( "on" ) : QStringLiteral( "off" ) )
                     .arg( QLatin1String( proc ) );
        }
    }
    if( current_.metronome )
        s += QStringLiteral( " metronome=on clicks=%1" )
                 .arg( metronome_ ? (qulonglong) metronome_->clicksEmitted() : 0ull );
    else
        s += QStringLiteral( " metronome=off" );
    if( countInActive_ )
        s += QStringLiteral( " countIn=%1/%2" )
                 .arg( (qlonglong) countInRemainingFrames() )
                 .arg( (qlonglong) countInTotal_ );
    if( !lastRefusal_.isEmpty() ) s += QStringLiteral( " refused='%1'" ).arg( lastRefusal_ );
    // APPENDED (QBX-385): every live-owned processor in the project, counted
    // off the processors. A plugin moved out of a live track and left owned
    // shows here as one too many, with no wall clock involved.
    s += QStringLiteral( " owned=%1" ).arg( liveOwnedProcessorCount() );
    // APPENDED (QBX-436): the RT side of the ring, cumulative since the lane
    // was opened - how many ring spans the epoch gate REFUSED (`gated`), how
    // many future gaps it left silent (`notYet`), how many entries it dropped
    // behind the playhead and how often it ran empty. A flip that silences
    // the whole live lane shows up here as gated spans, with no audio read.
    if( std::shared_ptr<twSpeaker> spk = app_ ? app_->getSpeaker() : nullptr ) {
        const twLiveMixRing &r = spk->liveRing();
        s += QStringLiteral( " ring=summed:%1/gated:%2/notYet:%3/dropped:%4/starved:%5" )
                 .arg( (qulonglong) r.summed() ).arg( (qulonglong) r.gated() )
                 .arg( (qulonglong) r.notYet() ).arg( (qulonglong) r.dropped() )
                 .arg( (qulonglong) r.misses() );
    }
    // APPENDED (QBX-436/437): repositions that kept the queued run (a new
    // plan on the timeline playing), and disarm tails that ended on the
    // kDisarmTailMaxMs cap instead of the re-summed page being served.
    s += QStringLiteral( " keptRepositions=%1 tailTimeouts=%2" )
             .arg( pump_ ? (qulonglong) pump_->keptRepositions() : 0ull )
             .arg( (qulonglong) tailTimeouts_ );
    // APPENDED (QBX-438): refused ring spans whose STEADY layer was summed
    // (the flux gated alone), RT callbacks that held the root page for a flip,
    // holds dropped at their cap, and holds the engine could not keep (no
    // older page covered the position).
    if( std::shared_ptr<twSpeaker> spk = app_ ? app_->getSpeaker() : nullptr ) {
        const twLiveMixRing &r = spk->liveRing();
        audio::AudioEngine *eng = spk->getAudioEngine();
        s += QStringLiteral( " split=%1 holds=%2 holdTimeouts=%3 holdMisses=%4" )
                 .arg( (qulonglong) r.split() ).arg( (qulonglong) r.holds() )
                 .arg( (qulonglong) r.holdTimeouts() )
                 .arg( eng ? (qulonglong) eng->liveHoldMisses() : 0ull );
        // APPENDED (QBX-439): hand-back seams the engine crossfaded.
        s += QStringLiteral( " seamFades=%1" )
                 .arg( eng ? (qulonglong) eng->liveSeamFades() : 0ull );
        // APPENDED (QBX-444): arm seams the engine crossfaded.
        s += QStringLiteral( " armSeamFades=%1" )
                 .arg( eng ? (qulonglong) eng->liveArmSeamFades() : 0ull );
        // APPENDED (QBX-455): whole ring spans that followed a FLUX fade left
        // unfinished or fading out - where the staying members used to fade
        // in from 0 at another member's disarm. They start at unity now.
        s += QStringLiteral( " fluxHandoffs=%1" ).arg( (qulonglong) r.fluxHandoffs() );
        // APPENDED (QBX-522, playback inv. 21 as amended): lane openings under a Closure
        // whose frozen copy the RT faded out against the ring's fade-in.
        s += QStringLiteral( " closureOpenFades=%1" ).arg( (qulonglong) spk->closureOpenFades() );
    }
    // APPENDED (QBX-443, shell inv. 102): processors a kept reposition chased
    // EARLY (at adoption), and the chase misses left - kept-reposition chases
    // whose first block reached the ring after the RT played past it, with
    // the frames the RT went without.
    s += QStringLiteral( " earlyChases=%1 chaseMisses=%2 chaseMissFrames=%3" )
             .arg( (qulonglong) pumpEarlyChases() )
             .arg( (qulonglong) pumpChaseMisses() )
             .arg( (qulonglong) pumpChaseMissFrames() );
    // APPENDED (QBX-453): catch-ups past the bound that the pump's own chase
    // or catch-up made it late for - excused, not repositioned.
    s += QStringLiteral( " excusedCatchUps=%1" ).arg( (qulonglong) pumpExcusedCatchUps() );
    // APPENDED (QBX-493, shell inv. 98 item 4 as amended): alignment lines of a
    // live track whose delay grew at a plan adoption, and of those the ones
    // that reached past the history the line held (a silent run, faded in).
    s += QStringLiteral( " alignGrows=%1 alignHoles=%2" )
             .arg( (qulonglong) pumpAlignGrows() )
             .arg( (qulonglong) pumpAlignHoles() );
    // APPENDED (QBX-454): hand-backs whose tail was PRE-RENDERED by the pump's
    // tail worker, how many of those buffers completed (cap or silence) and
    // how many were cancelled (a seek, a wrap, a transport edge, a run-out),
    // the pump's run-outs (the worker behind with no slack left), and the
    // frames rendered by the worker and played by the pump - the tail in
    // flight included.
    {
        quint64 rendered = tailFramesRendered_, played = tailFramesPlayed_,
                runOuts = tailRunOuts_, waits = tailWaits_, released = tailReleasedRenders_;
        if( tail_ ) {
            rendered += tail_->framesRendered();
            played   += tail_->framesPlayed();
            runOuts  += tail_->runOutFades() + tail_->starved();
            waits    += tail_->waits();
        }
        if( tailStage_ != TailStage::None )
            released += audio::twPluginSlotProcessor::liveReleasedRenders() - tailReleasedAtStart_;
        s += QStringLiteral( " tailPreRenders=%1 tailCompletes=%2 tailCancels=%3 tailRunOuts=%4"
                             " tailRendered=%5 tailPlayed=%6 tailWaits=%7" )
                 .arg( (qulonglong) tailPreRenders_ ).arg( (qulonglong) tailCompletes_ )
                 .arg( (qulonglong) tailCancels_ ).arg( (qulonglong) runOuts )
                 .arg( (qulonglong) rendered ).arg( (qulonglong) played )
                 .arg( (qulonglong) waits );
        // ...and, APPENDED after them, plugins inv. 71's count over the
        // hand-backs alone: renders of a released processor by a live thread
        // between a tail's pre-render and its end. 0 is the author's rule.
        s += QStringLiteral( " tailReleasedRenders=%1" ).arg( (qulonglong) released );
    }
    // APPENDED (QBX-465, inv. 107): the input channels the live lane asked the
    // device for, whether the device deferred them (not in the stream yet),
    // and the re-opens made to land a deferred set.
    s += QStringLiteral( " inMask=0x%1 inPending=%2 inReopens=%3" )
             .arg( (qulonglong) openChannelMask_, 0, 16 )
             .arg( inputChannelsPending_ ? 1 : 0 )
             .arg( (qulonglong) inputReopens_ );
    // APPENDED (QBX-481, inv. 97 item 3 (k) as amended): hand-back tails the
    // pump RESTARTED at a seek or a loop wrap while the worker still held the
    // departing members (the tail in flight included), and the seeks this
    // monitor kept the pre-render for instead of handing back.
    s += QStringLiteral( " tailRestarts=%1 tailSeekRestarts=%2" )
             .arg( (qulonglong)( tailRestarts_ + ( tail_ ? tail_->restarts() - tail_->rerenders() : 0 ) ) )
             .arg( (qulonglong) tailSeekRestarts_ );
    // APPENDED (QBX-481, playback inv. 32): RT callbacks whose ring gate ran
    // span by span - the pull crossed into a page of another epoch.
    {
        std::shared_ptr<twSpeaker> spk = app_ ? app_->getSpeaker() : nullptr;
        s += QStringLiteral( " spanSplits=%1 spanHardEdges=%2" )
                 .arg( spk ? (qulonglong) spk->liveSpanSplits() : 0ull )
                 .arg( spk ? (qulonglong) spk->liveSpanHardEdges() : 0ull );
    }
    // APPENDED (QBX-485, playback inv. 34): claimed tails TAKEN BACK at a
    // seek or a wrap, the claim holds a seek set (and those that ran out
    // with no restart for them), the restarts the PUMP made on its own
    // thread and the frames it rendered so (the tail in flight included),
    // and the retake seams the engine crossfaded.
    {
        const quint64 pr = tailPumpRestarts_ + ( tail_ ? tail_->pumpRestarts() : 0 );
        const quint64 pf = tailPumpFrames_ + ( tail_ ? tail_->pumpFrames() : 0 );
        std::shared_ptr<twSpeaker> spk = app_ ? app_->getSpeaker() : nullptr;
        s += QStringLiteral( " tailTakeBacks=%1 tailSeekHolds=%2 tailHoldExpiries=%3"
                             " tailPumpRestarts=%4 tailPumpFrames=%5 retakeSeamFades=%6" )
                 .arg( (qulonglong) tailTakeBacks_ ).arg( (qulonglong) tailSeekHolds_ )
                 .arg( (qulonglong) tailHoldExpiries_ ).arg( (qulonglong) pr )
                 .arg( (qulonglong) pf )
                 .arg( ( spk && spk->getAudioEngine() )
                           ? (qulonglong) spk->getAudioEngine()->liveRetakeSeamFades() : 0ull );
    }
    // APPENDED (QBX-487, playback inv. 34 as amended): a wrap SEEN COMING -
    // the claims it held, the claimed tails asked back ahead of it, the
    // wraps that did not come after all, and the take-backs still made late
    // (the wrap came before the monitor answered: the member absent until
    // then, faded in).
    s += QStringLiteral( " tailWrapHolds=%1 tailWrapAsks=%2 tailWrapNoShows=%3 tailLateTakeBacks=%4" )
             .arg( (qulonglong)( tailWrapHolds_ + ( tail_ ? tail_->wrapHolds() : 0 ) ) )
             .arg( (qulonglong)( tailWrapAsks_ + ( tail_ ? tail_->wrapAsks() : 0 ) ) )
             .arg( (qulonglong)( tailWrapNoShows_ + ( tail_ ? tail_->wrapNoShows() : 0 ) ) )
             .arg( (qulonglong)( tailLateTakeBacks_ + ( tail_ ? tail_->lateTakeBacks() : 0 ) ) );
    // APPENDED (QBX-488, playback inv. 36): a disarm while the join worker
    // still rendered part of the departing track - the join's hand-overs of
    // that part to the tail at its frontier, and those made late (the job
    // cancelled, or past its frontier), the tail in flight included.
    s += QStringLiteral( " tailJoinHandOvers=%1 tailJoinLate=%2" )
             .arg( (qulonglong)( tailJoinHandOvers_ + ( tail_ ? tail_->joinHandOvers() : 0 ) ) )
             .arg( (qulonglong)( tailJoinLate_ + ( tail_ ? tail_->joinLateHandOvers() : 0 ) ) );
    // APPENDED (QBX-528, shell inv. 13 as amended): Closure plans
    // published that carried a disarm prime / all Closure plans published.
    // The first is 0 by construction: under a Closure no entry may be gated
    // EpochResummed, because each one is the whole master.
    s += QStringLiteral( " closurePrimes=%1/%2" )
             .arg( (qulonglong) closurePrimes_ ).arg( (qulonglong) closurePlans_ );
    // APPENDED (QBX-527, shell inv. 97 item 3 (k) as amended): hand-backs
    // under a Closure (pre-rendered, ended on the departing roots' pages),
    // and those that ended on the time bound instead (0 is the rule).
    s += QStringLiteral( " closureHandbacks=%1 closurePageTimeouts=%2" )
             .arg( (qulonglong) closureHandbacks_ ).arg( (qulonglong) closurePageTimeouts_ );
    // APPENDED (QBX-499, plan 61 M1, playback invs. 38-40): the pump's OWNER
    // TABLE (shadow mode: the masks still decide) - its entries per owner and
    // its re-chase overrides as of the pump's last wake, the transfers it
    // mirrored (cumulative, this lane's pump), and its disagreements with
    // the masks (0 is the rule; every qxa case asserts the process total).
    // QBX-546 (playback inv. 29, O1): ownerConflicts= is the TWO-RENDERER
    // count (the pump's ownerPredicateConflicts()) - checks at which a
    // processor a live join member still holds sat on a track the pump
    // renders (a cancelled member's processor on the output track). 0 is
    // the rule (live_join_cancelled_to_master).
    if( pump_ )
        s += QStringLiteral( " owners=pump:%1/join:%2/tail:%3/freeze:%4/overrides:%5"
                             " transfers=%6 ownerShadow=%7 ownerConflicts=%8" )
                 .arg( (qulonglong) pump_->ownerCount( twLiveOwner::Pump ) )
                 .arg( (qulonglong) pump_->ownerCount( twLiveOwner::Join ) )
                 .arg( (qulonglong) pump_->ownerCount( twLiveOwner::Tail ) )
                 .arg( (qulonglong) pump_->ownerCount( twLiveOwner::Freeze ) )
                 .arg( (qulonglong) pump_->ownerOverrides() )
                 .arg( (qulonglong) pump_->ownerTransfers() )
                 .arg( (qulonglong) pump_->ownerShadowDisagreements() )
                 .arg( (qulonglong) pump_->ownerPredicateConflicts() );
    else
        s += QStringLiteral( " owners=none transfers=0 ownerShadow=0 ownerConflicts=0" );
    // APPENDED (QBX-529): the input bridge's device wakes and
    // timeouts, the live pull's prime (pulls it refused, primes completed),
    // and the process-wide count of the file input's late-block test seam.
    {
        audio::CaptureBridgeStats bs;
        if( bridge_ ) bs = bridge_->stats();
        s += QStringLiteral( " inWakes=%1 inTimeouts=%2 inPrimes=%3 inPrimeWaits=%4 inLate=%5" )
                 .arg( (qulonglong) bs.signalWakes ).arg( (qulonglong) bs.timeoutWakes )
                 .arg( (qulonglong) bs.livePrimes ).arg( (qulonglong) bs.livePrimeWaits )
                 .arg( (qulonglong) audio::fileInputLateBlocksForTest() );
        // APPENDED (QBX-530): a restart gives the input back. The bridge's
        // rewinds, the frames it served again, its primed pulls that came
        // back short (a silent block after the first sound), the live ring's
        // highest fill before a recent fresh pull and whether that still
        // holds the standing margin; then the pump's restarts that dropped
        // frames unplayed, those frames, what the input served again for
        // them, and the frames the RT starved between such a restart and the
        // new run's first block.
        s += QStringLiteral( " inRewinds=%1 inReplayed=%2 inShort=%3 inFillHi=%4 inMargin=%5" )
                 .arg( (qulonglong) bs.liveRewinds ).arg( (qulonglong) bs.liveReplayed )
                 .arg( (qulonglong) bs.liveShortPulls ).arg( (qulonglong) bs.liveFillHi )
                 .arg( bs.liveMarginHeld() ? 1 : 0 );
        s += QStringLiteral( " restartReplays=%1 restartUnplayed=%2 restartReplayed=%3"
                             " restartStarved=%4" )
                 .arg( (qulonglong)( pump_ ? pump_->restartReplays() : 0 ) )
                 .arg( (qulonglong)( pump_ ? pump_->restartUnplayedFrames() : 0 ) )
                 .arg( (qulonglong)( pump_ ? pump_->restartReplayedFrames() : 0 ) )
                 .arg( (qulonglong)( pump_ ? pump_->restartStarvedFrames() : 0 ) );
    }
    // APPENDED (QBX-506, plan 61 M7; playback inv. 29's job rule): the live
    // worker jobs' MISS ACCOUNT, the counter plan 61 M9's entry criterion
    // reads - late frames at the pump's late points that were a CAPACITY
    // miss (the member was ready, its resources free, while its worker ran a
    // member sharing none of them) and those that were a RESOURCE miss.
    s += QStringLiteral( " jobCapacityMisses=%1 jobResourceMisses=%2" )
             .arg( (qulonglong)( pump_ ? pump_->jobCapacityMissFrames() : 0 ) )
             .arg( (qulonglong)( pump_ ? pump_->jobResourceMissFrames() : 0 ) );
    // APPENDED (QBX-545, plan 61 §3.7): the seek runs' account - armed,
    // adopted, late (the RT jumped first: a reposition at the clock),
    // abandoned, the frames a seek dropped unplayed (counted, never served
    // again), the seeks the test seam deferred (inject-seek-late), and
    // QBX-530's restart account since the newest seek (restarts that counted
    // frames for a replay, and those frames: 0 across a seek).
    s += QStringLiteral( " seekRuns=%1 seekAdopted=%2 seekLate=%3 seekAbandoned=%4"
                         " seekUnplayed=%5 seekDeferred=%6 sinceSeekReplays=%7"
                         " sinceSeekRestartUnplayed=%8" )
             .arg( (qulonglong)( pump_ ? pump_->seekRuns() : 0 ) )
             .arg( (qulonglong)( pump_ ? pump_->seekRunsAdopted() : 0 ) )
             .arg( (qulonglong)( pump_ ? pump_->seekRunsLate() : 0 ) )
             .arg( (qulonglong)( pump_ ? pump_->seekRunsAbandoned() : 0 ) )
             .arg( (qulonglong)( pump_ ? pump_->seekRunUnplayed() : 0 ) )
             .arg( (qulonglong)( pump_ ? pump_->seeksDeferredForTest() : 0 ) )
             .arg( (qulonglong)( pump_ ? pump_->restartReplaysSinceSeek() : 0 ) )
             .arg( (qulonglong)( pump_ ? pump_->restartUnplayedSinceSeek() : 0 ) );
    // APPENDED (QBX-542, plan 61 O8, playback inv. 22): the pump's adoption
    // WAITS - plans that dropped a tail whose worker was still inside a
    // block, so the pump waited for that block to end - and those whose
    // wait ran out with the worker still in it. 0 and 0 is the rule: this
    // monitor never publishes such a plan before the worker is done.
    s += QStringLiteral( " tailAdoptWaits=%1 tailAdoptWaitExpiries=%2" )
             .arg( (qulonglong)( pump_ ? pump_->tailAdoptWaits() : 0 ) )
             .arg( (qulonglong)( pump_ ? pump_->tailAdoptWaitExpiries() : 0 ) );
    // APPENDED (QBX-546, playback inv. 29, plan 61 O1/O2): plans whose
    // adoption WAITED for a cancelled join member's worker, because they put
    // one of its processors on a track the pump renders (the output track).
    s += QStringLiteral( " joinAdoptWaits=%1" )
             .arg( (qulonglong)( pump_ ? pump_->joinAdoptWaits() : 0 ) );
    return s;
}

namespace {
void countOwnedIn( STrack *t, int &n )
{
    SPluginChain *chain = t ? t->getPluginChain() : nullptr;
    if( !chain ) return;
    for( int i = 0; i < chain->getSlotCount(); ++i ) {
        SPluginSlot *slot = chain->getSlotAt( i );
        const std::shared_ptr<audio::twPluginSlotProcessor> p =
            slot ? slot->getProcessor() : nullptr;
        if( p && p->liveOwned() ) ++n;
    }
}
void countOwnedBelow( SObject *node, int &n )
{
    if( !node ) return;
    for( SLink *lk : node->childLinks() ) {
        if( !lk ) continue;
        STrack *t = dynamic_cast<STrack *>( &lk->getSObject() );
        if( !t ) continue;
        countOwnedIn( t, n );
        countOwnedBelow( t, n );
    }
}
}  // namespace

int SLiveMonitor::liveOwnedProcessorCount() const
{
    int n = 0;
    if( SStdMixer *m = rootMixer() ) {
        countOwnedIn( m->masterLane(), n );
        countOwnedBelow( m, n );
    }
    for( const auto &a : arrangementMixers() ) {
        countOwnedIn( a.second->masterLane(), n );
        countOwnedBelow( a.second, n );
    }
    return n;
}

namespace {
// Lane name for a frozen input, by root component. Walks every lane of one
// root; a nested lane is found because the walk descends into child tracks.
const STrack *laneOwningComponent( SObject *node, const twComponent *c )
{
    if( !node || !c ) return nullptr;
    for( SLink *lk : node->childLinks() ) {
        if( !lk ) continue;
        STrack *t = dynamic_cast<STrack *>( &lk->getSObject() );
        if( !t ) continue;
        if( t->getRootComponent().get() == c ) return t;
        if( const STrack *inner = laneOwningComponent( t, c ) ) return inner;
    }
    return nullptr;
}
}  // namespace

QString SLiveMonitor::describePlan() const
{
    std::shared_ptr<const twLivePlan> plan = pump_ ? pump_->plan() : nullptr;
    if( !plan ) return QStringLiteral( "plan=none" );
    auto nameOf = [this]( const std::shared_ptr<twComponent> &c ) -> QString {
        if( const STrack *t = laneOwningComponent( rootMixer(), c.get() ) )
            return t->getSName();
        for( const auto &a : arrangementMixers() )
            if( const STrack *t = laneOwningComponent( a.second, c.get() ) )
                return t->getSName();
        return QStringLiteral( "?" );
    };
    QString s = QStringLiteral( "plan=%1" ).arg( plan->tracks.size() );
    for( const twLiveTrackPlan &tp : plan->tracks ) {
        QStringList live, frozen;
        for( int i : tp.liveChildren )
            live << ( i >= 0 && i < (int) plan->tracks.size()
                          ? QString::fromStdString( plan->tracks[i].name )
                          : QStringLiteral( "?" ) );
        for( const std::shared_ptr<twComponent> &c : tp.frozenInputs )
            frozen << nameOf( c );
        s += QStringLiteral( " [%1 live=%2 frozen=%3]" )
                 .arg( QString::fromStdString( tp.name ) )
                 .arg( live.join( ',' ) )
                 .arg( frozen.join( ',' ) );
    }
    const int out = plan->outputTrack;
    s += QStringLiteral( " out=%1" )
             .arg( out >= 0 && out < (int) plan->tracks.size()
                       ? QString::fromStdString( plan->tracks[out].name )
                       : QStringLiteral( "none" ) );
    // Proposal 60 M8, APPENDED (assert-* verbs match substrings).
    s += QStringLiteral( " latencyRepublishes=%1" ).arg( latencyRepublishes_ );
    // Proposal 60 M10, APPENDED: the backing delay D, the latest live path
    // (D before constrain), the switch, and per track
    // name:own/path/align/frozen-offsets/input-offset -- read off the plan the
    // pump holds, the values its render uses.
    s += QStringLiteral( " backingDelay=%1 liveLatency=%2 constrain=%3 lat=" )
             .arg( plan->backingDelay ).arg( plan->liveLatency )
             .arg( plan->constrain ? 1 : 0 );
    QStringList lat;
    for( const twLiveTrackPlan &tp : plan->tracks ) {
        QStringList offs;
        for( std::int64_t x : tp.frozenOffsets ) offs << QString::number( (qlonglong) x );
        lat << QStringLiteral( "%1:%2/%3/%4/[%5]/%6" )
                   .arg( QString::fromStdString( tp.name ) )
                   .arg( tp.ownLatency ).arg( tp.livePath ).arg( tp.alignDelay )
                   .arg( offs.join( ',' ) )
                   .arg( (qlonglong) tp.inputOffset );
    }
    s += lat.join( ';' );
    // QBX-426 (proposal 60 D10 in the live lane), APPENDED: per track
    // name:faderLin/[insertLin,...] -- the lags behind the block position at
    // which the pump evaluates the fader Envelope and hands each slot its
    // automationLag, read off the plan the pump holds.
    QStringList lags;
    for( const twLiveTrackPlan &tp : plan->tracks ) {
        QStringList ins;
        for( std::uint32_t x : tp.insertLin ) ins << QString::number( x );
        lags << QStringLiteral( "%1:%2/[%3]" )
                    .arg( QString::fromStdString( tp.name ) )
                    .arg( tp.faderLin )
                    .arg( ins.join( ',' ) );
    }
    s += QStringLiteral( " autoLag=" ) + lags.join( ';' );
    // QBX-436/437, APPENDED: the ring gate the pump stamps on this plan's
    // entries, arm/disarm - read off the plan it holds. 0/0 for a plan whose
    // flip does not change the root page (a child of a live folder).
    s += QStringLiteral( " gate=%1/%2" )
             .arg( (qulonglong) plan->flipEpoch ).arg( (qulonglong) plan->flipEpochPrime );
    // QBX-434, APPENDED: the members only an audition hold put in the plan,
    // the ones it treats as constrained (twLiveTrackPlan::unaligned).
    QStringList held;
    for( const twLiveTrackPlan &tp : plan->tracks )
        if( tp.unaligned ) held << QString::fromStdString( tp.name );
    s += QStringLiteral( " auditionHeld=" )
         + ( held.isEmpty() ? QStringLiteral( "-" ) : held.join( ',' ) );
    // QBX-438, APPENDED: the flux - the top-level members this plan's flip
    // moves, written as the ring entry's own layer (0: the gate takes the
    // whole entry).
    s += QStringLiteral( " flux=%1" ).arg( plan->fluxTracks.size() );
    // QBX-521, APPENDED: the republishes that carried an open arm window's
    // members as their flux (armWindowFlux_()).
    s += QStringLiteral( " armWindowCarries=%1" ).arg( armWindowCarries_ );
    return s;
}

// --- the keyboard audition (QBX-434, shell inv. 101) -------------------------

void SLiveMonitor::setAuditionHold( STrack *edited, bool hold )
{
    if( !edited ) return;
    auto it = std::find( auditionHolds_.begin(), auditionHolds_.end(), edited );
    if( hold == ( it != auditionHolds_.end() ) ) return;
    if( hold ) auditionHolds_.push_back( edited );
    else       auditionHolds_.erase( it );
    TW_LOGI( "shell", "[LIVE] audition hold %s: '%s'", hold ? "on" : "off",
             edited->getSName().toStdString().c_str() );
    // THE ONE ARM TRIGGER, so every reader of liveLanesMayHaveChanged() (the
    // piano roll's input tap among them) hears what an arm verb would raise.
    if( app_ ) app_->liveLanesChanged();
}

void SLiveMonitor::dropAuditionHold( const STrack *edited )
{
    auto it = std::find( auditionHolds_.begin(), auditionHolds_.end(), edited );
    if( it != auditionHolds_.end() ) auditionHolds_.erase( it );
}

QStringList SLiveMonitor::auditionHoldNames() const
{
    // Named through the CLOSURE the last refresh acted on, never through the
    // raw pointers: a held track that went away is simply not named.
    QStringList out;
    for( const SLiveClosure::Audition &a : current_.auditions )
        if( std::find( auditionHolds_.begin(), auditionHolds_.end(), a.edited )
            != auditionHolds_.end() )
            out << a.edited->getSName();
    return out;
}

SStdMixer *SLiveMonitor::mixerHolding( const STrack *t ) const
{
    if( !t ) return nullptr;
    if( SStdMixer *m = rootMixer() )
        if( sliveplan::holdsTrack( m, t ) ) return m;
    for( const auto &a : arrangementMixers() )
        if( sliveplan::holdsTrack( a.second, t ) ) return a.second;
    return nullptr;
}

bool SLiveMonitor::hasLiveEvents( const STrack *consumer ) const
{
    if( !consumer || !active() ) return false;
    for( const MidiLive &m : midiLive_ )
        if( m.feed.consumer == consumer && m.source && !m.proc.expired() ) return true;
    return false;
}

bool SLiveMonitor::auditionSend( STrack *consumer, const std::uint8_t *bytes,
                                 std::size_t n )
{
    if( !consumer || !bytes || n == 0 ) return false;
    for( MidiLive &m : midiLive_ ) {
        if( m.feed.consumer != consumer || !m.source || m.proc.expired() ) continue;
        attachAuditionSink_( m );
        if( !m.audition ) return false;
        // THE MAIN THREAD IS THIS RING'S ONE PRODUCER; the source on the pump
        // its one consumer. Stamped now, so it lands at the frame "now" maps to.
        return m.audition->ring.push( bytes, n, audio::MidiOutScheduler::hostNowNs() );
    }
    return false;
}
