#ifndef SRESTOREPINNEDCLIPACTION_H
#define SRESTOREPINNEDCLIPACTION_H

#include "app/actions/saction.h"
#include "app/model/slink.h"
#include "tw/core/twfraction.h"
#include "tw/graph/tw303aenv.h"
#include <QList>

class SObject;

/**
 * The inverse of deleting a clip whose content nothing can rebuild from
 * parameters (QBX-146 step a, plan/proposed/52).
 *
 * THE NAME SAYS "PINNED", NOT "TAKE COLUMN" (QBX-205). It restores whatever
 * `remove-sample` PINNED, which since QBX-202 is every content that verb is
 * not asked to rebuild from parameters -- a MIDI clip's SMidiSequence above
 * all -- because re-linking the same object needs to know nothing about what
 * the object is. It was called `restore-take-column` until QBX-205, from the
 * one shape it could reach when QBX-146 wrote it, and that name then read as
 * a limit the code no longer had.
 *
 * The rename cost nothing to the outside, which is worth recording so the
 * next person does not go looking for the compatibility seam: this action is
 * LIVE-ONLY and registered NOWHERE, so the string reaches no `.qxa`, no saved
 * project and no golden, and `action_roundtrip_test` (which enumerates the
 * registry) never sees it. It is constructed in exactly one place,
 * `SRemoveSampleAction::apply`, and its name is read only by logs.
 *
 * `restore-pinned-clip` is deliberately parallel to `restore-container-clip`,
 * because the pair is the real distinction: this one restores the SAME object
 * from a pin, that one REBUILDS a clip from a container recipe.
 *
 * It restores the clip by RE-LINKING THE VERY OBJECT that was deleted, which
 * this action keeps alive with its own addRef() pin. That is the whole point:
 * a column carries N takes with their own windows, fades, names, pan and
 * automation, an active take index, and a comp map -- and on the wrapped shape
 * a wrapper whose own automation, volume, fade and pan are what the mix reads.
 * Rebuilding that from a captured parameter list drops whatever the list
 * forgot, which is exactly how SAddSampleAction once restored "a full-length
 * unedited clip... silently, with no dialog to notice". Identity preserves
 * every field, including ones nobody has thought of yet.
 *
 * THIS ACTION OWNS THE PIN (QBX-173). Its constructor addRef()s the object and
 * its destructor releases the reference if `apply()` has not already handed it
 * to the re-made link. `SRemoveSampleAction::apply` constructs it BEFORE it
 * deletes the clip's link, so the object's count never reaches zero, and keeps
 * nothing of its own afterwards: the forward may die the moment it returns.
 *
 * It used to BORROW the pin, through `SRemoveSampleAction *owner_` ("holds the
 * pin; borrowed"), on the SRemoveTrackAction / SRestoreTrackAction pattern.
 * That was safe only while something kept the forward alive as long as this
 * inverse -- true of the undo command, which owns both halves, and false of a
 * composite built on the stack, whose destructor deletes its children when
 * `apply()` returns. The first planner to put `remove-sample` in such a
 * composite (QBX-172's `replace`) read the dead action on the first undo:
 * a SIGBUS in `rec_replace_cells`, worked around by holding the plan until
 * this change made the plan's lifetime irrelevant.
 *
 * WHO RELEASES IT, in every path: `apply()` after a successful re-link (the
 * lane's link holds the object from then on); the destructor otherwise --
 * which covers an undo command discarded while undo is pending, a lane that
 * is gone (the content is kept until the inverse dies, never released early),
 * and the case where `remove-sample` is itself an inverse: `add-sample`'s
 * undo applies it, and `SActionHistory::submit(…, true)` deletes the
 * `restore-pinned-clip` that apply returns, so the removed clip is collected
 * then instead of being kept alive by the forward until its next redo.
 *
 * LIVE-ONLY. It carries a live SObject, which no XML can express; writeXml is
 * empty and readXml returns false, exactly as SRestoreContainerClipAction is.
 * The FORWARD stays serializable, just as remove-track does while
 * restore-track does not.
 */
class SRestorePinnedClipAction : public SAction {
public:
    /**
     * THE LINK'S OWN FIELDS, which the pin does NOT carry (QBX-202).
     *
     * The pin preserves the CONTENT by identity, but the SLink is destroyed
     * and this inverse builds a new one -- so everything stored on the
     * placement rather than on the object would be born at its default:
     * `timebase_`, `startTicks_` and `eventChannelOverride_`. A fresh link
     * reads its timebase from SLink::defaultTimebaseFor(), so a MIDI clip
     * switched to the TIME timebase came back on beats, and a placement
     * channel remap came back as-authored. Captured by the forward as the
     * link's own types -- rounding startTicks through an integer would move a
     * beats-timebase clip on every undo, which is why merge-columns' Operand
     * keeps a Fraction too.
     */
    struct LinkFields {
        SLink::Timebase timebase = SLink::Timebase::Time;
        Fraction        startTicks{ 0 };
        int             eventChannelOverride = -1;
    };

    SRestorePinnedClipAction() = default;
    /** addRef()s `held` -- see the header. `held` must not be null. */
    SRestorePinnedClipAction( SObject *held,
                              const LinkFields &linkFields,
                              const QList<int> &lanePath,
                              offset_t timePos,
                              int restoreAtIndex );
    ~SRestorePinnedClipAction() override;

    // Holding a refcount pin makes this action non-copyable: a copy would
    // release the same reference twice.
    SRestorePinnedClipAction( const SRestorePinnedClipAction & ) = delete;
    SRestorePinnedClipAction &operator=( const SRestorePinnedClipAction & ) = delete;

    QString name() const override
        { return QStringLiteral("restore-pinned-clip"); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    void releaseHeld();

    SObject   *held_ = nullptr;      // the deleted clip's object, kept alive...
    bool       holdsRef_ = false;    // ...by this action's own reference
    LinkFields linkFields_;          // what the deleted LINK itself carried
    QList<int> lanePath_;
    offset_t   timePos_ = 0;
    // Where in the lane's child order the clip came from (QBX-149): an inverse
    // owes child order back, or a redo of the delete resolves the same
    // positional index to a different clip.
    int        restoreAtIndex_ = -1;
};

#endif // SRESTOREPINNEDCLIPACTION_H
