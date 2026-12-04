#ifndef SADDSAMPLEACTION_H
#define SADDSAMPLEACTION_H

#include "app/actions/saction.h"
#include "app/model/svaultref.h"
#include "tw/graph/tw303aenv.h"
#include "tw/core/twfraction.h"
#include "tw/sources/twgrainparams.h"
#include <QList>

class QString;

// Action: add a sample to a track at a given time position.
// Inverse: removes the sample (SRemoveSampleAction).
//
// Two forms:
//   - the plain one wraps the WHOLE wave in a default cut. That is what the
//     <add-sample/> verb and dropping a file on the timeline do.
//   - the windowed one restores an EXACT clip — slip anchor, trim, loop and
//     grain params — and is what SRemoveSampleAction hands back as its
//     inverse. Without it, undoing the deletion of an edited clip silently
//     returned a full-length unedited one, because apply() built a default cut
//     and nothing else.
//
// The lane is addressed by an index-path from the root mixer ({2} = the 3rd
// top-level track, {0,1} = the 2nd child of the 1st), matching
// SRemoveSampleAction — undoing the deletion of a clip on a NESTED (grouped)
// track has to be able to name that lane. The legacy `trackIndex` attribute is
// still ACCEPTED on read so existing .qxa scripts keep working.
class SAddSampleAction : public SAction {
public:
    SAddSampleAction() = default;
    SAddSampleAction(const QList<int> &trackPath, const QString &filePath,
                     offset_t timePos, int restoreAtIndex = -1);
    SAddSampleAction(const QList<int> &trackPath, const QString &filePath,
                     offset_t timePos,
                     const Fraction &srcStart, length_t cutDuration,
                     length_t loopLength, const twGrainParams &grain,
                     int restoreAtIndex = -1);

    QString name() const override { return QStringLiteral("add-sample"); }
    SApplyResult apply(SProject *project) override;
    void writeXml(QDomElement &elem) const override;
    bool readXml(const QDomElement &elem, int version) override;

    // A VAULT PLACEMENT (plan 59 V2, QBX-359). `filePath` is still the LOCAL
    // path the reference resolved to (placement is add-sample over a local
    // path, §3.7); the wave it links is stamped with `ref`, so it is saved as
    // the reference and never as that path. When the path no longer links (the
    // item moved inside the vault since), the reference is resolved again by
    // hash. Carried by remove-sample's inverse, so an undone and redone vault
    // placement is a vault placement still. Written as vaultHash, vaultSize,
    // vaultName, vaultHint and vaultId, only when set.
    void setVaultRef(const SVaultRef &ref) { vaultRef_ = ref; }
    const SVaultRef &vaultRef() const { return vaultRef_; }

private:
    QList<int> trackPath_ = { 0 };
    // THE ROOT trackPath_ IS RELATIVE TO IS SAction::pathRoot_: empty == the
    // master, a name == that arrangement (proposal 09 D21). It is parsed out
    // of a qualified trackPath ("Drums:0") by parseInto(), or taken from the
    // `arrangement` attribute when the legacy trackIndex spelling is used.
    //
    // IT USED TO BE A PRIVATE arrangement_ HERE, and that cost two things
    // (QBX-249). applyPropagatingRoot() copied an EMPTY pathRoot() onto the
    // SRemoveSampleAction inverse, so undoing an arrangement-side add-sample
    // deleted the MASTER's clip at the same address and left the
    // arrangement's (measured). And writeXml wrote the path BARE, so the root
    // did not survive serialization at all.
    QString filePath_;
    offset_t timePos_ = 0;

    // false = wrap the whole wave. Every window attribute below is optional in
    // the XML, and absent means exactly that — so the <add-sample/> verb and
    // every existing .qxa keep their current behaviour untouched.
    bool hasWindow_ = false;
    Fraction srcStart_ = Fraction(0);
    length_t cutDuration_ = 0;
    length_t loopLength_ = 0;
    twGrainParams grain_;

    // Where in the lane's child order to put the restored clip, or -1 to
    // append (QBX-149). A clip is addressed by its POSITIONAL index, so an
    // inverse that appends leaves every stored index meaning a different clip:
    // delete the clip at index 0, undo, and the restored clip lands last, so
    // redoing `remove-sample(clipIndex=0)` deletes a DIFFERENT clip. Measured
    // before the fix: delete head, undo, redo, and the head survived while the
    // tail was destroyed.
    //
    // Position is the right thing to restore here rather than switching to
    // identity addressing: childIndex is this project's sanctioned ordering
    // key (an SObject's id is its memory address and must never order
    // anything), so the order IS part of the state an inverse owes the user.
    int restoreAtIndex_ = -1;

    SVaultRef vaultRef_;
};

#endif // SADDSAMPLEACTION_H
