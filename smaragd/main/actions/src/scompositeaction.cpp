#include "app/actions/scompositeaction.h"
#include <QDomDocument>
#include <QStringList>

#include "tw/core/twlog.h"

SCompositeAction::SCompositeAction( const QList<SAction *> &children )
    : children_( children )
{
}

SCompositeAction::~SCompositeAction()
{
    qDeleteAll( children_ );
}

SApplyResult SCompositeAction::apply( SProject *project )
{
    QList<SAction *> inverses;
    for( SAction *child : children_ ) {
        // A CHILD OF A COMPOSITE ACTS IN THE COMPOSITE'S ROOT unless it names
        // one of its own (QBX-245, proposal 09 D21). Every edit-group fan-out
        // in the tree builds its children with a bare index path -- the paths
        // came out of seditgroups::expandClipPaths, which are relative to the
        // root the composite is about -- and a child left rootless then
        // resolved them against the MASTER. In an arrangement that is the
        // silent wrong-tree edit D21 exists to prevent: index {0} usually
        // exists in both trees, so the edit SUCCEEDS on the wrong clip.
        //
        // Done HERE, in the funnel, for applyPropagatingRoot's own stated
        // reason: there are twelve fan-out sites, each constructing children
        // at a different place, and a funnel cannot be forgotten.
        //
        // THE LIMIT, stated because it cannot be expressed: an empty root
        // means "the master" AND "unset", so a child that deliberately means
        // the master inside an arrangement-rooted composite cannot say so.
        // No such case exists today -- the two verbs whose paths are
        // master-rooted by definition (extract-arrangement, dissolve-
        // arrangement) use neither a composite nor a pathRoot -- and a future
        // one would need a third state rather than a widening of this.
        if( child && child->pathRoot().isEmpty() && !pathRoot_.isEmpty() )
            child->setPathRoot( pathRoot_ );
        // A composite child reports through THIS one, which names the child
        // inside it that had no inverse (QBX-187).
        if( auto *sub = dynamic_cast<SCompositeAction *>( child ) )
            sub->nested_ = true;
        SApplyResult r = applyPropagatingRoot( child, project );
        if( !r.applied ) {
            // Roll back what we already did (reverse order, best effort).
            //
            // WHAT EACH ROLLED-BACK INVERSE RETURNS IS OURS (QBX-344). An
            // inverse's apply hands back ITS inverse -- a redo -- and nobody
            // else holds it: it leaked, one action per rolled-back child, a
            // whole composite of them for a nested one. Deleted the way an
            // undo deletes the redo its inverse returns: once the whole
            // rollback has run (an undo frees an inverse composite's redo
            // only after that composite finished), and BEFORE the inverses
            // that made them, since a redo may borrow from its producer as an
            // inverse borrows from its forward (actions CONTRACT inv. 7, 9).
            QList<SAction *> redos;
            for( int i = inverses.size() - 1; i >= 0; --i ) {
                if( !inverses[i] ) continue;
                const SApplyResult back = inverses[i]->apply( project );
                if( back.inverse ) redos.append( back.inverse );
            }
            qDeleteAll( redos );
            qDeleteAll( inverses );
            // THE CHILD'S REASON IS THE COMPOSITE'S (QBX-176): a gesture
            // that fans out to many children is refused for the reason its
            // first refusing child gave, and the user is told that.
            return SApplyResult::refused( r.reason );
        }
        inverses.append( r.inverse );   // may be null (non-undoable child)
    }

    // One null child inverse poisons the composite's undoability -- and that
    // has to be ANNOUNCED (QBX-146). It was silent, which made a multi-clip
    // edit containing one non-undoable child look like an ordinary undoable
    // step while nothing went on the undo stack at all.
    //
    // EVERY such child is named, not just the first, and a child that is a
    // composite is expanded to the child inside it that had none: "'composite'
    // (child 2)" names where the fault is reported, not what it is (QBX-187).
    QStringList missing;
    for( int i = 0; i < inverses.size(); ++i ) {
        if( inverses[i] ) continue;
        SAction *child = i < children_.size() ? children_[i] : nullptr;
        const QString name = child ? child->name() : QStringLiteral( "?" );
        const auto *sub = dynamic_cast<const SCompositeAction *>( child );
        if( sub && !sub->missing_.isEmpty() )
            missing << QStringLiteral( "'%1' (child %2: %3)" )
                           .arg( name ).arg( i ).arg( sub->missing_ );
        else
            missing << QStringLiteral( "'%1' (child %2)" ).arg( name ).arg( i );
    }
    missing_ = missing.join( QStringLiteral( ", " ) );

    if( !missing.isEmpty() ) {
        // ONLY A FORWARD APPLICATION SAYS SO (QBX-187). An inverse composite
        // runs as an undo or a rollback, and both discard what it returns --
        // a redo re-applies the FORWARD action -- so its children's missing
        // inverses (the live-only `unmerge-columns`, `restore-pinned-clip`)
        // cost nothing, and "not undoable" said there was false: it was logged
        // by every undo of a mode-A take pass, right after the step HAD been
        // undone. A nested composite is reported by the one that holds it.
        if( !isInverse_ && !nested_ ) {
            TW_LOGW( "model",
                     "composite: %d child action(s); %s returned no inverse, "
                     "so this edit is NOT undoable (it applied regardless). "
                     "QBX-146.",
                     int( children_.size() ),
                     missing_.toUtf8().constData() );
        }

        // NOT rolled back, deliberately, and this is the honest limit of the
        // conservative fix. By here every child has already applied, and the
        // one child that has no inverse is exactly the one that cannot be
        // rolled back -- so undoing the others would leave a PARTIAL state,
        // worse than either keeping or discarding the whole edit. Preventing
        // the situation is the real fix: an action that mutates must refuse
        // rather than succeed without an inverse (see SRemoveSampleAction),
        // which turns this into the child's `!r.applied` path above, where a
        // complete rollback IS possible.
        qDeleteAll( inverses );
        return {true, nullptr};
    }

    QList<SAction *> reversed;
    reversed.reserve( inverses.size() );
    for( int i = inverses.size() - 1; i >= 0; --i ) {
        reversed.append( inverses[i] );
    }
    SCompositeAction *inverse = new SCompositeAction( reversed );
    inverse->isInverse_ = true;   // see the warning above (QBX-187)
    return {true, inverse};
}

void SCompositeAction::writeXml( QDomElement &elem ) const
{
    // Best-effort nesting for logs/diagnostics; composites are live-only.
    QDomDocument doc = elem.ownerDocument();
    for( SAction *child : children_ ) {
        QDomElement ce = doc.createElement( child->name() );
        child->writeXml( ce );
        elem.appendChild( ce );
    }
}

bool SCompositeAction::readXml( const QDomElement & /*elem*/, int /*version*/ )
{
    return false;   // live-only
}
