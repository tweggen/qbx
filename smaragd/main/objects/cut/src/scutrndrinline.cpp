
#include <stdio.h>
#include <cmath>
#include <qpainter.h>
#include <qobject.h>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QHash>

#include "app/model/slink.h"
#include "app/model/sautomationlane.h"
#include "app/model/sproject.h"
#include "app/objects/cut/scut.h"
#include "app/objects/cut/scutrndrinline.h"
#include "app/objects/wave/splainwave.h"
#include "app/objects/wave/swaveformdraw.h"

namespace {

// ---------------------------------------------------------------------------
// The cut's two DOMAIN MAPS and its loop TILING, spelled once (proposal 39 M1).
//
// draw() and collectEnvelope() are the same walk with two different terminals,
// so every piece of arithmetic between the pixel and the source sample lives
// here and is called by both. A second copy in the collect would be a second
// implementation of the stretch/warp map and the tiling, free to disagree with
// what is on screen — which is exactly the failure the collect seam exists to
// make impossible.
// ---------------------------------------------------------------------------

// clip-relative position -> SOURCE time, through the SHARED clip->source map
// (the one playback derives its window from, proposal 18 Phase 4; piecewise
// when warp anchors exist). The wave renderer subtracts lk.getStartTime()
// again, so clipStart is added back here.
offset_t cutSourceTimeOf( const SCut &cut, offset_t clipStart, int64_t rel )
{
    if( rel < 0 ) rel = 0;
    return clipStart + (offset_t) cut.clipToSource( Fraction( rel ) ).floorToInt();
}

// The same map for a pixel inside ONE loop repetition: the segment is segLen
// samples of grain OUTPUT starting at segLeftX pixels, so the position inside
// the repetition is the pixel ramp scaled by segLen/segWpx.
offset_t loopSegSourceTimeOf( const SCut &cut, offset_t clipStart,
                              double segLeftX, double segWpx, length_t segLen,
                              int x )
{
    double rel = ( (double) x - segLeftX ) * (double) segLen / segWpx;
    if( rel < 0 ) rel = 0;
    return cutSourceTimeOf( cut, clipStart, (int64_t) rel );
}

// A cut whose content has no random source is a CONTAINER capture (a live asset
// over a track or the mixer) - unless the content is not audio at all, which is
// the case proposal 37 added: an event object also answers null here, and
// drawing its "rendered output" would be a waveform of silence. Ask what the
// material IS (contentKind) before asking how it is read, so the heuristic
// cannot mistake a second content kind for an asset.
bool cutIsContainer( SCut &cut )
{
    SObject &content = cut.getContent();
    return content.contentKind() == SContentKind::Audio
        && !content.getRandomSource();
}

// Walk the loop tiles across a pixel span. `fn( segLeftX, segRightX, segWpx,
// isx, iex )` receives one repetition's UNCLIPPED left/right edge (which is
// what the segment's own time map is anchored on) and the CLIPPED integer pixel
// span it actually covers. ta/tb are the times at xa and xa+width, i.e. exactly
// the two probes an SEnvelopeWindow carries — so a collect can walk the same
// tiles with a virtual origin of 0 (the geometry is relative, and flooring a
// double offset by an integer origin is the same either way).
template <typename F>
void forEachLoopTile( offset_t clipStart, length_t segLen,
                      int xa, int width, offset_t ta, offset_t tb, F &&fn )
{
    if( width < 1 ) width = 1;
    const int xb = xa + width;
    // Pixels-per-sample from two probe points of the parent (timeline) mapping.
    double spp = ( (double) tb - (double) ta ) / (double)( xb - xa );
    if( spp <= 0.0 ) spp = 1.0;
    const double clipLeftX = (double) xa + ( (double) clipStart - (double) ta ) / spp;
    double segWpx = (double) segLen / spp;
    if( segWpx < 1.0 ) segWpx = 1.0;

    const int right = xa + width;
    int k = 0;
    if( clipLeftX < (double) xa )
        k = (int)( ( (double) xa - clipLeftX ) / segWpx );
    for( ; ; k++ ) {
        const double sx = clipLeftX + (double) k * segWpx;
        if( sx >= (double) right ) break;
        const double ex = sx + segWpx;
        const int isx = (int)( sx > (double) xa ? sx : (double) xa );
        const int iex = (int)( ex < (double) right ? ex : (double) right );
        if( iex <= isx ) continue;
        fn( sx, ex, segWpx, isx, iex );
    }
}

}  // namespace

