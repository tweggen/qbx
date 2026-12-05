#include "app/shell/smissingsamples.h"

#include "app/model/sexternfile.h"
#include "app/model/sproject.h"
#include "app/model/svaultref.h"
#include "app/objects/sampler/ssamplerprogram.h"
#include "app/shell/svaultindex.h"
#include "tw/core/twlog.h"

#include <QDir>
#include <QFileInfo>
#include <QHash>

#include <algorithm>

namespace smissingsamples {

QString Row::label() const
{
    const QString n = name.isEmpty() ? QStringLiteral( "(no name recorded)" ) : name;
    const QString where = location.isEmpty() ? QStringLiteral( "(no path recorded)" ) : location;
    return QStringLiteral( "\"%1\" -- %2 (%3)" ).arg( n, where, kind );
}

QString Row::detail() const
{
    QString d = label();
    if( !hash.isEmpty() ) d += QStringLiteral( "\n    vault item %1" ).arg( hash );
    if( !why.isEmpty() ) d += QStringLiteral( "\n    %1" ).arg( why );
    return d;
}

QList<Row> rows( SProject *project )
{
    QList<Row> out;
    if( !project ) return out;
    // Every vault item that did not resolve, a clip's or a layer's, once.
    for( const SProject::MissingVaultRef &m : project->missingVaultRefs() ) {
        Row r;
        r.kind     = m.where;
        r.name     = m.ref.name.isEmpty() && !m.ref.hint.isEmpty()
                         ? QFileInfo( m.ref.hint ).fileName()
                         : m.ref.name;
        r.location = m.ref.hint;
        r.hash     = m.ref.hash;
        r.why      = m.why;
        out << r;
    }
    // Every file referenced by its path that is not there. A vault item's
    // clip line in missingFiles() (`vault:<hash> -- why`) is the row above.
    for( const SProject::MissingFile &m : project->missingFiles() ) {
        if( SVaultRef::isVaultSrc( m.resolved ) ) continue;
        Row r;
        r.kind     = m.where;
        r.name     = QFileInfo( m.stored ).fileName();
        r.location = m.resolved;
        if( m.stored != m.resolved )
            r.why = QStringLiteral( "the project says %1" ).arg( m.stored );
        out << r;
    }
    return out;
}

QString FindResult::describe() const
{
    return QStringLiteral( "wanted=%1|hashed=%2|found=%3|added=%4|list=%5|relinked=%6" )
        .arg( wanted ).arg( hashed ).arg( found )
        .arg( added.join( QLatin1Char( ';' ) ), list.join( QLatin1Char( ';' ) ) )
        .arg( relinked );
}

FindResult findAndRelink( SProject *project, const QStringList &folders,
                          const QString &intoVault, const QString &listBase )
{
    FindResult res;
    if( !project ) {
        res.ok = false;
        return res;
    }
    QHash<QString, qint64>    wanted;
    QHash<QString, SVaultRef> refs;
    for( const SProject::MissingVaultRef &m : project->missingVaultRefs() ) {
        if( !m.ref.isValid() ) continue;
        wanted.insert( m.ref.hash, m.ref.size );
        refs.insert( m.ref.hash, m.ref );
    }
    res.wanted = wanted.size();

    // BY HASH (plan 59 inv. 1): a file of a wanted size is read and hashed;
    // its name is never looked at.
    const QHash<QString, QString> found =
        wanted.isEmpty() || folders.isEmpty()
            ? QHash<QString, QString>()
            : SVaultIndex::searchFolders( folders, wanted, &res.hashed );
    res.found = found.size();

    QStringList hashes = found.keys();
    std::sort( hashes.begin(), hashes.end() );
    const QDir base( listBase.isEmpty() ? QDir::currentPath() : listBase );
    for( const QString &h : hashes ) {
        const QString path = found.value( h );
        res.list << h + QLatin1Char( '>' ) + base.relativeFilePath( path );
        if( !intoVault.isEmpty() ) {
            QString rel;
            const QString why = SVaultIndex::instance().copyIntoVault( path, intoVault, &rel );
            if( why.isEmpty() ) {
                res.added << rel;
            } else {
                TW_LOGW( "vault", "find-missing: %s cannot be added to the vault: %s",
                         path.toUtf8().constData(), why.toUtf8().constData() );
                res.failures << QStringLiteral( "%1: %2" ).arg( path, why );
                res.ok = false;
            }
        }

        // WHAT IS LINKED: the vault's copy when the vault has the item now
        // (the find may just have added it; the hint is then where it is in
        // the vault, as a load would set it), else the file where it was
        // found.
        const SVaultRef ref = refs.value( h );
        const svaultref::Resolution r = svaultref::resolve( ref );
        const QString local = r.path.isEmpty() ? path : r.path;
        SVaultRef now = ref;
        if( !r.path.isEmpty() && !r.found.hint.isEmpty() ) now.hint = r.found.hint;

        bool relinked = false;
        const QString key = SVaultRef::srcOf( h );
        if( SExternFile *xf = project->externFiles().value( key ) ) {
            if( xf->isMissing() ) {
                const QString why = project->relinkMissingExternFile( key, local, &now );
                if( why.isEmpty() ) {
                    relinked = true;
                } else {
                    TW_LOGW( "vault", "find-missing: %s cannot be re-linked: %s",
                             ref.label().toUtf8().constData(), why.toUtf8().constData() );
                    res.failures << QStringLiteral( "%1: %2" ).arg( ref.label(), why );
                    res.ok = false;
                }
            }
        }
        if( SSamplerProgram::relinkVaultItemEverywhere( h, local ) > 0 ) relinked = true;
        if( relinked ) {
            ++res.relinked;
            project->forgetMissingVaultRef( h );
            TW_LOGI( "vault", "find-missing: %s re-linked live to %s",
                     ref.label().toUtf8().constData(), local.toUtf8().constData() );
        }
    }
    TW_LOGI( "vault", "find-missing: %s", res.describe().toUtf8().constData() );
    return res;
}

}  // namespace smissingsamples
