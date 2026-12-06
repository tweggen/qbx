#include "app/model/sunusedfiles.h"

#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QVector>

#include "app/model/sexternfile.h"
#include "app/model/sproject.h"
#include "app/model/sunusedclips.h"
#include "app/model/svaultref.h"

namespace {

QVector<sunusedfiles::ReferenceProvider> &providers()
{
    static QVector<sunusedfiles::ReferenceProvider> p;
    return p;
}

// Is `rel` (a path below the media folder, '/'-separated) hidden, or inside a
// hidden folder?
bool hiddenBelow( const QString &rel )
{
    for( const QString &seg : rel.split( QLatin1Char( '/' ), Qt::SkipEmptyParts ) )
        if( seg.startsWith( QLatin1Char( '.' ) ) ) return true;
    return false;
}

}  // namespace

namespace sunusedfiles {

QString mediaDirOf( const SProject *project )
{
    if( !project || project->projectFilePath().isEmpty() ) return QString();
    const QString dir = project->projectDir();
    if( dir.isEmpty() ) return QString();
    return QDir::cleanPath( QDir( dir ).filePath( QStringLiteral( "media" ) ) );
}

void registerReferenceProvider( ReferenceProvider provider )
{
    if( provider && !providers().contains( provider ) ) providers().append( provider );
}

QString keyOf( const QString &path )
{
    const QFileInfo fi( path );
    const QString canon = fi.canonicalFilePath();
    return canon.isEmpty() ? QDir::cleanPath( fi.absoluteFilePath() ) : canon;
}

QSet<QString> referencedFiles( SProject *project )
{
    QSet<QString> out;
    if( !project ) return out;

    // WHAT A ROOT PLACES -- the recording scan's own walk, so the two scans
    // cannot disagree about what "placed" means -- and what an asset holds.
    QSet<const SObject *> placed;
    srecfiles::collectPlacedContent( project, placed );
    srecfiles::collectAssetContent( project, placed );

    const QHash<QString, SExternFile *> &xf = project->externFiles();
    for( auto it = xf.cbegin(); it != xf.cend(); ++it ) {
        SExternFile *f = it.value();
        if( !f || !placed.contains( f ) ) continue;
        const QString path = f->getFileName();
        if( path.isEmpty() || SVaultRef::isVaultSrc( path ) ) continue;
        out.insert( keyOf( path ) );
    }

    // A LOADED ORPHAN is saved with the project (QBX-314), so its file is
    // still named by the project file. Purge unused clips offers the clip.
    for( const sunusedclips::Entry &e : sunusedclips::list( project ) )
        if( !e.contentFile.isEmpty() && !SVaultRef::isVaultSrc( e.contentFile ) )
            out.insert( keyOf( e.contentFile ) );

    // The slices' own references (a sampler layer's file).
    for( const QString &path : providedFiles( project, placed ) ) out.insert( keyOf( path ) );
    return out;
}

QStringList providedFiles( SProject *project, const QSet<const SObject *> &placed )
{
    QStringList out;
    if( !project ) return out;
    for( ReferenceProvider p : providers() )
        for( const QString &path : p( *project, placed ) )
            if( !path.isEmpty() ) out << path;
    return out;
}

QList<MediaFile> mediaFiles( SProject *project )
{
    QList<MediaFile> out;
    const QString dir = mediaDirOf( project );
    if( dir.isEmpty() || !QFileInfo( dir ).isDir() ) return out;

    // THE DISK FIRST: what is there is the list; the references only mark
    // entries used. Nothing here asks whether an object is alive.
    QStringList files;
    QDirIterator it( dir, QDir::Files | QDir::NoDotAndDotDot, QDirIterator::Subdirectories );
    while( it.hasNext() ) {
        const QString abs = QDir::cleanPath( it.next() );
        if( hiddenBelow( QDir( dir ).relativeFilePath( abs ) ) ) continue;
        files << abs;
    }
    if( files.isEmpty() ) return out;
    files.sort();

    const QSet<QString> used = referencedFiles( project );
    out.reserve( files.size() );
    for( const QString &abs : files ) {
        MediaFile f;
        f.path = abs;
        f.key  = keyOf( abs );
        f.used = used.contains( f.key );
        out.append( f );
    }
    return out;
}

QList<srecfiles::Orphan> scanMedia( SProject *project )
{
    QList<srecfiles::Orphan> out;
    for( const MediaFile &f : mediaFiles( project ) )
        if( !f.used )
            out.append( { f.path, QStringLiteral( "nothing in the project uses it" ) } );
    return out;
}

Groups scan( SProject *project )
{
    Groups g;
    g.media = scanMedia( project );
    QSet<QString> inMedia;
    for( const srecfiles::Orphan &o : g.media ) inMedia.insert( keyOf( o.path ) );
    for( const srecfiles::Orphan &o : srecfiles::scanUnused( project ) ) {
        if( !o.path.isEmpty() && inMedia.contains( keyOf( o.path ) ) ) continue;
        g.recordings.append( o );
    }
    return g;
}

QString shownName( const SProject *project, const QString &path )
{
    if( path.isEmpty() ) return QString();
    const QString media = mediaDirOf( project );
    const QString clean = QDir::cleanPath( path );
    if( !media.isEmpty() && clean.startsWith( media + QLatin1Char( '/' ) ) )
        return QDir( project->projectDir() ).relativeFilePath( clean );
    return QFileInfo( path ).fileName();
}

QString describe( SProject *project )
{
    const Groups g = scan( project );
    QStringList parts;
    parts << QStringLiteral( "recordings=%1" ).arg( g.recordings.size() )
          << QStringLiteral( "media=%1" ).arg( g.media.size() );
    for( int i = 0; i < g.recordings.size(); ++i )
        parts << QStringLiteral( "r%1=%2 — %3" )
                     .arg( i )
                     .arg( shownName( project, g.recordings[i].path ), g.recordings[i].why );
    for( int i = 0; i < g.media.size(); ++i )
        parts << QStringLiteral( "m%1=%2 — %3" )
                     .arg( i )
                     .arg( shownName( project, g.media[i].path ), g.media[i].why );
    return parts.join( QLatin1Char( '|' ) );
}

} // namespace sunusedfiles
