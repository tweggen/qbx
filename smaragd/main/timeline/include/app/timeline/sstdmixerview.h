
#ifndef _SSTDMIXERVIEW_H
#define _SSTDMIXERVIEW_H

#include <qwidget.h>
#include <vector>

#include "tw/core/twfraction.h"
#include "tw/core/twwarpmap.h"
#include "tw/events/twtempomap.h"
#include "tw/events/twfade.h"
#include "app/model/sobjectrenderer.h"
// Complete type for the QPointer<STrack> selection anchor below.
#include "app/objects/track/strack.h"
#include "app/objects/cut/stakestack.h"
//#include <qptrvector.h>
#include <qtoolbutton.h>
#include <QVector>
#include <QSet>
#include <QHash>
#include <QList>
#include <QPointer>
#include <QElapsedTimer>

#include "app/objects/mixer/slaneorder.h"
#include "app/timeline/sfollowplayhead.h"

struct SCutFadeHandleBoxes;   // app/objects/cut/scutrndrinline.h
class SStdMixer;
class QGridLayout;
class QPaintEvent;
class QMouseEvent;
class QPopupMenu;
class QScrollBar;
class STrack;
class SObject;
class SStdMixerView;
class SLink;
class QPushButton;
class QAction;
class SSMVMixerControl;

#define SMV_CUT_MIN_TIME 1024
#define SMV_LEFT_DRAG_PIXEL 7
#define SMV_RIGHT_DRAG_PIXEL 7
#define SMV_RANGE_GRAB_PIXEL 5

#define SMV_TIME_RULER_HEIGHT 16

// Per-depth horizontal indent (px) for nested track lanes/controls, and the
// width of the fold-triangle hit area drawn just left of a parent's content.
#define SMV_TRACK_INDENT 14
#define SMV_FOLD_W 12

// Width (px) of the track control strip / control column.
#define SMV_TRACK_CTRL_WIDTH 120

// One visible lane in the flattened depth-first walk of the track tree.
//
// A lane is NOT assumed to be the same height as its neighbours: `height` is
// per-row (a track may carry its own height scale, and sub-lanes may be sized
// differently from the track lane they hang off). Never compute a lane's y as
// `row * trackHeight` — ask SStdMixerView::rowTop() / SMVActualView::laneTop().
// What a row IS. `None` is the track's own composite lane; everything else is
// a SUB-LANE — it hangs off the track lane above it, carries no channel strip
// of its own, and is covered by that track's head (laneGroupHeight).
// Proposal 37 P6 (design 6.1) adds Automation beside proposal 17's Take.
enum class SubLaneKind { None = 0, Take, Automation };

struct STrackRow {
    STrack  *track;        // the track shown on this lane
    SLink   *link;         // the SLink wrapping it in its parent (timeline pos)
    SObject *parent;       // the container that holds `link` (mixer or a track)
    int      depth;        // 0 = top-level (mixer child)
    bool     hasChildren;  // has at least one child *track* (is foldable)
    bool     collapsed;    // children hidden
    // Take lanes (proposal 17 phase 3): -1 = the track's normal (composite)
    // lane; k >= 0 = the row showing take k of every take stack on the track.
    int      takeRow = -1;
    // The KIND, which is what isSubLane() reads. Take rows also carry takeRow;
    // Automation rows carry the ParamRef spelling of the lane they show and,
    // for a `param:` lane, which plugin SLOT owns it.
    SubLaneKind subKind = SubLaneKind::None;
    QString  autoTarget;
    int      autoSlotIndex = -1;
    // This lane's pixel height, filled by rebuildRows(). 0 until then.
    int      height = 0;

    // A sub-lane belongs to the track lane above it rather than standing on
    // its own (no head, not a reorder target of its own).
    bool isSubLane() const { return subKind != SubLaneKind::None; }
};

class SAutomationLaneUi;

