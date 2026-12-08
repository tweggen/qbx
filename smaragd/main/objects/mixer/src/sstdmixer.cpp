
#include <iostream>
#include <stdlib.h>
#include <vector>

#include <QDebug>
#include <QHash>
#include <QSet>

#include "tw/core/twlog.h"

#include "tw/mix/twrewire.h"
#include "tw/mix/twmixer.h"

#include "app/model/sproject.h"
#include "app/objects/mixer/sstdmixer.h"
#include "app/objects/track/strack.h"   // upcast of the selected track
#include "app/model/sdetaileditors.h"
#include "app/model/ssolorules.h"       // the one mute/solo audibility rule
#include "app/model/sobjectpath.h"     // the system-lane sentinels (proposal 45 D9)
#include "app/persistence/sprojectloader.h"
#include "app/model/sappcontext.h"
#include "tw/schedule/capture_aspects.h"  // Preview/Playback/... bits

using namespace std;

/**
 * We define a track's duration as the ending point of the last terminated event,
 * otherwise 1.
 */
bool SStdMixer::hasDuration() const
{
    return true;
}

/**
 * We define a track's duration as the ending point of the last terminated event,
 * otherwise 1.
 */
length_t SStdMixer::getDuration() const
{
    if( !lastDurationValid_ ) {
        offset_t first, last=0;
        int nUndefStart, nUndefDuration;
        getChildrenExtent( first, last, nUndefStart, nUndefDuration );
        if( last>0 ) { 
            lastDuration_ = last;
        } else {
            lastDuration_ = 1;
        }
        lastDurationValid_ = true;
    }
    return lastDuration_;    
}

QWidget *SStdMixer::getDetailEditWidget( QWidget *parent )
{
    // Created via the registered factory (app/timeline registers
    // SStdMixerView) — the model constructs no view types (Phase 6).
    return sdetaileditors::create( *this, parent );
}

QWidget *SStdMixer::getInlineEditWidget( QWidget * )
{
    return NULL;
}

SObjectRenderer *SStdMixer::getInlineRenderer()
{
    return NULL;
}

SObject *SStdMixer::activeLane() const
{
    return getSelectedTrack();
}

int SStdMixer::getNTracks() const
{
    return childCount();
}

#if 0
SSMPerTrack *SStdMixer::getPerTrackAt( int idx )
{
    SSMPerTrack *spt = trackList_.at( idx );
    if( !spt ) return NULL;    
    return spt;
}
#endif

SLink *SStdMixer::getTrackAt( int idx )
{
    return childAt( idx );
}

#if 0
int SStdMixer::getTrackIndex( STrack &trk )
{
    QPtrListIterator<SSMPerTrack> it( trackList_ );
    int idx = 0;
    SSMPerTrack *spt;
    while ( (spt=it.current()) != 0 ) { 
        ++it;
        if( spt &&
            ((SObject *)&trk)
            ==(SObject *)&(spt->getTrack().getSObject()) ) return idx;
        ++idx;
    }
    return -1;
}
#endif

#if 0
SSMPerTrack *SStdMixer::findTrack( STrack &trk )
{
    QPtrListIterator<SSMPerTrack> it( trackList_ );
    int idx = 0;
    SSMPerTrack *spt;
    while ( (spt=it.current()) != 0 ) { 
        ++it;
        if( spt
            && ((SObject *)&trk)
            ==((SObject *)&(spt->getTrack().getSObject())) ) return spt;
        ++idx;
    }
    return NULL;
}
#endif

std::shared_ptr<twComponent> SStdMixer::getRootComponent()
{
    // (The "FIXME: Generate a channel reassignment." that stood here since the
    // beginning is discharged by proposal 36 B4: twRewire IS the channel
    // reassignment now — output channel c is input channel map[c], identity by
    // default — and this rewire is the graph ROOT that the render session and
    // the playback readahead pull. Nothing here has to reassign anything; the
    // component below does, on request.)
    return std::static_pointer_cast<twComponent>(cpRewire_);
}

// Proposal 36 B4. ONE bus, N channels: the bus count stays 1 forever and the
// width is a separate number, because a bus and a channel were never the same
// thing and conflating them is what dropped every track's second channel here.
void SStdMixer::setChannels( int n )
{
    if( n < 1 ) n = 1;
    if( n == channels_ ) return;
    channels_ = n;

    for( int bus = 0; bus < nBusses_; ++bus ) {
        if( cpMixers_[bus] ) cpMixers_[bus]->setChannels( (idx_t) n );
    }
    if( cpRewire_ ) cpRewire_->setChannels( (idx_t) n );

    // Pages of the old width read as misses (§4.5); bump so the master
    // re-freezes instead of playing silence until some other edit does it.
    bumpRenderChainEpoch();
}

void SStdMixer::bumpRenderChainEpoch()
{
    // The summed mix is cached at THREE levels since proposal 45 M2: the
    // per-bus twMixer (sums the track outputs), the master lane's chain and
    // gain stage, and the rewire behind them (the engine's synthOutput_).
    // A master lane edit reaches only the last two (QBX-333).
    for( int bus=0; bus<nBusses_ && !masterLaneEditWalk_; ++bus ) {
        if( cpMixers_[bus] )
            cpMixers_[bus]->bumpContentEpoch();
    }
    bumpMasterChainEpoch();
    if( cpRewire_ )
        cpRewire_->bumpContentEpoch();
}

// Range-scoped variant (proposal 18 Phase 5); positions are shared across
// the summing chain.
void SStdMixer::bumpRenderChainEpochRange( offset_t start, offset_t end )
{
    for( int bus=0; bus<nBusses_ && !masterLaneEditWalk_; ++bus ) {
        if( cpMixers_[bus] )
            cpMixers_[bus]->invalidatePagesInRange(start, end);
    }
    bumpMasterChainEpochRange( start, end );
    if( cpRewire_ )
        cpRewire_->invalidatePagesInRange(start, end);
}

// --- D3a: invalidation must travel THROUGH the master chain ------------------
//
// THIS IS THE COMMONEST PATH IN THE APP AND IT IS SILENT WHEN WRONG. Every
// user has an EMPTY master chain and edits clips; after M2 put the master
// lane's twPluginChain and twGainStage between the bus sum and the rewire,
// each carries its own page cache and neither was bumped by anybody on an
// ordinary edit. The rewire re-freezes, fetchInputPage serves the gain
// stage's still-valid stale page, and the edit is INAUDIBLE -- no error, no
// log line, just the old audio.
//
// Measured, not predicted: with the wiring in and this missing,
// mc_golden_stereo's own negative control flipped. Its `set-track-mute` +
// re-render produced a file BYTE-IDENTICAL to the unmuted golden, so the
// assertion that exists to prove the comparison can fail reported "applied
// but expectReject was set". A mute stopped being audible.
//
// It is a DIFFERENT edge from D11's "invalidation FROM the master" and
// neither subsumes the other: this one carries an ordinary track edit PAST
// the master, that one carries a master edit DOWN to the rewire.
// STrack::bumpRenderChainEpoch already bumps its trackmix, chain, gain stage
// and rewire -- exactly the set that needs bumping, and the two inert ones cost
// nothing. Calling it is also what keeps this module free of tw/plugins.
void SStdMixer::bumpMasterChainEpoch()
{
    if( masterLane_ ) masterLane_->bumpRenderChainEpoch();
}

void SStdMixer::bumpMasterChainEpochRange( offset_t start, offset_t end )
{
    if( masterLane_ ) masterLane_->bumpRenderChainEpochRange( start, end );
}

// --- QBX-333: a master lane edit does not reach the bus sum -----------------
//
// D11 delegates a master lane edit here, and the ordinary walk from the mixer
// bumps the WHOLE summing chain, the bus sum included. The bus sum is below
// the master lane (D3) and holds nothing it does, so staling it was never
// needed -- and it is the one component a Closure re-roots the frozen lane
// to. Measured: when SLiveMonitor's plan-flip tick fell between a master
// `insert-plugin` and the `set-plugin-param` after it, the edit landed after
// the re-root's warm-up and before the pull's first block, the handed page
// (epoch 16) was older than the sum (17), and the block was discarded
// (reroot_warm_stale, about 1 % under load; reroot_master_edit_gap makes it
// certain). The walk itself is unchanged: the master chain, the rewire and
// every container of this mixer still go stale.
void SStdMixer::invalidateRenderPathForOwned( SObject *owned )
{
    if( !owned || owned != static_cast<SObject *>( masterLane_ ) ) {
        SObject::invalidateRenderPathForOwned( owned );
        return;
    }
    const bool outer = masterLaneEditWalk_;
    masterLaneEditWalk_ = true;
    invalidateRenderPath();
    masterLaneEditWalk_ = outer;
}

void SStdMixer::invalidateRenderPathRangeForOwned( SObject *owned,
                                                   offset_t start, offset_t end )
{
    if( !owned || owned != static_cast<SObject *>( masterLane_ ) ) {
        SObject::invalidateRenderPathRangeForOwned( owned, start, end );
        return;
    }
    const bool outer = masterLaneEditWalk_;
    masterLaneEditWalk_ = true;
    invalidateRenderPathRange( start, end );
    masterLaneEditWalk_ = outer;
}

int SStdMixer::seekTo( offset_t off )
{
    for( SLink *lk : childLinks() ) {
        lk->getSObject().seekTo( off );
    }
    return 0;
}

namespace {

/// The routing graph's nodes are lane POINTERS, spelled opaquely so the graph
/// type stays pure (app/model/sroutinggraph.h). These two are the only casts.
sroute::Node nodeOf( const SObject *o ) { return static_cast<sroute::Node>( o ); }
SObject *objOf( sroute::Node n )
{
    return const_cast<SObject *>( static_cast<const SObject *>( n ) );
}

/// Containment edges under `lane`, depth-first in child order.
void appendContainment( SObject *lane, QList<sroute::Edge> &out )
{
    for( SLink *lk : lane->childLinks() ) {
        if( !lk ) continue;
        SObject &child = lk->getSObject();
        if( !child.isLane() ) continue;
        out.append( { nodeOf( &child ), nodeOf( lane ), sroute::EdgeKind::Containment } );
        appendContainment( &child, out );
    }
}

}  // namespace

/**
 * Remove all inputs from each of the mixers.
 * Add all track outputs again to each of the bus mixers.
 */
