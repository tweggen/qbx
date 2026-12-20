// Plan 59 V4 (QBX-361): THE ONE DECOMPRESSOR, smediaarchive::extractZip.
//
// Every archive here is GENERATED in the test (app/testkit/stestzip.h): no
// third-party samples, no fixture file. The cases are the claims the header
// and media CONTRACT ("The one decompressor") make:
//   1. an ordinary archive (stored and Deflate entries, nested folders, a
//      UTF-8 name) extracts byte for byte;
//   2. Deflate64, encrypted and AES entries are REFUSED with a reason that
//      names them, and the rest of the archive still extracts;
//   3. zip slip: a ".." path and a drive letter are refused, nothing lands
//      outside the destination;
//   4. hidden and system entries (".DS_Store", "__MACOSX/") are skipped and
//      counted, folder entries too;
//   5. NEVER AN OVERWRITE: the same archive twice reuses every file (no
//      "(2)"), other bytes under a taken name go to "name (2).ext";
//   6. a damaged entry (wrong CRC) is refused and leaves no file and no
//      temporary behind;
//   7. a file that is not a zip is not opened, and nothing is written;
//   8. a symbolic link entry is refused.

#include "app/media/smediaarchive.h"
#include "app/testkit/stestzip.h"

#include "tw/core/twlog.h"

#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

#include <iostream>

namespace {

QStringList g_failures;
int         g_checks = 0;

void check( bool cond, const QString &what, const QString &detail = QString() )
{
    ++g_checks;
    if( cond ) {
        std::cout << "PASS: " << what.toStdString() << "\n";
    } else {
        std::cout << "FAIL: " << what.toStdString() << " -- " << detail.toStdString() << "\n";
        g_failures << what;
    }
}

QByteArray bytes( int n, int seed )
{
    QByteArray b;
    b.reserve( n );
    quint32 s = (quint32)seed * 2654435761u + 1u;
    for( int i = 0; i < n; ++i ) {
        s = s * 1664525u + 1013904223u;
        // Compressible enough for Deflate to do something, varied enough to
        // catch a misplaced byte.
        b.append( char( ( i % 64 < 32 ) ? ( s >> 24 ) : ( i & 0x7f ) ) );
    }
    return b;
}

bool writeFile( const QString &path, const QByteArray &b )
{
    QDir().mkpath( QFileInfo( path ).absolutePath() );
    QFile f( path );
    return f.open( QIODevice::WriteOnly | QIODevice::Truncate ) && f.write( b ) == b.size();
}

QByteArray readFile( const QString &path )
{
    QFile f( path );
    return f.open( QIODevice::ReadOnly ) ? f.readAll() : QByteArray();
}

// Every file below `dir`, relative, sorted.
QStringList filesBelow( const QString &dir )
{
    QStringList out;
    QDirIterator it( dir, QDir::Files | QDir::Hidden | QDir::System, QDirIterator::Subdirectories );
    while( it.hasNext() ) out << QDir( dir ).relativeFilePath( it.next() );
    out.sort();
    return out;
}

bool anyContains( const QStringList &l, const QString &a, const QString &b )
{
    for( const QString &s : l )
        if( s.contains( a ) && s.contains( b, Qt::CaseInsensitive ) ) return true;
    return false;
}

}   // namespace

