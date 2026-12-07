#include "app/objects/mixer/sreparenttrackaction.h"
#include "app/objects/track/strackpath.h"
#include "app/model/sproject.h"
#include "app/actions/sactionregistry.h"
#include "app/objects/mixer/sstdmixer.h"
#include "app/objects/track/strack.h"
#include "app/model/slink.h"
#include "app/model/splacements.h"
#include "app/model/sarrangements.h"
#include "app/model/sappcontext.h"
#include <QDebug>
#include <QDomElement>

using namespace strackpath;

SReparentTrackAction::SReparentTrackAction(const QList<int> &sourcePath,
                                           const QList<int> &destParentPath,
                                           int destIndex)
    : sourcePath_(sourcePath), destParentPath_(destParentPath), destIndex_(destIndex)
{
}

SApplyResult SReparentTrackAction::apply(SProject *project)
{
    if (!project) {
        return {false, nullptr};
    }

    // THE ARRANGEMENT QUALIFIER IS HONOURED. `parseInto` peels a "Name:"
    // qualifier off the path into pathRoot_, and this resolved against
    // project->masterRoot() -- THE DEFAULT ROOT -- unconditionally, so
    // `source="Drums:0"` silently moved the DEFAULT arrangement's track 0.
    // That is the "resolved against the wrong root SUCCEEDS" class
    // sobjectpath.h's own comment warns about: no error, no log line, the
    // wrong object edited. rootNamed() returns the default root for an empty
    // qualifier, so an unqualified path is unchanged, and NULL for a name that
    // is not an arrangement -- a refusal rather than a silent misfire.
    SObject *root = splacements::rootNamed( project, pathRoot_ );
    SStdMixer *rootMixer = dynamic_cast<SStdMixer *>(root);
    if (!rootMixer) {
        return {false, nullptr};
    }

    if (sourcePath_.isEmpty()) {
        return {false, nullptr};            // the root is not movable
    }

    // AC5.2 / D6: A SYSTEM LANE IS NOT THE USER'S OBJECT TO RESTRUCTURE.
    //
    // ASKED BEFORE THE PARENT/INDEX SPLIT, and that ordering is the whole
    // point. These three verbs address a track as "its parent, plus its index
    // in that parent", and a master lane is deliberately NOT a childLinks()
    // member (D2) -- so `$master` splits into an empty parent path and the
    // index -1, childAt(-1) answers null, and the verb already refuses. It
    // refuses SILENTLY, by an accident of the sentinel's numeric value, and
    // that accident stops holding the moment M7 gives a send lane a name form
    // or M6 nests a conductor lane one level down. Asking the question
    // explicitly, of the resolved object, is what makes the refusal a POLICY
    // rather than a coincidence -- and it is what announces it (D6: "a bound
    // is ANNOUNCED, never silent").
    // THE SOURCE ONLY. Whether a USER track may be reparented INTO a system
    // lane is a different question that AC5.2 does not ask and this branch
    // does not answer: D3 gives the master lane child tracks, so a
    // destination check would be a design decision, not a policy refusal.
    // Named in the PR rather than decided here.
    if( SObject *source = resolveByPath( root, sourcePath_ );
        splacements::refuseSystemLane( source, "reparent-track" ) ) {
        return SApplyResult::refused(
            splacements::systemLaneRefusal( source, "move" ) );
    }

    // Resolve the source: its parent container, its index in that parent, and
    // the track itself.
    QList<int> sourceParentPath = sourcePath_;
    int sourceIndex = sourceParentPath.takeLast();
    SObject *sourceParent = resolveByPath(root, sourceParentPath);
    if (!sourceParent) {
        return {false, nullptr};
    }
    SLink *sourceLink = childLinkAt(sourceParent, sourceIndex);
    if (!sourceLink) {
        return {false, nullptr};
    }
    STrack *track = dynamic_cast<STrack *>(&sourceLink->getSObject());
    if (!track) {
        return {false, nullptr};            // only tracks reparent
    }

    // Resolve the destination container.
    SObject *destParent = resolveByPath(root, destParentPath_);
    if (!destParent) {
        return {false, nullptr};
    }
    SStdMixer *destMixer = dynamic_cast<SStdMixer *>(destParent);
    STrack   *destTrack = dynamic_cast<STrack *>(destParent);
    if (!destMixer && !destTrack) {
        return {false, nullptr};            // not a container we can attach into
    }

    // PROPOSAL 55 D1: A RETURN TRACK HAS NO CHILD TRACKS. Its twTrackMix --
    // where a folder sums its children -- is disconnected (D3), so a lane
    // moved in would be summed into nothing.
    if (destTrack && destTrack->isReturnTrack()) {
        qWarning().noquote()
            << "reparent-track: refused -" << destTrack->getSName()
            << "is a RETURN track and takes no child tracks (proposal 55 D1)";
        return {false, nullptr};
    }

    // Reject a no-op / pure reorder (that is SMoveTrackAction's job) and cycles.
    if (destParent == sourceParent) {
        return {false, nullptr};
    }
    if (isSelfOrDescendant(destParent, track)) {
        return {false, nullptr};
    }

    // QBX-267: THE WHOLE-GRAPH CYCLE GUARD. Moving the track under destParent
    // adds the edge destParent -> track, which closes a cycle exactly when
    // destParent is already reachable FROM the track. isSelfOrDescendant above
    // sees only the tree; the walk also goes through placements (the track
    // holds an asset over destParent's folder) and through NassauDigital
    // sampler asset links (proposal 56 Q3: a sampler on the track links an
    // asset over the destination) -- the check set-layer makes a link under,
    // asked again because the move would build that cycle after the link.
    // Asked BEFORE anything detaches, so a refusal has mutated nothing.
    {
        QString via;
        if (sarrangements::placementWouldCycle(track, destParent, &via)) {
            if (!via.isEmpty()) {
                qWarning().noquote()
                    << QStringLiteral("reparent-track: refused, moving \"%1\" into \"%2\" "
                                      "would close a sampler asset-link cycle (%3)")
                           .arg(track->getSName(), destParent->getSName(), via);
            } else {
                qWarning().noquote()
                    << QStringLiteral("reparent-track: refused, moving \"%1\" into \"%2\" "
                                      "would close a reference cycle")
                           .arg(track->getSName(), destParent->getSName());
            }
            return {false, nullptr};
        }
    }

    SStdMixer *srcMixer = dynamic_cast<SStdMixer *>(sourceParent);
    STrack    *srcTrack = dynamic_cast<STrack *>(sourceParent);

    // Pin the track across the move: detaching drops its old link's reference,
    // and removeRef() -> deleteLater() is irreversible, so the count must never
    // touch zero between detach and re-attach.
    track->addRef();

    // --- detach from the old parent ---
    if (srcMixer) {
        srcMixer->removeTrack(*sourceLink);            // disconnects + deletes link + rewires
        // removeTrack(SLink&) does not drop mute/solo connections; since the
        // track survives, clear every remaining track->old-mixer connection.
        QObject::disconnect(track, nullptr, srcMixer, nullptr);
    } else {
        delete sourceLink;                             // childObjectRemoved -> duration update
        if (srcTrack) {
            QObject::disconnect(track, nullptr, srcTrack, nullptr);
        }
    }
    sourceLink = nullptr;

    // --- attach to the new parent (append, then move into the exact slot) ---
    if (destMixer) {
        destMixer->insertTrack(*track);                // appends + connects + rewires
        int landing = destMixer->getNTracks() - 1;
        if (destIndex_ >= 0 && destIndex_ < landing) {
            destMixer->reorderTrack(landing, destIndex_);
        }
    } else {
        // SLink ctor note: build with no parent, then setParent so childEvent
        // fires on a fully-constructed link.
        SLink *nl = new SLink(*track, nullptr);
        nl->setParent(destTrack);                      // appends
        int landing = destTrack->childCount() - 1;
        if (destIndex_ >= 0 && destIndex_ < landing) {
            destTrack->moveChildToIndex(landing, destIndex_);
        }
    }

    // The new link now holds the reference; release our pin.
    track->removeRef();

    // Refresh the engine graph root (mirrors SAddTrackAction).
    SAppContext::get().rewireSpeaker();

    // The move changed WHERE a lane sits, and audibility is positional (a
    // soloed lane keeps its whole ancestor chain audible; a lane inside a
    // soloed folder is audible). The detach half ran while the track was
    // parentless, so re-apply the rule once over the settled tree.
    rootMixer->applyAudibility();

    // NO pruneSelectionToTree() here, deliberately. This verb moves a track
    // WITHIN one root (docs/ACTIONS.md: a destParent naming another
    // arrangement is resolved against source's root rather than refused), and
    // selection is tree-wide because strackpath::pathOf recurses into path
    // containers -- so a track reparented into a folder never leaves the
    // mixer's tree and must STAY selected. Pruning here would deselect a
    // folder drag. QBX-232.

    // Detach fired a mid-operation view refresh (track briefly parentless) and
    // the folder-side attach emits no mixer signal; announce the final tree so
    // views rebuild against the completed state.
    rootMixer->notifyTreeChanged();

    // Synthesize the inverse from the *post-move* tree so it is immune to the
    // index shifts the move caused — and restore the exact original slot.
    QList<int> newSourcePath     = pathOf(root, track);
    QList<int> invDestParentPath = pathOf(root, sourceParent);
    SAction *inverse = new SReparentTrackAction(newSourcePath, invDestParentPath, sourceIndex);

    return {true, inverse};
}

void SReparentTrackAction::writeXml(QDomElement &elem) const
{
    elem.setAttribute("source", pathToString(sourcePath_));
    elem.setAttribute("destParent", pathToString(destParentPath_));
    elem.setAttribute("destIndex", destIndex_);
}

bool SReparentTrackAction::readXml(const QDomElement &elem, int /*version*/)
{
    sourcePath_ = parseInto( pathRoot_, elem.attribute("source") );
    destParentPath_ = parseInto( pathRoot_, elem.attribute("destParent") );
    destIndex_ = elem.attribute("destIndex", "-1").toInt();
    return true;
}

static const bool s_reg_reparenttrack = (
    SActionRegistry::instance().registerType(
        QStringLiteral("reparent-track"),
        []{ return new SReparentTrackAction; }
    ), true
);