class SMVActualView 
    : public QWidget
{
    Q_OBJECT
public:
    SMVActualView( QWidget *parent, SStdMixerView & );
    virtual ~SMVActualView();

    double getSecondWidth() const { return secondWidth_; }
    // The BASE lane height — what vertical zoom scales. It is the height of a
    // lane whose track sits at scale 1.0; it is NOT the height of any given
    // lane. Use laneHeight()/laneTop() for anything positional.
    int getTrackHeight() const { return trackHeight_; }

    // --- lane geometry: the one mapping between rows and pixels ----------
    // laneTop() is view-space (ruler band added, vertical scroll subtracted);
    // it is the formula every hit-test, repaint rect and the control column
    // derive from, so they cannot drift apart.
    int laneTop( int row ) const;
    int laneHeight( int row ) const;
    // Row under a view-space y, or -1 when the point is past the last lane.
    // A y inside the ruler band maps to the topmost visible lane (what the
    // click handlers have always done).
    int rowAtViewY( int y ) const;
    // Total pixel height of all lanes, below which the canvas is empty.
    int lanesBottom() const;
    idx_t getTopRow() const { return topRow_; }
    // ---------------------------------------------------------------------

    offset_t getUpperLeftX() const { return (offset_t) upperLeftX_; }
    offset_t getUpperLeftY() const { return (offset_t) upperLeftY_; }
    // The horizontal pan in PROJECT FRAMES — what fix/track-list-polish (m)
    // persists (SProjectProps::TimelineScrollX). getUpperLeftX() above is the
    // derived PIXEL value, which moves with the zoom; this is the value the
    // save/load round trip is exact about.
    offset_t getLeftOffset() const { return upperLeftOffset_; }
    offset_t getTimeOf( int x ) const;
    idx_t getLastClickTrackIdx() const { return lastClickTrackIdx_; }
    STrack *getLastClickTrack() const { return lastClickTrack_; }
    void resetLastClickTrack() { lastClickTrack_ = NULL; }
    // Testkit only: the group/ungroup gestures act on the last-CLICKED track,
    // and a headless run never clicks. Lets group-track drive the real slots.
    void setLastClickTrack( STrack *t ) { lastClickTrack_ = t; }
    // Show the arranger's context menu aimed at a TRACK (no clip), at a global
    // position. Used by the track heads, which have no menu of their own —
    // one menu means the track operations cannot drift apart between the two
    // places a user right-clicks a track.
    void popupTrackMenu( STrack *t, const QPoint &globalPos );
    SLink *getLastClickSLink() const { return lastClickSLink_; }
    void resetLastClickSLink() { lastClickSLink_ = NULL; }
    offset_t getLastClickOffset() const { return lastClickOffset_; }

    /**
     * THE ARRANGER CONTEXT MENU'S THREE TEST SEAMS, over the ONE builder
     * `ctGlobalShow()` already is (QBX-207, the pattern QBX-201 set for the
     * mixer insert row). Nothing could reach this menu before: it is built
     * per right-click from `lastClickTrack_` / `lastClickSLink_` /
     * `lastClickOffset_`, none of which a script can set.
     *
     * It is `popup()`, NOT `exec()`, that shows it -- so none of this needs to
     * dodge a modal loop, and the seams drive the REAL builder rather than a
     * second copy of it. A menu assertion that read a re-spelling of the
     * builder would pass on a menu nobody could use.
     *
     * `tkAimMenu` puts the click state where a right-click would leave it and
     * runs the builder; `describeMenu` reads what the user would see;
     * `tkTriggerMenu` performs one item BY NAME.
     */
    // `takeRow` < 0 aims the track's own composite lane; >= 0 aims the
    // sub-lane showing that take, which exists only while the track's take
    // lanes are shown. It sets `lastClickTrackIdx_` either way (QBX-211):
    // every item the builder gates on the clicked ROW was unreachable while
    // the seam left that index holding a previous interaction's value.
    void    tkAimMenu( STrack *track, offset_t at, SLink *clip,
                       int takeRow = -1 );
    QString describeMenu() const;
    bool    tkTriggerMenu( const QString &item );
    QPoint getLastClickPos() const { return lastClickPos_; }
    offset_t getLastClickStartOffset() const { return lastClickSelStartOffset_; }
    int getXPosOfOffset( offset_t ) const;
    QRect getSLinkVisibRect( int trackIdx, const SLink & );

    // The wheel gesture, factored out of wheelEvent() so the track-head column
    // can run the very same scroll/zoom actions (see SStdMixerView::wheelFromHead).
    // `anchorX` is the pointer's x in CANVAS coordinates, or -1 when the event
    // came from a widget that has no time axis — a horizontal zoom then keeps
    // the left edge instead of the (meaningless) time under the pointer.
    // Returns true when the gesture was consumed.
    bool applyWheel( QWheelEvent *ev, int anchorX );

    // AC-a3/AC-g1's sibling knob: arm the follow-playhead HOLD (below). Called
    // from every USER-INITIATED horizontal pan — wheelEvent's ScrollHorizontal
    // case, the drag-scroll-past-the-edge branch of mouseMoveEvent(), and the
    // horizontal scrollbar's OWN user-driven signal (SStdMixerView wires
    // qScrollHoriz_'s actionTriggered(), not valueChanged(), to this — see the
    // comment on followHoldArmed_ for why that distinction matters). NEVER
    // call this from setLeftOffset() itself: followLocator() calls that too,
    // and arming the hold from inside it would let the very re-page the hold
    // exists to delay immediately re-arm and disable following forever.
    void armFollowHold();
    // QBX-237 TEST ENTRY POINT: move the follow-hold clock forward by `ms`
    // without waiting, so a case can say "4.9 s later" and "5.1 s later"
    // exactly. Only the hold reads this clock.
    void tkAdvanceFollowClock( qint64 ms ) { if( ms > 0 ) followClockSkewMs_ += ms; }
    // The frames from the left edge to the right edge at the current zoom --
    // the span followLocator() keeps the cursor inside -- and whether the
    // drawn cursor is inside it now (read by assert-view-playhead inView=).
    offset_t visibleSpanFrames() const;
    bool playheadInView() const;
    // QBX-142 TEST SEAMS. describeFollow() is what following last did and
    // what it owes:
    //   gesture=<0|1>|began=<n>|ended=<n>   SGestureWatch::describe()
    //   |dnd=<0|1>                          a drag-and-drop over this canvas
    //   |deferred=<0|1>                     a gesture held back a flip
    //   |flips=<n>                          times following moved the view
    //   |last=<why>                         sfollow::whyName of the last answer
    // viewFrameAt() is the frame `fraction` of the way across the visible
    // span (advance-locator viewFraction=), so a case can stand the playhead
    // at 90 % of a view whose width the headless layout chose.
    QString describeFollow() const;
    offset_t viewFrameAt( double fraction ) const;

    // Time-range selection (shown in the ruler band). Bounds are normalized
    // (start <= end). hasRange() is false when there is no selection.
    bool hasRange() const { return rangeValid_; }
    offset_t getRangeStart() const;
    offset_t getRangeEnd() const;

public slots:
    void setTrackHeight( int x );
    void setSecondWidth( double x );
    void setUpperLeft( offset_t upperLeftX, idx_t offsetLeftY );
    void setLeftOffset( offset_t );
    // Vertical scroll is PIXEL-granular (fix/arranger-ui-fixes C): this is
    // the AUTHORITY — it clamps into [0, totalRowsHeight() - visible height]
    // and is the only place that writes upperLeftY_. setTopOffset() below is
    // now a thin row->pixel wrapper kept for the testkit and the row-anchored
    // call sites; nothing new should call it when a pixel is available.
    void setTopPixel( int y );
    void setTopOffset( idx_t );

signals:
    void trackHeightChanged( int x );
    // Pixels per second. It was declared `int` and never emitted at all (a
    // FIXME in setSecondWidth); proposal 37 P4 needs it, because the event
    // editor's time axis follows the arranger's zoom and an int would quantise
    // every zoom step below 1 px/s.
    void secondWidthChanged( double x );
    void leftOffsetChanged( offset_t );
    void topOffsetChanged( offset_t );
    // The time-range selection moved: created, dragged (every move, so a
    // listener follows it live), finished or cleared (QBX-215).
    void rangeChanged();

protected slots:
    void ctGlobalShow();
    // Range-bar context menu.
    void ctRangeSetBPM();
    void ctRangeClear();
    // Track context menu: make a live asset from the right-clicked track over
    // the current ruler range (vertical scope = that track).
    void ctCreateAssetFromTrack();
    // Track context menu: expand/collapse the clicked track's take lanes.
    void ctToggleTakeLanes();
    // Clip context menu: open the clip properties panel on the selection
    // (proposal 31 — replaces the individual loop/formant/pitch items).
    void ctShowClipProperties();

protected:
    // Proposal 41 D14 (M6): "the cap is announced" -- whenever a clip's tag
    // chip draws less than the full name (the 12-char cap, further pixel
    // elision, or no text at all), hovering the clip must reveal the full
    // name. The canvas paints clips as rects, not widgets, so there is no
    // per-clip QWidget::setToolTip() to hang this off; overriding event()
    // for QEvent::ToolTip is Qt's own answer to exactly that (see the .cpp).
    bool event( QEvent * ) override;
    virtual void paintEvent( QPaintEvent * );
    virtual void mousePressEvent( QMouseEvent * );
    virtual void mouseDoubleClickEvent( QMouseEvent * );
    virtual void mouseMoveEvent( QMouseEvent * );
    virtual void mouseReleaseEvent( QMouseEvent * );
    virtual void contextMenuEvent( QContextMenuEvent * );
    virtual void resizeEvent( QResizeEvent * );
    virtual void wheelEvent( QWheelEvent * );
    virtual void dragEnterEvent( QDragEnterEvent * );
    virtual void dragMoveEvent( QDragMoveEvent * );
    void dragLeaveEvent( QDragLeaveEvent * ) override;
    virtual void dropEvent( QDropEvent * );
private slots:
    void globalLocatorMoved( offset_t, offset_t );
    // Keep the playhead on screen while it ADVANCES under playback/recording
    // (wired to SApplication::locatorAdvanced, never to a manual seek). Re-pages
    // the view when the cursor nears the leading edge; gated by followPlayhead_.
    void followLocator( offset_t newPos, offset_t oldPos );
    // QBX-142 (timeline CONTRACT inv. 71): a gesture that held back a flip
    // has ended - SGestureWatch::gestureEnded, or a drag-and-drop leaving or
    // dropping on the canvas. Flips ONCE if the cursor has left the view.
    void catchUpAfterGesture();

private:
    void updateLastClickVars( const QPoint & );

    // Paint one take-lane row: take `row.takeRow` of every take stack on the
    // track, dimmed when inactive, highlighted when audible (phase 3).
    void drawTakeLane( QPainter &, const STrackRow &row, int rowIdx,
                       const QRect &laneRect );

    // Mouse-wheel navigation config, cached from SSettings (SOpt keys) and
    // refreshed when settings change. wheelActionFor() maps a modifier combo to
    // an SOpt::WheelAction. See wheelEvent().
    void loadWheelConfig();
    int  wheelActionFor( Qt::KeyboardModifiers mods ) const;
    QString describeWheelActions() const;  // Human-readable hint for status bar
    int  wheelPlain_, wheelShift_, wheelCtrl_, wheelCtrlShift_;
    bool wheelZoomToCursor_, wheelInvertZoom_;
    // SOpt::WheelSensitivityPct / 100, clamped, plus the three per-gesture
    // constants loadWheelConfig() derives from it. They are cached rather than
    // recomputed per event because a wheel event is a hot path, and derived in
    // ONE place because "one notch" has to mean the same amount of gesture in
    // all four. At 100 % each is bit-for-bit the value it was hard-coded to.
    double wheelSensitivity_;
    double wheelZoomHFactor_;   // px/second multiplier per notch
    double wheelZoomVFactor_;   // track-height multiplier per notch
    // Vertical wheel-scroll is PIXEL-granular (fix/arranger-ui-fixes C): a
    // notch moves a fraction of the CURRENT base lane height (scaled by
    // wheelSensitivity_), computed inline in applyWheel(). No accumulator is
    // needed — unlike the old lane-quantised step, any sub-notch delta already
    // maps to a valid pixel amount, exactly like the ScrollHorizontal branch
    // right next to it.
    // View-follows-playhead (SOpt::FollowPlayhead), cached alongside the wheel
    // config and refreshed on SSettings::changed. See followLocator().
    bool followPlayhead_;
    // AC-g1: a manual horizontal scroll suspends re-paging for FOLLOW_HOLD_MS
    // after the last one, so nudging the view to look at something nearby does
    // not get yanked back by the very next advance. A monotonic QElapsedTimer
    // rather than a QTimer -- the check is "how long since the last arm", which
    // needs no signal plumbing, just a timestamp read at the point of use
    // (followLocator()). followHoldArmed_ additionally records that arming has
    // happened at all (an unstarted QElapsedTimer::elapsed() is 0, which would
    // otherwise read as "armed 0 ms ago" forever).
    //
    // QBX-237: the DECISION is sfollow::decide (app/timeline/sfollowplayhead.h);
    // followLocator() only gathers its State and applies the answer. The hold
    // is read off followNowMs_(), a monotonic clock plus a TEST SKEW that
    // tkAdvanceFollowClock() moves, so a case can step past the 5 s without a
    // wall-clock wait. FOLLOW_HOLD_MS stays as the name the contract uses.
    static constexpr qint64 FOLLOW_HOLD_MS = 5000;
    qint64 followNowMs_();
    QElapsedTimer followClock_;
    qint64 followClockSkewMs_ = 0;
    qint64 followHoldStartMs_ = 0;
    bool followHoldArmed_ = false;
    // QBX-237 / QBX-142: a gesture is under way, so following would move the
    // content under the pointer mid-edit. A MOUSE gesture is not this view's
    // to track: SGestureWatch (app/shell/sgesturewatch.h) answers for the
    // arranger AND the event editor at once, from one application event
    // filter (timeline CONTRACT inv. 71). dndOver_ is a drag-and-drop held
    // over this canvas, which no press in a scope starts.
    bool dndOver_ = false;
    // The State every follow decision is asked about (followLocator and
    // catchUpAfterGesture gather it the same way), and the one place an
    // answer is applied.
    sfollow::State followState_( bool advancing );
    void applyFollow_( const sfollow::Decision &d );
    // QBX-142: a gesture held back a flip (sfollow::Decision::deferred), so
    // its end owes one catch-up. Cleared by the catch-up and by any tick
    // decided with no gesture under way, so a flip is never owed twice.
    bool followDeferred_ = false;
    int followFlips_ = 0;                  // describeFollow()'s flips=
    const char *followLastWhy_ = "none";   // ...and last=
    // The x column where paintEvent last drew the playhead (-1 = off-screen /
    // not yet drawn). globalLocatorMoved erases THIS column rather than a
    // position-derived one, so an RT-advanced locator can't leave a ghost line.
    int lastPaintedCursorX_ = -1;

    // --- the playhead in THIS view's own root (proposal 09 §15) ----------
    // The transport has one position and it is a MASTER frame. In an
    // arrangement tab that number means nothing, so the cursor is DERIVED by
    // walking it down through whatever places this arrangement
    // (splayhead::derivedPos). A master view returns the locator unchanged and
    // pays nothing.
    //
    // `sounding` false = the arrangement is not being heard at this instant.
    // The cursor then RESTS at parkedLocalPos_ — the last position it was
    // heard at, or where the user last clicked — drawn dimmed, because a
    // cursor that stops moving must not read as a cursor that is playing.
public:
    struct LocalPlayhead { offset_t pos = 0; bool sounding = false; };
    // The DRAWN cursor: SApplication::drawnPlayheadPos() (the HEARD position
    // while the transport runs, proposal 60 M11, shell inv. 6) in this root.
    LocalPlayhead localPlayhead() const;
    // The position an edit driven from THIS view should act at ("split at the
    // playhead", "write an automation point here"). In the master that is
    // SApplication::playheadEditPos(); in an arrangement tab it is the derived
    // or resting position of it, because a MASTER frame does not name a
    // moment in an arrangement's timeline. The HEARD position, the same one
    // the cursor is drawn at (QBX-427, shell inv. 6): an edit lands where the
    // user heard it, as every other edit at the playhead does (the mixer
    // strip, the plugin editors, the Read-lane verbs). It differs from the raw
    // locator only while the transport runs.
    offset_t localLocatorPos() const;
private:
    // localPlayhead()'s derivation for a given MASTER frame.
    LocalPlayhead localPlayheadAt( offset_t masterPos ) const;
    // Parked position for the idle case. Mutable: paintEvent updates it while
    // the arrangement IS sounding, so the moment it stops the cursor rests
    // exactly where it was last heard.
    mutable offset_t parkedLocalPos_ = 0;
    // One-repaint memo. paintEvent and globalLocatorMoved both ask, and the
    // walk is over the object tree; keyed on the master position it answered
    // for, which is the only input that changes between the two calls.
    mutable offset_t lastWalkMasterPos_ = -1;
    mutable LocalPlayhead lastWalk_;

    // --- time-range selection -------------------------------------------
    enum RangeDrag { RangeNone, RangeCreate, RangeMoveStart, RangeMoveEnd, RangeMove };
    void beginRangeDrag( int x );    // mouse press in the ruler band
    void updateRangeDrag( int x );   // mouse move while dragging
    void endRangeDrag( int x );      // mouse release
    void rangeBounds( offset_t &lo, offset_t &hi ) const;  // normalized
    void drawRange( QPainter &, const QRect &myRect );
    void drawRulerTicks( QPainter &, const QRect &myRect );
    void saveRangeToProject();
    void loadRangeFromProject();
    // --------------------------------------------------------------------

    // --- rubber-band clip selection (QBX-229, inv. 68) ------------------
    // ARMED by a left press on EMPTY lane space (no clip under the pointer,
    // below the ruler, not claimed by an automation lane); it becomes a band
    // only once the pointer has moved past the click threshold, so a click
    // still positions the cursor exactly as before. The anchor is kept in
    // UNSNAPPED frames and lane-space y, so a drag past the canvas edge that
    // pans the view keeps the band's far corner where it was in time.
    void armBand( const QPoint &pos, Qt::KeyboardModifiers mods );
    void drawBand( QPainter & );
    void commitBand( const QPoint &pos );
    bool     bandArmed_ = false;
    bool     bandActive_ = false;
    offset_t bandAnchorTime_ = 0;
    int      bandAnchorLaneY_ = 0;   // lane space: view y - ruler + upperLeftY_
    QPoint   bandCur_;
    Qt::KeyboardModifiers bandMods_ = Qt::NoModifier;
public:
    // The clips a band covering frames [a, b] and lane-space rows
    // [laneY0, laneY1] selects, in row order. See inv. 68 for the rule.
    QList<SLink *> linksInBand( offset_t a, offset_t b,
                                int laneY0, int laneY1 ) const;
    // TEST SEAM: whether the last press armed a band (it is still held).
    bool bandArmed() const { return bandArmed_; }
private:
    // --------------------------------------------------------------------

    // --- zoom / horizontal pan persistence (fix/track-list-polish m) -----
    // Restores what a previous save left in the project's property dict, or
    // this widget's own hard-coded defaults when there is nothing saved (a
    // fresh project, or one written before this existed). Saved on every
    // change via secondWidthChanged/leftOffsetChanged so every path that
    // moves them — wheel, the zoom buttons, the scrollbar — is covered
    // without hunting down each call site.
    void saveViewStateToProject();
    void loadViewStateFromProject();
    // --------------------------------------------------------------------

    SStdMixerView &smv_;

    class InlineRenderContext
        : public SRenderContext {
    public:
        InlineRenderContext( SMVActualView &, QPainter & );
        virtual ~InlineRenderContext();
        
        SMVActualView &getMixerView() const { return mixerView_; }
        
        virtual offset_t getTimeOf( int x ) const;
    private:
        SMVActualView &mixerView_;
    };

    int upperLeftX_;
    // Vertical scroll, in PIXELS, and the AUTHORITY (fix/arranger-ui-fixes C —
    // scrolling used to be row-granular, landing only on a row boundary; now
    // any pixel is reachable, including a partially visible top row). Written
    // only by setTopPixel(). topRow_ below is a DERIVED convenience (the row
    // containing upperLeftY_), kept because getTopRow() has callers that only
    // need "which row is on top", not the exact pixel.
    idx_t upperLeftY_;
    idx_t topRow_ = 0;
    offset_t upperLeftOffset_;

    int trackHeight_;
    double secondWidth_;
    QMenu *qGlobalPopup_;
    // "Lane height" submenu of the track context menu, built on first use and
    // kept (qGlobalPopup_->clear() would otherwise leak one per right-click).
    QMenu *qLaneHeightMenu_ = nullptr;
    QMenu *qRangePopup_;
    QAction *qRangeActClear_;
    bool rangeValid_;
    offset_t rangeStart_, rangeEnd_;   // the two ends (not necessarily ordered)
    // The same two ends in CONTENT TICKS, exact, as of the last gesture that
    // left them there (QBX-212): what a tempo change re-derives the frames
    // from, so the range keeps its bars and an undone tempo edit is exact.
    Fraction rangeStartTicks_, rangeEndTicks_;
    /** A gesture released (or a load placed) the range: capture its ticks,
     *  then emit rangeChanged. */
    void rangeMoved();
    /** bpmTempoChanged: re-derive the frames from the ticks. */
    void onTempoChanged();
    int rangeDrag_;                    // RangeDrag
    // RangeMove snapshot: press time and original bounds, so a body-drag shifts
    // the whole selection by (now - press) while preserving its length.
    offset_t rangeMovePressT_ = 0, rangeMoveAnchorStart_ = 0, rangeMoveAnchorEnd_ = 0;
    // THE LAST PRESS, AND WHAT STANDS IN FOR ONE BEFORE ANY (QBX-324). Every
    // member below has a default initialiser because readers run before the
    // first press: Ctrl+Return (ctInsertSample, a WindowShortcut), "New MIDI
    // clip" and the per-show menu builder all start by reading the last-click
    // track, and the constructor sets none of these. Without the initialisers
    // they were whatever the heap held -- measured 0xbebebebebebebebe under
    // glibc.malloc.perturb -- so Ctrl+Return in an arranger nobody had clicked
    // dereferenced garbage. nullptr / -1 / 0 mean "no press yet", which every
    // reader already treats as "nothing to act on".
    int lastClickTrackIdx_ = -1;
    STrack *lastClickTrack_ = nullptr;
    SLink *lastClickSLink_ = nullptr;
    offset_t lastClickOffset_ = 0;
    QPoint lastClickPos_;
    offset_t lastClickSelStartOffset_ = 0;
    bool lastClickedStart_ = false, lastClickedEnd_ = false;
    bool lastClickedEndUpper_ = false;   // right edge band AND cursor in upper lane half
    bool lastClickedStartUpper_ = false; // left edge band AND cursor in upper lane half
    length_t lastClickDuration_ = 0;

    // Loop-marker grab handles. loopMarkerAt() hit-tests the small boxes the cut
    int fadeHandleAt( const QPoint &, int rowIdx, SLink * ) const;
public:
    // QBX-147/148: where clip `clip` on row `rowIdx` has its fade handles,
    // from scutFadeHandleBoxes over the rect STrackRendererInline::
    // clipContentRect gives this lane -- the SAME two functions the renderer
    // draws them with. Null boxes = no handle there (off screen, no room).
    SCutFadeHandleBoxes fadeHandleBoxes( int rowIdx, SLink *clip ) const;
    // QBX-147/148 TEST SEAM (assert-fade-handles): paint the canvas once with
    // the fade-handle paint probe armed, then sweep EVERY pixel of the clip's
    // lane through the REAL hover (a MouseMove into mouseMoveEvent) and the
    // REAL press hit test (updateLastClickVars, the drag state restored after),
    // and report, per handle, where it was DRAWN and where hover and press
    // FIND it. Nothing here recomputes a handle position.
    QString tkDescribeFadeHandles( int rowIdx, SLink *clip );
private:
    // renderer draws at the top of each loop boundary (scutLoopHandleRect() is
    // shared with the drawing side) and returns the boundary index under `pos`,
    // or 0 for none. Grabbing boundary k and dragging re-tiles the clip so that
    // boundary follows the pointer: segment = (t - clipStart)/k. The clip's
    // duration is NOT touched, so the repetition count changes as you drag.
    int loopMarkerAt( const QPoint &pos, int rowIdx, SLink *clip ) const;
    int lastClickLoopMarker_ = 0;
    // 1 = fade-in, 2 = fade-out, 0 = neither (proposal 43 N5 UI).
    int lastClickFadeHandle_ = 0;
    // COMP SWIPE (proposal 43 N4): a plain horizontal DRAG along a take lane
    // comps that region to that take. A plain CLICK keeps its old meaning --
    // the whole column -- so nothing that worked before changes, and the
    // gesture that was FREE is the one comping needed.
    bool compSwipeArmed_ = false;
    int  compSwipeTake_ = -1;
    offset_t compSwipeFrom_ = 0;
    bool clipDragIsFade_ = false;
    int clipDragFadeWhich_ = 0;
    twClipFade clipFade0_;   // boundary index under the last press (0=none)

    // proposal 41 D15/M7: THE TAG-FIRST HIT TEST. Used ONLY by
    // pressClipAt() (i.e. a PRESS) -- the cursor-feedback and
    // tooltip lookups elsewhere in this class deliberately keep using plain
    // STrack::getTopMostSLinkAt(), per the note beside the tooltip handler:
    // tag priority governs which clip a PRESS lands on, nothing else. See
    // the .cpp for the full contract (which clip wins when more than one
    // tag rect contains `pos`, and why).
    SLink *tagHitTestAt( int rowIdx, const QPoint &pos ) const;
    // QBX-394: the clip a PRESS at `pos` (project time `time`) lands on --
    // tagHitTestAt, unless the matched chip is covered there by a later clip
    // whose drawn fade handle is under the pointer; then that clip. Falls
    // back to the topmost body. See the .cpp.
    SLink *pressClipAt( int rowIdx, const QPoint &pos, offset_t time ) const;

    // Clip MOVE drag snapshot: captured at press so the move lands as one
    // undoable SMoveClipAction on release (the drag itself mutates live).
    bool     clipDragArmed_ = false;
    STrack  *clipDragTrack0_ = nullptr;
    offset_t clipDragStart0_ = 0;
    // SCut start-offset at press, for the resize (edge-drag) undo snapshot.
    offset_t clipResizeOffset0_ = 0;
    Fraction clipSrcStart0_ = Fraction(0);  // exact pre-drag source anchor
    // Loop length / grain stretch at press, for the loop & time-stretch gestures.
    length_t clipLoopLen0_ = 0;   // original loop length (revert snapshot)
    length_t clipLoopSeg_  = 0;   // loop segment captured during a loop drag
    Fraction clipStretch0_ = Fraction(1);
    // QBX-466: a border drag on a DIRECT take column moves the COLUMN's edges,
    // live, through the same STakeStack::moveColumnEdges the release commits
    // with, computed every move from the geometry captured at the press.
    // `clipDragColumn_` is set at the press only for a plain border drag (no
    // stretch / loop gesture) on such a column; the release restores
    // `clipColumnGeom0_` before it submits.
    QPointer<STakeStack> clipDragColumn_;
    STakeStack::ColumnGeometry clipColumnGeom0_;
    // QBX-472: silence or prior material in what this drag reveals, the
    // user's choice read ONCE at the press, so the preview and the commit
    // cannot read two different answers.
    bool clipRevealSilence_ = false;
    // Which clip-edit gesture this drag is: Alt-body = slip, Ctrl-border = stretch,
    // right-upper edge = loop. (Resize/extend/trim use lastClickedStart_/End_.)
    bool clipDragIsSlip_ = false;
    bool clipDragIsStretch_ = false;
    bool clipDragIsLoop_ = false;
    // Take-lane slip (proposal 17 UI gap): -1 = the drag targets lastClickSLink_'s
    // own SObject directly (the ordinary composite-lane case). >= 0 = the drag was
    // armed by an Alt-click on a TAKE LANE row; lastClickSLink_ stays the take
    // STACK's outer link (position/duration/path all still come from it), but the
    // SCut actually being slipped is stack->takeAt(clipDragTakeIndex_) — the take
    // under the pointer, which need not be the active/comped one.
    int clipDragTakeIndex_ = -1;
    // W2 warp-marker drag (proposal 28): armed by a press in the marker
    // strip (top pixels of a clip) near a handle; the drag mutates live via
    // SCut::setWarpAnchors, release reverts to the press snapshot and
    // submits one undoable SMoveWarpMarkerAction (the house revert-then-
    // action pattern).
    bool                      markerDragArmed_ = false;
    int64_t                   markerDragSrc_   = 0;
    int64_t                   markerDragPreStartOffset_ = 0;
    std::vector<twWarpAnchor> markerDragPre_;
    bool tryBeginMarkerDrag( QMouseEvent *ev );
    void updateMarkerDrag( QMouseEvent *ev );
    void finishMarkerDrag();
    bool tryAddMarkerAt( QMouseEvent *ev );

    // Double-click "open this container" resolve (the blue-clip dead-end
    // fix). See the .cpp for the rule table; kept as named methods rather
    // than folded into mouseDoubleClickEvent() so the testkit's
    // double-click-clip verb — which drives the REAL mouse handlers via
    // synthesized QMouseEvents, not a second implementation — exercises
    // exactly this code, never a twin that could drift from it.
    bool tryOpenContainerClip( SLink *link );
    bool revealTakeLanes( STrack *track );
    bool revealTrackLanes( STrack *tr );
    void reportContainerDeadEnd( SObject &content );
    bool clipDragIsLoopMarker_ = false;   // grabbed a loop marker (re-tile)
    // Left edge, upper half: extend/shrink the clip BACKWARDS in whole loop
    // cycles. Whole cycles is not a UI nicety — twLoopMap sends clip-relative p
    // to base + (p mod len), so only a shift that is a multiple of len leaves
    // every existing repetition on the same timeline frame. Any other shift
    // moves the wrap point and rewrites the audio.
    bool clipDragIsLoopStart_ = false;
    // Telegraph the gesture on hover. Modifiers come from the event, matching
    // what mousePressEvent will act on.
    void updateHoverCursor( const QPoint &pos, Qt::KeyboardModifiers mods );

    // Ctrl-drag DUPLICATE: when armed, the dragged clips are live copies and the
    // release submits SDuplicateClipAction(s) instead of a move. Duplicates every
    // selected clip; the clicked clip is the anchor and the rest follow by the
    // same time/row delta. syncDuplicateGroup() moves the non-anchor copies.
    bool clipDragIsDuplicate_ = false;
    struct ClipDupItem {
        SLink     *copy = nullptr;   // live preview copy being dragged
        QList<int> sourcePath;       // path of the original clip
        offset_t   origStart = 0;    // original start time of this clip
        int        origRow = -1;     // original lane row of this clip's track
    };
    QVector<ClipDupItem> clipDupItems_;
    offset_t   clipDupAnchorStart_ = 0;   // anchor copy's start at press
    int        clipDupAnchorRow_   = -1;  // anchor's lane row at press
    void syncDuplicateGroup();            // move non-anchor copies with the anchor
};

