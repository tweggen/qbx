
#include <qobject.h>
#include <QDebug>
#include <algorithm>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>

#include <cstdint>
#include <cstdlib>

using namespace std;

#include "app/model/sobject.h"
#include "app/model/sproject.h"
#include "app/model/sprojectprops.h"
#include "app/model/sexternfile.h"
#include "app/model/svaultref.h"
#include "app/model/sappcontext.h"
#include "tw/schedule/capture_revalidator.h"
#include "tw/graph/twcomponent.h"
#include <QTimer>

// Minimal XML escaping for embedding a JSON string inside a single-quoted
// attribute. JSON's own double quotes are fine inside single quotes; we only
// need to guard the characters that would break the attribute or the markup.
static QString xmlAttrEscape( const QString &s )
{
    QString out = s;
    out.replace( '&', "&amp;" );
    out.replace( '<', "&lt;" );
    out.replace( '\'', "&apos;" );
    return out;
}

#include "app/model/slink.h"


QString QuoteString( const QString &org )
{
    return org;
}

QString UnquoteString( const QString &org )
{
    return org;
}

int SProject::serialize( QTextStream &o )
{
    o << "<SProject fileName='"+fileName_+"' rootId='";
    // As the link to he current root component is not my child, I
    // have to serialize it explicitely.
    if( soRoot_ ) {
        o << reinterpret_cast<std::uintptr_t>(&(soRoot_->getSObject()));
    } else {
        o << "0";
    }
    o << "'";
    serializeSelfAttributes( o );
    o << ">\n";
    const QObjectList& children = this->children();
    for (QObjectList::const_iterator it = children.begin(); it != children.end(); ++it ) {
        SObject* so = (SObject*) *it;        
        int res = so->serialize( o );
        if( res<0 ) break;
    }
    o << "</SProject>";
    return 0;
}

int SProject::serializeSelfAttributes( QTextStream &o )
{
    // Wire-format version (proposal 37 D8a). Written unconditionally, read
    // with a default of 1, never a reason to refuse a document — see
    // SProject::FORMAT_VERSION.
    o << " formatVersion='" << FORMAT_VERSION << "'";
    o << " bpmTempo='" << (double) getBPMTempo() << "'";
    o << " sampleRate='" << sampleRate_ << "'";
    o << " channels='" << channels_ << "'";
    o << " posFactor='" << QString::fromStdString( posFactor_.toString() ) << "'";
    o << " candidateRates='";
    for( size_t i = 0; i < candidateRates_.size(); ++i ) {
        if( i ) o << ",";
        o << candidateRates_[i];
    }
    o << "'";

    // The generic property dict, serialized as JSON in a single attribute.
    QJsonObject obj = QJsonObject::fromVariantMap( properties_ );
    QByteArray json = QJsonDocument( obj ).toJson( QJsonDocument::Compact );
    o << " properties='" << xmlAttrEscape( QString::fromUtf8( json ) ) << "'";
    return 0;
}

