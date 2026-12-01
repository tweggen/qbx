#ifndef SPLAYHEADMAP_H
#define SPLAYHEADMAP_H

#include "app/model/sobject.h"
#include "app/model/slink.h"
#include "app/model/sproject.h"
#include "app/model/sarrangements.h"
#include <QList>
#include <algorithm>
#include <QSet>
#include <QString>

/**
 * Where an ARRANGEMENT is being heard (proposal 09 §15).
 *
 * The transport has exactly ONE position, and it is a frame of the MASTER
 * timeline. An arrangement root has a timeline of its own that the transport
 * knows nothing about, so a tab showing one cannot draw the global locator —
 * that number means nothing in its domain, and drawing it there was the
 * playback-position inconsistency this header exists to remove.
 *
 * What it can draw is DERIVED: the master position walked DOWN through
 * whatever places that arrangement. If a drum loop sits at bar 5 of the
 * master, then while the master plays bars 1-4 the arrangement is not being
 * heard at all, and from bar 5 on its cursor cycles exactly as the clip's
 * loop cycles — which is the behaviour a user expects and the reason the walk
 * goes through SObject::windowStep() rather than subtracting a start time.
 *
 * THREE THINGS THAT ARE DECISIONS, NOT DETAILS:
 *
 * 1. WHICH PLACEMENT WINS. An arrangement may be placed any number of times,
 *    and two placements can overlap in the master timeline (different lanes,
 *    or a lane holding overlapping clips). The FIRST hit in child-link order
 *    wins — deterministic, and the same order the arranger draws in. It is a
 *    genuine choice: the alternative, N cursors in one tab, is what proposal
 *    09 §4 rejected when it decided a drawn-from tab needed no playhead at
 *    all. One cursor that is right for one placement beats N that the user
 *    must disambiguate; the tab is showing ONE timeline.
 * 2. NOT FOUND IS A REAL ANSWER, not a zero. `sounding` false means the
 *    arrangement is not being heard at this instant — because the locator is
 *    outside every placement, because the placement is on an inactive take, or
 *    because nothing places it at all. The caller decides what to draw; it must
 *    not read `pos` as a position.
 * 3. THE GUARD IS PER PATH, not a global memo. The same body legitimately
 *    reached twice at two positions must be visited twice: the first reach may
 *    not contain the position while the second does. A global `seen` would
 *    silently answer "not sounding" for the second. What it guards is a CYCLE,
 *    which sarrangements::placementWouldCycle refuses at the edit — this is the
 *    backstop for a file that arrived cyclic anyway, and a cycle here is a
 *    stack overflow on the UI thread, not a wrong pixel.
 *
 * Main thread only (it reads the child tree), and NON-BLOCKING: a repaint calls
 * it, so everything it touches — getDuration(), windowStep() — is contractually
 * try-lock or pure. See main/timeline/CONTRACT.md inv. 1.
 */
