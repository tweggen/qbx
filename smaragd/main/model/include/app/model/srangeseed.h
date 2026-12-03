#ifndef _SRANGESEED_H_
#define _SRANGESEED_H_

#include "app/model/sproject.h"
#include "app/model/sprojectprops.h"
#include "tw/core/twdomains.h"
#include "tw/core/twfraction.h"

#include <QtGlobal>
#include <cstdint>

/**
 * THE RANGE A BRAND-NEW PROJECT STARTS WITH (QBX-350): four bars from the
 * start of bar 5, STORED in the project's range properties.
 *
 * The author's decisions, in order. QBX-236 (2026-11-10): a new project starts
 * with a four-bar range at bar 5, something to grab rather than an empty
 * ruler. QBX-350 (2026-12-03): the range the ruler draws must be a range
 * STORED in `SProjectProps::RangeStart/RangeEnd/RangeValid`, because that is
 * what the recorders, the cycle, the transport readout, Home/End and the
 * render dialog's time selection read -- and the author chose to seed a real
 * bars 5-9 range rather than draw none, accepting that a new project's Home
 * goes to bar 5, End to bar 9, and File > Render's time selection is bars 5-9.
 *
 * Before QBX-350 the default was "invented" by the arranger view
 * (`SMVActualView::loadRangeFromProject`) and never stored -- and it was not
 * even bars 5-9: the view computed it from a time-grid spec its owner had not
 * set yet, so it was an EMPTY range at 0 that only the view believed in
 * (QBX-288). The view now shows exactly what the properties hold.
 *
 * WHY A SEED AND NOT `SProjectProps::defaults()`. The range is AUDIBLE (cycle
 * loops it, punch records into it, a render renders it), and `properties_`
 * starts from defaults() and every load starts again from them (QBX-169), so a
 * range there would be what every file that lacks the keys reads. Worse,
 * defaults() is serialised wholesale, so every project saved since the range
 * was persisted carries `rangeValid=false` -- the keys cannot even tell "never
 * set" from "cleared". So, the record-mode and auto-fade rule
 * (srecordmodeseed.h, sautofadeseed.h): written ONLY where a project is
 * CREATED -- `SMainWindow::fileNew()` and the `close-project` verb's fresh
 * project -- never after a load. An old project saved with `rangeValid=false`
 * loads with no range, as it always did in effect.
 *
 * It lives in `model`, not beside those two seeds in `shell`, because it reads
 * nothing but the project: they sit in shell only because they read the
 * user's INI, which model may not see.
 *
 * The scripted `setup project="new"` of a .qxa does NOT seed, like the other
 * seeds: the runner builds its SProject directly, so every case that predates
 * QBX-350 still starts with no range. `close-project` builds through the real
 * new-project path and is how a case reaches this seed
 * (`range_seed_new_project.qxa`).
 *
 * Writing it neither dirties the project nor takes an undo step: it is a plain
 * `setProp` on a project nobody has bound yet, and "dirty" is the undo
 * stack's clean bit.
 */
namespace srangeseed {

/// The first bar of the seeded range, 1-based, and its length in bars.
inline constexpr int kFirstBar = 5;
inline constexpr int kBars     = 4;

/** The seeded range on `p`'s tempo map, in frames at `p`'s rate. Each end is
 *  the NEAREST frame to its bar line, the rounding the arranger uses when a
 *  tempo change re-derives a range from its ticks (QBX-212), so a range seeded
 *  here and one the view moves agree to the frame. */
inline void rangeFrames( const SProject &p, qulonglong &start, qulonglong &end )
{
    const int64_t bar = p.tempoMap().barTicks();
    const Fraction half( (int64_t) 1, (int64_t) 2 );
    auto frameOfBarLine = [&]( int64_t barIndex0 ) {
        const int64_t f = ( p.tempoMap().ticksToFrames(
                                TickPos( barIndex0 * bar ), p.getSRate() )
                            + half ).floorToInt();
        return (qulonglong) ( f < 0 ? 0 : f );
    };
    start = frameOfBarLine( kFirstBar - 1 );
    end   = frameOfBarLine( kFirstBar - 1 + kBars );
}

/** Store the seeded range on a FRESH project. Never call it after a load. */
inline void seedInto( SProject *p )
{
    if( !p ) return;
    qulonglong start = 0, end = 0;
    rangeFrames( *p, start, end );
    // The bounds before the flag, so anything that hears RangeValid change
    // reads a range that is already whole.
    p->setProp( SProjectProps::RangeStart, start );
    p->setProp( SProjectProps::RangeEnd,   end );
    p->setProp( SProjectProps::RangeValid, true );
}

}  // namespace srangeseed

#endif // _SRANGESEED_H_
