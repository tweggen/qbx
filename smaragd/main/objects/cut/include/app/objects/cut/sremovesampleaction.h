#ifndef SREMOVESAMPLEACTION_H
#define SREMOVESAMPLEACTION_H

#include "app/actions/saction.h"
#include "tw/graph/tw303aenv.h"
#include <QList>
#include <QString>
#include <QDomElement>

// Action: remove a sample/clip from a track.
// Inverse reconstructs the sample from captured file path and position.
//
// The lane is addressed by an index-path from the root mixer ({2} = the 3rd
// top-level track, {0,1} = the 2nd child of the 1st), like every other clip
// verb. It used to be a single top-level index, which made a clip on a track
// nested inside a folder ("grouped") impossible to delete: the UI slot resolved
// -1 and returned without submitting anything, silently. The legacy
// `trackIndex` attribute is still ACCEPTED on read so existing .qxa scripts
// keep working.
class SRemoveSampleAction : public SAction {
public:
    SRemoveSampleAction() = default;
    SRemoveSampleAction(const QList<int> &trackPath, int clipIdx,
                        const QString &filePath, offset_t timePos);

    QString name() const override { return QStringLiteral("remove-sample"); }
    SApplyResult apply(SProject *project) override;
    void writeXml(QDomElement &elem) const override;
    bool readXml(const QDomElement &elem, int version) override;

    // --- the pin, which is the DEFAULT inverse (QBX-146 step a, QBX-202) ---
    //
    // A clip whose content is an STakeStack cannot be reconstructed from
    // parameters: a column carries N takes with their own windows, fades,
    // names, pan and automation, an active index, and a comp map. Rebuilding
    // it from a captured list would drop whatever the list forgot -- the exact
    // failure SAddSampleAction once had, restoring "a full-length unedited
    // clip... silently, with no dialog to notice".
    //
    // So the content is PINNED instead: addRef() before the detach, and the
    // inverse re-links the very same object and releases. Identity preserves
    // every field for free, including ones nobody has thought of yet.
    //
    // IT PINS EVERY CONTENT IT IS NOT ASKED TO REBUILD (QBX-202). Step (a)
    // restricted the pin to a take column, which left every OTHER
    // un-rebuildable shape refused -- and the commonest of those is an
    // ordinary MIDI clip, whose content is an SMidiSequence: not an
    // SExternFile, not a path container, not a column. Deleting a recorded
    // MIDI clip therefore did nothing at all but log, which is QBX-202 as the
    // author met it. The pin needs to know nothing about what it holds, so
    // there was never a fidelity reason to narrow it; the one shape that must
    // stay refused is a LIVE recording, and that is OWNERSHIP, not fidelity.
    //
    // THE INVERSE HOLDS THE PIN, NOT THIS ACTION (QBX-173). The
    // `restore-pinned-clip` apply() returns takes its own reference on
    // construction and releases it in its destructor, together with the
    // link's own fields (`SRestorePinnedClipAction::LinkFields`). This action
    // therefore keeps nothing from an apply: it may die the moment apply()
    // returns -- inside a stack-built composite, as a recording plan's child
    // does -- and a redo's apply (it is also add-sample's live inverse, so it
    // is re-applied on every redo of an add-sample) has no earlier pin to
    // drop. Until QBX-173 it held the pin and the inverse borrowed it through
    // a back-pointer, so the inverse dangled as soon as this action died.
    //
    // ...and the copy deletion that the held pin needed went with it: a copy
    // of this action now shares nothing that two destructors could release.

private:
    QList<int> trackPath_;
    int clipIndex_ = -1;
    QString filePath_;
    offset_t timePos_ = 0;
};

#endif // SREMOVESAMPLEACTION_H