namespace splayhead {

/** The answer for one arrangement at one master position. */
struct Position {
    bool     sounding = false;   ///< is this arrangement being heard right now?
    offset_t pos      = 0;       ///< only meaningful when `sounding`
};

/**
 * The same answer, plus what a recorder needs to LAND a pass and a cursor
 * never did (proposal 58 R0): whether the mapping is 1:1, and the span of the
 * root the window holding it covers. `derivedPos` is this with the extra
 * fields dropped, so the arrangement tab's cursor and a recorder read ONE walk
 * and cannot disagree about where the arrangement is heard.
 */
struct Run {
    bool     sounding = false;
    offset_t pos      = 0;
    /// Every step on the path is 1:1: a master frame is an arrangement frame.
    bool     unitRate = true;
    /// The window that holds the root DIRECTLY: does it loop, and the span of
    /// the root that this traversal covers (the loop span, else the window's
    /// span). regionB < regionA = unknown (the root is reached without a
    /// window, or not at all).
    bool     loops    = false;
    offset_t regionA  = 0;
    offset_t regionB  = -1;
};

// A cycle in the reference graph is a stack overflow, not a wrong answer, so
// depth is bounded as well as the path set. Deeper than this is a project no
// gesture in the app can build.
static const int kMaxDepth = 32;

namespace detail {

inline bool findRec( SProject *project, SObject *obj, offset_t pos,
                     const QString &wanted, QSet<const SObject *> &onPath,
                     int depth, Run &out )
{
    if( !obj || depth > kMaxDepth ) return false;
    if( onPath.contains( obj ) ) return false;      // cycle backstop (note 3)

    if( project->arrangementNameOf( obj ) == wanted ) {
        out.sounding = true;
        out.pos = pos;
        return true;
    }

    onPath.insert( obj );
    bool found = false;

    // A window (a cut, a take column) maps the position itself: slip, loop
    // fold and stretch all live there, and only it can apply them.
    SObject::SWindowStep step;
    if( obj->windowStep( pos, step ) ) {
        Run below = out;
        below.unitRate = out.unitRate && step.unitRate;
        if( step.content
            && project->arrangementNameOf( step.content ) == wanted ) {
            below.loops   = step.loops;
            below.regionA = step.regionA;
            below.regionB = step.regionB;
        }
        found = findRec( project, step.content, step.pos, wanted, onPath,
                         depth + 1, below );
        if( found ) out = below;
    } else {
        for( SLink *lk : obj->childLinks() ) {
            if( !lk ) continue;
            SObject &child = lk->getSObject();
            const offset_t rel = pos - lk->getStartTime();
            Run below = out;
            if( child.isLane() ) {
                // A lane or a folder: no end, so no span test. Its own start
                // time still shifts the domain.
                found = findRec( project, &child, rel, wanted,
                                 onPath, depth + 1, below );
            } else {
                // A placement: audible only across its own span. This is what
                // makes "the arrangement is not being heard yet" an answer.
                const length_t dur = child.getDuration();
                if( rel < 0 || rel >= (offset_t) dur ) continue;
                found = findRec( project, &child, rel, wanted,
                                 onPath, depth + 1, below );
            }
            if( found ) { out = below; break; }     // first hit wins (note 1)
        }
    }

    onPath.remove( obj );
    return found;
}

}  // namespace detail

/**
 * Where `rootName` is being heard when the master locator is at `masterPos`,
 * and for how long that holds. An EMPTY name is the master itself — the
 * identity, unbounded.
 */
inline Run derivedRun( SProject *project, const QString &rootName,
                       offset_t masterPos )
{
    Run r;
    if( rootName.isEmpty() ) { r.sounding = true; r.pos = masterPos; return r; }
    if( !project ) return r;
    // check_root_resolution: master -- the master is the reference frame a named root's position is mapped FROM
    SObject *master = project->masterRoot();
    if( !master ) return r;
    QSet<const SObject *> onPath;
    Run found;
    if( detail::findRec( project, master, masterPos, rootName, onPath, 0,
                         found ) )
        r = found;
    return r;
}

/**
 * Where `rootName` is being heard when the master locator is at `masterPos`.
 * An EMPTY name is the master itself — the identity, which is why a master
 * tab pays nothing for any of this. `derivedRun` without the run.
 */
inline Position derivedPos( SProject *project, const QString &rootName,
                            offset_t masterPos )
{
    const Run run = derivedRun( project, rootName, masterPos );
    Position p;
    p.sounding = run.sounding;
    p.pos = run.pos;
    return p;
}

/**
 * ONE PASS of a recording into an arrangement (proposal 58 §2.2): a maximal
 * master interval [a, b) over which the arrangement is heard and the mapping
 * is CONTINUOUS. Any discontinuity ends it, whatever caused it — a loop's
 * wrap, the end of one placement and the start of another, a comp edge, the
 * master's own cycle (the caller hands one interval per master cycle pass).
 */
struct Visit {
    offset_t a = 0, b = 0;       ///< master frames, [a, b)
    offset_t pos = 0;            ///< the arrangement frame heard at `a`
    bool     unitRate = true;    ///< arrangement frame = pos + (m - a)
    bool     loops    = false;   ///< bounded by the loop of the window that
    offset_t regionA  = 0;       ///< holds the root; that window's span of
    offset_t regionB  = -1;      ///< the root (see Run)
};

namespace detail {

// Is `r` (seen at master `mb`) the continuation of `prev` (seen at `ma`)?
inline bool continues( const Run &prev, offset_t ma, const Run &r, offset_t mb )
{
    if( !r.sounding || r.unitRate != prev.unitRate ) return false;
    if( prev.unitRate ) return r.pos == prev.pos + ( mb - ma );
    // Under a stretch a frame of the master is not a frame of the root, so
    // only the DIRECTION can be checked: a wrap or a jump back is a new pass.
    return r.pos >= prev.pos;
}

}  // namespace detail

/**
 * The passes of `rootName` over master [m0, m1), found by WALKING, never by
 * asking a window where it breaks: `derivedRun` is evaluated every
 * `kVisitStep` frames, and where the mapping did not continue the break is
 * bisected to the exact frame. So every boundary is exact, whatever caused it
 * — a loop wrap (however many wraps fall inside one step, the position at
 * its end is not the continuation), a placement's end, a comp edge, an earlier-ordered sibling
 * that starts to win (decision 1).
 *
 * THE ONE THING IT CAN MISS: an excursion SHORTER than one step that returns
 * to the exact continuation of the mapping before the step ends (a second
 * placement of the same arrangement, earlier in child order, covering less
 * than 2048 frames = 43 ms at 48 kHz, at the very position the first one was
 * heard). Every wrap and every jump leaves the continuation, so only that
 * shape is invisible. Main thread, non-blocking, like everything else here.
 */
static const length_t kVisitStep = 2048;

inline QList<Visit> visits( SProject *project, const QString &rootName,
                            offset_t m0, offset_t m1 )
{
    QList<Visit> out;
    offset_t m = m0;
    while( m < m1 ) {
        Run r = derivedRun( project, rootName, m );
        if( !r.sounding ) {
            // Find where it is heard next: step, then bisect to the frame.
            offset_t lo = m, hi = std::min<offset_t>( m + kVisitStep, m1 );
            while( hi < m1 && !derivedRun( project, rootName, hi ).sounding ) {
                lo = hi;
                hi = std::min<offset_t>( hi + kVisitStep, m1 );
            }
            if( !derivedRun( project, rootName, hi ).sounding ) break;  // never
            while( hi - lo > 1 ) {
                const offset_t mid = lo + ( hi - lo ) / 2;
                if( derivedRun( project, rootName, mid ).sounding ) hi = mid;
                else lo = mid;
            }
            m = hi;
            continue;
        }
        Visit v;
        v.a = m;
        v.pos = r.pos;
        v.unitRate = r.unitRate;
        v.loops = r.loops;
        v.regionA = r.regionA;
        v.regionB = r.regionB;
        offset_t cur = m;
        // Grow the visit step by step while the mapping continues.
        for( ;; ) {
            // The LAST frame of the range is checked too: a step clipped to
            // the range's end used to be taken on trust, so a break inside
            // the final partial step was never seen -- a range ending just
            // past a loop's wrap came back as ONE visit. (Found by the growing
            // clip of an audio take, which asks this every tick for the few
            // frames since the last one.)
            if( cur >= m1 - 1 ) { cur = m1; break; }
            const offset_t next = std::min<offset_t>( cur + kVisitStep, m1 - 1 );
            const Run rn = derivedRun( project, rootName, next );
            if( detail::continues( r, cur, rn, next ) ) {
                cur = next;
                r = rn;
                continue;
            }
            // The break is in (cur, next]: bisect to the first frame that
            // does not continue.
            offset_t lo = cur, hi = next;
            while( hi - lo > 1 ) {
                const offset_t mid = lo + ( hi - lo ) / 2;
                if( detail::continues( r, cur,
                                       derivedRun( project, rootName, mid ),
                                       mid ) )
                    lo = mid;
                else
                    hi = mid;
            }
            cur = hi;
            break;
        }
        v.b = cur;
        out.append( v );
        m = cur;
    }
    return out;
}

/**
 * Does ANY placement reach `rootName` from the master — through child links
 * and window content alone (the walk `derivedPos` takes), never through a
 * sampler's asset link, which plays the asset but does not PLACE it. A root no
 * placement reaches can never be heard, so nothing can be recorded into it
 * (proposal 58 answer 10).
 */
inline bool reachable( SProject *project, const QString &rootName )
{
    if( !project ) return false;
    if( rootName.isEmpty() ) return true;
    // check_root_resolution: master -- the master is the reference frame a named root's placements are reached FROM
    SObject *master = project->masterRoot();
    SObject *root = project->arrangements().value( rootName, nullptr );
    if( !master || !root ) return false;
    QSet<const SObject *> seen;
    return sarrangements::detail::reachesRec( master, root, seen, nullptr );
}

}  // namespace splayhead

#endif  // SPLAYHEADMAP_H