namespace {
// A render context that maps one loop-repetition's pixel span onto the content's
// raw SOURCE samples. The loop segment is loopLength samples of grain OUTPUT
// starting at startOffset (both in the stretched OUTPUT domain, like the rest of
// the cut window), but the content waveform is indexed in the SOURCE domain — so
// the output position (startOffset + per-pixel ramp) is divided by the stretch
// factor, exactly as the non-loop InlineRenderContext::getTimeOf() does. Without
// this a stretched, looped clip reads the wrong source range (and on a clip
// slipped far into the sample, past the content end -> a flat zero waveform). The
// wave renderer subtracts lk.getStartTime() from getTimeOf(), so clipStart is
// added back here.
class LoopSegmentContext : public SRenderContext {
public:
    LoopSegmentContext( QPainter &p, offset_t clipStart,
                        const SCut &cut,
                        double segLeftX, double segWpx, length_t segLen )
        : SRenderContext( p ), clipStart_( clipStart ),
          cut_( cut ),
          segLeftX_( segLeftX ), segWpx_( segWpx ), segLen_( segLen ) {}
    virtual offset_t getTimeOf( int x ) const {
        // rel is the position inside this repetition; the SHARED clip->source
        // map (the one playback derives its window from, proposal 18 Phase 4)
        // yields the source sample the waveform is read from. Pixels quantize
        // rel; the map itself is exact. W1: map-aware conversion (piecewise
        // when warp anchors exist). ONE spelling, shared with the collect.
        return loopSegSourceTimeOf( cut_, clipStart_, segLeftX_, segWpx_,
                                    segLen_, x );
    }
private:
    offset_t    clipStart_;
    const SCut &cut_;
    double      segLeftX_;
    double      segWpx_;
    length_t    segLen_;
};

// Below this many pixels per repetition the handles would collide with each
// other, so they are neither drawn nor grabbable. The arranger asks the same
// question before hit-testing (SMVActualView::loopMarkerAt).
const int LOOP_HANDLE_MIN_SEG_PX = 2*SCUT_LOOP_HANDLE_W;
}

// THE CLIP GAIN ENVELOPE (proposal 37 P6).
//
// It is drawn HERE, on the clip, rather than on a sub-lane of its own, because
// a `cut:Gain` lane lives on the WINDOW and travels with it across placements
// and takes (design D5) - a lane on the track would be lying about what it
// belongs to. Nothing is drawn when the clip has no envelope, so every
// existing clip looks exactly as it did.
//
// The curve is sampled per PIXEL through SAutomationLane::valueAt, the same
// call assert-automation-value makes, so Step / Linear / Exp come out right by
// construction. Its own value axis is [0, 1] (a linear amplitude factor, unity
// at the TOP), which is why the unity line sits on the clip's top edge.
//
// The gestures for it live in app/timeline (sautomationlane.cpp): objects/cut
// may not depend on the arranger, and a renderer has no business hit-testing.
static void drawGainEnvelope( QPainter &p, const QRect &visibRect,
                              SRenderContext &ctx, SLink &lk, SCut &cut )
{
    SAutomationLane *lane = cut.automationLane( QStringLiteral( "cut:Gain" ) );
    if( !lane || lane->isEmpty() ) return;
    const int span = visibRect.height() - 1;
    if( span < 2 || visibRect.width() < 2 ) return;

    const offset_t base = lk.getStartTime();
    QVector<QPoint> poly;
    poly.reserve( visibRect.width() + 1 );
    for( int x = visibRect.left(); x <= visibRect.right(); ++x ) {
        offset_t rel = ctx.getTimeOf( x ) - base;
        if( rel < 0 ) rel = 0;
        double v = lane->valueAt( rel );
        if( v < 0.0 ) v = 0.0;
        if( v > 1.0 ) v = 1.0;
        poly.append( QPoint( x, visibRect.bottom() - (int) ( v * span + 0.5 ) ) );
    }
    p.setPen( QPen( QColor( 60, 220, 160 ), 2 ) );
    if( poly.size() >= 2 ) p.drawPolyline( poly.constData(), poly.size() );

    // The breakpoints, so they can be aimed at.
    p.setPen( QColor( 10, 60, 40 ) );
    const std::vector<SAutomationPoint> pts = lane->points();
    for( const SAutomationPoint &pt : pts ) {
        double v = pt.value;
        if( v < 0.0 ) v = 0.0;
        if( v > 1.0 ) v = 1.0;
        // ctx maps x -> time; invert by scanning is wasteful, so use the same
        // linear px<->time relation the loop above walks.
        const double ta = (double) ctx.getTimeOf( visibRect.left() );
        const double tb = (double) ctx.getTimeOf( visibRect.right() );
        const double w = (double) ( visibRect.right() - visibRect.left() );
        if( w < 1.0 || tb <= ta ) break;
        const double x = visibRect.left()
                       + ( (double) ( pt.frame + base ) - ta ) * w / ( tb - ta );
        if( x < visibRect.left() - 3 || x > visibRect.right() + 3 ) continue;
        const QRect r( (int) x - 3, visibRect.bottom() - (int) ( v * span + 0.5 ) - 3,
                       7, 7 );
        p.fillRect( r, QColor( 120, 255, 200 ) );
        p.drawRect( r );
    }
}

