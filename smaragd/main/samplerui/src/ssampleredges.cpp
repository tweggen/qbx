#include "app/samplerui/ssampleredges.h"

#include "app/samplerui/ssamplerviews.h"

#include <QCoreApplication>

#include <algorithm>
#include <cmath>

using ssamplerzones::ZoneInfo;

namespace ssampleredges {

namespace {

int clampTo( int v, int lo, int hi ) { return std::max( lo, std::min( hi, v ) ); }

bool within( int v, int lo, int hi ) { return v >= lo && v <= hi; }

// The band of a border line at x (or y): kGrab pixels out, kGrab in.
bool onLine( int v, int line ) { return within( v, line - kGrab, line + kGrab - 1 ); }

// --- the Key view: one bar per zone, in row (index % kZoneRows) ------------
int keyRowTop( int index )
{
    return SSamplerKeyView::kZoneTop + ( index % SSamplerKeyView::kZoneRows ) * SSamplerKeyView::kZoneRow;
}

int keyBorder( int key ) { return key * SSamplerKeyView::kKeyWidth; }

Edge keyEdgeOf( const ZoneInfo &z, int index, const QPoint &pos )
{
    const int top = keyRowTop( index );
    if( !within( pos.y(), top, top + SSamplerKeyView::kZoneRow - 1 ) ) return Edge::None;
    const int x = pos.x();
    if( onLine( x, keyBorder( z.keyLo ) ) ) return Edge::Low;
    if( onLine( x, keyBorder( z.keyHi + 1 ) ) ) return Edge::High;
    // The root marker: the centre three pixels of the root key's column.
    const int rx = keyBorder( z.rootKey ) + SSamplerKeyView::kKeyWidth / 2;
    if( within( x, rx - 1, rx + 1 ) ) return Edge::Root;
    return Edge::None;
}

// --- the Map view: one rectangle per zone ----------------------------------
struct MapRect {
    int l, r, t, b;   // r and b are the borders AFTER the last key / velocity
};

MapRect mapRect( const ZoneInfo &z )
{
    using M = SSamplerMapView;
    return { M::kLeft + z.keyLo * M::kKeyW, M::kLeft + ( z.keyHi + 1 ) * M::kKeyW,
             M::kTop + ( 127 - z.velHi ) * M::kVelH, M::kTop + ( 128 - z.velLo ) * M::kVelH };
}

Edge mapEdgeOf( const ZoneInfo &z, const QPoint &pos )
{
    const MapRect m = mapRect( z );
    const int x = pos.x(), y = pos.y();
    // Key edges first: a corner is the key edge's.
    if( within( y, m.t, m.b - 1 ) ) {
        if( onLine( x, m.l ) ) return Edge::Low;
        if( onLine( x, m.r ) ) return Edge::High;
    }
    if( within( x, m.l, m.r - 1 ) ) {
        if( onLine( y, m.t ) ) return Edge::VelHi;
        if( onLine( y, m.b ) ) return Edge::VelLo;
    }
    return Edge::None;
}

}  // namespace

QString edgeName( Edge e )
{
    switch( e ) {
    case Edge::Low:   return QStringLiteral( "low" );
    case Edge::High:  return QStringLiteral( "high" );
    case Edge::Root:  return QStringLiteral( "root" );
    case Edge::VelLo: return QStringLiteral( "vlo" );
    case Edge::VelHi: return QStringLiteral( "vhi" );
    case Edge::None:  break;
    }
    return QString();
}

bool edgeFromText( const QString &text, Edge *e )
{
    for( Edge c : { Edge::Low, Edge::High, Edge::Root, Edge::VelLo, Edge::VelHi } )
        if( text == edgeName( c ) ) {
            *e = c;
            return true;
        }
    return false;
}

QString attrOf( Edge e )
{
    switch( e ) {
    case Edge::Low:   return QStringLiteral( "keyLo" );
    case Edge::High:  return QStringLiteral( "keyHi" );
    case Edge::Root:  return QStringLiteral( "rootKey" );
    case Edge::VelLo: return QStringLiteral( "velLo" );
    case Edge::VelHi: return QStringLiteral( "velHi" );
    case Edge::None:  break;
    }
    return QString();
}

bool isVelocity( Edge e ) { return e == Edge::VelLo || e == Edge::VelHi; }

int valueOf( const ZoneInfo &z, Edge e )
{
    switch( e ) {
    case Edge::Low:   return z.keyLo;
    case Edge::High:  return z.keyHi;
    case Edge::Root:  return z.rootKey;
    case Edge::VelLo: return z.velLo;
    case Edge::VelHi: return z.velHi;
    case Edge::None:  break;
    }
    return 0;
}

ZoneInfo withValue( const ZoneInfo &z, Edge e, int v )
{
    ZoneInfo out = z;
    switch( e ) {
    case Edge::Low:   out.keyLo = v; break;
    case Edge::High:  out.keyHi = v; break;
    case Edge::Root:  out.rootKey = v; break;
    case Edge::VelLo: out.velLo = v; break;
    case Edge::VelHi: out.velHi = v; break;
    case Edge::None:  break;
    }
    if( isVelocity( e ) ) out.gaps = ssamplerzones::velocityGaps( out.velLo, out.velHi, out.layers );
    return out;
}

Hit edgeAt( Surface surface, const QVector<ZoneInfo> &zones, const QVector<std::uint32_t> &selected,
            const QPoint &pos )
{
    Hit best;
    bool bestSelected = false;
    for( int i = 0; i < zones.size(); ++i ) {
        const ZoneInfo &z = zones[i];
        const Edge e = ( surface == Surface::Key ) ? keyEdgeOf( z, i, pos ) : mapEdgeOf( z, pos );
        if( e == Edge::None ) continue;
        const bool sel = selected.contains( z.id );
        // A selected zone beats an unselected one; among equals the later in
        // program order wins (it is painted on top).
        if( best.ok() && bestSelected && !sel ) continue;
        best         = { z.id, i, e };
        bestSelected = sel;
    }
    return best;
}

bool grabPoint( Surface surface, const QVector<ZoneInfo> &zones, std::uint32_t zoneId, Edge edge,
                QPoint *pos )
{
    for( int i = 0; i < zones.size(); ++i ) {
        const ZoneInfo &z = zones[i];
        if( z.id != zoneId ) continue;
        if( surface == Surface::Key ) {
            const int y = keyRowTop( i ) + SSamplerKeyView::kZoneRow / 2 - 1;
            switch( edge ) {
            case Edge::Low:  *pos = QPoint( keyBorder( z.keyLo ), y ); return true;
            case Edge::High: *pos = QPoint( keyBorder( z.keyHi + 1 ) - 1, y ); return true;
            case Edge::Root:
                *pos = QPoint( keyBorder( z.rootKey ) + SSamplerKeyView::kKeyWidth / 2, y );
                return true;
            default: return false;
            }
        }
        const MapRect m = mapRect( z );
        const int midX = ( m.l + m.r - 1 ) / 2;
        const int midY = ( m.t + m.b - 1 ) / 2;
        switch( edge ) {
        case Edge::Low:   *pos = QPoint( m.l, midY ); return true;
        case Edge::High:  *pos = QPoint( m.r - 1, midY ); return true;
        case Edge::VelHi: *pos = QPoint( midX, m.t ); return true;
        case Edge::VelLo: *pos = QPoint( midX, m.b - 1 ); return true;
        default: return false;
        }
    }
    return false;
}

QPoint stepPixels( Surface surface, Edge edge )
{
    if( surface == Surface::Key ) return QPoint( SSamplerKeyView::kKeyWidth, 0 );
    if( isVelocity( edge ) ) return QPoint( 0, -SSamplerMapView::kVelH );
    return QPoint( SSamplerMapView::kKeyW, 0 );
}

int dragValue( Surface surface, Edge edge, int from, const QPoint &delta )
{
    const QPoint step = stepPixels( surface, edge );
    const double steps = step.x() != 0 ? double( delta.x() ) / step.x() : double( delta.y() ) / step.y();
    const int v = from + int( std::lround( steps ) );
    return isVelocity( edge ) ? clampTo( v, 1, 127 ) : clampTo( v, 0, 127 );
}

QString refusal( const ZoneInfo &z, Edge edge, int to )
{
    const auto tr = []( const char *s ) { return QCoreApplication::translate( "SSamplerEditor", s ); };
    switch( edge ) {
    case Edge::Low:
        if( to > z.keyHi )
            return tr( "Zone %1: the low key %2 would pass the high key %3; nothing changed." )
                .arg( z.id ).arg( ssamplerzones::keyName( to ), ssamplerzones::keyName( z.keyHi ) );
        break;
    case Edge::High:
        if( to < z.keyLo )
            return tr( "Zone %1: the high key %2 would pass the low key %3; nothing changed." )
                .arg( z.id ).arg( ssamplerzones::keyName( to ), ssamplerzones::keyName( z.keyLo ) );
        break;
    case Edge::VelLo:
        if( to > z.velHi )
            return tr( "Zone %1: the low velocity %2 would pass the high velocity %3; nothing changed." )
                .arg( z.id ).arg( to ).arg( z.velHi );
        break;
    case Edge::VelHi:
        if( to < z.velLo )
            return tr( "Zone %1: the high velocity %2 would pass the low velocity %3; nothing changed." )
                .arg( z.id ).arg( to ).arg( z.velLo );
        break;
    case Edge::Root:
    case Edge::None:
        break;
    }
    return QString();
}

}  // namespace ssampleredges
