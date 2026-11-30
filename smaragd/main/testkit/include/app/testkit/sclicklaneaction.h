#ifndef SCLICKLANEACTION_H
#define SCLICKLANEACTION_H

#include <QStringList>

#include "app/actions/saction.h"
#include "tw/core/twtypes.h"
#include <QString>

// click-lane — one real click (press+release, no move) into a track's LANE
// (the clip-drawing area, as opposed to its head/control column).
//
//   trackPath = "0"      index-path from the root mixer
//   time      = "0"      project frame to click at; turned into a pixel by
//                         the arranger's own zoom/scroll, exactly as a real
//                         click would be
//   modifiers = ""       "", "ctrl", "shift", or "ctrl+shift" — same spelling
//                         as select-track. Applied to BOTH the track
//                         selection (SStdMixerView::applyTrackSelectionClick,
//                         the same rule the head already uses) and, when the
//                         click lands on a clip, the clip's own selection.
//
// Runs the REAL mouse handlers (SMVActualView::mousePressEvent /
// mouseReleaseEvent) via SStdMixerView::clickLane — the drag-clip-edge twin
// for a click that may hit no clip at all. Lands on a clip if one covers
// `time` on that track's composite lane, empty lane space otherwise.
// Not undoable itself: track/clip selection is view state; anything the
// click submits as a model action (it never does for a zero-movement click,
// but the handlers are shared with the drag gestures) carries its own
// inverse.
class SClickLaneAction : public SAction {
public:
    QString name() const override { return QStringLiteral( "click-lane" ); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString  trackPath_ = QStringLiteral( "0" );
    offset_t time_ = 0;
    QString  modifiers_;
};

// double-click-lane — click-lane's DOUBLE-click twin, and double-click-clip's
// twin for a double-click that may hit no clip at all.
//
//   trackPath = "0"      index-path from the root mixer
//   time      = "0"      project frame to double-click at
//   modifiers = ""       same spelling as click-lane
//
// Runs the REAL mouse handlers (SMVActualView::mouseDoubleClickEvent) via
// SStdMixerView::doubleClickLane — the only route to double-clicking a bare
// FOLDER LANE (no clip at `time`), which double-click-clip cannot reach
// because it requires an existing clip to address. Lands on a clip if one
// covers `time` (same as double-click-clip), empty lane space otherwise.
// Not undoable itself; whatever the real handler does (open a tab, show take
// lanes, toggle a fold) carries its own undo story where it has one.
class SDoubleClickLaneAction : public SAction {
public:
    QString name() const override { return QStringLiteral( "double-click-lane" ); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString  trackPath_ = QStringLiteral( "0" );
    offset_t time_ = 0;
    QString  modifiers_;
};

// band-select — one real RUBBER-BAND drag across the arranger's lanes
// (QBX-229): press on empty space, move, release, with the modifiers held.
//
//   fromTrack   = "0"    index-path of the lane the PRESS lands on (a root
//                         qualifier works, as everywhere: "Drums:0")
//   fromTakeRow = "-1"   < 0 the composite lane; >= 0 that take sub-lane
//   fromTime    = "0"    project frame of the press
//   toTrack     = "0"    the lane the RELEASE lands on
//   toTakeRow   = "-1"
//   toTime      = "0"    project frame of the release
//   modifiers   = ""     "", "shift", "ctrl", "alt" or combinations with '+'
//
// Runs SMVActualView::mousePressEvent/mouseMoveEvent/mouseReleaseEvent via
// SStdMixerView::bandSelect, each corner vertically centred on its row and
// turned into pixels by the arranger's own zoom/scroll. REFUSED when the
// press did not arm a band (it landed on a clip, say) -- the release is still
// sent, so the refused gesture is whatever that press really was. Not
// undoable itself: the band submits its own set-selection, which is.
class SBandSelectAction : public SAction {
public:
    QString name() const override { return QStringLiteral( "band-select" ); }
    QStringList knownAttributes() const override
    {
        return { QStringLiteral( "fromTrack" ), QStringLiteral( "fromTakeRow" ),
                 QStringLiteral( "fromTime" ), QStringLiteral( "toTrack" ),
                 QStringLiteral( "toTakeRow" ), QStringLiteral( "toTime" ),
                 QStringLiteral( "modifiers" ) };
    }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString  fromTrack_ = QStringLiteral( "0" );
    int      fromTakeRow_ = -1;
    offset_t fromTime_ = 0;
    QString  toTrack_ = QStringLiteral( "0" );
    int      toTakeRow_ = -1;
    offset_t toTime_ = 0;
    QString  modifiers_;
};

// split-selection — the split command ('s' / "Split object"), run exactly as
// a real keypress or menu click runs it: SStdMixerView::ctSplitSample().
// Splits every clip in the CURRENT SELECTION whose extent strictly contains
// the global locator (start < locator < end), or — when nothing is selected —
// the last-clicked clip. Takes no attributes: set up the selection (or the
// last click, via click-lane / drag-clip-edge) and the locator first.
class SSplitSelectionAction : public SAction {
public:
    QString name() const override { return QStringLiteral( "split-selection" ); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;
};

// cleanup-takes-gesture (plan 53 §6.3, QBX-195) — the CLEAN-UP SWEEP AS A
// USER REACHES IT, which is a different thing from `cleanup-takes` and is why
// this verb exists at all.
//
// `cleanup_takes.qxa` already drives the VERB, so a second case submitting the
// same verb would gate nothing new. What P6 left unbuilt was everything
// between a menu click and that verb: resolving the scope, translating the
// clip SELECTION into `clips=` (which the verb cannot do -- `objects/cut` may
// not see a selection), asking the confirmation, and submitting the result as
// one undo step. This drives exactly that, through
// SMainWindow::cleanupTakesGesture -> SStdMixerView::cleanupTakesGesture, the
// same two calls the Edit menu and the lane context menu make.
//
//   scope             "selection" (default) — the Edit menu's and the dock
//                     button's scope: the CLIP SELECTION, or the whole project
//                     when nothing is selected. Set up the selection first
//                     (set-selection / click-lane).
//                     "tracks" — the lane context menu's scope: every take
//                     column on the last-clicked track and on the other
//                     selected tracks. Set up the click first (click-lane).
//   answer            "yes" (default) — supply the confirmation's two answers
//                     from the attributes below instead of opening it. This is
//                     the ONE seam a scripted run uses, and it has to exist:
//                     a modal in a headless run is a hang, so the interactive
//                     path can only ever DECLINE there.
//                     "ask" — drive the interactive path instead, which under
//                     --test-case declines and therefore removes nothing. That
//                     is the gate on "nothing happens without a confirmation".
//   includeOriginals  "0" — the dialog's first checkbox, as answered.
//   files             "0" — its second. **No case sets this to 1**: it moves
//                     files to the OS trash, which a -j4 suite may not do. The
//                     verb carries it so the attribute is reachable at all and
//                     so a hand-run can exercise it.
//   expectRemoved     "-1" (unset = not checked) — how many takes the gesture
//                     removed. ZERO is a legitimate answer (nothing to do, or
//                     declined), so this is EXACT rather than a floor: a gate
//                     that only said "at least one" could not tell the cancel
//                     branch from the sweep.
//
// Not undoable itself: the gesture submits its own `cleanup-takes`, and
// undoing THAT is what reverses the sweep.
class SCleanupTakesGestureAction : public SAction {
public:
    QString name() const override
    { return QStringLiteral( "cleanup-takes-gesture" ); }
    QStringList knownAttributes() const override
    {
        return { QStringLiteral( "scope" ), QStringLiteral( "answer" ),
                 QStringLiteral( "includeOriginals" ),
                 QStringLiteral( "files" ),
                 QStringLiteral( "expectRemoved" ) };
    }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString scope_            = QStringLiteral( "selection" );
    QString answer_           = QStringLiteral( "yes" );
    bool    includeOriginals_ = false;
    bool    files_            = false;
    int     expectRemoved_    = -1;
};

// isolate-take-gesture (plan 53 §4.3, QBX-186) — "HEAR ONE TAKE ALONE" driven
// through the ARRANGER rather than through `select-take whole="1"` directly.
//
// Without it the gesture half of QBX-186 is ungated: a sabotage that made the
// take-lane menu item submit a PLAIN `select-take` passed the whole suite,
// which is the feature being wholly broken for every user with the suite
// green. This verb runs the same `SStdMixerView::isolateTakeGesture` the menu
// item's handler runs, so the resolution of the column, the refusal, and the
// flag reaching the action are all on a path a case can stand on.
//
//   clip           the column, as an index-path ("0,0")
//   take           which take to isolate
//   expectRefused  "0" (default) the gesture must go through; "1" it must
//                  REFUSE. EXACT, not a floor: the refusal is the whole
//                  content of the menu item's disabled state, and a gate that
//                  accepted either answer would gate neither.
//
// What remains out of reach is the QAction itself — its label and its enabled
// flag. Nothing in the suite builds the arranger's lane popup off screen (the
// same gap that leaves "Create &asset from range" and QBX-195's "Clean up
// takes" item ungated), but the DECISION behind the enabled flag is
// `takeIsolateOffered`, which is what `expectRefused` reads.
//
// Not undoable itself: the gesture submits its own `select-take`, and undoing
// THAT is what restores the comp map.
class SIsolateTakeGestureAction : public SAction {
public:
    QString name() const override
    { return QStringLiteral( "isolate-take-gesture" ); }
    QStringList knownAttributes() const override
    {
        return { QStringLiteral( "clip" ), QStringLiteral( "take" ),
                 QStringLiteral( "expectRefused" ) };
    }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString clip_;
    int     take_          = -1;
    bool    expectRefused_ = false;
};

// wheel-scroll (AC-g1) — one REAL QWheelEvent to the arranger canvas, exactly
// as a physical notch would be delivered, so the follow-playhead HOLD
// (SMVActualView::armFollowHold) is exercised through its actual call site
// rather than by moving the view directly (set-lane-view's scrollX=, which
// bypasses every arm point on purpose).
//
//   deltaY    = "600"    angleDelta units — one QWheelEvent's worth of a
//                         single notch; positive = wheel "up".
//   modifiers = "shift"  which SOpt wheel-action slot fires: the arranger's
//                         default maps plain wheel to vertical (track)
//                         scroll and Shift+wheel to horizontal PAN, so
//                         "shift" is what a case wanting the follow-hold
//                         gate needs (see main/servicesui's SOpt::WheelShift).
//
// Not undoable: a wheel scroll is view state, never a model edit.
class SWheelScrollAction : public SAction {
public:
    QString name() const override { return QStringLiteral( "wheel-scroll" ); }
    QStringList knownAttributes() const override
    { return { QStringLiteral( "deltaY" ), QStringLiteral( "modifiers" ) }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    int     deltaY_ = 600;
    QString modifiers_;
};

// select-all (AC-a3) — Ctrl-A, driven through SMainWindow::
// sendSelectAllShortcut(): a ShortcutOverride offered to the current focus
// widget first, then either that widget's own keyPressEvent or (nothing
// claimed it) the window's "Select All" QAction — the same fork a real
// keystroke goes through. No attributes: what it does depends on WHICH
// WIDGET has focus (set that up first, e.g. with activate-tab or
// show-event-editor) exactly as a real Ctrl-A would.
//
// Not undoable itself: the arranger's answer is ONE SSetSelectionAction,
// which carries its own inverse; the piano roll's answer is view state.
class SSelectAllAction : public SAction {
public:
    QString name() const override { return QStringLiteral( "select-all" ); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;
};

// press-arranger-key (QBX-324) — one key press on the ACTIVE arranger's lane
// area, through the SHORTCUT MAP (SStdMixerView::tkPressKey): a
// ShortcutOverride offered to the lane area first, then the enabled window
// QAction bound to the key fires instead of the press, or, with none, the
// press is delivered. The only route a script has to a WindowShortcut QAction
// such as "Insert sample" (Ctrl+Return) as the KEY reaches it.
//
//   key     = "ctrl+return" | "ctrl+enter"  (default ctrl+return; anything
//                                            else is REJECTED on read)
//   takenBy = ""   when set, the press is REFUSED unless a QAction took the
//                  key and its text (mnemonic '&' removed) equals this, so a
//                  case can tell "the slot ran and did nothing" from "the key
//                  never reached the slot".
//
// Not undoable itself: what the key triggers submits its own action.
class SPressArrangerKeyAction : public SAction {
public:
    QString name() const override { return QStringLiteral( "press-arranger-key" ); }
    QStringList knownAttributes() const override
    { return { QStringLiteral( "key" ), QStringLiteral( "takenBy" ) }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString key_ = QStringLiteral( "ctrl+return" );
    QString takenBy_;
};

// deselect-all — the Ctrl(Cmd)+Shift+A twin of select-all, driven through
// SMainWindow::sendDeselectAllShortcut(). Same fork, same caveat: headlessly
// it can only ever exercise the arranger's default branch (clearing the
// active tab's clip selection as one undoable SClearSelectionAction), never
// the piano roll's own ShortcutOverride handling — QApplication::
// focusWidget() is always null in a --test-case run.
class SDeselectAllAction : public SAction {
public:
    QString name() const override { return QStringLiteral( "deselect-all" ); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;
};

// nudge-clip-pitch (QBX-243) — the arranger's clip-transpose KEYS ("+", "-",
// Shift for 10 cents), run by triggering the active arranger's own QAction for
// that step, the object the key sequence is bound to. `cents` = "100" (one of
// 100, -100, 10, -10; anything else is REFUSED). Transposes every selected clip
// of the ACTIVE tab's root, or the last-clicked clip when nothing is selected,
// as ONE undo step (the gesture's own composite of `set-pitch`). Not undoable
// itself.
class SNudgeClipPitchAction : public SAction {
public:
    QString name() const override { return QStringLiteral( "nudge-clip-pitch" ); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;
    QStringList knownAttributes() const override
        { return { QStringLiteral( "cents" ) }; }
private:
    int cents_ = 100;
};

// assert-clip-properties (QBX-243) — `contains` / `absent` against the clip
// properties dock's SClipPropertiesPanel::describe(), refreshed first:
//   page=<none|audio|midi>|clips=<n>|midiClips=<n>|name=<text>|midiName=<text>
//   |autoFade=<status line>|pitch=<cents>
// read off the panel's own widgets. Read-only.
class SAssertClipPropertiesAction : public SAction {
public:
    QString name() const override { return QStringLiteral( "assert-clip-properties" ); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;
    QStringList knownAttributes() const override
        { return { QStringLiteral( "contains" ), QStringLiteral( "absent" ) }; }
private:
    QString contains_;
    QString absent_;
};

#endif  // SCLICKLANEACTION_H
