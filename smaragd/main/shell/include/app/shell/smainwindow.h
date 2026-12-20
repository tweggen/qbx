
#ifndef _SMAINWINDOW_H_
#define _SMAINWINDOW_H_

#include <qmainwindow.h>
#include <qmenubar.h>
#include "tw/graph/tw303aenv.h"   // offset_t (used in the signatures below)
#include "tw/metering/tw_level_scan.h"   // twLevelSampleSet (grabLevelMeter)
#include <QString>
#include <QVariant>
#include <QDoubleSpinBox>
#include <QPointer>
#include <vector>
// #include <qpopupmenu.h>

class SObject;
class SProject;
class QAction;
class QActionGroup;
class QLabel;
class QMimeData;
class QToolBar;
class SRecordingProgressDialog;
class SGridToolbar;
class SExternFileList;
class SLogView;
class SLevelMeter;
class STrackDetailPanel;
class SClipPropertiesPanel;
class SUnusedRecordingsView;
class SEventEditorDock;
class SMVActualView;
class STransportReadout;
class SVirtualKeyboardDock;
class SMediaBrowserPanel;
class SMixerPane;
class SFeelFlowPuppetWidget;

class SMainWindow
    : public QMainWindow
{
    Q_OBJECT
public:

    // The view shell (proposal 09 §2). Public so the testkit can assert the
    // tab set without reaching through the central widget by cast.
    class SViewTabs *viewTabs() const { return viewTabs_; }

    // For the testkit (`assert-unsaved-changes`): the undo stack's clean bit,
    // the same one promptSaveUnsavedChanges() reads before deciding whether
    // to prompt at all. NOT a forward to the private hasUnsavedChanges() —
    // that also gates on `currentProject_`, THIS WINDOW's own notion of "a
    // project is open" (set by fileNew()/openProjectFile()/
    // adoptCurrentProject()), which a `--test-case` run never populates: the
    // runner puts the project on SApplication directly and never routes it
    // through this window. See saction.h's `marksProjectClean()` and
    // SMainWindow::saveToPath() for what keeps the stack's clean bit honest
    // after a save.
    bool unsavedChangesForTest() const;

    // The shell, BUILDING it if this is the first thing to ask. The shell is
    // created lazily with the master editor, so a script that has not yet
    // touched the arranger has none -- the same laziness ensureArranger_()
    // exists for, exposed because assert-tab-set asks about the shell itself
    // rather than about a view inside it.
    class SViewTabs *ensureViewShell();
    SMainWindow();
    virtual ~SMainWindow();

    // Startup: open the newest still-existing entry from the recent list, if
    // any. Leaves an empty workspace when there is nothing to restore.
    void openMostRecent();

    // RUN-MODE entry point (--run-actions): SActionRunner builds/loads the
    // script's project straight on SApplication (SActionRunner::run(),
    // teardownProject=false) and never routes it through fileNew()/
    // openProjectFile(), so this window's own currentProject_ would
    // otherwise stay null and no central widget, dock or window title would
    // ever bind to it -- ensureArranger_()'s comment describes the same gap
    // for a single testkit call. Call once, after the script has run, to make
    // the kept project (SApplication::getCurrentProject()) this window's
    // project: the same binding openProjectFile() does after a successful
    // load, minus the load itself. A no-op when there is no current project,
    // or it is already bound. From here on the project rides the ordinary
    // File->Close path (closeEvent() -> closeProject()) for its teardown,
    // exactly like an interactively opened one.
    void adoptCurrentProject();

    // Startup: a non-invasive open/close probe of the CONFIGURED output
    // device (twSpeaker::probeOutputDevice()), run once the window is up.
    // Called ONLY from main.cpp's interactive branch — never under
    // --test-case or --run-actions, so a headless run never reaches the
    // dialog this can trigger (SApplication::notifyAudioOutputUnavailable()
    // is itself also guarded on isTestCaseMode(), belt and suspenders). A
    // failure falls back to "no output" (see twSpeaker::startOutput()'s
    // contract) and reports through the same path a failed Play uses.
    void checkAudioOutputAtStartup();

    // TEST ENTRY POINT: forward a clip-edge drag to the arranger, which runs it
    // through its real mouse handlers. Lives here because the testkit module may
    // not include app/timeline (see tools/check_layering.py); shell may.
    // See SStdMixerView::dragClipEdge for the semantics and its limits.
    // grabWhere: 0 = start edge, 1 = end edge, 2 = body (SStdMixerView::ClipGrab).
    // The HOVER twin of dragClipEdge (proposal 43 N5 UI): one synthesized
    // MouseMove at the same grab point, so a script can assert what the app
    // reports is under the pointer.
    bool hoverClipEdge( int rowIdx, int clipIdx, int grabWhere );
    // QBX-147/148 (assert-fade-handles): where a clip's fade handles are
    // DRAWN and where hover and press FIND them, pixel by pixel. `w`/`h` > 0
    // size the canvas first (the overlay verbs' sizing), so a case controls
    // what is visible.
    QString describeFadeHandles( int rowIdx, int clipIdx, int w, int h );
    bool dragClipEdge( int rowIdx, int clipIdx, int grabWhere, offset_t dropTime,
                       bool upperHalf, Qt::KeyboardModifiers mods = Qt::NoModifier,
                       int phase = 0 );

    // TEST ENTRY POINT: arranger lane geometry — move the view (zoom / scroll /
    // per-track lane height / take lanes), then check that the track heads
    // still sit exactly on their lanes. Same routing reason as dragClipEdge:
    // testkit may not include app/timeline, shell may.
    // Any argument may be left at its "no change" value (-1 / 0).
    bool arrangerSetLaneView( int laneScaleRow, double laneScale,
                              int toggleTakesRow, int baseTrackHeight,
                              int topRow );
    // TEST ENTRY POINT (fix/track-list-polish m): drive the horizontal zoom
    // (`SMVActualView::setSecondWidth`) and/or pan (`setLeftOffset`, project
    // frames) directly — the same calls the zoom buttons and the wheel make,
    // which is exactly what triggers a save (SMVActualView's
    // secondWidthChanged/leftOffsetChanged -> saveViewStateToProject()).
    // `secondWidth` <= 0 or `scrollX` < 0 leaves that one untouched.
    bool arrangerSetZoomPan( double secondWidth, qlonglong scrollX );
    // "" when aligned, else a description of the first mismatch. A null
    // QString with no arranger at all is reported as an error by the caller.
    /// Proposal 45 AC4.1: the arranger's LANE ROW count; -1 with no arranger.
    int arrangerRowCount();
    QString arrangerLaneAlignment();

    // TEST ENTRY POINT (fix/track-list-polish l): scroll the vertical
    // scrollbar to its OWN maximum — in PIXELS since fix/arranger-ui-fixes C
    // (the number a real mouse wheel is capped by — see SStdMixerView::
    // tkVerticalScrollMaximum()'s comment on why tkSetTopRow(rowCount()-1)
    // would not test this) — and report
    // "maxScroll=<int>|lastRowBottom=<int>|canvasHeight=<int>|fullyVisible=
    // true|false" — the numeric form of "does the true last track end up
    // fully visible at the scrollbar's own limit". "" when there is no
    // arranger or no rows.
    QString arrangerDescribeScrollRange();

    // TEST ENTRY POINT: build the REAL track head at `headHeight` and return its
    // meter's SLevelMeter::describe() string. Goes through the shell because the
    // testkit may not include app/timeline (testkit CONTRACT inv. 5 — the same
    // reason drag-clip-edge lands here), and it is the only automated coverage
    // the meter's density rules can have. Empty string on failure.
    // trackPath is an index-path from the root mixer ("2", "0,1"), so a track
    // NESTED inside a folder can be described. A one-element path is exactly the
    // old top-level index, which is what keeps existing callers spelling-compatible.
    // headWidth <= 0 uses SMV_TRACK_CTRL_WIDTH, the minimal column. Proposal 36
    // B8 needs BOTH widths: the head reshapes on width as well as height
    // (wideMode_ lays the fader and the meter down), so a density claim made at
    // one column width is half a claim.
    QString describeTrackMeter( const QString &trackPath, int headHeight,
                                int headWidth = 0 );
    // TEST ENTRY POINT: paint that same head into a PNG (AC B8.4's evidence).
    bool grabTrackHead( const QString &trackPath, const QString &path,
                        int headHeight, int headWidth,
                        const twLevelSampleSet &level );
    // Testkit: drive the arranger's Group/Ungroup gestures on a lane addressed
    // by index-path, so a NESTED lane can be exercised.
    bool groupTrackGesture( const QString &trackPath, bool ungroup );

    // TEST ENTRY POINT: double-click a clip in the arranger through its real
    // mouse handlers (drag-clip-edge's twin, same routing reason). An EVENT
    // (MIDI) clip opens the event editor for it; a CONTAINER clip (anything
    // painted blue) resolves through SMVActualView::tryOpenContainerClip();
    // any other clip is a genuine no-op success.
    bool doubleClickClip( int rowIdx, int clipIdx );
    // TEST ENTRY POINT: doubleClickClip()'s twin for a double-click that may
    // hit no clip — clickLane()'s twin for a DOUBLE click. The only route to
    // double-clicking a bare folder lane (see SStdMixerView::doubleClickLane).
    bool doubleClickLane( const QString &trackPath, offset_t time,
                          Qt::KeyboardModifiers mods = Qt::NoModifier );

    // Testkit: the multi-track selection. selectTrackGesture() is one REAL
    // head click with modifiers (plain / ctrl / shift), so the click semantics
    // themselves are what runs; toggleTrackHead() presses a head's M/S/R
    // button, so a broadcast over the selection is what runs. Both address the
    // lane by index-path and go through the shell because testkit may not
    // include app/timeline (testkit CONTRACT inv. 5).
    bool selectTrackGesture( const QString &trackPath, Qt::KeyboardModifiers mods );
    bool toggleTrackHead( const QString &trackPath, const QString &which, bool on );
    // ...and the head's MONITOR SPEAKER (QBX-143): a left click on the real
    // button, or (button "right") the item `item` of the menu its right-click
    // opens; and that head's Monitor menu described ("speaker" | "arm").
    bool clickMonitorSpeaker( const QString &trackPath, const QString &button,
                              const QString &item );
    QString describeMonitorMenu( const QString &trackPath, const QString &which );
    // ...and one item of the head's ARM-button right-click menu, by its label
    // path ("Input device > <device> > Mono > 2"), QBX-465.
    bool pickArmMenu( const QString &trackPath, const QString &path );
    // ...and a grip-drag of a head onto a lane row (nest) or onto its top
    // boundary (reorder / pop out), which is the only route to the multi-track
    // move arithmetic in endTrackDrag.
    bool dragTrackHead( const QString &trackPath, int targetRow, bool nestOnto );
    // ...and a synthetic Home/End key press straight to that lane's LIVE
    // fader (item j), through the shell for the same reason. `key` is
    // "Home" or "End"; false for an unknown track path or key name.
    /// Proposal 45 AC4.4: drive a lane's HEAD fader to `db`; false when the
    /// lane has no head (hidden, or inside a collapsed folder).
    bool setHeadFaderDb( const QString &trackPath, double db );
    bool sendFaderKey( const QString &trackPath, const QString &key );
    /// QBX-206: ONE HELD fader drag on that lane's head, `steps` ticks long.
    bool dragFader( const QString &trackPath, double db, int steps );
    /// QBX-207: aim the arranger's context menu at (lane, time, optional
    /// child clip index; < 0 = none) and read what it offers. `takeRow` >= 0
    /// aims the SUB-LANE showing that take instead of the track's own lane
    /// (QBX-211), which is where "Play <take> alone" lives.
    QString describeArrangerMenu( const QString &trackPath, offset_t at,
                                  int clipIndex, int takeRow = -1 );
    /// ...and perform one of its items by name. False when the menu does not
    /// offer it, or offers it GREYED.
    bool triggerArrangerMenu( const QString &trackPath, offset_t at,
                              int clipIndex, const QString &item,
                              int takeRow = -1 );
    /// QBX-209: queue the answer "Insert sample"'s modal file chooser would
    /// have given, so the next trigger of that item runs the real slot.
    bool queueSampleFile( const QString &path );

    // TEST ENTRY POINT: a real click (press+release, no move) into a track's
    // LANE — the clip-drawing area, not the head — at `time`. Runs the same
    // mouse handlers dragClipEdge does; see SStdMixerView::clickLane. Lands on
    // a clip if one covers `time`, empty lane space otherwise.
    bool clickLane( const QString &trackPath, offset_t time,
                    Qt::KeyboardModifiers mods = Qt::NoModifier );
    // TEST ENTRY POINT (QBX-324): one key press on the ACTIVE arranger's lane
    // area, through the shortcut map; see SStdMixerView::tkPressKey. False
    // when there is no arranger or the key name is unknown.
    bool pressArrangerKey( const QString &key, QString *taken = nullptr );
    // TEST ENTRY POINT (QBX-229): one real rubber-band drag across the
    // arranger's lanes; see SStdMixerView::bandSelect. False when either
    // track path names no lane, or the press did not arm a band.
    bool bandSelect( const QString &fromTrack, int fromTakeRow, offset_t fromTime,
                     const QString &toTrack, int toTakeRow, offset_t toTime,
                     Qt::KeyboardModifiers mods = Qt::NoModifier );

    // TEST ENTRY POINT (AC-g1): a real QWheelEvent to the arranger canvas —
    // see SStdMixerView::wheelScroll. `mods` picks the gesture the wheel
    // performs (Shift = pan by default); `deltaY` is angleDelta units.
    bool wheelScrollArranger( int deltaY,
                              Qt::KeyboardModifiers mods = Qt::NoModifier );

    // TEST ENTRY POINT (AC-a3, `select-all`): Ctrl-A, driven through the SAME
    // two-step dance real Qt input goes through — a ShortcutOverride offered
    // to the current FOCUS WIDGET first, then either that widget's own
    // keyPressEvent (a piano roll bound clip, a QLineEdit's own text) or, when
    // nothing claims the override, this window's "Select All" QAction, exactly
    // as a real keystroke would fall through to it. There is no general
    // "send-shortcut" verb (only this one binding is needed today); a second
    // shortcut earns its own entry point rather than a generic key-sequence
    // parser nothing else uses. Hard-codes Qt::ControlModifier — the box this
    // suite runs on is Linux/Windows-shaped, where QKeySequence::SelectAll IS
    // Ctrl-A (macOS's Cmd binding is untested here).
    //
    // KNOWN GAP: QApplication::focusWidget() is always null in a --test-case
    // run, because the main window is never SHOWN there (proposal 38 trap
    // T10's rule, unrelated to this feature). So this verb can only ever
    // exercise the ARRANGER default branch headlessly — the piano roll's own
    // ShortcutOverride (SPianoRollView::event()) is real production code,
    // reviewed and consistent with the same technique a QLineEdit already
    // relies on, but is NOT reachable from a qxa script; it needs a shown
    // window to hand-verify.
    bool sendSelectAllShortcut();

    // The Ctrl(Cmd)+Shift+A twin of the above, for the same reason and
    // through the same fork: a ShortcutOverride offered to the focus widget
    // first (the piano roll claims it and clears its OWN note selection),
    // falling through to the window's "Select None" QAction (Edit menu,
    // Ctrl+Shift+A) which clears the ACTIVE arranger's clip selection as one
    // undoable SClearSelectionAction. Same KNOWN GAP as sendSelectAllShortcut
    // above: QApplication::focusWidget() is always null in a --test-case run,
    // so this verb can only ever exercise the arranger branch headlessly.
    bool sendDeselectAllShortcut();

    // TEST ENTRY POINT: the split command ('s' / "Split object"), unchanged
    // from what a real keypress or menu click runs — SStdMixerView::
    // ctSplitSample() is a public slot, so this just calls it. Splits every
    // clip in the CURRENT SELECTION whose extent strictly contains the
    // locator, or (selection empty) the last-clicked clip.
    bool splitSelectionGesture();

    // TEST ENTRY POINT (QBX-243): the arranger's clip-transpose keys ("+",
    // "-", Shift for 10 cents), by TRIGGERING the active arranger's own
    // QAction for that step -- the object the key sequence is bound to -- so
    // the slot, the target resolution and the submit are production code.
    // `cents` must be one of +100, -100, +10, -10; anything else is refused.
    bool nudgeClipPitchGesture( int cents );

    // TEST SEAM (QBX-243): SClipPropertiesPanel::describe() on the dock's own
    // panel, refreshed first. Empty when there is no panel.
    QString describeClipProperties();

    /**
     * TEST ENTRY POINT and the MENU's own route: the clean-up sweep's gesture
     * (plan 53 §6.3, QBX-195).
     *
     * `tracksScope` picks the lane context menu's scope (every take column on
     * the clicked and selected tracks) over the Edit menu's (the clip
     * selection, or the whole project when nothing is selected).
     *
     * `scripted` is what makes this gateable at all. A `--test-case` run can
     * never dismiss a modal, so the interactive path answers "cancel" there
     * (SCleanupTakesDialog::ask) -- which is correct, and would make the sweep
     * unreachable from a script. With `scripted = true` the two answers are
     * supplied instead of asked for, and everything else -- the scope
     * resolution, the selection-to-`clips=` translation, the plan, the submit
     * -- is the same code the menu runs. A case that wants to gate the CANCEL
     * branch drives the interactive path instead.
     *
     * Returns the number of takes removed; 0 for nothing to do, for cancelled
     * and for no arranger, which the log tells apart.
     */
    int cleanupTakesGesture( bool tracksScope, bool scripted,
                             bool includeOriginals, bool files );

    /**
     * TEST ENTRY POINT and the MENU's own route: Edit > "Purge unused
     * clips..." (QBX-319).
     *
     * Reads `sunusedclips::list()`, asks which rows to release, and submits
     * ONE `purge-unused-clips rows=...`. `scriptedRows` null is the menu:
     * the confirmation is asked (SPurgeUnusedClipsDialog::ask), and under
     * `--test-case` it declines, so nothing is released. Non-null supplies
     * the ticked rows instead of asking, and everything else is the menu's
     * code. Returns how many clips were released; 0 for nothing to purge,
     * declined, or nothing ticked, which the log tells apart.
     */
    int purgeUnusedClipsGesture( const QList<int> *scriptedRows );
    /// TEST SEAM: whether the Edit menu item is enabled, read as a user meets
    /// it -- the Edit menu's aboutToShow() is emitted first, so the seam reads
    /// what the menu's own refresh decided, through the menu's own connection.
    bool purgeUnusedClipsMenuEnabled();
    /// TEST SEAM: trigger the Edit menu item. Emits aboutToShow() and then
    /// REFUSES a disabled item itself (QAction::trigger() fires a disabled
    /// action too). Returns whether it fired.
    bool triggerPurgeUnusedClipsMenu();

    /**
     * TEST ENTRY POINT: "hear one take alone" (QBX-186).
     *
     * The whole of what the take-lane context menu item's handler does, so a
     * case can drive the GESTURE and not only the verb beneath it. Returns
     * whether the isolate was submitted; false means the arranger refused it,
     * which it does when the take already covers the whole column or is not
     * there. What stays unreachable is the QAction itself — its label and its
     * enabled flag — because nothing in the suite builds the arranger's lane
     * popup off screen; the DECISION behind the enabled flag is this call's
     * return value and is gated.
     */
    bool isolateTakeGesture( const QString &clipRef, int takeRow );

    // TEST ENTRY POINT: paint a level meter carrying a known level into a PNG.
    // The ONLY coverage of SLevelMeter::paintEvent — the describe() assertions
    // check the geometry maths, but nothing else proves the widget draws. Returns
    // false if the grab or the save fails.
    // The set form paints one bar PER LANE (proposal 36 B8), so a stereo grab
    // shows two bars at their own heights rather than one folded one.
    bool grabLevelMeter( const QString &path, const twLevelSampleSet &s,
                         bool vertical, int w, int h );

    // TEST ENTRY POINT (proposal 39 M1): collect the envelope a CLIP's own
    // renderer DRAWS over a timeline window, into `out` (resized to `width`).
    // `clipPath` is an index-path to the clip's SLink, the spelling slip-clip
    // and assert-clip-channels use. Returns false when the path names no clip,
    // the clip has no inline renderer, or the renderer produced no envelope
    // (an event clip: SObjectRenderer::collectEnvelope defaults to false).
    //
    // Here for the same reason describeTrackHead and drag-clip-edge are:
    // testkit may not include app/timeline (testkit CONTRACT inv. 5), and the
    // point of the verb is that the SAME call the painter makes is what runs.
    // It needs NO arranger and NO painter - a collect is expressed on a time
    // window, not on a QPainter (see SEnvelopeWindow).
    // TEST ENTRY POINT (proposal 09 §15): where the playhead IS in the view
    // OPEN for `rootName` (empty = the master). `pos` is that view's own
    // position — the transport's locator in the master, the DERIVED position
    // in an arrangement tab — and `sounding` is false when the arrangement is
    // not being heard and the cursor is resting. False means no tab is open
    // for that root: this OPENS NOTHING, because an assertion that creates the
    // thing it measures measures nothing.
    //
    // Here for the same reason collectClipEnvelope is: testkit may not include
    // app/timeline (testkit CONTRACT inv. 5), and the point of the verb is
    // that it reads the REAL view rather than re-deriving the number.
    //
    // `inView` (QBX-237), when given, is whether that cursor lies inside the
    // view's visible span -- what follow-the-playhead keeps true.
    bool viewPlayheadFor( const QString &rootName, offset_t &pos,
                          bool &sounding, bool *inView = nullptr ) const;
    // QBX-237 TEST ENTRY POINT (`advance-follow-clock`): move the ACTIVE
    // arranger's follow-hold clock forward by `ms`, so a case steps across
    // the 5 s hold without waiting for it. False with no arranger.
    bool advanceArrangerFollowClock( qint64 ms );
    // QBX-142 TEST SEAMS (`assert-follow`, `advance-locator viewFraction=`):
    // the ACTIVE arranger's SMVActualView::describeFollow() (empty with no
    // arranger), and the frame `fraction` of the way across its visible span
    // (false with no arranger).
    QString describeArrangerFollow();
    bool arrangerViewFrameAt( double fraction, offset_t &pos );

    // `takeIndex >= 0` reads ONE TAKE of a take column through
    // `SObjectRenderer::collectTakeEnvelope` — the exact call a TAKE LANE
    // makes — instead of the clip's own comp result. -1 keeps meaning "the
    // audible one", which for a column is the comp result and for every other
    // clip is simply the clip. It is how a script can tell the two pictures
    // apart: since plan 53 A0b the compact clip draws the COMP RESULT while a
    // take lane draws one take over ITS EXTENT, and a verb that could only
    // read the first could not gate the second.
    bool collectClipEnvelope( const QString &clipPath, offset_t start,
                              length_t length, int width,
                              std::vector<preview_t> &out,
                              int takeIndex = -1 );

    // TEST ENTRY POINT (proposal 39 M3): the FOLDER-SUM twin of the above -
    // the summed envelope of every descendant of the track at `trackPath`,
    // which is the exact call STrackRendererInline::draw() makes to paint the
    // overlay on that lane. Returns false, writing nothing, when the track is
    // not a folder or nothing below it contributed.
    bool collectTrackChildSumEnvelope( const QString &trackPath, offset_t start,
                                       length_t length, int width,
                                       std::vector<preview_t> &out );

    // TEST ENTRY POINT (proposal 39 M3.10): grab the arranger canvas and
    // MEASURE one lane's pixels, so the overlay's colour relations are asserted
    // from an image rather than eyeballed. Returns a describe()-style line, or
    // an empty string when the track/row cannot be resolved. See
    // main/testkit/CONTRACT.md ("assert-lane-overlay").
    //
    // `bandOnly` (proposal 40 M2, default false = unchanged behaviour):
    // restricts the y-scan to the bottom max(2, laneHeight/5) rows of the
    // lane rect -- the same formula STrackRendererInline::drawFeelFlowBand
    // uses for its own band, over the SAME rect this function already reads
    // (laneTop()+1 .. +laneHeight()-2), so the scanned rows are exactly the
    // band's own rows. Needed because a CLIP-covered lane is not a clean
    // background for this verb even outside any overlay: a clip's own
    // waveform paint lands pixels in the "strictly between fill and clip
    // body" luminance range across the WHOLE lane, which the feel-flow
    // heatmap's own subject (a lane that always holds a clip) cannot avoid
    // the way proposal 39's clip-free negative controls did.
    /**
     * The TAKE-LANE pixel gate: grab the arranger canvas and classify ONE take
     * row of one track, column by column. Reports where the drawn material and
     * its GAPS are, as a percentage of the clip's own pixel span, plus the mean
     * drawn waveform height — which is what makes "the take lane shows the part
     * of the take that PLAYS" measurable rather than eyeballed.
     *
     * Everything is derived from pixels and from the two colours drawTakeLane
     * paints with; nothing is read off the model, so it cannot agree with the
     * paint by construction.
     */
    QString describeTakeLane( const QString &trackPath, int takeRow,
                              int w, int h, const QString &pngPath );

    QString describeLaneOverlay( const QString &trackPath, int w, int h,
                                 const QString &pngPath, bool bandOnly = false );

    // TEST ENTRY POINT (proposal 39 M3a): fold a folder lane SHUT, or open it
    // again. ABSOLUTE, never a toggle - a script that says what it wants is
    // idempotent and can be read without counting how many times it ran.
    // It drives SStdMixerView::toggleTrackCollapsed(), the same call the head's
    // fold triangle makes, rather than writing the collapsed set directly: the
    // row rebuild, the head column and the take/automation sub-lane pruning all
    // hang off that one call, and a second spelling of "collapsed" would be
    // free to drift from it. False when the path names no lane.
    bool setTrackCollapsed( const QString &trackPath, bool collapsed );

    // TEST ENTRY POINT (fix/track-list-polish m): read fold state back
    // without needing the arranger to exist (STrack::isCollapsed() directly),
    // so a save/load round-trip case can check it before ever opening a view.
    bool isTrackCollapsed( const QString &trackPath );
    // The OTHER three pieces of per-track view state (proposal 46 M3), read
    // back as `laneScale=…|takesExpanded=…|automation=…`. "" for an
    // unresolvable path. Reads the TRACK, like isTrackCollapsed() above and
    // for the same reason: it must answer with no arranger built at all, which
    // is exactly the state a save/load case is in right after `load-project`.
    QString describeLaneView( const QString &trackPath );
    // TEST ENTRY POINT (fix/track-list-polish m): the arranger's zoom/pan as
    // "secondWidth=<double>|scrollX=<qulonglong frames>", the same two values
    // SMVActualView::saveViewStateToProject() persists. "" when there is no
    // arranger.
    QString arrangerDescribeView();

    // TEST ENTRY POINT (proposal 37 P4): build the REAL track head at
    // `headHeight` and return SSMVMixerControl::describeHead() — the density
    // rules for the instrument "I" and automation "A" buttons, and whether the
    // strip still FITS the lane it was given. Sibling of describeTrackMeter,
    // and here for the same reason: testkit may not include app/timeline
    // (testkit CONTRACT inv. 5). Empty string when the path names no lane.
    //
    // `live` (QBX-170): describe the ARRANGER's own head for that lane
    // instead (SStdMixerView::tkDescribeTrackHead), at the size its lane gave
    // it -- `headHeight` is then ignored. A fresh head computes everything at
    // construction and so cannot show whether the real one FOLLOWS an edit.
    QString describeTrackHead( const QString &trackPath, int headHeight,
                               bool live = false );
    // ...and paint that same off-screen head into a PNG. Coverage, not oracle
    // (proposal 37 P6 AC3): the describe() assertions check the maths, nothing
    // else proves the strip - and now the automation button's mode colour -
    // actually draws.
    bool grabTrackHead( const QString &path, const QString &trackPath,
                        int headHeight, int w, int h );

    // TEST ENTRY POINTS (proposal 40 "Feel Flow" M3): build the REAL Track
    // Detail "Feel Flow" section off screen (parentless, never shown) for
    // the named track and return SFeelFlowPanel::describe() -- the
    // assert-track-head shape (a single widget, not a whole dialog page),
    // here for the same reason: testkit may not include app/timeline
    // (testkit CONTRACT inv. 5). Empty string when the path names no track.
    // TEST ENTRY POINTS (fix/detail-pane-layout): build the REAL Track Detail
    // panel off screen at (w, h), bind it to `trackPath`'s track and report
    // whether its layout SURVIVED that size, as
    // "w=..|h=..|crushed=N|overlap=N|scrollNeeded=0|1|worst=<widget>".
    //
    //   crushed = widgets a layout gave LESS height than they report needing
    //             (max of the explicit minimumHeight and minimumSizeHint).
    //   overlap = pairs of widgets in ONE widget's layout tree whose
    //             geometries intersect.
    //
    // Both are 0 in a healthy panel at ANY height, because the section scrolls
    // rather than compressing. They were NOT 0 before the fix: an explicit
    // minimumHeight REPLACES a layout's own minimum instead of raising it
    // (Qt's qSmartMinSize), so a 100 px floor on the content told the dock
    // that a strip + a Feel Flow section + a fader fitted in 100 px, and Qt
    // duly laid them out on top of each other. Here rather than in the testkit
    // for the standing reason: testkit may not include app/timeline (testkit
    // CONTRACT inv. 5). Empty string when the path names no track.
    //
    // Since QBX-468/469 two fields are APPENDED: `addEffect=0|1` -- 1 when the
    // FX strip's "+ Add Effect" button is shown AND lies wholly inside the
    // panel's scroll viewport as the panel opens (no sideways scroll), which
    // is what "visible at this dock width" means -- and `addInstrument=0|1`,
    // whether "+ Add Instrument" is shown at all.
    QString describeTrackDetailLayout( const QString &trackPath, int w, int h );

    /// QBX-467/468: drive one ADD gesture on the REAL Track Detail panel,
    /// built off screen at w x h for `trackPath`: `dblclick-below` (a real
    /// double-click in the empty space under the FX strip's rows,
    /// SPluginEffectStrip::driveDoubleClickBelowRows), `effect-button` or
    /// `instrument-button` (a real press/release). The browser the gesture
    /// opens is BUILT and never shown (SPluginEffectStrip's test sink).
    /// Returns "" when the path names no track, `refused` when the gesture
    /// could not be made (a hidden button, no empty space), `opened=0` when
    /// it was made and opened nothing, else `opened=1|` + the browser's
    /// describeBrowser() (whose `kind=` is the default plugin type).
    QString driveTrackDetailAddGesture( const QString &trackPath,
                                        const QString &gesture, int w, int h );

    /// QBX-102 test seams, here for the same reason as the one above (testkit
    /// may not include app/timeline, app/mixerui or app/mediabrowser).
    ///
    /// `describeTrackDetailSections` builds the REAL panel off screen and
    /// returns STrackDetailPanel::describeSections(). `clickTrackDetailSection`
    /// clicks the REAL header button of `section` ("plugins" | "feelflow" |
    /// "sliders") on a panel built the same way, so the path exercised is the
    /// button's signal reaching the project property; false for an unknown
    /// section or a path that names no track.
    QString describeTrackDetailSections( const QString &trackPath );

    /// QBX-231: the LIVE Track Detail dock, not a panel built for a path --
    /// `track=<name>|path=<splacements::specOf>|rows=<insert rows>` and, with
    /// a row, `|slot0=<SPluginEffectStrip::describeSlot(0)>`, whose own
    /// `trackPath=` is the address the strip's gestures submit to. What it
    /// shows is whatever the active tab's selection put there. The FIRST call
    /// attaches the dock (a scripted run never reaches the attach sites), so a
    /// case calls it once before the gestures whose following it asserts.
    QString describeTrackDetailDock();
    /// QBX-374 (shell CONTRACT inv. 90): the LIVE Unused files dock --
    /// `dock=<its title>|menu=<the View menu entry's text>|` followed by
    /// SUnusedRecordingsView::describe() after a refresh(). Fields are only
    /// ever APPENDED.
    QString describeUnusedFilesDock();
    /// QBX-377 (shell CONTRACT inv. 91): the LIVE project file list (the
    /// resources dock's SExternFileList) -- SExternFileList::describe(),
    /// after flushMediaRefresh(): the media rows are re-read only if one of
    /// the list's own triggers marked them stale. The FIRST call binds the
    /// list to the app's project (a scripted run never adopts one into the
    /// window), so a case calls it once before the gestures it asserts.
    /// Fields are only ever APPENDED.
    QString describeExternFileList();
    bool clickTrackDetailSection( const QString &trackPath, const QString &section );

    /// Every QBX-102 font mount, read off REAL widgets:
    /// `small=<pt>|tree=<pt>` then, per mount (head, strip, plugin, extern,
    /// media), `<m>=<pt>|<m>Small|Tree=<0|1>|<m>Set=<0|1>`, plus
    /// `stripEqHead=<0|1>`. Small/Tree are exact QFont equality with
    /// suifonts::smallFont() / treeFont(); Set is Qt::WA_SetFont. A mount that
    /// could not be built reports -1 and 0s.
    QString describeUiFonts( const QString &trackPath );

    // ...and double-click ONE control of a detail pane, off screen, through
    // the real filter installed by sdefaultreset::onDoubleClick — so what it
    // exercises is the production gesture and the production commit path, not
    // a shortcut to the model. `which` is
    //   "track-volume"                                   (Track Detail fader)
    //   "clip-volume" | "clip-pan" | "clip-pitch" | "clip-stretch"
    //   "clip-formant" | "clip-transpose" | "clip-velocity"   (Clip Detail)
    // The clip fields read the CURRENT SELECTION (the panel has no setter —
    // it refreshes from the project), so a case must select the clip first.
    // False for an unknown control, a Track Detail path that names no track,
    // or a Clip Detail field the current selection does not show.
    bool doubleClickDetailControl( const QString &which, const QString &trackPath );

    /**
     * The Track Detail dock's SENDS section, built OFF SCREEN over the real
     * panel (proposal 47 M5), exactly as describeTrackDetailLayout builds it.
     *
     * `describeSendStrip` returns one `lane=..|on=..|level=..|pre=..|enabled=..`
     * record per row, ';'-separated. `driveSendStrip` moves one row's REAL
     * control, so what is exercised is the signal/slot wiring and the verb it
     * submits — not a handler called directly, which would gate nothing about
     * whether the control is connected at all.
     */
    QString describeSendStrip( const QString &trackPath );

    /// TEST ENTRY POINTS for the mixer pane (proposal 48 M1). The verbs live
    /// in `app/testkit`, which may not include `app/mixerui` any more than it
    /// may include `app/timeline` — so the MEASUREMENT lives here, exactly as
    /// `describeTrackDetailLayout` / `describeSendStrip` already do.
    SMixerPane *buildScratchMixerPane( const QString &arrangement ) const;
    /// One persistent test pane per arrangement — see the definition for why
    /// M3 needed them to outlive a single verb. Mutable because the describe
    /// seams are const and this is a cache, not state the window exposes.
    mutable QHash<QString, SMixerPane *> testPanes_;
    QString describeMixerPane( const QString &arrangement = QString() ) const;
    QString describeMixerStrip( const QString &trackName,
                                const QString &arrangement = QString() ) const;
    QString describeMixerLayout( int paneWidth, int paneHeight, int stripWidth );
    bool    mixerStripToggle( const QString &trackName, const QString &control,
                              bool on, const QString &arrangement = QString() );
    /// AC4.2: run one of the strip context menu's TRACK commands
    /// (`remove-track` / `group-track` / `ungroup-track`) through the very
    /// function the menu item calls.
    bool    mixerStripMenu( const QString &trackName, const QString &command,
                            const QString &arrangement = QString() );
    bool    mixerStripSet( const QString &trackName, const QString &control,
                           const QString &gesture, double value,
                           const QString &arrangement = QString() );
    /// Drive ONE meter tick over the pane for `arrangement`. Returns the number
    /// of strips that did probe work, or -1 when there is no pane.
    int     mixerMeterTick( const QString &arrangement, offset_t position,
                            qint64 nowMs, bool live, bool requestPages,
                            const QString &hidden = QString() );
    bool    driveSendStrip( const QString &trackPath, const QString &lane,
                            const QString &control, double value );

    QString describeFeelFlow( const QString &trackPath );
    // ...and paint that same off-screen section into a PNG. Coverage, not
    // oracle: describe() is the numbers, this only proves it draws.
    bool grabFeelFlow( const QString &path, const QString &trackPath,
                       int w, int h );
    // Drives the panel's REAL button handler (`onAnalyzeClicked()` /
    // `onLearnClicked()`, invoked by name through the meta-object system --
    // both are Qt slots, private or not) on a throwaway off-screen instance
    // bound to the REAL track, so the model mutation it makes (starting a
    // bounce, submitting learn-feel-flow) is the genuine one, exactly as a
    // real click on the docked panel would make. `button` = "analyze" |
    // "learn" | "mode-adaptive" | "mode-trained" (QBX-244: the last two set
    // the REAL mode combo, whose currentIndexChanged submits
    // set-feel-flow-mode). False for an unknown button or track.
    bool clickFeelFlowPanel( const QString &trackPath, const QString &button );

    // TEST ENTRY POINT (proposal 40 "Feel Flow" M3e AC 6): paint the puppet
    // for the named track at `frame` into a PNG, from a parentless off-screen
    // SFeelFlowPuppetWidget -- here rather than in the testkit for the usual
    // reason (testkit may not include app/timeline). Coverage, not an oracle:
    // `assert-feel-flow-pose` asserts the NUMBERS from the same pose function
    // this fills the widget with, and applies the SAME stale rule, so the
    // grab only proves the figure draws. False when the path names no track.
    bool grabFeelFlowPuppet( const QString &path, const QString &trackPath,
                             offset_t frame, int w, int h );

    // TEST ENTRY POINTS for automation (proposal 37 P6). All four go through
    // the shell for the usual reason: testkit may not include app/timeline
    // (tools/check_layering.py, testkit CONTRACT inv. 5).
    //
    //   dragAutomationPoint  — one REAL press/move/release on an automation
    //                          sub-lane (or, while envelopes are armed, on a
    //                          clip's `cut:Gain` overlay). The drag-clip-edge
    //                          twin.
    //   showAutomationLane   — show/hide one lane on a track, i.e. what the
    //                          "Show automation >" picker does.
    //   setClipEnvelopeEdit  — arm clip-envelope editing (OFF by default, so
    //                          every clip-body gesture is untouched until a
    //                          case says otherwise).
    //   grabArrangerLanes    — paint the arranger CANVAS into a PNG.
    bool dragAutomationPoint( const QString &owner, const QString &target,
                              int slotIndex, int take, offset_t time,
                              double value, offset_t toTime, double toValue,
                              Qt::KeyboardModifiers mods );
    bool showAutomationLane( const QString &trackPath, const QString &target,
                             int slotIndex, bool show );
    bool setClipEnvelopeEdit( bool on );
    bool grabArrangerLanes( const QString &path, int w, int h );

    // TEST ENTRY POINTS for the event editor (proposal 37 P4). The dock is
    // built in the ctor and never shown in a headless run, so these drive the
    // REAL widget rather than a re-spelling of it.
    //
    //   describeEventEditor  — bind the dock to `clipPath` (empty = follow the
    //                          selection; ROOT-QUALIFIED since QBX-244,
    //                          `Drums:0,0`) and return SEventEditorDock::
    //                          describe(); `kind` switches the editor kind
    //                          first when non-empty. `rebind = false` binds
    //                          nothing and describes what is bound already.
    //   grabEventEditor      — paint the dock into a PNG. Coverage, not oracle.
    //   dragNote             — one REAL press/move/release on the piano roll.
    //   scrollEventEditorKeys — drives the piano roll's REAL vertical key
    //                          scrollbar (setValue()), so a case can prove
    //                          the full 0-127 MIDI range is reachable rather
    //                          than only asserting the clamp math. Returns
    //                          the resulting topKey(), or -1 with no piano
    //                          roll bound (kind mismatch or no clip).
    //   virtualKey           — one virtual-keyboard note at the locator, which
    //                          submits `add-note`. False when there is no event
    //                          clip to write into.
    QString describeEventEditor( const QString &clipPath, const QString &kind,
                                 bool rebind = true );
    //   describePianoRollPlayhead — the piano roll's playhead line
    //                          (SEventEditorView::describePlayhead, QBX-433,
    //                          eventui inv. 22). `clipPath` non-empty binds
    //                          the dock to it first (root-qualified); empty
    //                          describes what is bound. Empty string when no
    //                          piano roll is bound.
    //   describePianoRollKeys — the piano roll's lit keys (SPianoRollView::
    //                          describeKeys, QBX-432, inv. 23), after draining
    //                          its input tap the way its poll would.
    QString describePianoRollPlayhead( const QString &clipPath );
    QString describePianoRollKeys( const QString &clipPath );
    //   pianoRollKey — the piano roll's keyboard audition (QBX-434,
    //   eventui inv. 24): `phase` press / move / release / focus-out through
    //   SPianoRollView::tkAuditionKey (real mouse events on the key column,
    //   or a touch point for pointer >= 0), and `close-editor` through
    //   onEventEditorVisibility(false), the dock's own visibility handler.
    bool pianoRollKey( const QString &clipPath, const QString &phase, int key,
                       int pointer, QString *why );
    // QBX-434: the event editor dock was hidden or shown (its
    // visibilityChanged). Hidden is an exit: every auditioned key goes up.
    void onEventEditorVisibility( bool visible );
    //   describeTransportReadout — the transport toolbar's position / time
    //                           selection readout as it is shown, after
    //                           re-reading every input (QBX-215).
    //   dragRange             — a REAL drag in the active arranger's ruler
    //                           band, from `from` to `to` (frames).
    QString describeTransportReadout();
    // Proposal 60 M11 (the inv. 6 seam): the frame the transport readout
    // last showed - the DRAWN playhead it was handed. False with no readout.
    bool transportReadoutFrames( offset_t &pos ) const;
    //   describeTransportRow  — QBX-364: every widget the transport toolbar
    //                           holds, in toolbar order, as
    //                           `<objectName>=<0|1>`, '|'-joined: 1 while its
    //                           WIDTH CANNOT FOLLOW what it shows (a fixed
    //                           width, min == max, or a reserved minimum its
    //                           own hint fits; the readout answers for its
    //                           three labels, STransportReadout::widthPinned).
    //                           The play/stop/record buttons are icons and are
    //                           not listed. Then `|latency=<shown text>`.
    //                           Read off the widgets' own constraints, never a
    //                           remembered reservation. Fields APPENDED.
    //   showLatencyReading    — what the meterTick refresh does with a new
    //                           latency: the label's text (`\u21ba <ms> ms`,
    //                           one decimal) and its tooltip. Public as the
    //                           test seam `show-latency-reading`, so a case
    //                           can put the WIDEST plausible reading on the
    //                           real label; the next real change overwrites it.
    QString describeTransportRow();
    void showLatencyReading( double roundTripMs, const QString &report );
    //   describeProjectSurfaces — the OTHER controls of the per-song values
    //                           File -> Project Settings... edits (QBX-326),
    //                           read off the real QActions:
    //                           `snap=<0|1>|grid=<0|1>|deviceRate=<0|1>`
    //                           (each one's isChecked()), then
    //                           `|settingsEnabled=<0|1>` (the Project
    //                           Settings... item's isEnabled()), then
    //                           `|fileMenu=<item[on|off];...>`, the File
    //                           menu's item texts with '&' removed, in order,
    //                           then `|cycle=<0|1>|punch=<0|1>` (QBX-174),
    //                           the palette's C and P isChecked(), then
    //                           `|recordMode=<mode>|recordModeShown=<glyph>`
    //                           (QBX-170): the record-mode selector's CHECKED
    //                           menu item (`-` when none is) and the glyph its
    //                           palette button shows.
    //                           `|constrain=<0|1>` (proposal 60 M10): the
    //                           palette's constrain toggle, per user.
    //                           Fields APPENDED, never inserted. THE FIRST
    //                           READ BINDS the palette to the app's project
    //                           (a --test-case run never routes its project
    //                           through this window); after that a value
    //                           arrives only through propertyChanged, so the
    //                           seam forces no refresh. `noProject` instead
    //                           syncs the palette and the menu with NO
    //                           project, the state fileClose() leaves, and
    //                           the next ordinary read re-binds.
    QString describeProjectSurfaces( bool noProject = false );
    //   triggerProjectSurface — click one of those controls as the user
    //                           would: "snap", "grid", "deviceRate",
    //                           "projectSettings", "cycle" or "punch", and
    //                           (QBX-170) "recordMode:<mode>" -- one of the
    //                           record-mode selector's four menu items -- or
    //                           "recordModeDefault", its "Use as default for
    //                           new projects" item, or (proposal 60 M10)
    //                           "constrain", the per-user constrain toggle. A DISABLED action is
    //                           refused (false), as QMenu/QToolButton refuse
    //                           it -- QAction::trigger() would not.
    bool triggerProjectSurface( const QString &which );
    //   describeStatusBar     — the status bar's permanent widgets as they
    //                           are shown: the mode label, then the solo
    //                           indicator's own describe() (QBX-257), then
    //                           the record-arm indicator's, then the
    //                           transient message (`message=`, QBX-302).
    //                           Fields are APPENDED, never inserted.
    //   clickSoloIndicator    — a REAL click on the solo indicator, through
    //                           the same QAction the menu item triggers. It
    //                           REFUSES when that action is disabled, because
    //                           QAction::trigger() fires whatever the enabled
    //                           state and a seam that did not check could not
    //                           tell "the badge does nothing when there is no
    //                           solo" from a build that greys nothing.
    //   clickArmIndicator     — the same, for the record-arm indicator and
    //                           the Disarm-all command it carries.
    QString describeStatusBar();
    //   refusalShownSerial    — the Refusal serial (SActionHistory) of the
    //                           last refusal THIS WINDOW put on its status
    //                           bar, 0 for none (QBX-176). Written by the
    //                           slot that calls showMessage(), so it says what
    //                           the surface did, not what the history meant.
    //   statusMessage         — the status bar's transient message as Qt
    //                           holds it (QStatusBar::currentMessage()).
    int refusalShownSerial() const { return refusalShownSerial_; }
    QString statusMessage() const;
    bool clickSoloIndicator();
    bool clickArmIndicator();
    bool dragRange( offset_t from, offset_t to, int phase );
    bool grabEventEditor( const QString &path, int w, int h );
    bool dragNote( const QString &clipPath, qint64 tick, int key, int channel,
                   qint64 toTick, int toKey, const QString &edge,
                   const QString &lane, double toValue,
                   Qt::KeyboardModifiers mods = Qt::NoModifier,
                   const QString &phase = QString() );
    int  scrollEventEditorKeys( const QString &clipPath, int topKey );
    //   eventEditorKey        — REAL key presses on the piano roll, with
    //                           auto-repeat, which is the only way a case can
    //                           tell one HELD arrow (one undo step) from two
    //                           separate presses (two) — QBX-203.
    bool eventEditorKey( const QString &clipPath, const QString &keyName,
                         int repeats );
    //   eventEditorDoubleClick — a REAL double-click on the piano roll's note
    //                           grid at (tick, key), which creates a note on
    //                           empty grid (QBX-221: the editor has no Draw
    //                           mode any more).
    bool eventEditorDoubleClick( const QString &clipPath, qint64 tick,
                                 int key );
    //   scrollEventEditorTime — drives the event editor's REAL horizontal
    //                           scroll bar to "start", "end" or a pixel
    //                           value (QBX-216).
    //   dragNotePastEdge      — a press at (tick, key), a move PAST an edge
    //                           of the grid and `steps` auto-scroll steps,
    //                           then the release (QBX-216). False unless the
    //                           real move armed the auto-scroll.
    bool scrollEventEditorTime( const QString &clipPath, const QString &to );
    bool dragNotePastEdge( const QString &clipPath, qint64 tick, int key,
                           const QString &edge, int steps );
    //   drawCc                — show the CC lane of `controller` through the
    //                           dock's REAL combo + "Lane" button, then one
    //                           REAL press/move/release in it at `tick`, to
    //                           the height that reads `value` (QBX-342).
    bool drawCc( const QString &clipPath, int controller, qint64 tick,
                 double value );
    bool virtualKey( int key, double velocity, qint64 durationTicks );
    //   virtualKeyHold / Release — PLAY the virtual keyboard rather than write
    //   into a clip (proposal 21 L2): a note-on / note-off pair on the computer
    //   keyboard's in-process MIDI port, which is what a live-armed instrument
    //   track hears. Same rule as every other test verb here: the REAL dock
    //   runs, so the case exercises the widget rather than the script.
    bool virtualKeyHold( int key, double velocity );
    bool virtualKeyRelease( int key );
    /// The keyboard dock's describe(), for assert-event-editor.
    QString describeVirtualKeys() const;

    // TEST ENTRY POINTS for the media browser (proposal 38 gate 2). The dock
    // is built in the ctor and NEVER shown in a headless run, so these push it
    // its state explicitly (trap T10) and describe() is the oracle. They live
    // here for the usual reason (testkit CONTRACT inv. 5: testkit may not
    // include app/timeline) plus one that is specific to the drag:
    // mediaBrowserDrag has to reach BOTH the panel and the arranger, and the
    // shell is the only module that sees both.
    //
    //   mediaBrowserSetSource  — select a source by id and OPEN it.
    //   mediaBrowserSetPath    — set the browse root, optionally EXPANDING one
    //                            directory row through the real itemExpanded.
    //   mediaBrowserActivate   — DOUBLE-CLICK a row by name, through the real
    //                            itemDoubleClicked slot: a directory navigates
    //                            into itself, a file is a no-op.
    //   mediaBrowserSearch     — enter (or, with an empty needle, leave) search
    //                            mode. `viaDebounce` lets the real 250 ms timer
    //                            fire instead of flushing it.
    //   mediaBrowserSetFilter  — the media-type checkbox menu.
    //   mediaBrowserDrag       — build the REAL QMimeData the panel's startDrag
    //                            builds and hand it to the REAL
    //                            SMVActualView::dropEvent. There is no shortcut
    //                            around the drop handler: a verb that submitted
    //                            add-sample itself would pass while the gesture
    //                            was broken. `belowLastTrack` targets the EMPTY
    //                            canvas space below the last lane instead of a
    //                            track (trackPath is then ignored — there is no
    //                            track to resolve yet, that being the point).
    //   describeMediaBrowser   — SMediaBrowserPanel::describe().
    //   mediaBrowserBusy       — is any request the panel displays still live?
    bool mediaBrowserSetSource( const QString &sourceId );
    bool mediaBrowserSetPath( const QString &path, const QString &expandRow );
    bool mediaBrowserActivate( const QString &rowName );
    bool mediaBrowserSearch( const QString &needle, bool recursive,
                             bool viaDebounce );
    bool mediaBrowserSetFilter( const QString &categories );
    //   `modifiers` are the keys held at the DROP (plan 59 V5: Alt on a
    //   vault row places a project copy instead of a reference).
    //   mediaBrowserTag        — SMediaBrowserPanel::tagRowNamed(): "" or why.
    bool mediaBrowserDrag( int row, const QString &name,
                           const QString &trackPath, offset_t timePos,
                           bool belowLastTrack = false,
                           Qt::KeyboardModifiers modifiers = Qt::NoModifier );
    QString mediaBrowserTag( const QString &name, const QStringList &tags );
    //   mediaBrowserDragMime   — the REAL QMimeData a drag out of the row
    //                            carries (QBX-388), for a target other than
    //                            the arranger; null as createDragMime(). The
    //                            caller owns it.
    QMimeData *mediaBrowserDragMime( int row, const QString &name ) const;
    //   mediaBrowserMenuItems  — the row context menu's labels (QBX-370).
    //   mediaBrowserMenuTrigger— trigger one of them, `answer` standing in for
    //                            the user at a confirmation and `text` for
    //                            what they type into a text dialog (QBX-372):
    //                            "" or why not.
    //   mediaBrowserExpandAt   — expand the directory row at a depth-first
    //                            index (a name a case cannot know: a date).
    QStringList mediaBrowserMenuItems( int row, const QString &name );
    QString mediaBrowserMenuTrigger( int row, const QString &name,
                                     const QString &item, const bool *answer,
                                     const QString *text = nullptr );
    bool    mediaBrowserExpandAt( int row );
    //   dropFilesOn            — QBX-373 (shell inv. 89): the local files
    //                            `paths` dropped from OUTSIDE the product
    //                            (QMimeData::setUrls) onto `target`, as the
    //                            REAL DragEnter/DragMove/Drop on its viewport:
    //                            "assets" (the resources dock's list) or
    //                            "media-browser" (the dock's tree). `answer`
    //                            stands in for the user at a question the
    //                            handler asks. "" when the target took the
    //                            drop, else why not. QBX-376: also
    //                            "arranger", on the canvas at the lane of
    //                            `trackPath` and `timePos` (a zip is
    //                            refused there, timeline CONTRACT item 56).
    QString dropFilesOn( const QString &target, const QStringList &paths,
                         const bool *answer, const QString &trackPath = QString(),
                         offset_t timePos = 0 );
    QString describeMediaBrowser() const;
    bool    mediaBrowserBusy() const;

    // Log dock control, for the log-stress test action (testkit may not include
    // app/servicesui, so it reaches the dock through the shell — the same route
    // drag-clip-edge uses to reach the arranger).
    void setLogDockVisible( bool visible );
    int  logViewBacklog() const;
    int  logViewRows() const;
    qint64 logViewWorstDrainMs() const;
    void   logViewResetDrainStats();

    // Startup: restore the saved window geometry and toolbar/dock layout.
    // Must be called only after the full UI exists (central widget included) —
    // QMainWindow::restoreState() applied to a window without its central
    // widget freezes the layout at the pre-show size once the geometry restore
    // recreates the window directly maximized (no resize transition ever
    // arrives to re-fit it). Returns true if a saved geometry was applied.
    bool restoreWindowLayout();

    // First run only (nothing to restore): give the left dock column 1/8 of
    // the window width instead of the Track Detail panel's 400 px size hint.
    // Call after the window has been shown maximized.
    void applyDefaultDockWidths();

    // THE ONE PLACE `ui/windowGeometry` and `ui/windowState` are written.
    //
    // It used to be inlined in closeEvent() and called from nowhere else,
    // which is the whole of the reported bug: File -> Exit / Cmd-Q ran
    // `::exit(0)` and no dock, toolbar, divider or geometry the user had
    // arranged was ever stored. Measured on the reporting machine: no
    // `ui/windowState` key in smaragd.ini at all, and zero occurrences of the
    // post-exec() "Smaragd exiting" line in a 4.8 MB log.
    //
    // Callers: closeEvent(), QCoreApplication::aboutToQuit, and the M2
    // autosave timer. It is idempotent and repeatable BY DESIGN — the timer
    // depends on that — and it writes only when the blob actually differs from
    // what is stored, so a session that touches nothing writes nothing.
    //
    // `force` is for the testkit ALONE. Every automatic caller leaves it false
    // and is therefore a no-op under `SApplication::isTestCaseMode()`: a
    // `ctest -j4` run is four processes sharing one smaragd.ini, and a
    // headless run's geometry describes a window that was never shown. The
    // `save-window-layout` verb passes true deliberately and restores both
    // keys afterwards.
    //
    // Returns true if anything was written.
    bool saveWindowLayout( bool force = false );

    // Post a transient hint to the status bar (auto-dismisses after durationMs).
    void postHint( const QString &text, int durationMs = 5000 );

    // Show + raise + focus the clip properties dock (proposal 31). Bound to F2
    // by default and reached from the clip context menu. Public because the
    // arranger's context menu calls it. Toggles closed when it already has
    // focus, so the binding round-trips.
    void showClipProperties();

public slots:
    // "Go to project start" / "Go to project end" (item j): jump to the time
    // selection's start/end if one is set, otherwise to frame 0 / the end of
    // the project's arranged content. Bound to "0"/Home and End respectively.
    // Public (and slots, for the old-style SIGNAL/SLOT connect below) because
    // a fader widget's own event filter calls these directly, so Home/End
    // always drive the transport even while the fader has keyboard focus —
    // QAbstractSlider's own keyPressEvent would otherwise treat them as
    // "jump this fader to its minimum/maximum".
    void gotoRangeStart();
    void gotoRangeEnd();

    // Space / Shift+Space (item o). Public for the same reason as above: the
    // `press-play` testkit verb drives these directly to exercise exactly
    // what the two shortcuts do, since `toggle-playback` bypasses this
    // resume-position logic entirely (it drives SAppContext::setPlaybackRunning
    // straight, which is the older, simpler mechanism).
    void startPlaying();              // resume from the LAST NAVIGATED position
    void startPlayingFromCurrent();   // resume from the CURRENT position (unchanged)
    // The real Stop button/shortcut. Public for the same reason, driven by
    // the `press-stop` testkit verb: pressed while ALREADY stopped it resets
    // the locator to 0 — a SEPARATE mechanism from item o's "last navigated"
    // tracking (noteUserNavigatedLocator is deliberately NOT called here), and
    // exercising the real slot is what proves the two do not interfere.
    void stopPlaying();
    // The record button and the recording dialog, for the `press-record`,
    // `recording-dialog` and `assert-recording-dialog` testkit verbs
    // (QBX-290). pressRecord() goes through the QAction and is false when it
    // is disabled; the gesture is "stop" (the dialog's button) or "close" (its
    // window), false when there is no dialog or the gesture is unknown.
    bool pressRecord();
    QString describeRecordingDialog() const;
    bool recordingDialogGesture( const QString &gesture );

    // Show + raise the event editor dock, ACTIVELY re-querying the current
    // selection (or binding an explicit clip) rather than trusting only the
    // reactive arrangementChanged -> refresh() connection: a headless test
    // run never routes a project through fileNew()/openProjectFile(), so
    // that connection is never wired there at all, and even in the
    // interactive app a dock merely toggled visible again must show what is
    // ALREADY selected rather than wait for a future selection change
    // (CONTRACT.md inv. 4/9). Public because the arranger's double-click
    // handler calls it. clipPath empty = follow the current selection;
    // otherwise ROOT-QUALIFIED (QBX-244): the arranger passes its own root's
    // qualifier, so an arrangement tab opens the arrangement's clip.
    void showEventEditor( const QString &clipPath = QString() );

protected:
    void closeEvent( QCloseEvent *event ) override;
    // Watches the tempo box so Return commits the value and then hands the
    // keyboard back to whatever had it (see the ctor's focusChanged hook).
    bool eventFilter( QObject *watched, QEvent *event ) override;

protected slots:
    void nyi();
    void fileExit();
    void fileNew();
    // Both return whether the project ended up SAVED — false on a write
    // failure or on the user cancelling the Save As dialog. promptSave
    // UnsavedChanges() propagates it: choosing "Save" and then cancelling
    // Save As must cancel the close, not lose the work (see the .cpp).
    bool fileSave();
    bool fileSaveAs();
    void fileOpen();
    void fileClose();
    // Plan 59 V3 (QBX-360): export-bundle into a folder the user names, and
    // opening a bundle with its media into the vault or left with it.
    void fileExportBundle();
    void fileImportBundle();
    // Plan 59 V4 (QBX-361): a zip archive or a folder into a NEW vault folder
    // named after it (shell CONTRACT inv. 87).
    void fileImportZipIntoVault();
    void fileImportFolderIntoVault();
    void onRenderTriggered();

    void onRecordTriggered();
    void onRecordingFinished();

    void runTestSequence();
    void runVolumeBurst();
    void runTestRender();
    void runSetTimeSelection();
    void runSaveLoadTest();
    void runGroupTrackTest();
    void runReorderTrackTest();
    void runGroupPersist();
    void runUndoRemoveTest();
    void undo();
    void redo();
    void showOptionsDialog();
    // Opened from the resources dock's context menu (SExternFileList).
    /**
     * Show, raise and refresh the Unused files dock (QBX-197; named
     * "Unused recordings" until QBX-374 widened it, inv. 90).
     *
     * The resources window's context-menu item lands here. It replaced
     * showCleanupDialog(), which opened SCleanupDialog -- a second answer to
     * "which recordings does this project not use", with its own copy of the
     * recorder's naming convention and a PERMANENT delete. There is now one
     * authority (srecfiles::scanUnused) and one removal (cleanup-takes, to the
     * trash).
     */
    void showUnusedRecordings();
    /**
     * The Edit menu's "Clean up takes..." and the Unused recordings dock's
     * button, both of them (plan 53 §6.3, QBX-195) -- ONE route, so there is
     * one confirmation to get right rather than two. The dock asks for this
     * rather than removing anything itself: see SUnusedRecordingsView's own
     * header, which is where that rule is written down.
     */
    void cleanupTakesFromMenu();
    /// Edit > "Purge unused clips..." (QBX-319): purgeUnusedClipsGesture(nullptr).
    void purgeUnusedClipsFromMenu();

    // AC-a3: Edit -> Select All (Ctrl/Cmd-A). The DEFAULT answer for the
    // keyboard shortcut — selects every clip on every lane of the ACTIVE
    // arranger tab's own root, as ONE undoable SSetSelectionAction, matching
    // every other selection change in this app. It is reached only when
    // nothing more specific has claimed the shortcut for itself: the piano
    // roll accepts a QEvent::ShortcutOverride for Ctrl-A so its OWN
    // keyPressEvent gets it instead (selecting notes, not clips), and a
    // QLineEdit already does the same for its built-in "select all text" —
    // Qt tries the focus widget's ShortcutOverride before a WindowShortcut
    // QAction fires, so this slot never steals either keystroke.
    void selectAllInActiveArranger();

    // Its Ctrl(Cmd)+Shift+A twin: clears the ACTIVE arranger tab's clip
    // selection, as ONE undoable SClearSelectionAction. Mirrors
    // selectAllInActiveArranger() exactly, including the pathRoot: an
    // SClearSelectionAction honours pathRoot_ (SClearSelectionAction::apply(),
    // main/selection/src/sclearselectionaction.cpp) so a bare "clear
    // selection" WOULD clear the master's selection while an arrangement tab
    // is active — setPathRoot(v->rootName()) is what keeps the two tabs
    // independent, exactly as select-all's own comment explains.
    void deselectAllInActiveArranger();

    // Toolbar palette toggles (each submits the matching toggle action).
    void toggleSnapToGrid();
    void toggleGrid();
    void toggleMetronome();
    void toggleDeviceAtProjectRate( bool on );
    // File -> Project Settings... (QBX-326): the modal per-song dialog on the
    // APP's current project. Does nothing with no project. Under
    // --test-case it builds the dialog, LOGS that it would open it, and
    // never exec()s it: a modal exec() headless is a hang, not a refusal.
    void openProjectSettings();
    void toggleCycle();
    // The palette's P button (QBX-174): flips SProjectProps::Punch through an
    // UNDOABLE set-property, so it is an undo step and dirties the project --
    // unlike Cycle's own toggle, which is a transport setting.
    void togglePunch();
    void toggleConstrainDelayCompensation( bool on );
    // THE RECORD-MODE SELECTOR (QBX-170, plan 53 §5.2): one of its four menu
    // items was picked. Writes SProjectProps::RecordMode through an UNDOABLE
    // set-property (the author's decision of 2026-12-02: a project edit that
    // dirties the project, like Punch), and nothing when the mode is already
    // the project's. Never writes the INI.
    void pickRecordMode_( QAction *item );
    // ...and its "Use as default for new projects" item: the project's mode,
    // in the INI's spelling, into SOpt::MidiRecordMode
    // (srecmodeseed::storeAsDefault). Writes nothing in the project.
    void useRecordModeAsDefault_();
    // Right-click on the transport toolbar's metronome button: "Click while
    // recording" (SOpt::ClickWhileRecording) and "Count in while recording"
    // (a convenience toggle over SOpt::CountInBars - see soptions.h).
    void showMetronomeContextMenu();
    // Track grouping toolbar -> act on the arranger's last-clicked track.
    void groupTrack();
    void ungroupTrack();
    // Transport toolbar tempo box -> push the value to the current project.
    void onTempoSpinChanged( double bpm );

    // Reflect a project property change on the matching palette button.
    void onProjectPropertyChanged( const QString &key, const QVariant &value );
    // A load INTO the palette's project replaced every property at once and
    // sent no propertyChanged (QBX-169, persistence inv. 5c): re-read them
    // all (QBX-349). Connected to SProject::loaded() by syncPaletteToProject.
    void onPaletteProjectLoaded_();

    // Reflect the app-wide status/mode (slip, time-stretch, …) in the status bar.
    void onStatusModeChanged( const QString &mode );
    // Plan 53 B6 (QBX-164): armed lanes that did not take the pass.
    void onRecordingLanesSkipped( int count, const QString &firstWhy );
    void onTakesLanded( int takeCount, int trackCount, bool expanded );
    void onRecordedIntoArrangements( const QString &message );
    // QBX-176: a refused edit, said on the status bar -- transient, replaced
    // by the next message, never a dialog. The REASON only; the verb name is
    // in the history's warn line.
    void onActionRefused( const QString &verb, const QString &reason,
                          int serial );
    // QBX-257: the status bar's solo indicator, and the command it carries.
    void refreshSoloIndicator();
    void clearAllSolos();
    // ...and the record-arm indicator beside it, with the same shape.
    void refreshArmIndicator();
    void disarmAllTracks();

private:
    // Where the project dialogs start on a machine that has never saved one.
    // Shared by fileSaveAs() and fileOpen(), which computed it identically.
    // The directory name is NOT the product name on purpose -- see the
    // definition, and plan 51 §2 (Class C).
    static QString defaultProjectDir();
    // The arranger for the current project, creating it if the headless test
    // path has not gone through openProject(). NULL when there is no project.
    class SStdMixerView *ensureArranger_();
    // Build the master editor and install it as tab 0 (proposal 09 §2).
    void installMasterEditor_();
    // A load INTO the current project replaced its master root (QBX-316):
    // rebuild the master tab for the loaded root and destroy the editors that
    // showed the previous one. Connected to SProject::loaded() by
    // installMasterEditor_(); a no-op while no shell exists.
    void rebindAfterLoad_();
    // Build the status bar and its permanent widgets (mode indicator, …).
    void buildStatusBar();
    // Point the STATUS-BAR INDICATORS (solo, record-arm) at the CURRENT
    // project and the active tab's root, (re)wiring everything that changes
    // what they say. Idempotent, and called from the describe seams as well:
    // a scripted run never reaches the attach sites (the project is adopted
    // by SApplication, not by openProjectFile), so that first call is where
    // they start following.
    void attachStatusIndicators_();
    void newProject();
    void closeProject();
    void buildPaletteToolbar();

    void createDocksToolbars();
    void destroyDocksToolbars();
    // ONE dialog naming every sample this load could not find (see
    // SProject::missingFiles). Called at the very end of openProjectFile, after
    // every dock exists, so it is stacked over a finished window — the same
    // discipline restoreOpenEditors() follows just above it.
    void reportMissingSamples_();
    // The resources dock's "Project is not self-contained" banner: recompute
    // whether any sample lives outside the project file's own folder, and show
    // or hide it. Cheap (a string compare per extern file), so it is simply
    // re-run whenever the file set or the project path changes.
    void refreshSelfContainedBanner_();
    // "Make self-contained" (plan 59 V3): confirm, submit make-self-contained
    // (one undoable step) and report what it copied, skipped and failed.
    void makeSelfContained_();
    // Point the track-detail dock at the current project's mixer selection (or
    // clear it when there is no project). The dock is persistent and outlives
    // every project, so the mixer connection is (re)made on each open/new and
    // dropped again before the project dies.
    void attachTrackDetail();
    void detachTrackDetail();
    /// Proposal 48 D13 / mixerui CONTRACT inv. 4: the pane holds one STrack*
    /// and one twLevelProbe per strip, and closeProject() deletes the project
    /// AFTER destroyDocksToolbars(). Without this seam the next 33 ms meter
    /// tick dereferences freed tracks -- a crash, not a glitch.
    void attachMixerPane();
    void detachMixerPane();
    // Same lifecycle for the clip properties dock (proposal 31): it follows the
    // SELECTION, and every selection change is an action, so it refreshes off
    // the project's arrangementChanged rather than a signal of its own.
    void attachClipProperties();
    void detachClipProperties();
    // Same lifecycle again for the event editor dock (proposal 37 P4): a
    // selection follower, refreshed off arrangementChanged.
    void attachEventEditor();
    void detachEventEditor();
    // Keep the editor's time axis on the arranger's zoom/scroll while the
    // "Link" toggle is on. Wired HERE because the shell is the only module
    // that sees both app/timeline and app/eventui — the editor deliberately
    // does not depend on the arranger.
    void linkEventEditorAxis();
    // Enable + sync the palette buttons to a project's properties (or disable
    // them when project == NULL), and connect to its propertyChanged signal.
    void syncPaletteToProject( SProject *project );
    // The READ half of syncPaletteToProject: every palette control that shows
    // a project property takes its state from the project as it stands. One
    // function for the bind and for a load (QBX-349), so the two cannot drift.
    void readPaletteFromProject_( SProject *project );
    // Push the current cycle on/off state and time-range bounds to the speaker
    // so loop playback follows the project. Called when playback starts and
    // whenever the Cycle flag or the range markers change.
    void syncCyclePlayback();
    // The Punch button's tooltip says what Punch does right now: punch, or
    // nothing because Cycle overrides it, or nothing for want of a range
    // (QBX-174). Its checked state follows the property like the others.
    void refreshPunchToggle_();
    // The record-mode selector shows the PROJECT's mode (srecmode::projectMode,
    // the recorders' own read): its checked menu item, its palette glyph and
    // its tooltip. Called on bind and on propertyChanged(recordMode).
    void refreshRecordModeSelector_();
    // Shared by startPlaying() (Space) and startPlayingFromCurrent()
    // (Shift+Space) — item o. fromLastNavigated selects which position a
    // fresh play start seeks to; the toggle-to-stop branch is identical
    // either way.
    void startPlayingFrom_( bool fromLastNavigated );

    // Measure and cache audio device latencies on startup if not already known.
    // Shows a modal "Checking audio devices..." dialog to the user.
    void measureAudioLatenciesIfNeeded();

    // Serialize the current project to path; reports errors via a dialog.
    bool saveToPath( const QString &path );
    // Load a project file (shared by File→Open, the recent list, and startup).
    // Closes the current project, loads `fileName`, updates the recent list and
    // window title. Returns false (with a dialog) on a load failure.
    bool openProjectFile( const QString &fileName );
    // Rebuild the File→Open Recent submenu from SSettings::recentProjects().
    void updateRecentMenu();
    // Reflect the current project file (or "untitled") in the window title.
    void updateWindowTitle();

    // Check if the current project has unsaved changes.
    bool hasUnsavedChanges() const;
    // Prompt user to save unsaved changes. Returns true if the user didn't cancel.
    // (returns false only if user clicked Cancel; calls closeProject() if not saving)
    bool promptSaveUnsavedChanges();

    SProject *currentProject_;
    // The view shell (proposal 09). projectRootWidget_ IS this widget now --
    // kept under its old name because the repaint/focus reach-throughs in this
    // file do not care which widget it is, only the casts did.
    class SViewTabs *viewTabs_ = nullptr;
    // THE central widget, for the window's whole life; viewTabs_ is swapped in
    // and out of it. QMainWindow without a central widget hands ALL its space
    // to the docks, and a central widget installed afterwards only gets its
    // minimum back -- so every project close/open used to leave the left docks
    // ~1600 px wide and the arranger at ~300, and closeEvent() then saved that.
    // Never removing the central widget takes the dock sizes out of the swap
    // entirely (shell CONTRACT inv. 63).
    class QStackedWidget *centralHost_ = nullptr;
    QWidget *projectRootWidget_;
    QString currentFilePath_;   // empty = never saved/loaded (untitled)

    QMenu *qFileMenu_;
    QMenu *qRecentMenu_;        // File -> Open Recent submenu
    QMenu *qTestMenu_;

    QAction *actStop_, *actPlay_, *actRecord_, *actGotoStart_;
    // Shift+Space (item o) and End (item j) — window-wide shortcuts with no
    // toolbar/menu entry of their own, exactly like actGotoStart_.
    QAction *actPlayFromCurrent_ = nullptr;
    QAction *actGotoEnd_ = nullptr;
    QAction *actSaveAs_ = nullptr;      // File->Save as...; disabled with no project
    // File->"Set Audio Device to Project Rate", the per-project property
    // SProjectProps::DeviceAtProjectRate (QBX-296); disabled with no project.
    QAction *actDeviceAtProjectRate_ = nullptr;
    // File->"Project Settings..." (QBX-326); disabled with no project.
    QAction *actProjectSettings_ = nullptr;
    // The project the palette and the File menu were last synced to, so the
    // test seam binds once rather than re-syncing (and so forcing) per read.
    QPointer<SProject> paletteProject_;
    QToolBar *qTBTransport_;
    // Proposal 34: master level meter, right of the tempo box. Mono today (the
    // sink duplicates one bus); stereo comes for free when the mixer grows a
    // second one.
    SLevelMeter *qMasterMeter_ = nullptr;
    // THE LATENCY READOUT (proposal 21 L5, design D5). Round trip in ms on the
    // transport bar, the full breakdown in the tooltip. It reads the devices
    // that are OPEN, so it is 0 ms with nothing running and changes the moment
    // a device does - which is the whole point: "why is my monitoring late" is
    // a question the transport bar should be able to answer.
    QLabel *qLatencyLabel_ = nullptr;
    QString lastLatencyText_;
    // The latency label's text for a round trip, the one spelling the
    // refresh, the reservation and the test seam share (QBX-364).
    static QString latencyText_( double roundTripMs );

    // The POSITION / TIME SELECTION readout beside the transport (QBX-215).
    // It follows the ACTIVE arranger's range (readoutArranger_, re-targeted
    // on a tab switch) and the project's tempo, ruler mode and locator.
    STransportReadout *transportReadout_ = nullptr;
    QPointer<SMVActualView> readoutArranger_;
    QPointer<SProject> readoutProject_;
    QMetaObject::Connection readoutRangeConn_;
    QMetaObject::Connection readoutPropConn_;
    QMetaObject::Connection readoutArrConn_;    // the tempo map
    QMetaObject::Connection readoutRateConn_;
    QMetaObject::Connection readoutTabsConn_;
    void attachTransportReadout();
    void detachTransportReadout();
    void retargetTransportReadout();
    void refreshTransportReadout();
    QDoubleSpinBox *tempoSpin_ = nullptr;  // Transport tempo (BPM) box
    // Who had the keyboard before the tempo box took it, so Return can give it
    // back. Cleared implicitly — always re-checked for liveness before use.
    QPointer<QWidget> tempoPrevFocus_;
    SGridToolbar *qTBPalette_;
    QToolBar *qTBTracks_;
    SRecordingProgressDialog *recordingProgressDialog_ = nullptr;
    // Locator position when recording began. The playhead advances during the
    // capture, so the live locator can't be used to place the recorded cut;
    // we remember the start here and place the cut there.
    offset_t recordingStartPos_ = 0;
    // Latency sync offset (in frames) between input and output devices.
    // Applied to the recorded clip placement to align with simultaneous playback.
    // Positive value means clip should be placed earlier (input is faster than output).
    int64_t recordingLatencySyncOffset_ = 0;
    // The input/output endpoint-rate mismatch warning is shown at most ONCE per
    // session: a modal before every take would be intolerable, and the user may
    // legitimately decide to record anyway.
    bool endpointRateWarningShown_ = false;
    void warnOnEndpointRateMismatch();
    // SApplication::audioOutputDeviceFailed() — shows the "audio device
    // unavailable" dialog with a shortcut into Options → Audio.
    void onAudioOutputDeviceFailed();
    // Shared by showOptionsDialog() (page 0) and onAudioOutputDeviceFailed()
    // (the Audio page, index 1 — see SOptionsDialog's tree/stack order).
    void openOptionsDialogAt( int pageIndex );
    QAction *actSnapToGrid_, *actGrid_, *actMetronome_, *actCycle_;
    QAction *actPunch_ = nullptr;   // beside Cycle (QBX-174)
    // Proposal 60 M10 (D3): constrain delay compensation, a PER-USER toggle
    // (SOpt::ConstrainDelayCompensation) beside the per-song ones. Always
    // enabled, checked from the setting, which the Options page writes too.
    QAction *actConstrain_ = nullptr;
    // Beside Punch (QBX-170): the palette button, its four exclusive mode
    // items (data = the plan-53 mode) and the "Use as default" item.
    QAction *actRecordMode_ = nullptr;
    QActionGroup *recordModeGroup_ = nullptr;
    QAction *actRecordModeDefault_ = nullptr;
    // "Count in while recording" (metronome context menu) is a convenience
    // on/off toggle over SOpt::CountInBars, whose own spinbox already treats
    // 0 as "off" (soptions.h). Unchecking stashes the bar count here and
    // writes 0; checking restores it, or falls back to 2 bars - the smallest
    // count-in any qxa case (record_count_in) exercises - if nothing was ever
    // stashed this session. NOT persisted across a restart: that is the
    // "or default" half of the task's own wording, not an oversight.
    int metronomeLastCountInBars_ = 2;
    QDockWidget *qDockExternFileList_;
    SExternFileList *externFileList_;
    // The "Project is not self-contained." banner above the resources list, and
    // its label (the text names the number of outside files, so it is rebuilt
    // rather than static). Both live in the dock's own container widget:
    // SExternFileList is a QTreeWidget in app_model, which may include no other
    // app module and so cannot host a banner of its own.
    QWidget *selfContainedBanner_ = nullptr;
    class QLabel *selfContainedLabel_ = nullptr;
    // Its "Convert outside files..." (plan 59 V4, D7): shown while the
    // project names an OLD outside path (sselfcontained::outsideFiles()).
    class QPushButton *convertOutsideButton_ = nullptr;

    // Track detail dock, docked below the extern file list in the left area.
    // Like the file list it is persistent and project-independent; its content
    // follows the selected track of the ACTIVE TAB's root via trackDetailConn_
    // (QBX-231: it followed the master's alone, so a track selected in an
    // arrangement tab never reached it), re-pointed by trackDetailRootConn_.
    QDockWidget       *qDockTrackDetail_  = nullptr;
    STrackDetailPanel *trackDetailPanel_  = nullptr;
    QMetaObject::Connection trackDetailConn_;
    QMetaObject::Connection trackDetailRootConn_;
    void followTrackDetailRoot_( SObject *root );

    // The log dock (proposal 24). Its objectName is what lets the existing
    // saveState/restoreState persistence restore its visibility and placement,
    // so it needs no settings key of its own.
    QDockWidget *qDockLog_ = nullptr;
    SLogView    *logView_  = nullptr;

    // Clip properties dock (proposal 31). One window for the whole app; the
    // objectName is what carries its docked/floating placement across sessions
    // through the existing saveState/restoreState round trip, so it needs no
    // settings key of its own either.
    QDockWidget          *qDockClipProps_ = nullptr;
    QDockWidget    *qDockUnusedRecordings_ = nullptr;  // plan 53 P6; "Unused files" (QBX-374)
    QAction        *actUnusedFiles_ = nullptr;         // its View menu entry
    SClipPropertiesPanel *clipPropsPanel_ = nullptr;
    SUnusedRecordingsView  *unusedRecordingsView_ = nullptr;
    QMetaObject::Connection clipPropsConn_;
    QDockWidget          *qDockEventEditor_ = nullptr;
    SEventEditorDock     *eventEditor_      = nullptr;
    QMetaObject::Connection eventEditorConn_;
    // The two axis links, kept so a re-link (a new project, a testkit call)
    // replaces them instead of stacking a second lambda on the same signal.
    QMetaObject::Connection axisZoomConn_;
    QMetaObject::Connection axisScrollConn_;
    // The arranger view those two follow; linkEventEditorAxis() re-seeds only
    // when it changes.
    QPointer<SMVActualView> axisLinkedTo_;
    QDockWidget          *qDockVirtualKeys_ = nullptr;
    SVirtualKeyboardDock *virtualKeys_      = nullptr;

    // The SEVENTH dock (proposal 38 gate 2). Created in the ctor beside the
    // other six and hidden on a first run, for the reason every dock here is:
    // shell CONTRACT inv. 4 fixes the restore order (openMostRecent() ->
    // restoreWindowLayout() -> show()), and restoreState() can only place docks
    // that already exist. Its objectName, "dock_media_browser", is the whole
    // persistence mechanism -- docked/floating/closed round-trips through the
    // existing ui/windowState blob and needs no settings key.
    // --- the MIXER PANE, the ninth dock (proposal 48 M1 / D10) ----------
    // Created in the constructor like every other one, because restoreState()
    // can only place docks that already exist (inv. 4). Hidden on a first run
    // and thereafter riding entirely on the opaque `ui/windowState` blob --
    // no settings key of its own for visibility.
    QDockWidget        *qDockMixer_ = nullptr;
    SMixerPane         *mixerPane_  = nullptr;
    QMetaObject::Connection mixerRootConn_;

    QDockWidget        *qDockMediaBrowser_ = nullptr;
    SMediaBrowserPanel *mediaBrowser_      = nullptr;

    // The EIGHTH dock (proposal 40 M3e AC 5) -- the Feel Flow puppet. Same
    // standing as every dock above: created in the ctor, persisted by its
    // objectName alone, hidden on a first run. It is PAINT ONLY (see
    // SFeelFlowPuppetWidget): everything it knows arrives through setPose().
    QDockWidget           *qDockFeelFlowPuppet_ = nullptr;
    SFeelFlowPuppetWidget *feelFlowPuppet_      = nullptr;

    // The meterTick pump for the dock above. Resolves the track (active lane
    // when it is a track, else the first with a fresh result), maps STALE to
    // the INVALID pose, and hands one pose to the widget. Does NOTHING at all
    // when the dock is hidden -- the visibility check is the first statement.
    void updateFeelFlowPuppet_( offset_t pos );
    QAction *actClipProps_ = nullptr;   // the F2 (default) binding

    // Permanent mode indicator on the right of the status bar.
    QLabel *modeLabel_;

    // --- the solo indicator (QBX-257) -------------------------------------
    //
    // ITS OWN PERMANENT WIDGET, beside modeLabel_ and deliberately not inside
    // it: modeLabel_ is the mixer view's hover/drag mode line (see
    // buildStatusBar) and would fight with it, while the transient
    // showMessage() area -- "Saved %1", the skipped-lane notice -- is wrong
    // for state that PERSISTS until the user does something about it.
    //
    // THE COMMAND IS THE QAction, not the button: the same object carries the
    // menu entry, so the menu item and the badge cannot drift apart, there is
    // one owner of the enabled state, and the clear is scriptable.
    class SSoloIndicator *soloIndicator_ = nullptr;
    QAction *actClearSolos_ = nullptr;
    QMetaObject::Connection soloSetConn_;     // a solo flag moved (any scope)
    QMetaObject::Connection soloScopeConn_;   // the scope changed
    QMetaObject::Connection soloTabsConn_;    // the active tab's root changed

    // --- the record-arm indicator, the same widget one flag over -----------
    //
    // WHAT TELLS IT. Not a per-lane signal: an arm is set by `arm-track` and
    // by nothing else (every button and every script goes through the verb),
    // and the verb ends in SAppContext::liveLanesChanged(). That is the one
    // chokepoint, so SApplication raises `liveLanesMayHaveChanged()` there and
    // this badge recomputes -- a SUPERSET, since the same call carries an
    // input or monitor change, which is why the name says "may". The walk is
    // one pass over the lane trees and the badge repaints only when its text
    // actually moves.
    class SArmIndicator *armIndicator_ = nullptr;
    QAction *actDisarmAll_ = nullptr;
    // Edit > "Purge unused clips..." (QBX-319). GREYED unless
    // sunusedclips::list() has a row: refreshPurgeUnusedClipsEnabled_() runs
    // on the Edit menu's aboutToShow(), so the state is computed when the
    // user looks, from the same list the confirmation shows and the verb
    // indexes. No model signal announces a change to the list, and the menu
    // opening is the one moment the answer is needed.
    QMenu   *editMenu_ = nullptr;
    QAction *actPurgeUnusedClips_ = nullptr;
    void refreshPurgeUnusedClipsEnabled_();
    QMetaObject::Connection armSetConn_;      // the live set may have moved
    // ATTACH ONCE, NEVER AGAIN -- describeTrackDetailDock's rule and its
    // reason, plus one of its own: if the describe seam re-read the model on
    // every call, a build whose three signals were never connected would
    // still describe the right badge, and the gate for "the indicator FOLLOWS
    // a solo" would be gating nothing.
    bool statusIndicatorsAttached_ = false;
    int  refusalShownSerial_ = 0;   // see refusalShownSerial()

    // --- window-layout persistence (proposal 46 M1/M2) --------------------
    //
    // Set by closeEvent() immediately after its own save, and read by
    // saveWindowLayout() as a refusal. WITHOUT IT the aboutToQuit handler
    // fires AFTER closeProject() has run and overwrites the good blob with one
    // taken from a window that no longer has a central widget — which is
    // exactly the layout closeEvent's own comment has warned since it was
    // written does not round-trip through restoreState(). The flag encodes
    // "the UI this blob describes is gone"; call ordering only encodes that by
    // accident.
    bool layoutFrozen_ = false;
    // The blob last written, so the M2 timer can skip an unchanged INI write.
    QByteArray lastSavedLayout_;
    // M2: a separator drag emits NO Qt signal — QMainWindow has no
    // layout-changed notification of any kind — so a timer is the only thing
    // that can catch one before a crash or a force-quit takes it. Never
    // started under --test-case.
    QTimer *layoutSaveTimer_ = nullptr;
};

#endif
