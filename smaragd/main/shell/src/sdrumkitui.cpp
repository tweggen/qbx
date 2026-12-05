#include "app/shell/sdrumkitui.h"

#include "app/actions/saction.h"
#include "app/actions/sactionhistory.h"
#include "app/actions/sactionregistry.h"
#include "app/actions/scompositeaction.h"
#include "app/media/smediaregistry.h"
#include "app/media/smediasource.h"
#include "app/mediabrowser/smediabrowserpanel.h"
#include "app/model/splacements.h"
#include "app/model/sproject.h"
#include "app/objects/mixer/sstdmixer.h"
#include "app/objects/sampler/smapdrumfolderaction.h"
#include "app/objects/sampler/ssamplerprogram.h"
#include "app/objects/sampler/ssamplerslots.h"
#include "app/objects/track/sinsertpluginaction.h"
#include "app/objects/track/spluginchain.h"
#include "app/objects/track/spluginslot.h"
#include "app/objects/track/strack.h"
#include "app/shell/sapplication.h"
#include "app/shell/sdrumkitreportdialog.h"
#include "app/shell/ssamplerwiring.h"

#include "tw/plugins/twplugindescriptor.h"
#include "tw/sampler/twsamplerregistry.h"

#include <QAction>
#include <QApplication>
#include <QDebug>
#include <QDir>
#include <QDomDocument>
#include <QFileDialog>
#include <QFileInfo>
#include <QMenu>
#include <QMessageBox>
#include <QPointer>
#include <QStandardPaths>

#include <memory>
#include <optional>

// "Build drum kit from folder…" (QBX-351 stage 3). See the header; the rules
// are objects/sampler CONTRACT invariant 40.