void SStdMixer::reconnectTracksToMixer()
{
    int nTracks = childCount();
    // ONE whole-tree solo scan for the whole pass (see ssolorules.h).
    const bool solo = ssolo::anySoloInForce( this );

    // THE SEND LANES ARE WIRED BY THIS PASS, NOT BESIDE IT (proposal 45 M7,
    // trap T3). This is the whole of AC7.4 and it is the one thing about send
    // lanes that had to be got right rather than merely added.
    //
    // This function sets the input count FROM THE TRACK COUNT and rewires
    // EVERY input, and it runs on every audibility, solo, mute and arm change.
    // So a send lane wired into a spare input from anywhere else -- at
    // creation, at load, from a verb -- is silently CLOBBERED by the next
    // solo toggle, and the symptom is a send that worked until the user
    // pressed a button somewhere else entirely. Reserving the inputs AFTER the
    // tracks and filling them in the same loop is what makes the wiring
    // idempotent under repetition, which is what "survives a rewire" means.
    const QList<STrack *> sends = sendLanes_;

    // A SOLOED SEND IS HEARD WET (QBX-398, `solo-send-is-wet-only`). A send
    // that is on the wet path only because it FEEDS a soloed send carries
    // material meant for that send, not for the master: its own plug goes
    // dark -- unless an AUDIBLE source keeps it (`track-solo-keeps-its-sends`:
    // a soloed track's sends stay heard, as they always were). Every other
    // send stays wired whatever the solo state, exactly as before; what it
    // carries is decided by its feeds (rewireSendBuses).
    QSet<const SObject *> darkSends;
    if( solo ) {
        const QSet<const SObject *> wet = ssolo::wetSendsOf( this );
        if( !wet.isEmpty() ) {
            const sroute::Graph accepted = acceptedRoutingGraph_( nullptr );
            for( STrack *send : sends ) {
                if( !send || send->isSolo() || !wet.contains( send ) ) continue;
                bool kept = false;
                for( const sroute::Edge &e : accepted.edges() ) {
                    if( e.kind != sroute::EdgeKind::Send ) continue;
                    if( e.to != nodeOf( send ) ) continue;
                    STrack *src = dynamic_cast<STrack *>( objOf( e.from ) );
                    if( src && !src->isLiveOwnedLane()
                        && ssolo::isLaneAudible( this, src, solo ) ) {
                        kept = true;
                        break;
                    }
                }
                if( !kept ) darkSends.insert( send );
            }
        }
    }

    QString q258Nulled, q258Wired;   // [Q258-DIAG]

    // For all busses.
    for( int bus=0; bus<nBusses_; bus++ ) {
        std::shared_ptr<twMixer> mix = cpMixers_[bus];
        if( !mix ) continue;
        // Ensure the given number of inputs: the tracks, then the send lanes.
        mix->setNInputs( nTracks + sends.size() );
        for( int channel=0; channel<nTracks; channel++ ) {
            SLink *lk = childAt( channel );
            // The shared audibility rule (ssolo::isLaneAudible): a folder that
            // CONTAINS a soloed lane has to stay wired, or the nested solo would
            // be silenced by its own parent. Inaudible tracks get a NULL input so
            // their DSP is not pulled at all (processing AND output disabled).
            //
            // THE LIVE-OWNED PREDICATE (proposal 21 L1b, design D3) is a
            // SECOND, SEPARATE term, deliberately not folded into
            // ssolo::isLaneAudible: a live-owned track is excluded from the
            // FROZEN SUM (the pump renders it and the RT adds the ring), but
            // it is still audible in every other sense - its events still
            // reach a folder instrument's feed and its meters still light.
            // Folding the two would darken both. A top-level closure member
            // is always the TOPMOST one by construction, which is why the
            // mixer's rule is simply "in the closure => null the plug".
            bool audible = false;
            bool liveOwned = false;
            if( lk ) {
                SObject &so = lk->getSObject();
                audible = ssolo::isLaneAudible( this, &so, solo );
                if( STrack *t = dynamic_cast<STrack *>( &so ) )
                    liveOwned = t->isLiveOwnedLane();
            }
            // [Q258-DIAG] bus 0 only: the other busses repeat this decision.
            if( bus == 0 && lk ) {
                const QString nm = lk->getSObject().getSName();
                if( !audible || liveOwned )
                    q258Nulled += nm + ( liveOwned ? "(live) " : " " );
                else
                    q258Wired += nm + " ";
            }
            if( !lk || !audible || liveOwned ) {
                mix->setInput( channel, NULL );
                mix->setInputLevel( channel, 0 );
            } else {
                std::shared_ptr<twComponent> root = lk->getRootComponent();
                mix->setInput( channel, root->linkOutput( bus ) );
                // Unity (0 dB): the track applies its own gain intrinsically
                // (see twTrackMix::calcOutputTo), so the mixer just sums.
                mix->setInputLevel( channel, 0.0 );
            }
        }

        // ...and the send lanes, into the inputs reserved above.
        for( int k = 0; k < sends.size(); ++k ) {
            const int channel = nTracks + k;
            STrack *send = sends[k];
            if( !send || darkSends.contains( send ) ) {
                mix->setInput( channel, NULL );
                mix->setInputLevel( channel, 0 );
                continue;
            }
            std::shared_ptr<twComponent> root = send->getRootComponent();
            mix->setInput( channel, root ? root->linkOutput( bus ) : NULL );
            // UNITY, and this is load-bearing rather than a copy of the line
            // above. twlive::checkMasterShape walks getNInputs() and refuses
            // the LINEAR master split the moment ANY input level is not 0 dB
            // (D4a rule 2), so a send wired at anything else would not merely
            // be mis-levelled -- it would silently drop live monitoring into
            // the Closure path for every armed track in the project, which is
            // the "monitoring dies for a new reason" D10 warns about. The
            // send's own level is its twGainStage, exactly as a track's is.
            mix->setInputLevel( channel, 0.0 );
            // MUTE IS NOT APPLIED HERE, unlike a track's. A track's mute is
            // STRUCTURAL -- this pass nulls its plug -- but M5/AC5.4 wired a
            // SYSTEM lane's mute to its twGainStage instead, because a system
            // lane has no summing parent to do it. Nulling the plug too would
            // be the same silence twice and would make the ramp unreachable.
            // SOLO is applied only through `darkSends` above (QBX-398): a send
            // stays wired under any solo unless it merely feeds a soloed send.
        }
    }

    // [Q258-DIAG] Temporary. What the ROOT MIXER decided about its own
    // top-level lanes -- the half of the silencing that applyChildTrackAudibility
    // never sees. A lane under nulled= is not pulled at all; one under wired=
    // is summed. Remove with `git checkout --` (see the PR).
    if( !q258Nulled.isEmpty() || !q258Wired.isEmpty() )
        TW_LOGW( "model", "[Q258] mixer=%p root='%s' nTracks=%d scope=%s "
                          "anySolo=%d nulled=[%s] wired=[%s]",
                 (void*) this,
                 getSName().toUtf8().constData(),
                 nTracks,
                 ssolo::scopeOf( this ) == SProject::SoloScope::Global
                     ? "global" : "arrangement",
                 (int) solo,
                 q258Nulled.trimmed().toUtf8().constData(),
                 q258Wired.trimmed().toUtf8().constData() );

    // ...and the send BUSES, in the same pass and from nowhere else (47 D4).
    rewireSendBuses();
    // ...and the RETURN TRACKS (proposal 55 D3), likewise.
    rewireReturns();
    // ...and the sidechain KEYS (proposal 55 D5, M4), after the returns, since
    // a key may read a return whose tap this pass has just (re-)built.
    rewireKeys();
}

void SStdMixer::rewireReturns()
{
    const QList<STrack *> tracks = allTracks_();
    bool anyReturn = false;
    for( STrack *t : tracks )
        if( t && t->isReturnTrack() && !t->isSystemLane() ) { anyReturn = true; break; }
    // T8: no return now and none last pass -- nothing to wire, clear or mask.
    if( !anyReturn && !auxRoutedLastPass_ ) return;
    // NOT WHILE LOADING, except from the post-load pass. Tracks are inserted
    // (and this pass runs) before the deferred resolvers have given a return
    // its source or a source its chain, so a pass now would announce a return
    // SILENT that is not. routeReturnsAfterLoad() routes them all once.
    if( SProject *p = getProjectSafe() )
        if( p->isLoading() && !routingAfterLoad_ ) return;

    // The tree, for "is the source in THIS arrangement": a source removed
    // (alive on the undo stack) or living under another root fails closed.
    QSet<const STrack *> inTree;
    for( STrack *t : tracks ) if( t ) inTree.insert( t );

    // THE CYCLE BREAK over the union of edge kinds (D7), the same accepted
    // graph rewireSendBuses() wires and invalidateRoutingDependents() walks.
    QList<sroute::Edge> dropped;
    const sroute::Graph accepted = acceptedRoutingGraph_( &dropped );
    QSet<QPair<sroute::Node, sroute::Node> > droppedAux;
    for( const sroute::Edge &e : dropped ) {
        if( e.kind != sroute::EdgeKind::Aux ) continue;
        droppedAux.insert( qMakePair( e.from, e.to ) );
        const SObject *src = objOf( e.from );
        const SObject *ret = objOf( e.to );
        TW_LOGW( "model",
                 "[ROUTE] cycle: the aux edge from '%s' into the return '%s' is "
                 "DROPPED -- '%s' already reaches '%s'. The routing graph must "
                 "be acyclic; the return verbs refuse one, a project file can "
                 "still carry one.",
                 src->getSName().toUtf8().constData(),
                 ret->getSName().toUtf8().constData(),
                 ret->getSName().toUtf8().constData(),
                 src->getSName().toUtf8().constData() );
    }
    (void) accepted;

    // One return per (source, slot, bus) -- proposal 55 D9 / Q4. The FIRST in
    // tree order wins; a later one is silent and says which one reads it.
    struct BusKey { const STrack *src; quint64 slot; int bus; };
    QList<QPair<BusKey, STrack *> > claimed;

    QHash<STrack *, QHash<quint64, std::uint32_t> > masks;
    QSet<STrack *> referenced;
    QList<QPointer<STrack> > stillLive;

    for( STrack *ret : tracks ) {
        if( !ret ) continue;
        if( !ret->isReturnTrack() || ret->isSystemLane() ) {
            // A track whose aux source was cleared: back to its own clip mix.
            // Its route MOVED, exactly as a re-pointed return's below, and
            // needs the same invalidateRenderPath(): the re-wire re-stamps
            // the track's own chain, but not what it feeds over a routing
            // edge -- a slot KEYED from it kept ducking from its cached pages
            // after the unroute (QBX-273, measured: 0.25 x dry on the render
            // after clear-return-source). The walk follows the key edge.
            if( ret->hasReturnTap() ) {
                ret->unwireReturnTrack();
                ret->invalidateRenderPath();
            }
            continue;
        }
        STrack *src = ret->auxSourceTrack();
        QString why;
        if( !src ) {
            why = QStringLiteral( "its source track is gone" );
        } else if( src->systemRole() == SSystemRole::Master ) {
            why = QStringLiteral( "its source is the MASTER lane, whose output is the "
                                  "sum that already contains this return" );
        } else if( !inTree.contains( src ) ) {
            why = QStringLiteral( "its source '%1' is not in this arrangement" )
                      .arg( src->getSName() );
        } else if( droppedAux.contains( qMakePair(
                       nodeOf( static_cast<SObject *>( src ) ),
                       nodeOf( static_cast<SObject *>( ret ) ) ) ) ) {
            why = QStringLiteral( "its aux edge from '%1' closes a routing cycle" )
                      .arg( src->getSName() );
        } else {
            for( const auto &c : claimed ) {
                if( c.first.src == src && c.first.slot == ret->auxSourceSlotId()
                    && c.first.bus == ret->auxSourceBus() ) {
                    why = QStringLiteral( "'%1' already reads that bus -- one return "
                                          "per bus (proposal 55 D9)" )
                              .arg( c.second->getSName() );
                    break;
                }
            }
        }
        if( src ) referenced.insert( src );

        bool moved = false;
        const bool routed = ret->wireAsReturnTrack( why.isEmpty() ? src : nullptr, why,
                                                    &moved );
        // A changed route re-stamped the return up to its rewire only; the
        // master chain and rewire behind it still hold the old route's pages
        // (47 M2: invalidateRenderPath is what makes a routing edit audible).
        if( moved ) ret->invalidateRenderPath();
        if( !routed ) continue;
        claimed.append( { { src, ret->auxSourceSlotId(), ret->auxSourceBus() }, ret } );
        masks[src][ret->auxSourceSlotId()] |= ( 1u << (unsigned) ret->auxSourceBus() );

        // Q1 (a), DECIDED AT THE PROPOSAL'S DEFAULT: an armed source's slot is
        // live-owned and answers every frozen render with silence
        // (twpluginslotproc.cc), so its returns go quiet for the arm -- 47 D9's
        // "a live lane does not feed a send", accepted and ANNOUNCED once per
        // arm rather than silently.
        if( src->isLiveOwnedLane() ) {
            bool told = false;
            for( const QPointer<STrack> &p : liveAnnounced_ ) if( p == ret ) told = true;
            if( !told )
                TW_LOGW( "model", "[RETURN] '%s' is silent while its source '%s' is "
                         "armed: a live-owned slot renders only for the live pump "
                         "(proposal 55 Q1 (a), as 47 D9)",
                         ret->getSName().toUtf8().constData(),
                         src->getSName().toUtf8().constData() );
            stillLive.append( ret );
        }
    }
    liveAnnounced_ = stillLive;

    // THE ROUTED MASKS (D7): every slot of every track learns what the returns
    // add up to, and a slot no return names any more is cleared. A changed
    // mask re-prepares the plugin and stales its insert; the path above the
    // insert is the track's, and is staled here.
    for( STrack *t : tracks ) {
        if( !t ) continue;
        t->setAuxReferenced( referenced.contains( t ) );
        if( t->applyRoutedAuxMasks( masks.value( t ) ) ) t->invalidateRenderPath();
    }

    auxRoutedLastPass_ = anyReturn;
}

