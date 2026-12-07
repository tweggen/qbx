#include "app/objects/track/sinsertpluginaction.h"
#include "app/model/splacements.h"
#include "app/objects/track/sremovepluginaction.h"
#include "app/model/sproject.h"
#include "app/model/sobject.h"
#include "app/objects/track/strack.h"
#include "app/objects/track/spluginchain.h"
#include "app/objects/track/spluginslot.h"
#include "app/objects/track/strackpath.h"
#include "tw/plugins/twplugindescriptor.h"
#include "app/actions/sactionregistry.h"
#include <QDebug>
#include <QByteArray>
#include <QDomElement>
#include <QString>
#include <cstdint>
#include <vector>

SInsertPluginAction::SInsertPluginAction(
    const QString &trackPath,
    int slotIndex,
    const audio::twPluginDescriptor &descriptor,
    const QString &stateBase64,
    quint64 slotId
)
    : trackPath_(trackPath),
      slotIndex_(slotIndex),
      format_(QString::fromStdString(descriptor.format)),
      uid_(QString::fromStdString(descriptor.uid)),
      pluginName_(QString::fromStdString(descriptor.name)),
      vendor_(QString::fromStdString(descriptor.vendor)),
      path_(QString::fromStdString(descriptor.path)),
      nIn_(descriptor.io.audioInputs),
      nOut_(descriptor.io.audioOutputs),
      isInstrument_(descriptor.isInstrument ? 1 : -1),
      state_(stateBase64),
      slotId_(slotId)
{
}

SInsertPluginAction::~SInsertPluginAction()
{
    for (const QPointer<SObject> &c : modelChildren_)
        if (c) c->removeRef();
}

void SInsertPluginAction::setModelChildren(const QList<SObject *> &children)
{
    for (const QPointer<SObject> &c : modelChildren_)
        if (c) c->removeRef();
    modelChildren_.clear();
    for (SObject *c : children) {
        if (!c) continue;
        c->addRef();
        modelChildren_.append(QPointer<SObject>(c));
    }
}

void SInsertPluginAction::setSidechain(SObject *source, bool preFader)
{
    scSet_    = true;
    scSource_ = source;
    scPre_    = preFader;
}

void SInsertPluginAction::setAutomationLanes(const QList<SAutomationLane *> &lanes)
{
    lanes_.clear();
    for (const SAutomationLane *l : lanes) {
        if (!l) continue;
        CarriedLane c;
        c.target    = l->target();
        c.paramName = l->paramName();
        c.mode      = l->mode();
        c.points    = l->points();
        lanes_.push_back(std::move(c));
    }
}

void SInsertPluginAction::setShownRowsOf(const STrack &track, int slotIndex)
{
    shownRows_.clear();
    const QList<STrack::ShownAutomationLane> &rows = track.shownAutomationLanes();
    for (int i = 0; i < rows.size(); ++i)
        if (rows[i].slotIndex == slotIndex && slotIndex >= 0)
            shownRows_.append(qMakePair(i, rows[i].target));
}

