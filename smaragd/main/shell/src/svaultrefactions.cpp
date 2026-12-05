#include "app/shell/svaultrefactions.h"

#include "app/actions/sactionregistry.h"
#include "app/media/smediadrop.h"
#include "app/model/sobjectpath.h"
#include "app/model/sproject.h"
#include "app/model/svaultref.h"
#include "app/objects/cut/saddsampleaction.h"
#include "app/shell/sapplication.h"
#include "app/shell/svaultindex.h"
#include "tw/core/twfraction.h"
#include "tw/core/twlog.h"

#include <QDir>
#include <QDomDocument>
#include <QDomElement>
#include <QFileInfo>
#include <QHash>

#include <algorithm>
#include <memory>

// --- place-vault-item --------------------------------------------------------

SApplyResult SPlaceVaultItemAction::apply( SProject *project )
{
    if( !project ) return { false, nullptr };
    SVaultRef want;
    want.hash = hash_;
    if( !path_.isEmpty() ) {
        // The item as a browser shows it: by its path in the vault. The index
        // gives its identity (hashing it now if it has not yet); what is
        // written is the HASH.
        SVaultIndex &idx = SVaultIndex::instance();
        if( !idx.isActive() || !idx.contains( path_ ) ) {
            TW_LOGW( "vault", "place-vault-item: '%s' is not a vault item",
                     path_.toUtf8().constData() );
            return { false, nullptr };
        }
        want.hash = idx.ensureHashed( path_ );
    }
    if( !want.isValid() ) {
        TW_LOGW( "vault", "place-vault-item: '%s' is not a sha256 identity",
                 want.hash.toUtf8().constData() );
        return { false, nullptr };
    }
    // A NEW reference is only ever made to an item this machine has (§3.3):
    // resolved by hash through the index, to a LOCAL path.
    const svaultref::Resolution r = svaultref::resolve( want );
    if( r.path.isEmpty() ) {
        TW_LOGW( "vault", "place-vault-item: %s cannot be placed: %s",
                 want.hash.toUtf8().constData(), r.why.toUtf8().constData() );
        return { false, nullptr };
    }

    if( copy_ ) {
        // A PROJECT COPY (§8.3): the bytes go into the project, and what is
        // placed is a plain clip over that copy -- no reference, and no path
        // into the vault (D6).
        if( layer_ > 0 ) {
            TW_LOGW( "vault", "place-vault-item: copy= places a clip, not a "
                     "sampler layer" );
            return { false, nullptr };
        }
        if( project->projectFilePath().isEmpty() ) {
            TW_LOGW( "vault", "place-vault-item: %s cannot be copied into the "
                     "project: it has never been saved, so it has no folder",
                     r.found.label().toUtf8().constData() );
            return { false, nullptr };
        }
        const QString copy = smediadrop::materialiseIntoProject(
            r.path, QFileInfo( r.path ).fileName(), project );
        if( QDir::cleanPath( copy ) == QDir::cleanPath( r.path ) ) {
            // materialiseIntoProject() falls back to its SOURCE on a failure.
            TW_LOGW( "vault", "place-vault-item: %s could not be copied into "
                     "the project", r.found.label().toUtf8().constData() );
            return { false, nullptr };
        }
        SAddSampleAction add( trackPath_, copy, timePos_ );
        add.setPathRoot( pathRoot_ );
        const SApplyResult res = applyPropagatingRoot( &add, project );
        if( res.applied )
            TW_LOGI( "vault", "place-vault-item: %s copied into the project as %s",
                     r.found.label().toUtf8().constData(), copy.toUtf8().constData() );
        return res;
    }

    if( layer_ > 0 ) {
        // A SAMPLER LAYER: its src becomes `vault:<hash>` through set-layer,
        // whose inverse puts the previous src back; the program resolves the
        // hash when the layer's job starts.
        QDomDocument doc;
        QDomElement e = doc.createElement( QStringLiteral( "set-layer" ) );
        e.setAttribute( "trackPath", strackpath::qualifiedToString( pathRoot_, trackPath_ ) );
        e.setAttribute( "slotIndex", slotIndex_ );
        e.setAttribute( "layer", layer_ );
        e.setAttribute( "src", SVaultRef::srcOf( want.hash ) );
        std::unique_ptr<SAction> set( SActionRegistry::instance().create( e.tagName() ) );
        if( !set || !set->readXml( e, 1 ) ) return { false, nullptr };
        const SApplyResult res = applyPropagatingRoot( set.get(), project );
        if( res.applied )
            TW_LOGI( "vault", "place-vault-item: %s placed on layer %d",
                     r.found.label().toUtf8().constData(), layer_ );
        return res;
    }

    SAddSampleAction add( trackPath_, r.path, timePos_ );
    add.setPathRoot( pathRoot_ );
    add.setVaultRef( r.found );
    const SApplyResult res = applyPropagatingRoot( &add, project );
    if( res.applied )
        TW_LOGI( "vault", "place-vault-item: %s placed from %s",
                 r.found.label().toUtf8().constData(), r.path.toUtf8().constData() );
    return res;
}