// scutLoopHandleRect() itself is now an inline forward in scutrndrinline.h to
// app/model/sclipwindowgeometry.h's sClipWindowLoopHandleRect() -- see that
// header for why (fix/loop-behaviour, issue b: a MIDI clip's loop handle
// needed the same geometry and objects/midi may not include objects/cut).

QRect scutFadeHandleRect( const QRect &clipRect, int x )
{
    // Same size as the loop grip, so the two read as members of one family.
    QFont f = QGuiApplication::font();
    f.setPointSize( 7 );
    int h = QFontMetrics( f ).height();
    int maxH = clipRect.height() - 2;
    if( h > maxH ) h = maxH;
    if( h < 4 ) return QRect();
    return QRect( x - SCUT_LOOP_HANDLE_W/2, clipRect.y() + 1,
                  SCUT_LOOP_HANDLE_W, h );
}

int scutFadeHandleX( const QRect &clipRect, int trueEndX, bool isFadeOut,
                     int edgeBandPx )
{
    const int halfW = SCUT_LOOP_HANDLE_W / 2;
    const int lo = clipRect.left()  + edgeBandPx + halfW;
    const int hi = clipRect.right() - edgeBandPx - halfW;
    // INT_MIN, not -1: since QBX-147 the clip rect may reach off screen, so a
    // handle's x can be legitimately negative. A -1 sentinel read every such
    // handle as "no room" and dropped BOTH handles of a clip whose start was
    // scrolled off -- the fade-out with it.
    if( hi - lo < SCUT_LOOP_HANDLE_W ) return SCUT_FADE_NO_ROOM;
    int x = trueEndX;
    if( x < lo ) x = lo;
    if( x > hi ) x = hi;
    // The two handles must not overlap each other on a short clip; the
    // fade-out yields, because a fade-in at the far right is the stranger
    // state and the user is more likely to be building it from the left.
    (void) isFadeOut;
    return x;
}

SCutFadeHandleBoxes scutFadeHandleBoxes(
    const QRect &clipRect, const QRect &visibRect, const twClipFade &fade,
    length_t dur, offset_t clipStart,
    const std::function<offset_t( int )> &timeOf )
{
    SCutFadeHandleBoxes r;
    if( dur <= 0 || clipRect.width() < 2 ) return r;
    const int L = clipRect.left(), R = clipRect.right();
    // Clip-relative time at pixel x, clamped at the clip's start exactly as
    // the ramp's own per-pixel walk clamps it.
    auto relOf = [&]( int x ) -> int64_t {
        int64_t rel = (int64_t) timeOf( x ) - (int64_t) clipStart;
        return rel < 0 ? 0 : rel;
    };
    // The fade-in's end: the FIRST pixel whose time has reached it. The
    // fade-out's start: the LAST pixel whose time has not passed it. Both are
    // monotone in x, so a binary search over the WHOLE clip -- not only the
    // visible part, which is the QBX-147 defect -- costs a few dozen calls
    // however far the clip reaches off screen.
    int inX = L;
    if( fade.inLen > 0 ) {
        int lo = L, hi = R + 1;
        while( lo < hi ) {
            const int mid = lo + ( hi - lo ) / 2;
            if( relOf( mid ) >= (int64_t) fade.inLen ) hi = mid; else lo = mid + 1;
        }
        inX = ( lo <= R ) ? lo : L;     // never reached: the main-era fallback
    }
    int outX = R;
    if( fade.outLen > 0 ) {
        const int64_t outStart = (int64_t) dur - (int64_t) fade.outLen;
        int lo = L - 1, hi = R;         // last x in [L,R] with rel <= outStart
        while( lo < hi ) {
            const int mid = lo + ( hi - lo + 1 ) / 2;
            if( relOf( mid ) <= outStart ) lo = mid; else hi = mid - 1;
        }
        outX = ( lo >= L ) ? lo : R;    // never reached: the main-era fallback
    }
    const int xs[2] = { inX, outX };
    QRect *boxes[2] = { &r.in, &r.out };
    for( int k = 0; k < 2; ++k ) {
        const int hx = scutFadeHandleX( clipRect, xs[k], k == 1,
                                        SCUT_FADE_EDGE_BAND_PX );
        if( hx == SCUT_FADE_NO_ROOM ) return SCutFadeHandleBoxes(); // too narrow
        const QRect box = scutFadeHandleRect( clipRect, hx );
        if( box.isNull() ) return SCutFadeHandleBoxes(); // lane too short
        if( box.intersects( visibRect ) ) *boxes[k] = box;
    }
    return r;
}