namespace sdrumkitui {

namespace {

struct Seams {
    std::optional<QString> folder;    // queued chooser answer
    std::optional<bool>    replace;   // queued question answer
    QString                question;  // the last one put
    QString                message;   // the last outcome told
};

Seams &seams()
{
    static Seams s;
    return s;
}

// Where the chooser starts: the last folder chosen this session.
QString &lastFolder()
{
    static QString f;
    return f;
}

bool testCase() { return SApplication::app().isTestCaseMode(); }

void tell( const QString &text )
{
    seams().message = text;
    qInfo().noquote() << "drum kit from folder:" << text;
}

// ONE verb from its tag and attributes, through the registry and readXml (the
// path a .qxa takes), so the attributes are spelled once, in the verb.
SAction *verb( const QString &tag, const QList<QPair<QString, QString>> &attrs )
{
    QDomDocument doc;
    QDomElement e = doc.createElement( tag );
    for( const auto &a : attrs ) e.setAttribute( a.first, a.second );
    std::unique_ptr<SAction> act( SActionRegistry::instance().create( tag ) );
    if( !act || !act->readXml( e, 1 ) ) return nullptr;
    return act.release();
}

// Submit `act`; true when it was applied. The refusal's reason is the
// mapper's own (SMapDrumFolderAction::lastRefusal) when the mapper refused.
bool submit( SAction *act, QString *why )
{
    SApplication &app = SApplication::app();
    SActionHistory *h = app.actionHistory();
    const int before = h ? h->rejectedCount() : 0;
    SMapDrumFolderAction::clearLastRefusal();
    app.submitAction( act );
    const int after = h ? h->rejectedCount() : 0;
    if( after == before ) return true;
    const QString r = SMapDrumFolderAction::lastRefusal();
    if( why )
        *why = r.isEmpty() ? QCoreApplication::translate( "sdrumkitui",
                                                          "it was refused (the log says why)" )
                           : r;
    return false;
}

STrack *trackAt( SProject *project, const QString &trackPath )
{
    QString root;
    return dynamic_cast<STrack *>( splacements::laneBySpec( project, trackPath, root ) );
}

// Ask, or take the queued answer. A --test-case run with nothing queued
// answers NO: a modal there would never return.
bool askReplace( QWidget *parent, const QString &question )
{
    seams().question = question;
    if( seams().replace ) {
        const bool r = *seams().replace;
        seams().replace.reset();
        return r;
    }
    if( testCase() ) {
        qWarning().noquote() << "drum kit from folder: no answer queued for the question, so NO:"
                             << question;
        return false;
    }
    return QMessageBox::question( parent ? parent->window() : nullptr,
                                  QCoreApplication::translate( "sdrumkitui", "Build drum kit from folder" ),
                                  question, QMessageBox::Yes | QMessageBox::No,
                                  QMessageBox::No ) == QMessageBox::Yes;
}

// The kit is on the program now: read its report and show it.
Outcome finish( QWidget *parent, SProject *project, Outcome o, const QString &folder )
{
    QString why;
    SSamplerProgram *prog = ssampler::programAt( project, QString(), o.trackPath, o.slotIndex, false, &why );
    if( prog ) {
        o.report = prog->drumMapReport();
        o.zones  = int( prog->model().zoneCount() );
    }
    STrack *track = trackAt( project, o.trackPath );
    const QString where = track ? track->getSName() : o.trackPath;
    const QString name  = QFileInfo( folder ).fileName();
    SDrumKitReportDialog::showReport( parent, folder, where, o.report );
    tell( QCoreApplication::translate( "sdrumkitui", "Drum kit from “%1” on “%2”: %3 keys. "
                                                     "The report says what went where." )
              .arg( name, where )
              .arg( o.zones ) );
    o.ok = true;
    return o;
}

// The folder as the mapper takes it: a LOCAL, absolute path (proposal 38's
// placement rule; a relative one would be read against the project).
QString localFolder( const QString &folder )
{
    return QDir::cleanPath( QFileInfo( folder ).absoluteFilePath() );
}

}  // namespace

// ------------------------------------------------------------------ the seams

void queueFolder( const QString &path ) { seams().folder = path; }
void queueReplaceAnswer( bool replace ) { seams().replace = replace; }
QString lastQuestion() { return seams().question; }
QString lastMessage() { return seams().message; }
void resetSeams() { seams() = Seams(); }

// ------------------------------------------------------------------ the flow

QString chooseFolder( QWidget *parent )
{
    if( seams().folder ) {
        const QString f = *seams().folder;
        seams().folder.reset();
        if( !f.isEmpty() ) lastFolder() = localFolder( f );
        return f.isEmpty() ? QString() : localFolder( f );
    }
    if( testCase() ) {
        qWarning().noquote() << "drum kit from folder: no folder queued, so the chooser is cancelled";
        return QString();
    }
    const QString start = lastFolder().isEmpty()
                              ? QStandardPaths::writableLocation( QStandardPaths::MusicLocation )
                              : lastFolder();
    const QString dir = QFileDialog::getExistingDirectory(
        parent ? parent->window() : nullptr,
        QCoreApplication::translate( "sdrumkitui", "Build drum kit from folder" ), start );
    if( dir.isEmpty() ) return QString();
    lastFolder() = localFolder( dir );
    return lastFolder();
}

QString replaceQuestion( SProject *project, const QString &trackPath, int slotIndex,
                         const QString &folder )
{
    SSamplerProgram *prog = ssampler::programAt( project, QString(), trackPath, slotIndex, false, nullptr );
    const int zones = prog ? int( prog->model().zoneCount() ) : 0;
    if( zones <= 0 ) return QString();
    STrack *track = trackAt( project, trackPath );
    const QString where = track ? track->getSName() : trackPath;
    const QString name = QFileInfo( folder ).fileName();
    return zones == 1
               ? QCoreApplication::translate( "sdrumkitui",
                                              "“%1” plays 1 zone. A drum kit from “%2” replaces it. "
                                              "Replace it? (Undo puts it back.)" )
                     .arg( where, name )
               : QCoreApplication::translate( "sdrumkitui",
                                              "“%1” plays %2 zones. A drum kit from “%3” replaces "
                                              "them all. Replace them? (Undo puts them back.)" )
                     .arg( where )
                     .arg( zones )
                     .arg( name );
}

Outcome buildOnInstance( QWidget *parent, const QString &trackPath, int slotIndex,
                         const QString &given )
{
    Outcome o;
    o.trackPath = trackPath;
    o.slotIndex = slotIndex;
    SProject *project = SApplication::app().getCurrentProject();
    const QString folder = localFolder( given );
    if( !project || trackPath.isEmpty() || slotIndex < 0 ) {
        o.why = QCoreApplication::translate( "sdrumkitui", "the instrument is no longer in the project" );
        tell( QCoreApplication::translate( "sdrumkitui", "No drum kit was built: %1." ).arg( o.why ) );
        return o;
    }
    seams().question.clear();
    const QString question = replaceQuestion( project, trackPath, slotIndex, folder );
    if( !question.isEmpty() && !askReplace( parent, question ) ) {
        o.cancelled = true;
        tell( QCoreApplication::translate( "sdrumkitui", "Kept the program: no drum kit was built." ) );
        return o;
    }
    SAction *map = verb( QStringLiteral( "map-drum-folder" ),
                         { { QStringLiteral( "trackPath" ), trackPath },
                           { QStringLiteral( "slotIndex" ), QString::number( slotIndex ) },
                           { QStringLiteral( "path" ), folder } } );
    if( !map ) {
        o.why = QStringLiteral( "map-drum-folder is not registered" );
        tell( o.why );
        return o;
    }
    // The scan decodes every file on this thread (invariant 36): say so.
    QApplication::setOverrideCursor( Qt::WaitCursor );
    const bool ok = submit( map, &o.why );
    QApplication::restoreOverrideCursor();
    if( !ok ) {
        tell( QCoreApplication::translate( "sdrumkitui", "No drum kit was built from “%1”: %2" )
                  .arg( QFileInfo( folder ).fileName(), o.why ) );
        if( !testCase() )
            QMessageBox::warning( parent ? parent->window() : nullptr,
                                  QCoreApplication::translate( "sdrumkitui", "Build drum kit from folder" ),
                                  seams().message );
        return o;
    }
    return finish( parent, project, o, folder );
}

Outcome buildOnNewTrack( QWidget *parent, const QString &root, const QString &given )
{
    Outcome o;
    SProject *project = SApplication::app().getCurrentProject();
    const QString folder = localFolder( given );
    auto *mixer = dynamic_cast<SStdMixer *>( splacements::rootNamed( project, root ) );
    audio::twPluginDescriptor desc;
    if( !project || !mixer ) {
        o.why = QCoreApplication::translate( "sdrumkitui", "there is no track list to add a track to" );
    } else if( !audio::pluginRegistry().findByUid( audio::kBuiltinPluginFormat, audio::kNassauDigitalUid,
                                                   desc ) ) {
        o.why = QCoreApplication::translate( "sdrumkitui", "the sampler is not available" );
    }
    if( !o.why.isEmpty() ) {
        tell( QCoreApplication::translate( "sdrumkitui", "No drum kit was built: %1." ).arg( o.why ) );
        return o;
    }
    // add-track appends at the end of the root's top level, so the new track's
    // path is the count before it (saddtrackaction.cpp), qualified by its root.
    const int index = mixer->getNTracks();
    o.trackPath = root.isEmpty() ? QString::number( index ) : QStringLiteral( "%1:%2" ).arg( root ).arg( index );
    o.slotIndex = 0;   // an instrument lands in slot 0 (insert-plugin)

    QList<QPair<QString, QString>> addAttrs = { { QStringLiteral( "index" ), QStringLiteral( "-1" ) } };
    if( !root.isEmpty() ) addAttrs << qMakePair( QStringLiteral( "arrangement" ), root );
    QList<SAction *> steps;
    steps << verb( QStringLiteral( "add-track" ), addAttrs );
    // The track is named after the user's folder, as the program is.
    steps << verb( QStringLiteral( "set-track-name" ),
                   { { QStringLiteral( "trackPath" ), o.trackPath },
                     { QStringLiteral( "name" ), QFileInfo( folder ).fileName() } } );
    steps << new SInsertPluginAction( o.trackPath, 0, desc );
    steps << verb( QStringLiteral( "map-drum-folder" ),
                   { { QStringLiteral( "trackPath" ), o.trackPath },
                     { QStringLiteral( "slotIndex" ), QStringLiteral( "0" ) },
                     { QStringLiteral( "path" ), folder } } );
    if( steps.contains( nullptr ) ) {
        qDeleteAll( steps );
        o.why = QStringLiteral( "a verb of the new-track step is not registered" );
        tell( o.why );
        return o;
    }
    // ONE composite: one undo takes the kit and the track back, and a mapping
    // the verb refuses rolls the track back with it (scompositeaction.h).
    QApplication::setOverrideCursor( Qt::WaitCursor );
    const bool ok = submit( new SCompositeAction( steps ), &o.why );
    QApplication::restoreOverrideCursor();
    if( !ok ) {
        tell( QCoreApplication::translate( "sdrumkitui", "No drum kit was built from “%1”: %2" )
                  .arg( QFileInfo( folder ).fileName(), o.why ) );
        if( !testCase() )
            QMessageBox::warning( parent ? parent->window() : nullptr,
                                  QCoreApplication::translate( "sdrumkitui", "Build drum kit from folder" ),
                                  seams().message );
        return o;
    }
    return finish( parent, project, o, folder );
}

// ------------------------------------------------------------------ targets

QVector<Target> targets( SProject *project )
{
    QVector<Target> out;
    const QString root = SApplication::app().activeSelectionRoot();
    auto *mixer = project ? dynamic_cast<SStdMixer *>( splacements::rootNamed( project, root ) ) : nullptr;

    Target sel;
    sel.id   = QStringLiteral( "selected" );
    sel.root = root;
    STrack *track = mixer ? mixer->getSelectedTrack() : nullptr;
    if( !track ) {
        sel.why = QCoreApplication::translate( "sdrumkitui", "select a track that plays the sampler" );
        sel.label = QCoreApplication::translate( "sdrumkitui",
                                                 "Build drum kit from folder on the selected track" );
    } else {
        sel.label = QCoreApplication::translate( "sdrumkitui", "Build drum kit from folder on “%1”" )
                        .arg( track->getSName() );
        SPluginChain *chain = track->getPluginChain();
        for( int i = 0; chain && i < chain->getSlotCount(); ++i )
            if( ssamplerwiring::slotHostsNassauDigital( chain->getSlotAt( i ) ) ) {
                sel.slotIndex = i;
                break;
            }
        if( sel.slotIndex < 0 )
            sel.why = QCoreApplication::translate( "sdrumkitui", "“%1” has no sampler" ).arg( track->getSName() );
        else
            sel.trackPath = splacements::specOf( project, track );
    }
    sel.enabled = sel.why.isEmpty() && !sel.trackPath.isEmpty();
    if( !sel.why.isEmpty() ) sel.label += QStringLiteral( " — " ) + sel.why;
    out << sel;

    Target add;
    add.id      = QStringLiteral( "new" );
    add.root    = root;
    add.label   = QCoreApplication::translate( "sdrumkitui",
                                           "Build drum kit from folder on a new track" );
    add.enabled = mixer != nullptr;
    if( !add.enabled ) {
        add.why = QCoreApplication::translate( "sdrumkitui", "open a project first" );
        add.label += QStringLiteral( " — " ) + add.why;
    }
    out << add;
    return out;
}

}  // namespace sdrumkitui

