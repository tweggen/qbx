#include "app/shell/sarchivedrop.h"

#include "app/actions/sactionregistry.h"
#include "app/media/smediaarchive.h"
#include "app/media/smediadrop.h"
#include "app/model/sappcontext.h"
#include "app/model/sfilepathref.h"
#include "app/model/sproject.h"
#include "app/mediabrowser/smediabrowserpanel.h"
#include "app/shell/sapplication.h"
#include "app/shell/sdrumkitui.h"
#include "app/shell/svaultmediasource.h"

#include <QDebug>
#include <QDir>
#include <QDomElement>
#include <QFileInfo>
#include <QGuiApplication>
#include <QMainWindow>
#include <QMessageBox>
#include <QMimeData>
#include <QStatusBar>
#include <QUrl>

namespace {

SImportIntoProjectAction::Result &lastImport()
{
    static SImportIntoProjectAction::Result r;
    return r;
}

QString &lastTold()
{
    static QString s;
    return s;
}

}  // namespace

// ========================================================= import-into-project ===

QString SImportIntoProjectAction::Result::line() const
{
    return QStringLiteral( "files=%1 refused=%2 skipped=%3 reused=%4 into=%5" )
        .arg( files ).arg( refused.size() ).arg( skipped.size() ).arg( reused ).arg( into );
}

const SImportIntoProjectAction::Result &SImportIntoProjectAction::lastResult()
{
    return lastImport();
}

SApplyResult SImportIntoProjectAction::apply( SProject *project )
{
    Result &r = lastImport();
    r = Result();
    auto refuse = [&]( const QString &why ) -> SApplyResult {
        r.error = why;
        qWarning().noquote() << "import-into-project: REFUSED:" << why;
        return { false, nullptr };
    };
    if( path_.isEmpty() ) return refuse( QStringLiteral( "no path=" ) );
    const QString zip = QDir::cleanPath( QFileInfo( path_ ).absoluteFilePath() );
    if( !smediaarchive::isZipPath( zip ) )
        return refuse( QStringLiteral( "%1 is not a zip archive" ).arg( QFileInfo( zip ).fileName() ) );
    if( !QFileInfo( zip ).isFile() )
        return refuse( QStringLiteral( "the archive %1 is not there" ).arg( zip ) );
    // THE ONE SPELLING of the folder (map-drum-folder's too).
    const QString folder = smediadrop::archiveFolderInProject( zip, project );
    if( folder.isEmpty() )
        return refuse( QStringLiteral( "the project has never been saved: save it first, so the "
                                       "archive can be extracted into it" ) );
    r.into = SFilePathRef::toStored( folder, project->projectFilePath() );
    const smediaarchive::Result x = smediaarchive::extractZip( zip, folder );
    if( !x.opened ) return refuse( QStringLiteral( "the archive cannot be read: %1" ).arg( x.error ) );
    r.files   = x.written.size();
    r.reused  = x.reused;
    r.refused = x.refused;
    r.skipped = x.skipped;
    for( const QString &e : x.refused ) qWarning().noquote() << "import-into-project: refused" << e;
    for( const QString &e : x.skipped ) qInfo().noquote() << "import-into-project: skipped" << e;
    if( x.written.isEmpty() )
        return refuse( QStringLiteral( "nothing in the archive could be extracted (%1)" ).arg( x.line() ) );
    r.ok = true;
    qInfo().noquote() << QStringLiteral( "import-into-project: %1" ).arg( r.line() );
    // Not an undo step: no object of the project changed (shell inv. 89).
    return { true, nullptr };
}

void SImportIntoProjectAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "path", path_ );
}

bool SImportIntoProjectAction::readXml( const QDomElement &elem, int )
{
    path_ = elem.attribute( "path" );
    return !path_.isEmpty();
}

static const bool s_reg_archivedrop =
    ( SActionRegistry::instance().registerType( QStringLiteral( "import-into-project" ),
                                                [] { return new SImportIntoProjectAction; } ),
      true );

// ================================================================ the drop ===

