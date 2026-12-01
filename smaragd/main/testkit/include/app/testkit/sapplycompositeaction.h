#ifndef SAPPLYCOMPOSITEACTION_H
#define SAPPLYCOMPOSITEACTION_H

#include "app/actions/scompositeaction.h"

/**
 * TEST SEAM: apply the child verbs as ONE SCompositeAction (QBX-187).
 *
 * A composite is live-only -- no product verb is one, and a script composes
 * primitives instead -- and every composite the product builds is shaped by
 * its planner so that each child returns an inverse. That leaves the
 * composite's own "not undoable" warning with no reachable FORWARD case, so a
 * gate could only ever watch it NOT fire. This verb IS an SCompositeAction
 * (apply() is the base's, unchanged), whose children are read from its child
 * elements through the registry, as a script's own verbs are:
 *
 *   <apply-composite>
 *     <set-property key="a" value="[1]" undoable="1"/>
 *     <set-property key="b" value="[2]"/>            <!-- no inverse -->
 *   </apply-composite>
 *
 * A nested `apply-composite` is a nested composite, which is how a case
 * reaches the outer composite naming the inner culprit. The children are held
 * and re-applied by a redo, so they must be verbs that can apply twice.
 */
class SApplyCompositeAction : public SCompositeAction {
public:
    QString name() const override { return QStringLiteral( "apply-composite" ); }
    bool readXml( const QDomElement &elem, int version ) override;
};

#endif // SAPPLYCOMPOSITEACTION_H