void SStdMixer::rewireKeys()
{
    const QList<STrack *> tracks = allTracks_();
    bool anyKey = false;
    for( STrack *t : tracks )
        if( t && t->anyPluginSlotKeyed() ) { anyKey = true; break; }
    // T8: no key now and none last pass -- nothing to wire or unwire.
    if( !anyKey && !keyRoutedLastPass_ ) return;
    // NOT WHILE LOADING, for rewireReturns()'s reason: the deferred resolvers
    // have not yet given a slot its key source. routeReturnsAfterLoad() wires
    // every loaded key once.
    if( SProject *p = getProjectSafe() )
        if( p->isLoading() && !routingAfterLoad_ ) return;

    QSet<const STrack *> inTree;
    for( STrack *t : tracks ) if( t ) inTree.insert( t );

    // THE CYCLE BREAK over the union of edge kinds (D7), the graph the other
    // two halves break cycles with; key edges come last in it, so a cycle
    // that mixes kinds loses its KEY edge.
    QList<sroute::Edge> dropped;
    (void) acceptedRoutingGraph_( &dropped );
    QSet<QPair<sroute::Node, sroute::Node> > droppedKey;
    for( const sroute::Edge &e : dropped ) {
        if( e.kind != sroute::EdgeKind::Key ) continue;
        droppedKey.insert( qMakePair( e.from, e.to ) );
        const SObject *src = objOf( e.from );
        const SObject *dst = objOf( e.to );
        TW_LOGW( "model",
                 "[ROUTE] cycle: the key edge from '%s' into '%s' is DROPPED -- "
                 "'%s' already reaches '%s'. The routing graph must be acyclic; "
                 "set-plugin-sidechain refuses one, a project file can still "
                 "carry one.",
                 src->getSName().toUtf8().constData(),
                 dst->getSName().toUtf8().constData(),
                 dst->getSName().toUtf8().constData(),
                 src->getSName().toUtf8().constData() );
    }

    QList<QPointer<STrack> > stillLive;
    for( STrack *t : tracks ) {
        if( !t ) continue;
        const int n = t->pluginSlotCount();
        bool trackMoved = false;
        for( int i = 0; i < n; ++i ) {
            QString why;
            STrack *src = nullptr;
            if( t->pluginSlotHasSidechain( i ) ) {
                SObject *srcObj = t->pluginSlotSidechainSource( i );
                src = dynamic_cast<STrack *>( srcObj );
                if( !srcObj ) {
                    why = QStringLiteral( "its key source is gone" );
                } else if( !src ) {
                    why = QStringLiteral( "its key source '%1' is not a lane with a "
                                          "chain" ).arg( srcObj->getSName() );
                } else if( src->systemRole() == SSystemRole::Master ) {
                    why = QStringLiteral( "its key source is the MASTER lane, whose "
                                          "output is the sum that already contains "
                                          "this track" );
                } else if( src->systemRole() == SSystemRole::Conductor ) {
                    why = QStringLiteral( "its key source is the conductor lane, "
                                          "which carries no audio" );
                } else if( !inTree.contains( src ) ) {
                    why = QStringLiteral( "its key source '%1' is not in this "
                                          "arrangement" ).arg( src->getSName() );
                } else if( droppedKey.contains( qMakePair(
                               nodeOf( static_cast<SObject *>( src ) ),
                               nodeOf( static_cast<SObject *>( t ) ) ) ) ) {
                    why = QStringLiteral( "its key edge from '%1' closes a routing "
                                          "cycle" ).arg( src->getSName() );
                }
            }
            bool moved = false;
            const bool wired = t->wireSlotKey( i, why.isEmpty() ? src : nullptr, why,
                                               &moved );
            if( moved ) trackMoved = true;

            // Q1 (a) FOR KEYS, at the proposal's default: a live-owned slot
            // renders only for the live pump, so an ARMED keyed track has no
            // key path in the pump, and an ARMED key lane's own instrument
            // answers every frozen render with silence. Accepted, as 47 D9
            // accepted it for sends, and ANNOUNCED once per arm.
            if( wired && ( t->isLiveOwnedLane() || src->isLiveOwnedLane() ) ) {
                bool told = false;
                for( const QPointer<STrack> &p : liveKeyAnnounced_ ) if( p == t ) told = true;
                if( !told )
                    TW_LOGW( "model", "[SIDECHAIN] '%s' slot %d: the key from '%s' is not "
                             "heard while %s is armed: a live-owned slot renders only "
                             "for the live pump (proposal 55 Q1 (a), as 47 D9)",
                             t->getSName().toUtf8().constData(), i,
                             src->getSName().toUtf8().constData(),
                             t->isLiveOwnedLane() ? "the keyed track" : "the key lane" );
                if( !stillLive.contains( t ) ) stillLive.append( t );
            }
        }
        // A changed key re-stamped the keyed insert only; every page above it
        // (the chain, the fader, the rewire, the containers, the master) still
        // holds the old key's audio (47 M2, paid for the key edge).
        if( trackMoved ) t->invalidateRenderPath();
    }
    liveKeyAnnounced_ = stillLive;
    keyRoutedLastPass_ = anyKey;
}

void SStdMixer::routingChanged()
{
    reconnectTracksToMixer();
    // The full walk, as sendRoutingChanged(): the rewire above re-stamped
    // every plug it touched, and this carries the change past the master.
    invalidateRenderPath();
}

void SStdMixer::routeReturnsAfterLoad()
{
    for( STrack *t : allTracks_() ) {
        if( t && ( t->isReturnTrack() || t->anyPluginSlotKeyed() ) ) {
            routingAfterLoad_ = true;
            routingChanged();
            routingAfterLoad_ = false;
            return;
        }
    }
}

/**
 * Proposal 47 M1. Fill every send lane's bus from the taps that address it.
 *
 * Index-parallel to sendLanes_ throughout: bus k belongs to lane k, which is
 * the lane the sentinel `-2 - k` addresses.
 */
int SStdMixer::sendBusInputCount( int k ) const
{
    if( k < 0 || k >= sendBuses_.size() || !sendBuses_[k] ) return -1;
    return (int) sendBuses_[k]->getNInputs();
}

bool SStdMixer::sendBusInputWired( int k, int i ) const
{
    if( k < 0 || k >= sendBuses_.size() || !sendBuses_[k] ) return false;
    if( i < 0 || i >= (int) sendBuses_[k]->getNInputs() ) return false;
    return sendBuses_[k]->getInputPlug( (idx_t) i ) != nullptr;
}

double SStdMixer::sendBusInputLevelDb( int k, int i ) const
{
    if( k < 0 || k >= sendBuses_.size() || !sendBuses_[k] ) return 0.0;
    if( i < 0 || i >= (int) sendBuses_[k]->getNInputs() ) return 0.0;
    return sendBuses_[k]->inputLevel( (idx_t) i );
}


QList<sroute::Edge> SStdMixer::routingCandidates_( bool enabledOnly ) const
{
    QList<sroute::Edge> out;

    // 1. CONTAINMENT. Never dropped -- the lane tree is a tree -- but it is in
    //    the graph because proposal 55 D7's cycle shapes need it: keying a
    //    track from its own folder, or placing a return inside its own source,
    //    is a cycle with no routing edge in it. With sends alone it can close
    //    nothing (a send edge only ever enters a send lane, and a send lane is
    //    in no folder), which is why adding it changes no send behaviour.
    for( SLink *lk : childLinks() ) {
        if( !lk ) continue;
        SObject &top = lk->getSObject();
        if( top.isLane() ) appendContainment( &top, out );
    }

    // 2. SEND, in the order proposal 47 M3's deterministic break has always
    //    used: lane by lane in index order (= file order), and for each lane
    //    its sources in source order. The MASTER is deliberately absent -- its
    //    output is the sum that already contains every send lane, which is why
    //    add-send refuses it by role.
    QList<SObject *> sources;
    for( SLink *lk : childLinks() )
        if( lk ) sources.append( &lk->getSObject() );
    for( STrack *lane : sendLanes_ )
        if( lane ) sources.append( static_cast<SObject *>( lane ) );

    for( STrack *lane : sendLanes_ ) {
        if( !lane ) continue;
        for( SObject *src : sources ) {
            if( src == static_cast<SObject *>( lane ) ) continue;  // no self
            const SSendTap *t = src->sendTap( lane->getSName() );
            if( !t ) continue;
            if( enabledOnly && !t->enabled ) continue;
            out.append( { nodeOf( src ), nodeOf( lane ), sroute::EdgeKind::Send } );
        }
    }

    // 3. AUX (proposal 55 M2): source track -> return track, for every return
    //    in the tree in depth-first child order (= file order), after every
    //    send edge, so a cycle that mixes kinds drops the AUX edge and keeps
    //    the sends 47 M3 has always kept. The return's position is free (a
    //    return may sit in any folder), so the walk is the whole tree, not the
    //    top level the send sources are collected from. A return with no
    //    resolved source has no edge.
    const QList<STrack *> tracks = allTracks_();
    for( STrack *t : tracks ) {
        if( !t || !t->isReturnTrack() || t->isSystemLane() ) continue;
        STrack *src = t->auxSourceTrack();
        if( !src ) continue;
        out.append( { nodeOf( static_cast<SObject *>( src ) ),
                      nodeOf( static_cast<SObject *>( t ) ), sroute::EdgeKind::Aux } );
    }

    // 4. KEY (proposal 55 M4): key lane -> the track whose slot it keys, for
    //    every keyed slot in allTracks_() order (the tree depth-first in child
    //    order = file order, then the send lanes, then the master lane), slots
    //    in chain order, AFTER every aux edge -- so a cycle that mixes kinds
    //    drops the KEY edge and keeps the sends and returns that were there
    //    first. A key with no resolved source has no edge; neither has one
    //    from the master or the conductor, which the pass refuses by role
    //    (the master's sum is not in this graph, so no walk could see the
    //    cycle it closes).
    for( STrack *t : tracks ) {
        if( !t ) continue;
        const int n = t->pluginSlotCount();
        for( int i = 0; i < n; ++i ) {
            if( !t->pluginSlotHasSidechain( i ) ) continue;
            STrack *src = dynamic_cast<STrack *>( t->pluginSlotSidechainSource( i ) );
            if( !src ) continue;
            if( src->systemRole() == SSystemRole::Master
                || src->systemRole() == SSystemRole::Conductor ) continue;
            out.append( { nodeOf( static_cast<SObject *>( src ) ),
                          nodeOf( static_cast<SObject *>( t ) ), sroute::EdgeKind::Key } );
        }
    }
    return out;
}

