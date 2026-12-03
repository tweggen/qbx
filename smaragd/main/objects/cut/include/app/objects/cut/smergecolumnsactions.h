#ifndef SMERGECOLUMNSACTIONS_H
#define SMERGECOLUMNSACTIONS_H

#include "app/actions/saction.h"
#include "tw/events/twcompmap.h"
#include "tw/graph/tw303aenv.h"
#include "tw/core/twfraction.h"
#include "app/model/slink.h"
#include <QList>
#include <QString>

class SObject;
class SClipWindow;
class STakeStack;
class SUnmergeColumnsAction;

/**
 * `merge-columns` — FOLD SEVERAL LANE CHILDREN INTO ONE UNION COLUMN
 * (plan 53 §6.1, Q14; the verb mode A needs).
 *
 * `clips="0,1;0,2;0,4"`, one lane at a time — a selection spanning lanes is
 * run once per lane by the UI. The result is ONE column at the FIRST operand's
 * child index, with extent `[min start, max end)`:
 *
 *  - every PLAIN clip becomes a take at its own extent;
 *  - every COLUMN's takes transfer at their extents shifted by
 *    `(colStart − newStart)`, and its comp map likewise;
 *  - the combined map is each operand's previous answer over its own extent,
 *    the LATER operand in the list winning where two overlap;
 *  - the active take is the last operand's active take (or the plain clip
 *    itself).
 *
 * THE WINDOWS ARE MOVED, NOT COPIED, so fades, names, volume, pan, automation
 * and the link attributes (`timebase_`, `startTicks_`, `eventChannelOverride_`)
 * travel with each take for free — the identity rule plan 52 established, and
 * the reason `stakes::moveTakeBetweenColumns` exists.
 *
 * A GAP BETWEEN OPERANDS BECOMES A SPAN NO TAKE COVERS, which under invariant
 * 1′ plays SILENCE (plan 53 §3.1 step 5) — exactly what the lane played there
 * before. That is why this verb depends on A0a: without extents a merge would
 * have to stretch some take across the gap and would change what plays.
 *
 * IT IS THE ONE VERB IN THE SET THAT REMOVES. It keeps its first operand's
 * index and removes the others, so every later child index shifts DOWN — the
 * reason `srecplan::ChildList` models an index SPACE rather than a list
 * (`objects/cut/CONTRACT.md`). Removals inside one merge are issued in
 * DESCENDING index order, so no removal invalidates an index still to be used.
 *
 * ## THE EXPLICIT EXTENT (`start=`/`length=`, plan 53 D4 (a), QBX-182)
 *
 * `length` defaults to `-1` = "the operands' union", which is what every call
 * written before P4 means and why none of them changed. A non-negative one
 * names THE COLUMN'S EXTENT OUTRIGHT, and it exists for exactly one caller:
 * mode A planning an EDIT GROUP, where every member's column must be the same
 * `[startTime, duration)` or `seditgroups::correspondingClip` cannot find the
 * twins. `C_g` is the union of the ARMED members' own `C`s, so on a member
 * holding less material than the armed lane it is WIDER than that member's
 * operands -- and the result is §4.2's union placeholder, a column whose takes
 * cover less than it does, which invariant 3′ exists to make legal.
 *
 * With an explicit extent ONE operand is accepted, because one is the common
 * case: a member holding the single clip the armed lane was played against.
 * The extent must CONTAIN every operand -- a narrower one is REFUSED rather
 * than clipped, since clipping would silently drop a take's material, and the
 * caller that wants the shorter column wants `resize-clip` on the result.
 *
 * REFUSED, AND ANNOUNCED IN EVERY CASE (a refusal that can also happen by
 * accident has to be gated on the announcement, not on the action failing):
 * fewer than two operands AND no explicit extent; an explicit extent that does
 * not contain the operands; operands on different lanes; a clip that is a lane;
 * a WRAPPED column (`SLink -> SCut -> STakeStack`, which proposal 42 M3's "no
 * column inside a column" forbids folding); a live recording; mixed content
 * kinds; and — see below — operands whose mix parameters disagree.
 *
 * ## THE PARAMETER REFUSAL (not in §6.1; see CONTRACT.md and the PR)
 *
 * §6.1 says "fades, names, volume, pan ... are properties of the window or its
 * link", and for a take that is true. But the MIX reads a placement's
 * parameters through `SClipWindow::parametersOf`, which for a DIRECT column
 * resolves to its ACTIVE TAKE — so a merged column has exactly ONE set of
 * clip parameters (gain curve, static volume, fade, pan) and the mix applies
 * them to the WHOLE column. N operands with different levels cannot all be
 * honoured, which would make the merge change what plays.
 *
 * Plan 53's own acceptance criterion for this row is that the render is
 * IDENTICAL before and after. So where identity cannot hold, this verb
 * refuses instead of quietly re-mixing the lane: every operand must agree on
 * `getVolume()` and `getPan()`, and none may carry a `cut:Gain` curve or a
 * clip fade — a curve and a fade are POSITIONAL (a fade's length is measured
 * against the clip's own end, `twClipFade::gainAt`), so even identical ones
 * would mean something different once the clip is four times longer.
 *
 * This is QBX-185 in a second place: per-take gain is applied ABOVE the
 * column, so it cannot vary per take. When QBX-185 is fixed the refusal can
 * narrow to the cases that genuinely cannot be carried.
 */