int SProject::readPreChildrenAttributes( QDomElement &element )
{
    QString data;

    // Wire-format version. Absent = 1 (every project written before proposal
    // 36). A HIGHER version is warned about and then read anyway: the document
    // is still XML we know how to walk, an element we do not know is already
    // skipped by name, and refusing would strand a user's file on the build
    // they happen to have installed.
    bool fvOk = false;
    const int fv = element.attribute( "formatVersion", "1" ).toInt( &fvOk );
    formatVersion_ = ( fvOk && fv > 0 ) ? fv : 1;
    if( formatVersion_ > FORMAT_VERSION ) {
        qWarning() << QString( "Project declares formatVersion '%1', newer than "
                               "this build understands (%2); loading it anyway — "
                               "anything it describes that we do not know will be "
                               "skipped with its own warning." )
                          .arg( formatVersion_ ).arg( (int) FORMAT_VERSION );
    }

    data = element.attribute( "bpmTempo", "120.0" );
    setBPMTempo( data.toDouble() );

    // Load sample rate from file; default to 44100 for legacy pre-sample-rate files.
    // WARNING: If this file was saved with a different sample rate and the attribute
    // is missing/corrupted, all timeline positions will be incorrect (scaled by the
    // ratio of saved-rate to loaded-rate).
    QString srateStr = element.attribute( "sampleRate" );
    if( srateStr.isEmpty() ) {
        qWarning() << "WARNING: Project file missing sampleRate attribute. "
                   << "Defaulting to 44100 Hz. If this file was created with a different "
                   << "sample rate, timeline positions will be misaligned. Save the project "
                   << "to correct this.";
        setSRate( 44100 );
    } else {
        setSRate( srateStr.toInt() );
    }

    // Channel count — the sampleRate idiom above, deliberately copied.
    //
    // A missing attribute means a file written before proposal 36 M1, and every
    // such file sounds like 2 channels, so 2 is the only defensible default.
    // It WARNS rather than defaulting silently for the same reason the rate
    // does: a wrong channel count is as corrupting as a wrong rate — it would
    // silently narrow or widen the project's output the day the signal flow
    // goes wide (B5). Exactly one warning per load, whichever way it fails.
    //
    // A present-but-invalid value (a typo, a hand-edit, a width a future build
    // wrote and this one does not know) also falls back to 2 rather than
    // refusing the document: a project must never fail to open over this.
    QString chStr = element.attribute( "channels" );
    if( chStr.isEmpty() ) {
        qWarning() << "WARNING: Project file missing channels attribute. "
                   << "Defaulting to 2 channels (stereo), which is what every "
                   << "project written before this attribute existed sounds "
                   << "like. Save the project to correct this.";
        setChannels( 2 );
    } else {
        bool ok = false;
        int ch = chStr.toInt( &ok );
        if( !ok || !isValidChannelCount( ch ) ) {
            qWarning() << "WARNING: Project file has an unsupported channels "
                       << "attribute" << chStr
                       << "- defaulting to 2. Supported: 1, 2, 4, 6, 8.";
            setChannels( 2 );
        } else {
            setChannels( ch );
        }
    }

    // Load position factor (time coordinate scaling). Default to 1/sampleRate.
    QString posFactorStr = element.attribute( "posFactor" );
    if( !posFactorStr.isEmpty() ) {
        posFactor_ = parseFractionOrDouble( posFactorStr.toStdString() );
    }
    // If not present in file, posFactor was already set to 1/sampleRate in setSRate()

    QString cr = element.attribute( "candidateRates", "44100,48000,88200,96000" );
    std::vector<std::uint32_t> rates;
    const QStringList parts = cr.split( ',', Qt::SkipEmptyParts );
    for( const QString &p : parts ) {
        bool ok = false;
        unsigned int v = p.trimmed().toUInt( &ok );
        if( ok && v > 0 ) rates.push_back( v );
    }
    if( !rates.empty() ) setCandidateRates( std::move( rates ) );

    // Generic property dict (JSON). Merge over the seeded defaults so missing
    // keys keep their default and unknown (future) keys are preserved.
    const QString pj = element.attribute( "properties" );
    if( !pj.isEmpty() ) {
        QJsonParseError err;
        QJsonDocument doc = QJsonDocument::fromJson( pj.toUtf8(), &err );
        if( err.error == QJsonParseError::NoError && doc.isObject() ) {
            const QVariantMap loaded = doc.object().toVariantMap();
            for( auto it = loaded.cbegin(); it != loaded.cend(); ++it ) {
                properties_.insert( it.key(), it.value() );
            }
        } else {
            qWarning() << "SProject: ignoring malformed properties JSON:" << err.errorString();
        }
    }
    return 0;
}

QVariant SProject::prop( const QString &key, const QVariant &defaultValue ) const
{
    return properties_.value( key, defaultValue );
}

void SProject::setProp( const QString &key, const QVariant &value )
{
    if( properties_.value( key ) == value ) return;   // no-op if unchanged
    properties_.insert( key, value );
    emit propertyChanged( key, value );
}

void SProject::resetPropertiesToDefaults()
{
    properties_ = SProjectProps::defaults();
}

bool SProject::hasProp( const QString &key ) const
{
    return properties_.contains( key );
}

void SProject::removeProp( const QString &key )
{
    if( !properties_.contains( key ) ) return;
    properties_.remove( key );
    emit propertyChanged( key, QVariant() );
}

SObject *SProject::masterRoot() const
{
    if( soRoot_ ) {
        return &(soRoot_->getSObject());
    } else {
        return NULL;
    }
}

void SProject::setRootComponent( SObject *obj )
{
    // No change?
    if( (soRoot_ && (obj==&(soRoot_->getSObject())))
        || (!soRoot_ && obj==NULL) ) return;
    // FIXME: Trigger views.
    if( soRoot_ ) {
        // Dereference old one.
        delete soRoot_;
        soRoot_ = NULL;
    }
    if( obj ) {
        soRoot_ = new SLink( *obj, NULL );
    }
}

void SProject::setTempoMap( const twTempoMap &map )
{
    tempoMap_ = map;
    // One signal for every tempo-derived view. bpmTempoChanged is what the
    // ruler, the transport box and SMidiCut already listen to, and BPM is the
    // map's derived view — a second signal would only let the two drift.
    emit bpmTempoChanged( tempoMap_.bpm() );
}

void SProject::setBPMTempo( double newTempo )
{
    // BPM is a VIEW of the map (D2): this stores round(6e7/bpm) µs per quarter
    // and everything reads back through the map. Callers are the `set-tempo`
    // verb and the loader; a direct call from a widget is the bug this
    // proposal removed (the ruler dialog and the transport box both did it).
    twTempoMap map = tempoMap_;
    map.setBpm( newTempo );
    setTempoMap( map );
}

void SProject::setSRate( int rate )
{
    if( rate <= 0 ) return;
    sampleRate_ = rate;
    // Initialize posFactor to 1/sampleRate (default: positions in sample units)
    posFactor_ = Fraction( 1, rate );
    emit sampleRateChanged( rate );
}

