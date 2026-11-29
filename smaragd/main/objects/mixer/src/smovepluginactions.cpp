#include "app/objects/mixer/smovepluginactions.h"

#include <QByteArray>
#include <QDebug>
#include <QDomElement>
#include <QList>

#include <cstdint>
#include <vector>

#include "app/actions/sactionregistry.h"
#include "app/model/sarrangements.h"
#include "app/model/slink.h"
#include "app/model/splacements.h"
#include "app/model/sproject.h"
#include "app/objects/mixer/sstdmixer.h"
#include "app/objects/track/spluginchain.h"
#include "app/objects/track/spluginslot.h"
#include "app/objects/track/sremovepluginaction.h"
#include "app/objects/track/sreorderpluginaction.h"
#include "app/objects/track/strack.h"
#include "app/persistence/sobjectclone.h"

namespace {

/// Every STrack in `container`'s lane tree, depth-first (returns are user
/// tracks, so they are all in it).
void collectTracks( SObject *container, QList<STrack *> &out )
{
    for( SLink *lk : container->childLinks() ) {
        if( !lk ) continue;
        if( STrack *t = dynamic_cast<STrack *>( &lk->getSObject() ) ) {
            out.append( t );
            collectTracks( t, out );
        }
    }
}

sroute::Node node( const SObject *o ) { return static_cast<sroute::Node>( o ); }

/// Both ends of a move or a copy, resolved once so the two verbs refuse alike.
struct Ends {
    STrack       *src       = nullptr;
    STrack       *dst       = nullptr;
    SStdMixer    *srcMixer  = nullptr;
    SStdMixer    *dstMixer  = nullptr;
    SPluginChain *srcChain  = nullptr;
    SPluginChain *dstChain  = nullptr;
    SPluginSlot  *slot      = nullptr;
};

STrack *resolveLane( SProject *project, const QString &verb, const QString &spec,
                     QString &rootInOut, SStdMixer **mixerOut, const char *what )
{
    SObject *rootObj = nullptr;
    SObject *obj = splacements::laneBySpec( project, spec, rootInOut, &rootObj );
    STrack *t = dynamic_cast<STrack *>( obj );
    if( !t ) {
        qWarning().noquote() << verb << ": refused, no lane at" << spec << "for the" << what;
        return nullptr;
    }
    if( mixerOut ) *mixerOut = dynamic_cast<SStdMixer *>( rootObj );
    return t;
}

// EACH END NAMES ITS OWN ROOT: "Drums:0" is in the Drums arrangement and a
// bare "0" is in the MASTER, whatever root the action itself was stamped with.
// A move may cross arrangements (author, 2026-11-29), so neither end can borrow
// the other's root -- and the inverse, whose ends are the forward's swapped,
// is handed the FORWARD's pathRoot_ by applyPropagatingRoot(), which names the
// root of what is now its DESTINATION. Self-qualified specs (specOf, which is
// what the strip and the inverse write) are the only spelling that means the
// same thing in both directions.
bool resolveEnds( SProject *project, const QString &verb, const QString &trackPath,
                  int slotIndex, const QString &destTrack, Ends &e )
{
    QString srcRoot;
    e.src = resolveLane( project, verb, trackPath, srcRoot, &e.srcMixer, "source" );
    if( !e.src ) return false;
    QString dstRoot;
    e.dst = resolveLane( project, verb, destTrack, dstRoot, &e.dstMixer, "destination" );
    if( !e.dst ) return false;
    e.srcChain = e.src->getPluginChain();
    e.dstChain = e.dst->getPluginChain();
    if( !e.srcChain || !e.dstChain ) {
        qWarning().noquote() << verb << ": refused, a lane without a plugin chain";
        return false;
    }
    e.slot = e.srcChain->getSlotAt( slotIndex );
    if( !e.slot ) {
        qWarning().noquote() << verb << ": refused, there is no plugin in slot" << slotIndex
                             << "of" << e.src->getSName();
        return false;
    }
    return true;
}

/// Where the slot lands, or -1 (announced) when it may not land on `dst` at
/// all. The instrument rule (design D3): an instrument is slot 0 and a track
/// has at most one; an effect never sits in front of one.
int landingIndex( const QString &verb, const Ends &e, int destIndex, bool sameChain )
{
    const int n = e.dstChain->getSlotCount();
    if( e.slot->isInstrument() ) {
        if( splacements::refuseSystemLane( e.dst, verb.toUtf8().constData() ) ) {
            qWarning().noquote() << verb << ": refused, an instrument cannot go onto the"
                                 << "system lane" << e.dst->getSName();
            return -1;
        }
        if( !sameChain && e.dst->instrumentSlot() ) {
            qWarning().noquote() << verb << ": refused," << e.dst->getSName()
                                 << "already has an instrument in slot 0, and a track"
                                 << "has at most one";
            return -1;
        }
        return 0;
    }
    int idx = ( destIndex < 0 || destIndex > n ) ? n : destIndex;
    if( idx == 0 && e.dst->instrumentSlot()
        && !( sameChain && e.slot == e.dst->instrumentSlot() ) )
        idx = 1;
    return idx;
}

/// The KEY travels with the slot (move) or is carried by the copy (copy), so
/// it must be a legal key on `dst`: set-plugin-sidechain's refusals, asked of
/// the destination.
bool keyIsLegalAt( const QString &verb, SProject *project, const Ends &e )
{
    if( !e.slot->hasSidechain() ) return true;
    STrack *source = dynamic_cast<STrack *>( e.slot->sidechainSource() );
    if( !source ) return true;   // an unresolved key fails closed wherever it is
    if( splacements::rootHolding( project, source ) != static_cast<SObject *>( e.dstMixer )
        || !e.dstMixer ) {
        qWarning().noquote() << verb << ": refused, the insert is keyed from"
                             << source->getSName() << ", which is not in the destination's"
                             << "arrangement";
        return false;
    }
    if( source == e.dst ) {
        qWarning().noquote() << verb << ": refused, the insert is keyed from"
                             << e.dst->getSName() << "and cannot key its own track (a self edge)";
        return false;
    }
    const sroute::Graph g = e.dstMixer->routingGraph();
    if( g.wouldCloseCycle( node( source ), node( e.dst ) ) ) {
        qWarning().noquote() << verb << ": refused, keying" << e.dst->getSName() << "from"
                             << source->getSName() << "would close a routing CYCLE --"
                             << e.dst->getSName() << "already reaches" << source->getSName();
        return false;
    }
    QString via;
    if( sarrangements::reaches( source, e.dst, &via ) ) {
        qWarning().noquote() << verb << ": refused, keying" << e.dst->getSName() << "from"
                             << source->getSName() << "would close"
                             << ( via.isEmpty() ? QStringLiteral( "a reference cycle" )
                                                : QStringLiteral( "a sampler asset-link cycle (%1)" )
                                                      .arg( via ) );
        return false;
    }
    return true;
}

/// The returns that read the slot now: named by (source track, slot id).
QList<STrack *> returnsOf( const Ends &e )
{
    QList<STrack *> out;
    const quint64 id = e.slot->slotId();
    if( id == 0 || !e.srcMixer ) return out;
    QList<STrack *> tracks;
    collectTracks( e.srcMixer, tracks );
    for( STrack *t : tracks )
        if( t && t->isReturnTrack() && t->auxSourceTrack() == e.src
            && t->auxSourceSlotId() == id )
            out.append( t );
    return out;
}

/// The returns FOLLOW a moved slot (author, 2026-11-29), so their new edge
/// `dst -> return` must be legal: add-return-track's refusals.
bool returnsMayFollow( const QString &verb, const Ends &e, const QList<STrack *> &rets )
{
    if( rets.isEmpty() ) return true;
    if( e.dstMixer != e.srcMixer ) {
        qWarning().noquote() << verb << ": refused, the insert feeds the return track"
                             << rets.first()->getSName() << ", which cannot follow it into"
                             << "another arrangement";
        return false;
    }
    if( e.dst->systemRole() == SSystemRole::Master ) {
        qWarning().noquote() << verb << ": refused, the insert feeds the return track"
                             << rets.first()->getSName() << ", and the MASTER lane cannot"
                             << "feed a return track";
        return false;
    }
    const sroute::Graph g = e.dstMixer->routingGraph();
    for( STrack *r : rets ) {
        if( r == e.dst ) {
            qWarning().noquote() << verb << ": refused, the insert feeds"
                                 << r->getSName() << "and cannot move onto it (a self edge)";
            return false;
        }
        if( g.wouldCloseCycle( node( e.dst ), node( r ) ) ) {
            qWarning().noquote() << verb << ": refused, the return" << r->getSName()
                                 << "following the insert would close a routing CYCLE --"
                                 << r->getSName() << "already reaches" << e.dst->getSName();
            return false;
        }
    }
    return true;
}

/// A model child of the slot (a sampler program) renders what ITS links name
/// on whatever track holds the slot: landing on a track one of those already
/// reaches closes a sampler asset-link cycle (QBX-267's rule for every verb
/// that changes containment or placement).
bool modelChildrenMayLand( const QString &verb, const Ends &e )
{
    for( SLink *lk : e.slot->childLinks() ) {
        if( !lk ) continue;
        QString via;
        if( sarrangements::reaches( &lk->getSObject(), e.dst, &via ) ) {
            qWarning().noquote() << verb << ": refused," << e.slot->getSName()
                                 << "on" << e.dst->getSName() << "would close"
                                 << ( via.isEmpty() ? QStringLiteral( "a reference cycle" )
                                                    : QStringLiteral( "a sampler asset-link cycle (%1)" )
                                                          .arg( via ) );
            return false;
        }
    }
    return true;
}

QList<STrack::ShownAutomationLane> shownLanesOfSlot( STrack *t, int slotIndex )
{
    QList<STrack::ShownAutomationLane> out;
    for( const STrack::ShownAutomationLane &l : t->shownAutomationLanes() )
        if( l.slotIndex == slotIndex ) out.append( l );
    return out;
}

}  // namespace

