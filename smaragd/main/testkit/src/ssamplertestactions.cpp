#include "app/testkit/ssamplertestactions.h"

#include "app/actions/sactionregistry.h"
#include "app/model/splacements.h"
#include "app/model/sproject.h"
#include "app/objects/track/spluginactionsupport.h"
#include "app/objects/track/spluginslot.h"
#include "app/shell/sapplication.h"
#include "app/shell/ssamplerwiring.h"
#include "app/shell/saudiorecorder.h"
#include "app/objects/cut/scut.h"
#include "app/model/sexternfile.h"
#include <QFileInfo>
#include "app/testkit/stestfilepath.h"
#include "app/objects/sampler/ssamplerprogram.h"
#include "app/objects/sampler/ssamplerslots.h"

#include "tw/analysis/audio_analysis.h"
#include "tw/graph/twcomponent.h"
#include "tw/plugins/twplugin.h"
#include "tw/plugins/twpluginslotproc.h"
#include "tw/sampler/twsamplerhost.h"
#include "tw/sampler/twsamplerprogrammodel.h"
#include "tw/sampler/twsamplertypes.h"

#include <QDebug>
#include <QRegularExpression>
#include <QDomElement>

#include <algorithm>
#include <cmath>
#include <QDomNamedNodeMap>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QLocale>

#include <memory>
#include <string>
#include <vector>

namespace {

// The one-zone program the verb installs when no programFile is given: every
// key, the given root and play mode, one layer with the given id. The core's
// own grammar (nassau-digital nd_program_xml.h), written as text and parsed by
// the core: qbx never reads a program attribute (proposal 56 invariant 8).
std::string oneZoneProgram( int layer, int rootKey, const QString &mode )
{
    // The zone takes the id after the layer's, and nextId the one after that,
    // so neither id is ever handed out again (DESIGN §2).
    return "<NassauDigitalProgram version=\"1\" name=\"sampler-test-install\" nextId=\"" +
           std::to_string( layer + 2 ) + "\"><zone id=\"" +
           std::to_string( layer + 1 ) +
           "\" keyLo=\"0\" keyHi=\"127\" rootKey=\"" + std::to_string( rootKey ) +
           "\" mode=\"" + mode.toStdString() + "\"><layer id=\"" + std::to_string( layer ) +
           "\" src=\"test:sampler-test-install\"/></zone></NassauDigitalProgram>";
}

}  // namespace

SApplyResult SSamplerTestInstallAction::apply( SProject *project )
{
    SPluginSlot *slot = spluginaction::slotFor( project, trackPath_, slotIndex_ );
    if( !slot ) {
        qWarning() << "sampler-test-install: no slot" << slotIndex_ << "on track" << trackPath_;
        return { false, nullptr };
    }
    if( slot->getSlotState() != audio::twPluginSlotState::Active ) {
        qWarning() << "sampler-test-install: slot" << slotIndex_ << "on track" << trackPath_
                   << "is not Active";
        return { false, nullptr };
    }

    // --- the sample ----------------------------------------------------------
    const QString path = resolveTestFilePath( filePath_, SApplication::app().testOutputDir(),
                                              project );
    std::string err;
    audio::AudioFileInfo info{};
    if( !audio::readAudioFileInfo( path.toStdString(), info, err ) ) {
        qWarning() << "sampler-test-install: cannot read" << path << ":"
                   << QString::fromStdString( err );
        return { false, nullptr };
    }
    if( info.channelCount != 1 && info.channelCount != 2 ) {
        qWarning() << "sampler-test-install:" << path << "has" << info.channelCount
                   << "channels; a sample has 1 or 2";
        return { false, nullptr };
    }
    std::vector<std::vector<float>> pcm( (std::size_t)info.channelCount );
    int rate = 0;
    for( int c = 0; c < info.channelCount; ++c ) {
        if( !audio::readAudioRegion( path.toStdString(), 0, -1, c, pcm[(std::size_t)c], rate, err ) ) {
            qWarning() << "sampler-test-install: cannot read channel" << c << "of" << path << ":"
                       << QString::fromStdString( err );
            return { false, nullptr };
        }
    }
    std::vector<const float *> planar;
    for( const std::vector<float> &ch : pcm ) planar.push_back( ch.data() );
    std::shared_ptr<const audio::twSamplerSample> sample = audio::twSamplerSample::fromPlanar(
        info.channelCount, (double)rate, planar.data(), (std::int64_t)pcm[0].size(),
        (std::uint64_t)generation_, &err );
    if( !sample ) {
        qWarning() << "sampler-test-install: the core refused the sample:"
                   << QString::fromStdString( err );
        return { false, nullptr };
    }

    // --- the program ---------------------------------------------------------
    std::string xml;
    if( !programFile_.isEmpty() ) {
        const QString ppath = resolveTestFilePath( programFile_,
                                                   SApplication::app().testOutputDir(), project );
        QFile f( ppath );
        if( !f.open( QIODevice::ReadOnly ) ) {
            qWarning() << "sampler-test-install: cannot open program file" << ppath;
            return { false, nullptr };
        }
        xml = f.readAll().toStdString();
    } else {
        xml = oneZoneProgram( layer_, rootKey_, mode_ );
    }
    std::shared_ptr<const audio::twSamplerProgram> program =
        audio::twSamplerProgram::fromXml( xml, &err );
    if( !program ) {
        qWarning() << "sampler-test-install: the core refused the program:"
                   << QString::fromStdString( err );
        return { false, nullptr };
    }

    // --- the install: future instances, then the current ones -----------------
    const std::uint32_t layer = (std::uint32_t)layer_;
    auto install = [program, sample, layer]( audio::twPlugin &p ) {
        if( audio::twSamplerHost *h = dynamic_cast<audio::twSamplerHost *>( &p ) ) {
            h->setProgram( program );
            h->setSample( layer, sample );
        }
    };
    int hosts = 0;
    slot->setInstanceInitializer( install );
    slot->applyToInstances( [&]( audio::twPlugin &p ) {
        if( dynamic_cast<audio::twSamplerHost *>( &p ) ) ++hosts;
        install( p );
    } );
    if( hosts == 0 ) {
        slot->setInstanceInitializer( {} );
        qWarning() << "sampler-test-install: slot" << slotIndex_ << "on track" << trackPath_
                   << "holds no NassauDigital instance";
        return { false, nullptr };
    }

    qInfo().noquote() << QStringLiteral(
        "sampler-test-install: track %1 slot %2: %3 frames x %4 ch at %5 Hz as layer %6, "
        "program serial %7, on %8 instance(s)" )
        .arg( trackPath_ ).arg( slotIndex_ ).arg( (qlonglong)sample->frames() )
        .arg( sample->channels() ).arg( rate ).arg( layer_ )
        .arg( (qulonglong)program->serial() ).arg( hosts );
    return { true, nullptr };
}

void SSamplerTestInstallAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", trackPath_ );
    elem.setAttribute( "slotIndex", slotIndex_ );
    elem.setAttribute( "filePath", filePath_ );
    elem.setAttribute( "layer", layer_ );
    elem.setAttribute( "rootKey", rootKey_ );
    elem.setAttribute( "mode", mode_ );
    elem.setAttribute( "generation", generation_ );
    if( !programFile_.isEmpty() ) elem.setAttribute( "programFile", programFile_ );
}

bool SSamplerTestInstallAction::readXml( const QDomElement &elem, int /*version*/ )
{
    trackPath_   = elem.attribute( "trackPath", "0" );
    slotIndex_   = elem.attribute( "slotIndex", "0" ).toInt();
    filePath_    = elem.attribute( "filePath" );
    layer_       = elem.attribute( "layer", "1" ).toInt();
    rootKey_     = elem.attribute( "rootKey", "60" ).toInt();
    mode_        = elem.attribute( "mode", "oneshot" );
    generation_  = elem.attribute( "generation", "1" ).toULongLong();
    programFile_ = elem.attribute( "programFile" );
    return !filePath_.isEmpty() && layer_ > 0;
}

static const bool s_reg_samplertestinstall =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "sampler-test-install" ),
          [] { return new SSamplerTestInstallAction; } ),
      true );

// ================================================== assert-sampler-program ===