bool SProject::isValidChannelCount( int n )
{
    // 1 / 2 / 4 / 6 / 8 — the widths proposal 36 delivers. Not "any n >= 1":
    // every one of these has to be a real, gated configuration by B5, and an
    // arbitrary width would be a promise nothing keeps.
    return n == 1 || n == 2 || n == 4 || n == 6 || n == 8;
}

void SProject::setChannels( int n )
{
    if( !isValidChannelCount( n ) ) {
        qWarning() << "SProject::setChannels: refusing unsupported channel count"
                   << n << "- supported: 1, 2, 4, 6, 8.";
        return;
    }
    if( n == channels_ ) return;
    channels_ = n;
    // DELIBERATELY the end of the line (proposal 36 M1): nobody connects this
    // to a bus count yet. The signal exists so B4/B5 has one seam to widen,
    // not because anything downstream is listening today.
    emit channelsChanged( n );
}

void SProject::setCandidateRates( std::vector<std::uint32_t> rates )
{
    if( rates.empty() ) return;
    candidateRates_ = std::move( rates );
}

length_t SProject::getDurationFrames() const
{
    // ONE notion of "how long is this project": the root container's content
    // extent, which the model already maintains and the arranger already draws
    // (SStdMixer::getDuration() -> SObject::getChildrenExtent(), relayed to
    // SStdMixerView::contentDurationChanged). No second traversal — a duration
    // that disagreed with the one on screen would be worse than the old
    // hardcoded constant.
    //
    // getChildrenExtent() reports the LAST END, not end-minus-first-start, so
    // this is the arrangement end measured from position 0 — exactly what a
    // whole-project render needs.
    SObject *root = masterRoot();
    if( !root ) return 0;
    length_t frames = root->getDuration();
    // An EMPTY container reports 1, not 0: both SStdMixer::getDuration() and
    // STrack::getDuration() floor their extent at 1 sample. Treat that sentinel
    // as what it means — no content.
    if( frames <= 1 ) return 0;
    return frames;
}

double SProject::getDurationSeconds() const
{
    const int rate = getSRate();
    if( rate <= 0 ) return 0.0;
    return (double) getDurationFrames() / (double) rate;
}

bool SProject::hasTimeSelection() const
{
    return prop(SProjectProps::RangeValid, false).toBool();
}

SProject::TimeRange SProject::getTimeSelection() const
{
    // Read from the UI's time-range marker (stored in samples)
    bool rangeValid = prop(SProjectProps::RangeValid, false).toBool();
    if (rangeValid) {
        // Convert from samples to seconds using project sample rate
        double sampleRate = getSRate();
        double startSec = prop(SProjectProps::RangeStart, 0).toULongLong() / sampleRate;
        double endSec = prop(SProjectProps::RangeEnd, 0).toULongLong() / sampleRate;
        return { startSec, endSec };
    }
    return { 0.0, getDurationSeconds() };
}

void SProject::setTimeSelection(double startSeconds, double endSeconds)
{
    // Store in the UI's time-range marker (convert from seconds to samples)
    double sampleRate = getSRate();
    setProp(SProjectProps::RangeValid, true);
    setProp(SProjectProps::RangeStart, (qulonglong)(startSeconds * sampleRate));
    setProp(SProjectProps::RangeEnd, (qulonglong)(endSeconds * sampleRate));
}

void SProject::clearTimeSelection()
{
    properties_.remove("render/timeSelection_in");
    properties_.remove("render/timeSelection_out");
}

void SProject::setFileName( const QString &fileName )
{
    fileName_ = fileName;
    emit fileNameChanged( fileName_ );
}

void SProject::setProjectFilePath( const QString &path )
{
    // Absolutized once, here, so every consumer gets the same anchor no matter
    // what the working directory was when the save/load was requested.
    projectFilePath_ = path.isEmpty()
        ? QString()
        : QDir::cleanPath( QFileInfo( path ).absoluteFilePath() );
}

QString SProject::projectDir() const
{
    if( projectFilePath_.isEmpty() ) return QString();   // untitled
    return QFileInfo( projectFilePath_ ).absolutePath();
}

void SProject::addExternObject( const SExternFile &extObject )
{
    QString externFileName = extObject.getFileName();
    qWarning() << QString( "Name of extern file is \"%1\"." ).arg( externFileName );
    externFileDict_.insert( externFileName, const_cast<SExternFile*>( &extObject ) );
    emit externFileAdded( extObject );
}

void SProject::removeExternObject( QString &fileName )
{
    // Guard against being called during destruction of a partial load
    // when this method might be called from a child's destructor
    if( !fileName.isEmpty() && externFileDict_.contains( fileName ) ) {
        externFileDict_.remove( fileName );
        emit externFileRemoved( fileName );
    }
}

void SProject::beginLoad()
{
    isLoading_ = true;
    missingFiles_.clear();
    missingVaultRefs_.clear();
}

