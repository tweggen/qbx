#ifndef SASSERTENVELOPEACTION_H
#define SASSERTENVELOPEACTION_H

#include "app/actions/saction.h"
#include "app/model/sobjectpath.h"

/**
 * `assert-envelope` - THE one way a script reads a DRAWN envelope
 * (proposal 39 M1, AC M1.5).
 *
 * It collects the probes through the object's own INLINE RENDERER
 * (SObjectRenderer::collectEnvelope), which is the same walk the arranger
 * paints: the same clip->source map, the same slip offset, the same loop
 * tiling, the same take delegation. A verb that read SObject::getPreview()
 * directly would be a second implementation of all of that, free to agree with
 * itself while disagreeing with every pixel on screen.
 *
 * It goes out through SMainWindow for the usual reason - testkit may not
 * include app/timeline (testkit CONTRACT inv. 5) - but note that it needs
 * NEITHER an arranger NOR a painter: a collect is expressed on a TIME WINDOW
 * (SEnvelopeWindow), so nothing here constructs a QPainter it would then
 * ignore.
 *
 * XML format:
 *   <assert-envelope clip="0,0" start="0" length="192000" width="64"
 *                    column="10" min="-90" max="90" tolerance="2"/>
 *   <assert-envelope clip="0,0" start="0" length="192000" snapshot="before"/>
 *   <assert-envelope clip="0,0" start="0" length="192000" compareTo="before"/>
 *   <assert-envelope mode="childSum" trackPath="0" start="0" length="192000"
 *                    width="64" column="10" min="-60" max="60"/>
 *
 * Parameters:
 * - clip:       index-path to the clip's SLink (the spelling slip-clip and
 *               assert-clip-channels use)
 * - mode:       "clip" (default) reads ONE clip's own probes through its
 *               renderer; "childSum" reads the FOLDER-SUM OVERLAY of the track
 *               at `trackPath` - STrack::collectChildSumEnvelope(), the exact
 *               call STrackRendererInline::draw() makes to paint it. Any other
 *               value is REJECTED rather than silently treated as clip.
 * - trackPath:  index-path to a LANE (childSum mode only), the spelling
 *               set-track-volume and assert-track-head use
 * - start,
 *   length:     the TIMELINE window, in frames
 * - width:      number of probe columns (default 64)
 * - column:     which column to check against min/max (-1 = no value check)
 * - min, max:   expected signed envelope edges of that column, in the preview's
 *               own [-128,127] units
 * - tolerance:  allowed |difference| per edge (default 0 - the probes are
 *               integers, so exactness is the normal expectation)
 * - take:       read ONE TAKE of a take column instead of the clip's own
 *               envelope - `SObjectRenderer::collectTakeEnvelope`, the exact
 *               call a TAKE LANE makes. -1 (the default) keeps meaning "the
 *               audible one", which on a column is the COMP RESULT.
 *
 *               IT IS WHAT TELLS THE TWO PICTURES APART (plan 53 §4.4). Since
 *               A0b the compact clip draws the comp result while a take lane
 *               draws one take over ITS EXTENT, so a verb that could only read
 *               the first could not gate the second - and the two disagree
 *               exactly where a take is partial, which is the whole subject.
 *               Clip mode is unaffected: on every renderer that is not a take
 *               column, and for -1, the call forwards to `collectEnvelope`.
 * - expectEmpty: "true" asserts the collect produced NOTHING - it returned
 *               false, or every probe is zero. An event clip is the intended
 *               case; a folder with no material is M3's.
 * - snapshot:   store the whole probe array under this name
 * - compareTo:  assert the array just collected is BYTE-IDENTICAL to the one
 *               stored under this name, reporting the first differing column
 *               and both values
 *
 * THE snapshot/compareTo PAIR IS THE POINT. It is what lets M2 assert "moving
 * the fader did not move one byte of the waveform" without hard-coding a single
 * expected probe - the arrays are compared to each other, so the assertion
 * survives any change to the fixture, the preview geometry or the quantisation.
 *
 * The snapshot table is process-global and lives for the run: one .qxa script
 * per process, so a name set by one action is visible to every later one and to
 * nothing else.
 */
class SAssertEnvelopeAction : public SAction
{
public:
    SAssertEnvelopeAction() = default;

