#include "app/model/svaultref.h"

#include <QDomElement>
#include <QDomNamedNodeMap>

#include <algorithm>

namespace {

QString attrEscape( const QString &s )
{
    QString out = s.toHtmlEscaped();
    out.replace( QLatin1Char( '\'' ), QStringLiteral( "&apos;" ) );
    return out;
}

svaultref::Resolver &resolverSlot()
{
    static svaultref::Resolver r;
    return r;
}

}  // namespace

bool SVaultRef::isValidHash( const QString &hash )
{
    static const QLatin1String kPrefix( "sha256:" );
    if( hash.size() != kPrefix.size() + 64 || !hash.startsWith( kPrefix ) ) return false;
    for( int i = kPrefix.size(); i < hash.size(); ++i ) {
        const QChar c = hash.at( i );
        if( !( ( c >= QLatin1Char( '0' ) && c <= QLatin1Char( '9' ) )
               || ( c >= QLatin1Char( 'a' ) && c <= QLatin1Char( 'f' ) ) ) )
            return false;
    }
    return true;
}

QString SVaultRef::hashOfSrc( const QString &src )
{
    if( !isVaultSrc( src ) ) return QString();
    const QString h = src.mid( 6 );
    return isValidHash( h ) ? h : QString();
}

bool SVaultRef::fromElement( const QDomElement &e, SVaultRef *out )
{
    if( e.isNull() || e.tagName() != QLatin1String( "vaultref" ) || !out ) return false;
    SVaultRef r;
    const QDomNamedNodeMap attrs = e.attributes();
    for( int i = 0; i < attrs.count(); ++i ) {
        const QDomAttr a = attrs.item( i ).toAttr();
        const QString n = a.name();
        if( n == QLatin1String( "hash" ) )       r.hash  = a.value();
        else if( n == QLatin1String( "size" ) )  r.size  = a.value().toLongLong();
        else if( n == QLatin1String( "name" ) )  r.name  = a.value();
        else if( n == QLatin1String( "hint" ) )  r.hint  = a.value();
        else if( n == QLatin1String( "vault" ) ) r.vault = a.value();
        else r.extra.append( qMakePair( n, a.value() ) );
    }
    std::sort( r.extra.begin(), r.extra.end() );
    *out = r;
    return true;
}

QString SVaultRef::toXml() const
{
    QString o = QStringLiteral( "<vaultref" );
    if( !hash.isEmpty() ) o += QStringLiteral( " hash='" ) + attrEscape( hash ) + QLatin1Char( '\'' );
    if( size >= 0 ) o += QStringLiteral( " size='%1'" ).arg( size );
    if( !name.isEmpty() )  o += QStringLiteral( " name='" ) + attrEscape( name ) + QLatin1Char( '\'' );
    if( !hint.isEmpty() )  o += QStringLiteral( " hint='" ) + attrEscape( hint ) + QLatin1Char( '\'' );
    if( !vault.isEmpty() ) o += QStringLiteral( " vault='" ) + attrEscape( vault ) + QLatin1Char( '\'' );
    for( const auto &x : extra )
        o += QLatin1Char( ' ' ) + x.first + QStringLiteral( "='" ) + attrEscape( x.second )
             + QLatin1Char( '\'' );
    o += QStringLiteral( "/>" );
    return o;
}

QString SVaultRef::label() const
{
    QString l = name.isEmpty() ? QStringLiteral( "(unnamed)" )
                               : QStringLiteral( "\"%1\"" ).arg( name );
    l += QStringLiteral( " (hint: %1, %2)" )
             .arg( hint.isEmpty() ? QStringLiteral( "none" ) : hint,
                   hash.isEmpty() ? QStringLiteral( "no hash" ) : hash );
    return l;
}

QString SVaultRef::describe() const
{
    return QStringLiteral( "hash=%1|size=%2|name=%3|hint=%4|vault=%5" )
        .arg( hash ).arg( size ).arg( name, hint, vault );
}

namespace svaultref {

void setResolver( Resolver r )
{
    resolverSlot() = std::move( r );
}

bool hasResolver()
{
    return static_cast<bool>( resolverSlot() );
}

namespace {
ItemLookup &itemLookupSlot()
{
    static ItemLookup f;
    return f;
}
}  // namespace

void setItemLookup( ItemLookup f )
{
    itemLookupSlot() = std::move( f );
}

SVaultRef itemAt( const QString &absPath )
{
    if( !itemLookupSlot() ) return SVaultRef();
    return itemLookupSlot()( absPath );
}

Resolution resolve( const SVaultRef &ref )
{
    Resolution res;
    if( !ref.isValid() ) {
        res.why = QStringLiteral( "'%1' is not a sha256 identity" ).arg( ref.hash );
        return res;
    }
    if( !resolverSlot() ) {
        res.why = QStringLiteral( "no vault" );
        return res;
    }
    return resolverSlot()( ref );
}

}  // namespace svaultref