void SProject::noteMissingVaultRef( const SVaultRef &ref, const QString &why,
                                    const QString &where )
{
    // One entry per ITEM: six clips and a layer on one absent sample are one
    // thing to find.
    for( const MissingVaultRef &m : missingVaultRefs_ )
        if( m.ref.hash == ref.hash ) return;
    missingVaultRefs_.push_back( MissingVaultRef{ ref, why, where } );
}

void SProject::endLoad()
{
    isLoading_ = false;
}

void SProject::noteMissingFile( const QString &stored, const QString &resolved,
                                const QString &where )
{
    // De-duplicate: one sample referenced by six clips is ONE missing file to
    // the user, and the report reads as a list of files, not of references.
    for( const MissingFile &m : missingFiles_ )
        if( m.resolved == resolved ) return;
    missingFiles_.push_back( MissingFile{ stored, resolved, where } );
}

void SProject::forgetMissingVaultRef( const QString &hash )
{
    if( hash.isEmpty() ) return;
    for( int i = missingVaultRefs_.size() - 1; i >= 0; --i )
        if( missingVaultRefs_[i].ref.hash == hash ) missingVaultRefs_.remove( i );
    // The clip line a vault placeholder adds is keyed `vault:<hash> -- <why>`
    // (SPlainWave::instantiateVaultRef_).
    const QString key = SVaultRef::srcOf( hash );
    for( int i = missingFiles_.size() - 1; i >= 0; --i ) {
        const QString &r = missingFiles_[i].resolved;
        if( r == key || r.startsWith( key + QLatin1Char( ' ' ) ) ) missingFiles_.remove( i );
    }
}

QString SProject::relinkMissingExternFile( const QString &key, const QString &localPath,
                                           const SVaultRef *ref )
{
    SExternFile *ef = externFileDict_.value( key );
    if( !ef ) return QStringLiteral( "no extern file %1" ).arg( key );
    if( !ef->isMissing() ) return QStringLiteral( "%1 is not missing" ).arg( key );
    // One object per local file (linkToFile's cache): a found file that this
    // project ALREADY reads under another reference cannot become a second
    // object on the same path -- the dictionary has one slot per path and
    // ~SPlainWave deregisters by name. Refused, with the reason; rare.
    if( key != localPath && externFileDict_.contains( localPath ) )
        return QStringLiteral( "%1 is already in this project as another sample" ).arg( localPath );
    const QString why = ef->relinkMissingTo( localPath );
    if( !why.isEmpty() ) return why;
    if( ref ) ef->setVaultRef( *ref );
    // Rekey, as relocateExternFile does, and announce it the same way.
    externFileDict_.remove( key );
    externFileDict_.insert( localPath, ef );
    emit externFileRemoved( key );
    emit externFileAdded( *ef );
    return QString();
}

bool SProject::relocateExternFile( const QString &from, const QString &to )
{
    if( from.isEmpty() || to.isEmpty() || from == to ) return false;
    SExternFile *ef = externFileDict_.value( from );
    if( !ef ) return false;
    if( !ef->relocateTo( to ) ) return false;

    // Rekey. The dictionary is the project's only index of extern files and
    // ~SPlainWave removes itself BY ITS OWN CURRENT NAME, so leaving the old
    // key behind would leave a dangling entry at teardown.
    externFileDict_.remove( from );
    externFileDict_.insert( to, ef );

    // The views key their rows by path too (SExternFileList::itemDict_), so the
    // move is announced as a removal plus an addition rather than in place —
    // there is no rename signal, and inventing one would need every consumer to
    // learn about it for a case that happens once per collect.
    emit externFileRemoved( from );
    emit externFileAdded( *ef );
    return true;
}

static QVector<SProject::ExternalSourceProvider> &externalSourceProviders()
{
    static QVector<SProject::ExternalSourceProvider> providers;
    return providers;
}

void SProject::registerExternalSourceProvider( ExternalSourceProvider p )
{
    if( p && !externalSourceProviders().contains( p ) ) externalSourceProviders().append( p );
}

QStringList SProject::externalMediaPaths() const
{
    QStringList out;
    if( projectFilePath_.isEmpty() ) return out;   // untitled: nothing to be outside OF
    const QString projectDir =
        QDir::cleanPath( QFileInfo( projectFilePath_ ).absolutePath() );
    if( projectDir.isEmpty() ) return out;

    for( auto it = externFileDict_.constBegin();
         it != externFileDict_.constEnd(); ++it ) {
        if( !it.value() ) continue;
        // A VAULT REFERENCE (plan 59 inv. 7) is outside wherever the vault
        // keeps its file: the project does not carry it. A placeholder is
        // keyed `vault:<hash>` and carries the reference it was read with.
        const SVaultRef &ref = it.value()->vaultRef();
        if( ref.isValid() ) { out << SVaultRef::srcOf( ref.hash ); continue; }
        if( SVaultRef::isVaultSrc( it.value()->getFileName() ) ) {
            out << it.value()->getFileName();
            continue;
        }
        const QString abs = QDir::cleanPath(
            QFileInfo( it.value()->getFileName() ).absoluteFilePath() );
        // "Inside the project folder" means inside it OR ANY SUBDIRECTORY of
        // it — the <projectdir>/media/ the media browser drops into is the
        // commonest case and must count as self-contained. The trailing
        // separator is what stops "/x/proj2" matching a project in "/x/proj".
        if( abs == projectDir || abs.startsWith( projectDir + QLatin1Char( '/' ) ) )
            continue;
        out << abs;
    }
    // The slices' own references (a sampler layer's source).
    for( ExternalSourceProvider p : externalSourceProviders() )
        out << p( *this, projectDir );
    out.sort();
    out.removeDuplicates();   // a clip and a layer on one item are one item
    return out;
}

