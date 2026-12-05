#include "app/shell/svaultentrybrowsermenu.h"

#include "app/media/smediaarchive.h"
#include "app/media/smediaregistry.h"
#include "app/media/smediasource.h"
#include "app/mediabrowser/smediabrowserpanel.h"
#include "app/shell/svaultentryui.h"

#include <QAction>
#include <QCoreApplication>
#include <QMenu>

namespace svaultentrybrowsermenu {

namespace {

QString tr( const char *s )
{
    return QCoreApplication::translate( "SVaultEntryBrowserMenu", s );
}

void addItems( QMenu *menu, const SMediaBrowserRow &row, SMediaBrowserPanel *panel )
{
    // A LOCAL row: its path is this file system's.
    SMediaSource *src = SMediaRegistry::instance().source( row.sourceId );
    if( !src || ( src->caps() & SMediaSource::NeedsFetch ) || !src->dragPayload( row.path ).isEmpty() )
        return;
    const QString path = row.path;
    if( row.isDir || smediaarchive::isZipPath( path ) ) {
        QAction *a = menu->addAction( tr( "Import into vault…" ) );
        a->setObjectName( QStringLiteral( "row-import-into-vault" ) );
        QObject::connect( a, &QAction::triggered, panel,
                          [panel, path] { svaultentryui::importIntoVault( panel, path ); } );
    } else {
        QAction *a = menu->addAction( tr( "Add to vault…" ) );
        a->setObjectName( QStringLiteral( "row-add-to-vault" ) );
        QObject::connect( a, &QAction::triggered, panel,
                          [panel, path] { svaultentryui::addFileToVault( panel, path ); } );
    }
}

}  // namespace

void install( SMediaBrowserPanel *panel )
{
    if( panel ) panel->addRowMenuProvider( &addItems );
}

}  // namespace svaultentrybrowsermenu