namespace {
// Paint one loop-marker grab handle: a light box with two grip bars, hinting
// that it drags horizontally.
void drawLoopHandle( QPainter &p, const QRect &clipRect, int x )
{
    QRect box = scutLoopHandleRect( clipRect, x );
    if( box.isNull() ) return;
    p.fillRect( box, QColor( 225, 225, 205 ) );
    p.setPen( QColor( 40, 40, 40 ) );
    p.drawRect( box );
    p.setPen( QColor( 90, 90, 90 ) );
    for( int gx = box.center().x()-1; gx <= box.center().x()+1; gx += 2 )
        p.drawLine( gx, box.y()+2, gx, box.bottom()-2 );
}
}

namespace {
struct FadeProbeRec { QRect in, out; };
bool s_fadeProbeArmed = false;
QHash<const SLink *, FadeProbeRec> &fadeProbe()
{
    static QHash<const SLink *, FadeProbeRec> h;
    return h;
}
}

void scutFadeProbeArm( bool on )
{
    s_fadeProbeArmed = on;
    fadeProbe().clear();
}

bool scutFadeProbeRead( const SLink *lk, QRect &in, QRect &out )
{
    auto it = fadeProbe().constFind( lk );
    if( it == fadeProbe().constEnd() ) { in = out = QRect(); return false; }
    in = it->in;
    out = it->out;
    return true;
}

namespace {
// THE FADE RAMPS AND THEIR GRAB HANDLES (proposal 43 N5 UI).
//
// Per-PIXEL, asking the context for each pixel's time, exactly as
// drawGainEnvelope does — never time->x arithmetic of its own. That is not
// only consistency: `SRenderContext` offers no time->x, and deriving one from
// the rect would be a second mapping that a looping or stretched clip could
// make disagree with the audio.
//
// The RAMP is the truth. The HANDLE is a control, and may be PARKED clear of
// the clip's own edge bands (scutFadeHandleX) so it can never swallow the trim
// or loop gesture that band already carries.
void drawFadeHandles( QPainter &p, const QRect &visibRect, SRenderContext &ctx,
                      SLink &lk, SCut &cut )
{
    const twClipFade fade = cut.getFade();
    const length_t dur = cut.getDuration();
    if( dur <= 0 ) return;

    const offset_t base = lk.getStartTime();
    const int span = visibRect.height() - 1;

    // The RAMP, per visible pixel. The HANDLES are placed by
    // scutFadeHandleBoxes below, against the clip's TRUE rect (QBX-147) --
    // and are NOT subject to the ramp's own minimum width: a handle whose box
    // reaches a sliver of visible clip is hit there, so it is drawn there.
    QVector<QPoint> poly;
    if( !fade.none() && visibRect.width() >= 2 && span >= 2 ) {
        poly.reserve( visibRect.width() + 1 );
        for( int x = visibRect.left(); x <= visibRect.right(); ++x ) {
            offset_t rel = ctx.getTimeOf( x ) - base;
            if( rel < 0 ) rel = 0;
            const double g = fade.gainAt( (int64_t) rel, (int64_t) dur );
            poly.append( QPoint( x, visibRect.bottom()
                                     - (int) ( g * span + 0.5 ) ) );
        }
        if( poly.size() >= 2 ) {
            p.setPen( QPen( QColor( 250, 250, 200, 210 ), 2 ) );
            p.drawPolyline( poly.constData(), poly.size() );
        }
    }
    // THE ONE POSITION FUNCTION (QBX-147/148), shared with the hit test.
    const QRect full = ctx.clipRect().isNull() ? visibRect : ctx.clipRect();
    const SCutFadeHandleBoxes boxes = scutFadeHandleBoxes(
        full, visibRect, fade, dur, base,
        [&ctx]( int x ) { return ctx.getTimeOf( x ); } );

    struct H { QRect box; bool out; length_t len; };
    const H hs[2] = { { boxes.in, false, fade.inLen },
                      { boxes.out, true, fade.outLen } };
    for( const H &h : hs ) {
        const QRect &box = h.box;
        if( box.isNull() ) continue;            // off screen, or no room
        if( s_fadeProbeArmed ) {
            FadeProbeRec &r = fadeProbe()[ &lk ];
            ( h.out ? r.out : r.in ) = box;
        }
        p.fillRect( box, h.len > 0 ? QColor( 250, 240, 170 )
                                   : QColor( 200, 200, 190, 150 ) );
        // The outline INSIDE the box: QPainter strokes a QRect one pixel past
        // its right and bottom edges, which drew a column and a row that the
        // hit test (box.contains) never answers for.
        p.setPen( QColor( 40, 40, 40 ) );
        p.drawRect( box.adjusted( 0, 0, -1, -1 ) );
        // A DIAGONAL grip, so a fade handle never reads as a loop handle --
        // which carries two vertical bars and sits in the same family of box.
        p.setPen( QColor( 90, 90, 90 ) );
        p.drawLine( box.left() + 2, box.bottom() - 2,
                    box.right() - 2, box.top() + 2 );
    }
}

// A transposed clip looks exactly like an untransposed one (pitch never moves
// an edge), so it needs a written mark. Whole semitones read as "+2 st"; a
// fine-nudged clip shows its cents.
void drawPitchBadge( QPainter &p, const QRect &visibRect, double cents,
                     bool preserveFormants )
{
    // W4 follow-up: the formant flag is part of the badge ("+12 st F") so the
    // armed state is VISIBLE on the clip — a requester listening session
    // reported "no difference", and without an indicator there is no way to
    // tell a disengaged toggle from an ineffective DSP. Preservation without
    // a transposition is inaudible by design, so the badge only shows when a
    // pitch is set.
    if( cents == 0.0 ) return;
    const double semis = cents / 100.0;
    const bool   whole = ( cents == (double)(int) cents ) && ( (int) cents % 100 == 0 );
    QString text = whole
        ? QString( "%1%2 st" ).arg( semis > 0 ? "+" : "" ).arg( (int) semis )
        : QString( "%1%2 ct" ).arg( cents > 0 ? "+" : "" ).arg( cents, 0, 'g', 4 );
    if( preserveFormants )
        text += QStringLiteral( " F" );

    QFontMetrics fm( p.font() );
    QRect box = fm.boundingRect( text ).adjusted( -3, -1, 3, 1 );
    box.moveTopLeft( visibRect.topLeft() + QPoint( 2, 2 ) );
    if( !visibRect.contains( box ) ) return;   // clip too narrow for the badge

    p.save();
    p.setPen( Qt::NoPen );
    p.setBrush( QColor( 20, 20, 30, 180 ) );
    p.drawRect( box );
    p.setPen( QColor( 255, 210, 120 ) );
    p.drawText( box, Qt::AlignCenter, text );
    p.restore();
}
}