QList<STrack *> SStdMixer::allTracks_() const
{
    QList<STrack *> out;
    // Depth-first, a folder before its children, in child order.
    QList<SObject *> stack;
    for( int i = childLinks().size() - 1; i >= 0; --i )
        if( SLink *lk = childLinks().at( i ) ) stack.append( &lk->getSObject() );
    while( !stack.isEmpty() ) {
        SObject *o = stack.takeLast();
        STrack *t = dynamic_cast<STrack *>( o );
        if( !t ) continue;
        out.append( t );
        const SChildLinks kids = t->childLinks();
        for( int i = kids.size() - 1; i >= 0; --i )
            if( kids.at( i ) && kids.at( i )->getSObject().isLane() )
                stack.append( &kids.at( i )->getSObject() );
    }
    for( STrack *lane : sendLanes_ ) if( lane ) out.append( lane );
    if( masterLane_ ) out.append( masterLane_ );
    return out;
}

sroute::Graph SStdMixer::routingGraph() const
{
    sroute::Graph g;
    for( const sroute::Edge &e : routingCandidates_( false ) ) g.add( e );
    return g;
}

sroute::Graph SStdMixer::acceptedRoutingGraph_( QList<sroute::Edge> *dropped ) const
{
    sroute::Graph g;
    const QList<sroute::Edge> d = sroute::acceptInOrder( g, routingCandidates_( true ) );
    if( dropped ) *dropped = d;
    return g;
}

void SStdMixer::invalidateRoutingDependents(
    const QList<QPair<SObject *, QList<SDirtyRange> > > &bumped, bool whole )
{
    // T8: with no send lane and no return there is no routing edge, nothing
    // to build and nothing to bump -- the commonest project pays two tests.
    if( bumped.isEmpty() ) return;
    if( sendLanes_.isEmpty() && !auxRoutedLastPass_ && !keyRoutedLastPass_ ) return;

    // THE WIRED GRAPH, not the model's: what is followed is what the pass
    // actually connected, so a dropped cycle edge is not followed either. It
    // is acyclic by construction; the bookkeeping below guards the walk anyway.
    const sroute::Graph g = acceptedRoutingGraph_( nullptr );

    // What has been handed to each dependent so far. A dependent reached from
    // two bumped lanes gets the UNION of their ranges, and only a range it has
    // not had yet is passed on -- which is also what terminates the walk.
    QSet<SObject *>                         wholeDone;
    QHash<SObject *, QList<SDirtyRange> >   rangesDone;

    QList<QPair<SObject *, QList<SDirtyRange> > > work = bumped;
    while( !work.isEmpty() ) {
        const QPair<SObject *, QList<SDirtyRange> > cur = work.takeFirst();
        if( !cur.first ) continue;
        for( const sroute::Edge &e : g.edgesFrom( nodeOf( cur.first ) ) ) {
            // Containment is the walk's own job and has already been done.
            if( e.kind == sroute::EdgeKind::Containment ) continue;
            SObject *dep = objOf( e.to );

            QList<SDirtyRange> fresh;
            if( whole ) {
                if( wholeDone.contains( dep ) ) continue;
                wholeDone.insert( dep );
            } else {
                QList<SDirtyRange> &done = rangesDone[dep];
                for( const SDirtyRange &r : cur.second ) {
                    if( r.end <= r.start ) continue;
                    bool seen = false;
                    for( const SDirtyRange &d : done )
                        if( d.start == r.start && d.end == r.end ) { seen = true; break; }
                    if( seen ) continue;
                    done.append( r );
                    fresh.append( r );
                }
                if( fresh.isEmpty() ) continue;
            }

            // A RETURN TRACK (proposal 55 D7, M2), reached over an AUX edge:
            // a lane in THIS root's tree, so the containment walk from here
            // reaches it -- bumping its tap, chain, gain stage and rewire AND
            // every container above it, which carry its audio too and which
            // the walk that found the edit need not have touched (a return may
            // sit in another folder than its source). Everything that walk
            // bumped is passed on, so a send FROM the return, or from a folder
            // holding it, is followed as well. Positions are shared, so the
            // range carries over unmapped (the send lane's argument below).
            // A KEYED TRACK (proposal 55 M4), reached over a KEY edge. Its
            // keyed insert sits inside its chain, and the chain's
            // invalidation forwards to its inserts, so the walks that cover
            // a return cover it too: a user track (or a folder, or a return)
            // by the containment walk from here, which also bumps every
            // container above it; a send lane by the send-lane branch below
            // (its bus is bumped too, harmlessly). The MASTER LANE needs
            // nothing: this mixer is the root of the walk that found the
            // edit, and its own bump covers the master lane's chain.
            if( e.kind == sroute::EdgeKind::Key && dep == static_cast<SObject *>( masterLane_ ) ) {
                if( whole ) bumpMasterChainEpoch();
                else for( const SDirtyRange &r : fresh ) bumpMasterChainEpochRange( r.start, r.end );
                continue;
            }
            const bool keyOnSendLane = e.kind == sroute::EdgeKind::Key
                && sendLanes_.contains( static_cast<STrack *>( dep ) );
            if( e.kind == sroute::EdgeKind::Aux
                || ( e.kind == sroute::EdgeKind::Key && !keyOnSendLane ) ) {
                if( whole ) {
                    QList<SObject *> sub;
                    invalidateRenderChainsContaining( dep, &sub );
                    for( SObject *o : sub ) work.append( { o, QList<SDirtyRange>() } );
                } else {
                    for( const SDirtyRange &r : fresh ) {
                        QList<SDirtyRange> rs;
                        QList<QPair<SObject *, QList<SDirtyRange> > > sub;
                        invalidateRenderChainsContainingRange( dep, r.start, r.end,
                                                               rs, &sub );
                        work.append( sub );
                    }
                }
                continue;
            }

            // A SEND LANE: its bus is ours, its chain, gain stage and rewire
            // are its own. Both go stale over the same range -- a send lane
            // sits in the mixer at the same positions as its sources, so no
            // mapping is needed (the D11 delegation's argument). The master
            // sum it feeds was bumped by the containment walk that found the
            // edit, since this mixer is that walk's root.
            const int k = sendLanes_.indexOf( static_cast<STrack *>( dep ) );
            if( k >= 0 ) {
                STrack *lane = sendLanes_[k];
                std::shared_ptr<twMixer> bus =
                    k < sendBuses_.size() ? sendBuses_[k] : nullptr;
                if( whole ) {
                    if( bus ) bus->bumpContentEpoch();
                    lane->bumpRenderChainEpoch();
                } else {
                    for( const SDirtyRange &r : fresh ) {
                        if( bus ) bus->invalidatePagesInRange( r.start, r.end );
                        lane->bumpRenderChainEpochRange( r.start, r.end );
                    }
                }
            }
            // ...and on, transitively: a send lane may feed a send lane.
            work.append( { dep, whole ? QList<SDirtyRange>() : fresh } );
        }
    }
}

void SStdMixer::rewireSendBuses()
{
    // Keep the bus list the same length as the lane list. A lane removed from
    // the END takes its bus with it (remove-send-lane is restricted to the
    // last, 45/M7), and a lane adopted from a file gets one here rather than
    // in adoptSendLane -- D4 again: one place wires, so one place allocates.
    while( sendBuses_.size() > sendLanes_.size() ) sendBuses_.removeLast();
    while( sendBuses_.size() < sendLanes_.size() ) {
        // ONE input, not zero: twMixer refuses zero by contract (see the loop
        // below). It is left unwired until a tap addresses this lane.
        auto bus = std::make_shared<twMixer>(
            *( SAppContext::get().get303aEnvironment() ), 1 );
        bus->init();
        sendBuses_.append( bus );
    }
    if( sendLanes_.isEmpty() ) return;   // T8: nothing wired, nothing changes

    // ONE whole-tree solo scan for the whole pass, exactly as the master half
    // above takes one (ssolorules.h). ASKED, never re-spelled (47 D5): two
    // local copies of the direct-children-only rule are how the meter and the
    // ear came to disagree about a nested lane (timeline/CONTRACT inv. 10).
    const bool solo = ssolo::anySoloInForce( this );
    // The sends on a WET PATH (QBX-398): soloed, or feeding one. A source
    // feeds such a send whether or not its own output is audible.
    const QSet<const SObject *> wet =
        solo ? ssolo::wetSendsOf( this ) : QSet<const SObject *>();

    // THE CYCLE BREAK, AND IT LIVES HERE RATHER THAN ONLY IN THE VERB
    // (proposal 47 M3). `add-send` refuses a cycle, but the LOADER does not go
    // through it: `<sends>` is read by SObject::readSends(), so a hand-edited
    // or foreign .qxp can carry Alpha -> Beta -> Alpha and the verb never sees
    // it.
    //
    // An edge is accepted only when it does not close a cycle among the edges
    // ALREADY accepted, in the fixed order routingCandidates_ produces (lanes
    // in index order = file order). That is deterministic and it drops
    // exactly one edge of a cycle rather than both, which asking the full tap
    // graph instead would do. Since proposal 55 M0 the walk is the shared
    // sroute::Graph the verbs ask too, over containment + send (D7).
    QList<sroute::Edge> dropped;
    const sroute::Graph accepted = acceptedRoutingGraph_( &dropped );
    for( const sroute::Edge &e : dropped ) {
        if( e.kind != sroute::EdgeKind::Send ) continue;
        const SObject *src  = objOf( e.from );
        const SObject *lane = objOf( e.to );
        TW_LOGW( "model",
                 "[SEND] cycle: the tap from '%s' into '%s' is DROPPED "
                 "-- '%s' already feeds '%s'. A send graph must be "
                 "acyclic; add-send refuses one, a project file can "
                 "still carry one.",
                 src->getSName().toUtf8().constData(),
                 lane->getSName().toUtf8().constData(),
                 lane->getSName().toUtf8().constData(),
                 src->getSName().toUtf8().constData() );
    }

    for( int k = 0; k < sendLanes_.size(); ++k ) {
        STrack *lane = sendLanes_[k];
        std::shared_ptr<twMixer> bus = sendBuses_[k];
        if( !lane || !bus ) continue;

        bus->setChannels( (idx_t) channels_ );

        // The ACCEPTED taps addressing THIS lane, in source order (the order
        // the candidates were accepted in), so an input index is stable for a
        // given project rather than depending on the order edits arrived in.
        struct Feed { SObject *src; SSendTap tap; };
        QList<Feed> feeds;
        for( const sroute::Edge &e : accepted.edges() ) {
            if( e.kind != sroute::EdgeKind::Send ) continue;
            if( e.to != nodeOf( lane ) ) continue;
            SObject *src = objOf( e.from );
            const SSendTap *t = src->sendTap( lane->getSName() );
            if( !t ) continue;
            feeds.append( { src, *t } );
        }

        // TWMIXER REFUSES ZERO INPUTS BY CONTRACT (`if( n<=0 ) return -2`), so
        // "no taps" is ONE UNWIRED input and never a request for none.
        // MEASURED with `setNInputs( 0 )`: the refusal went unhandled, the bus
        // kept the plug it already had, and removing the last tap left the send
        // sounding at the pre-removal level forever -- a render read 0.34671
        // where 0.115478 was due. The refusal is right (a mixer with no inputs
        // has no output to define); expressing the empty case is this caller's
        // job.
        const int nIn = feeds.isEmpty() ? 1 : feeds.size();
        bus->setNInputs( (idx_t) nIn );
        for( int i = 0; i < nIn; ++i ) {
            if( i >= feeds.size() ) {   // the unwired tail, and the empty case
                bus->setInput( (idx_t) i, NULL );
                bus->setInputLevel( (idx_t) i, 0 );
                continue;
            }
            STrack *srcTrack = dynamic_cast<STrack *>( feeds[i].src );
            bool contributes = srcTrack != nullptr;

            // The SAME audibility rule the master sum applies (D5). A muted or
            // solo-darkened source feeds nothing, and mute kills a PRE-fader
            // send too -- not derivable from the tap point, and therefore a
            // decision: every reference DAW silences sends on mute.
            if( contributes )
                contributes = ssolo::isLaneAudible( this, feeds[i].src, solo )
                // A SOLOED SEND IS HEARD WET (QBX-398): its sources -- and the
                // sources of every send feeding it -- keep feeding it while
                // their own outputs go dark under the solo. MUTE still blocks
                // the feed (D5), so it is asked here, where isLaneAudible's
                // own mute term is bypassed.
                    || ( wet.contains( lane ) && !feeds[i].src->isMuted() );

            // D9, DECIDED: A LIVE LANE DOES NOT FEED A SEND. A live-owned
            // track is excluded from the frozen sum and rendered by the pump
            // straight into the ring, so the gain-stage pages this tap would
            // read are not being produced at all. A SECOND term beside
            // isLaneAudible and never folded into it, exactly as the master
            // half keeps them apart (21 L1b): a live-owned track is still
            // audible in every other sense.
            if( contributes && srcTrack->isLiveOwnedLane() ) contributes = false;

            if( !contributes ) {
                bus->setInput( (idx_t) i, NULL );
                bus->setInputLevel( (idx_t) i, 0 );
                continue;
            }

            // ASKED OF THE TRACK, not resolved here: `app/objects/mixer` may
            // not name twPluginChain, which is the same division
            // wireAsMasterLane draws -- the mixer passes endpoints and owns the
            // wiring, the track decides what its own internals are. D3: PRE is
            // post-FX (the chain's output), POST is post-fader (the gain
            // stage's).
            std::shared_ptr<twComponent> tap =
                srcTrack->sendTapComponent( feeds[i].tap.preFader );
            bus->setInput( (idx_t) i, tap ? tap->linkOutput( 0 ) : NULL );
            // D7: the send LEVEL is the bus's own per-input level. No new DSP,
            // no new ramp, nothing new on the render path -- and unlike the
            // MASTER sum's inputs it may be non-unity freely, because
            // checkMasterShape inspects the master mixer and never this one.
            bus->setInputLevel( (idx_t) i, feeds[i].tap.levelDb );
        }

        // ...and the lane reads the bus instead of its (empty) clip mix (D1).
        lane->wireAsSendLane( bus );
    }
}