namespace {

QHash<QString, audio::twSamplerProgramModel> &captures()
{
    static QHash<QString, audio::twSamplerProgramModel> c;
    return c;
}

const QStringList &checkNames()
{
    static const QStringList n = {
        QStringLiteral( "exists" ),       QStringLiteral( "readable" ),
        QStringLiteral( "zones" ),        QStringLiteral( "zoneIds" ),
        QStringLiteral( "nextId" ),       QStringLiteral( "equalsFile" ),
        QStringLiteral( "capture" ),      QStringLiteral( "equalsCaptured" ),
        QStringLiteral( "ignoreNextId" ), QStringLiteral( "differsFromCaptured" ),
        QStringLiteral( "scope" ),        QStringLiteral( "id" ),
        QStringLiteral( "attr" ),         QStringLiteral( "value" ),
        // QBX-380: `value` spelt as a file, `file:` + the path made absolute
        // against the working directory (a layer an untitled drop names where
        // it lies, which no machine-independent literal can spell).
        QStringLiteral( "valueFile" ),
        QStringLiteral( "xmlContains" ),  QStringLiteral( "selected" ),
        QStringLiteral( "installed" ),
        // Q6 (QBX-272): the instance state outside the program, and the layer
        // the last take landed as.
        QStringLiteral( "view" ),         QStringLiteral( "padBank" ),
        QStringLiteral( "pad" ),          QStringLiteral( "padKey" ),
        QStringLiteral( "recordInput" ),  QStringLiteral( "lastKey" ),
        QStringLiteral( "recordedLayer" ), QStringLiteral( "recordedAsset" ),
        QStringLiteral( "assetAbsent" ),
        // QBX-277: the program's <Pads> table, and the pads playing a key.
        QStringLiteral( "pads" ),         QStringLiteral( "padsOnKey" ),
        QStringLiteral( "onKey" ),
        // QBX-278: a library program (base + overlay).
        QStringLiteral( "library" ),      QStringLiteral( "libraryReport" ),
        QStringLiteral( "overlayContains" ), QStringLiteral( "overlayAbsent" ),
        QStringLiteral( "overlayEdits" ), QStringLiteral( "baseVersion" ),
        // QBX-282: every program verb as an overlay edit, and flatten. The
        // library state (base + overlay text) captured and compared, the
        // overlay's stored nextId and the id its next add takes, the base's
        // own text, and the asset links the object holds.
        QStringLiteral( "captureLibrary" ), QStringLiteral( "libraryEqualsCaptured" ),
        QStringLiteral( "overlayNextId" ),  QStringLiteral( "nextOverlayId" ),
        QStringLiteral( "libraryBaseContains" ), QStringLiteral( "libraryBaseAbsent" ),
        QStringLiteral( "heldLinks" ),
    };
    return n;
}

// QBX-282: a library state as captured (base + overlay, each the core's text).
struct LibraryCapture {
    std::string base;
    std::string overlay;
};
QHash<QString, LibraryCapture> &libraryCaptures()
{
    static QHash<QString, LibraryCapture> c;
    return c;
}
// The overlay text without its root's nextId attribute (ignoreNextId: an undo
// keeps the overlay's nextId advanced, so ids are never reused).
QString withoutRootNextId( const QString &overlay )
{
    const int end = overlay.indexOf( QLatin1Char( '>' ) );
    if( end < 0 ) return overlay;
    QString root = overlay.left( end );
    root.remove( QRegularExpression( QStringLiteral( " nextId=\"[0-9]*\"" ) ) );
    return root + overlay.mid( end );
}

QString idsText( const std::vector<std::uint32_t> &ids )
{
    QStringList parts;
    for( std::uint32_t id : ids ) parts << QString::number( id );
    return parts.join( QLatin1Char( ';' ) );
}

}  // namespace

