#include "app/servicesui/smissingsamplesdialog.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QCheckBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTreeView>
#include <QTreeWidget>
#include <QVBoxLayout>

#include "tw/core/twlog.h"

#include "app/model/sproject.h"
#include "app/shell/smissingsamples.h"
#include "app/shell/svaultindex.h"

SMissingSamplesDialog::SMissingSamplesDialog( SProject *project, QWidget *parent )
    : QDialog( parent ), project_( project )
{
    setWindowTitle( tr( "Samples not found" ) );
    setModal( true );
    setObjectName( QStringLiteral( "missingSamplesDialog" ) );

    QVBoxLayout *outer = new QVBoxLayout( this );

    summary_ = new QLabel( this );
    summary_->setObjectName( QStringLiteral( "missingSamplesSummary" ) );
    summary_->setWordWrap( true );
    summary_->setMinimumWidth( 460 );
    outer->addWidget( summary_ );

    // Say plainly what was NOT done, because the old behaviour was the
    // opposite and a user who met it once will assume it still holds.
    QLabel *info = new QLabel(
        tr( "The clips using them have been kept and are SILENT, and the sampler "
            "layers using them play nothing. Nothing was removed, and saving the "
            "project will not discard them: they play again as soon as the files "
            "are back in place.\n\n"
            "Find missing… searches folders you choose for the missing vault "
            "items by their contents, and re-links what it finds at once. A file "
            "the project refers to by its path cannot be searched for that way." ),
        this );
    info->setWordWrap( true );
    outer->addWidget( info );

    // NAME and WHERE, never the hash (rule 1): the hash is in the tooltip and
    // the Details below.
    list_ = new QTreeWidget( this );
    list_->setObjectName( QStringLiteral( "missingSamplesList" ) );
    list_->setColumnCount( 3 );
    list_->setHeaderLabels( { tr( "Name" ), tr( "Last seen at" ), tr( "Used by" ) } );
    list_->setRootIsDecorated( false );
    list_->setSelectionMode( QAbstractItemView::NoSelection );
    list_->header()->setStretchLastSection( false );
    list_->header()->setSectionResizeMode( 1, QHeaderView::Stretch );
    outer->addWidget( list_, 1 );

    QHBoxLayout *findRow = new QHBoxLayout;
    find_ = new QPushButton( tr( "Find missing…" ), this );
    find_->setObjectName( QStringLiteral( "missingSamplesFind" ) );
    find_->setAutoDefault( false );
    connect( find_, &QPushButton::clicked, this, &SMissingSamplesDialog::onFindMissing_ );
    findRow->addWidget( find_ );
    addToVault_ = new QCheckBox( tr( "Add found files to the vault, in folder:" ), this );
    addToVault_->setObjectName( QStringLiteral( "missingSamplesAddToVault" ) );
    findRow->addWidget( addToVault_ );
    vaultFolder_ = new QLineEdit( QStringLiteral( "Found" ), this );
    vaultFolder_->setObjectName( QStringLiteral( "missingSamplesVaultFolder" ) );
    vaultFolder_->setEnabled( false );
    connect( addToVault_, &QCheckBox::toggled, vaultFolder_, &QWidget::setEnabled );
    findRow->addWidget( vaultFolder_, 1 );
    outer->addLayout( findRow );

    status_ = new QLabel( this );
    status_->setObjectName( QStringLiteral( "missingSamplesStatus" ) );
    status_->setWordWrap( true );
    outer->addWidget( status_ );

    details_ = new QPlainTextEdit( this );
    details_->setObjectName( QStringLiteral( "missingSamplesDetails" ) );
    details_->setReadOnly( true );
    details_->setVisible( false );
    details_->setMinimumHeight( 120 );

    QDialogButtonBox *buttons = new QDialogButtonBox( QDialogButtonBox::Ok, this );
    QPushButton *showDetails = buttons->addButton( tr( "Show Details…" ),
                                                   QDialogButtonBox::ActionRole );
    showDetails->setAutoDefault( false );
    connect( showDetails, &QPushButton::clicked, this, [this, showDetails] {
        details_->setVisible( !details_->isVisible() );
        showDetails->setText( details_->isVisible() ? tr( "Hide Details…" )
                                                    : tr( "Show Details…" ) );
    } );
    connect( buttons, &QDialogButtonBox::accepted, this, &QDialog::accept );
    outer->addWidget( buttons );
    outer->addWidget( details_ );

    refresh_();
}

