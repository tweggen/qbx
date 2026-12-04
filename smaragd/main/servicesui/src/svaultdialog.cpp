#include "app/servicesui/svaultdialog.h"
#include "app/shell/sapplication.h"
#include "app/shell/svault.h"

#include "tw/core/twlog.h"

#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QMessageBox>
#include <QFileDialog>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QVBoxLayout>

SVaultDialog::SVaultDialog( QWidget *parent, const QString &proposal,
                            bool firstUse )
    : QDialog( parent )
{
    const QString product = QGuiApplication::applicationDisplayName();
    setWindowTitle( firstUse ? QStringLiteral( "Set up your vault" )
                             : QStringLiteral( "Choose the vault folder" ) );

    QLabel *intro = new QLabel;
    intro->setWordWrap( true );
    if( firstUse ) {
        intro->setText( QStringLiteral(
            "%1 keeps your presets, samples, templates and preferences in one "
            "folder of your own: your vault. Put it in a folder a sync tool "
            "(Nextcloud, Syncthing, a NAS share) already syncs, and it follows "
            "you to your other computers.\n\n"
            "Nothing is created until you confirm. A folder that already holds "
            "a vault, from another computer, is used as it is." ).arg( product ) );
    } else {
        intro->setText( QStringLiteral(
            "The folder that holds your vault. A folder that already holds a "
            "vault, from another computer, is used as it is; otherwise a new "
            "vault is set up there. The current folder is left as it is." ) );
    }

    path_ = new QLineEdit( proposal );
    QPushButton *browse = new QPushButton( QStringLiteral( "Browse..." ) );
    connect( browse, &QPushButton::clicked, this, &SVaultDialog::browse_ );
    QHBoxLayout *row = new QHBoxLayout;
    row->addWidget( path_, 1 );
    row->addWidget( browse );

    QDialogButtonBox *buttons = new QDialogButtonBox;
    QPushButton *ok = buttons->addButton( QStringLiteral( "Use this folder" ),
                                          QDialogButtonBox::AcceptRole );
    buttons->addButton( firstUse ? QStringLiteral( "Not now" )
                                 : QStringLiteral( "Cancel" ),
                        QDialogButtonBox::RejectRole );
    ok->setDefault( true );
    connect( buttons, &QDialogButtonBox::accepted, this, &QDialog::accept );
    connect( buttons, &QDialogButtonBox::rejected, this, &QDialog::reject );
    // An empty path cannot be confirmed.
    connect( path_, &QLineEdit::textChanged, ok, [ok]( const QString &t ) {
        ok->setEnabled( !t.trimmed().isEmpty() );
    } );
    ok->setEnabled( !proposal.trimmed().isEmpty() );

    QVBoxLayout *root = new QVBoxLayout( this );
    root->addWidget( intro );
    root->addLayout( row );
    root->addWidget( buttons );
    resize( 560, sizeHint().height() );
}

QString SVaultDialog::chosenPath() const
{
    return path_ ? path_->text().trimmed() : QString();
}

void SVaultDialog::browse_()
{
    // The proposal usually does not exist yet, so start where it WOULD be.
    QString start = chosenPath();
    while( !start.isEmpty() && !QFileInfo( start ).isDir() ) {
        const QString up = QFileInfo( start ).absolutePath();
        if( up == start ) break;
        start = up;
    }
    const QString dir = QFileDialog::getExistingDirectory(
        this, QStringLiteral( "Vault folder" ), start );
    if( !dir.isEmpty() ) path_->setText( QDir::toNativeSeparators( dir ) );
}

bool SVaultDialog::ask( QWidget *parent, const QString &proposal,
                        QString *chosen, bool firstUse )
{
    if( chosen ) chosen->clear();

    // HEADLESS FIRST, and it answers NO (see the header). Said in the log, so
    // a case or a reader sees what WOULD have been proposed.
    if( SApplication::app().isTestCaseMode() ) {
        TW_LOGI( "vault", "vault: location dialog declined (scripted run); "
                 "would have proposed %s", proposal.toUtf8().constData() );
        return false;
    }

    SVaultDialog dlg( parent, proposal, firstUse );
    if( dlg.exec() != QDialog::Accepted ) return false;
    const QString path = dlg.chosenPath();
    if( path.isEmpty() ) return false;
    if( chosen ) *chosen = QDir::fromNativeSeparators( path );
    return true;
}

bool SVaultDialog::request( QWidget *parent )
{
    SVault &vault = SVault::instance();
    bool confirmed = false;
    const bool ok = vault.request(
        [parent, &confirmed]( const QString &proposal, QString *chosen ) {
            confirmed = SVaultDialog::ask( parent, proposal, chosen,
                                           /*firstUse*/ true );
            return confirmed;
        } );
    // (request() returns before asking when a vault is open or disabled, so
    // `confirmed` stays false there and nothing is said.)
    // The user said yes and the folder still could not be used (unwritable, a
    // file in the way): say so, or the confirmation would vanish without a
    // trace. Never headless -- ask() cannot say yes there.
    if( !ok && confirmed )
        warnRefused( parent, vault.reason() );
    return ok;
}

void SVaultDialog::warnRefused( QWidget *parent, const QString &reason )
{
    if( SApplication::app().isTestCaseMode() ) return;   // a modal headless hangs
    QMessageBox::warning( parent, QGuiApplication::applicationDisplayName(),
                          QStringLiteral( "The vault could not be set up there: %1." )
                              .arg( reason ) );
}
