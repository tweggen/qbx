#ifndef SRECORDRANGE_H
#define SRECORDRANGE_H

#include "app/model/sproject.h"
#include "app/model/sprojectprops.h"
#include "tw/graph/tw303aenv.h"   // offset_t

#include <QString>
#include <QStringList>

/**
 * WHAT THE PROJECT'S ONE RANGE MEANS TO A RECORDING (QBX-174), in one place,
 * for the two recorders and for the transport that shows the answer.
 *
 * The project has ONE marker pair (`RangeStart`/`RangeEnd`/`RangeValid`) and
 * two flags beside it, `Cycle` and `Punch`. The author's table (2026-12-02):
 *
 *   Cycle on,  valid range              -> LOOP: one take per pass, whatever
 *                                          Punch says. Cycle wins, and the
 *                                          transport shows Punch overridden.
 *   Cycle off, Punch on, valid range    -> PUNCH: record only inside it.
 *   anything else                       -> NONE: record normally.
 *
 * Before QBX-174 there was no Punch flag and a valid range with Cycle off
 * punched by itself, so a range set for a render or a selection silently
 * turned the next take into a punch. Punch is now an explicit opt-in.
 *
 * A VALID RANGE is the one the recorders have always read: `RangeValid` true
 * AND `RangeEnd > RangeStart`, both from the PROPERTIES. Since QBX-350 it is
 * also exactly the range the arranger draws: the view shows what the
 * properties hold and nothing else (`SMVActualView::loadRangeFromProject`),
 * and a NEW project's bars 5-9 are STORED when it is created
 * (`srangeseed::seedInto`, app/model/srangeseed.h). Before that, a project
 * with no stored range had a range only the view believed in.
 *
 * `SAudioRecorder` and `SMidiRecorder` both ask `resolve()`, because one press
 * drives both and they may not disagree about what the markers mean; the
 * transport's readout asks the SAME function and shows `label()`, so what the
 * transport says is what the next press will do.
 *
 * Main thread only (it reads the project's property map).
 */
namespace srecrange {

enum class Reading { None, Loop, Punch };

struct Answer {
    Reading  reading = Reading::None;
    offset_t in  = 0;        ///< the range, when `reading` is not None
    offset_t out = 0;
    bool cycle = false;      ///< the Cycle flag as set
    bool punch = false;      ///< the Punch flag as set
    bool validRange = false; ///< RangeValid and out > in

    /// Punch is on, but Cycle is on too and the range is the loop.
    bool punchOverridden() const { return punch && reading == Reading::Loop; }
    /// Punch is on, but there is no valid range to punch: recording is normal.
    bool punchWithoutRange() const { return punch && !validRange; }
};

/** Does a project that never set Punch punch? No: it is an opt-in, and every
 *  project saved before QBX-174 loads with it off. */
inline bool punchDefault() { return false; }

inline Answer resolve( const SProject *p )
{
    Answer a;
    if( !p ) return a;
    a.cycle = p->prop( SProjectProps::Cycle, false ).toBool();
    a.punch = p->prop( SProjectProps::Punch, punchDefault() ).toBool();
    const offset_t in  = (offset_t) p->prop( SProjectProps::RangeStart,
                                             (qulonglong) 0 ).toULongLong();
    const offset_t out = (offset_t) p->prop( SProjectProps::RangeEnd,
                                             (qulonglong) 0 ).toULongLong();
    a.validRange = p->prop( SProjectProps::RangeValid, false ).toBool()
                   && out > in;
    if( !a.validRange ) return a;
    a.in  = in;
    a.out = out;
    if( a.cycle )      a.reading = Reading::Loop;    // cycle wins over punch
    else if( a.punch ) a.reading = Reading::Punch;
    return a;
}

/**
 * The transport's wording for an answer: what the range MEANS, not where it
 * is (the selection label beside it says where). Empty when the range means
 * nothing to a recording and nothing is armed to be explained.
 */
inline QString label( const Answer &a )
{
    switch( a.reading ) {
    case Reading::Loop:
        return a.punchOverridden()
            ? QStringLiteral( "Range: loop (punch overridden by cycle)" )
            : QStringLiteral( "Range: loop" );
    case Reading::Punch:
        return QStringLiteral( "Range: punch in/out" );
    case Reading::None:
    default:
        break;
    }
    // Punch is on and would do nothing: say so, or the button reads as armed.
    if( a.punchWithoutRange() ) return QStringLiteral( "Punch: no range set" );
    return QString();
}

/**
 * Every text label() can return but the empty one (QBX-364): the transport
 * readout reserves the widest of them, so the label beside the selection
 * holds one width whatever the range means. A wording added to label() goes
 * here too, in the same commit, or its width is not reserved.
 */
inline QStringList allLabels()
{
    return { QStringLiteral( "Range: loop" ),
             QStringLiteral( "Range: loop (punch overridden by cycle)" ),
             QStringLiteral( "Range: punch in/out" ),
             QStringLiteral( "Punch: no range set" ) };
}

}  // namespace srecrange

#endif // SRECORDRANGE_H
