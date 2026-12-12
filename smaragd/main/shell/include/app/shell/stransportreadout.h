#ifndef _STRANSPORTREADOUT_H_
#define _STRANSPORTREADOUT_H_

#include <QString>
#include <QWidget>

#include "tw/graph/tw303aenv.h"   // offset_t

class QLabel;
class twTempoMap;

/**
 * STransportReadout - the transport toolbar's POSITION and TIME SELECTION
 * readout (QBX-215): where the playhead is, and the range the arranger's ruler
 * shows as start - end (length).
 *
 * A dumb display. SMainWindow gathers the state - the locator, the ACTIVE
 * arranger's range (which may be a default the arranger made up rather than a
 * stored property, so it is read from the view and not from SProjectProps),
 * the project's tempo map and the ruler mode - and hands it to setState(). The
 * widget only formats, and only touches a label whose text changed: the
 * playhead moves it thirty times a second.
 *
 * THE WIDTH DOES NOT FOLLOW THE POSITION. The digits are fixed-width AND the
 * position label reserves the width of the longest reading it can show, because
 * the first alone does not stop the LABEL from resizing when the bar number
 * gains a digit -- which slid the tempo box, the master meter, the latency
 * readout and every toolbar sharing the row. See the constructor. Since
 * QBX-364 the selection label reserves its widest reading too, and the
 * range-reading label a fixed width, so nothing the readout shows moves the
 * row (the author: every member of that row keeps a constant width).
 *
 * Positions are formatted the way the ruler shows them: "bars" mode as
 * bar.beat.tick (1-based bar and beat, ticks within the beat), "time" mode as
 * m:ss.mmm. A length is the same in 0-based form ("4.0.000" is four bars).
 * Bars go through the project's twTempoMap and nothing else - frames to ticks
 * EXACTLY, then the NEAREST tick, because a range snapped to a bar line sits
 * on a whole frame while the bar line itself, at most tempi, does not: a
 * floor would read bar 5 as 4.4.959.
 *
 * WHAT THE RANGE MEANS (QBX-174) is a third label beside the selection: the
 * range's READING for the next take -- `Range: loop`, `Range: loop (punch
 * overridden by cycle)`, `Range: punch in/out`, `Punch: no range set`, or
 * nothing. The selection label says WHERE the range is; this one says what a
 * press will do with it. SMainWindow fills it from `srecrange::label()` over
 * `srecrange::resolve()`, the function both recorders call, so the widget
 * stays dumb and cannot disagree with them.
 */
class STransportReadout : public QWidget
{
    Q_OBJECT
public:
    explicit STransportReadout( QWidget *parent = nullptr );

    void setState( offset_t position, bool hasRange, offset_t rangeStart,
                   offset_t rangeEnd, const twTempoMap &map, int sampleRate,
                   bool barsMode );
    /** The range's reading as the transport says it; empty hides the label. */
    void setRangeRole( const QString &text );

    /** The test face: `pos=<shown>|sel=<shown>|mode=<bars|time>`, built
     *  from the labels' own text, so what is asserted is what is shown;
     *  then `|selFrames=<start>-<end>` (or `-`), the range's raw frames as
     *  last shown, which no label can carry and an exactness claim needs
     *  (QBX-212); then `|posPinned=<0|1>`, true while the position's own hint
     *  fits the reserved width -- i.e. while the playhead cannot move anything
     *  right of the readout; then `|rangeRole=<text>` (QBX-174), the
     *  range-reading label's own text, or `-` while it is empty. Fields are
     *  APPENDED, never inserted. */
    QString describe() const;
    /** QBX-364: then `|selPinned=<0|1>|rolePinned=<0|1>`, appended: the
     *  selection label's hint fits the width it reserved (four bar digits,
     *  like the position), and the range-reading label has a FIXED width
     *  (the widest srecrange::allLabels() text) and stays in the row while
     *  empty. widthPinned() is all three: nothing this widget shows can move
     *  anything right of it. */
    bool widthPinned() const;
    /** The position frame the last setState() showed (proposal 60 M11: the
     *  DRAWN playhead, SApplication::drawnPlayheadPos(); shell inv. 6). */
    offset_t positionFrames() const { return position_; }

    // The formatting, exposed for setState() and for anyone else that must
    // spell a position the way the ruler does.
    static QString formatPosition( offset_t frame, const twTempoMap &map,
                                   int sampleRate, bool barsMode );
    static QString formatLength( offset_t frames, const twTempoMap &map,
                                 int sampleRate, bool barsMode );

private:
    bool posPinned_() const;
    bool selPinned_() const;
    bool rolePinned_() const;

    QLabel *pos_  = nullptr;
    QLabel *sel_  = nullptr;
    QLabel *role_ = nullptr;
    bool    bars_ = true;
    QString selFrames_ = QStringLiteral( "-" );
    offset_t position_ = 0;
};

#endif // _STRANSPORTREADOUT_H_
