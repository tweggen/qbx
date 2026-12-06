#include "app/shell/svaultentryui.h"

#include "app/actions/sactionhistory.h"
#include "app/model/sappcontext.h"
#include "app/model/sexternfile.h"
#include "app/model/sproject.h"
#include "app/objects/sampler/ssamplerprogram.h"
#include "app/servicesui/svaultdialog.h"
#include "app/shell/sapplication.h"
#include "app/shell/sselfcontained.h"
#include "app/shell/svaultentry.h"
#include "app/shell/svaultindex.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDebug>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QFormLayout>
#include <QGuiApplication>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSet>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace svaultentryui {

namespace {

SProject *currentProject()
{
    return SAppContext::hasInstance() ? SAppContext::get().getCurrentProject() : nullptr;
}

void submit( SAction *a )
{
    QGuiApplication::setOverrideCursor( Qt::WaitCursor );
    if( SActionHistory *h = SApplication::app().actionHistory() ) h->submit( a );
    else delete a;
    QGuiApplication::restoreOverrideCursor();
}

// Does the project use this local file (a clip's file, a layer's source)?
bool projectUses( SProject *project, const QString &abs )
{
    if( !project ) return false;
    const QHash<QString, SExternFile *> &files = project->externFiles();
    for( auto it = files.constBegin(); it != files.constEnd(); ++it ) {
        if( !it.value() || it.value()->vaultRef().isValid() ) continue;
        if( QDir::cleanPath( QFileInfo( it.value()->getFileName() ).absoluteFilePath() ) == abs )
            return true;
    }
    for( SSamplerProgram *p : SSamplerProgram::programsOf( project ) )
        for( const SSamplerProgram::FileSource &f : p->fileSources() )
            if( !f.vault && f.path == abs ) return true;
    return false;
}

// The folder picker: an editable combo over the vault's folders.
QComboBox *folderCombo( QWidget *parent )
{
    QComboBox *c = new QComboBox( parent );
    c->setEditable( true );
    c->addItems( vaultFolders() );
    c->setCurrentText( QStringLiteral( "Inbox" ) );
    c->setToolTip( QObject::tr( "A folder of your vault, created when it does not exist yet. "
                                "Files are never overwritten: a different file of the same "
                                "name is kept as \"name (2)\"." ) );
    return c;
}

}  // namespace

bool askAddToVault( QWidget *parent, const QStringList &names, bool usedHere, QString *into,
                    bool *reference )
{
    // The first thing that needs the vault asks for it (plan 59 §8.1).
    if( !SVaultDialog::request( parent ) ) return false;
    QDialog d( parent );
    d.setWindowTitle( QObject::tr( "Add to vault" ) );
    QVBoxLayout *v = new QVBoxLayout( &d );
    QLabel *what = new QLabel(
        names.size() == 1
            ? QObject::tr( "Copy <b>%1</b> into your vault. A file the vault already holds "
                           "(the same bytes, anywhere in it) is not copied again." )
                  .arg( names.first().toHtmlEscaped() )
            : QObject::tr( "Copy %n file(s) into your vault. A file the vault already holds "
                           "(the same bytes, anywhere in it) is not copied again.", "",
                           names.size() ),
        &d );
    what->setWordWrap( true );
    v->addWidget( what );
    QFormLayout *f = new QFormLayout;
    QComboBox *folder = folderCombo( &d );
    f->addRow( QObject::tr( "Vault folder:" ), folder );
    v->addLayout( f );
    QCheckBox *ref = new QCheckBox(
        QObject::tr( "Use the vault copy in this project (undoable)" ), &d );
    ref->setChecked( true );
    ref->setToolTip( QObject::tr( "The project then refers to the vault item by its content, "
                                  "wherever the vault keeps it, instead of to this file." ) );
    ref->setVisible( usedHere );
    v->addWidget( ref );
    QDialogButtonBox *bb =
        new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d );
    bb->button( QDialogButtonBox::Ok )->setText( QObject::tr( "Add to vault" ) );
    QObject::connect( bb, &QDialogButtonBox::accepted, &d, &QDialog::accept );
    QObject::connect( bb, &QDialogButtonBox::rejected, &d, &QDialog::reject );
    v->addWidget( bb );
    if( d.exec() != QDialog::Accepted ) return false;
    *into      = folder->currentText().trimmed();
    *reference = usedHere && ref->isChecked();
    return true;
}