    QString name() const override { return QStringLiteral( "assert-envelope" ); }
    QStringList knownAttributes() const override
    {
        return { QStringLiteral( "clip" ),      QStringLiteral( "mode" ),
                 QStringLiteral( "start" ),     QStringLiteral( "length" ),
                 QStringLiteral( "width" ),     QStringLiteral( "column" ),
                 QStringLiteral( "min" ),       QStringLiteral( "max" ),
                 QStringLiteral( "tolerance" ), QStringLiteral( "expectEmpty" ),
                 QStringLiteral( "snapshot" ),  QStringLiteral( "compareTo" ),
                 QStringLiteral( "trackPath" ), QStringLiteral( "take" ) };
    }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString  clipPath_;
    QString  trackPath_;
    QString  mode_        = QStringLiteral( "clip" );
    int64_t  start_       = 0;
    int64_t  length_      = 0;
    int      width_       = 64;
    int      column_      = -1;
    int      min_         = 0;
    int      max_         = 0;
    int      tolerance_   = 0;
    bool     expectEmpty_ = false;
    QString  snapshot_;
    QString  compareTo_;
    int      take_        = -1;
};

/**
 * `assert-lane-overlay` - the PIXEL gate on the folder-sum overlay
 * (proposal 39 M3, AC M3.10).
 *
 * assert-envelope proves the NUMBERS; this proves they reached the screen, and
 * in the right colour. It grabs the real arranger canvas off screen
 * (SMainWindow::grabArrangerLanes' machinery), finds the named lane's own band
 * - inside the two separator lines the canvas draws - and classifies every
 * pixel in it against two references:
 *
 *   the LANE FILL   (STrackRendererInline::laneFillColor, i.e. what the
 *                    renderer itself would fill with, never a guess read off
 *                    the image), and
 *   the CLIP BODY   (QColor(160,160,160), the grey a clip is drawn in).
 *
 * An OVERLAY pixel is one strictly LIGHTER than the fill and strictly DARKER
 * than the clip body - which is design D4's relation, stated as a measurement.
 * Draw the overlay darker than the lane, or as light as a clip, and the count
 * goes to zero and this fails; the two wrong directions are counted separately
 * (`darkerThanFill`, `lighterThanClip`) so the failure says which way it went.
 *
 * This closes part of the gap CLAUDE.md records - the `screenshot` verb grabs
 * a root window that is blank under QT_QPA_PLATFORM=offscreen, so before this
 * nothing gated the arranger CANVAS's paint at all.
 *
 * Run it with the time grid OFF (`grid-disable`): a grid line crosses every
 * lane and would land in the histogram as chrome.
 *
 * XML format:
 *   <assert-lane-overlay trackPath="0" grabWidth="900" grabHeight="300"
 *                        minPixels="200" grabPng="folder.png"/>
 *   <assert-lane-overlay trackPath="1" expectOverlay="false"/>
 *
 * Parameters:
 * - trackPath:     index-path to the lane (default "0")
 * - expectOverlay: "true" (default) requires overlay pixels; "false" requires
 *                  NONE, which is how a non-folder lane is gated
 * - minPixels:     how many overlay pixels are enough (default 1). A waveform
 *                  over material fills hundreds; one is the honest floor for
 *                  "it drew"
 * - grabWidth,
 *   grabHeight:    the canvas size to grab at (0 = whatever the hidden layout
 *                  gave it, which is not a picture of anything - pass them)
 * - grabPng:       also save the grab under this name in the test output dir.
 *                  Coverage, never an oracle
 * - contains:      optional substring of the report line, for a claim this
 *                  verb has no dedicated attribute for
 * - bandOnly:       "false" (default) scans the WHOLE lane strip, exactly as
 *                  before proposal 40 M2 — every existing caller is
 *                  byte-for-byte unaffected. "true" restricts the y-scan to
 *                  the BOTTOM `max(2, laneHeight/5)` rows only — the exact
 *                  same integer formula, over the exact same rect
 *                  (laneTop()+1 .. +laneHeight()-2), that
 *                  STrackRendererInline::drawFeelFlowBand uses for its own
 *                  band (proposal 40 M2).
 * - maxPixels:     ceiling for the "expectOverlay=false" case, default -1
 *                  (unset, meaning the ceiling is exactly 0 -- the ORIGINAL
 *                  behaviour, unchanged for every existing caller). Added
 *                  alongside `bandOnly` for the same reason: a lane holding
 *                  a CLIP is not a clean background for this verb even
 *                  OUTSIDE any real overlay. Measured on a real fixture, a
 *                  freshly-added, never-analyzed clip already contributes
 *                  ~1100-1200 pixels in the "strictly between fill and clip
 *                  body" luminance range -- the clip's own waveform paint
 *                  (its anti-aliased line edges), present EVEN WHEN
 *                  `bandOnly="true"` scopes the scan to the exact rows a
 *                  feel-flow band would occupy, because a waveform's peaks
 *                  and troughs reach the bottom of the clip rect as often
 *                  as the top. folder_sum_preview.qxa's own "NOT gated" note
 *                  names the same hazard and works around it by using only
 *                  CLIP-FREE lanes for its expectOverlay="false" controls;
 *                  proposal 40's feature cannot do that, because its entire
 *                  subject IS a clip-covered lane. `maxPixels` lets a case
 *                  state the intrinsic noise floor explicitly (measured,
 *                  with margin) rather than pretending the classifier can
 *                  reach a literal zero over real waveform content, while
 *                  still catching a genuine leak of feel-flow band pixels
 *                  (measured: ~1100 baseline noise vs ~8800 when the band is
 *                  actually fresh -- an 8x gap, nowhere near the ceiling).
 * - minLutPixels,
 *   maxLutPixels:  proposal 40 M2 palette follow-up (2026-08-21). BAND MODE
 *                  ONLY (`bandOnly="true"`) -- unset (-1, default) makes
 *                  neither check run, so every pre-existing case (which never
 *                  sets these) is byte-unaffected. Where `overlayPixels` above
 *                  counts a LUMINANCE RELATION (a soft, mixture-tolerant
 *                  measure that predates the palette and still applies to the
 *                  M3 folder-sum overlay's own derived tint),
 *                  `lutPixels` — reported by describeLaneOverlay and checked
 *                  here — counts EXACT membership in
 *                  STrackRendererInline::feelFlowPalette(), the one
 *                  authoritative 24-entry LUT the opaque band paints from.
 *                  Because the paint is fully opaque (no compositing, no
 *                  partial alpha), an exact-RGB match is a SOUND classifier
 *                  with no noise floor to name — unlike `maxPixels` above,
 *                  `maxLutPixels="0"` over a stale/absent band is a genuine
 *                  ZERO, not a measured floor with margin. `minLutPixels` is
 *                  the positive-case floor (how many band pixels must have
 *                  landed on a palette entry); `maxLutPixels` is the
 *                  negative-case ceiling (how many are tolerated when nothing
 *                  should have painted).
 * - minLutSpread:  optional, default -1 (unset, no check). BAND MODE ONLY.
 *                  Requires `lutIndexMax - lutIndexMin >= minLutSpread` from
 *                  the same report, i.e. that AT LEAST `minLutSpread + 1`
 *                  distinct palette indices were observed in the band —
 *                  the ramp is not flat. `describeLaneOverlay`'s report
 *                  carries `lutIndexMin=`/`lutIndexMax=` (both -1 when
 *                  `lutPixels` is 0) so a case can also read them via
 *                  `contains=` for a specific value.
 * - minLutIndexMin,
 *   maxLutSpread:  proposal 40 M3b (the metric lab), optional, default -1
 *                  (unset, no check). BAND MODE ONLY, strictly additive like
 *                  the other LUT attributes. `minLutIndexMin` requires
 *                  `lutIndexMin >= minLutIndexMin` -- the DIRECTIONAL
 *                  assertion the band-metric switch needs (e.g. a low-jitter
 *                  fixture's `sigma` metric must sit in the green half of
 *                  the ramp, so its lowest observed index is bounded from
 *                  below, where compliance legitimately reaches 0).
 *                  `maxLutSpread` is `minLutSpread`'s ceiling twin:
 *                  `lutIndexMax - lutIndexMin <= maxLutSpread` (a
 *                  near-uniform metric's ramp is NARROW where compliance's
 *                  spans all 24 steps). Both are checked only when
 *                  `lutPixels > 0` -- an empty band has no indices to bound.
 */