SApplyResult SAssertSamplerProgramAction::apply( SProject *project )
{
    QStringList fails;
    const QString where = QStringLiteral( "assert-sampler-program: track %1 slot %2" )
                              .arg( trackPath_ ).arg( slotIndex_ );
    auto has = [this]( const char *k ) { return checks_.contains( QLatin1String( k ) ); };
    auto get = [this]( const char *k ) { return checks_.value( QLatin1String( k ) ); };

    bool anyCheck = false;
    for( const QString &k : checkNames() )
        if( checks_.contains( k ) && k != QLatin1String( "ignoreNextId" ) ) anyCheck = true;
    if( !anyCheck ) {
        qWarning().noquote() << where << ": checks NOTHING; REJECTED";
        return { false, nullptr };
    }

    QString why;
    SSamplerProgram *prog = ssampler::programAt( project, QString(), trackPath_, slotIndex_,
                                                 false, &why );
    if( has( "exists" ) ) {
        const bool want = get( "exists" ) == QLatin1String( "1" );
        if( want != ( prog != nullptr ) )
            fails << QStringLiteral( "exists: want %1, the slot %2 (%3)" )
                         .arg( want ? 1 : 0 )
                         .arg( prog ? QStringLiteral( "has a program" )
                                    : QStringLiteral( "has none" ) )
                         .arg( prog ? QString() : why );
    }
    if( !prog ) {
        if( !( has( "exists" ) && get( "exists" ) == QLatin1String( "0" ) && checks_.size() == 1 ) )
            fails << QStringLiteral( "no program: %1" ).arg( why );
        if( !fails.isEmpty() ) {
            for( const QString &f : fails ) qWarning().noquote() << where << "FAIL" << f;
            return { false, nullptr };
        }
        qInfo().noquote() << where << ": OK (no program object)";
        return { true, nullptr };
    }

    const audio::twSamplerProgramModel &m = prog->model();
    const QString xml = QString::fromStdString( m.toXml() );

    if( has( "readable" ) ) {
        const bool want = get( "readable" ) == QLatin1String( "1" );
        if( want != prog->isReadable() )
            fails << QStringLiteral( "readable: want %1, got %2 (%3)" )
                         .arg( want ? 1 : 0 ).arg( prog->isReadable() ? 1 : 0 )
                         .arg( prog->loadError() );
    }
    if( has( "zones" ) && get( "zones" ).toULongLong() != (qulonglong)m.zoneCount() )
        fails << QStringLiteral( "zones: want %1, got %2" ).arg( get( "zones" ) ).arg( m.zoneCount() );
    if( has( "zoneIds" ) && get( "zoneIds" ) != idsText( m.zoneIds() ) )
        fails << QStringLiteral( "zoneIds: want [%1], got [%2]" ).arg( get( "zoneIds" ), idsText( m.zoneIds() ) );
    if( has( "nextId" ) && get( "nextId" ).toULongLong() != (qulonglong)m.nextId() )
        fails << QStringLiteral( "nextId: want %1, got %2" ).arg( get( "nextId" ) ).arg( m.nextId() );

    if( has( "equalsFile" ) ) {
        const QString path = resolveTestFilePath( get( "equalsFile" ),
                                                  SApplication::app().testOutputDir(), project );
        QFile f( path );
        audio::twSamplerProgramModel want;
        std::string err;
        if( !f.open( QIODevice::ReadOnly ) ) {
            fails << QStringLiteral( "equalsFile: cannot open %1" ).arg( path );
        } else if( !audio::twSamplerProgramModel::fromXml( f.readAll().toStdString(), want, &err ) ) {
            fails << QStringLiteral( "equalsFile: the core refused %1: %2" )
                         .arg( path, QString::fromStdString( err ) );
        } else if( !( want == m ) ) {
            fails << QStringLiteral( "equalsFile: NOT structurally equal to %1.\n--- want\n%2\n--- got\n%3" )
                         .arg( path, QString::fromStdString( want.toXml() ), xml );
        }
    }
    if( has( "equalsCaptured" ) ) {
        const QString key = get( "equalsCaptured" );
        if( !captures().contains( key ) ) {
            fails << QStringLiteral( "equalsCaptured: nothing captured as \"%1\"" ).arg( key );
        } else {
            const audio::twSamplerProgramModel &want = captures()[key];
            const bool ignore = get( "ignoreNextId" ) == QLatin1String( "1" );
            const bool eq = ignore ? m.equalsIgnoringNextId( want ) : ( m == want );
            if( !eq )
                fails << QStringLiteral( "equalsCaptured \"%1\"%2: NOT equal.\n--- captured\n%3\n--- now\n%4" )
                             .arg( key, ignore ? QStringLiteral( " (nextId ignored)" ) : QString(),
                                   QString::fromStdString( want.toXml() ), xml );
        }
    }
    if( has( "differsFromCaptured" ) ) {
        const QString key = get( "differsFromCaptured" );
        if( !captures().contains( key ) )
            fails << QStringLiteral( "differsFromCaptured: nothing captured as \"%1\"" ).arg( key );
        else if( captures()[key] == m )
            fails << QStringLiteral( "differsFromCaptured \"%1\": the program is UNCHANGED" ).arg( key );
    }
    if( has( "attr" ) || has( "value" ) || has( "valueFile" ) || has( "scope" ) || has( "id" ) ) {
        const QString sc = get( "scope" );
        const bool    hasWant = has( "value" ) || has( "valueFile" );
        const QString want =
            has( "valueFile" )
                ? QStringLiteral( "file:" ) +
                      QDir::cleanPath( QDir::current().absoluteFilePath( get( "valueFile" ) ) )
                : get( "value" );
        audio::twSamplerScope scope = audio::twSamplerScope::Zone;
        bool scopeOk = true;
        if( sc == QLatin1String( "program" ) )    scope = audio::twSamplerScope::Program;
        else if( sc == QLatin1String( "zone" ) )  scope = audio::twSamplerScope::Zone;
        else if( sc == QLatin1String( "layer" ) ) scope = audio::twSamplerScope::Layer;
        else scopeOk = false;
        if( !scopeOk || !has( "attr" ) || !hasWant ) {
            fails << QStringLiteral( "a value check needs scope=program|zone|layer, attr= and value= (or valueFile=)" );
        } else {
            std::string got;
            if( !m.value( scope, (std::uint32_t)get( "id" ).toULongLong(), get( "attr" ).toStdString(), &got ) )
                fails << QStringLiteral( "%1 %2 has no attribute \"%3\"" ).arg( sc, get( "id" ), get( "attr" ) );
            else if( QString::fromStdString( got ) != want )
                fails << QStringLiteral( "%1 %2 %3: want \"%4\", got \"%5\"" )
                             .arg( sc, get( "id" ), get( "attr" ), want,
                                   QString::fromStdString( got ) );
        }
    }
    if( has( "xmlContains" ) && !xml.contains( get( "xmlContains" ) ) )
        fails << QStringLiteral( "xmlContains: \"%1\" is not in\n%2" ).arg( get( "xmlContains" ), xml );
    if( has( "selected" ) ) {
        std::vector<std::uint32_t> sel;
        for( std::uint32_t id : prog->selectedZones() ) sel.push_back( id );
        if( get( "selected" ) != idsText( sel ) )
            fails << QStringLiteral( "selected: want [%1], got [%2]" ).arg( get( "selected" ), idsText( sel ) );
    }
    if( has( "installed" ) ) {
        SPluginSlot *slot = spluginaction::slotFor( project, trackPath_, slotIndex_ );
        const std::shared_ptr<audio::twPluginSlotProcessor> proc = slot ? slot->getProcessor() : nullptr;
        int hosts = 0, current = 0;
        QStringList got;
        if( proc ) {
            for( audio::twPlugin *p : proc->plugins() ) {
                // stats() is the one twSamplerHost method callable outside
                // applyToInstances (twsamplerhost.h): it reads atomics.
                audio::twSamplerHost *h = p ? dynamic_cast<audio::twSamplerHost *>( p ) : nullptr;
                if( !h ) continue;
                ++hosts;
                const std::uint64_t s = h->stats().installedSerial;
                got << QString::number( s );
                if( s != 0 && s == prog->publishedSerial() ) ++current;
            }
        }
        if( hosts == 0 || current != hosts )
            fails << QStringLiteral( "installed: %1 of %2 instance(s) hold the published program "
                                     "(serial %3; instances hold [%4])" )
                         .arg( current ).arg( hosts ).arg( prog->publishedSerial() )
                         .arg( got.join( QLatin1Char( ',' ) ) );
    }

    // ---- Q6: view, pad, record input, last key, the recorded layer --------
    if( has( "view" ) && get( "view" ) != SSamplerProgram::viewText( prog->view() ) )
        fails << QStringLiteral( "view: want %1, got %2" )
                     .arg( get( "view" ), SSamplerProgram::viewText( prog->view() ) );
    if( has( "padBank" ) && get( "padBank" ).toInt() != prog->padBank() )
        fails << QStringLiteral( "padBank: want %1, got %2" ).arg( get( "padBank" ) ).arg( prog->padBank() );
    if( has( "pad" ) && get( "pad" ).toInt() != prog->pad() )
        fails << QStringLiteral( "pad: want %1, got %2" ).arg( get( "pad" ) ).arg( prog->pad() );
    if( has( "padKey" ) && get( "padKey" ).toInt() != prog->padKey() )
        fails << QStringLiteral( "padKey: want %1, got %2" ).arg( get( "padKey" ) ).arg( prog->padKey() );
    // QBX-277: `pads` = the table's rows as "n:key;n:key" in the order the
    // core writes them ("" = no row: every pad on its default key);
    // `padsOnKey` + `onKey` = the pads playing that key, lowest first.
    if( has( "pads" ) ) {
        QStringList rows;
        for( const auto &r : m.padRows() ) rows << QStringLiteral( "%1:%2" ).arg( r.first ).arg( r.second );
        const QString gotPads = rows.join( QLatin1Char( ';' ) );
        if( gotPads != get( "pads" ) )
            fails << QStringLiteral( "pads: want \"%1\", got \"%2\"" ).arg( get( "pads" ), gotPads );
    }
    if( has( "padsOnKey" ) != has( "onKey" ) )
        fails << QStringLiteral( "padsOnKey and onKey go together" );
    else if( has( "padsOnKey" ) ) {
        QStringList on;
        for( int n : m.padsOnKey( get( "onKey" ).toInt() ) ) on << QString::number( n );
        if( on.join( QLatin1Char( ';' ) ) != get( "padsOnKey" ) )
            fails << QStringLiteral( "padsOnKey (key %1): want \"%2\", got \"%3\"" )
                         .arg( get( "onKey" ), get( "padsOnKey" ), on.join( QLatin1Char( ';' ) ) );
    }
    // QBX-278: `library` = 1 | 0; on a library, `libraryReport` = the drift
    // report exactly ("" = every edit applied as written, the versions agree),
    // `overlayContains` / `overlayAbsent` = a substring of the overlay's text,
    // `overlayEdits` = how many verbs it holds, `baseVersion` = the overlay's.
    if( has( "library" ) && ( get( "library" ) == QLatin1String( "1" ) ) != prog->isLibrary() )
        fails << QStringLiteral( "library: want %1, got %2" ).arg( get( "library" ) ).arg( prog->isLibrary() ? 1 : 0 );
    if( has( "libraryReport" ) || has( "overlayContains" ) || has( "overlayAbsent" ) || has( "overlayEdits" ) ||
        has( "baseVersion" ) || has( "captureLibrary" ) || has( "libraryEqualsCaptured" ) ||
        has( "overlayNextId" ) || has( "nextOverlayId" ) || has( "libraryBaseContains" ) ||
        has( "libraryBaseAbsent" ) ) {
        const audio::twSamplerLibrary *lib = prog->library();
        if( !lib ) {
            fails << QStringLiteral( "the instance does not play a library program" );
        } else {
            const QString report  = QString::fromStdString( lib->report() );
            const QString overlay = QString::fromStdString( lib->overlayXml() );
            if( has( "libraryReport" ) && report != get( "libraryReport" ) )
                fails << QStringLiteral( "libraryReport: want \"%1\", got \"%2\"" ).arg( get( "libraryReport" ), report );
            if( has( "overlayContains" ) && !overlay.contains( get( "overlayContains" ) ) )
                fails << QStringLiteral( "overlayContains: \"%1\" not in \"%2\"" ).arg( get( "overlayContains" ), overlay );
            if( has( "overlayAbsent" ) && overlay.contains( get( "overlayAbsent" ) ) )
                fails << QStringLiteral( "overlayAbsent: \"%1\" is in \"%2\"" ).arg( get( "overlayAbsent" ), overlay );
            if( has( "overlayEdits" ) && get( "overlayEdits" ).toULongLong() != lib->editCount() )
                fails << QStringLiteral( "overlayEdits: want %1, got %2" ).arg( get( "overlayEdits" ) ).arg( lib->editCount() );
            if( has( "baseVersion" ) && get( "baseVersion" ) != QString::fromStdString( lib->baseVersion() ) )
                fails << QStringLiteral( "baseVersion: want \"%1\", got \"%2\"" )
                             .arg( get( "baseVersion" ), QString::fromStdString( lib->baseVersion() ) );
            const QString base = QString::fromStdString( lib->baseXml() );
            if( has( "libraryBaseContains" ) && !base.contains( get( "libraryBaseContains" ) ) )
                fails << QStringLiteral( "libraryBaseContains: \"%1\" not in \"%2\"" ).arg( get( "libraryBaseContains" ), base );
            if( has( "libraryBaseAbsent" ) && base.contains( get( "libraryBaseAbsent" ) ) )
                fails << QStringLiteral( "libraryBaseAbsent: \"%1\" is in \"%2\"" ).arg( get( "libraryBaseAbsent" ), base );
            if( has( "overlayNextId" ) && get( "overlayNextId" ).toULongLong() != lib->overlayNextId() )
                fails << QStringLiteral( "overlayNextId: want %1, got %2" ).arg( get( "overlayNextId" ) ).arg( lib->overlayNextId() );
            if( has( "nextOverlayId" ) && get( "nextOverlayId" ).toULongLong() != lib->nextOverlayId() )
                fails << QStringLiteral( "nextOverlayId: want %1, got %2" ).arg( get( "nextOverlayId" ) ).arg( lib->nextOverlayId() );
            if( has( "libraryEqualsCaptured" ) ) {
                const QString key = get( "libraryEqualsCaptured" );
                if( !libraryCaptures().contains( key ) ) {
                    fails << QStringLiteral( "libraryEqualsCaptured: nothing captured as \"%1\"" ).arg( key );
                } else {
                    const LibraryCapture &want = libraryCaptures()[key];
                    const bool ignore = get( "ignoreNextId" ) == QLatin1String( "1" );
                    QString wantOverlay = QString::fromStdString( want.overlay );
                    QString gotOverlay  = overlay;
                    if( ignore ) {
                        wantOverlay = withoutRootNextId( wantOverlay );
                        gotOverlay  = withoutRootNextId( gotOverlay );
                    }
                    if( QString::fromStdString( want.base ) != base )
                        fails << QStringLiteral( "libraryEqualsCaptured \"%1\": the BASE differs.\n--- captured\n%2\n--- now\n%3" )
                                     .arg( key, QString::fromStdString( want.base ), base );
                    if( wantOverlay != gotOverlay )
                        fails << QStringLiteral( "libraryEqualsCaptured \"%1\"%2: the OVERLAY differs.\n--- captured\n%3\n--- now\n%4" )
                                     .arg( key, ignore ? QStringLiteral( " (nextId ignored)" ) : QString(),
                                           wantOverlay, gotOverlay );
                }
            }
            if( has( "captureLibrary" ) )
                libraryCaptures().insert( get( "captureLibrary" ), { lib->baseXml(), lib->overlayXml() } );
        }
    }
    if( has( "heldLinks" ) ) {
        std::vector<std::uint32_t> held;
        for( std::uint32_t n : prog->heldLinks() ) held.push_back( n );
        if( get( "heldLinks" ) != idsText( held ) )
            fails << QStringLiteral( "heldLinks: want [%1], got [%2]" ).arg( get( "heldLinks" ), idsText( held ) );
    }
    if( has( "recordInput" ) && get( "recordInput" ) != prog->recordInput() )
        fails << QStringLiteral( "recordInput: want \"%1\", got \"%2\"" )
                     .arg( get( "recordInput" ), prog->recordInput() );
    if( has( "lastKey" ) && get( "lastKey" ).toInt() != prog->lastKey() )
        fails << QStringLiteral( "lastKey: want %1, got %2" ).arg( get( "lastKey" ) ).arg( prog->lastKey() );
    if( has( "recordedLayer" ) ) {
        SAudioRecorder *rec = SApplication::app().audioRecorder();
        const QStringList files = rec ? QStringList( rec->lastFiles() ) : QStringList();
        std::string src;
        const std::uint32_t lid = (std::uint32_t)get( "recordedLayer" ).toULongLong();
        if( files.isEmpty() )
            fails << QStringLiteral( "recordedLayer: the last take wrote no file" );
        else if( !m.value( audio::twSamplerScope::Layer, lid, "src", &src ) )
            fails << QStringLiteral( "recordedLayer: no layer %1" ).arg( lid );
        else if( QString::fromStdString( src ) != QStringLiteral( "file:" ) + files.first() )
            fails << QStringLiteral( "recordedLayer %1: src \"%2\" is not the last take, \"file:%3\"" )
                         .arg( lid ).arg( QString::fromStdString( src ), files.first() );
    }

    // Q-4: the recording is ALSO a registered asset, a window over the file.
    if( has( "recordedAsset" ) ) {
        SAudioRecorder *rec = SApplication::app().audioRecorder();
        const QStringList files = rec ? QStringList( rec->lastFiles() ) : QStringList();
        SCut *cut = dynamic_cast<SCut *>( project->asset( get( "recordedAsset" ) ) );
        SExternFile *ef = cut ? dynamic_cast<SExternFile *>( &cut->getContent() ) : nullptr;
        if( !cut )
            fails << QStringLiteral( "recordedAsset: no asset \"%1\" with a cut body" ).arg( get( "recordedAsset" ) );
        else if( !ef )
            fails << QStringLiteral( "recordedAsset \"%1\": its body windows no file" ).arg( get( "recordedAsset" ) );
        else if( files.isEmpty() || QFileInfo( ef->getFileName() ).canonicalFilePath() !=
                                        QFileInfo( files.first() ).canonicalFilePath() )
            fails << QStringLiteral( "recordedAsset \"%1\": windows %2, not the last take %3" )
                         .arg( get( "recordedAsset" ), ef->getFileName(),
                               files.isEmpty() ? QStringLiteral( "(none)" ) : files.first() );
    }
    if( has( "assetAbsent" ) && project->hasAsset( get( "assetAbsent" ) ) )
        fails << QStringLiteral( "assetAbsent: an asset \"%1\" is registered" ).arg( get( "assetAbsent" ) );

    if( has( "capture" ) ) captures().insert( get( "capture" ), m );

    if( !fails.isEmpty() ) {
        for( const QString &f : fails ) qWarning().noquote() << where << "FAIL" << f;
        return { false, nullptr };
    }
    qInfo().noquote() << where << ": OK (" << m.zoneCount() << "zone(s), nextId" << m.nextId() << ")";
    return { true, nullptr };
}

void SAssertSamplerProgramAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", trackPath_ );
    elem.setAttribute( "slotIndex", slotIndex_ );
    for( auto it = checks_.constBegin(); it != checks_.constEnd(); ++it )
        elem.setAttribute( it.key(), it.value() );
}

bool SAssertSamplerProgramAction::readXml( const QDomElement &elem, int /*version*/ )
{
    trackPath_ = elem.attribute( "trackPath", "0" );
    slotIndex_ = elem.attribute( "slotIndex", "0" ).toInt();
    checks_.clear();
    for( const QString &k : checkNames() )
        if( elem.hasAttribute( k ) ) checks_.insert( k, elem.attribute( k ) );
    return true;
}

QStringList SAssertSamplerProgramAction::knownAttributes() const
{
    return QStringList{ QStringLiteral( "trackPath" ), QStringLiteral( "slotIndex" ) } + checkNames();
}

static const bool s_reg_assertsamplerprogram =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "assert-sampler-program" ),
          [] { return new SAssertSamplerProgramAction; } ),
      true );

// ================================================ set-sampler-render-gate ===

SApplyResult SSetSamplerRenderGateAction::apply( SProject *project )
{
    const QString where = QStringLiteral( "set-sampler-render-gate: track %1 slot %2 layer %3" )
                              .arg( trackPath_ ).arg( slotIndex_ ).arg( layer_ );
    if( hasBound_ ) ssamplerwiring::setSettleBoundOverrideMs( settleBoundMs_ );
    if( layer_ <= 0 ) {
        if( hasBound_ ) {
            qInfo().noquote() << QStringLiteral( "set-sampler-render-gate: settle bound %1 ms" )
                                     .arg( settleBoundMs_ );
            return { true, nullptr };
        }
        qWarning().noquote() << where << ": needs layer= (or settleBoundMs= alone); REJECTED";
        return { false, nullptr };
    }
    QString why;
    SSamplerProgram *prog = ssampler::programAt( project, pathRoot(), trackPath_, slotIndex_,
                                                 false, &why );
    if( !prog ) {
        qWarning().noquote() << where << ": REJECTED:" << why;
        return { false, nullptr };
    }
    if( !prog->model().hasLayer( (std::uint32_t)layer_ ) ) {
        qWarning().noquote() << where << ": REJECTED: no such layer";
        return { false, nullptr };
    }
    if( analysis_ ) {
        // Q4.2: the layer's next ONSET ANALYSIS, not its next generation job.
        if( ready_ ) prog->releaseHeldAnalysis( (std::uint32_t)layer_ );
        else         prog->holdNextAnalysis( (std::uint32_t)layer_, holdMs_ );
    } else {
        if( ready_ ) prog->releaseHeldJob( (std::uint32_t)layer_ );
        else         prog->holdNextJob( (std::uint32_t)layer_, holdMs_ );
    }
    qInfo().noquote() << where << ( analysis_ ? " (analysis)" : "" )
                      << ( ready_ ? ": released"
                                           : QStringLiteral( ": the next job HOLDS (%1)" )
                                                 .arg( holdMs_ >= 0
                                                           ? QStringLiteral( "%1 ms" ).arg( holdMs_ )
                                                           : QStringLiteral( "until released" ) ) );
    return { true, nullptr };
}

void SSetSamplerRenderGateAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", trackPath_ );
    elem.setAttribute( "slotIndex", slotIndex_ );
    elem.setAttribute( "layer", layer_ );
    elem.setAttribute( "ready", ready_ ? "true" : "false" );
    elem.setAttribute( "holdMs", holdMs_ );
    if( hasBound_ ) elem.setAttribute( "settleBoundMs", settleBoundMs_ );
    if( analysis_ ) elem.setAttribute( "analysis", "true" );
}

bool SSetSamplerRenderGateAction::readXml( const QDomElement &elem, int /*version*/ )
{
    trackPath_ = elem.attribute( "trackPath", "0" );
    slotIndex_ = elem.attribute( "slotIndex", "0" ).toInt();
    layer_     = elem.attribute( "layer", "0" ).toInt();
    ready_     = elem.attribute( "ready", "false" ) == QLatin1String( "true" );
    holdMs_    = elem.attribute( "holdMs", "-1" ).toInt();
    hasBound_  = elem.hasAttribute( "settleBoundMs" );
    settleBoundMs_ = elem.attribute( "settleBoundMs", "-1" ).toInt();
    analysis_  = elem.attribute( "analysis", "false" ) == QLatin1String( "true" );
    return true;
}

QStringList SSetSamplerRenderGateAction::knownAttributes() const
{
    return { QStringLiteral( "trackPath" ), QStringLiteral( "slotIndex" ),
             QStringLiteral( "layer" ),     QStringLiteral( "ready" ),
             QStringLiteral( "holdMs" ),    QStringLiteral( "settleBoundMs" ),
             QStringLiteral( "analysis" ) };
}

static const bool s_reg_setsamplerrendergate =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "set-sampler-render-gate" ),
          [] { return new SSetSamplerRenderGateAction; } ),
      true );

// =================================================== assert-sampler-layer ===

namespace {
const QStringList &layerCheckNames()
{
    static const QStringList n = { QStringLiteral( "generation" ), QStringLiteral( "rendering" ),
                                   QStringLiteral( "pending" ),    QStringLiteral( "installs" ),
                                   QStringLiteral( "src" ),        QStringLiteral( "captureTrackEpoch" ),
                                   QStringLiteral( "trackEpochAdvancedSince" ),
                                   // Q3 (QBX-266)
                                   QStringLiteral( "renders" ),    QStringLiteral( "asset" ),
                                   // Q4 (QBX-268)
                                   QStringLiteral( "timeScale" ),  QStringLiteral( "stretched" ),
                                   QStringLiteral( "onsets" ),     QStringLiteral( "analyzing" ),
                                   QStringLiteral( "analyses" ),
                                   // QBX-274
                                   QStringLiteral( "waiting" ),    QStringLiteral( "waitingFor" ) };
    return n;
}

// The TRACK's content epoch: the counter its pages are stamped with. A bump
// makes every page stamped before it STALE (twcomponent.h: a page is stale
// when page->contentEpoch < contentEpochNow()), so "the epoch advanced across
// an install" is exactly "the install staled the track's pages", whether or
// not any page happens to be cached at that moment.
QHash<QString, uint64_t> &epochCaptures()
{
    static QHash<QString, uint64_t> c;
    return c;
}
}  // namespace

SApplyResult SAssertSamplerLayerAction::apply( SProject *project )
{
    const QString where = QStringLiteral( "assert-sampler-layer: track %1 slot %2 layer %3" )
                              .arg( trackPath_ ).arg( slotIndex_ ).arg( layer_ );
    if( checks_.isEmpty() ) {
        qWarning().noquote() << where << ": checks NOTHING; REJECTED";
        return { false, nullptr };
    }
    QString why;
    SSamplerProgram *prog = ssampler::programAt( project, pathRoot(), trackPath_, slotIndex_,
                                                 false, &why );
    if( !prog ) {
        qWarning().noquote() << where << "FAIL no program:" << why;
        return { false, nullptr };
    }
    const SSamplerProgram::LayerState st = prog->layerState( (std::uint32_t)layer_ );
    // The asset the layer's link targets NOW, by the registry's current name
    // (Q3.4: a rename moves the name, never the link).
    QString assetNow;
    {
        std::string src;
        if( prog->model().value( audio::twSamplerScope::Layer, (std::uint32_t)layer_, "src", &src ) &&
            src.compare( 0, 5, "link:" ) == 0 ) {
            SObject *body = prog->linkTarget( (std::uint32_t)QString::fromStdString( src.substr( 5 ) )
                                                  .toULongLong() );
            assetNow = body ? project->assetNameOf( body ) : QStringLiteral( "<no link>" );
        }
    }
    const QString got = QStringLiteral( "generation=%1 rendering=%2 pending=%3 installs=%4 src=%5 "
                                        "renders=%6 asset=%7 timeScale=%8 stretched=%9 onsets=%10 "
                                        "analyzing=%11 analyses=%12 waiting=%13 waitingFor=%14" )
                            .arg( (qulonglong)st.installedGeneration )
                            .arg( st.rendering() ? 1 : 0 )
                            .arg( (qulonglong)st.pendingGeneration )
                            .arg( st.installs )
                            .arg( st.installedSrc )
                            .arg( st.renders )
                            .arg( assetNow )
                            .arg( st.timeScale, 0, 'g', 12 )
                            .arg( st.stretched ? 1 : 0 )
                            .arg( st.onsets )
                            .arg( st.analyzing ? 1 : 0 )
                            .arg( st.analyses )
                            .arg( st.waiting, st.waitingFor );
    QStringList fails;
    auto num = [&]( const char *k, qulonglong have ) {
        if( checks_.contains( QLatin1String( k ) ) &&
            checks_.value( QLatin1String( k ) ).toULongLong() != have )
            fails << QStringLiteral( "%1: want %2" ).arg( QLatin1String( k ),
                                                          checks_.value( QLatin1String( k ) ) );
    };
    num( "generation", st.installedGeneration );
    num( "rendering", st.rendering() ? 1 : 0 );
    num( "pending", st.pendingGeneration );
    num( "installs", (qulonglong)st.installs );
    num( "renders", (qulonglong)st.renders );
    num( "stretched", st.stretched ? 1 : 0 );
    num( "analyzing", st.analyzing ? 1 : 0 );
    num( "analyses", (qulonglong)st.analyses );
    if( checks_.contains( QStringLiteral( "onsets" ) ) &&
        checks_.value( "onsets" ).toInt() != st.onsets )
        fails << QStringLiteral( "onsets: want %1" ).arg( checks_.value( "onsets" ) );
    // The time scale to 1e-9 relative: it is the stretch factor the worker
    // computed in double, compared with the value the case derives by hand.
    if( checks_.contains( QStringLiteral( "timeScale" ) ) ) {
        const double want = checks_.value( "timeScale" ).toDouble();
        if( !( std::fabs( st.timeScale - want ) <= 1e-9 * std::max( 1.0, std::fabs( want ) ) ) )
            fails << QStringLiteral( "timeScale: want %1" ).arg( checks_.value( "timeScale" ) );
    }
    if( checks_.contains( QStringLiteral( "asset" ) ) && checks_.value( "asset" ) != assetNow )
        fails << QStringLiteral( "asset: want \"%1\"" ).arg( checks_.value( "asset" ) );
    // QBX-274: the deferred-bounce mark, compared EXACTLY ("" = not waiting),
    // and the track it waits for.
    if( checks_.contains( QStringLiteral( "waiting" ) ) && checks_.value( "waiting" ) != st.waiting )
        fails << QStringLiteral( "waiting: want \"%1\"" ).arg( checks_.value( "waiting" ) );
    if( checks_.contains( QStringLiteral( "waitingFor" ) ) &&
        checks_.value( "waitingFor" ) != st.waitingFor )
        fails << QStringLiteral( "waitingFor: want \"%1\"" ).arg( checks_.value( "waitingFor" ) );
    if( checks_.contains( QStringLiteral( "src" ) ) && checks_.value( "src" ) != st.installedSrc )
        fails << QStringLiteral( "src: want \"%1\"" ).arg( checks_.value( "src" ) );
    if( checks_.contains( QStringLiteral( "captureTrackEpoch" ) ) ||
        checks_.contains( QStringLiteral( "trackEpochAdvancedSince" ) ) ) {
        QString root = pathRoot();
        SObject *track = splacements::laneBySpec( project, trackPath_, root );
        std::shared_ptr<twComponent> comp = track ? track->getRootComponent() : nullptr;
        if( !comp ) {
            fails << QStringLiteral( "no track component at %1" ).arg( trackPath_ );
        } else {
            const uint64_t now = comp->contentEpochNow();
            const QString since = checks_.value( QStringLiteral( "trackEpochAdvancedSince" ) );
            if( !since.isEmpty() ) {
                if( !epochCaptures().contains( since ) )
                    fails << QStringLiteral( "trackEpochAdvancedSince: nothing captured as \"%1\"" )
                                 .arg( since );
                else if( now <= epochCaptures().value( since ) )
                    fails << QStringLiteral( "trackEpochAdvancedSince \"%1\": the track's content "
                                             "epoch is still %2 (captured %3): its pages were NOT "
                                             "staled" )
                                 .arg( since ).arg( now ).arg( epochCaptures().value( since ) );
                else
                    qInfo().noquote() << where << QStringLiteral( ": track epoch %1 -> %2" )
                                                      .arg( epochCaptures().value( since ) ).arg( now );
            }
            const QString cap = checks_.value( QStringLiteral( "captureTrackEpoch" ) );
            if( !cap.isEmpty() ) epochCaptures().insert( cap, now );
        }
    }
    if( !fails.isEmpty() ) {
        for( const QString &f : fails ) qWarning().noquote() << where << "FAIL" << f << "; got" << got;
        return { false, nullptr };
    }
    qInfo().noquote() << where << ": OK (" << got << ")";
    return { true, nullptr };
}

void SAssertSamplerLayerAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", trackPath_ );
    elem.setAttribute( "slotIndex", slotIndex_ );
    elem.setAttribute( "layer", layer_ );
    for( auto it = checks_.constBegin(); it != checks_.constEnd(); ++it )
        elem.setAttribute( it.key(), it.value() );
}

bool SAssertSamplerLayerAction::readXml( const QDomElement &elem, int /*version*/ )
{
    trackPath_ = elem.attribute( "trackPath", "0" );
    slotIndex_ = elem.attribute( "slotIndex", "0" ).toInt();
    layer_     = elem.attribute( "layer", "0" ).toInt();
    checks_.clear();
    for( const QString &k : layerCheckNames() )
        if( elem.hasAttribute( k ) ) checks_.insert( k, elem.attribute( k ) );
    return true;
}

QStringList SAssertSamplerLayerAction::knownAttributes() const
{
    return QStringList{ QStringLiteral( "trackPath" ), QStringLiteral( "slotIndex" ),
                        QStringLiteral( "layer" ) } + layerCheckNames();
}

static const bool s_reg_assertsamplerlayer =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "assert-sampler-layer" ),
          [] { return new SAssertSamplerLayerAction; } ),
      true );

// =============================================== wait-sampler-generations ===

SApplyResult SWaitSamplerGenerationsAction::apply( SProject *project )
{
    const QString where = QStringLiteral( "wait-sampler-generations: track %1 slot %2" )
                              .arg( trackPath_ ).arg( slotIndex_ );
    QString why;
    SSamplerProgram *prog = ssampler::programAt( project, pathRoot(), trackPath_, slotIndex_,
                                                 false, &why );
    if( !prog ) {
        qWarning().noquote() << where << ": REJECTED:" << why;
        return { false, nullptr };
    }
    int     n  = 0;
    qint64  ms = 0;
    QString late;
    // analysis="1" (Q4.2): first wait for the onset analyses and act on them
    // (each that changes a layer's keyframes starts its re-stretch), then
    // settle the generations as without it.
    if( analysis_ && !prog->waitAnalyses( timeoutMs_, &late ) ) {
        qWarning().noquote() << where << "FAIL:" << late;
        return { false, nullptr };
    }
    if( !prog->settle( timeoutMs_, &n, &ms, &late ) ) {
        qWarning().noquote() << where << "FAIL:" << late;
        return { false, nullptr };
    }
    qInfo().noquote() << where << QStringLiteral( ": %1 generation(s) settled in %2 ms" )
                                      .arg( n ).arg( ms );
    return { true, nullptr };
}

void SWaitSamplerGenerationsAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", trackPath_ );
    elem.setAttribute( "slotIndex", slotIndex_ );
    elem.setAttribute( "timeoutMs", timeoutMs_ );
    if( analysis_ ) elem.setAttribute( "analysis", "1" );
}

bool SWaitSamplerGenerationsAction::readXml( const QDomElement &elem, int /*version*/ )
{
    trackPath_ = elem.attribute( "trackPath", "0" );
    slotIndex_ = elem.attribute( "slotIndex", "0" ).toInt();
    timeoutMs_ = elem.attribute( "timeoutMs", "15000" ).toInt();
    if( timeoutMs_ < 0 ) timeoutMs_ = 15000;
    analysis_  = elem.attribute( "analysis", "0" ) == QLatin1String( "1" );
    return true;
}

QStringList SWaitSamplerGenerationsAction::knownAttributes() const
{
    return { QStringLiteral( "trackPath" ), QStringLiteral( "slotIndex" ),
             QStringLiteral( "timeoutMs" ), QStringLiteral( "analysis" ) };
}

static const bool s_reg_waitsamplergenerations =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "wait-sampler-generations" ),
          [] { return new SWaitSamplerGenerationsAction; } ),
      true );

// ======================================== assert-sampler-recording-level ===

namespace {
double rmsOf( const std::vector<float> &v )
{
    if( v.empty() ) return 0.0;
    double acc = 0.0;
    for( float x : v ) acc += (double)x * (double)x;
    return std::sqrt( acc / (double)v.size() );
}
}  // namespace

