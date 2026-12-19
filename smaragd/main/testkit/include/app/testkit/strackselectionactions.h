#ifndef STRACKSELECTIONACTIONS_H
#define STRACKSELECTIONACTIONS_H

#include "app/actions/saction.h"
#include <QString>

// Multi-track selection test verbs.
//
// The feature under test is a GESTURE plus a broadcast, and neither is
// expressible as a sequence of model actions: a script that wrote the mixer's
// selection itself and then submitted one set-track-mute per track would prove
// only that the script can loop. So select-track drives the REAL head click
// (with its modifiers) and track-head-toggle presses the REAL M/S/R button;
// assert-track-selection then reads the resulting set off the model. Same
// shape as drag-clip-edge and group-track (testkit CONTRACT inv. 5) — the
// route runs through SMainWindow because testkit may not include app/timeline.

// select-track — one head click.
//
//   trackPath  = "0"      index-path from the root mixer
//   modifiers  = ""       "", "ctrl", "shift", or "ctrl+shift"
//
// Plain replaces the selection with this lane, ctrl toggles its membership,
// shift selects the lane range from the anchor (the last non-shift click).
// Not undoable — a selection is view state here, not project state.
class SSelectTrackAction : public SAction {
public:
    QString name() const override { return QStringLiteral( "select-track" ); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString trackPath_ = QStringLiteral( "0" );
    QString modifiers_;
};

// track-head-toggle — press a track head's toggle button.
//
//   trackPath = "0"       index-path from the root mixer (must have a HEAD,
//                         i.e. its lane is visible)
//   control   = "mute"    mute | solo | arm | takes | group
//   on        = "1"       the state to drive the button TO (no-op if already)
//
// This is the only route to the broadcast: pressing M on a head that is part
// of a multi-selection has to reach every selected lane, as ONE undo step.
class STrackHeadToggleAction : public SAction {
public:
    QString name() const override { return QStringLiteral( "track-head-toggle" ); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString trackPath_ = QStringLiteral( "0" );
    QString control_   = QStringLiteral( "mute" );
    bool    on_        = true;
};

// drag-track — grip-drag a track head and drop it on a lane ROW.
//
//   trackPath = "1"       the head that is grabbed (index-path)
//   targetRow = "0"       the lane row to drop on, in the flattened tree
//   mode      = "onto"    onto = nest into that row's track
//                         before = insert at that row's top boundary
//                         (targetRow == the row count means "below the last")
//
// Grabbing a head that is part of the selection drags the WHOLE selection;
// grabbing any other head selects it first and drags it alone. Rows, not
// pixels, so the script does not encode the current zoom.
class SDragTrackAction : public SAction {
public:
    QString name() const override { return QStringLiteral( "drag-track" ); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString trackPath_ = QStringLiteral( "0" );
    int     targetRow_ = 0;
    bool    nestOnto_  = true;
};

// fader-key — send Home/End straight to a track head's LIVE fader (item j).
//
//   trackPath = "0"       index-path from the root mixer (must have a HEAD)
//   key       = "Home"    "Home" or "End"
//
// The point is that the fader must never react to Home/End itself — they
// must reach the transport (SMainWindow::gotoRangeStart/gotoRangeEnd) exactly
// as if the fader had never been focused. See
// SSMVMixerControl::tkSendFaderKey: it delivers a real QKeyEvent through
// QApplication::sendEvent, the same dispatch a real keystroke uses, so this
// exercises SSMVMixerControl::eventFilter's interception rather than a
// re-spelling of it. Not undoable — like select-track, it drives a UI gesture,
// not a model edit (the transport move it triggers is asserted separately,
// e.g. by wait-playhead/assert-source-position).
/**
 * `arranger-menu` - PERFORM ONE ITEM of the arranger's context menu (QBX-207).
 *
 * The menu is built per right-click from state no script could set, so until
 * this verb nothing could reach it at all -- including the items that have
 * been on it for years. It aims the REAL builder (`SMVActualView::ctGlobalShow`)
 * at (lane, time, optional clip) and triggers one item, so what runs is the
 * production handler a user's click runs.
 *
 * `item` is the item's objectName when it has one (`new-midi-clip`) and
 * otherwise a PREFIX of its label with the mnemonic `&` removed -- a prefix
 * because several labels carry a parenthetical reason that changes with the
 * project.
 *
 * REFUSED when the menu does not offer the item, and ALSO when it offers it
 * GREYED: a disabled item is one the user could not have clicked, so
 * `expectReject="true"` over a greyed item is a real assertion about the UI
 * rather than about the handler.
 */
class SArrangerMenuAction : public SAction {
public:
    QString name() const override { return QStringLiteral( "arranger-menu" ); }
    QStringList knownAttributes() const override
    { return { "trackPath", "at", "clip", "takeRow", "item" }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString trackPath_ = QStringLiteral( "0" );
    qint64  at_        = 0;    // timeline FRAMES, the click position
    int     clip_      = -1;   // < 0 = the pointer was on the lane, not a clip
    // >= 0 aims the SUB-LANE showing that take rather than the track's own
    // lane, which is the only state where "Play <take> alone" is offered.
    int     takeRow_   = -1;
    QString item_;
};

/**
 * `queue-sample-file` - THE ANSWER THE FILE CHOOSER WOULD HAVE GIVEN
 * (QBX-209).
 *
 * "Insert sample" is the one item on the arranger menu whose handler opens a
 * MODAL QFileDialog, so `arranger-menu item="insert-sample"` alone cannot
 * reach it: `exec()` headless is a hang, not a refusal. This queues the path
 * the chooser would have returned, and the next `arranger-menu` (or Ctrl+
 * Return) takes it and runs the REAL slot with it.
 *
 * ONE-SHOT, so two inserts need two calls -- a case cannot queue once and
 * have a later trigger quietly reuse the answer.
 *
 * It queues a CHOICE, it does not place anything: it submits no action, is not
 * undoable, and on its own it changes nothing a later assertion can see. A
 * verb that placed the sample itself would pass while the menu item was broken
 * (testkit CONTRACT inv. 5), which is the whole reason the gesture goes
 * through the menu.
 */
class SQueueSampleFileAction : public SAction {
public:
    QString name() const override
    { return QStringLiteral( "queue-sample-file" ); }
    QStringList knownAttributes() const override { return { "path" }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString path_;
};

/**
 * `assert-arranger-menu` - WHAT THAT MENU OFFERS (QBX-207), the read-only
 * twin of `arranger-menu` over the same builder.
 *
 * Matches substrings of `SMVActualView::describeMenu()`, which reads
 * `items=<n>|<key>=<0|1>[*]|...` in menu order, 1 enabled and 0 greyed, `*`
 * checked. Keys are as `arranger-menu`'s `item`.
 *
 * ...and then, for every item carrying an `objectName`, a LABELS HALF
 * (QBX-211): `|labels|<objectName>:<label>|...`. Giving an item a stable key
 * takes its LABEL out of the first half, and for several items on this menu
 * the label is where the REASON lives -- "(no take columns)", "(select a
 * range first)", "(covers the whole column)". Without this half, naming the
 * items would have made the greyed item's reason unassertable. The halves use
 * different separators (`=` and `:`) so a substring match cannot cross from
 * one to the other, and the labels half is APPENDED last so no existing
 * assertion moves.
 *
 * It exists because `arranger-menu` alone cannot tell "the item is missing"
 * from "the item is greyed" -- both are a refusal -- and those are different
 * bugs.
 */
class SAssertArrangerMenuAction : public SAction {
public:
    QString name() const override
    { return QStringLiteral( "assert-arranger-menu" ); }
    QStringList knownAttributes() const override
    { return { "trackPath", "at", "clip", "takeRow", "contains", "absent" }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString trackPath_ = QStringLiteral( "0" );
    qint64  at_        = 0;
    int     clip_      = -1;
    int     takeRow_   = -1;
    QString contains_;
    QString absent_;
};

/**
 * `fader-drag` - ONE HELD DRAG of a lane's fader (QBX-206).
 *
 * The `fader-key` twin, and the only verb that can state the undo claim this
 * ticket is about: a drag HOLDS the handle, streams `steps` values and lets
 * go, so the whole burst must land as ONE undo entry while a SECOND call must
 * land as a second. `set-track-volume` cannot express it (two calls are two
 * gestures by construction) and neither can a setValue()-based seam, which
 * emits no sliderPressed and so makes every tick look like its own gesture.
 *
 * The lane must have a HEAD, as `fader-key` requires; `db` is the dB to land
 * on and a `db` the fader already holds is REFUSED rather than silently
 * asserting nothing.
 */
class SFaderDragAction : public SAction {
public:
    QString name() const override { return QStringLiteral( "fader-drag" ); }
    QStringList knownAttributes() const override
    { return { "trackPath", "db", "steps" }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString trackPath_ = QStringLiteral( "0" );
    double  db_        = 0.0;
    int     steps_     = 4;
};

class SFaderKeyAction : public SAction {
public:
    QString name() const override { return QStringLiteral( "fader-key" ); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString trackPath_ = QStringLiteral( "0" );
    QString key_       = QStringLiteral( "Home" );
};

// head-fader — drive a lane's HEAD fader to a dB value (proposal 45 AC4.4).
//
//   trackPath = "0"   index-path from the root mixer; `$master` reaches the
//                     master lane, which is the case this verb exists for
//   db        = "0"   the dB to move the fader to
//
// It drives the SLIDER, so the real chain runs: valueChanged -> sliderToDB ->
// applyVolume_ -> strackpath::pathOf() -> set-track-volume. That chain is what
// is under test -- a head whose slider moves and whose action never fires is
// D9's write-side defect, and only a HEARD level separates the two.
//
// REFUSED when the lane has no head, which is exactly what a HIDDEN lane means,
// and when the fader already holds the requested tick (setValue would emit
// nothing, so the case would assert nothing while reporting success).
//
// NOT undoable itself: the handler submits the real set-track-volume, and that
// is the undo step -- the automation-UI-gesture rule.
//
// THE CURVE DOES NOT ROUND-TRIP (sDbToFader(0.0) is tick -191, whose dB is
// +0.0625), so assert a BAND around what you asked for, never an exact value.
class SHeadFaderAction : public SAction {
public:
    QString name() const override { return QStringLiteral( "head-fader" ); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString trackPath_ = QStringLiteral( "0" );
    double  db_        = 0.0;
};

// assert-track-volume — a track's fader value, in dB.
//
//   trackPath = "0"       index-path from the root mixer
//   volumeDb  = "0"       expected value (SObject::getVolume(), dB)
//   tolerance = "0.001"
//
// Exists to prove a gesture did NOT move a fader — fader-key's whole point
// (item j) is that Home/End reach the transport and leave the fader alone,
// which no existing assert verb could state.
class SAssertTrackVolumeAction : public SAction {
public:
    QString name() const override { return QStringLiteral( "assert-track-volume" ); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString trackPath_ = QStringLiteral( "0" );
    double  volumeDb_  = 0.0;
    double  tolerance_ = 0.001;
};

// assert-track-pan — the stored SObject::pan_ of a track (proposal 49 M3).
//
//   trackPath = "0"    index-path from the root mixer ($master / $send<N> too)
//   pan       = "0"    expected value, [-1, 1]
//   tolerance = "1e-6"
//
// The twin of assert-track-volume, and it exists for the same reason: to prove
// a gesture did NOT move the stored value. `set-track-pan` on a Read-family
// `self:Pan` lane writes a POINT instead of the field, and only this can see
// the difference.
class SAssertTrackPanAction : public SAction {
public:
    QString name() const override { return QStringLiteral( "assert-track-pan" ); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString trackPath_ = QStringLiteral( "0" );
    double  pan_       = 0.0;
    double  tolerance_ = 1e-6;
};

// assert-track-selection — the mixer's selection, as index-paths.
//
//   paths   = "0;1"       SEMICOLON-separated (a path itself is
//                         comma-separated), compared as a SET
//   primary = "1"         optional: the path that must be the primary
//
// An empty paths="" asserts nothing is selected.
class SAssertTrackSelectionAction : public SAction {
public:
    QString name() const override { return QStringLiteral( "assert-track-selection" ); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString paths_;
    QString primary_;
    bool    hasPrimary_ = false;
};

// assert-track-name — a track's display name (SObject::getSName()).
//
//   trackPath = "0"       index-path from the root mixer
//   name      = ""        exact match; checked only when non-empty
//   prefix    = ""        name.startsWith(prefix); checked only when non-empty
//   suffix    = ""        name.endsWith(suffix); checked only when non-empty
//   differsFrom = ""      another track's index-path; asserts the two names
//                         are NOT equal (checked only when non-empty)
//
// At least one of name/prefix/suffix/differsFrom must be given. Exists for
// add-track's generated default name: the disambiguation strategy (vary the
// END of the name before the front — a narrow track-control column shows the
// front and drops the tail) has no other observable surface, since
// set-track-name overwrites whatever add-track picked.
class SAssertTrackNameAction : public SAction {
public:
    QString name() const override { return QStringLiteral( "assert-track-name" ); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString trackPath_;
    QString name_;
    QString prefix_;
    QString suffix_;
    QString differsFrom_;
};

// click-monitor-speaker -- the track head's MONITOR SPEAKER (QBX-143).
//
//   trackPath = "0"       index-path; the lane must have a HEAD
//   button    = "left"    left = click the REAL button (its clicked() signal):
//                         the next mode, Auto -> On -> Off -> Auto
//                         right = build the menu its right-click opens and
//                         trigger the item labelled `item`
//   item      = ""        (right only) e.g. "On", "Off", "Auto (tape machine)"
//
// Not undoable itself: the button pushes its own set-monitor-mode (one per
// selected lane, in one macro), which `<undo/>` reverses. REFUSED when the
// lane has no head, the head has no speaker (a system lane), or the menu has
// no such item.
class SClickMonitorSpeakerAction : public SAction {
public:
    QString name() const override { return QStringLiteral( "click-monitor-speaker" ); }
    QStringList knownAttributes() const override
    { return { QStringLiteral( "trackPath" ), QStringLiteral( "button" ),
               QStringLiteral( "item" ) }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString trackPath_ = QStringLiteral( "0" );
    QString button_    = QStringLiteral( "left" );
    QString item_;
};

// pick-arm-menu -- one item of the track head's ARM-button right-click menu
// (QBX-465): the input device and channel picker, and its Monitor submenu.
//
//   trackPath = "0"   index-path; the lane must have a HEAD with an R button
//   item      = ""    the label path, steps separated by '>', e.g.
//                     "Input device > File input (../test_autosaw.wav) > Mono > 2"
//                     or "Input device > None" or "Monitor > On"
//
// The menu is built by the head's own builder and the leaf is TRIGGERED, so
// the pick runs the code a user's click runs: for a device channel that is
// set-track-input, the head's recording channels and set-track-input again,
// in one macro. Not undoable itself (`<undo/>` reverses what it pushed).
// REFUSED when the lane has no head or R button, or any step is missing,
// disabled or of the wrong kind.
class SPickArmMenuAction : public SAction {
public:
    QString name() const override { return QStringLiteral( "pick-arm-menu" ); }
    QStringList knownAttributes() const override
    { return { QStringLiteral( "trackPath" ), QStringLiteral( "item" ) }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString trackPath_ = QStringLiteral( "0" );
    QString item_;
};

// assert-monitor-menu -- the Monitor menu of a lane's LIVE head (QBX-143).
//
//   trackPath = "0"
//   menu      = "speaker" the speaker's right-click menu, or "arm" -- the
//                         "Monitor" submenu of the arm button's right-click menu
//   contains / absent     substring checks against
//                         Monitor[<label>=<0|1>{<tooltip>}|...]
//   sameAs    = ""        "speaker" | "arm": the OTHER menu's spelling must be
//                         identical -- the two are one builder, and a copy that
//                         drifted by one label, tooltip or check fails here
//
// Read-only. Fails when the menu does not exist.
class SAssertMonitorMenuAction : public SAction {
public:
    QString name() const override { return QStringLiteral( "assert-monitor-menu" ); }
    QStringList knownAttributes() const override
    { return { QStringLiteral( "trackPath" ), QStringLiteral( "menu" ),
               QStringLiteral( "contains" ), QStringLiteral( "absent" ),
               QStringLiteral( "sameAs" ) }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString trackPath_ = QStringLiteral( "0" );
    QString menu_      = QStringLiteral( "speaker" );
    QString contains_;
    QString absent_;
    QString sameAs_;
};

#endif  // STRACKSELECTIONACTIONS_H
