#ifndef SRECORDROOTS_H
#define SRECORDROOTS_H

#include "app/model/sarrangements.h"
#include "app/model/sobject.h"
#include "app/objects/cut/scut.h"
#include "app/model/splayheadmap.h"
#include "app/model/sproject.h"

#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>
#include <algorithm>
#include <cstdint>
#include <functional>

/**
 * RECORDING INTO AN ARRANGEMENT (proposal 58, QBX-247, QBX-330): what BOTH
 * recorders need to agree on, in one place, so the MIDI half and the audio
 * half of one press cannot disagree about which roots are recorded or where a
 * pass lands.
 *
 * - `all()`: every root a track can be armed in, in a FIXED order -- the
 *   master first, then the arrangements by NAME. `SProject::arrangements()`
 *   is a QHash, whose order is unspecified, and the collection order is the
 *   contract between a recorder's capture and its placement.
 * - `passes()`: the master's time cut into the PASSES of one arrangement --
 *   one per traversal of its region, whatever caused it (the author's answers
 *   2-5) -- through `splayhead::visits`, the walk the arrangement tab's cursor
 *   takes. Input outside every pass is dropped (answer 2).
 *
 * Main thread only, like the walk.
 */
namespace srecroots {

struct Root {
    QString  name;              ///< "" = the master
    SObject *obj = nullptr;
};

inline QList<Root> all( SProject *project )
{
    QList<Root> out;
    if( !project ) return out;
    // check_root_resolution: master -- enumerates EVERY root -- the master here, then project->arrangements() below
    out.append( { QString(), project->masterRoot() } );
    QStringList names = project->arrangements().keys();
    std::sort( names.begin(), names.end() );
    for( const QString &n : names )
        out.append( { n, project->arrangements().value( n ) } );
    return out;
}

/**
 * Is EVERY placement of arrangement `root` held on its last good capture
 * (QBX-283), so that an edit inside it cannot re-render the master? Every
 * window in the master's tree that reaches the arrangement is a placement of
 * it, and each must be held; a window is not descended into (what is inside
 * it is its content, not another placement in the master). False when there
 * is no placement at all.
 *
 * Asked by the audio recorder before it grows a clip in an arrangement
 * (answer 8), and by the app before it says "disarm to hear it in the
 * master" (answer 11), which is only true of a held arrangement.
 */
inline bool held( SProject *project, const QString &root )
{
    if( !project || root.isEmpty() ) return false;
    SObject *rootObj = project->arrangements().value( root, nullptr );
    if( !rootObj ) return false;
    int placements = 0;
    bool allHeld = true;
    QSet<const SObject *> seen;
    std::function<void( SObject * )> walk = [&]( SObject *o ) {
        if( !o || o == rootObj || seen.contains( o ) ) return;
        seen.insert( o );
        if( SCut *c = dynamic_cast<SCut *>( o ) ) {
            if( sarrangements::reaches( c, rootObj ) ) {
                ++placements;
                if( !c->liveHeld() ) allHeld = false;
            }
            return;
        }
        for( SLink *lk : o->childLinks() )
            if( lk ) walk( &lk->getSObject() );
    };
    // check_root_resolution: master -- an arrangement's placements are reached FROM the master; that is the tree whose re-render the hold prevents
    walk( project->masterRoot() );
    return placements > 0 && allHeld;
}

/** The answer-10 refusal for an arrangement no placement reaches. */
inline QString notPlacedReason( const QString &root )
{
    return QStringLiteral( "'%1' is not placed in the master" ).arg( root );
}

/** The answer-7 refusal for an AUDIO pass through a stretch or warp. */
inline QString stretchedReason( const QString &root )
{
    return QStringLiteral( "'%1' is stretched where it is placed; audio cannot "
                           "be recorded through a stretch" ).arg( root );
}

/**
 * The master's CYCLE, as both recorders read it at start(): the frames a take
 * is counted in are UNWRAPPED (pass k of a cycle starts at in + k*len), and
 * the arrangement is heard at the REAL position, which is where the transport
 * actually was.
 */
struct MasterCycle {
    bool    on = false;
    int64_t in = 0, out = 0;
    int64_t len() const { return out - in; }
    /// The master pass an unwrapped frame belongs to (0 before the loop).
    int64_t passOf( int64_t u ) const
    {
        if( !on || len() <= 0 || u < in ) return 0;
        return ( u - in ) / len();
    }
    /// The real master frame of an unwrapped one.
    int64_t real( int64_t u ) const
    {
        return u - passOf( u ) * ( on ? len() : 0 );
    }
};

/**
 * ONE PASS of an arrangement: a visit, clipped to one master pass, in
 * UNWRAPPED master frames [ua, ub), plus where it was heard. A pass's KEY is
 * its index in the list `passes()` returns, which is in time order.
 */
struct Pass {
    int64_t  ua = 0, ub = 0;    ///< unwrapped master frames, [ua, ub)
    offset_t pos = 0;           ///< arrangement frame heard at ua
    bool     unitRate = true;
    bool     loops    = false;
    offset_t regionA  = 0;
    offset_t regionB  = -1;
    int64_t  masterPass = 0;