namespace {
// Salience floor for painting onset ticks. The W0 ground-truth harness
// (analyzers_test) tunes the v3 detector so that AT THIS THRESHOLD the
// strong-attack corpus clears F >= 0.9 while steady tone and the crescendo
// trap fire ZERO UI-tier marks — see proposal 28 §W0. The vocoder's
// keyframes ignore salience (they take every onset); this filter is the
// marker UI's alone.
constexpr float kUiSalience = 0.3f;

// Overlay the salience-filtered onset ticks (amber, top edge) and the user
// warp-marker handles (cyan guide line + downward triangle) on a clip. All
// positions run through the clip's EXACT warp map (piecewise when anchors
// exist, scalar otherwise). Positions map linearly clipDuration -> width; a
// non-positive duration skips everything.
void drawWarpMarkers( QPainter &p, const QRect &visibRect, SRenderContext &ctx,
                      SLink &lk, SCut &cut )
{
    const int64_t clipDuration = (int64_t) cut.getDuration();
    if( clipDuration <= 0 || visibRect.width() <= 0 ) return;
    const int64_t startOff = cut.getStartOffset().frames();

    // VIRTUAL-axis mapping (the requester-reported bug: mapping against the
    // clipped visibRect froze tick spacing once a clip outgrew the viewport).
    // Probe the parent mapping for samples-per-pixel, derive the clip's
    // virtual left edge, and clip-test each glyph against visibRect instead.
    int xa = visibRect.x();
    int xb = visibRect.x() + visibRect.width();
    if( xb <= xa ) xb = xa + 1;
    const double ta = (double) ctx.getTimeOf( xa );
    const double tb = (double) ctx.getTimeOf( xb );
    double spp = ( tb - ta ) / (double)( xb - xa );
    if( spp <= 0.0 ) spp = 1.0;
    const double clipLeftX = (double) xa
                           + ( (double) lk.getStartTime() - ta ) / spp;
    const int left  = visibRect.x();
    const int right = visibRect.x() + visibRect.width() - 1;

    // Loop tiling: a glyph at clip-relative rel repeats at rel + k*segLen,
    // matching the waveform tiles. The DISPLAYED extent of the clip is
    // visibRect (the timeline sizes it from the link; the waveform painter
    // likewise just fills vr) — cut.getDuration() is the CUT's length, which
    // can exceed the displayed window, so pixel bounds, not duration, must
    // terminate the tiling. NB the callback must not be named `emit`: that is
    // a Qt keyword macro expanding to nothing, which silently turns the
    // invocation into a discarded-value statement.
    const bool    looping = cut.isLooping();
    const int64_t segLen  = looping ? cut.getLoopLength().frames()
                                    : clipDuration;
    const double  segWpx  = (double) segLen / spp;

    auto eachTileX = [&]( int64_t rel, auto &&putGlyph ) {
        if( rel < 0 || rel >= segLen ) return;
        double x = clipLeftX + (double) rel / spp;
        if( looping && segWpx > 0.0 && x < (double) left ) {
            // Skip whole repetitions scrolled/clipped off to the left.
            const double k = std::ceil( ( (double) left - x ) / segWpx );
            x += k * segWpx;
        }
        for( ; x <= (double) right; x += segWpx ) {
            if( x >= (double) left ) putGlyph( (int) x );
            if( !looping ) break;
        }
    };

    // --- onset ticks: only for sample-backed SPlainWave content ---
    if( SPlainWave *pw = dynamic_cast<SPlainWave *>( &cut.getContent() ) ) {
        std::shared_ptr<const SPlainWave::UiOnsets> ui = pw->onsetsForUi();
        SProject *proj = cut.getProjectSafe();
        if( ui && !ui->onsets.empty() && ui->sourceRate > 0 && proj ) {
            const double projRate = (double) proj->getSRate();
            const double srcRate  = (double) ui->sourceRate;
            const QColor amber( 255, 200, 60, 200 );
            for( const twOnset &o : ui->onsets ) {
                if( o.salience < kUiSalience ) continue;
                const int64_t projPos = (int64_t) std::llround(
                    (double) o.pos * projRate / srcRate );
                const int64_t warped =
                    cut.sourceToWarpedExact( Fraction( projPos ) ).floorToInt();
                eachTileX( warped - startOff, [&]( int x ) {
                    p.fillRect( x - 1, visibRect.y(), 2, 5, amber );
                } );
            }
        }
    }

    // --- user warp-marker handles (any content kind) ---
    const std::vector<twWarpAnchor> &anchors = cut.getGrainParams().warpAnchors;
    if( !anchors.empty() ) {
        p.save();
        const QColor cyan( 80, 200, 255 );
        for( const twWarpAnchor &a : anchors ) {
            eachTileX( a.warped - startOff, [&]( int x ) {
                p.setPen( QColor( 80, 200, 255, 150 ) );   // translucent guide
                p.drawLine( x, visibRect.y(),
                            x, visibRect.y() + visibRect.height() );
                // 5x7 handle box, black outline, cyan fill (requester spec —
                // the bare triangle was too hard to spot).
                p.setPen( QColor( 0, 0, 0 ) );
                p.setBrush( cyan );
                p.drawRect( x - 2, visibRect.y(), 4, 6 );   // 5x7 incl. pen
            } );
        }
        p.restore();
    }
}
}