// --- move-plugin --------------------------------------------------------------

SMovePluginAction::SMovePluginAction( const QString &trackPath, int slotIndex,
                                      const QString &destTrack, int destIndex )
    : trackPath_( trackPath ), slotIndex_( slotIndex ),
      destTrack_( destTrack ), destIndex_( destIndex )
{
}

SApplyResult SMovePluginAction::apply( SProject *project )
{
    if( !project ) return { false, nullptr };
    Ends e;
    if( !resolveEnds( project, name(), trackPath_, slotIndex_, destTrack_, e ) )
        return { false, nullptr };

    // WITHIN ONE CHAIN a move is a reorder, with reorder-plugin's own rules
    // and inverse.
    if( e.srcChain == e.dstChain ) {
        const int n = e.srcChain->getSlotCount();
        int to = ( destIndex_ < 0 || destIndex_ >= n ) ? n - 1 : destIndex_;
        if( !e.slot->isInstrument() && to == 0 && e.src->instrumentSlot() ) to = 1;
        // Addressed by the resolved track's own spelling, for the reason
        // resolveEnds() gives.
        SReorderPluginAction reorder( splacements::specOf( project, e.src ), slotIndex_, to );
        return reorder.apply( project );
    }

    const int want = landingIndex( name(), e, destIndex_, false );
    if( want < 0 ) return { false, nullptr };
    if( !keyIsLegalAt( name(), project, e ) ) return { false, nullptr };
    const QList<STrack *> rets = returnsOf( e );
    if( !returnsMayFollow( name(), e, rets ) ) return { false, nullptr };
    if( !modelChildrenMayLand( name(), e ) ) return { false, nullptr };

    // The arranger's shown rows of this slot's lanes go with it; the chain's
    // own handlers renumber everything else (STrack::remapShownLaneSlots_).
    const QList<STrack::ShownAutomationLane> carried = shownLanesOfSlot( e.src, slotIndex_ );

    // The addresses the inverse needs, taken while both ends are where the
    // forward move found them.
    const QString srcSpec = splacements::specOf( project, e.src );
    const QString dstSpec = splacements::specOf( project, e.dst );

    const quint64 id = e.slot->slotId();
    const int finalIndex = SPluginChain::moveSlotBetween( *e.srcChain, slotIndex_,
                                                          *e.dstChain, want );
    if( finalIndex < 0 ) return { false, nullptr };

    for( STrack *r : rets ) r->setAuxSource( e.dst, id, r->auxSourceBus() );

    if( !carried.isEmpty() ) {
        QList<STrack::ShownAutomationLane> lanes = e.dst->shownAutomationLanes();
        for( STrack::ShownAutomationLane l : carried ) {
            l.slotIndex = finalIndex;
            if( !lanes.contains( l ) ) lanes.append( l );
        }
        e.dst->setShownAutomationLanes( lanes );
    }

    return { true, new SMovePluginAction( dstSpec, finalIndex, srcSpec, slotIndex_ ) };
}

void SMovePluginAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", trackPath_ );
    elem.setAttribute( "slotIndex", slotIndex_ );
    elem.setAttribute( "destTrack", destTrack_ );
    elem.setAttribute( "destIndex", destIndex_ );
}

bool SMovePluginAction::readXml( const QDomElement &elem, int )
{
    trackPath_ = elem.attribute( "trackPath" );
    slotIndex_ = elem.attribute( "slotIndex", "0" ).toInt();
    destTrack_ = elem.attribute( "destTrack" );
    destIndex_ = elem.attribute( "destIndex", "-1" ).toInt();
    return !trackPath_.isEmpty() && !destTrack_.isEmpty();
}

static const bool s_reg_move_plugin = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "move-plugin" ), []{ return new SMovePluginAction; } ),
    true );

// --- copy-plugin --------------------------------------------------------------

SCopyPluginAction::SCopyPluginAction( const QString &trackPath, int slotIndex,
                                      const QString &destTrack, int destIndex )
    : trackPath_( trackPath ), slotIndex_( slotIndex ),
      destTrack_( destTrack ), destIndex_( destIndex )
{
}

SApplyResult SCopyPluginAction::apply( SProject *project )
{
    if( !project ) return { false, nullptr };
    Ends e;
    if( !resolveEnds( project, name(), trackPath_, slotIndex_, destTrack_, e ) )
        return { false, nullptr };

    const int want = landingIndex( name(), e, destIndex_, false );
    if( want < 0 ) return { false, nullptr };
    if( !keyIsLegalAt( name(), project, e ) ) return { false, nullptr };
    if( !modelChildrenMayLand( name(), e ) ) return { false, nullptr };
    SPluginSlot *orig = e.slot;

    // THE MODEL CHILDREN FIRST, because they are the only part that can fail:
    // nothing is built until every one of them has been copied.
    QList<SObject *> children;
    for( SLink *lk : orig->childLinks() ) {
        if( !lk ) continue;
        QString why;
        SObject *c = sobjectclone::deepCopy( *project, lk->getSObject(), &why );
        if( !c ) {
            for( SObject *done : children ) done->removeRef();
            qWarning().noquote() << name() << ": refused, the model object"
                                 << lk->getSObject().getSName() << "of"
                                 << orig->getSName() << "cannot be copied --" << why;
            return { false, nullptr };
        }
        children.append( c );
    }

    // The STORED descriptor, verbatim (pluginui inv. 4): for a Missing slot it
    // is what names the plugin that is not there.
    SPluginSlot *copy = new SPluginSlot( project, orig->getDescriptor() );
    copy->setSName( orig->getSName() );

    // insert-plugin's order, and for its reasons: everything goes in BEFORE
    // the link is parented, because parenting is what creates the instances
    // (slotInserted -> setChannelCount) and runs the routing pass.
    {
        std::vector<std::uint8_t> blob;
        orig->saveState( blob );   // live for an Active slot, verbatim otherwise
        if( !blob.empty() ) copy->restoreState( blob );
    }
    copy->setBypass( orig->getBypass() );
    if( orig->hasSidechain() )
        copy->setSidechain( orig->sidechainSource(), orig->sidechainPreFader() );
    for( SObject *c : children ) {
        copy->adoptChild( *c );
        c->removeRef();   // the slot's own link holds it now
    }

    SLink *link = new SLink( *copy, nullptr );
    const int landing = e.dstChain->childCount();
    link->setParent( e.dstChain );
    if( want != landing ) e.dstChain->reorderSlot( landing, want );
    copy->setChannelCount( e.dst->getChannels() );
    // ...and the original's LIVE parameter values, which an active plugin's
    // state chunk can lag behind (SPluginSlot::adoptParamValuesFrom). Needs
    // the copy's instances, so it comes after the link.
    copy->adoptParamValuesFrom( *orig );

    return { true, new SRemovePluginAction( splacements::specOf( project, e.dst ), want ) };
}

void SCopyPluginAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", trackPath_ );
    elem.setAttribute( "slotIndex", slotIndex_ );
    elem.setAttribute( "destTrack", destTrack_ );
    elem.setAttribute( "destIndex", destIndex_ );
}

bool SCopyPluginAction::readXml( const QDomElement &elem, int )
{
    trackPath_ = elem.attribute( "trackPath" );
    slotIndex_ = elem.attribute( "slotIndex", "0" ).toInt();
    destTrack_ = elem.attribute( "destTrack" );
    destIndex_ = elem.attribute( "destIndex", "-1" ).toInt();
    return !trackPath_.isEmpty() && !destTrack_.isEmpty();
}

static const bool s_reg_copy_plugin = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "copy-plugin" ), []{ return new SCopyPluginAction; } ),
    true );
