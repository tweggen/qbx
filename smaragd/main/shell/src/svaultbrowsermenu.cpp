#include "app/shell/svaultbrowsermenu.h"

#include "app/media/smediaregistry.h"
#include "app/media/smediasource.h"
#include "app/mediabrowser/smediabrowserpanel.h"
#include "app/servicesui/svaulttrashdialog.h"
#include "app/shell/sapplication.h"
#include "app/shell/svaultmediasource.h"
#include "app/shell/svaulttrash.h"
#include "tw/core/twlog.h"

#include <QAction>
#include <QCoreApplication>
#include <QInputDialog>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPointer>
#include <QSet>

namespace svaultbrowsermenu {

namespace {

QString tr( const char *s )
{
    return QCoreApplication::translate( "SVaultBrowserMenu", s );
}

// "Edit tags…" (QBX-372): the text the user typed and confirmed, or false
// for a Cancel. A seam's text is typed-then-OK; its answer "no" is Cancel;
// headless with neither, the dialog is cancelled without opening.
bool askTagText( SMediaBrowserPanel *panel, const QString &rel,
                 const QStringList &current, QString *text )
{
    if( panel->scriptedAnswer() && !*panel->scriptedAnswer() ) {
        TW_LOGI( "vault", "vault tags: '%s': cancelled (scripted answer no)",
                 rel.toUtf8().constData() );
        return false;
    }
    if( panel->scriptedText() ) {
        *text = *panel->scriptedText();
        return true;
    }
    if( SApplication::app().isTestCaseMode() ) {
        TW_LOGW( "vault", "vault tags: dialog cancelled (scripted run, no text "
                 "supplied): Tags of \"%s\"", rel.toUtf8().constData() );
        return false;
    }
    bool ok = false;
    const QString t = QInputDialog::getText(
        panel, tr( "Edit tags" ),
        tr( "Tags of \"%1\", separated by commas:" ).arg( rel ), QLineEdit::Normal,
        current.join( QStringLiteral( ", " ) ), &ok );
    if( !ok ) return false;
    *text = t;
    return true;
}

void editTags( SMediaBrowserPanel *panel, const QString &sourceId, const QString &path,
               const QString &rel )
{
    SMediaSource *src = SMediaRegistry::instance().source( sourceId );
    if( !src || !( src->caps() & SMediaSource::CanTag ) ) return;
    QString text;
    if( !askTagText( panel, rel, src->tagsOf( path ), &text ) ) return;
    const QStringList tags = parseTagList( text );
    // OK writes through the source's setTags(): for the vault, ONE sidecar
    // (SVaultIndex::writeSidecar, inv. 80), atomic, its note kept.
    const QString why = src->setTags( path, tags );
    if( !why.isEmpty() ) {
        const QString msg = tr( "The tags of \"%1\" could not be saved: %2" ).arg( rel, why );
        if( SApplication::app().isTestCaseMode() ) {
            TW_LOGW( "vault", "vault tags: would tell the user (scripted run): %s",
                     msg.toUtf8().constData() );
        } else {
            QMessageBox::warning( panel, tr( "Edit tags" ), msg );
        }
        return;
    }
    TW_LOGI( "vault", "vault tags: '%s' tagged [%s]", rel.toUtf8().constData(),
             tags.join( QLatin1Char( ',' ) ).toUtf8().constData() );
    // The row's tooltip shows the tags: re-list, so it is rebuilt.
    panel->reload();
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
    {
        // QBX-372: the item's tags, as a comma-separated list. Never on a
        // trash row (returned above: browse-only, QBX-370).
        QAction *t = menu->addAction( tr( "Edit tags…" ) );
        t->setObjectName( QStringLiteral( "row-edit-tags" ) );
        const QString sourceId = row.sourceId, path = row.path;
        QObject::connect( t, &QAction::triggered, panel, [panel, sourceId, path, rel] {
            editTags( panel, sourceId, path, rel );
        } );
    }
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

QStringList parseTagList( const QString &text )
{
    QStringList out;
    QSet<QString> seen;
    for( const QString &part : text.split( QLatin1Char( ',' ) ) ) {
        const QString t = part.trimmed();
        if( t.isEmpty() ) continue;
        const QString key = t.toCaseFolded();
        if( seen.contains( key ) ) continue;   // the FIRST spelling is kept
        seen.insert( key );
        out << t;
    }
    return out;
}

void install( SMediaBrowserPanel *panel )
{
    if( panel ) panel->addRowMenuProvider( &addItems );
}

}  // namespace svaultbrowsermenu
