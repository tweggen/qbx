// app/testkit/stestzip.h — a GENERATED zip archive for the gates (plan 59 V4,
// QBX-361). TEST ONLY: written by the `write-test-zip` verb and by
// media_archive_test, never by the product.
//
// The author's rule: no third-party samples in fixtures, the zip is made in
// the test. miniz's own writer cannot make the entries the decompressor must
// REFUSE (it writes neither Deflate64 nor encrypted entries), so this writes
// the format by hand -- local headers, the central directory, the end record
// -- and lets an entry CLAIM a method or a flag its bytes do not have:
//   - `method` 9 (Deflate64) or 99 (AES) with the bytes stored as they are;
//   - `flags` 0x0001 (encrypted) with the bytes stored as they are.
// The reader refuses all three on the header alone, before it would read a
// byte of the payload, which is exactly what is gated. `deflate` compresses a
// real entry with miniz's raw Deflate, so an ordinary archive is exercised
// too. `crcOverride` writes a wrong CRC (a damaged entry).
//
// Header-only, no Qt beyond QByteArray/QString/QVector.

#ifndef STESTZIP_H
#define STESTZIP_H

#include <QByteArray>
#include <QString>
#include <QVector>

#include "miniz.h"

#include <cstdlib>

namespace stestzip {

struct Entry {
    QString    name;              // '/'-separated; a trailing '/' makes a folder entry
    QByteArray data;
    bool       deflate = false;   // compress with raw Deflate (method 8)
    int        method  = -1;      // >= 0: the method the headers CLAIM (data stored as is)
    int        flags   = 0;       // general-purpose bit flags (0x0001: encrypted)
    bool       badCrc  = false;   // write a CRC that does not match the data
    quint32    unixMode = 0;      // > 0: "made by Unix" with this st_mode (e.g. 0120777, a link)
};

inline QByteArray build( const QVector<Entry> &entries )
{
    QByteArray out, cd;
    auto u16 = []( QByteArray &b, quint32 v ) {
        b.append( char( v & 0xff ) );
        b.append( char( ( v >> 8 ) & 0xff ) );
    };
    auto u32 = [&]( QByteArray &b, quint32 v ) {
        u16( b, v & 0xffff );
        u16( b, v >> 16 );
    };
    const quint32 dosTime = 0, dosDate = ( ( 2026 - 1980 ) << 9 ) | ( 12 << 5 ) | 5;
    for( const Entry &e : entries ) {
        const QByteArray name = e.name.toUtf8();
        QByteArray payload = e.data;
        int method = 0;
        if( e.method >= 0 ) {
            method = e.method;
        } else if( e.deflate ) {
            size_t outLen = 0;
            void *p = tdefl_compress_mem_to_heap( e.data.constData(), (size_t)e.data.size(), &outLen,
                                                  TDEFL_DEFAULT_MAX_PROBES );
            if( p ) {
                payload = QByteArray( static_cast<const char *>( p ), (int)outLen );
                std::free( p );
                method = 8;
            }
        }
        quint32 crc = (quint32)mz_crc32( MZ_CRC32_INIT,
                                         reinterpret_cast<const unsigned char *>( e.data.constData() ),
                                         (size_t)e.data.size() );
        if( e.badCrc ) crc ^= 0xdeadbeefu;
        const quint32 flags = (quint32)e.flags | 0x0800u;   // names are UTF-8
        const quint32 offset = (quint32)out.size();

        u32( out, 0x04034b50u );
        u16( out, 20 ); u16( out, flags ); u16( out, (quint32)method );
        u16( out, dosTime ); u16( out, dosDate );
        u32( out, crc ); u32( out, (quint32)payload.size() ); u32( out, (quint32)e.data.size() );
        u16( out, (quint32)name.size() ); u16( out, 0 );
        out.append( name );
        out.append( payload );

        u32( cd, 0x02014b50u );
        u16( cd, e.unixMode ? ( ( 3u << 8 ) | 20u ) : 20u );   // made by (3 = Unix)
        u16( cd, 20 ); u16( cd, flags ); u16( cd, (quint32)method );
        u16( cd, dosTime ); u16( cd, dosDate );
        u32( cd, crc ); u32( cd, (quint32)payload.size() ); u32( cd, (quint32)e.data.size() );
        u16( cd, (quint32)name.size() ); u16( cd, 0 ); u16( cd, 0 );
        u16( cd, 0 ); u16( cd, 0 );
        const bool dir = e.name.endsWith( QLatin1Char( '/' ) );
        u32( cd, ( e.unixMode << 16 ) | ( dir ? 0x10u : 0u ) );
        u32( cd, offset );
        cd.append( name );
    }
    const quint32 cdOffset = (quint32)out.size();
    out.append( cd );
    u32( out, 0x06054b50u );
    u16( out, 0 ); u16( out, 0 );
    u16( out, (quint32)entries.size() ); u16( out, (quint32)entries.size() );
    u32( out, (quint32)cd.size() ); u32( out, cdOffset );
    u16( out, 0 );
    return out;
}

}   // namespace stestzip

#endif   // STESTZIP_H