class STimeGridSpec {
public:
    void setTimeGridWidth( double width ) { timeGridWidth_ = width; }    
    double getTimeGridWidth() const { return timeGridWidth_; }
    int getEmphasizeGrids( int i ) const { return (i>=0 && i<4)?emphasizeGrids_[i]:0; }
    void setEmphasizeGrids( int idx, int val ) { if( idx>=0 && idx<=3 ) emphasizeGrids_[idx] = val; }
    double getBPM() const; 
    void setBPM( double );
private:
    // INITIALISED (QBX-288). SMVActualView's constructor runs from inside
    // SStdMixerView's constructor, BEFORE that constructor sets this spec;
    // until QBX-350 loadRangeFromProject() computed a made-up default range
    // from these two members as they stood there, and an uninitialised heap
    // chunk (ASan's 0xbe fill, glibc's malloc.perturb) turned it into a
    // selection nobody made. Nothing reads the spec that early any more, and
    // the zero stays so nothing that ever does reads garbage.
    double timeGridWidth_ = 0.0;
    short emphasizeGrids_[4] = { 0, 0, 0, 0 };
};

class SSnapSpec
    : QObject
{
    Q_OBJECT
public:
    SSnapSpec( STimeGridSpec & );
    virtual ~SSnapSpec();

    enum {
        NoSnap=0,
        SnapToBeats=1,
        SnapToEvents=2
    };

    virtual offset_t alignTime( offset_t );

    idx_t getBeatSubDiv() const;
    int getSnapMethod() const;
    void setSampleRate( int srate ) { sampleRate_ = srate; }

    /**
     * GRID DIVISIONS (proposal 37 P4). The subdivision used to be an unexposed
     * `beatSubDiv_` that alignTime never read; a division is now named the way
     * the whole app names one - "1/1".."1/32", with a trailing `t` for triplets
     * - and parsed by SQuantizeNotesAction::gridTicks(), the ONE parser, so
     * `quantize-notes grid=`, the event editor's grid and the arranger's snap
     * cannot mean different things by the same string.
     *
     * An empty division restores the pre-36 behaviour exactly (snap to the beat
     * width the STimeGridSpec carries), which is what keeps every committed qxa
     * case's snapped positions unchanged.
     */
    void setGridDivision( const QString &division );
    QString gridDivision() const { return gridDivision_; }

    /**
     * The TEMPO MAP is the single tempo authority (D2), so a division is
     * converted to frames through it and not by multiplying 60/bpm. Without
     * one set, alignTime falls back to the grid spec's beat width.
     */
    void setTempoMap( const twTempoMap &map );

signals:
    void snapMethodChanged( int );
    void beatSubDivChanged( idx_t );

public slots:
    void setBeatSubDiv( idx_t );
    void setSnapMethod( int );
protected:
private:
    /** The snap step in frames, or 0 when there is no usable division. */
    offset_t divisionFrames_() const;

    idx_t beatSubDiv_;
    int snapMethod_;
    int sampleRate_;
    STimeGridSpec &tgs_;
    QString    gridDivision_;
    twTempoMap tempoMap_;
    bool       haveTempoMap_ = false;
};