SApplyResult SAssertSamplerRecordingLevelAction::apply( SProject *project )
{
    const QString where = QStringLiteral( "assert-sampler-recording-level: track %1 slot %2 layer %3" )
                              .arg( trackPath_ ).arg( slotIndex_ ).arg( layer_ );
    auto reject = [&]( const QString &why ) -> SApplyResult {
        qWarning().noquote() << where << ": REJECTED:" << why;
        return { false, nullptr };
    };
    if( layer_ <= 0 || filename_.isEmpty() || frameCount_ <= 0 )
        return reject( QStringLiteral( "needs layer=, filename= and frameCount= > 0" ) );
    QString why;
    SSamplerProgram *prog = ssampler::programAt( project, pathRoot(), trackPath_, slotIndex_,
                                                 false, &why );
    if( !prog ) return reject( why );
    std::string src, startText;
    if( !prog->model().value( audio::twSamplerScope::Layer, (std::uint32_t)layer_, "src", &src ) )
        return reject( QStringLiteral( "no layer %1" ).arg( layer_ ) );
    const QString s = QString::fromStdString( src );
    if( !s.startsWith( QLatin1String( "file:" ) ) )
        return reject( QStringLiteral( "the layer's src \"%1\" is not file:" ).arg( s ) );
    qint64 layerStart = 0;
    if( prog->model().value( audio::twSamplerScope::Layer, (std::uint32_t)layer_, "start", &startText ) )
        layerStart = QString::fromStdString( startText ).toLongLong();
    const QString recPath = resolveTestFilePath( s.mid( 5 ), SApplication::app().testOutputDir(), project );
    const QString renPath = resolveTestFilePath( filename_, SApplication::app().testOutputDir(), project );

    audio::AudioFileInfo recInfo{}, renInfo{};
    std::string err;
    if( !audio::readAudioFileInfo( recPath.toStdString(), recInfo, err ) )
        return reject( QStringLiteral( "cannot read the recording %1: %2" ).arg( recPath, QString::fromStdString( err ) ) );
    if( !audio::readAudioFileInfo( renPath.toStdString(), renInfo, err ) )
        return reject( QStringLiteral( "cannot read the render %1: %2" ).arg( renPath, QString::fromStdString( err ) ) );

    QStringList fails;
    const int channels = std::min( 2, renInfo.channelCount );
    for( int c = 0; c < channels; ++c ) {
        const int rc = std::min( c, recInfo.channelCount - 1 );
        std::vector<float> rec, ren;
        int rate = 0;
        if( !audio::readAudioRegion( recPath.toStdString(), layerStart + offset_, frameCount_, rc, rec,
                                     rate, err ) ||
            !audio::readAudioRegion( renPath.toStdString(), noteFrame_ + offset_, frameCount_, c, ren,
                                     rate, err ) )
            return reject( QString::fromStdString( err ) );
        if( (qint64)rec.size() != frameCount_ || (qint64)ren.size() != frameCount_ )
            return reject( QStringLiteral( "channel %1: the window is not inside both files "
                                           "(recording %2 frames, render %3)" )
                               .arg( c ).arg( rec.size() ).arg( ren.size() ) );
        const double a = rmsOf( rec ), b = rmsOf( ren );
        const double ratio = a > 0.0 ? b / a : 0.0;
        qInfo().noquote() << QStringLiteral( "%1: channel %2: recording RMS %3, render RMS %4, "
                                             "ratio %5 (tolerance %6)" )
                                 .arg( where ).arg( c ).arg( a, 0, 'f', 6 ).arg( b, 0, 'f', 6 )
                                 .arg( ratio, 0, 'f', 6 ).arg( tolerance_ );
        if( a <= 1e-6 ) fails << QStringLiteral( "channel %1: the recording is silent there" ).arg( c );
        else if( std::fabs( ratio - 1.0 ) > tolerance_ )
            fails << QStringLiteral( "channel %1: ratio %2 is outside 1 ± %3" )
                         .arg( c ).arg( ratio, 0, 'f', 6 ).arg( tolerance_ );
    }
    if( !fails.isEmpty() ) {
        for( const QString &f : fails ) qWarning().noquote() << where << "FAIL" << f;
        return { false, nullptr };
    }
    return { true, nullptr };
}

void SAssertSamplerRecordingLevelAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", trackPath_ );
    elem.setAttribute( "slotIndex", slotIndex_ );
    elem.setAttribute( "layer", layer_ );
    elem.setAttribute( "filename", filename_ );
    elem.setAttribute( "noteFrame", noteFrame_ );
    elem.setAttribute( "offset", offset_ );
    elem.setAttribute( "frameCount", frameCount_ );
    elem.setAttribute( "tolerance", tolerance_ );
}

bool SAssertSamplerRecordingLevelAction::readXml( const QDomElement &elem, int /*version*/ )
{
    trackPath_  = elem.attribute( "trackPath", "0" );
    slotIndex_  = elem.attribute( "slotIndex", "0" ).toInt();
    layer_      = elem.attribute( "layer", "0" ).toInt();
    filename_   = elem.attribute( "filename" );
    noteFrame_  = elem.attribute( "noteFrame", "0" ).toLongLong();
    offset_     = elem.attribute( "offset", "0" ).toLongLong();
    frameCount_ = elem.attribute( "frameCount", "0" ).toLongLong();
    tolerance_  = QLocale::c().toDouble( elem.attribute( "tolerance", "0.02" ) );
    return true;
}

QStringList SAssertSamplerRecordingLevelAction::knownAttributes() const
{
    return { QStringLiteral( "trackPath" ), QStringLiteral( "slotIndex" ), QStringLiteral( "layer" ),
             QStringLiteral( "filename" ),  QStringLiteral( "noteFrame" ), QStringLiteral( "offset" ),
             QStringLiteral( "frameCount" ), QStringLiteral( "tolerance" ) };
}

static const bool s_reg_assertsamplerrecordinglevel =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "assert-sampler-recording-level" ),
          [] { return new SAssertSamplerRecordingLevelAction; } ),
      true );

// ===================================================== write-test-sample ===

namespace {

// A 32-bit LCG: the same seed, the same noise, on every platform.
struct Lcg {
    quint32 s;
    double next()
    {
        s = s * 1664525u + 1013904223u;
        return (double)( s >> 8 ) / (double)( 1u << 24 ) * 2.0 - 1.0;
    }
};

std::vector<float> synthesise( const QString &kind, int frames, int rate, double hz, quint32 seed )
{
    std::vector<float> out( (size_t)std::max( 0, frames ), 0.0f );
    Lcg    rng{ seed ? seed : 1u };
    double phase = 0.0, prev = 0.0, lp = 0.0;
    const double twoPi = 6.283185307179586;
    for( int i = 0; i < frames; ++i ) {
        const double t = (double)i / rate;
        double v = 0.0;
        if( kind == QLatin1String( "kick" ) ) {
            const double f = 50.0 + 70.0 * std::exp( -t * 30.0 );   // a falling pitch
            phase += twoPi * f / rate;
            v = std::sin( phase ) * std::exp( -t * 9.0 );
        } else if( kind == QLatin1String( "snare" ) ) {
            phase += twoPi * 185.0 / rate;
            v = ( 0.5 * std::sin( phase ) + 0.5 * rng.next() ) * std::exp( -t * 18.0 );
        } else if( kind == QLatin1String( "hat" ) || kind == QLatin1String( "open-hat" ) ||
                   kind == QLatin1String( "cymbal" ) ) {
            const double n = rng.next();
            const double hp = n - prev;   // a first difference: the noise's top end
            prev = n;
            // -30 dB after 0.09 s (a closed hat), 0.43 s (an open one, QBX-366)
            // and 1.4 s (a cymbal).
            const double k = kind == QLatin1String( "hat" )        ? 40.0
                           : kind == QLatin1String( "open-hat" )   ? 8.0
                                                                   : 2.5;
            v = 0.5 * hp * std::exp( -t * k );
        } else if( kind == QLatin1String( "tom" ) ) {
            const double f = ( hz > 0.0 ? hz : 110.0 ) * ( 1.0 + 0.3 * std::exp( -t * 20.0 ) );
            phase += twoPi * f / rate;
            v = std::sin( phase ) * std::exp( -t * 6.0 );
        } else if( kind == QLatin1String( "clap" ) ) {
            const double n = rng.next();
            lp += 0.3 * ( n - lp );
            const double burst = std::fmod( t, 0.011 ) < 0.004 || t > 0.033 ? 1.0 : 0.2;
            v = ( n - lp ) * burst * std::exp( -t * 14.0 );
        } else if( kind == QLatin1String( "noise" ) ) {
            v = 0.5 * rng.next();
        } else {   // tone
            phase += twoPi * ( hz > 0.0 ? hz : 440.0 ) / rate;
            v = 0.5 * std::sin( phase );
        }
        out[(size_t)i] = (float)std::max( -1.0, std::min( 1.0, v ) );
    }
    return out;
}

QByteArray wav16Mono( const std::vector<float> &x, int rate )
{
    QByteArray b;
    auto u32 = [&]( quint32 v ) { for( int i = 0; i < 4; ++i ) b.append( char( ( v >> ( 8 * i ) ) & 0xff ) ); };
    auto u16 = [&]( quint16 v ) { b.append( char( v & 0xff ) ); b.append( char( v >> 8 ) ); };
    const quint32 data = (quint32)x.size() * 2u;
    b.append( "RIFF", 4 ); u32( 36u + data ); b.append( "WAVE", 4 );
    b.append( "fmt ", 4 ); u32( 16 ); u16( 1 ); u16( 1 ); u32( (quint32)rate );
    u32( (quint32)rate * 2u ); u16( 2 ); u16( 16 );
    b.append( "data", 4 ); u32( data );
    for( float f : x ) u16( (quint16)(qint16)std::lround( f * 32767.0 ) );
    return b;
}

}  // namespace

