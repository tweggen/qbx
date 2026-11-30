#ifndef _SASSERTTAKECOLUMNACTION_H_
#define _SASSERTTAKECOLUMNACTION_H_

#include "app/actions/saction.h"
#include <QString>

/**
 * `assert-take-column` — THE SHAPE GATE the take subsystem never had.
 *
 * Proposal 42: a take column reaches a track in two structural spellings,
 * DIRECT (`SLink -> STakeStack`) and WRAPPED (`SLink -> SCut/SMidiCut ->
 * STakeStack`), and 31 of the 43 sites that resolve one handle only the first.
 * Nothing designs the wrapped shape — three things PRODUCED it (a border
 * gesture, `duplicate-clip`, "add link"), and every consumer that forgot it
 * exists shipped looking exactly as correct as one that did not.
 *
 * No existing verb can see any of this. `assert-clip-window` reads the LINK's
 * own object, so it cannot distinguish a column from a window over one, and
 * its `take=` attribute is SILENTLY IGNORED on the wrapped shape (the generic
 * seam does not compose through a window). `assert-recorded-clip`'s take count
 * resolves DIRECT-only and reports 1 for a wrapped column.
 *
 * Attributes, each checked only when given:
 *   `clip`        the placement, as everywhere else (`"0,0"`, asset-qualified)
 *   `shape`       "direct" | "wrapped" | "none" — the STRUCTURAL assertion
 *   `takes`       expected take count
 *   `activeTake`  expected active index (-1 = none active)
 *   `comp`        the COMP MAP as text: `at:take[:xfade]` segments separated
 *                 by `;`, or the empty string for "no map" (the degenerate
 *                 state that means `activeTake_` everywhere). THE ONLY way a
 *                 script can see the map — proposal 43 N1 gives it no audible
 *                 effect, so model state is all there is to assert.
 *   `takeAtPos`   a column position, paired with `expectTake`: what
 *                 `takeIndexAt()` answers there, WITH the degenerate case
 *                 folded in, and -1 where the selected take HAS NO MATERIAL
 *                 (plan 53 §3.1 step 5 — silence, never a fall-back). That is
 *                 the query every future consumer makes, so it is the one
 *                 worth gating rather than the raw map.
 *   `expectTake`  see above
 *   `extents`     EVERY TAKE'S EXTENT, in column frames, as
 *                 `tStart-tEnd` per take joined by `;`:
 *                 `"0-192000;96000-192000"` (plan 53 §4.1, invariant 1′).
 *                 One take per segment, in take-index order, so this also
 *                 asserts the ORDER a split or an undo has to restore.
 *   `duration`    the COLUMN's own length. Separate from every clip-level
 *                 duration assertion on purpose: since invariant 1′ the
 *                 column has a length of its own, and the whole point of the
 *                 field is that it is NOT max_i( tEnd_i ) — a column longer
 *                 than its takes reach is exactly the state that needs it.
 *   `eventBuilds` how many times an EVENT column has synthesised its
 *                 sequence from its takes (QBX-189). Pins that a collect
 *                 with nothing changed does not rebuild, and that each
 *                 trigger rebuilds exactly once at the next collect.
 *   `placements`  expected refcount of the COLUMN object. A column belongs to
 *                 exactly ONE placement (proposal 42); two placements share one
 *                 `activeTake_`, so comping either comps both — which is
 *                 indistinguishable from comping not working.
 *
 * Not undoable: an assertion is not an edit.
 */
class SAssertTakeColumnAction : public SAction
{
public:
    SAssertTakeColumnAction() {}
    SApplyResult apply( SProject *project ) override;
    QString name() const override
    { return QStringLiteral( "assert-take-column" ); }
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString clip_;
    QString shape_;
    int takes_ = -1;
    int activeTake_ = -2;      // -2 = not asserted (-1 IS a legal value)
    int placements_ = -1;
    // The refcount of the PLACEMENT'S OWN OBJECT, which is what `placements`
    // is not: that one reads the STakeStack's count, and on the WRAPPED shape
    // the wrapper's content link holds the stack at 1 no matter what happens
    // to a pin on the wrapper. So `placements` cannot see a leaked pin on a
    // wrapped column, and this can (QBX-146 step a, plan 52 §7).
    int linkObjectRefs_ = -1;
    QString comp_;
    bool hasComp_ = false;
    qint64 takeAtPos_ = -1;
    int expectTake_ = -2;
    QString extents_;
    bool hasExtents_ = false;
    qint64 duration_ = -1;
    // How many times the column has synthesised its EVENT sequence
    // (QBX-189, `STakeStack::eventCompBuilds`); -1 = not asserted.
    int eventBuilds_ = -1;
};

#endif // _SASSERTTAKECOLUMNACTION_H_
