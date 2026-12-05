#include "app/shell/svaultbrowsermenu.h"

#include "app/mediabrowser/smediabrowserpanel.h"
#include "app/servicesui/svaulttrashdialog.h"
#include "app/shell/svaultmediasource.h"
#include "app/shell/svaulttrash.h"

#include <QAction>
#include <QCoreApplication>
#include <QMenu>

namespace svaultbrowsermenu {

namespace {

QString tr( const char *s )
{
    return QCoreApplication::translate( "SVaultBrowserMenu", s );
}

void addItems( QMenu *menu, const SMediaBrowserRow &row, SMediaBrowserPanel *panel )
{
    if( row.sourceId != SVaultMediaSource::sourceIdString() ) return;

    QString sub;
    if( SVaultMediaSource::isTrashPath( row.path, &sub ) ) {
        if( sub.isEmpty() ) {
            // The Trash folder itself: the ONE permanent delete, behind its
            // own confirmation.
            QAction *a = menu->addAction( tr( "Empty trash…" ) );
            a->setEnabled( !svaulttrash::entries().isEmpty() );
            QObject::connect( a, &QAction::triggered, panel, [panel] {
                QString why;
                const SVaultTrashDialog::Outcome o =
                    SVaultTrashDialog::emptyTrash( panel, panel->scriptedAnswer(), &why );
                if( o == SVaultTrashDialog::Outcome::Declined ) return;
                if( o == SVaultTrashDialog::Outcome::Refused )
                    SVaultTrashDialog::tell( panel, tr( "Empty the vault's trash" ),
                                             tr( "The trash could not be emptied: %1." )
                                                 .arg( why ) );
                panel->reload();
            } );
            return;
        }
        // A date folder has nothing; an item in it is restored.
        if( row.isDir ) return;
        QAction *a = menu->addAction( tr( "Restore" ) );
        QObject::connect( a, &QAction::triggered, panel, [panel, sub] {
            if( SVaultTrashDialog::restoreEntry( panel, sub )
                == SVaultTrashDialog::Outcome::Done )
                panel->reload();
        } );
        return;
    }

    if( row.isDir ) return;
    bool ok = false;
    const QString rel = SVaultMediaSource::normalise( row.path, &ok );
    if( !ok || rel.isEmpty() ) return;
    QAction *a = menu->addAction( tr( "Move to vault trash…" ) );
    QObject::connect( a, &QAction::triggered, panel, [panel, rel] {
        QString why;
        const SVaultTrashDialog::Outcome o =
            SVaultTrashDialog::deleteItem( panel, rel, panel->scriptedAnswer(), &why );
        if( o == SVaultTrashDialog::Outcome::Declined ) return;
        if( o == SVaultTrashDialog::Outcome::Refused ) {
            SVaultTrashDialog::tell( panel, tr( "Move to the vault's trash" ),
                                     tr( "\"%1\" cannot be moved to the trash: %2." )
                                         .arg( rel, why ) );
            return;
        }
        panel->reload();
    } );
}

}  // namespace

void install( SMediaBrowserPanel *panel )
{
    if( panel ) panel->addRowMenuProvider( &addItems );
}

}  // namespace svaultbrowsermenu