void SProject::registerAsset( const QString &name, SObject *body )
{
    if( !body || name.isEmpty() ) return;
    if( assetDict_.contains( name ) ) {
        qWarning() << QString( "SProject::registerAsset: name already in use: \"%1\"." )
                          .arg( name );
        return;
    }
    assetDict_.insert( name, body );
    body->addRef();                  // pin: the asset survives with zero placements
    emit assetAdded( name, *body );
}

void SProject::unregisterAsset( const QString &name )
{
    SObject *body = assetDict_.take( name );
    if( !body ) return;
    emit assetRemoved( name );       // let listeners drop their row before the body dies
    body->removeRef();               // may bring the refcount to 0 -> deleteLater
}

SObject *SProject::asset( const QString &name ) const
{
    return assetDict_.value( name );
}

bool SProject::hasAsset( const QString &name ) const
{
    return assetDict_.contains( name );
}

QString SProject::assetNameOf( const SObject *body ) const
{
    if( !body ) return QString();
    for( auto it = assetDict_.constBegin(); it != assetDict_.constEnd(); ++it ) {
        if( it.value() == body ) return it.key();
    }
    return QString();
}

void SProject::clearAssets()
{
    const QList<QString> names = assetDict_.keys();
    for( const QString &n : names ) unregisterAsset( n );
}

QList<QString> SProject::assetNames() const
{
    return assetDict_.keys();
}

// --- Loaded orphans (QBX-314) ---------------------------------------------
//
// The pin the asset and arrangement registries take, for the objects no
// registry names: a clip the file holds and nothing in the file places.
// See the header and model/CONTRACT.md "Loaded orphans".

void SProject::pinLoadedOrphan( SObject *obj )
{
    if( !obj ) return;
    for( const QPointer<SObject> &p : loadedOrphans_ ) {
        if( p == obj ) return;          // one pin per object, never two
    }
    obj->addRef();
    loadedOrphans_.append( QPointer<SObject>( obj ) );
}

QList<SObject *> SProject::loadedOrphans() const
{
    QList<SObject *> out;
    for( const QPointer<SObject> &p : loadedOrphans_ )
        if( p ) out.append( p.data() );
    return out;
}

int SProject::releaseLoadedOrphans( const QList<SObject *> &clips )
{
    // The pins are taken off the list FIRST and dropped afterwards, for
    // clearLoadedOrphans()' reason: nothing below may see a half-edited list.
    QList<QPointer<SObject> > dropped;
    for( int i = loadedOrphans_.size() - 1; i >= 0; --i ) {
        SObject *p = loadedOrphans_.at( i ).data();
        if( p && clips.contains( p ) ) {
            dropped.append( loadedOrphans_.at( i ) );
            loadedOrphans_.removeAt( i );
        }
    }
    for( const QPointer<SObject> &p : dropped ) {
        if( p ) p->removeRef();
    }
    return dropped.size();
}

void SProject::clearLoadedOrphans()
{
    // Taken by value and cleared first: a removeRef() that reaches zero only
    // schedules the deletion, but nothing below may see a half-cleared list.
    QList<QPointer<SObject> > pins;
    pins.swap( loadedOrphans_ );
    for( const QPointer<SObject> &p : pins ) {
        if( p ) p->removeRef();
    }
}

// --- Arrangement registry (proposal 09 D3) --------------------------------
//
// Mirrors the asset registry above, including the pin, for the reason given in
// the header: an arrangement root hangs off no SLink in the master tree, so the
// reference taken here is the only thing that keeps it alive across a load.

void SProject::registerArrangement( const QString &name, SObject *root )
{
    if( !root || name.isEmpty() ) return;
    // A NAME MAY NOT CONTAIN ':'. It is the qualifier separator in a path
    // ("Drums:0,1"), and parseQualified splits on the FIRST one -- so an
    // arrangement called "Drum:Loop" would make every path addressing it parse
    // as root "Drum" plus "Loop...".toInt() == 0, i.e. resolve silently in the
    // MASTER at lane 0. Refused here, at the one chokepoint every route
    // (the verbs, the extraction, the loader) passes through.
    if( name.contains( QLatin1Char( ':' ) ) ) {
        qWarning() << QString( "SProject::registerArrangement: refused, a name "
                               "may not contain ':' (it separates the root from "
                               "the path): \"%1\"." ).arg( name );
        return;
    }
    // ...AND MAY NOT BEGIN WITH '$' (proposal 45 M7). '$' is reserved for
    // system addressing -- "$master", "$send0", "$send:Reverb" -- and
    // parseQualified now treats a leading '$' as "this is a PATH, not a
    // qualifier". An arrangement called "$send" would therefore be
    // unaddressable rather than merely oddly named. Reserved here, at the same
    // chokepoint, so the parser's assumption is enforced and not assumed.
    if( name.startsWith( QLatin1Char( '$' ) ) ) {
        qWarning() << QString( "SProject::registerArrangement: refused, a name "
                               "may not begin with '$' (it is reserved for "
                               "system lanes): \"%1\"." ).arg( name );
        return;
    }
    if( arrangementDict_.contains( name ) ) {
        qWarning() << QString( "SProject::registerArrangement: name already in "
                               "use: \"%1\"." ).arg( name );
        return;
    }
    arrangementDict_.insert( name, root );
    root->addRef();                  // pin: survives with zero placements
    emit arrangementRegistered( name, *root );
}

