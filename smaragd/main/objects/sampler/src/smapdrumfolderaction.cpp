#include "app/objects/sampler/smapdrumfolderaction.h"

#include "app/actions/sactionregistry.h"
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
#include <QLocale>
#include <QSet>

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
QString resolveFolder( SProject *project, const QString &given )
{
    if( QFileInfo( given ).isAbsolute() ) return QDir::cleanPath( given );
    if( project ) {
        const QString base = project->sampleBaseDir();
        if( !base.isEmpty() ) {
            const QString c = QDir::cleanPath( QDir( base ).filePath( given ) );
            if( QFileInfo( c ).isDir() ) return c;
        }
        if( !project->projectFilePath().isEmpty() ) {
            const QString c = SFilePathRef::fromStored( given, project->projectFilePath() );
            if( QFileInfo( c ).isDir() ) return c;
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

Scan scanFolder( const QString &root, bool useAudio, double maxSeconds )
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

// A FOLDER INSIDE THE VAULT (plan 59 V4, QBX-361) is mapped as vault items:
// a layer whose file is one gets `vault:<hash>` -- the reference, never a
// path into the vault (D6) -- and every other layer `file:` as before.
// `*vaultLayers` counts the former.
QVector<Built> buildZones( const sdrumkit::Plan &plan, const QString &given, const QString &folder,
                           int *vaultLayers )
{
    QVector<Built> out;
    for( const sdrumkit::PlanZone &z : plan.zones ) {
        Built b;
        const std::string key = std::to_string( z.key );
        b.zone = { { "keyLo", key }, { "keyHi", key }, { "rootKey", key },
                   { "keyTrack", "0" }, { "mode", "oneshot" } };
        if( z.choke > 0 ) b.zone.emplace_back( "choke", std::to_string( z.choke ) );
        for( const sdrumkit::PlanLayer &l : z.layers ) {
            const SVaultRef item =
                svaultref::itemAt( QDir::cleanPath( folder + QLatin1Char( '/' ) + l.relPath ) );
            if( item.isValid() ) ++*vaultLayers;
            twSamplerAttrs la = { { "src", ( item.isValid()
                                                 ? SVaultRef::srcOf( item.hash )
                                                 : QStringLiteral( "file:" ) +
                                                       QDir::cleanPath( given + QLatin1Char( '/' ) +
                                                                        l.relPath ) )
                                               .toStdString() } };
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
    const QString folder = resolveFolder( project, path_ );
    if( !QFileInfo( folder ).isDir() )
        return refuseNoted( QStringLiteral( "it is not a folder" ), QStringLiteral( "\"%1\" is not a folder (resolved to \"%2\")" )
                           .arg( path_, folder ) );

    const Scan scan = scanFolder( folder, audio_, maxSeconds_ );
    sdrumkit::Options opts;
    opts.maxSeconds = maxSeconds_;
    opts.audio      = audio_;
    const sdrumkit::Plan plan = sdrumkit::plan( scan.inputs, opts, scan.skipped() );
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

    int vaultLayers = 0;
    const QVector<Built> zones = buildZones( plan, path_, folder, &vaultLayers );
    if( vaultLayers > 0 )
        qInfo().noquote() << QStringLiteral( "map-drum-folder: track %1 slot %2: %3 layer(s) from the "
                                             "vault, written as vault references" )
                                 .arg( trackPath_ ).arg( slotIndex_ ).arg( vaultLayers );
    const std::string    name  = QFileInfo( folder ).fileName().toStdString();

    SSamplerProgram *prog = program( project, false, nullptr );
    SSamplerProgram::ProgramState before;
    std::string err;
    if( prog && prog->isLibrary() ) {
        before = prog->programState();
        if( !prog->editLibrary( [&]( audio::twSamplerLibrary &lib ) {
                return replaceLibrary( lib, zones, name, &err );
            }, &why ) )
            return refuseNoted( err.empty() ? why : QString::fromStdString( err ) );
    } else {
        // Validated on a scratch copy first, so the program OBJECT is created
        // only for a mapping that is going to succeed (invariant 4).
        {
            twSamplerProgramModel scratch = prog ? prog->model() : twSamplerProgramModel();
            if( !replaceProgram( scratch, zones, name, &err ) )
                return refuseNoted( QString::fromStdString( err ) );
        }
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
    doneReport_  = plan.report;
    prog->setDrumMapReport( plan.report );

    qInfo().noquote() << QStringLiteral( "map-drum-folder: track %1 slot %2: a drum kit from \"%3\", "
                                         "%4 zone(s)%5" )
                             .arg( trackPath_ ).arg( slotIndex_ ).arg( path_ ).arg( plan.zones.size() )
                             .arg( after.library ? QStringLiteral( ", an overlay edit on the library" )
                                                 : QString() );
    for( const QString &line : plan.report )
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
