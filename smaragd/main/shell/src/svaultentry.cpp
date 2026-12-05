#include "app/shell/svaultentry.h"

#include "app/actions/sactionregistry.h"
#include "app/media/smediaarchive.h"
#include "app/media/smediadrop.h"
#include "app/model/sproject.h"
#include "app/model/svaultref.h"
#include "app/objects/sampler/ssamplerprogram.h"
#include "app/objects/sampler/ssamplerslots.h"
#include "app/shell/sselfcontained.h"
#include "app/shell/svaultindex.h"
#include "tw/core/twlog.h"

#include <QDebug>
#include <QDir>
#include <QDirIterator>
#include <QDomDocument>
#include <QDomElement>
#include <QFileInfo>
#include <QSet>

using namespace sselfcontained;

namespace {

QString absolute( const QString &path )
{
    return QDir::cleanPath( QFileInfo( path ).absoluteFilePath() );
}

bool inside( const QString &abs, const QString &dir )
{
    return abs == dir || abs.startsWith( dir + QLatin1Char( '/' ) );
}

QString &lastAddPath()
{
    static QString s;
    return s;
}
bool &lastAddPresent()
{
    static bool b = false;
    return b;
}

}  // namespace

// ================================================================ add-to-vault ===

QString SAddToVaultAction::lastVaultPath()
{
    return lastAddPath();
}

bool SAddToVaultAction::lastWasPresent()
{
    return lastAddPresent();
}

SApplyResult SAddToVaultAction::apply( SProject *project )
{
    lastAddPath().clear();
    lastAddPresent() = false;
    auto refuse = [&]( const QString &why ) -> SApplyResult {
        qWarning().noquote() << "add-to-vault: REFUSED:" << why;
        return { false, nullptr };
    };
    if( !SVaultIndex::instance().isActive() ) return refuse( QStringLiteral( "no vault is open" ) );

    // WHICH FILES: the one named, or the ones the layers play (each once).
    QStringList files;
    if( !layers_.isEmpty() ) {
        QString why;
        SSamplerProgram *prog =
            ssampler::programAt( project, pathRoot(), trackPath_, slotIndex_, false, &why );
        if( !prog ) return refuse( why );
        const QVector<SSamplerProgram::FileSource> sources = prog->fileSources();
        for( int layer : layers_ ) {
            bool seen = false;
            for( const SSamplerProgram::FileSource &f : sources ) {
                if( f.layer != (std::uint32_t)layer ) continue;
                seen = true;
                if( f.vault )
                    return refuse( QStringLiteral( "layer %1 plays a vault item already (%2)" )
                                       .arg( layer ).arg( f.ref.label() ) );
                if( f.path.isEmpty() )
                    return refuse( QStringLiteral( "layer %1's file is not here: %2" )
                                       .arg( layer ).arg( f.why ) );
                if( !files.contains( f.path ) ) files << f.path;
            }
            if( !seen )
                return refuse( QStringLiteral( "layer %1 plays no file (no such layer, an empty "
                                               "src, or a live asset link)" ).arg( layer ) );
        }
    } else {
        if( path_.isEmpty() ) return refuse( QStringLiteral( "no path= and no layer=" ) );
        files << absolute( path_ );
    }
    for( const QString &file : files )
        if( !QFileInfo( file ).isFile() )
            return refuse( QStringLiteral( "%1 is not a file here" ).arg( file ) );

    Report rep;
    SApplyResult res{ true, nullptr };
    const QSet<QString> fileSet( files.begin(), files.end() );
    if( reference_ && project ) {
        // The items, and every reference to the files, in one pass.
        Plan plan;
        planIntoVault( project, fileSet, into_, true, &plan, &rep );
        if( !rep.failed.isEmpty() && plan.c.isEmpty() && plan.srcs.isEmpty() )
            return refuse( rep.failed.join( QStringLiteral( "; " ) ) );
        res = finish( project, &plan, &rep, name() );
        if( !res.applied ) return res;
    }
    // Every file is a vault item now -- the pass above made those the
    // project uses; a file nothing uses (a media-browser sample, or no
    // reference wanted) is added here. This also finds where each one is.
    QString rel;
    bool present = false;
    const bool counted = rep.added + rep.present > 0;
    for( const QString &file : files ) {
        QString why;
        bool p = false;
        const QString r = addFileToVault( file, into_, !counted, &p, &why );
        if( r.isEmpty() ) return refuse( QStringLiteral( "%1: %2" ).arg( file, why ) );
        if( !counted ) ++( p ? rep.present : rep.added );
        if( rel.isEmpty() ) {
            rel     = r;
            present = p;
        }
    }
    if( counted ) present = rep.added == 0;
    lastAddPath()    = rel;
    lastAddPresent() = present;
    qInfo().noquote() << QStringLiteral( "add-to-vault: %1 (%2) %3" )
                             .arg( rel, present ? QStringLiteral( "present" ) : QStringLiteral( "added" ),
                                   rep.line() );
    for( const QString &f : rep.failed ) qWarning().noquote() << "add-to-vault: not moved:" << f;
    return res;
}

