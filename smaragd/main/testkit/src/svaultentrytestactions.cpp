#include "app/testkit/svaultentrytestactions.h"

#include "app/actions/sactionregistry.h"
#include "app/shell/sapplication.h"
#include "app/testkit/stestzip.h"

#include <QDebug>
#include <QDir>
#include <QDirIterator>
#include <QDomElement>
#include <QFile>
#include <QFileInfo>
#include <QSet>

SApplyResult SWriteTestZipAction::apply( SProject * )
{
    const QString where = QStringLiteral( "write-test-zip: %1" ).arg( path_ );
    const QString outDir = SApplication::app().testOutputDir();
    auto below = [&]( const QString &p ) {
        return QFileInfo( p ).isAbsolute() ? p : QDir( outDir.isEmpty() ? QDir::currentPath() : outDir ).filePath( p );
    };
    const QString zip = below( path_ );
    const QString from = below( from_ );
    if( !QFileInfo( from ).isDir() ) {
        qWarning().noquote() << where << ": REJECTED: from=" << from << "is not a folder";
        return { false, nullptr };
    }
    const QStringList d64List = deflate64_.split( QLatin1Char( ';' ), Qt::SkipEmptyParts );
    const QSet<QString> d64( d64List.begin(), d64List.end() );
    const QStringList encList = encrypted_.split( QLatin1Char( ';' ), Qt::SkipEmptyParts );
    const QSet<QString> enc( encList.begin(), encList.end() );

    QStringList rels;
    QDirIterator it( from, QDir::Files | QDir::Hidden | QDir::System, QDirIterator::Subdirectories );
    while( it.hasNext() ) rels << QDir( from ).relativeFilePath( it.next() );
    rels.sort();
    QVector<stestzip::Entry> entries;
    for( const QString &rel : rels ) {
        QFile f( QDir( from ).filePath( rel ) );
        if( !f.open( QIODevice::ReadOnly ) ) {
            qWarning().noquote() << where << ": REJECTED: cannot read" << rel;
            return { false, nullptr };
        }
        stestzip::Entry e;
        e.name    = prefix_ + rel;
        e.data    = f.readAll();
        e.deflate = deflate_;
        if( d64.contains( rel ) ) e.method = 9;
        if( enc.contains( rel ) ) e.flags = 0x0001;
        entries << e;
    }
    const QByteArray bytes = stestzip::build( entries );
    QDir().mkpath( QFileInfo( zip ).absolutePath() );
    QFile out( zip );
    if( !out.open( QIODevice::WriteOnly | QIODevice::Truncate ) || out.write( bytes ) != bytes.size() ) {
        qWarning().noquote() << where << ": REJECTED: cannot write" << zip;
        return { false, nullptr };
    }
    qInfo().noquote() << where << QStringLiteral( ": %1 entries, %2 bytes" ).arg( entries.size() ).arg( bytes.size() );
    return { true, nullptr };
}

void SWriteTestZipAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "path", path_ );
    elem.setAttribute( "from", from_ );
    if( !prefix_.isEmpty() ) elem.setAttribute( "prefix", prefix_ );
    elem.setAttribute( "deflate", deflate_ ? "1" : "0" );
    if( !deflate64_.isEmpty() ) elem.setAttribute( "deflate64", deflate64_ );
    if( !encrypted_.isEmpty() ) elem.setAttribute( "encrypted", encrypted_ );
}

bool SWriteTestZipAction::readXml( const QDomElement &elem, int )
{
    path_      = elem.attribute( "path" );
    from_      = elem.attribute( "from" );
    prefix_    = elem.attribute( "prefix" );
    deflate_   = elem.attribute( "deflate", "1" ).toInt() != 0;
    deflate64_ = elem.attribute( "deflate64" );
    encrypted_ = elem.attribute( "encrypted" );
    return !path_.isEmpty() && !from_.isEmpty();
}

QStringList SWriteTestZipAction::knownAttributes() const
{
    return { QStringLiteral( "path" ), QStringLiteral( "from" ), QStringLiteral( "prefix" ),
             QStringLiteral( "deflate" ), QStringLiteral( "deflate64" ),
             QStringLiteral( "encrypted" ) };
}

static const bool s_reg_writetestzip =
    ( SActionRegistry::instance().registerType( QStringLiteral( "write-test-zip" ),
                                                [] { return new SWriteTestZipAction; } ),
      true );