void SMissingSamplesDialog::refresh_()
{
    const QList<smissingsamples::Row> rows = smissingsamples::rows( project_.data() );
    list_->clear();
    QStringList details;
    int findable = 0;
    for( const smissingsamples::Row &r : rows ) {
        QTreeWidgetItem *it = new QTreeWidgetItem( list_ );
        it->setText( 0, r.name.isEmpty() ? tr( "(no name recorded)" ) : r.name );
        it->setText( 1, r.location.isEmpty() ? tr( "(no path recorded)" ) : r.location );
        it->setText( 2, r.kind );
        const QString tip = r.detail();
        for( int c = 0; c < 3; ++c ) it->setToolTip( c, tip );
        details << r.detail();
        if( r.findable() ) ++findable;
    }
    summary_->setText( rows.isEmpty()
                           ? tr( "Every sample this project refers to is found now." )
                           : tr( "%n sample file(s) referenced by this project could not be "
                                 "found on this computer.", "", rows.size() ) );
    details_->setPlainText( details.join( QLatin1Char( '\n' ) ) );
    findable_ = findable;
    find_->setEnabled( findable > 0 );
    // Adding to the vault needs a vault.
    const bool vault = SVaultIndex::instance().isActive();
    addToVault_->setEnabled( vault && findable > 0 );
    if( !vault ) addToVault_->setChecked( false );
}

QStringList SMissingSamplesDialog::pickFolders_()
{
    if( scripted_ ) return scriptedFolders_;
    // ONE OR MORE folders: the Qt dialog (a native one picks a single
    // directory) with extended selection on its views.
    QFileDialog dlg( this, tr( "Folders to search for missing samples" ) );
    dlg.setFileMode( QFileDialog::Directory );
    dlg.setOption( QFileDialog::ShowDirsOnly, true );
    dlg.setOption( QFileDialog::DontUseNativeDialog, true );
    for( QListView *v : dlg.findChildren<QListView *>() )
        v->setSelectionMode( QAbstractItemView::ExtendedSelection );
    for( QTreeView *v : dlg.findChildren<QTreeView *>() )
        v->setSelectionMode( QAbstractItemView::ExtendedSelection );
    if( dlg.exec() != QDialog::Accepted ) return {};
    return dlg.selectedFiles();
}

void SMissingSamplesDialog::onFindMissing_()
{
    if( !project_ ) return;
    const QStringList picked = pickFolders_();
    if( picked.isEmpty() ) return;
    QStringList folders;
    for( const QString &f : picked ) folders << QDir::cleanPath( QFileInfo( f ).absoluteFilePath() );
    // The vault folder the finds go to; "" adds nothing. A ticked box with
    // an empty name means the vault's top folder.
    QString into;
    if( addToVault_->isChecked() ) {
        into = vaultFolder_->text().trimmed();
        if( into.isEmpty() ) into = QStringLiteral( "." );
    }
    if( !scripted_ ) QApplication::setOverrideCursor( Qt::WaitCursor );
    const smissingsamples::FindResult res =
        smissingsamples::findAndRelink( project_.data(), folders, into, QString() );
    if( !scripted_ ) QApplication::restoreOverrideCursor();

    QString msg = tr( "Found %1 of %2 vault item(s); %3 re-linked." )
                      .arg( res.found ).arg( res.wanted ).arg( res.relinked );
    if( !res.added.isEmpty() )
        msg += QLatin1Char( ' ' ) + tr( "%n added to the vault.", "", res.added.size() );
    if( !res.failures.isEmpty() )
        msg += QLatin1Char( ' ' )
               + tr( "%n could not be added or re-linked (see Details).", "",
                     res.failures.size() );
    status_->setText( msg );
    TW_LOGI( "ui.shell", "missing samples: find missing: %s", res.describe().toUtf8().constData() );
    refresh_();
    if( !res.failures.isEmpty() )
        details_->appendPlainText( QStringLiteral( "\n" ) + res.failures.join( QLatin1Char( '\n' ) ) );
}

QString SMissingSamplesDialog::describe() const
{
    QStringList labels;
    for( int i = 0; i < list_->topLevelItemCount(); ++i ) {
        const QTreeWidgetItem *it = list_->topLevelItem( i );
        labels << QStringLiteral( "\"%1\" -- %2 (%3)" )
                      .arg( it->text( 0 ), it->text( 1 ), it->text( 2 ) );
    }
    return QStringLiteral( "rows=%1|findable=%2|list=%3|status=%4" )
        .arg( list_->topLevelItemCount() )
        .arg( findable_ )
        .arg( labels.join( QLatin1Char( ';' ) ), status_->text() );
}

QString SMissingSamplesDialog::detailsText() const
{
    return details_->toPlainText();
}

int SMissingSamplesDialog::rowCount() const
{
    return list_->topLevelItemCount();
}

void SMissingSamplesDialog::setScriptedFolders( const QStringList &folders )
{
    scripted_        = true;
    scriptedFolders_ = folders;
}

void SMissingSamplesDialog::setAddToVault( bool on, const QString &folder )
{
    addToVault_->setChecked( on );
    if( !folder.isEmpty() ) vaultFolder_->setText( folder );
}

bool SMissingSamplesDialog::clickFindMissing()
{
    if( !find_->isEnabled() ) return false;
    find_->click();
    return true;
}