/**
 * The actual cut renderer function.
 * Non-looping cuts draw their content once. A looping cut tiles its loop segment
 * across the clip width (the wave renderer fetches one linear range per call, so
 * tiling needs repeated draws rather than a wrapped getTimeOf), with a faint
 * divider at each loop boundary.
 */
SObjectRenderer *SCutRendererInline::takeColumnRendererOf( SObject &content )
{
    // The GENERIC take seam on SObject (proposal 21 L4), not a cast: objects/cut
    // must be able to ask "is this a column of takes" without this renderer
    // knowing which slice implements one.
    if( content.windowTakeCount() <= 0 ) return nullptr;
    return content.getInlineRenderer();
}

void SCutRendererInline::walkSegments(
    SLink &lk, SRenderContext &ctx,
    const std::function<bool( SRenderContext & )> &drawSeg )
{
    QPainter &p = ctx.getPainter();
    QRect visibRect = ctx.getVisibRect();
    SCut &cut = getCut();

    if( !cut.isLooping() ) {
        // Note, that this is my link but his object!!!
        InlineRenderContext myctx( cut, ctx, p, lk.getStartTime() );
        myctx.setVisibRect( visibRect );
        if( !drawSeg( myctx ) )
            p.drawText( visibRect, Qt::AlignCenter, "Asset: (no preview)" );
        return;
    }

    // Looping: tile the loop segment across the clip width. The wave renderer
    // / getPreview each fetch one linear range per call, so tiling means
    // repeated draws (rather than a wrapped getTimeOf), with a faint divider
    // and grab handle at each loop boundary. Tiling is what makes the preview
    // CONTINUE past the content end for BOTH cut kinds: a container cut's
    // capture is zero past its natural length, so a single linear pass would
    // otherwise draw a flat/zero tail — matching a wave-backed looped cut.
    const length_t segLen = cut.getLoopLength().frames();

    // The tiling geometry is forEachLoopTile()'s, shared with the collect
    // terminal - a second copy here is how the envelope a caller reads and
    // the envelope on screen come to describe different tiles.
    int xa = visibRect.x();
    int xb = visibRect.x() + visibRect.width();
    if( xb <= xa ) xb = xa + 1;
    const int right = visibRect.x() + visibRect.width();
    forEachLoopTile(
        lk.getStartTime(), segLen, visibRect.x(), visibRect.width(),
        ctx.getTimeOf( xa ), ctx.getTimeOf( xb ),
        [&]( double sx, double ex, double segWpx, int isx, int iex ) {
            LoopSegmentContext lctx( p, lk.getStartTime(), cut,
                                     sx, segWpx, segLen );
            lctx.setVisibRect( QRect( isx, visibRect.y(),
                                      iex - isx, visibRect.height() ) );
            drawSeg( lctx );
            if( ex < right ) {                          // loop boundary divider
                p.setPen( QColor( 70, 70, 70 ) );
                p.drawLine( (int) ex, visibRect.y(), (int) ex, visibRect.y() + visibRect.height() );
                // Grab handle at the divider's upper end; drag it to re-tile
                // the loop (SMVActualView::loopMarkerAt hit-tests the same box).
                if( segWpx >= LOOP_HANDLE_MIN_SEG_PX )
                    drawLoopHandle( p, visibRect, (int) ex );
            }
        } );
}