void SPlaceVaultItemAction::writeXml( QDomElement &elem ) const
{
    if( !hash_.isEmpty() ) elem.setAttribute( "hash", hash_ );
    if( !path_.isEmpty() ) elem.setAttribute( "path", path_ );
    elem.setAttribute( "trackPath", strackpath::qualifiedToString( pathRoot_, trackPath_ ) );
    if( layer_ > 0 ) {
        elem.setAttribute( "slotIndex", slotIndex_ );
        elem.setAttribute( "layer", layer_ );
    } else {
        elem.setAttribute( "timePos", QString::fromStdString( Fraction( timePos_, 1 ).toString() ) );
    }
    if( copy_ ) elem.setAttribute( "copy", "1" );
}

bool SPlaceVaultItemAction::readXml( const QDomElement &elem, int )
{
    hash_      = elem.attribute( "hash" );
    path_      = elem.attribute( "path" );
    trackPath_ = strackpath::parseInto( pathRoot_, elem.attribute( "trackPath", "0" ) );
    const Fraction f = parseFractionOrDouble( elem.attribute( "timePos", "0" ).toStdString() );
    timePos_   = f.denominator == 1 ? f.numerator : (offset_t)f.toDouble();
    slotIndex_ = elem.attribute( "slotIndex", "0" ).toInt();
    layer_     = elem.attribute( "layer", "0" ).toInt();
    copy_      = elem.attribute( "copy", "0" ).toInt() != 0;
    return !hash_.isEmpty() || !path_.isEmpty();
}

// --- find-missing ------------------------------------------------------------

namespace {

QString &lastFind()
{
    static QString s;
    return s;
}

}  // namespace

QString SFindMissingAction::lastResult()
{
    return lastFind();
}

SApplyResult SFindMissingAction::apply( SProject *project )
{
    if( !project ) return { false, nullptr };
    QHash<QString, qint64> wanted;
    for( const SProject::MissingVaultRef &m : project->missingVaultRefs() )
        if( m.ref.isValid() ) wanted.insert( m.ref.hash, m.ref.size );

    const QString base = SApplication::app().testOutputDir().isEmpty()
                             ? QDir::currentPath()
                             : SApplication::app().testOutputDir();
    QStringList folders;
    for( const QString &f : folders_.split( QLatin1Char( ';' ), Qt::SkipEmptyParts ) ) {
        const QString t = f.trimmed();
        folders << QDir::cleanPath( QFileInfo( t ).isAbsolute() ? t : QDir( base ).filePath( t ) );
    }
    if( folders.isEmpty() ) {
        TW_LOGW( "vault", "find-missing: no folder to search" );
        return { false, nullptr };
    }

    int hashed = 0;
    const QHash<QString, QString> found =
        wanted.isEmpty() ? QHash<QString, QString>()
                         : SVaultIndex::searchFolders( folders, wanted, &hashed );

    QStringList list, added;
    QStringList hashes = found.keys();
    std::sort( hashes.begin(), hashes.end() );
    bool ok = true;
    for( const QString &h : hashes ) {
        list << h + QLatin1Char( '>' ) + QDir( base ).relativeFilePath( found.value( h ) );
        if( into_.isEmpty() ) continue;
        QString rel;
        const QString why = SVaultIndex::instance().copyIntoVault( found.value( h ), into_, &rel );
        if( !why.isEmpty() ) {
            TW_LOGW( "vault", "find-missing: %s cannot be added to the vault: %s",
                     found.value( h ).toUtf8().constData(), why.toUtf8().constData() );
            ok = false;
            continue;
        }
        added << rel;
    }
    lastFind() = QStringLiteral( "wanted=%1|hashed=%2|found=%3|added=%4|list=%5" )
                     .arg( wanted.size() ).arg( hashed ).arg( found.size() )
                     .arg( added.join( QLatin1Char( ';' ) ), list.join( QLatin1Char( ';' ) ) );
    TW_LOGI( "vault", "find-missing: %s", lastFind().toUtf8().constData() );
    return { ok, nullptr };
}

void SFindMissingAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "folders", folders_ );
    if( !into_.isEmpty() ) elem.setAttribute( "into", into_ );
}

bool SFindMissingAction::readXml( const QDomElement &elem, int )
{
    folders_ = elem.attribute( "folders" );
    into_    = elem.attribute( "into" );
    return !folders_.isEmpty();
}

static const bool s_reg_vaultref = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "place-vault-item" ), [] { return new SPlaceVaultItemAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "find-missing" ), [] { return new SFindMissingAction; } ),
    true );