class SAssertLaneOverlayAction : public SAction
{
public:
    SAssertLaneOverlayAction() = default;

    QString name() const override { return QStringLiteral( "assert-lane-overlay" ); }
    QStringList knownAttributes() const override
    {
        return { QStringLiteral( "trackPath" ),  QStringLiteral( "expectOverlay" ),
                 QStringLiteral( "minPixels" ),  QStringLiteral( "grabWidth" ),
                 QStringLiteral( "grabHeight" ), QStringLiteral( "grabPng" ),
                 QStringLiteral( "contains" ),   QStringLiteral( "bandOnly" ),
                 QStringLiteral( "maxPixels" ),  QStringLiteral( "minLutPixels" ),
                 QStringLiteral( "maxLutPixels" ), QStringLiteral( "minLutSpread" ),
                 QStringLiteral( "minLutIndexMin" ), QStringLiteral( "maxLutSpread" ) };
    }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString trackPath_     = QStringLiteral( "0" );
    bool    expectOverlay_ = true;
    int     minPixels_     = 1;
    int     grabWidth_     = 0;
    int     grabHeight_    = 0;
    QString grabPng_;
    QString contains_;
    bool    bandOnly_      = false;
    int     maxPixels_     = -1;   // -1 = unset -> ceiling is exactly 0 (old behaviour)
    int     minLutPixels_  = -1;   // -1 = unset -> no floor check (band mode only)
    int     maxLutPixels_  = -1;   // -1 = unset -> no ceiling check (band mode only)
    int     minLutSpread_  = -1;   // -1 = unset -> no distinct-index-spread check
    int     minLutIndexMin_ = -1;  // -1 = unset -> no lower bound on lutIndexMin (M3b)
    int     maxLutSpread_   = -1;  // -1 = unset -> no spread ceiling (M3b)
};