void SCutRendererInline::drawTake( SLink &lk, SRenderContext &ctx,
                                   int takeIndex )
{
    SObjectRenderer *colRndr = takeColumnRendererOf( getCut().getContent() );
    if( !colRndr ) {
        // Not a take column — nothing take-specific to say, so this is the
        // ordinary clip paint, badges and all.
        draw( lk, ctx );
        return;
    }
    walkSegments( lk, ctx, [&]( SRenderContext &segCtx ) -> bool {
        colRndr->drawTake( lk, segCtx, takeIndex );
        return true;
    } );
}

void SCutRendererInline::draw( SLink &lk, SRenderContext &ctx )
{
    QPainter &p = ctx.getPainter();
    QRect visibRect = ctx.getVisibRect();

    SCut &cut = getCut();
    SObject &content = cut.getContent();

    // Container-backed cut (a live asset over a track/mixer sub-arrangement) has
    // no sample waveform renderer of its own, so it draws a waveform of its
    // RENDERED output (the capture shared with the audio render), windowed by
    // this cut. A sample-backed cut delegates to the content's own renderer.
    // Both fold the cut's startOffset into the time mapping (via the
    // InlineRenderContext / LoopSegmentContext) so the drawn region matches what
    // plays. cutIsContainer() is the one spelling of that question.
    const bool container = cutIsContainer( cut );
    SObjectRenderer *rndr = container ? NULL : content.getInlineRenderer();
    if( !container && !rndr ) {
        p.drawText( visibRect, Qt::AlignCenter, "SCut: No renderer." );
        return;
    }

    // Draw one linear repetition of the cut into `segCtx`. A container cut pulls
    // its rendered preview via SCut::getPreview (which reads the capture in the
    // container frame domain that segCtx supplies); a sample cut delegates to the
    // content renderer. Returns false only when a container cut has no preview
    // yet, so the non-loop path can show a placeholder.
    auto drawSeg = [&]( SRenderContext &segCtx ) -> bool {
        if( container )
            // The track's wave colour, not a fixed blue. A container clip is
            // no longer told apart from a sample by HUE -- both are their
            // track's -- and the tag chip already names what it is.
            return drawObjectWaveform( cut, lk, segCtx,
                                       segCtx.clipColors().wave );
        rndr->draw( lk, segCtx );
        return true;
    };

    walkSegments( lk, ctx, drawSeg );

    // Onset ticks + user warp-marker handles over the waveform (proposal 28 W2).
    drawWarpMarkers( p, visibRect, ctx, lk, cut );

    // The clip GAIN envelope, over everything else (proposal 37 P6, design
    // 6.1: "clip envelope = overlay in the cut renderer after drawWarpMarkers").
    drawGainEnvelope( p, visibRect, ctx, lk, cut );

    // The container-asset name used to be drawn here, bottom-right
    // (Qt::AlignBottom | Qt::AlignRight). Proposal 41 D11/D12 (M6) moved it:
    // a bottom-RIGHT label forfeits D11's occlusion invariant (the right
    // edge of an earlier clip is the first thing a later one covers), and
    // the name is now the tag CHIP drawn at every clip's bottom-LEFT corner
    // by STrackRendererInline::draw() (one mechanism, not a second label —
    // see its `tagFullText()`, which reads exactly `cut.getSName()` for a
    // container-backed cut, same as this used to).
    drawPitchBadge( p, visibRect, cut.getPitchCents(),
                    cut.getPreserveFormants() );

    // THE FADE RAMPS AND THEIR HANDLES (proposal 43 N5 UI). The RAMP is the
    // truth — a line from silence to unity across the fade's real length — and
    // the handle is the control that may be parked clear of the edge bands
    // (scutFadeHandleX). Drawn last, over everything, because it is a control.
    drawFadeHandles( p, visibRect, ctx, lk, cut );
}