class SMergeColumnsAction : public SAction {
public:
    SMergeColumnsAction() = default;
    /**
     * `extentLen < 0` means "the operands' own union", which is every call
     * written before plan 53 P4 (QBX-182) and every hand-written `.qxa`.
     * A non-negative one is THE GROUP EXTENT `C_g` -- see the header.
     */
    explicit SMergeColumnsAction( const QList<QList<int>> &clipPaths,
                                  offset_t extentStart = 0,
                                  length_t extentLen = -1 );

    QString name() const override { return QStringLiteral( "merge-columns" ); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

    /**
     * ONE OPERAND'S RECIPE: everything `unmerge-columns` needs to put that
     * child back exactly where and as it was.
     *
     * Takes are identified by their window OBJECT, never by an index. The
     * inverse moves takes out of the merged column one at a time and every
     * removal shifts the indices above it, so an index recorded here would be
     * stale by the second move; a pointer cannot be.
     */
    struct Operand {
        bool       wasColumn  = false;
        int        origIndex  = -1;      ///< child index on the lane, pre-merge
        offset_t   origStart  = 0;       ///< its link's startTime
        length_t   origDur    = 0;       ///< its object's own duration
        // The link attributes that were on the LANE link (not on a take's).
        // Captured as the link's own types, not flattened: `startTicks_` is a
        // Fraction (exact beat position) and rounding it through an integer
        // here would move a beats-timebase clip on every undo.
        SLink::Timebase timebase = SLink::Timebase::Time;
        Fraction        startTicks;
        int             eventChannelOverride = -1;
        // PLAIN: the one window that became a take.
        // COLUMN: the windows that became takes, in the column's own take
        // order, so the inverse restores that order as well as the extents.
        QList<SObject *> takeObjects;
        QList<offset_t>  takeStarts;     ///< each take's extent start, pre-merge
        QList<length_t>  takeLens;
        // COLUMN only: the column object itself, PINNED (see the header) --
        // by this action during an apply, by `unmerge-columns` after it.
        STakeStack *column     = nullptr;
        bool        holdsColumnRef = false;
        twCompMap   columnMap;
        int         columnActive = -1;
    };

    // pathRoot() is SAction's. It used to be redeclared here over a pathRoot_
    // of this class's own, which SHADOWED the base's pair: readXml wrote ours,
    // setPathRoot() wrote the base's, and applyPropagatingRoot() read the
    // base's -- so a root stamped from outside (SEventPassVerbs::emitVerb, the
    // way objects/midi reaches this verb) was silently dropped. QBX-249.

private:
    bool hasExtent() const { return extentLen_ >= 0; }

    QList<QList<int>> clipPaths_;
    /**
     * THE COLUMN'S EXTENT WHEN THE CALLER NAMES ONE (plan 53 D4 (a)): `C_g`,
     * the group extent. `-1` = the operands' union, the pre-P4 meaning.
     */
    offset_t         extentStart_ = 0;
    length_t         extentLen_   = -1;
    /**
     * SCRATCH FOR ONE APPLY, empty between applies (QBX-173). apply() builds
     * the recipe here, pinning each operand column as it goes so a refusal
     * half-way can release what it took; on success it hands the recipe to
     * the `unmerge-columns` it returns, which takes its OWN pins, and then
     * drops these. Nothing of an application stays on this action.
     */
    QList<int>       lanePath_;
    QList<Operand>   operands_;
    void releasePins();          ///< drop the scratch recipe's column pins
};

/**
 * `unmerge-columns` — the live-only inverse of `merge-columns` (plan 53 §6.1).
 *
 * It holds the recipe and RE-LINKS THE SAME WINDOW OBJECTS, which is plan 52's
 * identity rule: a take carries its own window, fades, name, volume, pan and
 * automation, and rebuilding it from a captured list drops whatever the list
 * forgot. The forward pins nothing for the TAKES — they are children of the
 * merged column and the inverse moves them back — but it DOES pin each operand
 * COLUMN, which §6.1 says is unnecessary and the code says otherwise: an
 * `STakeStack` is an `SObject`, so it carries its own `volume`, `pan`, `muted`,
 * `solo` and `recordingChannels` (`SObject::serializeSelfAttributes`), none of
 * which is on a take or on a link. Rebuilding the column would silently drop
 * them, which is the precise failure plan 52 exists to prevent.
 *
 * It restores every original child index with `moveChildToIndex`, in ASCENDING
 * original index, so an inverse owes child ORDER back and not merely child
 * existence (QBX-149: a redo of the merge would otherwise resolve the same
 * positional index to a different clip).
 *
 * IT OWNS THE RECIPE AND THE COLUMN PINS (QBX-173). The constructor copies
 * the operands and addRef()s every operand column; the pins are released
 * after a successful apply has re-linked them, or by the destructor. Until
 * QBX-173 it read both out of the `merge-columns` action that made it, through
 * `SMergeColumnsAction *owner_` ("holds the pins; borrowed"), so it dangled as
 * soon as that action died -- which a recording plan's stack-built composite
 * does when its `apply()` returns. That is why `place-recording` and
 * `place-midi-recording` held their plans from P3 / QBX-172 until QBX-173.
 * A successful apply CONSUMES the recipe: the take pointers in it describe
 * this one application, so a second apply refuses rather than matching them
 * against whatever now lives at those addresses.
 *
 * LIVE-ONLY: it carries live `SObject`s, which no XML can express. `writeXml`
 * is empty and `readXml` returns false, exactly as `SRestorePinnedClipAction`
 * and `SRestoreContainerClipAction` are. The FORWARD stays serializable, just
 * as `remove-track` does while `restore-track` does not.
 */
class SUnmergeColumnsAction : public SAction {
public:
    SUnmergeColumnsAction() = default;
    /** Copies the recipe and pins every operand column -- see the header. */
    SUnmergeColumnsAction( const QList<int> &lanePath,
                           const QList<SMergeColumnsAction::Operand> &operands );
    ~SUnmergeColumnsAction() override;

    // Holding refcount pins makes this action non-copyable: a copy would
    // release the same references twice.
    SUnmergeColumnsAction( const SUnmergeColumnsAction & ) = delete;
    SUnmergeColumnsAction &operator=( const SUnmergeColumnsAction & ) = delete;

    QString name() const override
        { return QStringLiteral( "unmerge-columns" ); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    void releasePins();

    QList<int>                          lanePath_;
    QList<SMergeColumnsAction::Operand> operands_;   // pins held by THIS action
};

#endif // SMERGECOLUMNSACTIONS_H
