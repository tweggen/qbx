#include "app/objects/sampler/smapdrumfolderaction.h"

#include "app/actions/sactionregistry.h"
#include "app/media/smediaarchive.h"
#include "app/media/smediadrop.h"
#include "app/model/sappcontext.h"
#include "app/model/sfilepathref.h"
#include "app/model/sproject.h"
#include "app/model/svaultref.h"
#include "app/objects/sampler/sdrumaudio.h"
#include "app/objects/sampler/sdrumkitmap.h"
#include "app/objects/sampler/ssamplerlibraryactions.h"
#include "app/objects/sampler/ssamplerprogram.h"

#include "tw/sampler/twsamplerprogrammodel.h"
#include "tw/sources/twsamplesource.h"

#include <QDebug>
#include <QDir>
#include <QDirIterator>
#include <QDomElement>
#include <QFileInfo>
#include <QHash>
#include <QLocale>
#include <QSet>

#include <functional>
#include <string>
#include <vector>

using audio::twSamplerAttrs;
using audio::twSamplerEdit;
using audio::twSamplerProgramModel;
using audio::twSamplerScope;

namespace {

// The folder, resolved as a file layer's `file:` path is (ssamplerprogram.cpp,
// resolveFileSrc): absolute as given; next to the action script (the
// project's sample base dir); next to the project file; else the cwd. So
// `path` + a file below it, written into a layer, resolves to that file.
// A ZIP (QBX-351 stage 4) is resolved the same way, as a FILE.
QString resolveFolder( SProject *project, const QString &given, bool file = false )
{
    auto there = [file]( const QString &c ) {
        const QFileInfo fi( c );
        return file ? fi.isFile() : fi.isDir();
    };
    if( QFileInfo( given ).isAbsolute() ) return QDir::cleanPath( given );
    if( project ) {
        const QString base = project->sampleBaseDir();
        if( !base.isEmpty() ) {
            const QString c = QDir::cleanPath( QDir( base ).filePath( given ) );
            if( there( c ) ) return c;
        }
        if( !project->projectFilePath().isEmpty() ) {
            const QString c = SFilePathRef::fromStored( given, project->projectFilePath() );
            if( there( c ) ) return c;
        }
    }
    return QDir::cleanPath( QDir::current().filePath( given ) );
}

// The extensions twSampleSource decodes (its own fast WAV path and libsndfile).
bool isAudioName( const QString &name )
{
    static const QSet<QString> ext = { "wav", "wave", "aif", "aiff", "aifc", "flac",
                                       "ogg", "oga", "opus", "mp3" };
    return ext.contains( QFileInfo( name ).suffix().toLower() );
}

bool isHiddenPath( const QString &relPath, const QFileInfo &fi )
{
    if( fi.isHidden() ) return true;
    for( const QString &seg : relPath.split( QLatin1Char( '/' ), Qt::SkipEmptyParts ) )
        if( seg.startsWith( QLatin1Char( '.' ) ) || seg == QLatin1String( "__MACOSX" ) )
            return true;
    return false;
}

struct Scan {
    QVector<sdrumkit::Input> inputs;
    int hidden = 0, notAudio = 0, undecodable = 0;
    int skipped() const { return hidden + notAudio + undecodable; }
};

// What a decoded file SOUNDS like (sdrumaudio.h), filled into `in`: the
// channels averaged to mono at the file's own rate. Only a file short enough
// to be a one-shot is analysed; a longer one is listed not-one-shot anyway.
void analyse( const twSampleSource &src, double maxSeconds, sdrumkit::Input &in )
{
    const int frames = (int)src.length(), channels = (int)src.channels();
    if( frames <= 0 || channels <= 0 || in.seconds > maxSeconds ) return;
    std::vector<float> mono( (size_t)frames, 0.0f );
    for( int c = 0; c < channels; ++c ) {
        const sample_t *d = src.channelData( c );
        if( !d ) return;
        for( int i = 0; i < frames; ++i ) mono[(size_t)i] += d[i] / (float)channels;
    }
    const sdrumkit::AudioFeatures f = sdrumkit::analyseAudio( mono.data(), frames, src.sampleRate() );
    in.analysed = f.valid;
    in.audio    = sdrumkit::classifyAudio( f );
    in.pitch    = f.pitch;
    in.features = sdrumkit::featuresText( f );
    in.hat      = sdrumkit::hatByDecay( f );   // QBX-366: used only for a name that says just "hat"
}

// `only` (non-empty): scan just these files (absolute, clean), the ones an
// archive's extraction wrote, so a folder that already held other files
// (an earlier extraction of another archive of the same name) maps only what
// THIS archive brought.
Scan scanFolder( const QString &root, bool useAudio, double maxSeconds,
                 const QSet<QString> &only = QSet<QString>() )
{
    Scan s;
    tw303aEnvironment *env = SAppContext::hasInstance() ? SAppContext::get().get303aEnvironment()
                                                        : nullptr;
    const QDir dir( root );
    QDirIterator it( root, QDir::Files | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                     QDirIterator::Subdirectories );
    while( it.hasNext() ) {
        it.next();
        const QFileInfo fi  = it.fileInfo();
        if( !only.isEmpty() && !only.contains( QDir::cleanPath( fi.filePath() ) ) ) continue;
        const QString   rel = dir.relativeFilePath( fi.filePath() );
        if( isHiddenPath( rel, fi ) ) {
            ++s.hidden;
            continue;
        }
        if( !isAudioName( rel ) ) {
            ++s.notAudio;
            continue;
        }
        sdrumkit::Input in;
        in.relPath = rel;
        if( env ) {
            // The decoder every sample in the app goes through: what it cannot
            // read, the sampler cannot play.
            twSampleSource src( *env, fi.filePath() );
            if( !src.wasLoaded() || src.sampleRate() <= 0 ) {
                ++s.undecodable;
                continue;
            }
            in.seconds = (double)src.length() / (double)src.sampleRate();
            if( useAudio ) analyse( src, maxSeconds, in );
        }
        s.inputs << in;
    }
    return s;
}

struct Built {
    twSamplerAttrs              zone;
    std::vector<twSamplerAttrs> layers;
};

// WHERE EACH SAMPLE COMES FROM (QBX-371, invariant 41; plan 59's rule that a
// project never newly references a file outside it by path). Per planned
// file, the first that applies:
//   - INSIDE THE PROJECT's folder: used in place, `file:` + its spelling
//     relative to the project file (SFilePathRef::toStored);
//   - a VAULT ITEM (plan 59 V4, QBX-361; svaultref::itemAt): `vault:<hash>`,
//     the reference, never a path into the vault (D6);
//   - anywhere else: COPIED into <project>/media/<folder name>/ (its
//     subfolders kept) by the media browser's copy rules,
//     smediadrop::materialiseIntoDir -- "(2)" on a clash, the same bytes
//     reused, nothing overwritten -- and `file:` + the copy's project-relative
//     spelling. An untitled project has nowhere to copy to: refused.
struct Placement {
    QHash<QString, QString> src;        // relPath -> the layer's src
    QStringList             toCopy;     // relPaths that need a copy
    int copied = 0, reused = 0, vault = 0, inPlace = 0;
    QString into;                       // project-relative media folder, "" = none
    // `samples|copied=N|reused=R|vault=V|in-place=P|into=<media folder or ->`,
    // the report's last line (sdrumkitmap.cpp's grammar, appended).
    QString line() const
    {
        return QStringLiteral( "samples|copied=%1|reused=%2|vault=%3|in-place=%4|into=%5" )
            .arg( copied ).arg( reused ).arg( vault ).arg( inPlace )
            .arg( into.isEmpty() ? QStringLiteral( "-" ) : into );
    }
};

// `path` resolved through symbolic links when it exists, so "inside" is asked
// of the real folders (macOS's /tmp, a linked home).
QString realPath( const QString &path )
{
    const QString c = QFileInfo( path ).canonicalFilePath();
    return c.isEmpty() ? QDir::cleanPath( QFileInfo( path ).absoluteFilePath() ) : c;
}

bool insideDir( const QString &abs, const QString &dir )
{
    return !dir.isEmpty() && ( abs == dir || abs.startsWith( dir + QLatin1Char( '/' ) ) );
}

// Decides where every planned file comes from, copying nothing yet.
Placement placementOf( SProject *project, const sdrumkit::Plan &plan, const QString &folder )
{
    Placement p;
    const QString projectFile = project ? project->projectFilePath() : QString();
    const QString projectDir  = projectFile.isEmpty() ? QString() : realPath( project->projectDir() );
    for( const sdrumkit::PlanZone &z : plan.zones )
        for( const sdrumkit::PlanLayer &l : z.layers ) {
            const QString abs = QDir::cleanPath( folder + QLatin1Char( '/' ) + l.relPath );
            if( insideDir( realPath( abs ), projectDir ) ) {
                p.src.insert( l.relPath, QStringLiteral( "file:" ) +
                                             SFilePathRef::toStored( abs, projectFile ) );
                ++p.inPlace;
                continue;
            }
            const SVaultRef item = svaultref::itemAt( abs );
            if( item.isValid() ) {
                p.src.insert( l.relPath, SVaultRef::srcOf( item.hash ) );
                ++p.vault;
                continue;
            }
            p.toCopy << l.relPath;
        }
    return p;
}

// Copies `p.toCopy` into <project>/media/<folder name>/. False with `why` on
// the first copy that fails (the copies made so far stay, as every copy does).
bool copyInto( SProject *project, const QString &folder, Placement *p, QString *why )
{
    if( p->toCopy.isEmpty() ) return true;
    const QString projectFile = project->projectFilePath();
    const QString top = QDir( project->projectDir() )
                            .filePath( QStringLiteral( "media/" ) +
                                       smediadrop::sanitiseFileName( QFileInfo( folder ).fileName() ) );
    p->into = SFilePathRef::toStored( top, projectFile );
    QHash<QString, QSet<QString>> before;   // dir -> the files there before this pass
    for( const QString &rel : p->toCopy ) {
        const QString abs = QDir::cleanPath( folder + QLatin1Char( '/' ) + rel );
        // The file's subfolders below the kit, each sanitised as a name is.
        QString dir = top;
        const QStringList segs = rel.split( QLatin1Char( '/' ), Qt::SkipEmptyParts );
        for( int i = 0; i + 1 < segs.size(); ++i )
            dir = QDir( dir ).filePath( smediadrop::sanitiseFileName( segs[i] ) );
        dir = QDir::cleanPath( dir );
        if( !before.contains( dir ) ) {
            QSet<QString> have;
            for( const QFileInfo &fi : QDir( dir ).entryInfoList( QDir::Files | QDir::Hidden ) )
                have.insert( QDir::cleanPath( fi.absoluteFilePath() ) );
            before.insert( dir, have );
        }
        QString w;
        const QString to = smediadrop::materialiseIntoDir( abs, QFileInfo( abs ).fileName(), dir, {}, &w );
        if( to.isEmpty() ) {
            if( why ) *why = w;
            return false;
        }
        if( before.value( dir ).contains( QDir::cleanPath( to ) ) ) ++p->reused;
        else ++p->copied;
        p->src.insert( rel, QStringLiteral( "file:" ) + SFilePathRef::toStored( to, projectFile ) );
    }
    return true;
}

// The zones of the plan, each layer's src from `srcOf( relPath )`.
QVector<Built> buildZones( const sdrumkit::Plan &plan,
                           const std::function<QString( const QString & )> &srcOf )
{
    QVector<Built> out;
    for( const sdrumkit::PlanZone &z : plan.zones ) {
        Built b;
        const std::string key = std::to_string( z.key );
        b.zone = { { "keyLo", key }, { "keyHi", key }, { "rootKey", key },
                   { "keyTrack", "0" }, { "mode", "oneshot" } };
        if( z.choke > 0 ) b.zone.emplace_back( "choke", std::to_string( z.choke ) );
        for( const sdrumkit::PlanLayer &l : z.layers ) {
            twSamplerAttrs la = { { "src", srcOf( l.relPath ).toStdString() } };
            if( l.velLo != 1 ) la.emplace_back( "velLo", std::to_string( l.velLo ) );
            if( l.velHi != 127 ) la.emplace_back( "velHi", std::to_string( l.velHi ) );
            if( l.rrGroup != 0 ) la.emplace_back( "rrGroup", std::to_string( l.rrGroup ) );
            b.layers.push_back( la );
        }
        out << b;
    }
    return out;
}

// The replacement on a program of its own: every zone out, the kit in, the
// name set. False with `err` (the core's reason).
bool replaceProgram( twSamplerProgramModel &m, const QVector<Built> &zones, const std::string &name,
                     std::string *err )
{
    for( std::uint32_t id : m.zoneIds() ) {
        std::string xml;
        std::size_t at = 0;
        if( !m.removeZone( id, &xml, &at, err ) ) return false;
    }
    for( const Built &b : zones )
        if( m.addZone( b.zone, b.layers, err ) == 0 ) return false;
    twSamplerEdit e;
    e.attr  = "name";
    e.value = name;
    return m.set( twSamplerScope::Program, false, {}, { e }, nullptr, err );
}

// The same replacement recorded in a library's overlay (invariant 35).
bool replaceLibrary( audio::twSamplerLibrary &lib, const QVector<Built> &zones,
                     const std::string &name, std::string *err )
{
    for( std::uint32_t id : lib.applied().zoneIds() )
        if( !lib.recordHideZone( id, err ) ) return false;
    for( const Built &b : zones )
        if( lib.recordAddZone( b.zone, b.layers, err ) == 0 ) return false;
    twSamplerEdit e;
    e.attr  = "name";
    e.value = name;
    return lib.recordSet( twSamplerScope::Program, false, {}, { e }, err );
}

SAction *restoreOf( const QString &trackPath, int slotIndex, const SSamplerProgram::ProgramState &s )
{
    return new SRestoreSamplerStateAction( trackPath, slotIndex, s.library, s.program, s.base,
                                           s.overlay );
}

}  // namespace