class SStdMixerView
    : public QWidget
{
    Q_OBJECT
public:
    SStdMixerView( QWidget *parent, SStdMixer *model );
    virtual ~SStdMixerView();

    SStdMixer *getModel() const
        { return model_; }

    /**
     * The ARRANGEMENT this view edits, by name, or empty for the master
     * (proposal 09 D21). Every action this view submits carries it, so a
     * gesture made in an arrangement tab resolves in that arrangement -- and
     * so does its undo. See stimeline::submitActive().
     */
    QString rootName() const;

    /// TEST SEAM (QBX-243): the clip-transpose QAction bound to the key for a
    /// step of `cents` (+100 "+", -100 "-", +10 Shift++, -10 Shift+-), or null
    /// for any other step. The ACTION, not the slot, so a seam that triggers
    /// it runs exactly the connection a keypress runs.
    QAction *pitchActionFor( int cents ) const;

    STimeGridSpec getTimeGridSpec() const { return timeGridSpec_; }

    // The time-axis canvas. Exposed for the SHELL only (proposal 37 P4): the
    // event editor's SEventTimeAxis follows this widget's zoom and scroll, and
    // the shell is the one module that sees both app/timeline and app/eventui.
    SMVActualView *contentView() const { return qContent_; }

    // The snap spec (grid divisions since proposal 37 P4). Null before the
    // view is fully constructed.
    SSnapSpec *snapSpec() const { return currentSnapSpec_; }


    // TEST ENTRY POINT: drive a real clip-edge gesture through the arranger's
    // own mouse handlers (press → move → release) as a user drag does. Every
    // clip-edge clamp lives in mouseMoveEvent, which no action can otherwise
    // reach, so the qxa suite has no other way to cover trim / extend / loop /
    // loop-marker behaviour. `clipIdx` counts only real clips (nested track
    // lanes are skipped); `grabEnd` picks the right edge over the left;
    // `upperHalf` picks the loop half of the edge band over the extend half.
    // `mods` are delivered ON THE EVENT, so modifier gestures (Ctrl-stretch,
    // Alt-slip, Ctrl-duplicate) are drivable too — the handlers read
    // ev->modifiers() rather than the live keyboard. `grabWhere` picks where the
    // press lands: GrabBody is what the body gestures (slip, duplicate, move)
    // need, since a press inside an edge band can never arm them.
    // GrabTag (proposal 41 D15/M7): land inside the clip's OWN tag chip
    // (STrackRendererInline::tagChipRect against that clip's real geometry),
    // near the chip's RIGHT edge rather than its centre — far enough from
    // the left edge to clear the GrabStart trim band (SMV_LEFT_DRAG_PIXEL)
    // so the gesture that arms is a plain MOVE, and, being the far end of
    // the clip's OWN declared chip, still comfortably inside whatever a
    // later/occluding clip's body painted over the rest of it. See
    // dragClipEdge's .cpp for the exact geometry.
    // GrabFadeIn / GrabFadeOut (proposal 43 N5 UI): land inside the clip's own
    // FADE handle, at the geometry the renderer draws it with -- never an
    // approximation of it, which is how a synthesized gesture starts testing
    // something other than the control a hand would hit.
    // GrabLoopMarker + k (QBX-491): land inside loop boundary k's GRAB HANDLE
    // (k >= 1), the box sClipWindowLoopHandleRect gives and loopMarkerAt hit-
    // tests, at boundary k of the window loopMarkerAt reads. False when that
    // boundary has no handle (not looping, k past the end, segments too
    // narrow to draw one): a hand could not grab it either.
    enum ClipGrab { GrabStart = 0, GrabEnd = 1, GrabBody = 2, GrabTag = 3,
                    GrabFadeIn = 4, GrabFadeOut = 5, GrabLoopMarker = 64 };
    // Testkit: run the REAL Group/Ungroup context-menu slots on `t`. The index
    // arithmetic in those slots is the whole risk, so it must be the thing
    // under test rather than a re-spelling of it in a qxa script.
    bool groupGesture( STrack *t, bool ungroup );
    bool grabPointFor( int rowIdx, int clipIdx, int grabWhere,
                       offset_t dropTime, bool upperHalf,
                       QPoint &outGrab, QPoint &outDrop );
    bool hoverClipEdge( int rowIdx, int clipIdx, int grabWhere,
                        Qt::KeyboardModifiers mods = Qt::NoModifier );
    // QBX-147/148: SMVActualView::tkDescribeFadeHandles for the clipIdx-th
    // clip of row `rowIdx` (the same clip numbering as dragClipEdge).
    QString describeFadeHandles( int rowIdx, int clipIdx );
    // `phase`: 0 = press, move and release; 1 = press and move, leaving the
    // drag HELD; 2 = release a held drag where its move left it (QBX-466);
    // 3 = move a held drag on to `dropTime` (QBX-489).
    bool dragClipEdge( int rowIdx, int clipIdx, int grabWhere, offset_t dropTime,
                       bool upperHalf, Qt::KeyboardModifiers mods = Qt::NoModifier,
                       int phase = 0 );

    // TEST ENTRY POINT: drive a real double-click on a clip through the
    // arranger's own mouse handlers (drag-clip-edge's twin). Lands on the
    // clip BODY, exactly as SMVActualView::mouseDoubleClickEvent expects.
    // An EVENT clip opens the event editor; a CONTAINER clip (anything
    // scutrndrinline.cpp's cutIsContainer() paints blue) resolves through
    // tryOpenContainerClip() — a tab, a take stack's lanes, or a folder
    // track's lanes, never silently nothing; any other clip is a genuine
    // no-op success (matches production).
    bool doubleClickClip( int rowIdx, int clipIdx );
    // TEST ENTRY POINT: a single, real click (press+release, no move) into
    // track `t`'s LANE — the clip-drawing area, as opposed to its head — at
    // `time`. Lands on whatever is there: a clip if one covers that position
    // (same as clicking its body), empty lane space otherwise. Exercises the
    // lane-click track selection and no-drag cursor positioning that live in
    // SMVActualView::mousePressEvent/mouseReleaseEvent, the same handlers
    // dragClipEdge drives — this is its "click on the lane itself" twin, and
    // it is the only route to a lane click that hits no clip at all.
    bool clickLane( STrack *t, offset_t time,
                    Qt::KeyboardModifiers mods = Qt::NoModifier );
    // TEST ENTRY POINT (QBX-324): one REAL key press on the lane area, sent
    // through the SHORTCUT MAP as Qt sends a keystroke: a ShortcutOverride is
    // offered to the lane area (the widget a lane press gives focus) first;
    // when nothing accepts it, the enabled QAction of this window bound to
    // that key fires INSTEAD and the press is never delivered; only when no
    // action matches does the KeyPress reach the lane area. So a case reaches
    // a WindowShortcut-context QAction (actInsertSample_ on Ctrl+Return) the
    // way the key does, and would see another binding take the key first.
    // `key` is "ctrl+return" or "ctrl+enter" (the two bindings of "Insert
    // sample"); false for anything else. Returns the text of the QAction that
    // took the key in `taken` (empty when the press was delivered instead).
    bool tkPressKey( const QString &key, QString *taken = nullptr );
    // TEST ENTRY POINT (QBX-215): drag a time-range selection in the ruler
    // band from `from` to `to` with real press/move/release events, so the
    // range is made by beginRangeDrag/updateRangeDrag/endRangeDrag - grid
    // snapping included - exactly as a hand makes it. A press inside an
    // EXISTING range moves or resizes that one instead, which is also what a
    // hand would get. `phase` splits the gesture so a case can look at the
    // range WHILE it is being dragged: DragRangePressMove stops before the
    // release, DragRangeRelease sends only the release at `to`.
    enum { DragRangeAll = 0, DragRangePressMove = 1, DragRangeRelease = 2 };
    bool dragRange( offset_t from, offset_t to, int phase = DragRangeAll );
    // TEST ENTRY POINT: doubleClickClip()'s twin for a double-click that may
    // hit no clip at all — clickLane()'s twin for a DOUBLE click. It is the
    // only route to a double-click on a bare FOLDER LANE (no clip of the
    // track's own at `time`): mouseDoubleClickEvent()'s "toggle the fold"
    // branch, which doubleClickClip() can never reach because it requires an
    // existing clip to address.
    bool doubleClickLane( STrack *t, offset_t time,
                          Qt::KeyboardModifiers mods = Qt::NoModifier );
    // TEST ENTRY POINT (QBX-229): one REAL rubber-band drag — press at
    // (`fromTime` on `from`'s lane), move, release at (`toTime` on `to`'s
    // lane), each vertically centred on its row, with `mods` held throughout.
    // A take row >= 0 aims that take sub-lane (which exists only while the
    // track's take lanes are shown), < 0 the composite lane. Runs
    // SMVActualView::mousePressEvent/mouseMoveEvent/mouseReleaseEvent, so the
    // band is made, hit-tested and committed by the production code. Returns
    // false — after still sending the release, so no gesture is left held —
    // when the PRESS did not arm a band (it landed on a clip, a ruler, an
    // automation lane...): a case cannot band from a place a hand cannot.
    bool bandSelect( STrack *from, int fromTakeRow, offset_t fromTime,
                     STrack *to, int toTakeRow, offset_t toTime,
                     Qt::KeyboardModifiers mods = Qt::NoModifier );

    // TEST ENTRY POINT (AC-g1): send a REAL QWheelEvent to the canvas, exactly
    // as a physical wheel notch would, so `wheel-scroll` exercises the actual
    // wheelEvent()/applyWheel() path — including armFollowHold() — rather than
    // a re-spelling of "pan the view" that could not tell the follow-hold gate
    // apart from set-lane-view's direct setLeftOffset() call. `deltaY` is
    // angleDelta units (positive = wheel "up" = pan earlier, under the default
    // Shift mapping); `mods` selects which gesture the wheel performs, exactly
    // as SOpt's WheelPlain/Shift/Ctrl/CtrlShift do for a real notch.
    bool wheelScroll( int deltaY, Qt::KeyboardModifiers mods );

    // TEST ENTRY POINTS for the multi-track selection. A headless run never
    // clicks, and the two things worth covering are exactly the click
    // semantics (plain / Ctrl / Shift) and the BROADCAST from a head's toggle
    // button — a script that set the model's selection and called
    // set-track-mute per track would test the script, not the feature. Same
    // shape and rationale as drag-clip-edge and group-track.
    bool tkClickTrackHead( STrack *t, Qt::KeyboardModifiers mods );
    bool tkToggleTrackHead( STrack *t, const QString &which, bool on );
    // Send a synthetic Home/End key press to `t`'s LIVE fader (item j) — the
    // same widget instance the real arranger draws, found in controlArray_
    // exactly as tkToggleTrackHead's button does. Exercises
    // SSMVMixerControl::eventFilter's Home/End interception without needing
    // real OS-level keyboard focus under QT_QPA_PLATFORM=offscreen.
    /// Proposal 45 AC4.4: drive one lane's HEAD fader. False when that lane
    /// has no head, which is what a hidden lane means.
    bool tkSetFaderDb( STrack *t, double db );
    bool tkSendFaderKey( STrack *t, const QString &key );
    /// QBX-170: describeHead() of `t`'s LIVE head (the one in controlArray_,
    /// at the size its lane gave it), never a fresh one, so a value read here
    /// arrived through the head's own signal wiring. Empty when the lane has
    /// no head (hidden, or inside a collapsed folder).
    QString tkDescribeTrackHead( STrack *t );
    /// QBX-143: the LIVE head's monitor speaker. `button` "left" clicks the
    /// real button; "right" triggers the item labelled `item` of the menu its
    /// right-click opens. False when the lane has no head or no speaker, or
    /// the menu has no such item.
    bool tkClickMonitorSpeaker( STrack *t, const QString &button, const QString &item );
    /// ...and that head's Monitor menu (`which` = "speaker" | "arm"), spelled
    /// as SSMVMixerControl::tkDescribeMonitorMenu does. Empty when none.
    QString tkDescribeMonitorMenu( STrack *t, const QString &which );
    /// QBX-465: the LIVE head's ARM-button right-click menu, one item picked
    /// by its label path (SSMVMixerControl::tkPickArmMenu). False when the
    /// lane has no head or the menu has no such item.
    bool tkPickArmMenu( STrack *t, const QString &path );
    /// QBX-207: the arranger context menu's three seams, forwarded to the
    /// content view that owns the menu and the click state.
    void    tkAimMenu( STrack *track, offset_t at, SLink *clip,
                       int takeRow = -1 );
    QString describeMenu() const;
    bool    tkTriggerMenu( const QString &item );
    /**
     * QBX-209: THE FILE CHOOSER'S ANSWER, queued.
     *
     * "Insert sample" is the one item on the arranger menu whose handler
     * opens a MODAL QFileDialog, so unlike every other item it cannot simply
     * be triggered from a script: `QDialog::exec()` headless is a hang, not a
     * refusal. This queues what the chooser would have returned, so the REAL
     * slot runs with a real file and everything after the chooser -- the lane
     * it resolves, the position, the action it submits -- is production code.
     *
     * It is ONE-SHOT on purpose: a queued answer serves exactly one insert, so
     * a case cannot queue once and have a second trigger silently reuse it.
     * With nothing queued, test-case mode takes the "nothing selected" branch
     * rather than showing the dialog -- the same rule a modal confirmation
     * follows when it cannot be shown.
     */
    void tkQueueSampleFile( const QString &path ) { tkSampleFile_ = path; }
    /// QBX-206: ONE HELD drag of that track's fader; see
    /// SSMVMixerControl::tkDragFaderDb.
    bool tkDragFaderDb( STrack *t, double db, int steps );
    // Grip-drag `t`'s head and drop it on a LANE ROW: `nestOnto` drops on the
    // middle of that row (nest into it), otherwise on its top boundary (insert
    // above it; `targetRow` == rowCount() means "past the last lane"). Rows,
    // not pixels, so the script does not encode the current zoom — but the
    // real beginTrackDrag/updateTrackDrag/endTrackDrag run, which is where the
    // multi-track move arithmetic lives.
    bool tkDragTrackHead( STrack *t, int targetRow, bool nestOnto );

    // TEST ENTRY POINTS for the lane geometry. The heads are placed by
    // layoutControlColumn() while the lanes are drawn by the canvas; nothing
    // else can prove the two agree, and they only ever disagreed *after* some
    // event moved one of them — hence the knobs to move things first.
    void tkSetBaseTrackHeight( int h );      // vertical zoom, absolute
    void tkSetTopRow( int row );             // vertical scroll, in lanes
    // "" when every head sits exactly on its lane (same top, same height as
    // the painter uses, full column width), otherwise the first mismatch.
    QString tkCheckLaneAlignment() const;
    // TEST ENTRY POINT (fix/track-list-polish l): the vertical scrollbar's own
    // `maximum()`, in PIXEL units since fix/arranger-ui-fixes C (it used to be
    // row-index units — see verticalScrollMaximum()'s own comment for why the
    // old padding-row hack is gone). `tkSetTopRow()` above does NOT reproduce
    // the bug the padding fixed: it clamps only to `rowCount()-1` in ROW
    // terms and does not go through the pixel clamp `setTopPixel()` applies,
    // so a case that wants to test what a wheel scroll can actually reach
    // must read this number and scroll to IT (in pixels, via
    // `contentView()->setTopPixel()`), not to `rowCount()-1`.
    int tkVerticalScrollMaximum() const;
    // TEST ENTRY POINT (QBX-255): the HORIZONTAL scrollbar's own `value()`,
    // in project FRAMES -- the bar's domain since fix/arranger-ui-fixes B, so
    // it is directly comparable with `contentView()->getLeftOffset()`. The
    // canvas' pan is what the arranger SHOWS; this is what the THUMB says,
    // and the two silently disagreed after every project open because
    // arrangerDescribeView() could only ever report the canvas.
    int tkHScrollValue() const;
    // The automation half of that check (proposal 37 P6), defined in
    // sautomationlane.cpp: every Automation row must still name a lane the
    // model can resolve. A row left behind by a removed lane paints an empty
    // band indistinguishable from a flat one.
    QString checkAutomationRows() const;

    offset_t alignTime( offset_t );

    // The BASE lane height (vertical zoom scales this). Individual lanes may
    // differ — see rowHeight().
    int getTrackHeight() const;

    // --- flattened track-tree (depth-first) the arranger draws -----------
    // The view shows one lane per STrackRow. rows_ is rebuilt by refreshTrackTree
    // whenever the tree or a fold state changes; everything that used to index
    // the flat mixer (paint, hit-testing, drag, scrolling, the control column)
    // now indexes these rows.
    int rowCount() const { return rows_.size(); }
    const STrackRow *rowAt( int i ) const;

    // --- lane geometry (column space; add the ruler / subtract the scroll
    // via SMVActualView::laneTop() to reach view space) -------------------
    // rowTop( rowCount() ) is the total height, so the two are one call.
    // Heights are per-row: a track can be taller than its neighbours and a
    // track can own several lanes. Nothing may assume `row * trackHeight`.
    int rowTop( int row ) const;
    int rowHeight( int row ) const;
    int totalRowsHeight() const { return rowTop( rows_.size() ); }
    // The `qScrollVert_` maximum for a given visible-viewport height `availPx`
    // (fix/arranger-ui-fixes C, replacing fix/track-list-polish l's row-
    // granular version). Vertical scrolling is now PIXEL-granular, so this is
    // simply `max(0, totalRowsHeight() - availPx)` — the old "+1 row of
    // headroom" hack existed only because ROW granularity could not reach a
    // partially visible last row (the old `visibleRowCountFrom()` counted
    // such a row as fully "visible", stranding it below the fold with no
    // scroll room left). Pixel granularity reaches the true content bottom
    // directly, so no correction is needed. ONE definition, used by both
    // recalcPageStep() (a resize/zoom/height-scale change) and
    // nTracksChanged() (a track added/removed), so the two cannot compute two
    // different answers.
    int verticalScrollMaximum( int availPx ) const;
    // Row containing column-space y, or -1 past the last lane.
    int rowAtLaneY( int y ) const;

    // Per-track lane height, as a factor of the base height (UI-only state,
    // like the fold and take-lane sets). Relative to the base so that
    // vertical zoom keeps working uniformly. 1.0 = the plain lane height.
    // The bounds are STrack::LANE_HEIGHT_SCALE_MIN/MAX (proposal 46 M3) —
    // named here too because every gesture in this class reads them, and
    // spelled ONCE there because the loader must clamp a hand-edited file by
    // the same rule the mouse does.
    static const double LANE_SCALE_MIN;
    static const double LANE_SCALE_MAX;
    double trackHeightScale( const STrack * ) const;
    void setTrackHeightScale( STrack *, double scale );
    int rowIndexOfTrack( const STrack * ) const;
    // The sub-lane showing take `takeRow` of that track, which
    // rowIndexOfTrack cannot answer: it returns the composite lane, the first
    // row carrying the track, and the take rows follow it.
    int rowIndexOfTakeRow( const STrack *, int takeRow ) const;
    // Fold state now lives ON the track (STrack::isCollapsed(), fix/
    // track-list-polish m) so it survives save/load and needs no pruning of
    // its own — it dies with the object instead of outliving it in a
    // view-owned QSet. toggleTrackCollapsed() still owns the row rebuild.
    bool isTrackCollapsed( STrack *t ) const { return t && t->isCollapsed(); }
    void toggleTrackCollapsed( STrack * );
    // Take lanes (proposal 17 phase 3): per-track expanded state. It lived in
    // a QSet<STrack*> here until proposal 46 M3 moved it onto the track —
    // same argument, and the same author, as the fold set two rows up.
    bool isTrackTakesExpanded( STrack *t ) const;
    /// Does any track that HAS A ROW show its take lanes? The guard
    /// onArrangementChangedRows() uses; see its definition for why the rows
    /// are the right question and the old flag set was not.
    bool anyTakesExpandedInRows() const;
    void toggleTrackTakesExpanded( STrack * );

    // --- automation lanes (proposal 37 P6, design 6.1) -------------------
    // The painting, the gestures, the picker menu, the shown-lane set and the
    // testkit driver all live in timeline/src/sautomationlane.{h,cpp}; so do
    // the definitions of the five members below. That file is the whole
    // feature, and sstdmixerview.cpp keeps only the CALL SITES — this file is
    // already the largest in the app (CONTRACT, known debt).
    SAutomationLaneUi &automationUi();
    // THE PRUNE WALK IS GONE (proposal 46 M3). It existed because the fold
    // set, the take-lane set, the per-track height scales and the
    // shown-automation set were all `STrack*`-keyed containers here, which a
    // removed track would otherwise leave a dangling key in for a later track
    // allocated at the same address to inherit. All four now live on STrack
    // and die with it, so there is nothing left to prune — and with it goes
    // the failure mode proposal 45 AC4.6 found, where the walk did not reach
    // SYSTEM lanes and silently forgot the master lane's state on every single
    // row rebuild.
    void appendAutomationRowsFor( STrack *tk, SLink *lk, SObject *container,
                                  int depth );
    // Show / hide one automation lane on a track (the picker's and the
    // testkit's one entry point). Returns false only for a bad argument.
    bool showAutomationLane( STrack *t, const QString &target, int slotIndex,
                             bool show );
    // Arm clip-envelope (`cut:Gain`) editing. OFF by default, and that is
    // load-bearing: while it is off every clip-body gesture — move, slip,
    // duplicate, stretch — behaves exactly as it always has.
    void setClipEnvelopeEdit( bool on );
    // Testkit: the drag-clip-edge twin for an automation breakpoint. `owner`
    // is the index-path spelling every automation verb takes.
    bool dragAutomationPoint( const QString &owner, const QString &target,
                              int slotIndex, int take, offset_t time,
                              double value, offset_t toTime, double toValue,
                              Qt::KeyboardModifiers mods );
    // --------------------------------------------------------------------

    void refreshTrackTree();   // rebuild rows + control column + relayout + repaint
    // --------------------------------------------------------------------

    // --- multi-track selection -------------------------------------------
    // The arranger owns the selection GESTURES; the set itself lives on the
    // model (SStdMixer). One rule governs every track-level operation below:
    //
    //   a gesture aimed at a track that is PART of the selection acts on the
    //   whole selection; a gesture aimed at any other track acts on that track
    //   alone (and, for a click, replaces the selection with it).
    //
    // Otherwise "mute" on an unselected lane would silently hit lanes the user
    // is not pointing at.
    //
    // Modifiers on a head click: plain = select just this one, Ctrl = toggle
    // membership, Shift = select the lane range from the anchor (the last
    // plainly-clicked or Ctrl-clicked head) to this one. Read from the EVENT,
    // never from the live keyboard — same rule the clip gestures follow.
    void applyTrackSelectionClick( STrack *t, Qt::KeyboardModifiers mods );
    // Every visible lane's track between `a` and `b` inclusive, in lane order.
    QList<STrack *> tracksBetween( STrack *a, STrack *b ) const;
    // The tracks a gesture aimed at `clicked` acts on, in LANE ORDER (top
    // down). Empty when `clicked` is NULL.
    QList<STrack *> selectionTargets( STrack *clicked ) const;
    // `in`, minus every track that already has an ancestor in `in`. Structural
    // operations take the outermost track only — reparenting or removing a
    // folder carries its subtree, so acting on a child as well would either
    // double-apply or tear the subtree apart.
    static QList<STrack *> pruneNestedTargets( const QList<STrack *> &in );
    // Sort `in` by lane position. Order decides insertion slots, so every
    // multi-track operation sequences by it rather than by click order.
    QList<STrack *> orderByLane( const QList<STrack *> &in ) const;
    // The lane Ctrl+T's new track goes below: the LAST selected one by lane
    // position, falling back to the last lane the user aimed at. NULL when
    // there is nothing to be below. The CONTEXT MENU does not use this — it
    // aims at the lane it was opened on (SMVActualView::ctGlobalShow).
    STrack *newTrackReference_() const;
    // Insert a new track immediately BELOW `ref`, as its next sibling in the
    // same container. `ref == NULL` appends at the end of the arrangement,
    // which is what this used to do unconditionally.
    void addTrackBelow_( STrack *ref );
    // Pop the arranger's track context menu for `t` at a global position (the
    // track heads have no menu of their own — this is the same menu the
    // timeline canvas shows, aimed at a head).
    void showTrackContextMenu( STrack *t, const QPoint &globalPos );
    // Route a wheel event that landed on the track-head column (a head, one of
    // its child widgets, or the blank area below the last head) into the
    // arranger canvas, so the configured scroll/zoom gestures work there too.
    // Returns true when the gesture was consumed.
    bool wheelFromHead( QWheelEvent *ev );

    // Track-reorder drag, driven by a control's grip handle. beginTrackDrag()
    // arms the drag for the given control; updateTrackDrag()/endTrackDrag() take
    // a Y in qTrackControlBox_ coordinates. On release a move past the original
    // slot submits an SMoveTrackAction.
    void beginTrackDrag( SSMVMixerControl *control );
    void updateTrackDrag( int yInControlBox );
    void endTrackDrag( int yInControlBox );

    // --- CLEAN UP TAKES (plan 53 §6.3, QBX-195) --------------------------
    //
    // P6 shipped the sweep (`cleanup-takes`) and nothing that invoked it. This
    // is the one worker behind all three surfaces, and the scope is the only
    // thing they disagree about:
    //
    //   SelectionOrProject  the Edit menu and the Unused recordings dock's
    //                       button. The CLIP SELECTION, or -- with nothing
    //                       selected -- the whole project. One command whose
    //                       scope follows the selection, rather than two the
    //                       user has to choose between (ticket AC4).
    //   Tracks              the lane context menu: every take column on the
    //                       clicked track, and on the other selected tracks
    //                       when there are any. That menu is aimed at a lane
    //                       and already says out loud how many it acts on, so
    //                       it is the track-scoped surface.
    //
    // THE SELECTION IS TRANSLATED HERE AND NOT AT THE VERB, and that is a
    // layering fact rather than a choice: `objects/cut` may depend only on
    // {actions, model, objects/recplan, objects/wave, persistence}, so
    // `cleanup-takes` cannot see what is selected. It takes `clips=`, and the
    // caller turns a selection into one -- the same split `split-selection`
    // makes against `split-clip`.
    //
    // `scripted`, when non-null, is the answer the confirmation would have
    // given, and the dialog is skipped. That is the ONE seam a scripted run
    // uses; the alternative -- a test-mode branch inside this function --
    // would mean the interactive path and the gated path are not the same
    // code.
    //
    // Returns how many takes were removed. ZERO covers "nothing to do", "the
    // user cancelled" and "no project"; the log line tells them apart and no
    // caller needs to.
    struct CleanupTakesChoices {
        bool includeOriginals = false;
        bool files            = false;
    };
    enum class CleanupScope { SelectionOrProject, Tracks };
    int cleanupTakesGesture( CleanupScope scope,
                             const CleanupTakesChoices *scripted );

    /**
     * "HEAR ONE TAKE ALONE" (QBX-186) — the ONE answer, and the gesture over
     * it.
     *
     * `takeIsolateOffered` is why both exist as a pair: the take-lane context
     * menu asks it to decide its label and its enabled state, and
     * `isolateTakeGesture` asks the SAME function to decide whether to refuse.
     * A second copy of the test in the menu is how the two drift, and the menu
     * copy is the one no case can reach.
     *
     * It answers FALSE when the take already covers the whole column, because
     * there the plain extent-aware click does exactly what `whole="1"` would
     * (plan 53 §4.3 reduces to the same clear) and offering a second spelling
     * of one operation is worse than not offering it. It also answers false
     * for a clip that is not a take column and for a take that is not there.
     *
     * `isolateTakeGesture` submits `select-take whole="1"` and returns whether
     * it did. It is the whole of what the menu item's handler does, which is
     * what makes the gesture reachable from a script — the QAction's own label
     * and enabled flag are not, and nothing in the suite builds the arranger's
     * lane popup off screen.
     */
    bool takeIsolateOffered( const QList<int> &clipPath, int takeRow ) const;
    bool isolateTakeGesture( const QList<int> &clipPath, int takeRow );

public slots:
    void ctAddTrack();
    // Add a new track whose parent is the same container as the last visible
    // lane's track (the "track above" the blank area). Triggered by a double
    // click in the blank space below the track heads, and by a media-browser
    // drop landing on that same blank area. Routes through the undoable
    // SAction system. Returns the new track (still a valid pointer after the
    // reparent macro, which moves the SLink but never re-creates the STrack),
    // or NULL if there is no project to add to.
    STrack *ctAddTrackBelowLast();
    void ctRemoveTrack();
    // Grouping via the right-click menu / toolbar.
    void ctIndentTrack();    // nest the clicked track under its preceding sibling
    void ctOutdentTrack();   // move it out to its grandparent, after its parent
    void ctGroupTrack();     // wrap the clicked track in a new folder track
    void ctUngroupTrack();   // dissolve the clicked folder, promoting its children
    void ctInsertSample();
    // QBX-207: a two-bar MIDI clip on the clicked lane, at the clicked
    // position, snapped. Goes through the `insert-midi-clip` VERB, as
    // ctInsertSample() beside it goes through `add-sample` (QBX-209); both
    // snap the click with alignTime() (QBX-218).
    void ctNewMidiClip();
    void ctRemoveSample();
    void ctSplitSample();
    // --- clean up takes (plan 53 §6.3, QBX-195) -------------------------
    //
    // P6 shipped the sweep and no command for it. These are the commands; the
    // scopes and the one worker behind them are documented on
    // cleanupTakesGesture() above. Both of these are INTERACTIVE -- they put
    // the confirmation up and do nothing without it, which under
    // `--test-case` means they do nothing at all (SCleanupTakesDialog::ask).
    void ctCleanupTakes();
    void ctCleanupTakesTracks();
    // Proposal 41 M2, arranger surface: pack the current clip selection into
    // fragments, ONE PER LANE, leaving any lane that holds a single selected
    // clip alone (pack-selection). Named automatically -- no prompt.
    void ctPackClips();
    // Its inverse over the right-clicked clip, which must be the only
    // placement of its fragment asset (unpack-clips refuses a shared one).
    void ctUnpackClips();
    // Transpose the selected clips (or, with an empty selection, the
    // last-clicked one) by a signed offset in CENTS. One undo step per press.
    void ctPitchUp()       { nudgeClipPitch(  100.0 ); }
    void ctPitchDown()     { nudgeClipPitch( -100.0 ); }
    void ctPitchUpFine()   { nudgeClipPitch(   10.0 ); }
    void ctPitchDownFine() { nudgeClipPitch(  -10.0 ); }
    void ctAddLink();
    void setTimeGridSpec( const STimeGridSpec & );    
    // The project's tempo moved (bpmTempoChanged): re-derive the ruler grid.
    // A LISTENER, not a writer - the only tempo write is the set-tempo verb.
    void onProjectTempoChanged( double );
    // void scrollTo( QPoint &x );
    
signals:
    void timeGridSpecChanged( const STimeGridSpec & );

protected:
    // fix/arranger-ui-fixes B: the horizontal scrollbar's domain used to be a
    // fixed HSliderRange=2000-step index into [0, duration], quantising every
    // wheel notch and drag onto a dur/2000 grid and re-deriving a different
    // pan on the way back. The bar's domain is now FRAMES — the same unit
    // getLeftOffset() already speaks — so `qScrollHoriz_->value()` IS the
    // frame offset, with no lossy round trip through either converter. See
    // horizontalExtent(), avLeftOffsetChanged() and timeSliderMoved().
    void recalcPageStep();
    // The ONE definition of "put the thumb where the canvas is" (QBX-255),
    // called from recalcPageStep() so it also runs on the paths that never
    // emit leftOffsetChanged -- above all loadViewStateFromProject(), which
    // moves the canvas from inside SMVActualView's constructor, before this
    // class has connected that signal at all.
    void syncHScrollToCanvas_();
    // The scrollable horizontal TIMELINE EXTENT, in project frames: at least
    // the content duration, at least far enough to cover the current pan plus
    // one visible span (so an unbounded wheel-pan past the last clip always
    // has a scrollbar that can already reach it — recalculated on every
    // leftOffsetChanged, which now includes the wheel path), and never below
    // a floor so an empty/near-empty arrangement (duration <= 1 frame) still
    // has a sane domain instead of a degenerate near-[0,1] one.
    offset_t horizontalExtent() const;
    // Watches qTrackControlBoxHolder_ for double-clicks in its blank area
    // (below the track heads) to spawn a new track.
    bool eventFilter( QObject *watched, QEvent *event ) override;

    // Track header resizing via draggable divider
    void mousePressEvent( QMouseEvent *event ) override;
    void mouseMoveEvent( QMouseEvent *event ) override;
    void mouseReleaseEvent( QMouseEvent *event ) override;
    void updateDividerCursor( const QPoint &pos );

protected slots:
    void viewResized();

private slots:
    void contentDurationChanged( length_t newDuration );
    void nTracksChanged();
    // Clip-level edits (add-take/remove-take) change the take-row count of an
    // expanded track without any track-structure signal; resync the rows on
    // every applied action, cheaply when nothing changed.
    void onArrangementChangedRows();
    void timeSliderMoved( int newValue );
    void trackSliderMoved( int newValue );
    // AC-g1: arms qContent_'s follow-hold. Wired to qScrollHoriz_'s
    // actionTriggered(int), NEVER to valueChanged(int) (that is
    // timeSliderMoved's job, above) -- actionTriggered fires only for a
    // user-driven step/page/drag on the WIDGET itself (QAbstractSlider never
    // raises it from a plain setValue() call), which is exactly what
    // distinguishes "the user touched the scrollbar" from "followLocator()
    // moved it to mirror an auto re-page". Wiring this to valueChanged would
    // have the auto-follow re-arm its own hold through the scrollbar's mirror
    // and disable following after the very first re-page.
    void onHScrollUserAction( int action );
    void zoomOutHor();
    void zoomInHor();
    void zoomOutVert();
    void zoomInVert();
    void avLeftOffsetChanged( offset_t );
    void addMixerControl( int, STrack & );
    void removeMixerControl( int, STrack & );
    // Re-sequence the control column to match the model's (reordered) track
    // order without adding/removing controls.
    void tracksReordered();

private:
    // Transpose every target clip by `cents`, as ONE undoable step: each clip
    // gets its OWN absolute target (its current pitch + cents), so clips that
    // sat at different pitches stay different. Targets are the current
    // selection, or the last-clicked clip when nothing is selected.
    void nudgeClipPitch( double cents );

    // Symbolic constants for the screen layout.
    enum {
        GLROW_TOTAL_ZOOM = 3,
        GLCOL_TOTAL_ZOOM = 4,

        GLROW_VZOOM_OUT = 0,
        GLCOL_VZOOM_OUT = 4,
        GLROW_VSCROLL = 1,
        GLCOL_VSCROLL = 4,
        GLROW_VZOOM_IN = 2,
        GLCOL_VZOOM_IN = 4,       
        
        GLROW_HZOOM_OUT = 3,
        GLCOL_HZOOM_OUT = 1,
        GLROW_HSCROLL = 3,
        GLCOL_HSCROLL = 2,
        GLROW_HZOOM_IN = 3,
        GLCOL_HZOOM_IN = 3,
        
        GLROWSTART_CONTENT = 0,
        GLROWSTOP_CONTENT = 2,
        GLCOLSTART_CONTENT = 1,
        GLCOLSTOP_CONTENT = 3,
        
        GLROWSTART_TRKCTRL = 0,
        GLROWSTOP_TRKCTRL = 3,
        GLCOLSTART_TRKCTRL = 0,
        GLCOLSTOP_TRKCTRL = 0,

        GLROWSTRETCH_0 = -1,
        GLROWSTRETCH_1 = 100,
        GLROWSTRETCH_2 = -1,
        GLROWSTRETCH_3 = -1,

        // Column 0 (track control): allow expansion up to max width constraint (a)
        GLCOLSTRETCH_0 = 1,
        GLCOLSTRETCH_1 = -1,
        GLCOLSTRETCH_2 = 100,
        GLCOLSTRETCH_3 = -1,
        GLCOLSTRETCH_4 = -1
    };
    
    friend class SMVActualView;

    QGridLayout *qGridLayout_;
    QScrollBar *qScrollVert_;
    QScrollBar *qScrollHoriz_;   
    SMVActualView *qContent_;
    // A drag-clip-edge `phase="press-move"` left held (QBX-466): where its
    // last move put the pointer, so `phase="release"` lets go right there.
    bool heldClipDrag_ = false;
    int  heldClipDragX_ = 0;
    int  heldClipDragY_ = 0;
    Qt::KeyboardModifiers heldClipDragMods_ = Qt::NoModifier;
    QToolButton *qHZoomIn_, *qHZoomOut_;
    QToolButton *qVZoomIn_, *qVZoomOut_;
    QToolButton *qZoomTotal_;

    SStdMixer *model_;

    // QBX-301 (shell CONTRACT inv. 72): the connections whose SENDER OUTLIVES
    // THE MODEL -- SApplication's globalLocatorMoved and locatorAdvanced (to
    // qContent_) and SSettings::changed (to qContent_'s wheel config). Every
    // other sender this view and its lane area listen to is the mixer, its
    // project, or one of the view's own children, and those connections go
    // when that sender dies. These do not: a view is retired with
    // deleteLater() (SViewTabs::onRootDestroyed, SMainWindow::closeProject),
    // a --test-case run never delivers DeferredDelete, and the project is
    // deleted synchronously -- so a retired view outlived its mixer and the
    // next locator tick read the freed mixer through rootName(). They are cut
    // when the MODEL is destroyed, the one moment that ends what model_
    // refers to. SMVActualView appends its own (it is a friend).
    QList<QMetaObject::Connection> outlivingConnections_;
    void onModelDestroyed_();

    // Persistent actions so their keyboard shortcuts work whenever the arranger
    // is up (a context-menu-only action's shortcut never fires). Also shown in
    // the right-click menu.
    QAction *actNewTrack_;       // Ctrl+T
    QAction *actInsertSample_;   // Ctrl+Return

    // QBX-209: the queued answer for "Insert sample"'s file chooser, consumed
    // by the first ctInsertSample() after it is set. See tkQueueSampleFile.
    QString tkSampleFile_;

    // "Insert sample" once the file is known -- the half shared by the chooser
    // and by a queued answer.
    void insertSampleFile_( STrack *track, const QString &filePath );
    QAction *actSplit_;          // S
    QAction *actRemoveSample_;   // Delete
    QAction *actPitchUp_;        // +   (one semitone)
    QAction *actPitchDown_;      // -
    QAction *actPitchUpFine_;    // Shift++ (10 cents)
    QAction *actPitchDownFine_;  // Shift+-

    bool snapToTimeGrid_;
    STimeGridSpec timeGridSpec_;
    SSnapSpec *currentSnapSpec_;

    // qTrackControlBox_ is a fixed VIEWPORT: the holder's layout owns its
    // geometry and it never moves. The heads inside it carry the scroll
    // offset (see layoutControlColumn) and are clipped by it. Moving the box
    // instead would be silently undone by the next layout activation.
    QWidget *qTrackControlBoxHolder_;
    QWidget *qTrackControlBox_;
    QVector<SSMVMixerControl*> *controlArray_;
    // Row index of controlArray_[i]. Sub-lane rows carry no head, so the two
    // vectors are NOT index-parallel with rows_ — never assume they are.
    QVector<int> controlRow_;

    // Flattened track tree + per-track fold state (UI-only).
    QVector<STrackRow> rows_;
    // Prefix sums of the row heights: rowTop_[i] is the top of row i in
    // column space, rowTop_[rowCount()] the total. Rebuilt with rows_ and
    // whenever the base height or a per-track scale changes.
    QVector<int> rowTop_;
    // takesExpanded_ / trackScale_ retired by proposal 46 M3: the state is
    // STrack::takesExpanded() / STrack::laneHeightScale() now, so it survives
    // a save/load and needs no pruning.
    // The automation UI (proposal 37 P6). Created lazily by automationUi() so
    // a view that never shows a lane pays nothing.
    SAutomationLaneUi *autoUi_ = nullptr;
    void rebuildRows();
    void rebuildRowGeometry();      // recompute row heights + rowTop_
    int  rowHeightOf( const STrackRow & ) const;
    void rebuildControlColumn();
    // Re-anchor the vertical scroll onto the row nearest a given FRACTION of
    // the (just-changed) total row height (fix/arranger-ui-fixes C item 7).
    // Used by every call site reacting to a ZOOM or STRUCTURAL change, where
    // the OLD row index can no longer be trusted (its height, or its very
    // existence, may have changed) but "roughly this far down" still names a
    // stable position. Snaps to that row's own top pixel rather than leaving
    // a raw fractional one: only a REAL sub-row pixel scroll (a wheel notch,
    // a drag) is meant to land off a row boundary, so every OTHER geometry
    // invariant row-granular scroll always held (including the
    // layoutControlColumn() ruler-straddle guard staying quiet) keeps
    // holding here too. `frac` is captured by the CALLER before its rebuild,
    // from the OLD totalRowsHeight()/getUpperLeftY() — this only applies it.
    void reanchorScrollByFraction( double frac );

public:
    // Place every head at its lane: y = laneTop(row), height = the lane group
    // (the track lane plus any sub-lanes hanging off it). THE single place
    // head geometry is decided — call it after anything that moves a lane.
    void layoutControlColumn();
    // Column-space y of a row's top / the row under a column-space y. The
    // control column shares the canvas' vertical origin, so these are
    // laneTop()/rowAtViewY() by another name; the drag code speaks this space.
    int controlYOfRow( int row ) const;
    int rowAtControlY( int y ) const;
    // Height of the head for the track lane at `row`: that lane plus every
    // sub-lane attached to it, so a track owning several lanes gets one head
    // spanning all of them.
    int laneGroupHeight( int row ) const;
    // The ONE row whose lane group may legally straddle the ruler band under
    // pixel-granular scroll (fix/arranger-ui-fixes C item 5) — see
    // layoutControlColumn()'s definition for the full reasoning. Shared with
    // tkCheckLaneAlignment() so the two cannot disagree about which head is
    // clamped.
    int rulerStraddleHeadRow() const;

    // Track header resizing (Phase 3 UI)
    static constexpr int TRACK_CTRL_WIDTH_MINIMAL = 120;
    static constexpr int TRACK_CTRL_WIDTH_STANDARD = 450;
    int getTrackControlWidth() const { return trackControlWidth_; }
    void setTrackControlWidth( int width );
    void saveTrackControlWidth();
    void loadTrackControlWidth();

private:
    int trackControlWidth_ = 120;  // Current width in pixels
    bool trackHeaderDragActive_ = false;
    int trackHeaderDragStartX_ = 0;
    int trackHeaderDragStartWidth_ = 0;
    /// Proposal 45 AC4.2: the master row's presence disagrees with the model.
    /// Since QBX-104 it asks about the send lanes too.
    bool systemRowsOutOfDate() const;
    /// ONE LANE's rows: its composite lane, its take sub-lanes, its automation
    /// sub-lanes, in that order. WHICH lanes there are is
    /// `slaneorder::flattenTrackLanes` (proposal 48 M0 / D1), shared with the
    /// mixer pane; this is the ROW fold the pane has no use for.
    void appendRowsForLane( const slaneorder::Lane &lane );
    // Resolve a drag drop at control-column y: *onto = the lane's track if the
    // pointer is over a lane's middle (nest), else NULL; *topSlot = insertion
    // index among top-level tracks (reorder / pop-to-top).
    void resolveDrop( int y, STrack **onto, int *topSlot ) const;

    // Track-reorder drag state. dragControl_ is the control being dragged (NULL
    // when not dragging); dropIndicator_ is a thin line marking the insertion
    // slot. Helper insertSlotAt() maps a Y to a 0..n insertion gap.
    SSMVMixerControl *dragControl_;
    QWidget *dropIndicator_;
    int insertSlotAt( int yInControlBox ) const;

    // Pivot for Shift-click range selection: the last head clicked WITHOUT
    // Shift. Kept here rather than on the model because it is a gesture
    // detail — the model only knows the resulting set and its primary.
    QPointer<STrack> selectionAnchor_;

    // One structural step of the grouping gestures, applied to a single track
    // and re-resolving its path first (each step shifts the indices the next
    // one would have used). Return false when the step does not apply.
    bool indentOne_( STrack *t, const QList<STrack *> &alsoMoving );
    bool outdentOne_( STrack *t );
    // ungroupOne_ moved to app/timeline/strackgestures.h (proposal 48 M4).
};


#endif