void SProject::unregisterArrangement( const QString &name )
{
    SObject *root = arrangementDict_.take( name );
    if( !root ) return;
    emit arrangementUnregistered( name );   // listeners drop their row first
    root->removeRef();                      // may reach 0 -> deleteLater
}

SObject *SProject::arrangement( const QString &name ) const
{
    return arrangementDict_.value( name );
}

bool SProject::hasArrangement( const QString &name ) const
{
    return arrangementDict_.contains( name );
}

QString SProject::arrangementNameOf( const SObject *root ) const
{
    if( !root ) return QString();
    for( auto it = arrangementDict_.constBegin();
         it != arrangementDict_.constEnd(); ++it ) {
        if( it.value() == root ) return it.key();
    }
    return QString();
}

void SProject::clearArrangements()
{
    const QList<QString> names = arrangementDict_.keys();
    for( const QString &n : names ) unregisterArrangement( n );
    // AFTER the per-name unregistrations, so a listener that acts on both
    // sees the named roots already dealt with. Emitted even when there was
    // nothing to unregister: the boundary is crossed either way, and the
    // nameless master root is exactly the case where the loop above runs zero
    // times and something still has to be dropped (QBX-234).
    emit arrangementsCleared();
}

QList<QString> SProject::arrangementNames() const
{
    QList<QString> names = arrangementDict_.keys();
    // Deterministic order: a QHash iterates arbitrarily, and both the
    // serializer's ordering and assert-arrangements' output would otherwise
    // vary run to run.
    std::sort( names.begin(), names.end() );
    return names;
}

static SProject::ExternFileFactory &externFileFactory()
{
    static SProject::ExternFileFactory factory = nullptr;
    return factory;
}

void SProject::registerExternFileFactory( ExternFileFactory f )
{
    externFileFactory() = f;
}

static QHash<QString, SProject::ContentFileFactory> &contentFileFactories()
{
    static QHash<QString, SProject::ContentFileFactory> factories;
    return factories;
}

void SProject::registerContentFileFactory( const QStringList &suffixes,
                                           ContentFileFactory f )
{
    if( !f ) return;
    for( const QString &sfx : suffixes )
        contentFileFactories().insert( sfx.toLower(), f );
}

QStringList SProject::contentFileSuffixes()
{
    QStringList out = contentFileFactories().keys();
    out.sort();
    return out;
}

SLink *SProject::linkToFile( QString &fileName )
{
    // Resolve a relative path against the action-script directory when one is
    // set and the file actually exists there. This makes a .qxa's
    // "../foo.wav" resolve next to the script regardless of the working
    // directory — otherwise a test run from the wrong CWD silently picks up a
    // stale same-named file elsewhere (see proposal 19 Phase 0). Falls back to
    // the path as given (CWD-relative) when unset or not found, so GUI use is
    // unchanged.
    if( !sampleBaseDir_.isEmpty() && QFileInfo( fileName ).isRelative() ) {
        const QString resolved =
            QDir::cleanPath( QDir( sampleBaseDir_ ).filePath( fileName ) );
        if( QFileInfo::exists( resolved ) ) {
            fileName = resolved;
        }
    }

    // Suffix-claimed content (a .mid) first: it is materialised inline and has
    // no extern-file identity to cache (see registerContentFileFactory).
    const QString suffix = QFileInfo( fileName ).suffix().toLower();
    if( ContentFileFactory cf = contentFileFactories().value( suffix, nullptr ) ) {
        SObject *obj = cf( this, fileName );
        if( !obj ) return NULL;
        return new SLink( *obj );
    }

    SExternFile *ef = externFileDict_.value( fileName );
    if( !ef ) {
        ExternFileFactory factory = externFileFactory();
        if( !factory ) return NULL;
        ef = factory( this, fileName );
        if( !ef ) return NULL;
    }
    return new SLink( *ef );
}

