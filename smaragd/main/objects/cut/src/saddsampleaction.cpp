#include "app/objects/cut/saddsampleaction.h"
#include "app/model/splacements.h"
#include "app/model/sobjectpath.h"
#include "app/objects/cut/sremovesampleaction.h"
#include "app/model/sproject.h"
#include "app/actions/sactionregistry.h"
#include "app/objects/cut/scut.h"
#include "app/model/slink.h"
#include "app/model/sexternfile.h"
#include "tw/core/twlog.h"
#include "tw/core/twfraction.h"
#include <QDomElement>

SAddSampleAction::SAddSampleAction(const QList<int> &trackPath, const QString &filePath,
                                   offset_t timePos, int restoreAtIndex)
    : trackPath_(trackPath), filePath_(filePath), timePos_(timePos),
      restoreAtIndex_(restoreAtIndex)
{
}

SAddSampleAction::SAddSampleAction(const QList<int> &trackPath, const QString &filePath,
                                   offset_t timePos,
                                   const Fraction &srcStart, length_t cutDuration,
                                   length_t loopLength, const twGrainParams &grain,
                                   int restoreAtIndex)
    : trackPath_(trackPath), filePath_(filePath), timePos_(timePos),
      hasWindow_(true), srcStart_(srcStart), cutDuration_(cutDuration),
      loopLength_(loopLength), grain_(grain), restoreAtIndex_(restoreAtIndex)
{
}

SApplyResult SAddSampleAction::apply(SProject *project)
{
    if (!project) {
        return {false, nullptr};
    }

    // The addressed root (proposal 09 D21): whatever qualifier the trackPath
    // carried, else the `arrangement` attribute, else the master.
    SObject *root = splacements::rootNamed( project, pathRoot_ );
    if (!root || !root->isPathContainer()) {
        return {false, nullptr};
    }

    // Get the lane. Path-addressed, so a track nested inside a folder track
    // resolves as readily as a top-level one.
    SObject *track = splacements::placementLaneAt( root, trackPath_, "add-sample" );
    if (!track) {
        return {false, nullptr};
    }

    // Link to the file.
    QString mutablePath = filePath_;
    SLink *wavLink = project->linkToFile(mutablePath);
    if (!wavLink && vaultRef_.isValid()) {
        // A vault placement whose local path went away: the identity is the
        // hash, so ask the index where the bytes are now (never by name).
        const svaultref::Resolution r = svaultref::resolve(vaultRef_);
        if (!r.path.isEmpty()) {
            mutablePath = r.path;
            wavLink = project->linkToFile(mutablePath);
        } else {
            TW_LOGW("cut", "add-sample: vault item %s cannot be placed: %s",
                    vaultRef_.label().toUtf8().constData(),
                    r.why.toUtf8().constData());
        }
    }
    if (!wavLink) {
        return {false, nullptr};
    }
    if (vaultRef_.isValid()) {
        if (SExternFile *xf = qobject_cast<SExternFile *>(&wavLink->getSObject()))
            xf->setVaultRef(vaultRef_);
    }

    // Create a cut over the WAV. The cut makes its own content link; the
    // temporary from linkToFile() is deleted AFTER the cut exists, so the
    // wave's refcount never touches zero in between.
    SCut *cut = new SCut(project, wavLink->getSObject());
    delete wavLink;
    if (!cut) {
        return {false, nullptr};
    }

    // Restore the exact window when we were given one (undo of a deletion).
    // Same order as the clone path in SDuplicateClipAction: grain params RAW
    // first — setPitchCents()/setGrainParams() would preserve-span-rescale and
    // move the window we are about to set — then one setWindow() to publish and
    // rebuild the chain once.
    if (hasWindow_) {
        cut->setGrainParamsRaw(grain_);
        cut->setWindow(srcStart_, ClipLen(cutDuration_),
                       WarpedLen(loopLength_), grain_.stretch);
    }

    // Create a new link from the cut. IMPORTANT: construct with NULL parent,
    // then setParent after construction to avoid triggering childEvent during init.
    SLink *cutLink = new SLink(*cut, NULL);
    if (!cutLink) {
        return {false, nullptr};
    }

    // Set the start time.
    cutLink->setStartTime(timePos_);

    // Now parent the link to the track (safe: SLink is fully constructed).
    cutLink->setParent(track);

    // QBX-149: put the clip back where it WAS, not merely back. Appending
    // leaves every stored positional clip index meaning a different clip, so a
    // redo of the delete this action inverts would destroy the wrong one.
    // moveChildToIndex is a plain move of the explicit childOrder_ list --
    // parentage and refcounts untouched, no childObject signals -- and it
    // clamps, so a stale index cannot put the clip somewhere illegal.
    if( restoreAtIndex_ >= 0 ) {
        track->moveChildToIndex( track->childCount() - 1,
                                      restoreAtIndex_ );
    }

    // Find the newly created clip in the track's children to get its index.
    int clipIndex = track->indexOfChild(cutLink);
    if (clipIndex < 0) {
        return {false, nullptr};
    }

    // Return inverse: remove the sample at the same position
    SRemoveSampleAction *inverse = new SRemoveSampleAction(trackPath_, clipIndex, filePath_, timePos_);
    return {true, inverse};
}

