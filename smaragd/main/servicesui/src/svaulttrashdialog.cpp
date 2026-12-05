#include "app/servicesui/svaulttrashdialog.h"

#include "app/shell/sapplication.h"
#include "app/shell/svaulttrash.h"
#include "tw/core/twlog.h"

#include <QGuiApplication>
#include <QMessageBox>
#include <QPushButton>

bool SVaultTrashDialog::ask( QWidget *parent, const QString &title, const QString &text,
                             const QString &yesLabel )
{
    // HEADLESS FIRST, and it answers NO (see the header).
    if( SApplication::app().isTestCaseMode() ) {
        TW_LOGW( "vault", "vault trash: confirmation declined (scripted run, no answer "
                 "supplied): %s", QString( text ).replace( QLatin1Char( '\n' ), QStringLiteral( " / " ) )
                                      .toUtf8().constData() );
        return false;
    }
    QMessageBox box( QMessageBox::Warning, title.isEmpty()
                         ? QGuiApplication::applicationDisplayName() : title,
                     text, QMessageBox::NoButton, parent );
    QPushButton *yes = box.addButton( yesLabel, QMessageBox::DestructiveRole );
    QPushButton *no  = box.addButton( QMessageBox::Cancel );
    box.setDefaultButton( no );
    box.setEscapeButton( no );
    box.exec();
    return box.clickedButton() == yes;
}

SVaultTrashDialog::Outcome SVaultTrashDialog::deleteItem( QWidget *parent, const QString &rel,
                                                          const bool *scriptedAnswer,
                                                          QString *why )
{
    QString w;
    SApplication &app = SApplication::app();
    const svaulttrash::KnownUsers users = svaulttrash::knownUsers( rel, app.getCurrentProject(), &w );
    if( users.hash.isEmpty() ) {
        TW_LOGW( "vault", "vault trash: '%s' cannot be deleted: %s", rel.toUtf8().constData(),
                 w.toUtf8().constData() );
        svaulttrash::noteGesture( QStringLiteral( "refused" ), users, w );
        if( why ) *why = w;
        return Outcome::Refused;
    }
    const QString text = svaulttrash::warningText( users );
    TW_LOGI( "vault", "vault trash: asking: %s",
             QString( text ).replace( QLatin1Char( '\n' ), QStringLiteral( " / " ) ).toUtf8().constData() );
    const bool yes = scriptedAnswer
                         ? *scriptedAnswer
                         : ask( parent, QStringLiteral( "Move to the vault's trash" ), text,
                                QStringLiteral( "Move to trash" ) );
    if( !yes ) {
        svaulttrash::noteGesture( QStringLiteral( "declined" ), users, text );
        return Outcome::Declined;
    }
    w = svaulttrash::moveToTrash( rel );
    svaulttrash::noteGesture( w.isEmpty() ? QStringLiteral( "trashed" ) : QStringLiteral( "refused" ),
                              users, text );
    if( !w.isEmpty() ) {
        if( why ) *why = w;
        return Outcome::Refused;
    }
    return Outcome::Done;
}

SVaultTrashDialog::Outcome SVaultTrashDialog::emptyTrash( QWidget *parent,
                                                          const bool *scriptedAnswer,
                                                          QString *why )
{
    const int n = svaulttrash::entries().size();
    const QString text =
        QStringLiteral( "Delete the %1 item(s) in the vault's trash for good?\n"
                        "This cannot be undone, and a project that still refers to one of "
                        "them will not find it again." ).arg( n );
    const bool yes = scriptedAnswer
                         ? *scriptedAnswer
                         : ask( parent, QStringLiteral( "Empty the vault's trash" ), text,
                                QStringLiteral( "Empty trash" ) );
    if( !yes ) {
        svaulttrash::noteGesture( QStringLiteral( "empty-declined" ), {}, text );
        return Outcome::Declined;
    }
    const QString w = svaulttrash::empty();
    svaulttrash::noteGesture( w.isEmpty() ? QStringLiteral( "emptied" ) : QStringLiteral( "refused" ),
                              {}, text );
    if( !w.isEmpty() ) {
        if( why ) *why = w;
        return Outcome::Refused;
    }
    return Outcome::Done;
}

void SVaultTrashDialog::tell( QWidget *parent, const QString &title, const QString &text )
{
    if( SApplication::app().isTestCaseMode() ) {
        TW_LOGW( "vault", "vault trash: would tell the user (scripted run): %s",
                 QString( text ).replace( QLatin1Char( '\n' ), QStringLiteral( " / " ) )
                     .toUtf8().constData() );
        return;
    }
    QMessageBox::warning( parent, title.isEmpty()
                              ? QGuiApplication::applicationDisplayName() : title,
                          text );
}

SVaultTrashDialog::Outcome SVaultTrashDialog::restoreEntry( QWidget *parent,
                                                            const QString &entry,
                                                            QString *why )
{
    QString rel;
    const QString w = svaulttrash::restore( entry, &rel );
    if( w.isEmpty() ) {
        svaulttrash::noteGesture( QStringLiteral( "restored" ), {},
                                  QStringLiteral( "Restored to %1" ).arg( rel ) );
        return Outcome::Done;
    }
    // The ENTRY's original path is the part after its date folder.
    const int slash = entry.indexOf( QLatin1Char( '/' ) );
    const QString orig = slash > 0 ? entry.mid( slash + 1 ) : entry;
    const QString text = QStringLiteral( "\"%1\" cannot be restored: %2." ).arg( orig, w );
    svaulttrash::noteGesture( QStringLiteral( "restore-refused" ), {}, text );
    tell( parent, QStringLiteral( "Restore from the vault's trash" ), text );
    if( why ) *why = w;
    return Outcome::Refused;
}