// Module-path resolution lives on SPluginSlot (M4): the LOAD path needs exactly
// the same rule, and a second copy here is how the two would drift.
SApplyResult SInsertPluginAction::apply(SProject *project)
{
    if (!project) {
        return {false, nullptr};
    }

    // Parse the track path (format: "/mixer/N" where N is track index)
    auto path = strackpath::parseInto( pathRoot_, trackPath_ );
    // THE ARRANGEMENT QUALIFIER IS HONOURED, and it was not until proposal 45
    // M2. `parseInto` peels a "Name:" qualifier into pathRoot_ and this then
    // resolved against project->masterRoot() -- THE DEFAULT ROOT --
    // unconditionally, so `trackPath="Drums:0"` silently edited the DEFAULT
    // arrangement's track 0. That is the "resolved against the wrong root
    // SUCCEEDS" class sobjectpath.h's own comment warns about: no error, no
    // log line, the wrong object edited. splacements::rootNamed() is what
    // set-track-volume has always used.
    SObject *root = splacements::rootNamed( project, pathRoot_ );
    // ...and the resolve goes through laneBySpec since proposal 45 M7 (AC7.2),
    // which does the same peel-and-resolve and additionally understands
    // `$send:<name>` -- a spelling the pure string parser cannot finish,
    // because a name maps to a sentinel only against a particular root and
    // readXml has no project. `path` above stays the parsed form for the
    // messages below; the OBJECT comes from here.
    SObject *trackObj = splacements::laneBySpec( project, trackPath_, pathRoot_ );
    STrack *track = dynamic_cast<STrack*>(trackObj);
    if (!track) {
        return {false, nullptr};
    }

    // Get the plugin chain
    SPluginChain *chain = track->getPluginChain();
    if (!chain) {
        return {false, nullptr};
    }

    // Reconstruct the descriptor
    audio::twPluginDescriptor desc;
    desc.format = format_.toStdString();
    desc.uid = uid_.toStdString();
    desc.name = pluginName_.toStdString();
    desc.vendor = vendor_.toStdString();
    // The path is stored AS THE CALLER GAVE IT (typically relative, e.g. the
    // in-repo "twtestclap.clap"): the slot resolves it for instantiation but
    // serializes the raw form, which is what keeps a saved project portable.
    desc.path = path_.toStdString();
    desc.io = {static_cast<std::uint16_t>(nIn_), static_cast<std::uint16_t>(nOut_)};

    // IS IT AN INSTRUMENT (design D3)? The flag decides where the slot lands and
    // whether a second one is refused, so it must survive the trip through the
    // action — reconstructing the descriptor without it made every inserted
    // instrument look like an effect and left the event feed unwired.
    //
    // An explicit attribute wins. Without one we ask the registry, which is what
    // makes `insert-plugin uid='tw.native.303'` work in a hand-written script
    // with no extra ceremony: the built-ins are always there. A module that was
    // never scanned (the in-repo CLAP/VST3 fixtures are inserted by path, not
    // found by a scan) has to say so.
    if (isInstrument_ >= 0) {
        desc.isInstrument = (isInstrument_ == 1);
    } else {
        audio::twPluginDescriptor known;
        if (audio::pluginRegistry().findByUid(desc.format, desc.uid, known))
            desc.isInstrument = known.isInstrument;
    }

    // AC5.3 / D6: NO INSTRUMENT ON A SYSTEM LANE. An ordinary EFFECT is
    // accepted and is the whole point of the master chain (M3's master insert
    // is one), so the refusal is on the instrument flag and nothing else --
    // which is why it sits here, after desc.isInstrument has been settled,
    // rather than beside the resolve.
    //
    // The reason is the same one that makes set-track-midi-output pointless
    // here: an instrument is driven by STrack::eventFeed(), which merges a
    // lane's OWN clip set with the children that bubble events up, and a
    // system lane carries no clips (D6). An instrument in master slot 0 would
    // be prepared, activated, chased and reset for every page, forever, for a
    // feed that is empty by construction -- and it would sit in FRONT of the
    // master insert chain, so the one slot a user actually wants there moves.
    if( desc.isInstrument
        && splacements::refuseSystemLane( track, "insert-plugin (instrument)" ) ) {
        return SApplyResult::refused(
            splacements::systemLaneRefusal( track, "put an instrument on" ) );
    }

    // ONE INSTRUMENT PER TRACK, ALWAYS SLOT 0 (D3). A second is REFUSED rather
    // than appended: there is one event feed per track, so a second instrument
    // would either duplicate every note or silently take none.
    if (desc.isInstrument && track->instrumentSlot()) {
        qWarning() << "insert-plugin: track" << trackPath_
                   << "already has an instrument in slot 0; refusing"
                   << QString::fromStdString(desc.uid);
        return {false, nullptr};
    }

    // Create the slot
    SPluginSlot *slot = new SPluginSlot(project, desc);
    slot->setSName(pluginName_);
    // Proposal 55 T5: BEFORE the link is parented, because parenting is what
    // fires slotInserted and the routing pass that re-finds this slot by id.
    if (slotId_ != 0) slot->setSlotId(slotId_);
    // Proposal 55 M4 (T5): the key comes back with the slot -- set BEFORE the
    // link is parented, so the routing pass slotInserted asks for wires it.
    if (scSet_) slot->setSidechain(scSource_.data(), scPre_);

    // The state chunk goes in BEFORE the link is parented. setParent() is what
    // fires slotInserted -> STrack::onPluginSlotInserted -> setChannelCount(),
    // which is the moment the plugin instances are created; restoreState() on a
    // slot with no processor yet stores the blob, and ensureChannels() replays
    // it onto every instance as they appear. That is exactly the project-load ordering,
    // so undo-of-a-removal and a file load take the same path.
    if (!state_.isEmpty()) {
        const QByteArray decoded = QByteArray::fromBase64(state_.toLatin1());
        std::vector<std::uint8_t> blob(decoded.begin(), decoded.end());
        slot->restoreState(blob);
    }

    // QBX-254: the removed slot's model children come back with it, in their
    // order, BEFORE the link is parented -- adoptChild() hands each to the
    // child-adopted hook, which binds it while the slot has no instances yet,
    // exactly as a file load attaches a slot's <SLink> children.
    for (const QPointer<SObject> &c : modelChildren_)
        if (c) slot->adoptChild(*c);

    // QBX-327: the removed slot's automation comes back with it, BEFORE the
    // link is parented -- the load path's order: lanes first, then
    // setChannelCount() (from slotInserted, and again below) pushes them to
    // the processor it creates.
    for (const CarriedLane &c : lanes_) {
        SAutomationLane *l = slot->ensureAutomationLane(c.target);
        if (!l) continue;
        l->setParamName(c.paramName);
        l->setMode(c.mode);
        l->setPoints(c.points);
    }

    // Add to chain
    // IMPORTANT: SLink must be constructed with parent=NULL, then setParent() called after.
    // This avoids triggering childEvent() during construction on an incompletely-initialized object.
    SLink *link = new SLink(*slot, nullptr);
    int landingIndex = chain->childCount();
    int actualIndex = (slotIndex_ < 0 || slotIndex_ > landingIndex) ? landingIndex : slotIndex_;
    if (desc.isInstrument) {
        // The instrument is slot 0 by construction, whatever the caller asked
        // for: "an instrument is a slot with a role" only works while the role
        // and the position agree (D3).
        actualIndex = 0;
    } else if (actualIndex == 0 && track->instrumentSlot()) {
        // ...and nothing may land in front of it. Same rule reorder-plugin
        // enforces; here it is a clamp rather than a refusal, because the
        // caller asked for "first effect" and that is slot 1.
        actualIndex = 1;
    }

    // Set the Qt parent (this triggers childEvent and registers in chain's childOrder_)
    link->setParent(chain);

    if (actualIndex != landingIndex) {
        // reorderSlot(), NOT moveChildToIndex(): setParent() above APPENDED the
        // tap to every twPluginChain, so moving the link in childOrder_ alone
        // would leave the DSP order as the append order. Inserting a plugin
        // anywhere but the end then desynced model and audio immediately.
        chain->reorderSlot(landingIndex, actualIndex);
    }

    // The channel-mismatch mapping (proposal 08 §Layer 3) is chosen from the
    // track's CHANNEL count — so the slot has to learn it before its insert is
    // built. The slotInserted signal above already did this for the normal
    // path; doing it again is idempotent and covers a track whose width moved.
    slot->setChannelCount(track->getChannels());

    // QBX-327: ...and the arranger rows that showed them, AFTER the link is
    // in place, because slotInserted renumbers the list for the new index.
    // Each goes back to the position it held, so the rows read as they did.
    if (!shownRows_.isEmpty()) {
        QList<STrack::ShownAutomationLane> rows = track->shownAutomationLanes();
        for (const QPair<int, QString> &r : shownRows_) {
            STrack::ShownAutomationLane l;
            l.target    = r.second;
            l.slotIndex = actualIndex;
            if (rows.contains(l)) continue;
            rows.insert(qBound(0, r.first, int(rows.size())), l);
        }
        track->setShownAutomationLanes(rows);
    }

    // Create inverse action
    SAction *inverse = new SRemovePluginAction(trackPath_, actualIndex);

    return {true, inverse};
}

