#include "app/media/smediaarchive.h"

#include "app/media/smediadrop.h"

#include "tw/core/twlog.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStorageInfo>
#include <QTemporaryFile>

#include "miniz.h"

#include <cstring>

namespace smediaarchive {

namespace {

constexpr int kMethodStored    = 0;
constexpr int kMethodDeflate   = 8;
constexpr int kMethodDeflate64 = 9;
constexpr int kMethodAes       = 99;   // WinZip AES: always encrypted

constexpr int kFlagEncrypted       = 0x0001;
constexpr int kFlagStrongEncrypted = 0x0040;

// miniz reads the archive through this, so the file is opened by Qt (a
// Windows path outside the ANSI code page opens; miniz's stdio would not).
size_t readAt( void *opaque, mz_uint64 ofs, void *buf, size_t n )
{
    QFile *f = static_cast<QFile *>( opaque );
    if( !f->seek( (qint64)ofs ) ) return 0;
    const qint64 got = f->read( static_cast<char *>( buf ), (qint64)n );
    return got < 0 ? 0 : (size_t)got;
}

// miniz writes a decompressed entry through this, into the temporary.
size_t writeAt( void *opaque, mz_uint64 /*ofs*/, const void *buf, size_t n )
{
    QFile *f = static_cast<QFile *>( opaque );
    const qint64 put = f->write( static_cast<const char *>( buf ), (qint64)n );
    return put < 0 ? 0 : (size_t)put;
}

// The entry's folders and file name, or why the path is refused / skipped.
struct EntryPath {
    QStringList dirs;      // sanitised, below destDir
    QString     file;      // the entry's own name (sanitised by the copy rules)
    QString     refused;
    QString     skipped;
};

EntryPath splitEntry( const QString &name )
{
    EntryPath p;
    QString n = name;
    n.replace( QLatin1Char( '\\' ), QLatin1Char( '/' ) );
    // A drive letter (C:...) is an absolute path on Windows: zip slip.
    if( n.size() >= 2 && n.at( 1 ) == QLatin1Char( ':' ) && n.at( 0 ).isLetter() ) {
        p.refused = QStringLiteral( "its path is absolute (a drive letter); it would be written "
                                    "outside the destination" );
        return p;
    }
    QStringList parts;
    for( const QString &c : n.split( QLatin1Char( '/' ), Qt::SkipEmptyParts ) ) {
        if( c == QLatin1String( "." ) ) continue;
        if( c == QLatin1String( ".." ) ) {
            p.refused = QStringLiteral( "its path climbs out of the archive's folder (\"..\"); "
                                        "it would be written outside the destination" );
            return p;
        }
        parts << c;
    }
    if( parts.isEmpty() ) {
        p.skipped = QStringLiteral( "an empty name" );
        return p;
    }
    for( const QString &c : parts ) {
        if( c == QLatin1String( "__MACOSX" ) || c.startsWith( QLatin1Char( '.' ) ) ) {
            p.skipped = QStringLiteral( "a hidden or system file" );
            return p;
        }
    }
    p.file = parts.takeLast();
    for( const QString &c : parts ) p.dirs << smediadrop::sanitiseFileName( c );
    return p;
}

}   // namespace

bool isZipPath( const QString &path )
{
    return QFileInfo( path ).suffix().compare( QLatin1String( "zip" ), Qt::CaseInsensitive ) == 0;
}

QString Result::line() const
{
    return QStringLiteral( "files=%1 refused=%2 skipped=%3 reused=%4" )
        .arg( written.size() ).arg( refused.size() ).arg( skipped.size() ).arg( reused );
}

QString refusalFor( int method, int bitFlag, bool minizEncrypted, quint32 externalAttr,
                    bool madeByUnix )
{
    if( method == kMethodAes )
        return QStringLiteral( "it is encrypted (AES); encrypted entries are not supported" );
    if( ( bitFlag & ( kFlagEncrypted | kFlagStrongEncrypted ) ) || minizEncrypted )
        return QStringLiteral( "it is encrypted; encrypted entries are not supported" );
    if( method == kMethodDeflate64 )
        return QStringLiteral( "it is compressed with Deflate64, which is not supported; "
                               "re-create the archive with ordinary Deflate" );
    if( method != kMethodStored && method != kMethodDeflate )
        return QStringLiteral( "its compression method (%1) is not supported; only stored "
                               "and Deflate are" ).arg( method );
    // The Unix mode sits in the high 16 bits of the external attributes.
    if( madeByUnix && ( ( externalAttr >> 16 ) & 0170000u ) == 0120000u )
        return QStringLiteral( "it is a symbolic link" );
    return QString();
}

Result extractZip( const QString &zipPath, const QString &destDir )
{
    Result res;
    QFile in( zipPath );
    if( !in.open( QIODevice::ReadOnly ) ) {
        res.error = QStringLiteral( "cannot open %1" ).arg( zipPath );
        return res;
    }
    mz_zip_archive zip;
    std::memset( &zip, 0, sizeof( zip ) );
    zip.m_pRead       = readAt;
    zip.m_pIO_opaque  = &in;
    if( !mz_zip_reader_init( &zip, (mz_uint64)in.size(), 0 ) ) {
        res.error = QStringLiteral( "%1 is not a readable zip archive (%2)" )
                        .arg( zipPath,
                              QString::fromLatin1( mz_zip_get_error_string(
                                  mz_zip_get_last_error( &zip ) ) ) );
        return res;
    }
    if( !QDir().mkpath( destDir ) ) {
        mz_zip_reader_end( &zip );
        res.error = QStringLiteral( "cannot create %1" ).arg( destDir );
        return res;
    }
    res.opened = true;
    const QString root = QDir::cleanPath( QFileInfo( destDir ).absoluteFilePath() );

    const mz_uint n = mz_zip_reader_get_num_files( &zip );
    for( mz_uint i = 0; i < n; ++i ) {
        mz_zip_archive_file_stat st;
        if( !mz_zip_reader_file_stat( &zip, i, &st ) ) {
            res.refused << QStringLiteral( "entry %1: its directory record cannot be read" ).arg( i );
            continue;
        }
        // UTF-8 when the archive says so (bit 11); otherwise CP437, whose
        // ASCII half is all a portable name needs. Latin-1 keeps the rest
        // readable rather than dropping it.
        const QString name = ( st.m_bit_flag & 0x0800 ) ? QString::fromUtf8( st.m_filename )
                                                        : QString::fromLatin1( st.m_filename );
        if( st.m_is_directory ) {
            res.skipped << QStringLiteral( "%1: a folder entry" ).arg( name );
            continue;
        }
        const EntryPath ep = splitEntry( name );
        if( !ep.skipped.isEmpty() ) {
            res.skipped << QStringLiteral( "%1: %2" ).arg( name, ep.skipped );
            continue;
        }
        QString why = !ep.refused.isEmpty()
                          ? ep.refused
                          : refusalFor( st.m_method, st.m_bit_flag, st.m_is_encrypted,
                                        st.m_external_attr, ( st.m_version_made_by >> 8 ) == 3 );
        if( why.isEmpty() && !st.m_is_supported )
            why = QStringLiteral( "it uses a zip feature that is not supported" );
        if( !why.isEmpty() ) {
            res.refused << QStringLiteral( "%1: %2" ).arg( name, why );
            TW_LOGW( "media", "zip: %s: %s refused: %s", zipPath.toUtf8().constData(),
                     name.toUtf8().constData(), why.toUtf8().constData() );
            continue;
        }

        QString dir = root;
        for( const QString &d : ep.dirs ) dir = QDir( dir ).filePath( d );
        dir = QDir::cleanPath( dir );
        if( dir != root && !dir.startsWith( root + QLatin1Char( '/' ) ) ) {   // belt and braces
            res.refused << QStringLiteral( "%1: it would be written outside the destination" ).arg( name );
            continue;
        }
        if( !QDir().mkpath( dir ) ) {
            res.refused << QStringLiteral( "%1: cannot create %2" ).arg( name, dir );
            continue;
        }
        const QStorageInfo vol( dir );
        if( vol.isValid() && vol.bytesAvailable() >= 0
            && (qint64)st.m_uncomp_size > vol.bytesAvailable() ) {
            res.refused << QStringLiteral( "%1: it needs %2 bytes and the destination has %3 left" )
                               .arg( name ).arg( (qint64)st.m_uncomp_size ).arg( vol.bytesAvailable() );
            continue;
        }

        // Decompressed into a HIDDEN temporary beside its destination (the
        // vault index never sees a name starting with '.'), then placed by
        // the copy rules.
        QTemporaryFile tmp( QDir( dir ).filePath( QStringLiteral( ".qbx-unzip-XXXXXX" ) ) );
        if( !tmp.open() ) {
            res.refused << QStringLiteral( "%1: cannot write a temporary file in %2" ).arg( name, dir );
            continue;
        }
        const bool ok = mz_zip_reader_extract_to_callback( &zip, i, writeAt, &tmp, 0 );
        if( !ok || !tmp.flush() ) {
            const QString err = QString::fromLatin1(
                mz_zip_get_error_string( mz_zip_get_last_error( &zip ) ) );
            res.refused << QStringLiteral( "%1: it cannot be decompressed (%2)" ).arg( name, err );
            TW_LOGW( "media", "zip: %s: %s cannot be decompressed: %s",
                     zipPath.toUtf8().constData(), name.toUtf8().constData(),
                     err.toUtf8().constData() );
            continue;
        }
        tmp.close();
        const QString target = QDir( dir ).filePath( smediadrop::sanitiseFileName( ep.file ) );
        const bool existed = QFileInfo::exists( target );
        QString copyWhy;
        const QString placed = smediadrop::materialiseIntoDir( tmp.fileName(), ep.file, dir, {},
                                                               &copyWhy );
        if( placed.isEmpty() ) {
            res.refused << QStringLiteral( "%1: %2" ).arg( name, copyWhy );
            continue;
        }
        if( existed && QDir::cleanPath( placed ) == QDir::cleanPath( target ) ) ++res.reused;
        res.written << placed;
    }
    mz_zip_reader_end( &zip );
    TW_LOGI( "media", "zip: %s -> %s: %s", zipPath.toUtf8().constData(),
             root.toUtf8().constData(), res.line().toUtf8().constData() );
    return res;
}

}   // namespace smediaarchive