void reportAdded( QWidget *parent, const QString &name )
{
    const QString rel = SAddToVaultAction::lastVaultPath();
    if( rel.isEmpty() ) {
        QMessageBox::warning( parent, QObject::tr( "Add to vault" ),
                              QObject::tr( "%1 was not added to the vault. The log says why." )
                                  .arg( name ) );
        return;
    }
    QMessageBox::information(
        parent, QObject::tr( "Add to vault" ),
        SAddToVaultAction::lastWasPresent()
            ? QObject::tr( "Your vault already holds %1, as %2." ).arg( name, rel )
            : QObject::tr( "%1 was added to your vault as %2." ).arg( name, rel ) );
}

QStringList vaultFolders()
{
    QSet<QString> dirs;
    dirs.insert( QStringLiteral( "Inbox" ) );
    for( const SVaultIndex::Item &i : SVaultIndex::instance().items() ) {
        QString d = QFileInfo( i.rel ).path();
        while( !d.isEmpty() && d != QLatin1String( "." ) ) {
            dirs.insert( d );
            d = QFileInfo( d ).path();
        }
    }
    QStringList out( dirs.begin(), dirs.end() );
    out.sort( Qt::CaseInsensitive );
    return out;
}

void addFileToVault( QWidget *parent, const QString &absPath )
{
    const QString abs = QDir::cleanPath( absPath );
    const QString name = QFileInfo( abs ).fileName();
    QString into;
    bool reference = false;
    if( !askAddToVault( parent, { name }, projectUses( currentProject(), abs ), &into, &reference ) )
        return;
    submit( new SAddToVaultAction( abs, into, reference ) );
    reportAdded( parent, name );
}

bool importIntoVault( QWidget *parent, const QString &absPath, const bool *answer )
{
    const bool headless = answer || SApplication::app().isTestCaseMode();
    if( !SVaultDialog::request( parent ) ) return false;
    const QFileInfo fi( absPath );
    bool yes = false;
    if( answer ) {
        yes = *answer;
    } else if( SApplication::app().isTestCaseMode() ) {
        qInfo().noquote() << "import into vault:" << fi.fileName()
                          << "-- the question is answered NO in a --test-case run";
    } else {
        yes = QMessageBox::question(
                  parent, QObject::tr( "Import into vault" ),
                  QObject::tr( "Import %1 into a new folder of your vault, named after it?\n\n"
                               "Nothing already in the vault is changed or overwritten." )
                      .arg( fi.fileName() ),
                  QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Yes )
              == QMessageBox::Yes;
    }
    if( !yes ) return false;
    // Not an undo step: it changes no project, and the files stay.
    QGuiApplication::setOverrideCursor( Qt::WaitCursor );
    SImportIntoVaultAction imp( absPath );
    const SApplyResult r = imp.apply( currentProject() );
    QGuiApplication::restoreOverrideCursor();
    delete r.inverse;
    const SImportIntoVaultAction::Result &res = SImportIntoVaultAction::lastResult();
    if( !r.applied ) {
        if( headless )
            qWarning().noquote() << "import into vault: nothing was imported:" << res.error;
        else
            QMessageBox::warning( parent, QObject::tr( "Import into vault" ),
                                  QObject::tr( "Nothing was imported: %1" ).arg( res.error ) );
        return false;
    }
    QString msg = QObject::tr( "%n file(s) imported into the vault folder \"%1\".", "", res.files )
                      .arg( res.into );
    if( !res.refused.isEmpty() )
        msg += QObject::tr( "\n\n%n file(s) could not be imported (encrypted or Deflate64 "
                            "entries, for instance); the details say which and why.",
                            "", res.refused.size() );
    if( headless ) {
        qInfo().noquote() << "import into vault:" << msg.simplified();
        return true;
    }
    QMessageBox box( parent );
    box.setWindowTitle( QObject::tr( "Import into vault" ) );
    box.setIcon( res.refused.isEmpty() ? QMessageBox::Information : QMessageBox::Warning );
    box.setText( msg );
    if( !res.refused.isEmpty() || !res.skipped.isEmpty() )
        box.setDetailedText( ( res.refused + res.skipped ).join( QStringLiteral( "\n" ) ) );
    box.exec();
    return true;
}