// This test's main(): run as `smaragd --unit-test media_archive_test` (QBX-471),
// registered by smaragd_unit_test() in main/CMakeLists.txt.
int smaragdUnitTest_media_archive_test( int argc, char **argv )
{
    QCoreApplication app( argc, argv );
    tw::TwLog::instance().setCapacity( 8192 );

    QTemporaryDir scratch;
    if( !scratch.isValid() ) {
        std::cout << "FAIL: could not create a scratch directory\n";
        return 1;
    }
    const QString root = QDir::fromNativeSeparators( scratch.path() );

    const QByteArray kick  = bytes( 20000, 1 );
    const QByteArray snare = bytes( 12345, 2 );
    const QByteArray hat   = bytes( 777, 3 );
    const QByteArray other = bytes( 999, 4 );

    // ---------------------------------------------------------- 1 + 2 ---
    {
        QVector<stestzip::Entry> e;
        e.append( { QStringLiteral( "My Kit/" ), {} } );
        e.append( { QStringLiteral( "My Kit/BD 01.wav" ), kick, true } );
        e.append( { QStringLiteral( "My Kit/Snares/SD 01.wav" ), snare, false } );
        e.append( { QStringLiteral( "My Kit/Hats/HH \u00e9t\u00e9.wav" ), hat, true } );
        stestzip::Entry d64{ QStringLiteral( "My Kit/D64 Tom.wav" ), other };
        d64.method = 9;
        e.append( d64 );
        stestzip::Entry enc{ QStringLiteral( "My Kit/Secret Clap.wav" ), other };
        enc.flags = 0x0001;
        e.append( enc );
        stestzip::Entry aes{ QStringLiteral( "My Kit/AES Rim.wav" ), other };
        aes.method = 99;
        e.append( aes );
        const QString zip = root + "/in/My Kit.zip";
        writeFile( zip, stestzip::build( e ) );

        const QString dest = root + "/out1";
        const smediaarchive::Result r = smediaarchive::extractZip( zip, dest );
        check( r.opened, "1: an ordinary archive opens", r.error );
        check( r.written.size() == 3, "1: three files extracted", r.line() );
        check( readFile( dest + "/My Kit/BD 01.wav" ) == kick, "1: a Deflate entry is byte-identical" );
        check( readFile( dest + "/My Kit/Snares/SD 01.wav" ) == snare,
               "1: a stored entry in a nested folder is byte-identical" );
        check( readFile( dest + QStringLiteral( "/My Kit/Hats/HH \u00e9t\u00e9.wav" ) ) == hat,
               "1: a UTF-8 name extracts under its own name" );
        check( r.refused.size() == 3, "2: three entries refused", r.refused.join( "; " ) );
        check( anyContains( r.refused, "D64 Tom.wav", "Deflate64" ),
               "2: the Deflate64 entry is refused and the reason names Deflate64",
               r.refused.join( "; " ) );
        check( anyContains( r.refused, "Secret Clap.wav", "encrypted" ),
               "2: the encrypted entry is refused and the reason says encrypted",
               r.refused.join( "; " ) );
        check( anyContains( r.refused, "AES Rim.wav", "AES" ),
               "2: the AES entry is refused and the reason names AES", r.refused.join( "; " ) );
        check( !QFileInfo::exists( dest + "/My Kit/D64 Tom.wav" )
                   && !QFileInfo::exists( dest + "/My Kit/Secret Clap.wav" )
                   && !QFileInfo::exists( dest + "/My Kit/AES Rim.wav" ),
               "2: no refused entry leaves a file" );
        check( r.skipped.size() == 1 && r.skipped.at( 0 ).contains( "folder entry" ),
               "4: the folder entry is skipped and counted", r.skipped.join( "; " ) );

        // ------------------------------------------------------------ 5 ---
        const smediaarchive::Result again = smediaarchive::extractZip( zip, dest );
        check( again.written.size() == 3 && again.reused == 3,
               "5: the same archive again reuses every file", again.line() );
        check( filesBelow( dest ).size() == 3, "5: ...and makes no second copy",
               filesBelow( dest ).join( "; " ) );
        writeFile( dest + "/My Kit/BD 01.wav", other );   // other bytes under the name
        const smediaarchive::Result third = smediaarchive::extractZip( zip, dest );
        check( readFile( dest + "/My Kit/BD 01.wav" ) == other,
               "5: a file with other bytes is never overwritten" );
        check( readFile( dest + "/My Kit/BD 01 (2).wav" ) == kick,
               "5: ...the entry goes to \"BD 01 (2).wav\"", filesBelow( dest ).join( "; " ) );
        check( third.reused == 2, "5: ...and the two unchanged files are reused", third.line() );
    }

    // --------------------------------------------------------------- 3 ---
    {
        QVector<stestzip::Entry> e;
        e.append( { QStringLiteral( "../escape.wav" ), kick } );
        e.append( { QStringLiteral( "Kit/../../escape2.wav" ), kick } );
        e.append( { QStringLiteral( "C:/Windows/evil.wav" ), kick } );
        e.append( { QStringLiteral( "/abs/fine.wav" ), snare } );
        e.append( { QStringLiteral( "Kit\\Back\\slash.wav" ), hat } );
        const QString zip = root + "/in/slip.zip";
        writeFile( zip, stestzip::build( e ) );
        const QString dest = root + "/slip/dest";
        const smediaarchive::Result r = smediaarchive::extractZip( zip, dest );
        check( r.refused.size() == 3, "3: the two \"..\" paths and the drive letter are refused",
               r.refused.join( "; " ) );
        check( !QFileInfo::exists( root + "/slip/escape.wav" )
                   && !QFileInfo::exists( root + "/escape2.wav" )
                   && !QFileInfo::exists( root + "/slip/escape2.wav" ),
               "3: nothing lands outside the destination" );
        check( readFile( dest + "/abs/fine.wav" ) == snare,
               "3: a leading '/' is read as relative to the destination" );
        check( readFile( dest + "/Kit/Back/slash.wav" ) == hat,
               "3: a backslash separates folders" );
    }

    // --------------------------------------------------------------- 4 ---
    {
        QVector<stestzip::Entry> e;
        e.append( { QStringLiteral( "Kit/kick.wav" ), kick } );
        e.append( { QStringLiteral( "Kit/.DS_Store" ), other } );
        e.append( { QStringLiteral( "__MACOSX/Kit/._kick.wav" ), other } );
        const QString zip = root + "/in/hidden.zip";
        writeFile( zip, stestzip::build( e ) );
        const QString dest = root + "/hidden";
        const smediaarchive::Result r = smediaarchive::extractZip( zip, dest );
        check( r.written.size() == 1 && r.skipped.size() == 2,
               "4: hidden and __MACOSX entries are skipped and counted", r.line() );
        check( filesBelow( dest ) == QStringList{ "Kit/kick.wav" },
               "4: ...and nothing but the sample is written", filesBelow( dest ).join( "; " ) );
    }

    // --------------------------------------------------------------- 6 ---
    {
        QVector<stestzip::Entry> e;
        stestzip::Entry bad{ QStringLiteral( "bad.wav" ), kick, true };
        bad.badCrc = true;
        e.append( bad );
        e.append( { QStringLiteral( "good.wav" ), snare, true } );
        const QString zip = root + "/in/crc.zip";
        writeFile( zip, stestzip::build( e ) );
        const QString dest = root + "/crc";
        const smediaarchive::Result r = smediaarchive::extractZip( zip, dest );
        check( r.refused.size() == 1 && r.refused.at( 0 ).startsWith( "bad.wav:" ),
               "6: a CRC mismatch is refused", r.refused.join( "; " ) );
        check( filesBelow( dest ) == QStringList{ "good.wav" },
               "6: ...leaving no file and no temporary behind", filesBelow( dest ).join( "; " ) );
    }

    // --------------------------------------------------------------- 7 ---
    {
        const QString zip = root + "/in/not-a.zip";
        writeFile( zip, QByteArray( "this is no archive at all" ) );
        const QString dest = root + "/notzip";
        const smediaarchive::Result r = smediaarchive::extractZip( zip, dest );
        check( !r.opened && !r.error.isEmpty(), "7: a file that is no zip is not opened", r.error );
        check( !QFileInfo::exists( dest ), "7: ...and nothing is written" );
        const smediaarchive::Result m = smediaarchive::extractZip( root + "/in/missing.zip", dest );
        check( !m.opened, "7: a missing archive is not opened", m.error );
        check( smediaarchive::isZipPath( "a/B.ZIP" ) && !smediaarchive::isZipPath( "a/b.wav" ),
               "7: isZipPath goes by the suffix, any case" );
    }

    // --------------------------------------------------------------- 8 ---
    {
        QVector<stestzip::Entry> e;
        stestzip::Entry link{ QStringLiteral( "Kit/link.wav" ), QByteArray( "/etc/passwd" ) };
        link.unixMode = 0120777;
        e.append( link );
        stestzip::Entry plain{ QStringLiteral( "Kit/plain.wav" ), kick };
        plain.unixMode = 0100644;
        e.append( plain );
        const QString zip = root + "/in/link.zip";
        writeFile( zip, stestzip::build( e ) );
        const QString dest = root + "/link";
        const smediaarchive::Result r = smediaarchive::extractZip( zip, dest );
        check( r.refused.size() == 1 && anyContains( r.refused, "link.wav", "symbolic link" ),
               "8: a symbolic link entry is refused", r.refused.join( "; " ) );
        check( filesBelow( dest ) == QStringList{ "Kit/plain.wav" },
               "8: ...and an ordinary Unix entry beside it extracts", filesBelow( dest ).join( "; " ) );
    }

    std::cout << ( g_failures.isEmpty() ? "ALL PASSED" : "FAILED" ) << " (" << g_checks
              << " checks, " << g_failures.size() << " failed)\n";
    return g_failures.isEmpty() ? 0 : 1;
}