SProject::~SProject()
{
    // QUIESCE FIRST, ON EVERY PATH, BEFORE TOUCHING THE OBJECT GRAPH.
    //
    // The revalidator is a MEMBER, so leaving this to its own destructor runs
    // it at the closing brace of this function — i.e. after the refcount
    // cascade and the survivor pass below have deleted every SObject in the
    // project. The pool's revalidation lane holds BORROWED IRevalidatable*
    // pointers into exactly those objects, and its workers are adopted by Qt
    // (SObject::revalCompleted posts a queued invokeMethod), so the damage
    // surfaces at the far end as a fault in Qt's per-thread teardown rather
    // than anywhere near the object that was freed under a worker.
    //
    // ~SCut retires itself from the pool, which covers the reval lane for the
    // one class that schedules into it — but it covers it one object at a
    // time, in the middle of a cascade that keeps scheduling MORE work as
    // objects invalidate on their way out. Quiescing once, up front, is the
    // property; the per-object retire is the belt.
    //
    // This subsumes the pauseRevalidation() that used to guard the partial-load
    // path alone: shutdown() is the same drain plus a join and a one-way gate,
    // so nothing can be scheduled behind it.
    shutdownRevalidation();

    // For partially-loaded projects that failed during object creation, skip
    // the normal cleanup since accessing the partially-constructed objects
    // could crash. Qt's parent-child mechanism will still clean them up.
    if( isPartialLoad_ ) {
        return;
    }

    DTOR_DEL( soRoot_ );   // drop the root reference (parent==NULL, not a child)

    // Release the pins registerAsset() took. They are the PROJECT's own
    // references: held here they make every asset body — and its whole
    // subtree — look permanently referenced, so the cascade below skips it and
    // the survivor pass has to hard-delete it while live SLinks still point at
    // it. Drop them first and the normal cascade collects assets like anything
    // else. (No assetRemoved signal: the views are already detached by now.)
    {
        const QList<SObject*> bodies = assetDict_.values();
        assetDict_.clear();
        for( SObject *body : bodies ) {
            if( body ) body->removeRef();
        }
    }

    // The loaded-orphan pins (QBX-314) go the same way: held here they make
    // every orphan look permanently referenced, so the cascade below would
    // skip it and the survivor pass would hard-delete it with a warning.
    // Dropped, an orphan is a zero-count child like any other.
    clearLoadedOrphans();

    // The arrangement pins go the same way, and for the same reason: held here
    // they make a whole detached root look permanently referenced, so the
    // cascade below would skip it and the survivor pass would hard-delete it
    // with live SLinks (the assets windowing it) still pointing at it.
    {
        const QList<SObject*> roots = arrangementDict_.values();
        arrangementDict_.clear();
        for( SObject *root : roots ) {
            if( root ) root->removeRef();
        }
    }

    // Tear down the object graph here, in the destructor body, while our members
    // (externFileDict_, ...) are still alive — child destructors call back into
    // the project (e.g. SPlainWave deregisters itself from externFileDict_).
    //
    // Every SObject is both a QObject child of the project AND reference-counted
    // via SLinks. Delete only objects whose reference count has reached zero,
    // repeatedly: deleting an object frees its child SLinks, which drop the
    // references they held, bringing the next layer to zero. Starting from the
    // root (whose reference we just dropped) this cascades root -> leaf, so no
    // SLink ever dereferences an already-freed object.
    bool progress = true;
    while( progress ) {
        progress = false;
        const QObjectList kids = children();   // copy: mutates as we delete
        for( QObject *kid : kids ) {
            // Use dynamic_cast to safely check if child is an SObject.
            // Non-SObject QObjects (like DSP components) are skipped here
            // and handled by Qt's parent-child cleanup below.
            SObject *so = dynamic_cast<SObject*>( kid );
            if( so && so->getNReferences() == 0 ) {
                // Explicit lifecycle control: remove from parent first, then delete.
                // This makes the parent-child relationship state transition explicit.
                // Destructors that call getProjectSafe() will safely get nullptr,
                // avoiding any implicit behavior during destruction.
                so->setParent( nullptr );
                delete so;
                progress = true;
            }
        }
    }

    // Survivors: objects the cascade could not reach because something outside
    // the project still references them (an undo-stack action's pin is the
    // usual case) or because they form a cycle. Normally this list is empty.
    //
    // Deleting them outright — what this used to do — is what produced the
    // "destroyed with N live reference(s)" crash: every SLink still pointing at
    // the freed object dangled, and the next ~SLink ran removeRef() on freed
    // memory. So delete referrers BEFORE referents: repeatedly take the
    // survivors that no other survivor links to. That order guarantees each
    // object dies only once nothing inside the project can still reach it.
    QList<SObject*> remaining;
    for( QObject *kid : children() ) {
        if( SObject *so = dynamic_cast<SObject*>( kid ) ) remaining.append( so );
    }
    while( !remaining.isEmpty() ) {
        QHash<SObject*,int> inDegree;
        for( SObject *so : remaining ) inDegree.insert( so, 0 );
        auto countEdge = [&inDegree]( SLink *lk ) {
            if( !lk ) return;
            auto it = inDegree.find( &lk->getSObject() );
            if( it != inDegree.end() ) ++it.value();
        };
        for( SObject *so : remaining ) {
            for( SLink *lk : so->childLinks() )     countEdge( lk );
            // Owned-but-not-child links are edges too, and missing one is not a
            // near miss: STrack's reference to its SPluginChain is invisible to
            // childLinks(), so this pass used to put the chain in the SAME batch
            // as its track, delete the chain first, and leave ~STrack's
            // `delete cpPluginChainRef_` calling removeRef() on freed memory —
            // the teardown SEGFAULT after a passing headless run.
            for( SLink *lk : so->ownedRefLinks() ) countEdge( lk );
        }
        QList<SObject*> batch;
        for( SObject *so : remaining ) {
            if( inDegree.value( so )==0 ) batch.append( so );
        }
        if( batch.isEmpty() ) {
            // A cycle among the survivors: no safe order exists. Take the whole
            // rest — the per-object warnings below still name what dangled.
            batch = remaining;
        }
        for( SObject *so : batch ) {
            if( so->getNReferences() > 0 ) {
                qWarning( "SProject::~SProject(): '%s' outlived the refcount "
                          "cascade with %d reference(s) held outside the "
                          "project.",
                          qPrintable( so->getSName() ), so->getNReferences() );
            }
            so->setParent( nullptr );
            delete so;
            remaining.removeOne( so );
        }
    }

    // Non-SObject children (DSP components and friends) are Qt's to clean up.
}

