#include "app/objects/mixer/srestoretrackaction.h"
#include "app/objects/mixer/sremovetrackaction.h"
#include "app/model/sproject.h"
#include "app/model/splacements.h"
#include "app/model/sobjectpath.h"
#include "app/model/slink.h"
#include "app/objects/mixer/sstdmixer.h"
#include "app/objects/track/strack.h"
#include "app/model/sappcontext.h"
#include <QDomElement>

SRestoreTrackAction::SRestoreTrackAction(STrack *track,
                                         const QList<int> &parentPath, int index)
    : track_(track), parentPath_(parentPath), index_(index)
{
    // THE PIN IS TAKEN HERE, by the action that needs it (QBX-345): the
    // forward constructs this before it detaches the track.
    if (track_) {
        track_->addRef();
        holdsRef_ = true;
    }
}

SRestoreTrackAction::~SRestoreTrackAction()
{
    // Released here whenever apply() did not hand the track to a link (see the
    // header). Main-thread only, which addRef/removeRef assert -- true here,
    // because actions are deleted on the GUI thread.
    releaseHeld();
}

void SRestoreTrackAction::releaseHeld()
{
    if (holdsRef_ && track_) {
        track_->removeRef();
    }
    track_ = nullptr;
    holdsRef_ = false;
}

SApplyResult SRestoreTrackAction::apply(SProject *project)
{
    if (!project) {
        return {false, nullptr};
    }
    SObject *root = splacements::rootNamed( project, pathRoot_ );
    SStdMixer *rootMixer = dynamic_cast<SStdMixer*>(root);
    if (!rootMixer) {
        return {false, nullptr};
    }
    SObject *parent = splacements::laneAt(root, parentPath_);
    if (!parent) {
        return {false, nullptr};      // the folder we came out of is gone
    }
    STrack *track = track_;
    if (!track) {
        // Nothing pinned: an earlier apply already re-attached the track and
        // handed the reference to its link.
        return {false, nullptr};
    }

    // Re-attach the way the removal detached (see SRemoveTrackAction): the mixer
    // owns its track list, a folder holds an ordinary SLink child. Append, then
    // move into the exact original slot. A new SLink takes a reference, so the
    // pin can be released afterwards.
    if (SStdMixer *parentMixer = dynamic_cast<SStdMixer*>(parent)) {
        parentMixer->insertTrack(*track);
        int landing = parentMixer->getNTracks() - 1;
        if (index_ >= 0 && index_ < landing) {
            parentMixer->reorderTrack(landing, index_);
        }
    } else {
        STrack *parentTrack = dynamic_cast<STrack*>(parent);
        if (!parentTrack) {
            return {false, nullptr};
        }
        // SLink ctor rule: build with no parent, then setParent so childEvent
        // fires on a fully-constructed link.
        SLink *nl = new SLink(*track, nullptr);
        nl->setParent(parentTrack);
        int landing = parentTrack->childCount() - 1;
        if (index_ >= 0 && index_ < landing) {
            parentTrack->moveChildToIndex(landing, index_);
        }
    }
    // The track is attached, so its new link is the reference that keeps it
    // alive. Released AFTER the re-attach, never before.
    releaseHeld();

    SAppContext::get().rewireSpeaker();
    // A restored lane must land with the CURRENT solo/mute picture applied — it
    // may have been removed while something else was soloed.
    rootMixer->applyAudibility();
    rootMixer->notifyTreeChanged();

    QList<int> trackPath = parentPath_;
    trackPath.append(index_);
    return {true, new SRemoveTrackAction(trackPath)};
}

void SRestoreTrackAction::writeXml(QDomElement &elem) const
{
    // Never serialized standalone (created live as a remove's inverse); record
    // the address for completeness.
    elem.setAttribute("parentPath", strackpath::qualifiedToString( pathRoot_, parentPath_ ));
    elem.setAttribute("index", index_);
}

bool SRestoreTrackAction::readXml(const QDomElement & /*elem*/, int /*version*/)
{
    return false;   // cannot be reconstructed from XML (no pinned track)
}