namespace {
QString &lastRefusalText()
{
    static QString t;
    return t;
}
}  // namespace

QString SMapDrumFolderAction::lastRefusal() { return lastRefusalText(); }
void SMapDrumFolderAction::clearLastRefusal() { lastRefusalText().clear(); }

SApplyResult SMapDrumFolderAction::refuseNoted( const QString &words, const QString &why ) const
{
    lastRefusalText() = words;
    return refuse( why );
}

SApplyResult SMapDrumFolderAction::refuseNoted( const QString &why ) const
{
    return refuseNoted( why, why );
}

SApplyResult SMapDrumFolderAction::apply( SProject *project )
{
    QString why;

    // THE REDO: the very state the first apply left. On a slot with no
    // program object yet the object is CREATED, as the first apply creates
    // it (QBX-351 stage 3): the redo of the browser's new-track composite
    // re-runs add-track and insert-plugin, so the slot it lands on is a NEW
    // one, which has none. A library state cannot be put on a new object.
    if( done_ ) {
        SSamplerProgram *prog = program( project, !doneLibrary_, &why );
        if( !prog ) return refuseNoted( why );
        const SSamplerProgram::ProgramState before = prog->programState();
        SSamplerProgram::ProgramState after;
        after.library = doneLibrary_;
        after.program = doneProgram_;
        after.base    = doneBase_;
        after.overlay = doneOverlay_;
        if( !prog->restoreProgramState( after, &why ) ) return refuseNoted( why );
        prog->setDrumMapReport( doneReport_ );
        qInfo().noquote() << QStringLiteral( "map-drum-folder: track %1 slot %2: the kit from \"%3\" "
                                             "put back" )
                                 .arg( trackPath_ ).arg( slotIndex_ ).arg( path_ );
        return { true, restoreOf( trackPath_, slotIndex_, before ) };
    }

    if( path_.isEmpty() ) return refuseNoted( QStringLiteral( "map-drum-folder needs path=" ) );

    // A ZIP (QBX-351 stage 4, invariant 42) is EXTRACTED INTO THE PROJECT
    // first (the author's decision of 2026-12-05: the destination follows
    // where the user imports to; the vault's way in is import-into-vault, then
    // this verb over the new vault folder), into <project>/media/<archive
    // name>/ by the one decompressor, and the kit is mapped from what it
    // wrote, in place.
    QString folder;
    QSet<QString> extracted;
    QStringList archiveLines;
    int archiveSkipped = 0;
    if( smediaarchive::isZipPath( path_ ) ) {
        const QString zip = resolveFolder( project, path_, true );
        if( !QFileInfo( zip ).isFile() )
            return refuseNoted( QStringLiteral( "the archive is not there" ),
                                QStringLiteral( "\"%1\" is not a file (resolved to \"%2\")" ).arg( path_, zip ) );
        if( !project || project->projectFilePath().isEmpty() )
            return refuseNoted( QStringLiteral( "the project has never been saved: save it first, so "
                                                "the archive can be extracted into it" ),
                                QStringLiteral( "\"%1\": an untitled project has no folder to extract "
                                                "the archive into: save the project first" )
                                    .arg( path_ ) );
        QString base = smediadrop::sanitiseFileName( QFileInfo( zip ).completeBaseName() );
        if( base.startsWith( QLatin1Char( '.' ) ) ) base.prepend( QLatin1Char( '_' ) );   // never hidden
        folder = QDir::cleanPath( QDir( project->projectDir() )
                                      .filePath( QStringLiteral( "media/" ) + base ) );
        const smediaarchive::Result x = smediaarchive::extractZip( zip, folder );
        if( !x.opened )
            return refuseNoted( QStringLiteral( "the archive cannot be read: %1" ).arg( x.error ) );
        for( const QString &w : x.written ) extracted.insert( QDir::cleanPath( w ) );
        archiveSkipped = x.skipped.size();
        // Each entry the decompressor refused is a file the kit lacks: a
        // report line of its own, by entry path, so the user sees why.
        for( const QString &r : x.refused ) {
            const int colon = r.indexOf( QStringLiteral( ": " ) );
            archiveLines << QStringLiteral( "key=-|role=-|file=%1|not-extracted=%2" )
                                .arg( colon < 0 ? r : r.left( colon ),
                                      colon < 0 ? QString() : r.mid( colon + 2 ) );
        }
        archiveLines << QStringLiteral( "archive|files=%1|refused=%2|skipped=%3|reused=%4|into=%5" )
                            .arg( x.written.size() ).arg( x.refused.size() ).arg( x.skipped.size() )
                            .arg( x.reused )
                            .arg( SFilePathRef::toStored( folder, project->projectFilePath() ) );
        qInfo().noquote() << QStringLiteral( "map-drum-folder: track %1 slot %2: \"%3\" extracted into "
                                             "\"%4\": %5" )
                                 .arg( trackPath_ ).arg( slotIndex_ ).arg( path_ )
                                 .arg( SFilePathRef::toStored( folder, project->projectFilePath() ),
                                       x.line() );
        for( const QString &r : x.refused )
            qWarning().noquote() << QStringLiteral( "map-drum-folder: not extracted: " ) + r;
        if( x.written.isEmpty() )
            return refuseNoted( QStringLiteral( "nothing in the archive could be extracted (%1)" )
                                    .arg( x.line() ) );
    } else {
        folder = resolveFolder( project, path_ );
        if( !QFileInfo( folder ).isDir() )
            return refuseNoted( QStringLiteral( "it is not a folder" ), QStringLiteral( "\"%1\" is not a folder (resolved to \"%2\")" )
                               .arg( path_, folder ) );
    }

    const Scan scan = scanFolder( folder, audio_, maxSeconds_, extracted );
    sdrumkit::Options opts;
    opts.maxSeconds = maxSeconds_;
    opts.audio      = audio_;
    const sdrumkit::Plan plan = sdrumkit::plan( scan.inputs, opts, scan.skipped() + archiveSkipped );
    if( plan.zones.isEmpty() )
        return refuseNoted( QStringLiteral( "nothing in it is a one-shot the sampler can play "
                                            "(%1 audio files, %2 not one-shots, %3 skipped)" )
                                .arg( scan.inputs.size() )
                                .arg( plan.notOneShot )
                                .arg( scan.skipped() ), QStringLiteral( "nothing to map in \"%1\": %2 (hidden %3, not audio %4, "
                                       "undecodable %5)" )
                           .arg( path_, plan.report.value( 0 ), QString::number( scan.hidden ),
                                 QString::number( scan.notAudio ),
                                 QString::number( scan.undecodable ) ) );

    // WHERE THE SAMPLES COME FROM (QBX-371, invariant 41), decided before
    // anything is written: an untitled project has nowhere to copy to.
    Placement place = placementOf( project, plan, folder );
    if( !place.toCopy.isEmpty() && ( !project || project->projectFilePath().isEmpty() ) )
        return refuseNoted( QStringLiteral( "the project has never been saved: save it first, so "
                                            "the kit's samples can be copied into it" ),
                            QStringLiteral( "\"%1\" is outside the project and the vault, and an "
                                            "untitled project has no folder to copy its %2 "
                                            "sample(s) into: save the project first" )
                                .arg( path_ ).arg( place.toCopy.size() ) );
    const std::string name = QFileInfo( folder ).fileName().toStdString();

    SSamplerProgram *prog = program( project, false, nullptr );
    // A program of its own is validated on a scratch copy FIRST (with the
    // folder's own paths standing in for the srcs, which the core does not
    // read), so a refused plan copies nothing.
    std::string err;
    if( !( prog && prog->isLibrary() ) ) {
        twSamplerProgramModel scratch = prog ? prog->model() : twSamplerProgramModel();
        const QVector<Built> trial = buildZones( plan, [&]( const QString &rel ) {
            return QStringLiteral( "file:" ) + QDir::cleanPath( folder + QLatin1Char( '/' ) + rel );
        } );
        if( !replaceProgram( scratch, trial, name, &err ) )
            return refuseNoted( QString::fromStdString( err ) );
    }
    if( !copyInto( project, folder, &place, &why ) )
        return refuseNoted( QStringLiteral( "a sample could not be copied into the project: %1" ).arg( why ) );
    const QVector<Built> zones =
        buildZones( plan, [&]( const QString &rel ) { return place.src.value( rel ); } );
    if( place.vault > 0 )
        qInfo().noquote() << QStringLiteral( "map-drum-folder: track %1 slot %2: %3 layer(s) from the "
                                             "vault, written as vault references" )
                                 .arg( trackPath_ ).arg( slotIndex_ ).arg( place.vault );
    if( place.copied + place.reused > 0 )
        qInfo().noquote() << QStringLiteral( "map-drum-folder: track %1 slot %2: %3 sample(s) copied "
                                             "into \"%4\", %5 already there" )
                                 .arg( trackPath_ ).arg( slotIndex_ ).arg( place.copied )
                                 .arg( place.into ).arg( place.reused );
    const QStringList report = QStringList( plan.report ) << archiveLines << place.line();

    SSamplerProgram::ProgramState before;
    if( prog && prog->isLibrary() ) {
        before = prog->programState();
        if( !prog->editLibrary( [&]( audio::twSamplerLibrary &lib ) {
                return replaceLibrary( lib, zones, name, &err );
            }, &why ) )
            return refuseNoted( err.empty() ? why : QString::fromStdString( err ) );
    } else {
        // Validated on the scratch copy above, so the program OBJECT is
        // created only for a mapping that is going to succeed (invariant 4).
        if( !prog ) prog = program( project, true, &why );
        if( !prog ) return refuseNoted( why );
        before = prog->programState();
        if( !prog->edit( [&]( twSamplerProgramModel &m ) {
                return replaceProgram( m, zones, name, &err );
            }, &why ) )
            return refuseNoted( why.isEmpty() ? QString::fromStdString( err ) : why );
    }

    const SSamplerProgram::ProgramState after = prog->programState();
    done_        = true;
    doneLibrary_ = after.library;
    doneProgram_ = after.program;
    doneBase_    = after.base;
    doneOverlay_ = after.overlay;
    doneReport_  = report;
    prog->setDrumMapReport( report );

    qInfo().noquote() << QStringLiteral( "map-drum-folder: track %1 slot %2: a drum kit from \"%3\", "
                                         "%4 zone(s)%5" )
                             .arg( trackPath_ ).arg( slotIndex_ ).arg( path_ ).arg( plan.zones.size() )
                             .arg( after.library ? QStringLiteral( ", an overlay edit on the library" )
                                                 : QString() );
    for( const QString &line : report )
        qInfo().noquote() << QStringLiteral( "map-drum-folder: " ) + line;
    return { true, restoreOf( trackPath_, slotIndex_, before ) };
}

void SMapDrumFolderAction::writeXml( QDomElement &elem ) const
{
    writeAddress( elem );
    elem.setAttribute( "path", path_ );
    elem.setAttribute( "maxSeconds", QString::number( maxSeconds_ ) );
    elem.setAttribute( "audio", audio_ ? "1" : "0" );
}

bool SMapDrumFolderAction::readXml( const QDomElement &elem, int /*version*/ )
{
    readAddress( elem );
    path_ = elem.attribute( "path" );
    bool ok = false;
    const double s = QLocale::c().toDouble( elem.attribute( "maxSeconds", "10" ), &ok );
    maxSeconds_ = ok && s > 0.0 ? s : 10.0;
    audio_      = elem.attribute( "audio", "1" ) != QLatin1String( "0" );
    done_ = false;
    return true;
}

QStringList SMapDrumFolderAction::knownAttributes() const
{
    return addressAttributes() << QStringLiteral( "path" ) << QStringLiteral( "maxSeconds" )
                                 << QStringLiteral( "audio" );
}

static const bool s_reg_map_drum_folder = [] {
    SActionRegistry::instance().registerType( QStringLiteral( "map-drum-folder" ),
                                              [] { return new SMapDrumFolderAction; } );
    return true;
}();