/**
 * True if at least one lane ANYWHERE in the project has its solo flag set.
 *
 * This used to iterate the mixer's direct children only, which made a solo on a
 * lane nested inside a folder track invisible to the routing rule (and to the
 * meters, which ask the same question) — one of the three reasons nested solo
 * did nothing at all.
 */
bool SStdMixer::anyTrackSoloed() const
{
    return ssolo::anySoloInForce( const_cast<SStdMixer *>( this ) );
}

/**
 * Re-apply the audibility rule over the WHOLE lane tree.
 *
 * Solo is global, so one flag flip anywhere changes what every summing
 * container must do — and there are two kinds of summing container, enforcing
 * audibility in two different ways:
 *
 *   - this mixer, for its direct children: null the input plug;
 *   - a folder STrack, for its nested lanes: twTrackMix::setClipMuted.
 *
 * Driving both from one top-down pass is what keeps them from disagreeing.
 */
void SStdMixer::applyAudibility()
{
    reconnectTracksToMixer();
    for( SLink *lk : childLinks() ) {
        if( !lk ) continue;
        if( STrack *t = dynamic_cast<STrack *>( &lk->getSObject() ) )
            // WE are the root this pass is about (QBX-245): `this`, never
            // splacements::rootContainer(), which answers the master from
            // inside an arrangement's own mixer.
            t->applyChildTrackAudibility( this );
    }
}

/**
 * A track's mute/solo changed. Solo is global (it silences every non-soloed
 * track), so just re-evaluate the whole routing.
 */
void SStdMixer::trackMuteSoloChanged()
{
    applyAudibility();
    // Rewiring only changes what FUTURE freezes produce. Pages already frozen
    // here (and downstream at the rewire) still contain the track, so playback
    // readahead and the next render would go on serving it — you mute a track
    // and keep hearing it until those pages age out. Drop them.
    //
    // Mute used to get this for free: it was baked into the track's own output,
    // and STrack::onTrackMuteChanged called invalidateRenderPath(). Now that
    // mute is a channel property enforced here, the invalidation belongs here
    // too. SOLO has always come through this slot with no invalidation at all,
    // so it carried the same staleness — this fixes both.
    invalidateRenderPath();
}

/**
 * A SOLO flag changed somewhere in OUR tree. Our own pass is exactly what a
 * mute does; what solo adds is the rest of the project (QBX-256).
 *
 * Our pass runs FIRST and unconditionally, so Arrangement scope behaves
 * exactly as it always did and a project with one root costs one extra
 * comparison. The project's signal comes back to us as well, and the second
 * pass is a cheap no-op -- applyAudibility() is idempotent and
 * twTrackMix::setClipMuted reports an empty range when the flag is already
 * right -- which is why there is no "who emitted it" bookkeeping here.
 */
void SStdMixer::trackSoloChanged()
{
    trackMuteSoloChanged();
    SProject *project = getProjectSafe();
    if( !project ) return;
    // SAID UNCONDITIONALLY, unlike the audibility fan-out below: a reader
    // that only reports WHERE the solo is (the status-bar indicator,
    // QBX-257) is right to be told in Arrangement scope too, where nothing
    // else's audibility changed. See SProject::notifySoloSetChanged() for
    // why these are two signals and not one.
    project->notifySoloSetChanged();
    if( project->soloScope() == SProject::SoloScope::Global )
        project->notifySoloTopologyChanged();
}

/**
 * A MUTE flag of a direct child moved (QBX-311). Our pass is all the routing
 * there is to it -- mute changes nobody else's audibility -- but the LIVE PLAN
 * read the old answer: SLivePlanBuilder asks ssolo::isLaneAudible which unarmed
 * lanes join it as frozen inputs, and the pump reads those straight out of the
 * lane's own root pages, which a user-lane mute deliberately leaves full. So a
 * muted lane went on sounding through the ring. Tell the project; SApplication
 * turns that into liveLanesChanged(). Gate: mute_rebuilds_live_plan.
 */
void SStdMixer::trackMuteChanged()
{
    trackMuteSoloChanged();
    if( SProject *project = getProjectSafe() ) project->notifyMuteSetChanged();
}

/**
 * Another root's solo moved, or the user changed the scope. Both mean our
 * answer may have changed without anything in OUR tree moving, so neither the
 * signals above nor the invalidation walk would have reached us.
 */
void SStdMixer::onSoloTopologyChanged()
{
    applyAudibility();
    // ...and the pages we already froze hold the OLD answer. Rewiring only
    // changes what FUTURE freezes produce (the reason trackMuteSoloChanged()
    // ends the same way), and for a solo in ANOTHER root nothing else bumps
    // us: invalidateRenderPath() walks down from every root but bumps only
    // the chains that CONTAIN the lane whose flag moved.
    bumpRenderChainEpoch();
}

// Slots.

/**
 * Correct the mixer assignments on track removal.
 * 
 * OK, brute force for now: Delete the old track outputs, reconnect
 * them to the mixer inputs.
 */
void SStdMixer::mixerUpdateTrackRemoved( int, STrack & )
{
    reconnectTracksToMixer();
    lastDurationValid_ = false;
    checkDurationChanged();
}

void SStdMixer::mixerUpdateTrackAdded( int, STrack & )
{
    reconnectTracksToMixer();
    lastDurationValid_ = false;
    checkDurationChanged();
}

/**
 * Set the number of busses for this mixer.
 * If any objects are connected to bus the would vanish,
 * an error occurs.
 */
int SStdMixer::setNBusses( int n )
{
    // no change?
    if( n<0 ) return -2;
    if( n==nBusses_ ) return 0;
    int nTracks = childCount();

    qWarning( "SStdMixer::setNBusses( %d ): called.\n", n );

    // First check, if still input tracks are connected to the
    // busses that should vanish.
    if( n<nBusses_ ) {
        for( int i=n; i<nBusses_; i++ ) {
            int still = cpMixers_[i]->getInputsSet();
            if( still ) {
                qWarning( "SStdMixer::setNBusses(): Unable to remove channel %d: "
                          "Still %d objects connected.\n", i, still );
                return -1;
            }
        }
    }
    // Takeover contains the the number of busses we can takeover from the current installation.
    int nTakeOver = n;
    if( nBusses_<nTakeOver ) nTakeOver = nBusses_;
    // Use the old mixers

    // If we have to free old unused ones, do it.
    // In the same shot, we remove them from our rewirer.
    for( int i=nTakeOver; i<nBusses_; i++ ) {
        cpRewire_->setInput( i, NULL );
        qWarning( "SStdMixer::setNBusses( %d ): Deleting old mixer #%d.\n", n, i );
        cpMixers_[i].reset();
    }
    // Set the rewirer to the proper number of channels.
    cpRewire_->setNPlugs( n );

    // Resize the mixer vector to exactly n slots. The old raw-pointer code
    // allocated a fresh array of size n on every call; the vector port must
    // grow (or shrink) it explicitly, otherwise the alloc loop below writes
    // past the end via operator[] — undefined behavior. This bites on the very
    // first call from the constructor, where nBusses_==0 and cpMixers_ is
    // still empty. Existing takeover slots [0,nTakeOver) are preserved; freed
    // tail slots were already reset above, so shrinking just drops nulls.
    cpMixers_.resize( n );

    // If we have to alloc new ones, do it.
    for( int i=nTakeOver; i<n; i++ ) {
        qWarning( "SStdMixer::setNBusses( %d ): Creating new mixer #%d.\n", n, i );
        int nc = nTracks;
        if( nc<1 ) nc = 1;
        std::shared_ptr<twMixer> mix = std::make_shared<twMixer>( *(SAppContext::get().get303aEnvironment()), nc );
        mix->init();
        mix->setChannels( (idx_t) channels_ );
        cpRewire_->setInput( i, mix->linkOutput( 0 ) );
        cpMixers_[i] = mix;
    }
    nBusses_ = n;

    // Wire every existing track into every freshly-created bus mixer.
    // reconnectTracksToMixer iterates over all (bus, track) pairs and
    // calls setInput / setInputLevel correctly — replaces the previous
    // misindexed priming which used the bus index to look up a child
    // track and set the bus mixer's like-indexed input level. The
    // per-track volumeChanged signal connection is handled in
    // insertTrack(), not here.
    reconnectTracksToMixer();

    return 0;
}