SApplyResult SWriteTestSampleAction::apply( SProject * /*project*/ )
{
    const QString where = QStringLiteral( "write-test-sample: %1" ).arg( path_ );
    if( path_.isEmpty() ) {
        qWarning().noquote() << "write-test-sample: REJECTED: needs path=";
        return { false, nullptr };
    }
    static const QStringList kinds = { "kick", "snare", "hat", "open-hat", "cymbal", "tom", "clap",
                                       "tone", "noise", "text", "garbage" };
    if( !kinds.contains( kind_ ) ) {
        qWarning().noquote() << where << ": REJECTED: unknown kind" << kind_;
        return { false, nullptr };
    }
    const QString outDir = SApplication::app().testOutputDir();
    if( !clear_.isEmpty() ) {
        // A folder of THIS case's output only: relative, no way up.
        if( QFileInfo( clear_ ).isAbsolute() || clear_.split( QLatin1Char( '/' ) ).contains( QStringLiteral( ".." ) ) ||
            outDir.isEmpty() ) {
            qWarning().noquote() << where << ": REJECTED: clear= must be a folder below the test output dir";
            return { false, nullptr };
        }
        QDir( QDir( outDir ).filePath( clear_ ) ).removeRecursively();
    }
    const QString out = QFileInfo( path_ ).isAbsolute() ? path_ : QDir( outDir ).filePath( path_ );
    if( !QDir().mkpath( QFileInfo( out ).absolutePath() ) ) {
        qWarning().noquote() << where << ": REJECTED: cannot create the folder of" << out;
        return { false, nullptr };
    }
    QByteArray bytes;
    if( kind_ == QLatin1String( "text" ) ) {
        bytes = "not a sound\n";
    } else if( kind_ == QLatin1String( "garbage" ) ) {
        bytes = "RIFF0000WAVEnot a format chunk";
    } else {
        const int rate = 48000;
        bytes = wav16Mono( synthesise( kind_, (int)( (qint64)ms_ * rate / 1000 ), rate, hz_, seed_ ),
                           rate );
    }
    QFile f( out );
    if( !f.open( QIODevice::WriteOnly | QIODevice::Truncate ) || f.write( bytes ) != bytes.size() ) {
        qWarning().noquote() << where << ": REJECTED: cannot write" << out;
        return { false, nullptr };
    }
    qInfo().noquote() << where << QStringLiteral( ": %1, %2 bytes" ).arg( kind_ ).arg( bytes.size() );
    return { true, nullptr };
}

void SWriteTestSampleAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "path", path_ );
    elem.setAttribute( "kind", kind_ );
    elem.setAttribute( "ms", ms_ );
    if( hz_ > 0.0 ) elem.setAttribute( "hz", QString::number( hz_ ) );
    elem.setAttribute( "seed", (qulonglong)seed_ );
    if( !clear_.isEmpty() ) elem.setAttribute( "clear", clear_ );
}

bool SWriteTestSampleAction::readXml( const QDomElement &elem, int /*version*/ )
{
    path_ = elem.attribute( "path" );
    kind_ = elem.attribute( "kind", "tone" );
    ms_   = std::max( 1, elem.attribute( "ms", "300" ).toInt() );
    hz_   = QLocale::c().toDouble( elem.attribute( "hz", "0" ) );
    seed_ = (quint32)elem.attribute( "seed", "1" ).toULong();
    clear_ = elem.attribute( "clear" );
    return true;
}

QStringList SWriteTestSampleAction::knownAttributes() const
{
    return { QStringLiteral( "path" ), QStringLiteral( "kind" ), QStringLiteral( "ms" ),
             QStringLiteral( "hz" ), QStringLiteral( "seed" ), QStringLiteral( "clear" ) };
}

static const bool s_reg_writetestsample =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "write-test-sample" ),
          [] { return new SWriteTestSampleAction; } ),
      true );

// ======================================================= assert-drum-map ===

SApplyResult SAssertDrumMapAction::apply( SProject *project )
{
    const QString where = QStringLiteral( "assert-drum-map: track %1 slot %2" )
                              .arg( trackPath_ ).arg( slotIndex_ );
    if( checks_.isEmpty() ) {
        qWarning().noquote() << where << ": REJECTED: checks nothing";
        return { false, nullptr };
    }
    QString why;
    SSamplerProgram *prog = ssampler::programAt( project, pathRoot(), trackPath_, slotIndex_,
                                                 false, &why );
    if( !prog ) {
        qWarning().noquote() << where << ": REJECTED:" << why;
        return { false, nullptr };
    }
    const QStringList report = prog->drumMapReport();
    const QString     text   = report.join( QLatin1Char( '\n' ) );
    // The summary's counts, by name.
    QHash<QString, QString> summary;
    for( const QString &f : report.value( 0 ).split( QLatin1Char( '|' ) ) ) {
        const int eq = f.indexOf( QLatin1Char( '=' ) );
        if( eq > 0 ) summary.insert( f.left( eq ), f.mid( eq + 1 ) );
    }
    static const QHash<QString, QString> counts = {
        { "mapped", "mapped" }, { "zones", "zones" }, { "unclassified", "unclassified" },
        { "ambiguous", "ambiguous" }, { "notOneShot", "not-one-shot" },
        { "noFreeKey", "no-free-key" }, { "skipped", "skipped" },
        { "byAudio", "by-audio" }, { "splitBySound", "split-by-sound" },
    };
    QStringList fails;
    for( auto it = checks_.constBegin(); it != checks_.constEnd(); ++it ) {
        const QString &k = it.key(), &v = it.value();
        if( k == QLatin1String( "line" ) ) {
            if( !report.contains( v ) ) fails << QStringLiteral( "no line \"%1\"" ).arg( v );
        } else if( k == QLatin1String( "contains" ) ) {
            if( !text.contains( v ) ) fails << QStringLiteral( "does not contain \"%1\"" ).arg( v );
        } else if( k == QLatin1String( "absent" ) ) {
            if( text.contains( v ) ) fails << QStringLiteral( "contains \"%1\"" ).arg( v );
        } else if( k == QLatin1String( "lines" ) ) {
            if( QString::number( report.size() ) != v )
                fails << QStringLiteral( "lines %1, expected %2" ).arg( report.size() ).arg( v );
        } else if( counts.contains( k ) ) {
            const QString got = summary.value( counts.value( k ), QStringLiteral( "?" ) );
            if( got != v ) fails << QStringLiteral( "%1 %2, expected %3" ).arg( k, got, v );
        }
    }
    if( !fails.isEmpty() ) {
        for( const QString &f : fails ) qWarning().noquote() << where << "FAIL" << f;
        for( const QString &l : report ) qWarning().noquote() << where << "got:" << l;
        return { false, nullptr };
    }
    qInfo().noquote() << where << QStringLiteral( ": OK (%1 check(s))" ).arg( checks_.size() );
    return { true, nullptr };
}

void SAssertDrumMapAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", trackPath_ );
    elem.setAttribute( "slotIndex", slotIndex_ );
    for( auto it = checks_.constBegin(); it != checks_.constEnd(); ++it )
        elem.setAttribute( it.key(), it.value() );
}

bool SAssertDrumMapAction::readXml( const QDomElement &elem, int /*version*/ )
{
    trackPath_ = elem.attribute( "trackPath", "0" );
    slotIndex_ = elem.attribute( "slotIndex", "0" ).toInt();
    checks_.clear();
    for( const QString &k : knownAttributes() ) {
        if( k == QLatin1String( "trackPath" ) || k == QLatin1String( "slotIndex" ) ) continue;
        if( elem.hasAttribute( k ) ) checks_.insert( k, elem.attribute( k ) );
    }
    return true;
}

QStringList SAssertDrumMapAction::knownAttributes() const
{
    return { QStringLiteral( "trackPath" ), QStringLiteral( "slotIndex" ), QStringLiteral( "line" ),
             QStringLiteral( "contains" ),  QStringLiteral( "absent" ),    QStringLiteral( "lines" ),
             QStringLiteral( "mapped" ),    QStringLiteral( "zones" ),     QStringLiteral( "unclassified" ),
             QStringLiteral( "ambiguous" ), QStringLiteral( "notOneShot" ),
             QStringLiteral( "noFreeKey" ), QStringLiteral( "skipped" ),
             QStringLiteral( "byAudio" ), QStringLiteral( "splitBySound" ) };
}

static const bool s_reg_assertdrummap =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "assert-drum-map" ),
          [] { return new SAssertDrumMapAction; } ),
      true );