void SAddToVaultAction::writeXml( QDomElement &elem ) const
{
    if( !layers_.isEmpty() ) {
        QStringList ids;
        for( int l : layers_ ) ids << QString::number( l );
        elem.setAttribute( "trackPath", trackPath_ );
        elem.setAttribute( "slotIndex", slotIndex_ );
        elem.setAttribute( "layer", ids.join( QLatin1Char( ',' ) ) );
    } else {
        elem.setAttribute( "path", path_ );
    }
    elem.setAttribute( "into", into_ );
    elem.setAttribute( "reference", reference_ ? "1" : "0" );
}

bool SAddToVaultAction::readXml( const QDomElement &elem, int )
{
    path_      = elem.attribute( "path" );
    trackPath_ = elem.attribute( "trackPath", QStringLiteral( "0" ) );
    slotIndex_ = elem.attribute( "slotIndex", QStringLiteral( "0" ) ).toInt();
    layers_.clear();
    for( const QString &l : elem.attribute( "layer" ).split( QLatin1Char( ',' ), Qt::SkipEmptyParts ) ) {
        bool ok = false;
        const int id = l.trimmed().toInt( &ok );
        if( !ok || id <= 0 ) return false;
        layers_ << id;
    }
    into_      = elem.attribute( "into", QStringLiteral( "Inbox" ) );
    reference_ = elem.attribute( "reference", QStringLiteral( "0" ) ).toInt() != 0;
    return !path_.isEmpty() || !layers_.isEmpty();
}

// =========================================================== import-into-vault ===

namespace {

SImportIntoVaultAction::Result &lastImport()
{
    static SImportIntoVaultAction::Result r;
    return r;
}

// Copies the files of `src` below `dest` (a new folder), keeping the tree.
// Hidden entries (a name starting with '.') and symbolic links are skipped.
void copyFolder( const QString &src, const QString &dest, SImportIntoVaultAction::Result *r )
{
    QDirIterator it( src, QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden
                              | QDir::System,
                     QDirIterator::Subdirectories );
    QStringList files;
    while( it.hasNext() ) {
        const QString p = it.next();
        const QFileInfo fi( p );
        const QString rel = QDir( src ).relativeFilePath( p );
        bool hidden = false;
        for( const QString &c : rel.split( QLatin1Char( '/' ) ) )
            if( c.startsWith( QLatin1Char( '.' ) ) ) hidden = true;
        if( fi.isSymLink() ) {
            r->skipped << QStringLiteral( "%1: a symbolic link" ).arg( rel );
            continue;
        }
        if( fi.isDir() ) continue;
        if( hidden ) {
            r->skipped << QStringLiteral( "%1: a hidden file" ).arg( rel );
            continue;
        }
        files << rel;
    }
    files.sort();   // a stable order: "(2)" names never depend on the walk
    for( const QString &rel : files ) {
        // Hidden folders and links were skipped above; a file below a linked
        // folder is reached only through the link, which QDirIterator does
        // not follow without FollowSymlinks.
        const QString to = QDir( dest ).filePath( QFileInfo( rel ).path() );
        QString why;
        const QString placed = smediadrop::materialiseIntoDir(
            QDir( src ).filePath( rel ), QFileInfo( rel ).fileName(), QDir::cleanPath( to ), {},
            &why );
        if( placed.isEmpty() ) r->refused << QStringLiteral( "%1: %2" ).arg( rel, why );
        else ++r->files;
    }
}

}  // namespace