void SStdMixer::insertTrack( STrack &trk )
{
    QObject::connect( (QObject*)&trk, SIGNAL( durationChanged( length_t ) ),
                      this, SLOT( mixerChildDurationChanged( length_t ) ) );
    // Volume needs no connection: twTrackMix reads getVolume() live each buffer.
    QObject::connect(
        (QObject*)&trk, SIGNAL( mutedChanged( bool ) ),
        this, SLOT( trackMuteChanged() ) );
    QObject::connect(
        (QObject*)&trk, SIGNAL( soloChanged( bool ) ),
        this, SLOT( trackSoloChanged() ) );
    // A solo on a lane NESTED inside this track is equally our business: solo is
    // global, so the whole tree's routing has to be re-evaluated. A nested lane
    // is not our child and reparenting explicitly drops track->mixer connections
    // (SReparentTrackAction), so it cannot reach us directly — every folder
    // forwards its subtree's solo changes up as this signal.
    QObject::connect(
        (QObject*)&trk, SIGNAL( subtreeSoloChanged() ),
        this, SLOT( trackSoloChanged() ) );
    // Construction parents the link to us, which appends it (childEvent keeps
    // childOrder_ in sync). Position it afterwards with reorderTrack().
    SLink *lk = new SLink( (SObject&)trk, this );
    (void) lk;
    int newIndex = childCount() - 1;   // actual landing index (append)
    emit trackInserted( newIndex, trk );
}

void SStdMixer::notifyTreeChanged()
{
    emit tracksReordered();
}

void SStdMixer::sendRoutingChanged()
{
    // The FULL audibility pass, not only the rewire (QBX-398): with a send
    // soloed, a tap added or removed changes which lanes FEED it, and a
    // feeding folder's children are audible only while it feeds. Idempotent
    // when nothing moved, as every audibility pass is.
    applyAudibility();
    // ...and in Global scope a feeding lane may carry another ARRANGEMENT,
    // whose own pass decides whether its lanes render: tell every root, as a
    // solo change does. Only when a send is soloed -- otherwise no root's
    // answer can have moved.
    if( SProject *project = getProjectSafe() ) {
        if( project->soloScope() == SProject::SoloScope::Global ) {
            bool sendSoloed = false;
            for( SObject *l : ssolo::soloedLanesInProject( project ) )
                if( l && l->systemRole() == SSystemRole::Send ) { sendSoloed = true; break; }
            if( sendSoloed ) project->notifySoloTopologyChanged();
        }
    }

    // ...AND INVALIDATE, which is proposal 47 M2 and is not optional. Without
    // this line the gate fails: a `set-send` level change is wired correctly
    // and then INAUDIBLE, because the render serves pages frozen before the
    // edit. Proposal 45 measured the identical shape for the master mute,
    // where an epoch bump alone left the muted render byte-identical to the
    // unmuted one.
    //
    // ONE LINE, AND IT IS THE FULL WALK. Bumping the send lanes'
    // bumpRenderChainEpoch() and the buses' bumpContentEpoch() beside it was
    // tried and REMOVED: each was ablated separately and the gate passed
    // without either, so both were code no sabotage could bite. That is 45's
    // rule stated a second time -- invalidateRenderPath(), never
    // bumpRenderChainEpoch() -- and it is why the buses need no epoch
    // handling of their own.
    invalidateRenderPath();
}

void SStdMixer::reorderTrack( int fromIndex, int toIndex )
{
    const int n = childCount();
    if( fromIndex<0 || fromIndex>=n ) return;
    if( toIndex<0 ) toIndex = 0;
    if( toIndex>=n ) toIndex = n-1;
    if( fromIndex==toIndex ) return;
    moveChildToIndex( fromIndex, toIndex );
    // Bus mixer inputs are assigned by track index, so re-wire after a reorder.
    reconnectTracksToMixer();
    emit tracksReordered();
}

int SStdMixer::removeTrack( SLink &track )
{
    int idx = getChildIndex( track.getSObject() );
    SLink *sl = childAt( idx );
    if( !sl ) return -1;
    QObject::disconnect( &(sl->getSObject()), SIGNAL( durationChanged( length_t ) ), 
                         this, SLOT( mixerChildDurationChanged( length_t ) ) );    
    QObject::disconnect( &(sl->getSObject()), SIGNAL( volumeChanged( double ) ), 
                         this, SLOT( trackVolumeChanged( double ) ) );
    return removeTrack( idx );
}

int SStdMixer::removeTrack( int trackIndex )
{
    SLink *stl = childAt( trackIndex );
    if( !stl ) {
        qWarning( "SStdMixer::removeTrack(): Child requested was not found.\n" );
        return -1;
    }
    SObject &so = stl->getSObject();
    // Delete the link FIRST so that getNTracks()/children reflect the removal
    // before listeners react. The track object itself survives (its refcount
    // drops to 0 and it is deleteLater'd), so passing it to the signal is safe;
    // reconnectTracksToMixer() then rewires only the remaining tracks instead of
    // leaving a dangling input to the removed one.
    delete stl;
    emit trackRemoved( trackIndex, (STrack &)so );
    return 0;
}

void SStdMixer::checkDurationChanged()
{
    length_t oldDuration = lastDuration_;
    length_t newDuration = getDuration();
    if( oldDuration!=newDuration ) {
        emit durationChanged( newDuration );
    }
}

void SStdMixer::mixerChildDurationChanged( length_t )
{
    lastDurationValid_ = false;
    checkDurationChanged();
}

SStdMixer::~SStdMixer()
{
    // Drop our reference to the master lane FIRST. The lane is a Qt child of
    // SProject, so this is what stops a removed arrangement leaving an orphan
    // lane behind that would serialize forever: the refcount reaches zero and
    // SObject::removeRef() posts the deleteLater.
    delete masterLaneRef_;
    masterLaneRef_ = nullptr;
    masterLane_    = nullptr;

    for( SLink *lk : sendLaneRefs_ ) delete lk;
    sendLaneRefs_.clear();
    sendLanes_.clear();

    cpMixers_.resize(0);
    cpRewire_.reset();
}

QList<SLink *> SStdMixer::ownedRefLinks() const
{
    // See the declaration: the master-lane reference is an owned link that is
    // NOT a child link, so it has to be published here to be part of the
    // reference graph at all.
    QList<SLink *> out;
    if( masterLaneRef_ ) out.append( masterLaneRef_ );
    for( SLink *lk : sendLaneRefs_ ) if( lk ) out.append( lk );
    return out;
}

SObject *SStdMixer::systemLaneAt( int sentinel ) const
{
    // -1 is the master. The send sentinels (-2, -3, ...) are RESERVED and
    // answer null until proposal 45 M7 builds them, which is also what stops
    // strackpath::findPathRec's descending scan before it runs off the end.
    if( sentinel == strackpath::SPATH_MASTER )
        return static_cast<SObject *>( masterLane_ );
    // -2 - k is send lane k (proposal 45 M7). Answering null past the last one
    // is also what stops strackpath::findPathRec's descending scan.
    const int k = -2 - sentinel;
    if( k >= 0 && k < sendLanes_.size() )
        return static_cast<SObject *>( sendLanes_[k] );
    return nullptr;
}

int SStdMixer::systemLaneIndexNamed( const QString &name ) const
{
    for( int k = 0; k < sendLanes_.size(); ++k )
        if( sendLanes_[k] && sendLanes_[k]->getSName() == name ) return k;
    return -1;
}

int SStdMixer::systemLaneSentinelOf( const SObject *lane ) const
{
    if( lane && lane == static_cast<const SObject *>( masterLane_ ) )
        return strackpath::SPATH_MASTER;
    for( int k = 0; k < sendLanes_.size(); ++k )
        if( lane && lane == static_cast<const SObject *>( sendLanes_[k] ) )
            return strackpath::spathSendSentinel( k );
    return 0;
}


// --- the master sum's input shape, for AC7.4's gate --------------------------

int SStdMixer::masterInputCount() const
{
    // BUS 0, which is the bus wireMasterChain() feeds into the master lane's
    // chain (D3). A project has had one bus since setNBusses(1), and averaging
    // over several would hide exactly the per-bus mistake this exposes.
    std::shared_ptr<twMixer> mix = masterMixComponent();
    return mix ? (int) mix->getNInputs() : -1;
}

double SStdMixer::masterInputLevelDb( int i ) const
{
    std::shared_ptr<twMixer> mix = masterMixComponent();
    if( !mix || i < 0 || i >= (int) mix->getNInputs() ) return 0.0;
    return mix->inputLevel( (idx_t) i );
}

bool SStdMixer::masterInputWired( int i ) const
{
    std::shared_ptr<twMixer> mix = masterMixComponent();
    if( !mix || i < 0 || i >= (int) mix->getNInputs() ) return false;
    return mix->getInputPlug( (idx_t) i ) != nullptr;
}

// --- send lanes (proposal 45 M7 / D10) --------------------------------------

STrack *SStdMixer::sendLaneNamed( const QString &name ) const
{
    for( STrack *t : sendLanes_ )
        if( t && t->getSName() == name ) return t;
    return nullptr;
}

STrack *SStdMixer::addSendLane( const QString &name )
{
    // AC7.5: A NAME COLLISION IS REFUSED. The name is the address a script and
    // a user reach the lane by (`$send:Reverb`), so two lanes sharing one is
    // not a cosmetic problem -- it makes one of them unaddressable and makes
    // which one you get depend on creation order.
    if( name.trimmed().isEmpty() ) return nullptr;
    if( sendLaneNamed( name ) )     return nullptr;

    SProject *project = dynamic_cast<SProject *>( parent() );
    STrack *lane = new STrack( project );
    lane->setSystemRole( SSystemRole::Send );
    lane->setSName( name );
    adoptSendLane( lane );
    return lane;
}

int SStdMixer::detachSendLane( STrack *lane )
{
    const int k = sendLanes_.indexOf( lane );
    if( k < 0 ) return -1;
    // UNWIRE IT FROM ITS BUS FIRST, WHILE THE BUS IS STILL ALIVE (proposal 47
    // M1). The lane's plugin chain holds an input PLUG into the bus's latch;
    // dropping the bus first leaves that plug dangling and the next setInput()
    // dereferences a destroyed twMixer to detach it. SEGFAULT, found by
    // qxa.send_lane_remove_undo on the UNDO -- remove, restore, crash.
    if( lane ) {
        lane->unwireSendLane();
        QObject::disconnect( (QObject *) lane, SIGNAL( soloChanged( bool ) ),
                             this, SLOT( trackSoloChanged() ) );
    }
    const bool wasSoloed = lane && lane->isSolo();
    sendLanes_.removeAt( k );
    // ...and drop ITS bus, at the SAME index. rewireSendBuses() trims only the
    // TAIL, which is right for a shrink and silently wrong for a removal from
    // the middle -- the two lists would stop being index-parallel and lane j
    // would inherit lane j+1's bus. remove-send-lane is restricted to the last
    // lane today, so that is unreachable; the code does not lean on it.
    if( k < sendBuses_.size() ) sendBuses_.removeAt( k );
    // Deleting the reference link is what releases OUR hold. The lane survives
    // if somebody else pinned it first (an undo step does exactly that) and is
    // deleteLater'd if nobody did.
    delete sendLaneRefs_.takeAt( k );
    // EVERY LANE AFTER IT SHIFTS DOWN ONE SENTINEL, which is why
    // remove-send-lane is restricted to the LAST lane: `-2 - k` IS the address,
    // so removing from the middle silently re-points every path that named a
    // later lane. The restriction lives in the verb, where it can be announced.
    reconnectTracksToMixer();
    // A SOLOED send leaving takes its solo with it (QBX-398): the whole solo
    // answer may change, here and -- in Global scope -- everywhere.
    if( wasSoloed ) trackSoloChanged();
    return k;
}