void SProject::markAsPartialLoad()
{
    // Mark project as partially-loaded so destructor skips unsafe cleanup.
    // Qt's parent-child mechanism will still clean up children safely.
    isPartialLoad_ = true;
}

SProject::SProject()
    : soRoot_( NULL ),
      sampleRate_( 48000 ),
      channels_( 2 ),
      posFactor_( 1, 48000 ),
      candidateRates_{ 44100, 48000, 88200, 96000 },
      properties_( SProjectProps::defaults() )
{
    // Initialize async capture revalidation infrastructure (Phase 4).
    // Pre-allocate page pool: 2048 pages × 256kB = 512MB per project.
    // This supports ~100-500 concurrent cut revalidations with headroom.
    pagePool_ = std::make_unique<CapturePagePool>(2048);

    // Spawn worker thread pool: 8 threads for aggressive race condition testing.
    // In production, this can be dialed back to 2-4 (diminishing returns above that).
    //
    // SMARAGD_REVAL_WORKERS overrides the count (clamped to [1,64]) — the
    // determinism gates sweep it (repeat_test.sh's 4th argument; proposal 19).
    // "0" disables background revalidation entirely (no revalidator): the
    // decisive is-it-a-worker-race diagnostic from the proposal-19 hunts.
    int numWorkers = 8;
    bool noReval = false;
    if (const char *env = getenv("SMARAGD_REVAL_WORKERS")) {
        int n = atoi(env);
        if (n == 0)      noReval = true;
        else if (n > 0)  numWorkers = n < 64 ? n : 64;
    }
    if (!noReval)
        revalidator_ = std::make_unique<CaptureRevalidator>(pagePool_.get(), numWorkers);

#if 0
    soRoot_ = new SStdMixer( this );
#endif
}

void SProject::pauseRevalidation()
{
    if (revalidator_) revalidator_->pause();
}

void SProject::resumeRevalidation()
{
    if (revalidator_) revalidator_->resume();
}

void SProject::shutdownRevalidation()
{
    if (revalidator_) revalidator_->shutdown();
}

void SProject::enableInvalidation()
{
    if (invalidationSuppressed_ > 0) {
        invalidationSuppressed_--;
    }

    // If we just disabled the last suppression, trigger full revalidation pass.
    // All cuts that were loaded need their captures recomputed.
    if (invalidationSuppressed_ == 0) {
        // Signal views to refresh: grouped assets, timelines, etc. all need to
        // repaint as captures transition from empty to revalidated state.
        // Individual cuts will be invalidated on first access (lazy model),
        // but views need to know to trigger repaints as data becomes available.
        emit arrangementChanged();
    }
}

// --- Proposal 60 M4: path latency, published per root ------------------------

std::uint32_t SProject::publishLatency()
{
    latencyPublishPending_ = false;
    std::uint32_t masterPath = 0;
    // check_root_resolution: master -- enumerates EVERY root -- the master here, then arrangements() below
    SObject *master = masterRoot();
    if( master )
        masterPath = twComponent::publishPathLatency( master->getRootComponent() );
    for( SObject *arr : arrangements() ) {
        if( arr && arr != master )
            twComponent::publishPathLatency( arr->getRootComponent() );
    }
    // Proposal 60 M7 (D8): the captures that read a root ahead compare their
    // read-ahead with what was just published (SCut::onLatencyPublished).
    emit latencyPublished();
    // Proposal 60 M8: a running transport follows at once (D12).
    if( SAppContext::hasInstance() ) SAppContext::get().pathLatencyPublished();
    return masterPath;
}

void SProject::requestLatencyPublish()
{
    if( latencyPublishPending_.exchange( true ) ) return;
    QTimer::singleShot( 0, this, [this]() {
        if( latencyPublishPending_ ) publishLatency();
    } );
}