void convertOutsideFiles( QWidget *parent, SProject *project )
{
    if( !project ) return;
    const QVector<sselfcontained::OutsideFile> files = sselfcontained::outsideFiles( project );
    if( files.isEmpty() ) return;
    const bool vault = SVaultIndex::instance().isActive();

    QDialog d( parent );
    d.setWindowTitle( QObject::tr( "Convert outside files" ) );
    d.resize( 720, 420 );
    QVBoxLayout *v = new QVBoxLayout( &d );
    QLabel *intro = new QLabel(
        QObject::tr( "These files are referenced by their place on this computer, outside "
                     "the project folder. Choose for each: add it to your vault and refer to "
                     "it there (by its content), or copy it into the project folder. The "
                     "originals stay where they are. One undo puts every reference back." ),
        &d );
    intro->setWordWrap( true );
    v->addWidget( intro );

    QTreeWidget *tree = new QTreeWidget( &d );
    tree->setHeaderLabels( { QObject::tr( "File" ), QObject::tr( "Used by" ),
                             QObject::tr( "Convert" ) } );
    tree->setRootIsDecorated( false );
    QList<QComboBox *> combos;
    for( const sselfcontained::OutsideFile &o : files ) {
        QTreeWidgetItem *it = new QTreeWidgetItem( tree );
        it->setText( 0, QDir::toNativeSeparators( o.path ) );
        it->setToolTip( 0, QDir::toNativeSeparators( o.path ) );
        QStringList uses;
        if( o.clips ) uses << QObject::tr( "clips" );
        if( o.layers ) uses << QObject::tr( "%n sampler layer(s)", "", o.layers );
        it->setText( 1, uses.join( QStringLiteral( ", " ) ) );
        QComboBox *c = new QComboBox( tree );
        c->addItem( QObject::tr( "Add to vault and reference" ), 1 );
        c->addItem( QObject::tr( "Collect into the project" ), 2 );
        c->addItem( QObject::tr( "Leave as it is" ), 0 );
        if( !vault ) {
            // No vault: the vault choice is greyed, with the reason.
            c->setItemData( 0, 0, Qt::UserRole - 1 );
            c->setItemText( 0, QObject::tr( "Add to vault and reference (no vault)" ) );
            c->setCurrentIndex( 1 );
        }
        if( o.missing ) {
            c->clear();
            c->addItem( QObject::tr( "Missing on this computer" ), 0 );
            c->setEnabled( false );
        }
        tree->setItemWidget( it, 2, c );
        combos << c;
    }
    tree->header()->setSectionResizeMode( 0, QHeaderView::Stretch );
    v->addWidget( tree, 1 );

    QFormLayout *f = new QFormLayout;
    QComboBox *folder = folderCombo( &d );
    folder->setEnabled( vault );
    f->addRow( QObject::tr( "Vault folder for the files added:" ), folder );
    v->addLayout( f );

    QDialogButtonBox *bb =
        new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d );
    bb->button( QDialogButtonBox::Ok )->setText( QObject::tr( "Convert" ) );
    QObject::connect( bb, &QDialogButtonBox::accepted, &d, &QDialog::accept );
    QObject::connect( bb, &QDialogButtonBox::rejected, &d, &QDialog::reject );
    v->addWidget( bb );
    if( d.exec() != QDialog::Accepted ) return;

    QList<SConvertOutsideMediaAction::Choice> choices;
    for( int i = 0; i < files.size(); ++i ) {
        const int to = combos.at( i )->currentData().toInt();
        if( to == 0 || files.at( i ).missing ) continue;
        choices << SConvertOutsideMediaAction::Choice( files.at( i ).path, to == 1 );
    }
    if( choices.isEmpty() ) return;
    submit( new SConvertOutsideMediaAction( choices, folder->currentText().trimmed() ) );
}

}  // namespace svaultentryui