void SStdMixer::adoptSendLane( STrack *lane )
{
    if( !lane || sendLanes_.contains( lane ) ) return;
    sendLanes_.append( lane );
    // Our own reference, exactly as the master lane has one and for the same
    // reason: the lane hangs off no child link.
    sendLaneRefs_.append( new SLink( *lane, nullptr ) );
    lane->setRenderPathOwner( this );   // D11
    // A SEND'S SOLO IS A SOLO (QBX-398): the same slot a child track's solo
    // reaches, so our pass, the project's solo-set signal and the Global
    // fan-out all follow a solo pressed on a send exactly as on a track.
    QObject::connect( (QObject *) lane, SIGNAL( soloChanged( bool ) ),
                      this, SLOT( trackSoloChanged() ) );

    // ...and it reaches the master SUM through the ordinary rewire pass, which
    // is also what stops the next pass clobbering it (T3). Nothing here wires
    // an input by hand.
    reconnectTracksToMixer();
}

// --- the conductor lane (proposal 45 M6 / D7) -------------------------------

STrack *SStdMixer::conductorLane() const
{
    if( !masterLane_ ) return nullptr;
    // The FIRST conductor child, by role rather than by index. Index 0 is where
    // ensureConductorLane() puts it and where `$master,0` addresses it, but a
    // lookup that TRUSTED index 0 would answer "the conductor" for whatever a
    // future milestone parents to the master first.
    for( SLink *lk : masterLane_->childLinks() ) {
        if( !lk ) continue;
        SObject *so = &lk->getSObject();
        if( so && so->systemRole() == SSystemRole::Conductor )
            return dynamic_cast<STrack *>( so );
    }
    return nullptr;
}

void SStdMixer::ensureConductorLane()
{
    if( !masterLane_ || conductorLane() ) return;

    // A Qt child of the PROJECT, like every other track, which is what gets it
    // serialized: SProject::serialize() writes each of its SObject children as
    // an element, and the <SLink objectId> below -- an ordinary child link of
    // the master lane's own element -- is the reference the loader resolves.
    // Nothing new on either side.
    SProject *project = dynamic_cast<SProject *>( parent() );
    STrack *lane = new STrack( project );
    lane->setSystemRole( SSystemRole::Conductor );
    lane->setSName( QStringLiteral( "Conductor" ) );

    // SLink ctor note (the same one reparent-track spells out): build with no
    // parent, then setParent, so childEvent fires on a fully constructed link.
    SLink *link = new SLink( *lane, nullptr );
    link->setParent( masterLane_ );
    const int landing = masterLane_->childCount() - 1;
    if( landing > 0 ) masterLane_->moveChildToIndex( landing, 0 );

    // IT CONTRIBUTES NO AUDIO FOR TWO INDEPENDENT REASONS, and both are worth
    // knowing because either alone would be enough and neither is obvious:
    //
    //  1. It carries no clips and no instrument -- acceptsClips() is false for
    //     every systemRole (D6), so there is nothing for it to render.
    //  2. THE MASTER LANE'S OWN twTrackMix DRIVES NOTHING. wireAsMasterLane()
    //     takes the mixer's sum straight into the lane's plugin chain and the
    //     chain's output into the mixer's rewire (D3), deliberately bypassing
    //     the lane's trackmix -- which is AC2.8, and which means a CHILD of the
    //     master lane is summed by a component that reaches no output.
    //
    // A change that re-wired the master lane's trackmix would silently make
    // reason 2 false; reason 1 is what would still hold. Stated here so a
    // later milestone that gives a conductor lane real content knows it must
    // not rely on either by accident.
}

void SStdMixer::wireMasterChain()
{
    // PROPOSAL 45 M2 / D3 -- the master lane enters the signal path:
    //
    //   tracks -> twMixer (sum) -> twPluginChain -> twGainStage -> twRewire
    //                              \____________________________/
    //                                owned by the master lane
    //
    // THE ROOT COMPONENT IS STILL THE twRewire, and that is the point. The
    // master meter, RenderSession, AudioEngine and twSpeaker all reach the
    // graph through SProject::getRootComponent()->getRootComponent(); none of
    // them changes, and the master meter becomes post-master-FX by
    // construction rather than by a second tap. Making the master LANE's own
    // rewire the project root was rejected: it moves what every one of those
    // resolves to, for nothing.
    //
    // THE LANE'S OWN twTrackMix AND twRewire GO INERT HERE, deliberately (T5).
    // An STrack builds trackmix -> chain -> gain -> rewire in its constructor;
    // this re-points the CHAIN's input at the mixer's sum, so the lane's
    // trackmix drives nothing, and takes the GAIN's output into the mixer's
    // rewire, so the lane's own rewire is redundant with it. Neither is to be
    // "wired for consistency" later: the master lane has no clips (D6), and a
    // second rewire in the path would be a second page cache to invalidate.
    if( cpMixers_.empty() || !cpMixers_[0] || !cpRewire_ ) return;

    // WHAT GOES BETWEEN THE TWO ENDPOINTS IS THE TRACK'S BUSINESS, and it has
    // to be: app/objects/mixer may include tw/core, tw/graph, tw/mix and
    // tw/schedule and NOT tw/plugins, so this module cannot name
    // twPluginChain at all (tools/check_layering.py enforces it). The mixer
    // hands over its sum and its rewire; STrack wires its own internals.
    if( !masterLane_ || !masterLane_->pluginChainComponent()
                     || !masterLane_->gainStageComponent() ) {
        // No lane yet (the constructor wires the busses BEFORE minting one) or
        // a lane whose components have not been built. Fall back to the
        // pre-M2 topology rather than leaving the rewire unfed -- silence is
        // the one outcome that must not be reachable from a missing lane.
        // ANNOUNCED, never silent: reaching here after the constructor has
        // minted a lane means the lane lost its components, and the symptom
        // downstream would be a master fader and master inserts that do
        // nothing at all.
        TW_LOGW( "model", "[MASTER] no lane components -- the master chain is "
                          "NOT in the signal path" );
        cpRewire_->setInput( 0, cpMixers_[0]->linkOutput( 0 ) );
        return;
    }

    masterLane_->wireAsMasterLane( cpMixers_[0], cpRewire_ );
}

void SStdMixer::adoptMasterLane( STrack *lane )
{
    if( !lane || lane == masterLane_ ) return;

    // Dropping our reference is what retires the constructor's fresh lane: its
    // refcount reaches zero and SObject::removeRef() posts the deleteLater. It
    // must go BEFORE the new link is made, or a save between the two would
    // write both lanes and the mixer would name only one -- the exact ordering
    // STrack::adoptPluginChain() spells out for the same reason.
    delete masterLaneRef_;
    masterLaneRef_ = nullptr;

    masterLane_    = lane;
    masterLaneRef_ = new SLink( *lane, nullptr );
    masterLane_->setRenderPathOwner( this );   // D11

    // The file's lane replaces the constructor's, so the graph must follow it.
    // Without this the sum keeps running through the RETIRED lane's chain --
    // which is about to be deleted, and whose inserts are not the ones the
    // user saved.
    wireMasterChain();

    // A PROJECT WRITTEN BEFORE M6 GAINS ONE HERE. The adopted lane brings its
    // own conductor when the file had one -- it is an ordinary child link, so
    // it arrived with the lane -- and ensureConductorLane() is idempotent, so
    // this mints only in the older case.
    ensureConductorLane();
}

SStdMixer::SStdMixer( SProject *project )
    : SObject( project ),
      nBusses_( 0 ),
      lastDuration_( 1 ),
      lastDurationValid_( true )
{
    // WIDTH COMES FROM THE PROJECT (proposal 36 B4) and is read BEFORE the
    // components exist, so the first twMixer and the rewire are built at the
    // right width rather than widened a moment later.
    channels_ = project ? project->channels() : 2;
    cpRewire_ = std::make_shared<twRewire>( *(SAppContext::get().get303aEnvironment()) );
    cpRewire_->init();
    cpRewire_->setChannels( (idx_t) channels_ );
    cpRewire_->setNPlugs( 1 );   // a wide rewire is single-plug
    if( project ) {
        QObject::connect( project, SIGNAL( channelsChanged( int ) ),
                          this, SLOT( setChannels( int ) ),
                          Qt::UniqueConnection );
        // QBX-256: a solo in ANOTHER root, or a change of scope, is our
        // business too. UniqueConnection for the same reason the line above
        // carries it.
        QObject::connect( project, SIGNAL( soloTopologyChanged() ),
                          this, SLOT( onSoloTopologyChanged() ),
                          Qt::UniqueConnection );
    }
    QObject::connect( this, SIGNAL( trackInserted( int, STrack & ) ),
                      this, SLOT( mixerUpdateTrackAdded( int, STrack & ) ) );
    QObject::connect( this, SIGNAL( trackRemoved( int, STrack & ) ),
                      this, SLOT( mixerUpdateTrackRemoved( int, STrack & ) ) );
    // Start with one bus so reconnectTracksToMixer() (called when a track
    // is added) has somewhere to wire the track into. The original code
    // called setNBusses(0) here and relied on the .qxp loader to set a
    // real bus count later, which left File → New projects silent — no
    // bus mixer existed, so reconnectTracksToMixer's outer loop did
    // nothing and tracks were never wired.
    setNBusses( 1 );

    // THE MASTER LANE (proposal 45 D1/D2). Minted here rather than lazily so
    // masterLane() is never null and no caller needs a "what if there is no
    // master" branch; every arrangement root created at runtime
    // (create-arrangement, extract-arrangement) therefore gets one for free.
    //
    // Constructed HIDDEN (D8): it is available, not in the way. Hiding is a
    // VIEW property and never an audio one -- a hidden master lane is fully in
    // the signal path.
    masterLane_ = new STrack( project );
    masterLane_->setSystemRole( SSystemRole::Master );
    masterLane_->setSName( QStringLiteral( "Master" ) );
    masterLane_->setHidden( true );
    // Our own reference. Without one the lane, which hangs off no child link,
    // has a refcount of zero and is deleted the moment anything looks at it.
    masterLaneRef_ = new SLink( *masterLane_, nullptr );
    masterLane_->setRenderPathOwner( this );   // D11

    // ...and its conductor lane (M6/D7), as an ordinary child link of it.
    ensureConductorLane();

    // setNBusses(1) above ran before the lane existed and wired the sum
    // straight into the rewire; now that there is a lane, put its chain in
    // between (D3).
    wireMasterChain();
}

// --- track selection --------------------------------------------------------
//
// One set, one primary. Every mutator funnels through setSelectedTracks() so
// there is a single place that decides which signals fire, and a single place
// that drops dead QPointers — a selection that outlived one of its tracks (a
// removed-then-discarded track) must never hand a dangling pointer out.

STrack *SStdMixer::getSelectedTrack() const
{
    return selectedTrack_.data();
}

QList<STrack *> SStdMixer::getSelectedTracks() const
{
    QList<STrack *> out;
    for( const QPointer<STrack> &p : selectedTracks_ ) {
        if( p ) out.append( p.data() );
    }
    return out;
}