void SInsertPluginAction::writeXml(QDomElement &elem) const
{
    elem.setAttribute("trackPath", trackPath_);
    elem.setAttribute("slotIndex", slotIndex_);
    elem.setAttribute("format", format_);
    elem.setAttribute("uid", uid_);
    elem.setAttribute("name", pluginName_);
    elem.setAttribute("vendor", vendor_);
    elem.setAttribute("path", path_);
    elem.setAttribute("nIn", nIn_);
    elem.setAttribute("nOut", nOut_);
    // Only when TRUE: an omitted attribute means "ask the registry", which is
    // what every pre-P3b script relies on, and writing `false` would turn that
    // into an explicit claim.
    if (isInstrument_ == 1) {
        elem.setAttribute("isInstrument", "true");
    }
    // Optional: omitted (not written empty) so every pre-M5 action script and
    // every hand-written .qxa stays byte-identical when re-serialized.
    if (!state_.isEmpty()) {
        elem.setAttribute("state", state_);
    }
    if (slotId_ != 0) {
        elem.setAttribute("slotId", QString::number(slotId_));
    }
}

bool SInsertPluginAction::readXml(const QDomElement &elem, int /*version*/)
{
    trackPath_ = elem.attribute("trackPath");
    slotIndex_ = elem.attribute("slotIndex", "0").toInt();
    format_ = elem.attribute("format");
    uid_ = elem.attribute("uid");
    pluginName_ = elem.attribute("name");
    vendor_ = elem.attribute("vendor");
    path_ = elem.attribute("path");
    nIn_ = elem.attribute("nIn", "0").toUInt();
    nOut_ = elem.attribute("nOut", "0").toUInt();
    if (elem.hasAttribute("isInstrument")) {
        const QString v = elem.attribute("isInstrument");
        isInstrument_ = (v == "true" || v == "1") ? 1 : 0;
    } else {
        isInstrument_ = -1;
    }
    state_ = elem.attribute("state");
    slotId_ = elem.attribute("slotId", "0").toULongLong();
    return true;
}

// Register the action type
namespace {
    const bool _reg = (
        SActionRegistry::instance().registerType(
            QStringLiteral("insert-plugin"),
            []{ return new SInsertPluginAction("", -1,
                audio::twPluginDescriptor{}); }
        ), true
    );
}
