#ifndef SREMOVETRACKACTION_H
#define SREMOVETRACKACTION_H

#include "app/actions/saction.h"
#include <QList>

// Action: remove a track (and its whole subtree) from its container.
//
// The track is addressed by an index-PATH from the root mixer ({2} = the 3rd
// top-level track, {0,1} = the 2nd child of the 1st). It used to be a single
// top-level index resolved with SStdMixer::getTrackAt(), which meant a track
// NESTED inside a folder could not be named — and the arranger's "Remove track"
// menu item accordingly returned without submitting anything, silently. The
// legacy `index` attribute is still ACCEPTED on read.
//
// The container may therefore be the root mixer OR a folder STrack, and the two
// detach differently: the mixer owns its track list (removeTrack rewires the
// summing inputs), while a folder holds an ordinary SLink child that is simply
// deleted. Mirrors SReparentTrackAction, which has always had to handle both.
//
// Undoable: rather than letting the removed track die, apply() pins it --
// which keeps the track and its entire child subtree alive and intact -- and
// the inverse (SRestoreTrackAction) re-inserts THAT object under its original
// parent at its original index, preserving object identity across undo/redo.
//
// THE INVERSE HOLDS THE PIN, NOT THIS ACTION (QBX-345, QBX-173's shape).
// `restore-track` takes its own reference when apply() constructs it, BEFORE
// the detach, and releases it itself. This action keeps nothing from an apply,
// so it may die the moment apply() returns -- inside a composite built on the
// stack, say -- and it is copyable again: it shares nothing two destructors
// could release. Until QBX-345 it held the pin and the inverse borrowed it
// through a back-pointer, which was safe only while the undo command owned
// both halves.
class SRemoveTrackAction : public SAction {
public:
    SRemoveTrackAction() = default;
    explicit SRemoveTrackAction(const QList<int> &trackPath);

    QString name() const override { return QStringLiteral("remove-track"); }
    SApplyResult apply(SProject *project) override;
    void writeXml(QDomElement &elem) const override;
    bool readXml(const QDomElement &elem, int version) override;

private:
    QList<int> trackPath_;
};

#endif // SREMOVETRACKACTION_H
