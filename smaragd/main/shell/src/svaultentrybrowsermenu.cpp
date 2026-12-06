#include "app/shell/svaultentrybrowsermenu.h"

#include "app/media/smediaarchive.h"
#include "app/media/smediaregistry.h"
#include "app/media/smediasource.h"
#include "app/mediabrowser/smediabrowserpanel.h"
#include "app/shell/svaultentryui.h"
#include "app/shell/svaultmediasource.h"

#include <QDebug>
#include <QFileInfo>
#include <QMimeData>
#include <QUrl>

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
                          [panel, path] {
                              svaultentryui::importIntoVault( panel, path, panel->scriptedAnswer() );
                          } );
    } else {
        QAction *a = menu->addAction( tr( "Add to vault…" ) );
        a->setObjectName( QStringLiteral( "row-add-to-vault" ) );
        QObject::connect( a, &QAction::triggered, panel,
                          [panel, path] { svaultentryui::addFileToVault( panel, path ); } );
    }
}

// The local .zip files an OS drop carries, in its order.
QStringList droppedZips( const QMimeData *mime )
{
    QStringList out;
    if( !mime ) return out;
    for( const QUrl &u : mime->urls() )
        if( u.isLocalFile() && smediaarchive::isZipPath( u.toLocalFile() ) )
            out << QFileInfo( u.toLocalFile() ).absoluteFilePath();
    return out;
}

// A zip dropped on the VAULT source: import-into-vault (QBX-373).
bool dropZips( const QMimeData *mime, SMediaBrowserPanel *panel, bool commit )
{
    if( !panel || panel->currentSourceId() != SVaultMediaSource::sourceIdString() ) return false;
    const QStringList zips = droppedZips( mime );
    if( zips.isEmpty() ) return false;
    if( !commit ) return true;
    qInfo().noquote() << "media browser: zip dropped on the vault:" << zips.join( QStringLiteral( "; " ) );
    bool any = false;
    for( const QString &zip : zips )
        any = svaultentryui::importIntoVault( panel, zip, panel->scriptedAnswer() ) || any;
    if( any ) panel->reload();
    return true;
}

}  // namespace

void install( SMediaBrowserPanel *panel )
{
    if( !panel ) return;
    panel->addRowMenuProvider( &addItems );
    panel->addDropProvider( &dropZips );
}

}  // namespace svaultentrybrowsermenu
