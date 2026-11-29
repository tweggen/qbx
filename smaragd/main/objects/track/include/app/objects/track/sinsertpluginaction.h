#ifndef SINSERTPLUGINACTION_H
#define SINSERTPLUGINACTION_H

#include "app/actions/saction.h"
#include "app/model/sautomationlane.h"
#include <QList>
#include <QPair>
#include <QPointer>
#include <QtGlobal>
#include <vector>

namespace audio {
struct twPluginDescriptor;
}
class SObject;
class STrack;

// Action: insert a plugin at a given slot index on a track.
// Path: "/mixer/track[trackIdx]/plugins"
// Inverse: SRemovePluginAction (removes the inserted plugin)
class SInsertPluginAction : public SAction {
public:
    // trackPath: comma-separated index path from the root mixer ("0" = first
    //            track); see app/model/sobjectpath.h
    // slotIndex: -1 = append; otherwise insert at that index
    // descriptor: plugin to insert (format, uid, name, I/O layout)
    // stateBase64: OPTIONAL opaque plugin state chunk, base64 of the same bytes
    //            the project file's <state> child carries. Empty = plugin
    //            defaults. This is what makes the inverse of remove-plugin
    //            faithful (proposal 08 M5): before it existed, undoing a removal
    //            brought the slot back with DEFAULT parameters, silently
    //            discarding the user's patch.
    SInsertPluginAction(
        const QString &trackPath,
        int slotIndex,
        const audio::twPluginDescriptor &descriptor,
        const QString &stateBase64 = QString(),
        quint64 slotId = 0
    );
    ~SInsertPluginAction() override;

    QString name() const override { return QStringLiteral("insert-plugin"); }
    SApplyResult apply(SProject *project) override;
    void writeXml(QDomElement &elem) const override;
    bool readXml(const QDomElement &elem, int version) override;

    // THE SLOT'S MODEL CHILDREN (QBX-254; objects/track inv. on model
    // children): set only on the inverse of a remove-plugin whose slot held
    // SObject children through its SLink loop -- NassauDigital's program is
    // one. The undo re-creates a NEW slot object, and a model child is in
    // neither the descriptor nor the state blob, so without this the restored
    // slot came back without it. The children are carried by OBJECT and PINNED
    // (addRef) for this action's lifetime: qbx's history keeps ONE inverse for
    // every undo and redoes by re-running the forward remove-plugin, so the
    // same objects must survive every redo's removal. Re-adopted, in order,
    // BEFORE the link is parented, so the child-adopted hook binds them before
    // the instances exist. Live state, NOT serialized -- like the slot id's
    // object identity, it has no XML spelling.
    void setModelChildren(const QList<SObject *> &children);

    // THE SIDECHAIN of the slot this re-creates (proposal 55 M4, T5): set only
    // on the inverse of a remove-plugin whose slot was keyed, so the undo
    // brings the key back with the slot. The source is held by OBJECT (a lane
    // removed meanwhile is alive on the undo stack and no path reaches it), so
    // it is live state and NOT serialized -- a scripted insert-plugin keys a
    // slot with set-plugin-sidechain afterwards.
    void setSidechain(SObject *source, bool preFader);

    // THE SLOT'S PARAMETER AUTOMATION (QBX-327): set only on the inverse of a
    // remove-plugin. A `param:` lane is OWNER-HELD on the slot (model/
    // sobject.h, design 3.3) and is in neither the descriptor nor the state
    // blob, so the NEW slot the undo builds came back unautomated. Unlike the
    // model children these are VALUES -- target, recovery name, mode and the
    // point table -- copied out of the dying slot here, so nothing needs a pin
    // and nothing is shared with the slot they came from: each undo writes a
    // fresh lane onto the slot it builds, BEFORE the link is parented, which
    // is the load path's order (setChannelCount() pushes them to the
    // processor). Live state, NOT serialized, like the model children.
    void setAutomationLanes(const QList<SAutomationLane *> &lanes);

    // ...and the ARRANGER ROWS that showed them (STrack::shownAutomation_,
    // keyed by slot index): the removal drops a removed slot's rows
    // (STrack::remapShownLaneSlots_), so the undo puts each back at the
    // position it held in the track's list, under the index the slot lands at.
    // Called BEFORE the slot is unlinked: it reads `slotIndex`'s rows from
    // `track`'s list as the removal finds it.
    void setShownRowsOf(const STrack &track, int slotIndex);

private:
    QString trackPath_;
    int slotIndex_;
    QString format_;
    QString uid_;
    QString pluginName_;
    QString vendor_;
    // The module file. Without it a format="clap" descriptor cannot be
    // instantiated at all — the registry loads the DSO by path — so an action
    // script (and undo of a remove) had no way to name a real plugin. A
    // RELATIVE path resolves against the project's sample base dir (the .qxa's
    // own directory) and then against the application directory, which is what
    // lets a test case reference the in-repo twtestclap fixture without knowing
    // the build layout.
    QString path_;
    uint16_t nIn_, nOut_;
    // Tri-state, because a hand-written .qxa may legitimately omit it: 1/0 are
    // an explicit claim, -1 means "ask the registry" (which is how the built-in
    // `tw.native.303` works with no attribute at all). Written only when TRUE,
    // so every pre-P3b script re-serializes byte-identically.
    int isInstrument_ = -1;
    // Base64 of the opaque plugin state chunk; empty when the slot should come
    // up with plugin defaults. Written as the optional `state` attribute.
    QString state_;
    // The slot's stable id (proposal 55 D8). Non-zero only on the inverse of a
    // remove-plugin whose slot a return track named: the undo must bring the
    // slot back under the SAME id, or every return of it silently unroutes
    // (T5). Written only when non-zero.
    quint64 slotId_ = 0;
    // See setModelChildren(). Each non-null entry holds one reference.
    QList<QPointer<SObject>> modelChildren_;

    // See setAutomationLanes().
    struct CarriedLane {
        QString                       target;
        QString                       paramName;
        SAutomationMode               mode = SAutomationMode::Trim;
        std::vector<SAutomationPoint> points;
    };
    std::vector<CarriedLane> lanes_;
    // See setShownRowsOf(): each row's target and its position in the list.
    QList<QPair<int, QString>> shownRows_;

    // See setSidechain().
    bool              scSet_ = false;
    QPointer<SObject> scSource_;
    bool              scPre_ = true;
};

#endif // SINSERTPLUGINACTION_H