QString SImportIntoVaultAction::Result::line() const
{
    return QStringLiteral( "files=%1 refused=%2 skipped=%3 reused=%4 into=%5" )
        .arg( files ).arg( refused.size() ).arg( skipped.size() ).arg( reused ).arg( into );
}

const SImportIntoVaultAction::Result &SImportIntoVaultAction::lastResult()
{
    return lastImport();
}

SApplyResult SImportIntoVaultAction::apply( SProject * )
{
    Result &r = lastImport();
    r = Result();
    auto refuse = [&]( const QString &why ) -> SApplyResult {
        r.error = why;
        qWarning().noquote() << "import-into-vault: REFUSED:" << why;
        return { false, nullptr };
    };
    SVaultIndex &idx = SVaultIndex::instance();
    if( !idx.isActive() ) return refuse( QStringLiteral( "no vault is open" ) );
    if( path_.isEmpty() ) return refuse( QStringLiteral( "no path=" ) );
    const QString src  = absolute( path_ );
    const QString root = QDir::cleanPath( idx.root() );
    const QFileInfo sfi( src );
    const bool zip = sfi.isFile() && smediaarchive::isZipPath( src );
    if( !zip && !sfi.isDir() )
        return refuse( QStringLiteral( "%1 is neither a zip archive nor a folder" ).arg( src ) );
    if( !zip && ( inside( src, root ) || inside( root, src ) ) )
        return refuse( QStringLiteral( "%1 is inside the vault or holds it" ).arg( src ) );

    // ALWAYS A NEW FOLDER, named after what is imported (§3.9).
    QString base = into_.isEmpty() ? ( zip ? sfi.completeBaseName() : sfi.fileName() ) : into_;
    base = smediadrop::sanitiseFileName( base );
    if( base.startsWith( QLatin1Char( '.' ) ) ) base.prepend( QLatin1Char( '_' ) );
    QString folder;
    for( int n = 1; n < 1000; ++n ) {
        const QString name = n == 1 ? base : QStringLiteral( "%1 (%2)" ).arg( base ).arg( n );
        if( !QFileInfo::exists( QDir( root ).filePath( name ) ) ) {
            folder = name;
            break;
        }
    }
    if( folder.isEmpty() ) return refuse( QStringLiteral( "no free folder name for %1" ).arg( base ) );
    const QString dest = QDir( root ).filePath( folder );
    r.into = folder;

    if( zip ) {
        const smediaarchive::Result x = smediaarchive::extractZip( src, dest );
        if( !x.opened ) return refuse( x.error );
        r.files   = x.written.size();
        r.reused  = x.reused;
        r.refused = x.refused;
        r.skipped = x.skipped;
    } else {
        if( !QDir().mkpath( dest ) ) return refuse( QStringLiteral( "cannot create %1" ).arg( dest ) );
        copyFolder( src, dest, &r );
    }
    // HASHED AND INDEXED before the verb returns (§3.9): a rescan, and the
    // index's worker drained.
    idx.rescan();
    idx.waitIdle( 600000 );
    r.ok = true;
    qInfo().noquote() << QStringLiteral( "import-into-vault: %1" ).arg( r.line() );
    for( const QString &x : r.refused ) qWarning().noquote() << "import-into-vault: refused" << x;
    for( const QString &x : r.skipped ) qInfo().noquote() << "import-into-vault: skipped" << x;
    return { true, nullptr };
}

void SImportIntoVaultAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "path", path_ );
    if( !into_.isEmpty() ) elem.setAttribute( "into", into_ );
}

