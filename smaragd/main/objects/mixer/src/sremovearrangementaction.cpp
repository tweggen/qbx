#include "app/objects/mixer/sremovearrangementaction.h"
#include "app/objects/mixer/screatearrangementaction.h"
#include "app/model/sproject.h"
#include "app/objects/cut/scut.h"
#include "app/actions/sactionregistry.h"
#include <QDomElement>

SRemoveArrangementAction::SRemoveArrangementAction( const QString &name )
    : name_( name )
{
}

SApplyResult SRemoveArrangementAction::apply( SProject *project )
{
    if( !project || name_.isEmpty() ) {
        return { false, nullptr };
    }
    SObject *root = project->arrangement( name_ );
    if( !root ) {
        return { false, nullptr };
    }

    // Refuse while an asset windows this root. See the header: dropping the pin
    // under a live asset leaves a window onto a container that is about to die,
    // and no inverse can rebuild what it contained.
    for( const QString &assetName : project->assetNames() ) {
        SObject *body = project->asset( assetName );
        SCut *cut = dynamic_cast<SCut *>( body );
        if( cut && &cut->getContent() == root ) {
            return { false, nullptr };
        }
    }

    // Refuse a non-empty root as well. The inverse rebuilds an EMPTY mixer, so
    // dropping one that still holds lanes would lose them on undo — silently,
    // which is the failure mode this whole proposal exists to avoid.
    if( root->childCount() > 0 ) {
        return { false, nullptr };
    }

    // PIN THE ROOT BEFORE UNREGISTERING. unregisterArrangement() drops the
    // registry's reference, which may reach zero and queue the root's
    // deletion; without a reference of its own the inverse could only build a
    // new one. THE INVERSE TAKES THE PIN (QBX-345): constructing it is what
    // addRef()s the root, so it is built first, and a redo pins afresh into
    // the new inverse it returns.
    SRestoreArrangementAction *inverse =
        new SRestoreArrangementAction( root, name_ );

    project->unregisterArrangement( name_ );

    return { true, inverse };
}

void SRemoveArrangementAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "name", name_ );
}

bool SRemoveArrangementAction::readXml( const QDomElement &elem, int /*version*/ )
{
    name_ = elem.attribute( "name" );
    return true;
}

static const bool s_reg_removearrangement = (
    SActionRegistry::instance().registerType(
        QStringLiteral("remove-arrangement"),
        []{ return new SRemoveArrangementAction; }
    ), true
);

// --- restore-arrangement ----------------------------------------------------

SRestoreArrangementAction::SRestoreArrangementAction( SObject *root,
                                                      const QString &name )
    : root_( root ), name_( name )
{
    // THE PIN IS TAKEN HERE, by the action that needs it (QBX-345): the
    // removal constructs this before it unregisters the root.
    if( root_ ) {
        root_->addRef();
        holdsRef_ = true;
    }
}

SRestoreArrangementAction::~SRestoreArrangementAction()
{
    // Released here whenever apply() did not hand the root back to the
    // registry (see the header).
    releaseHeld();
}

void SRestoreArrangementAction::releaseHeld()
{
    if( holdsRef_ && root_ ) root_->removeRef();
    root_     = nullptr;
    holdsRef_ = false;
}

SApplyResult SRestoreArrangementAction::apply( SProject *project )
{
    if( !project || name_.isEmpty() ) return { false, nullptr };
    SObject *root = root_;
    if( !root ) return { false, nullptr };   // already handed back
    // A name that came back while we were undone is not ours to overwrite.
    if( project->hasArrangement( name_ ) ) return { false, nullptr };

    project->registerArrangement( name_, root );
    // registerArrangement takes the registry's OWN reference, so ours has to
    // go: holding both would make the arrangement undestroyable for the rest
    // of the session. A redo pins afresh into the inverse it returns.
    releaseHeld();

    return { true, new SRemoveArrangementAction( name_ ) };
}

void SRestoreArrangementAction::writeXml( QDomElement &elem ) const
{
    // Undo-stack only: it addresses its root by pointer, so there is nothing
    // portable to write and nothing a script could re-create from a file.
    elem.setAttribute( "name", name_ );
}

bool SRestoreArrangementAction::readXml( const QDomElement &elem, int )
{
    name_ = elem.attribute( "name" );
    return true;
}