/**
 * assert-take-lane -- the PIXEL gate on ONE take row of the arranger canvas.
 *
 * A take lane must show its take AT THE POSITION IT PLAYS, which is a claim
 * about where material lands on screen and therefore only gateable on pixels:
 * everything a script can reach through collectEnvelope sits BELOW the paint
 * (proposal 39 M2, proposal 41 M5, both found the hard way).
 *
 * Percentages are of the CLIP's own pixel span, so the assertions are
 * zoom-independent. Every check is opt-in (-1 = unset).
 */
class SAssertTakeLaneAction : public SAction
{
public:
    SAssertTakeLaneAction() = default;

    QString name() const override { return QStringLiteral( "assert-take-lane" ); }
    QStringList knownAttributes() const override
    {
        return { QStringLiteral( "trackPath" ),   QStringLiteral( "takeRow" ),
                 QStringLiteral( "grabWidth" ),   QStringLiteral( "grabHeight" ),
                 QStringLiteral( "grabPng" ),     QStringLiteral( "contains" ),
                 QStringLiteral( "minGapCols" ),  QStringLiteral( "maxGapCols" ),
                 QStringLiteral( "gapRuns" ),
                 QStringLiteral( "firstGapStartPct" ),
                 QStringLiteral( "firstGapEndPct" ),
                 QStringLiteral( "pctTolerance" ),
                 QStringLiteral( "minWaveMeanPct" ),
                 QStringLiteral( "maxWaveMeanPct" ),
                 QStringLiteral( "spanFirst" ),   QStringLiteral( "spanLast" ),
                 QStringLiteral( "spanTolerance" ),
                 QStringLiteral( "cutMarkRuns" ),
                 QStringLiteral( "minCutMarkCols" ),
                 QStringLiteral( "cutMarkPcts" ),
                 QStringLiteral( "minCutMarkHeightPct" ),
                 QStringLiteral( "maxCutMarkHeightPct" ),
                 QStringLiteral( "cutMarkWidths" ),
                 QStringLiteral( "widthTolerance" ) };
    }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString trackPath_        = QStringLiteral( "0" );
    int     takeRow_          = 0;
    int     grabWidth_        = 0;
    int     grabHeight_       = 0;
    QString grabPng_;
    QString contains_;
    int     minGapCols_       = -1;
    int     maxGapCols_       = -1;
    int     gapRuns_          = -1;
    int     firstGapStartPct_ = -1;
    int     firstGapEndPct_   = -1;
    int     pctTolerance_     = 3;
    int     minWaveMeanPct_   = -1;
    int     maxWaveMeanPct_   = -1;
    // THE CUT MARKS (plan 53 §4.4 / QBX-157). `cutMarkRuns_` is EXACT, because
    // the number of cuts in a column is a closed fact and a floor would let a
    // mark go missing; `cutMarkPcts_` is the ordered list of where they are, in
    // per cent of the clip's own span, compared with `pctTolerance_`.
    int     cutMarkRuns_      = -1;
    int     minCutMarkCols_   = -1;
    QString cutMarkPcts_;
    // How TALL the tallest mark is, in per cent of the measured band. The pair
    // exists because the mark being two short TICKS rather than one full-height
    // line is a decision the pixel classifiers depend on (plan 53 §4.4
    // correction (j)) and nothing else here can see: a full-height mark at a
    // column edge only moves `spanLast` one column in, which takes the mark
    // back out of the span and leaves every other number untouched.
    int     minCutMarkHeightPct_ = -1;
    // HOW WIDE each mark is, in columns and in x order (QBX-196): a crossfade
    // draws a BAND as wide as the fade the audio applies, a hard cut a line.
    // Compared entry by entry with `widthTolerance_`; the NUMBER of entries
    // must match exactly, like `cutMarkPcts_`.
    QString cutMarkWidths_;
    int     widthTolerance_   = 1;
    int     maxCutMarkHeightPct_ = -1;
    int     spanFirst_        = -1;
    int     spanLast_         = -1;
    int     spanTolerance_    = 2;
};

#endif // SASSERTENVELOPEACTION_H