bool SImportIntoVaultAction::readXml( const QDomElement &elem, int )
{
    path_ = elem.attribute( "path" );
    into_ = elem.attribute( "into" );
    return !path_.isEmpty();
}

// ======================================================= convert-outside-media ===

SApplyResult SConvertOutsideMediaAction::apply( SProject *project )
{
    auto refuse = [&]( const QString &why ) -> SApplyResult {
        qWarning().noquote() << "convert-outside-media: REFUSED:" << why;
        return { false, nullptr };
    };
    if( !project ) return { false, nullptr };
    if( project->projectFilePath().isEmpty() )
        return refuse( QStringLiteral( "the project has never been saved, so nothing is outside it" ) );
    if( files_.isEmpty() ) return refuse( QStringLiteral( "no <file> to convert" ) );

    // Only what outsideFiles() lists may be converted: an OLD outside path,
    // used, and here.
    QSet<QString> outside;
    for( const OutsideFile &o : outsideFiles( project ) )
        if( !o.missing ) outside.insert( o.path );
    QSet<QString> toVault, toProject;
    QStringList ignored;
    for( const Choice &c : files_ ) {
        const QString abs = absolute( c.first );
        if( !outside.contains( abs ) ) {
            ignored << abs;
            continue;
        }
        ( c.second ? toVault : toProject ).insert( abs );
    }
    if( !toVault.isEmpty() && !SVaultIndex::instance().isActive() )
        return refuse( QStringLiteral( "no vault is open for the files to go into" ) );

    Report rep;
    Plan plan;
    // The project half first: its copies are new extern-file keys the vault
    // half must not collide with.
    if( !toProject.isEmpty() )
        planIntoProject( project, [&]( const QString &p ) { return toProject.contains( p ); },
                         &plan, &rep );
    if( !toVault.isEmpty() ) planIntoVault( project, toVault, into_, true, &plan, &rep );
    const SApplyResult res = finish( project, &plan, &rep, name() );
    if( !res.applied ) return res;
    qInfo().noquote() << QStringLiteral( "convert-outside-media: vault=%1 project=%2 %3" )
                             .arg( toVault.size() ).arg( toProject.size() ).arg( rep.line() );
    for( const QString &i : ignored )
        qWarning().noquote() << "convert-outside-media: not an outside file of this project "
                                "(or missing here), left alone:" << i;
    for( const QString &m : rep.missing ) qWarning().noquote() << "convert-outside-media: missing:" << m;
    for( const QString &f : rep.failed ) qWarning().noquote() << "convert-outside-media: not moved:" << f;
    return res;
}

void SConvertOutsideMediaAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "into", into_ );
    QDomDocument doc = elem.ownerDocument();
    for( const Choice &c : files_ ) {
        QDomElement f = doc.createElement( QStringLiteral( "file" ) );
        f.setAttribute( "path", c.first );
        f.setAttribute( "to", c.second ? "vault" : "project" );
        elem.appendChild( f );
    }
}

bool SConvertOutsideMediaAction::readXml( const QDomElement &elem, int )
{
    into_ = elem.attribute( "into", QStringLiteral( "Inbox" ) );
    files_.clear();
    for( QDomElement f = elem.firstChildElement( QStringLiteral( "file" ) ); !f.isNull();
         f = f.nextSiblingElement( QStringLiteral( "file" ) ) ) {
        const QString to = f.attribute( "to" );
        if( f.attribute( "path" ).isEmpty()
            || ( to != QLatin1String( "vault" ) && to != QLatin1String( "project" ) ) )
            return false;
        files_.append( Choice( f.attribute( "path" ), to == QLatin1String( "vault" ) ) );
    }
    return !files_.isEmpty();
}

static const bool s_reg_vaultentry = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "add-to-vault" ), [] { return new SAddToVaultAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "import-into-vault" ), [] { return new SImportIntoVaultAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "convert-outside-media" ), [] { return new SConvertOutsideMediaAction; } ),
    true );
