#ifndef SSAMPLEREDGES_H
#define SSAMPLEREDGES_H

// ssampleredges.h — the ZONE EDGE DRAG of the Key and Map views (QBX-379,
// absorbing QBX-280; samplerui CONTRACT items 7 and 20, objects/sampler
// CONTRACT 45). Pure functions over what the views draw (ssamplerzones), so
// the hit test a press runs, the grab point the seam presses at and the value
// a drag gives are ONE set of rules.
//
// WHAT CAN BE GRABBED:
//   Key view   a zone bar's low edge, its high edge and its root-key marker
//              (Low, High, Root), in the bar's row only;
//   Map view   a zone rectangle's key edges (Low, High) and velocity edges
//              (VelLo at the bottom, VelHi at the top).
// An edge is a band of kGrab pixels on each side of the border line (2 out,
// 2 in); the root marker is the centre 3 pixels of the root key's column.
// Within one zone the bands never overlap (a one-key zone included); on the
// Map view a corner is the KEY edge's.
//
// WHICH ZONE WINS when several zones' edges are under the pointer (two zones
// sharing a border, overlapping zones): a SELECTED zone first, then the one
// drawn on top -- the later in program order, which the views paint last.
//
// THE VALUE: the grabbed value plus the pointer's movement in whole steps
// (a Key-view key is 7 px, a Map-view key 6 px, a velocity 3 px, rounded to
// the nearest step), clamped to 0..127 for keys and the root, 1..127 for
// velocities (a velocity-0 note-on is a note-off: no editor writes 0).
//
// AN INVERTING DRAG IS REFUSED, not clamped (QBX-280's criterion): a low edge
// past its high edge, or the reverse, submits nothing and says why. The root
// key may leave the zone's range -- the core's rootKey is an Int 0..127 with
// no tie to keyLo..keyHi (nassau-digital nd_program.cpp's table) -- so a root
// drag is never refused, and the Key view draws the marker wherever it is.

#include <QPoint>
#include <QString>
#include <QVector>

#include <cstdint>

#include "app/samplerui/ssamplerzones.h"

namespace ssampleredges {

enum class Edge { None, Low, High, Root, VelLo, VelHi };
enum class Surface { Key, Map };

// "low" | "high" | "root" | "vlo" | "vhi" ("" for None), and back.
QString edgeName( Edge e );
bool    edgeFromText( const QString &text, Edge *e );
// The set-zone attribute an edge writes: keyLo, keyHi, rootKey, velLo, velHi.
QString attrOf( Edge e );
bool    isVelocity( Edge e );
int     valueOf( const ssamplerzones::ZoneInfo &z, Edge e );
// `z` with `e` set to `v` (the drag's local preview).
ssamplerzones::ZoneInfo withValue( const ssamplerzones::ZoneInfo &z, Edge e, int v );

// An edge under a point: the zone, its index in program order, the edge.
struct Hit {
    std::uint32_t zone  = 0;
    int           index = -1;
    Edge          edge  = Edge::None;
    bool ok() const { return edge != Edge::None; }
};

constexpr int kGrab = 2;

// The edge under `pos` on `surface`, by the rules above.
Hit edgeAt( Surface surface, const QVector<ssamplerzones::ZoneInfo> &zones,
            const QVector<std::uint32_t> &selected, const QPoint &pos );

// Where a pointer grabs `edge` of zone `zoneId` (the seam presses there): on
// the border line, inside the zone; the root marker's centre; mid-way along
// the other axis. False when the zone does not exist or the surface has no
// such edge (the Map view has no root marker; the Key view no velocities).
bool grabPoint( Surface surface, const QVector<ssamplerzones::ZoneInfo> &zones,
                std::uint32_t zoneId, Edge edge, QPoint *pos );

// One step of `edge` on `surface`, in pixels (a key to the right, a velocity
// up: (0, -3)).
QPoint stepPixels( Surface surface, Edge edge );

// The value a drag of `edge` from `from` gives after the pointer moved by
// `delta`.
int dragValue( Surface surface, Edge edge, int from, const QPoint &delta );

// Why setting `edge` of `z` to `to` is refused ("" when it is not): only an
// inverted range is.
QString refusal( const ssamplerzones::ZoneInfo &z, Edge edge, int to );

}  // namespace ssampleredges

#endif