namespace sarchivedrop {

QStringList zipsOf( const QMimeData *mime )
{
    QStringList out;
    if( !mime ) return out;
    auto add = [&out]( const QString &path ) {
        if( path.isEmpty() || !smediaarchive::isZipPath( path ) ) return;
        const QString abs = QDir::cleanPath( QFileInfo( path ).absoluteFilePath() );
        if( !out.contains( abs ) ) out << abs;
    };
    for( const QUrl &u : mime->urls() )
        if( u.isLocalFile() ) add( u.toLocalFile() );
    const QString kResource = QStringLiteral( "application/x-smaragd-resource" );
    if( mime->hasFormat( kResource ) ) {
        const QString payload = QString::fromUtf8( mime->data( kResource ) );
        if( payload.startsWith( QLatin1String( "file:" ) ) ) add( payload.mid( 5 ) );
    }
    return out;
}

QStringList foldersOf( const QMimeData *mime )
{
    QStringList out;
    if( !mime ) return out;
    auto add = [&out]( const QString &abs ) {
        if( abs.isEmpty() ) return;
        const QString clean = QDir::cleanPath( QFileInfo( abs ).absoluteFilePath() );
        if( QFileInfo( clean ).isDir() && !out.contains( clean ) ) out << clean;
    };
    for( const QUrl &u : mime->urls() )
        if( u.isLocalFile() ) add( u.toLocalFile() );
    const QString kFolder = SMediaBrowserPanel::folderMime();
    if( mime->hasFormat( kFolder ) ) {
        const QString payload = QString::fromUtf8( mime->data( kFolder ) );
        const QString vault   = SVaultMediaSource::payloadPrefix();
        if( payload.startsWith( QLatin1String( "file:" ) ) ) {
            add( payload.mid( 5 ) );
        } else if( payload.startsWith( vault ) ) {
            QString why;
            const QString abs = sdrumkitui::vaultFolder( payload.mid( vault.size() ), &why );
            if( abs.isEmpty() )
                qWarning().noquote() << "drop: the vault folder" << payload << "is not one:" << why;
            add( abs );
        }
    }
    return out;
}

QStringList filesOf( const QMimeData *mime )
{
    QStringList out;
    if( !mime ) return out;
    for( const QUrl &u : mime->urls() ) {
        if( !u.isLocalFile() ) continue;
        const QString abs = QDir::cleanPath( QFileInfo( u.toLocalFile() ).absoluteFilePath() );
        if( !QFileInfo( abs ).isDir() && !out.contains( abs ) ) out << abs;
    }
    return out;
}

QString lastMessage()
{
    return lastTold();
}

bool dropOnProject( QWidget *window, const QMimeData *mime, bool commit )
{
    const QStringList zips = zipsOf( mime );
    if( zips.isEmpty() ) return false;
    if( !commit ) return true;
    SProject *project = SAppContext::hasInstance() ? SAppContext::get().getCurrentProject() : nullptr;
    qInfo().noquote() << "asset store: zip dropped:" << zips.join( QStringLiteral( "; " ) );
    QStringList told;
    QStringList failed;
    for( const QString &zip : zips ) {
        const QString name = QFileInfo( zip ).fileName();
        QGuiApplication::setOverrideCursor( Qt::WaitCursor );
        SImportIntoProjectAction imp( zip );
        const SApplyResult r = imp.apply( project );
        QGuiApplication::restoreOverrideCursor();
        delete r.inverse;
        const SImportIntoProjectAction::Result &res = SImportIntoProjectAction::lastResult();
        if( !r.applied ) {
            failed << QObject::tr( "%1 was not imported: %2" ).arg( name, res.error );
            continue;
        }
        QString line = QObject::tr( "%1: %n file(s) extracted into %2", "", res.files )
                           .arg( name, res.into );
        if( !res.refused.isEmpty() )
            line += QObject::tr( " (%n not extracted)", "", res.refused.size() );
        told << line;
    }
    lastTold() = ( told + failed ).join( QStringLiteral( "; " ) );
    qInfo().noquote() << "asset store:" << lastTold();
    if( QMainWindow *mw = qobject_cast<QMainWindow *>( window ? window->window() : nullptr ) )
        mw->statusBar()->showMessage( lastTold(), 8000 );
    if( !failed.isEmpty() && !SApplication::app().isTestCaseMode() )
        QMessageBox::warning( window ? window->window() : nullptr,
                              QObject::tr( "Import zip into the project" ),
                              failed.join( QStringLiteral( "\n" ) ) );
    return true;
}

}  // namespace sarchivedrop