int SStdMixer::nSelectedTracks() const
{
    return getSelectedTracks().size();
}

bool SStdMixer::isTrackSelected( STrack *track ) const
{
    if( !track ) return false;
    for( const QPointer<STrack> &p : selectedTracks_ ) {
        if( p.data() == track ) return true;
    }
    return false;
}

void SStdMixer::setSelectedTrack( STrack *track )
{
    QList<STrack *> one;
    if( track ) one.append( track );
    setSelectedTracks( one, track );
}

void SStdMixer::setSelectedTracks( const QList<STrack *> &tracks, STrack *primary )
{
    // Normalize: drop nulls and duplicates, keeping the caller's order.
    QList<QPointer<STrack> > next;
    for( STrack *t : tracks ) {
        if( !t ) continue;
        bool dup = false;
        for( const QPointer<STrack> &p : next ) if( p.data() == t ) { dup = true; break; }
        if( !dup ) next.append( QPointer<STrack>( t ) );
    }

    STrack *nextPrimary = primary;
    bool primaryIsMember = false;
    for( const QPointer<STrack> &p : next ) if( p.data() == nextPrimary ) { primaryIsMember = true; break; }
    if( !primaryIsMember ) {
        nextPrimary = next.isEmpty() ? nullptr : next.last().data();
    }

    // Compare against the CURRENT live set (dead entries count as gone), so a
    // selection that lost a track still reports a change once.
    const QList<STrack *> before = getSelectedTracks();
    QList<STrack *> after;
    for( const QPointer<STrack> &p : next ) after.append( p.data() );

    const bool setChanged     = ( before != after );
    const bool primaryChanged = ( selectedTrack_.data() != nextPrimary );
    if( !setChanged && !primaryChanged ) return;

    selectedTracks_ = next;
    selectedTrack_  = nextPrimary;

    // Set first, then primary: a view that repaints on the set signal and a
    // panel that rebinds on the primary signal both see the settled state.
    if( setChanged )     emit selectedTracksChanged();
    if( primaryChanged ) emit selectedTrackChanged( nextPrimary );
}

int SStdMixer::pruneSelectionToTree()
{
    // pathOf() answers {} both for "not in this tree" AND for the root itself;
    // a track is never the root mixer, so the ambiguity cannot arise here.
    QList<STrack *> keep;
    int dropped = 0;
    for( STrack *t : getSelectedTracks() ) {
        if( strackpath::pathOf( this, t ).isEmpty() ) { ++dropped; continue; }
        keep.append( t );
    }
    if( !dropped ) return 0;
    // The primary passes on only if it was one of the dropped: setSelectedTracks
    // keeps it when it is still a member.
    STrack *primary = selectedTrack_.data();
    const bool primaryKept = primary && keep.contains( primary );
    setSelectedTracks( keep, primaryKept ? primary
                                         : ( keep.isEmpty() ? nullptr : keep.last() ) );
    return dropped;
}

void SStdMixer::toggleTrackSelection( STrack *track )
{
    if( !track ) return;
    QList<STrack *> next = getSelectedTracks();
    if( next.removeAll( track ) > 0 ) {
        // Left the selection: the primary passes to whoever is left.
        setSelectedTracks( next, next.isEmpty() ? nullptr : next.last() );
    } else {
        next.append( track );
        setSelectedTracks( next, track );
    }
}

int SStdMixer::serializeSelfAttributes( QTextStream &o )
{
    // The master lane (proposal 45 D2). A plain attribute, not an <SLink>
    // child: SObject::childEvent treats every child link as a track placement
    // and the loader's dependency ordering is built on child links -- which is
    // exactly why the load side has to defer. The lane object itself is a Qt
    // child of SProject, so SProject::serialize()'s own child loop writes it.
    if( masterLane_ )
        o << " masterLaneId='"
          << reinterpret_cast<std::uintptr_t>( (SObject *) masterLane_ ) << "'";
    // The SEND LANES (proposal 45 M7), by the same mechanism and IN ORDER --
    // the order IS the addressing, since sentinel `-2 - k` names the k-th.
    // Written only when there are any, so every project written before M7 and
    // every project that never made one re-serializes byte-identically.
    if( !sendLanes_.isEmpty() ) {
        o << " sendLaneIds='";
        for( int k = 0; k < sendLanes_.size(); ++k ) {
            if( k ) o << ",";
            o << reinterpret_cast<std::uintptr_t>( (SObject *) sendLanes_[k] );
        }
        o << "'";
    }
    SObject::serializeSelfAttributes( o );
    return 0;
}

SLink *SStdMixer::instantiateFromDomElement(
    SProjectLoader &projectLoader, QDomElement &element, SObject *parent )
{
    SLink *contentLink = NULL;
    // Find the first link child 
    QDomNode childNode = element.firstChild();
    SStdMixer *mixer = new SStdMixer( &projectLoader.getProject() );
    while( !childNode.isNull() ) {
        if( childNode.isElement() ) {
            if( childNode.nodeName() == "SLink" ) {
                QDomElement childElement = childNode.toElement();
                QString objectId = childElement.attribute( "objectId" );
                // Look up the object id.
                contentLink = projectLoader.getObjectDictionary().value( objectId );
                if( contentLink ) {
                    // FIXME: Check, wether this is a track, or create a generic insertion function.
                    mixer->insertTrack( *(STrack *)&contentLink->getSObject() );
                }
            }
        }
        childNode = childNode.nextSibling();
    }
                
    // A named ARRANGEMENT root re-registers itself HERE, during instantiation
    // (proposal 09 D3). Not from a deferResolve, and the difference is the
    // whole point: registerArrangement() takes a REFERENCE, and this root
    // hangs off no SLink in the master tree, so anything later than "the
    // moment it exists" races ~SProjectLoader dropping the handle links --
    // after which the refcount is zero and the object is gone (by
    // deleteLater(), so it does not even look like a crash).
    //
    // The attribute is absent on every mixer written before this, and on the
    // master root always, so this is inert for existing files.
    const QString arrName = element.attribute( "arrangementName" );
    if( !arrName.isEmpty() )
        projectLoader.getProject().registerArrangement( arrName, mixer );

    // Adopt our serialized master lane -- DEFERRED (proposal 45 D2), for the
    // reason STrack::instantiateFromDomElement spells out for pluginChainId:
    // masterLaneId is a plain attribute, so the loader's dependency ordering
    // (which only looks at <SLink objectId> children) gives no guarantee the
    // lane's own <STrack> element has been instantiated by the time we are
    // built. deferResolve runs the lookup when the dictionary is complete.
    //
    // A REFERENCE THAT DOES NOT NAME A MASTER LANE IS REFUSED, not adopted
    // (AC1.5). An older build re-saving this file drops systemRole= along with
    // masterLaneId=, so a file can legitimately come back naming a track that
    // is now an ordinary one; adopting it would make a user track the master
    // -- silently accepting clips, arming, and being summed twice. Keeping the
    // constructor's own lane is the safe answer, and it is announced.
    const QString laneId = element.attribute( "masterLaneId" );
    if( !laneId.isEmpty() ) {
        SProjectLoader *loader = &projectLoader;
        projectLoader.deferResolve( [loader, mixer, laneId]() {
            SLink *laneLink = loader->getObjectDictionary().value( laneId );
            if( !laneLink ) {
                TW_LOGW( "model", "[MASTER] masterLaneId %s not found in the "
                                  "project; keeping the fresh one",
                         laneId.toStdString().c_str() );
                return;
            }
            STrack *lane = dynamic_cast<STrack *>( &laneLink->getSObject() );
            if( !lane ) {
                TW_LOGW( "model", "[MASTER] masterLaneId %s does not name a "
                                  "track; keeping the fresh one",
                         laneId.toStdString().c_str() );
                return;
            }
            if( lane->systemRole() != SSystemRole::Master ) {
                TW_LOGW( "model", "[MASTER] masterLaneId %s names a track whose "
                                  "systemRole is not master (an older build may "
                                  "have re-saved this project); keeping the "
                                  "fresh one", laneId.toStdString().c_str() );
                return;
            }
            mixer->adoptMasterLane( lane );
        } );
    }

    // The SEND LANES, deferred for exactly the masterLaneId reason: a plain
    // attribute is invisible to the loader's <SLink objectId> dependency
    // ordering, so the lanes' own <STrack> elements may not exist yet.
    //
    // ADOPTED IN FILE ORDER, and a reference that does not name a SEND is
    // SKIPPED rather than adopted -- the AC1.5 rule the master lane already
    // follows. An older build re-saving this file drops systemRole= along with
    // sendLaneIds=, so a file can legitimately come back naming a track that
    // is now an ordinary one; adopting it would put a user track into the
    // master sum TWICE. Skipping shifts the sentinels of the lanes after it,
    // which is the lesser evil and is announced.
    const QString sendIds = element.attribute( "sendLaneIds" );
    if( !sendIds.isEmpty() ) {
        SProjectLoader *loader = &projectLoader;
        const QStringList ids = sendIds.split( ",", Qt::SkipEmptyParts );
        projectLoader.deferResolve( [loader, mixer, ids]() {
            for( const QString &id : ids ) {
                SLink *lk = loader->getObjectDictionary().value( id.trimmed() );
                STrack *lane = lk ? dynamic_cast<STrack *>( &lk->getSObject() )
                                  : nullptr;
                if( !lane || lane->systemRole() != SSystemRole::Send ) {
                    TW_LOGW( "model", "[SEND] sendLaneIds entry %s is missing "
                                      "or does not name a send lane; skipping "
                                      "it", id.toStdString().c_str() );
                    continue;
                }
                mixer->adoptSendLane( lane );
            }
        } );
    }

    // Construct with parent=NULL, then setParent (slink.h rule): the parent's
    // childEvent must never see a half-constructed SLink.
    SLink *mixerLink = new SLink( *mixer, NULL );
    if( parent ) mixerLink->setParent( parent );
    return mixerLink;
}

// Phase 5e: Page cache implementation

// Self-registration with the project loader (proposal 14, Phase 5): the
// persistence module names no concrete types; each slice registers its own
// element name. Relies on the app being an OBJECT library (no TU elision).
// Proposal 55 M2: route every loaded return ONCE, after the deferred resolvers
// have adopted every plugin chain -- the order in which a return's aux source
// and its source's chain are resolved is the loader's, not ours, so a pass run
// from either resolver could find the other half missing (and announce a
// return silent that is not). Registered here for the layering reason the
// take-column pass is registered from objects/cut.
static const bool s_reg_return_postload = (
    SProjectLoader::registerPostLoadPass( []( SProject &p ) {
        QList<SObject *> roots;
        // check_root_resolution: master -- enumerates EVERY root, the master and then every arrangement
        if( SObject *m = p.masterRoot() ) roots.append( m );
        for( SObject *a : p.arrangements() )
            if( a && !roots.contains( a ) ) roots.append( a );
        for( SObject *r : roots )
            if( SStdMixer *mixer = dynamic_cast<SStdMixer *>( r ) )
                mixer->routeReturnsAfterLoad();
    } ),
    true );

static const bool s_registered_sstdmixer =
    ( SProjectLoader::registerSObjectClass( "SStdMixer",
          SStdMixer::instantiateFromDomElement,
          // A CONTAINER of tracks: one unloadable track costs its own link,
          // never the whole mixer — which IS the project (proposal 37 D8a).
          SElementKind::Container ), true );