// ---------------------------------------------------------------------------
// The COLLECT terminal (proposal 39 M1). Same branch, same maps, same tiles as
// draw() above - only the terminal differs, so an envelope a caller READS and
// the waveform a user SEES cannot describe different audio.
// ---------------------------------------------------------------------------
bool SCutRendererInline::collectEnvelope( SLink &lk, const SEnvelopeWindow &win,
                                          preview_t *out )
{
    SCut &cut = getCut();
    SObject &content = cut.getContent();

    const bool container = cutIsContainer( cut );
    SObjectRenderer *rndr = container ? NULL : content.getInlineRenderer();
    if( !container && !rndr ) return false;   // draw() paints "no renderer" here

    // The collect twin of drawSeg(): ONE linear repetition, already mapped into
    // the content's own domain.
    return collectWalk( lk, win, out,
        [&]( const SEnvelopeWindow &seg, preview_t *dst ) -> bool {
            if( container ) return collectObjectEnvelope( cut, lk, seg, dst );
            return rndr->collectEnvelope( lk, seg, dst );
        } );
}

bool SCutRendererInline::collectTakeEnvelope( SLink &lk,
                                              const SEnvelopeWindow &win,
                                              preview_t *out, int takeIndex )
{
    SObjectRenderer *colRndr = takeColumnRendererOf( getCut().getContent() );
    if( !colRndr ) return collectEnvelope( lk, win, out );
    return collectWalk( lk, win, out,
        [&]( const SEnvelopeWindow &seg, preview_t *dst ) -> bool {
            return colRndr->collectTakeEnvelope( lk, seg, dst, takeIndex );
        } );
}

bool SCutRendererInline::collectWalk(
    SLink &lk, const SEnvelopeWindow &win, preview_t *out,
    const std::function<bool( const SEnvelopeWindow &, preview_t * )> &collectSeg )
{
    if( !out ) return false;
    const int width = win.width < 1 ? 1 : win.width;

    SCut &cut = getCut();
    const offset_t clipStart = lk.getStartTime();

    if( !cut.isLooping() ) {
        // InlineRenderContext::getTimeOf, at the two boundaries the draw path
        // probes - the columns between them are linear either way.
        SEnvelopeWindow inner;
        inner.leftTime  = cutSourceTimeOf( cut, clipStart,
                              (int64_t) win.leftTime  - (int64_t) clipStart );
        inner.rightTime = cutSourceTimeOf( cut, clipStart,
                              (int64_t) win.rightTime - (int64_t) clipStart );
        inner.width     = width;
        return collectSeg( inner, out );
    }

    // LOOPING: tile the loop segment across the width, each repetition writing
    // its OWN pixel span. Columns no tile covers stay silent rather than
    // inheriting the caller's buffer - a gap in the drawn waveform is a gap in
    // the collected one, and a summing caller (M3) must not read stack junk.
    for( int i = 0; i < width; ++i ) { out[i].min = 0; out[i].max = 0; }

    const length_t segLen = cut.getLoopLength().frames();
    bool any = false;
    forEachLoopTile(
        clipStart, segLen, 0, width, win.leftTime, win.rightTime,
        [&]( double sx, double /*ex*/, double segWpx, int isx, int iex ) {
            // LoopSegmentContext::getTimeOf at this tile's two boundaries.
            SEnvelopeWindow seg;
            seg.leftTime  = loopSegSourceTimeOf( cut, clipStart, sx, segWpx,
                                                 segLen, isx );
            seg.rightTime = loopSegSourceTimeOf( cut, clipStart, sx, segWpx,
                                                 segLen, iex );
            seg.width     = iex - isx;
            if( collectSeg( seg, out + isx ) ) any = true;
        } );
    return any;
}

/**
 * Return the absolute time (in samples, for now) of the given x position.
 * We calculate it by adjusting the time given by the parent context 
 * with the cut's start offset.
 */
offset_t SCutRendererInline::InlineRenderContext::getTimeOf( int x ) const
{
    // The content (raw source) is indexed in the SOURCE domain. The SHARED
    // clip->source map (srcStart + rel/stretch, exact - the same map the
    // playback window derives from, proposal 18 Phase 4) translates the
    // clip-relative position; there is no second stretch computation to
    // disagree with what plays. (The wave renderer subtracts the link start
    // time again, so we add it back here.)
    // ONE spelling, shared with the collect terminal (proposal 39 M1).
    return cutSourceTimeOf( cut_, clipStart_,
                            (int64_t) parentRC_.getTimeOf( x )
                                - (int64_t) clipStart_ );
}

SCutRendererInline::InlineRenderContext::~InlineRenderContext()
{
}

SCutRendererInline::InlineRenderContext::InlineRenderContext(
    SCut &cut, SRenderContext &par, QPainter &painter, offset_t clipStart )
    : SRenderContext( painter ),
      parentRC_( par ),
      cut_( cut ),
      clipStart_( clipStart )
{
    // A cut's content is the SAME clip, so it draws in the same colours.
    setClipColors( par.clipColors() );
}


SCutRendererInline::SCutRendererInline( SCut &cut )
    : SObjectRenderer( (SObject &)cut )
{
}

SCutRendererInline::~SCutRendererInline()
{
}