void SAddSampleAction::writeXml(QDomElement &elem) const
{
    // QUALIFIED, so the root survives a round trip: qualifiedToString("", idx)
    // is the bare path, so a master-rooted add-sample serializes exactly as
    // it always did and every golden is byte-unchanged (QBX-249).
    elem.setAttribute("trackPath",
                      strackpath::qualifiedToString(pathRoot_, trackPath_));
    elem.setAttribute("filePath", filePath_);
    elem.setAttribute("timePos", QString::fromStdString(Fraction(timePos_, 1).toString()));
    // Window attributes are written ONLY for the windowed form, so a plain
    // add-sample serializes exactly as it always did.
    if (hasWindow_) {
        elem.setAttribute("srcStart", QString::fromStdString(srcStart_.toString()));
        elem.setAttribute("cutDuration", QString::fromStdString(Fraction(cutDuration_, 1).toString()));
        elem.setAttribute("loopLength", QString::fromStdString(Fraction(loopLength_, 1).toString()));
        elem.setAttribute("stretch", QString::fromStdString(grain_.stretch.toString()));
        elem.setAttribute("pitchCents", grain_.pitchCents);
        elem.setAttribute("grainSize", QString::number((qulonglong)grain_.grainSize));
        elem.setAttribute("crossfade", QString::number((qulonglong)grain_.crossfade));
    }
    // Written only when SET, so a plain add-sample and every existing .qxa and
    // golden serialize byte-identically (QBX-149). It is only ever non-default
    // on a live inverse, which is never read back from XML -- but a
    // half-serialized action is a trap for the next reader, so it round-trips.
    if (restoreAtIndex_ >= 0) {
        elem.setAttribute("restoreAtIndex", restoreAtIndex_);
    }
    // Plan 59 V2: only for a vault placement, so every other add-sample
    // serializes as it always did.
    if (!vaultRef_.hash.isEmpty()) {
        elem.setAttribute("vaultHash", vaultRef_.hash);
        if (vaultRef_.size >= 0) elem.setAttribute("vaultSize", QString::number(vaultRef_.size));
        if (!vaultRef_.name.isEmpty()) elem.setAttribute("vaultName", vaultRef_.name);
        if (!vaultRef_.hint.isEmpty()) elem.setAttribute("vaultHint", vaultRef_.hint);
        if (!vaultRef_.vault.isEmpty()) elem.setAttribute("vaultId", vaultRef_.vault);
    }
}

bool SAddSampleAction::readXml(const QDomElement &elem, int /*version*/)
{
    restoreAtIndex_ = elem.hasAttribute("restoreAtIndex")
                          ? elem.attribute("restoreAtIndex").toInt()
                          : -1;
    // Sniff the spelling rather than key off formatVersion(): pre-existing .qxa
    // scripts carry no version attribute, and `trackIndex` is exactly a
    // one-element path.
    if (elem.hasAttribute("trackPath")) {
        // A qualified spelling ("Drums:0,1") carries its own root; a bare
        // "0,1" still means the master, which is what keeps every existing
        // case unchanged.
        // parseInto() is what SETS pathRoot_ from a qualified text path, and
        // it leaves a root a caller already stamped alone (first root wins).
        trackPath_ = strackpath::parseInto( pathRoot_,
                                            elem.attribute("trackPath") );
    } else {
        trackPath_ = QList<int>{ elem.attribute("trackIndex", "0").toInt() };
    }
    // The index spelling has no place to put a qualifier, so it takes one as
    // its own attribute.
    if (pathRoot_.isEmpty()) {
        const QString arrangement = elem.attribute("arrangement");
        if (!arrangement.isEmpty()) setPathRoot(arrangement);
    }
    filePath_ = elem.attribute("filePath", "");
    vaultRef_ = SVaultRef();
    if (elem.hasAttribute("vaultHash")) {
        vaultRef_.hash  = elem.attribute("vaultHash");
        vaultRef_.size  = elem.attribute("vaultSize", "-1").toLongLong();
        vaultRef_.name  = elem.attribute("vaultName");
        vaultRef_.hint  = elem.attribute("vaultHint");
        vaultRef_.vault = elem.attribute("vaultId");
    }
    // Preserve precision for large offset_t values by checking denominator
    Fraction frac = parseFractionOrDouble(elem.attribute("timePos", "0").toStdString());
    if (frac.denominator == 1) {
        timePos_ = frac.numerator;  // Exact integer conversion
    } else {
        timePos_ = (offset_t)frac.toDouble();  // Fallback for fractional times
    }

    // A cutDuration is what makes this the windowed form; without it we wrap
    // the whole wave, which is every pre-existing <add-sample/>.
    hasWindow_ = elem.hasAttribute("cutDuration");
    if (hasWindow_) {
        srcStart_ = parseFractionOrDouble(elem.attribute("srcStart", "0").toStdString());
        cutDuration_ = (length_t)parseFractionOrDouble(
            elem.attribute("cutDuration", "0").toStdString()).toDouble();
        loopLength_ = (length_t)parseFractionOrDouble(
            elem.attribute("loopLength", "0").toStdString()).toDouble();
        grain_.stretch = parseFractionOrDouble(elem.attribute("stretch", "1").toStdString());
        grain_.pitchCents = elem.attribute("pitchCents", "0").toDouble();
        grain_.grainSize = (length_t)elem.attribute("grainSize", "2048").toLongLong();
        grain_.crossfade = (length_t)elem.attribute("crossfade", "512").toLongLong();
    }
    return true;
}

static const bool s_reg_addsample = (
    SActionRegistry::instance().registerType(
        QStringLiteral("add-sample"),
        []{ return new SAddSampleAction; }
    ), true
);