// ------------------------------------------------------------- the browser item

namespace sdrumkitui {

bool rowIsLocalFolder( const SMediaBrowserRow &row )
{
    if( !row.isDir || row.path.isEmpty() ) return false;
    // mimeForItem's `file:` rule, asked of the row's source: one that names
    // a payload of its own (the vault's vaultitem:) or needs a fetch (WebDAV)
    // has paths that are not this file system's. Asked by CAPABILITY, never
    // by the id "local" (mediabrowser CONTRACT inv. 4).
    SMediaSource *src = SMediaRegistry::instance().source( row.sourceId );
    if( !src ) return false;
    if( !src->dragPayload( row.path ).isEmpty() ) return false;
    return !( src->caps() & SMediaSource::NeedsFetch );
}

// THE MEDIA BROWSER'S FOLDER ITEMS (QBX-351 stage 3), a row-menu PROVIDER on
// the dock's seam (QBX-370, mediabrowser CONTRACT item 13): the dock is "the
// dock and nothing else" and learns no sampler; the shell sees both. Offered
// on a LOCAL FOLDER row only (the mapper takes a local path, proposal 38):
// one item per target. A scripted answer (the seam's `answer`) stands in for
// the user at the replace question.
void installBrowserMenu( SMediaBrowserPanel *panel )
{
    if( !panel ) return;
    panel->addRowMenuProvider( []( QMenu *menu, const SMediaBrowserRow &row,
                                   SMediaBrowserPanel *p ) {
        if( !rowIsLocalFolder( row ) ) return;
        const QString folder = row.path;
        for( const Target &t : targets( SApplication::app().getCurrentProject() ) ) {
            QAction *a = menu->addAction( t.label );
            a->setObjectName( QStringLiteral( "drum-kit-" ) + t.id );
            a->setEnabled( t.enabled );
            QPointer<SMediaBrowserPanel> parent( p );
            QObject::connect( a, &QAction::triggered, a, [t, folder, parent]() {
                if( parent && parent->scriptedAnswer() )
                    queueReplaceAnswer( *parent->scriptedAnswer() );
                if( t.id == QLatin1String( "new" ) )
                    buildOnNewTrack( parent.data(), t.root, folder );
                else
                    buildOnInstance( parent.data(), t.trackPath, t.slotIndex, folder );
            } );
        }
    } );
}

}  // namespace sdrumkitui