    /// Is the unwrapped frame u inside this pass?
    bool holds( int64_t u ) const { return u >= ua && u < ub; }
};

/**
 * The passes of arrangement `root` over the unwrapped master span [u0, u1):
 * cut at every master cycle wrap, then at every visit boundary.
 */
inline QList<Pass> passes( SProject *project, const QString &root,
                           const MasterCycle &cyc, int64_t u0, int64_t u1 )
{
    QList<Pass> out;
    if( !project || u1 <= u0 ) return out;
    int64_t u = u0;
    while( u < u1 ) {
        const int64_t k = cyc.passOf( u );
        int64_t end = u1;
        if( cyc.on && cyc.len() > 0 && u >= cyc.in )
            end = std::min<int64_t>( u1, cyc.in + ( k + 1 ) * cyc.len() );
        else if( cyc.on && cyc.len() > 0 && u < cyc.in )
            end = std::min<int64_t>( u1, cyc.out );   // the flat lead-in
        const int64_t shift = u - cyc.real( u );
        const QList<splayhead::Visit> vs = splayhead::visits(
            project, root, (offset_t) ( u - shift ), (offset_t) ( end - shift ) );
        for( const splayhead::Visit &v : vs ) {
            Pass p;
            p.ua = (int64_t) v.a + shift;
            p.ub = (int64_t) v.b + shift;
            p.pos = v.pos;
            p.unitRate = v.unitRate;
            p.loops = v.loops;
            p.regionA = v.regionA;
            p.regionB = v.regionB;
            p.masterPass = k;
            out.append( p );
        }
        u = end;
    }
    return out;
}

/** The index of the pass holding unwrapped frame u, or -1 (dropped). */
inline int passIndexOf( const QList<Pass> &ps, int64_t u )
{
    for( int i = 0; i < ps.size(); ++i )
        if( ps[i].holds( u ) ) return i;
    return -1;
}

/**
 * The arrangement frame heard at unwrapped master frame u inside pass p. A
 * unit-rate pass is linear; under a stretch the walk is asked directly.
 */
inline offset_t arrangementFrame( SProject *project, const QString &root,
                                  const MasterCycle &cyc, const Pass &p,
                                  int64_t u )
{
    if( p.unitRate ) return p.pos + (offset_t) ( u - p.ua );
    return splayhead::derivedRun( project, root,
                                  (offset_t) cyc.real( u ) ).pos;
}

/**
 * WHERE A PASS LANDS in its arrangement, and the window it spans, in
 * arrangement frames (proposal 58 §2.3). A pass bounded by the loop of the
 * window that holds the root lands at the LOOP START and spans the loop -- the
 * cycle rule of plan 53 §3.1 step 5, so the passes of one loop become takes
 * on one column. Any other pass lands where it was first heard (the punch-in
 * rule, answer 9) and spans what it traversed.
 *
 * This is the EVENT landing: an event take can hold silence anywhere. The
 * audio recorder lands a mid-loop pass where it was first heard instead and
 * gives it the loop's END as its extent, because the frames of the capture
 * in front of it were played while the arrangement was NOT heard (answer 2).
 */
struct Landing {
    offset_t at  = 0;
    length_t len = 0;
};

inline Landing landingOf( SProject *project, const QString &root,
                          const MasterCycle &cyc, const Pass &p )
{
    Landing l;
    if( p.loops && p.regionB > p.regionA ) {
        l.at  = p.regionA;
        l.len = (length_t) ( p.regionB - p.regionA );
        return l;
    }
    l.at = p.pos;
    const offset_t end = p.unitRate
        ? p.pos + (offset_t) ( p.ub - p.ua )
        : arrangementFrame( project, root, cyc, p, p.ub - 1 ) + 1;
    l.len = (length_t) std::max<offset_t>( end - p.pos, 1 );
    return l;
}

}  // namespace srecroots

#endif  // SRECORDROOTS_H
