#ifndef _SEVENTUITESTACTIONS_H_
#define _SEVENTUITESTACTIONS_H_

#include <QString>

#include "app/actions/saction.h"

/**
 * The event-editor test verbs (proposal 37 P4, design 6.4).
 *
 * All four go through the SHELL, exactly as `drag-clip-edge` and `assert-meter`
 * do: testkit may not include app/eventui or app/timeline
 * (tools/check_layering.py; testkit CONTRACT inv. 5), and the point of these
 * verbs is that the REAL widget runs - a script that poked the model instead
 * would test the script.
 */

/**
 * `virtual-key` - one press on the virtual keyboard.
 *
 * TWO MODES, because the keyboard does two things and a case needs to address
 * them separately (proposal 21 L2, design D9):
 *
 *   (default)              WRITE a note at the LOCATOR through `add-note`.
 *                          The target is the first event clip in the SELECTION,
 *                          else the first one on the SELECTED TRACK. With
 *                          neither, the verb FAILS rather than doing nothing
 *                          quietly - a case asserts that with `expectReject`.
 *                          The note lands as a nested `add-note` action, so
 *                          `<undo count="1"/>` after this verb removes it.
 *
 *   hold="1"               PLAY it: a note-on on the computer keyboard's
 *                          in-process MIDI PORT, which a live-armed instrument
 *                          track hears exactly as it hears hardware. Nothing is
 *                          written and nothing lands on the undo stack.
 *   release="1"            the matching note-off. `key="-1"` releases every key
 *                          the dock is holding.
 *   durationMs="N"         with hold: send the note-off N ms later, pacing on
 *                          the ONE steady clock (MidiOutScheduler::hostNowNs)
 *                          and PUMPING the event loop while it waits - every
 *                          clock a case cares about only advances when events
 *                          are processed.
 *
 * The two modes are deliberately not folded into one "do both": a case that is
 * measuring what an instrument SOUNDS must not also be editing the project
 * under the measurement, while the real mouse handler does both precisely
 * because a user pressing a key means both.
 */
class SVirtualKeyAction : public SAction
{
public:
    SVirtualKeyAction() = default;

    QString name() const override { return QStringLiteral( "virtual-key" ); }
    QStringList knownAttributes() const override
    { return { QStringLiteral( "key" ), QStringLiteral( "velocity" ),
               QStringLiteral( "durationTicks" ), QStringLiteral( "hold" ),
               QStringLiteral( "release" ), QStringLiteral( "durationMs" ) }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    int    key_ = 60;
    double velocity_ = 100.0;
    qint64 durationTicks_ = 960;
    bool   hold_ = false;
    bool   release_ = false;
    int    durationMs_ = 0;
};

/**
 * `drag-note` - the `drag-clip-edge` twin for the piano roll. It works out
 * where the addressed note is ON SCREEN and sends real press / move / release
 * events to the view, so the gesture arithmetic under test is the one a
 * pointer drives.
 *
 *   lane="notes" (default)  : move the note to (toTick, toKey)
 *   lane="notes" edge="end" : resize it so it ENDS at toTick
 *   lane="velocity"         : drag its velocity-lane bar to toValue (1..127)
 *
 * The drop is PIXEL-QUANTISED and then snapped to the editor's grid, so a case
 * must assert on a range or on a grid position, never on an exact arbitrary
 * tick - the same caveat drag-clip-edge carries.
 *
 * The gesture submits its own `set-notes` on release; `<undo count="1"/>` after
 * it reverses the drag.
 */
/**
 * `event-editor-key` - REAL key presses on the piano roll (QBX-203).
 *
 * The keyboard twin of `drag-note`, and the only verb that can express an
 * AUTO-REPEAT: `repeat="n"` sends one ordinary press followed by n repeats,
 * so a case can assert that one HELD arrow costs ONE undo step while two
 * separate presses cost two. Nothing else in the testkit reaches
 * `SPianoRollView::keyPressEvent` at all, so the arrow nudge and the
 * editor's own Delete had no coverage before this.
 */
class SEventEditorKeyAction : public SAction
{
public:
    SEventEditorKeyAction() = default;

    QString name() const override
        { return QStringLiteral( "event-editor-key" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString clip_;
    QString key_;  // left | right | up | down | delete | backspace | select-all
    int     repeats_ = 0;
};

/**
 * `event-editor-double-click` - a REAL double-click on the piano roll's note
 * grid at (`tick`, `key`), content ticks (QBX-221).
 *
 * The editor has no Draw mode: a double-click on EMPTY grid creates a note of
 * one grid division there, selected, through `add-note`; on a note it is a
 * second press. The verb sends press / release / double-click / release, the
 * sequence Qt itself delivers, so `mouseDoubleClickEvent` is what runs.
 */
class SEventEditorDoubleClickAction : public SAction
{
public:
    SEventEditorDoubleClickAction() = default;

    QString name() const override
        { return QStringLiteral( "event-editor-double-click" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString clip_;
    qint64  tick_ = 0;
    int     key_  = 60;
};

/**
 * `scroll-event-editor-time` - the event editor's REAL horizontal scroll bar
 * (QBX-216). `to` is "start", "end" or a pixel value; the bar's own
 * valueChanged is what moves the shared time axis. Assert the outcome with
 * `assert-event-editor`'s `hSync=|atStart=|atEnd=|clipStartVisible=|
 * clipEndVisible=` fields.
 */
class SScrollEventEditorTimeAction : public SAction
{
public:
    SScrollEventEditorTimeAction() = default;

    QString name() const override
        { return QStringLiteral( "scroll-event-editor-time" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString clip_;
    QString to_ = QStringLiteral( "start" );
};

/**
 * `drag-note-past-edge` - AUTO-SCROLL (QBX-216). Presses at (`tick`, `key`) -
 * on a note a MOVE, on empty grid a MARQUEE - moves past `edge` (right | left
 * | top | bottom) with real events, runs `steps` auto-scroll steps and
 * releases there. REJECTED unless the real move armed the auto-scroll timer,
 * so the steps alone cannot pass a gesture that never scrolls.
 */
class SDragNotePastEdgeAction : public SAction
{
public:
    SDragNotePastEdgeAction() = default;

    QString name() const override
        { return QStringLiteral( "drag-note-past-edge" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString clip_;
    qint64  tick_ = 0;
    int     key_  = 60;
    QString edge_ = QStringLiteral( "right" );
    int     steps_ = 10;
};

/**
 * `draw-cc` - one CC point drawn in the piano roll's controller lane
 * (QBX-342), through the REAL widgets: the dock's CC combo and "Lane" button
 * show the lane of `controller` (only the controllers the combo offers - 1, 7,
 * 10, 11, 64, 74 - can be reached, as for a user), then a real press in that
 * lane at `tick`, a move and a release at the height that reads `value`. The
 * lane's own handlers clamp and snap and submit the ONE `set-events` the
 * gesture commits, so `<undo count="1"/>` takes it back.
 *
 * `value` 0 releases on the lane's FLOOR - the row just below it, where a user
 * who drags down past the bottom edge lets go. A value is pixel-quantised:
 * one pixel of the 40 px lane is 127/40 = 3.2 units, so only 0 and 127 (the
 * floor and the top row) arrive exactly.
 *
 * XML format:
 * <draw-cc clip="0,0" controller="7" tick="960" value="0"/>
 */
class SDrawCcAction : public SAction
{
public:
    SDrawCcAction() = default;

    QString name() const override { return QStringLiteral( "draw-cc" ); }
    QStringList knownAttributes() const override
    { return { QStringLiteral( "clip" ), QStringLiteral( "controller" ),
               QStringLiteral( "tick" ), QStringLiteral( "value" ) }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString clip_;
    int     controller_ = 1;
    qint64  tick_ = 0;
    double  value_ = 0.0;
};

class SDragNoteAction : public SAction
{
public:
    SDragNoteAction() = default;

    QString name() const override { return QStringLiteral( "drag-note" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString clip_;
    qint64  tick_ = 0;
    int     key_ = 60;
    int     channel_ = -1;
    qint64  toTick_ = 0;
    int     toKey_ = -1;
    QString edge_;                              // "" | "end"
    QString lane_ = QStringLiteral( "notes" );  // "notes" | "velocity"
    double  toValue_ = -1.0;
    // QBX-142: "" (press, move, release) | "press-move" (the drag stays
    // held) | "release" (let go of the held drag where it is) - drag-range's
    // spelling, so a case can hold a note drag open across playback ticks.
    QString phase_;
    // AC-a2: "" | "ctrl" | "alt" | "shift", "+"-joined, spelled exactly as
    // drag-clip-edge's own `modifiers` attribute. Ctrl on a note BODY (lane
    //="notes", edge="") copies it instead of moving it; every other
    // combination is unchanged (Ctrl-drag on the velocity/CC lanes stays a
    // plain drag, and Ctrl on an EDGE stays a resize).
    QString modifiers_;
};

/**
 * `scroll-event-editor-keys` - drives the piano roll's REAL vertical key
 * scrollbar (SPianoRollView::tkScrollKeys -> QScrollBar::setValue), so a case
 * can prove the full 0-127 MIDI pitch range is actually reachable through the
 * widget under test, not merely through the clamp arithmetic in isolation.
 *
 * `topKey` is the key requested at the TOP of the grid; it is clamped into
 * the currently reachable range exactly as dragging the scrollbar handle to
 * either end would clamp. Follow with `assert-event-editor` (no `clip=`, so
 * it re-binds to whatever this call left selected/bound) and check its
 * `topKey=`/`botKey=` fields - `botKey=0` after `topKey="0"` and
 * `topKey=127` after `topKey="200"` (out of range, clamped at the top) is
 * what proves the full range.
 *
 * Not undoable: a scroll position is view state, exactly like the arranger's
 * own zoom/scroll.
 *
 * XML format:
 * <scroll-event-editor-keys clip="0,0" topKey="0"/>
 */
class SScrollEventEditorKeysAction : public SAction
{
public:
    SScrollEventEditorKeysAction() = default;

    QString name() const override
    { return QStringLiteral( "scroll-event-editor-keys" ); }
    QStringList knownAttributes() const override
    { return { QStringLiteral( "clip" ), QStringLiteral( "topKey" ) }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString clip_;
    int     topKey_ = 0;
};

/**
 * `assert-piano-roll-playhead` - the piano roll's playhead LINE (QBX-433,
 * eventui inv. 22), read from SEventEditorView::playhead(), the function the
 * paint draws it from:
 *
 *   playing=…|master=…|frame=…|x=…|visible=…|sounding=…|inClip=…|bright=…|
 *   moves=…|lag=<raw locator - master>|
 *
 * `lag` is APPENDED here, by the verb: the raw locator read before and after
 * the view's own describe, and the pair retried when a publication straddled
 * it (assert-heard-position's viewLag discipline), so it is what the view's
 * drawnPlayheadPos() converted -- never recomputed from the latencies.
 * `minFrame`/`maxFrame` bound `frame`, `minMoves` bounds `moves` ("-1" =
 * unchecked). `clip` binds the dock first (root-qualified); empty describes
 * what is bound.
 */
class SAssertPianoRollPlayheadAction : public SAction
{
public:
    SAssertPianoRollPlayheadAction() = default;

    QString name() const override
    { return QStringLiteral( "assert-piano-roll-playhead" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString clip_;
    QString contains_;
    QString absent_;
    qint64  minFrame_ = -1;
    qint64  maxFrame_ = -1;
    int     minMoves_ = -1;
};

/**
 * `assert-piano-roll-keys` - the piano roll's LIT KEYS (QBX-432, eventui
 * inv. 23), read from SPianoRollView::litKeys(), the function the paint
 * lights them from, after draining the input tap the way its 10 ms poll
 * would (so a case needs no wait after `midi-in-event`):
 *
 *   input=<k;k…>|playback=<k;k…>|port=…|channel=…|tap=0/1|
 *
 * `clip` binds the dock first (root-qualified); empty describes what is
 * bound.
 */
class SAssertPianoRollKeysAction : public SAction
{
public:
    SAssertPianoRollKeysAction() = default;

    QString name() const override
    { return QStringLiteral( "assert-piano-roll-keys" ); }
    QStringList knownAttributes() const override
    { return { QStringLiteral( "clip" ), QStringLiteral( "contains" ),
               QStringLiteral( "absent" ) }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString clip_;
    QString contains_;
    QString absent_;
};

/**
 * `assert-event-editor` - what the REAL dock, built in the main window and
 * never shown, reports for a clip.
 *
 * `describe()` reads
 *
 *   kind=…|notes=N|grid=…|linked=0/1|empty=0/1|selection=N|<view fields>
 *
 * and `contains=` matches a CONTIGUOUS substring of it, which is why the field
 * order is fixed. `grabPng` paints the dock into the test output directory:
 * coverage of the paint paths, never an oracle.
 */
class SAssertEventEditorAction : public SAction
{
public:
    SAssertEventEditorAction() = default;

    QString name() const override
    { return QStringLiteral( "assert-event-editor" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString clip_;
    QString kind_ = QStringLiteral( "pianoroll" );
    QString contains_;
    QString absent_;
    QString grabPng_;
    int     grabWidth_ = 720;
    int     grabHeight_ = 360;
    // QBX-244: "0" describes the dock as it stands, binding nothing (see
    // SMainWindow::describeEventEditor). Written only when "0".
    bool    rebind_ = true;
};

/**
 * `assert-track-head` - the track head's DENSITY rules, through the real
 * widget built off screen (SMainWindow::describeTrackHead).
 *
 * `describe()` reads
 *
 *   density=…|w=…|h=…|btns=M,S,R,T,G,A|I=0/1|A=0/1|fitW=…|fitH=…|name=…
 *
 * `fitW`/`fitH` are the "hiding beats clipping" rule made assertable: the
 * VISIBLE strip must fit the lane height it was given.
 *
 * Since proposal 37 P6 the string ends `|Amode=<off|trim|read|touch|latch|
 * write>` - the track's automation MODE, reported at EVERY density, because
 * the "A" button hides on a short lane while the mode does not stop existing.
 * `grabPng` paints that same off-screen head into the test output directory:
 * coverage of the paint paths (the mode colour), never an oracle.
 */
class SAssertTrackHeadAction : public SAction
{
public:
    SAssertTrackHeadAction() = default;

    QString name() const override
    { return QStringLiteral( "assert-track-head" ); }
    QStringList knownAttributes() const override
    { return { QStringLiteral( "trackPath" ), QStringLiteral( "headHeight" ),
               QStringLiteral( "contains" ), QStringLiteral( "absent" ),
               QStringLiteral( "grabPng" ), QStringLiteral( "grabWidth" ),
               QStringLiteral( "grabHeight" ), QStringLiteral( "live" ) }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString trackPath_ = QStringLiteral( "0" );
    int     headHeight_ = 160;
    // QBX-170: describe the arranger's OWN head (no rebuild, headHeight
    // ignored), so a value seen arrived through that head's signal wiring.
    bool    live_ = false;
    QString contains_;
    QString absent_;
    QString grabPng_;
    int     grabWidth_ = 0;
    int     grabHeight_ = 0;
};

// QBX-354: every state button's LETTER against its FACE, read through the
// head's `ink=` field (SSMVMixerControl::describeHead -> SStateButton::
// describe, i.e. the button's own style sheet, never the colour table). Each
// listed button must report an explicit face and letter for its resting state
// and, where its sheet has a `:checked` rule, for its engaged state too, at a
// WCAG contrast of at least `min`. `contains`/`absent` match the ink string.
// QBX-395: `mixerTrack` (a strip by NAME, `arrangement` as assert-mixer-pane)
// judges that mixer strip's M/S/R instead, read off ITS `ink=` field; with
// `sameAsHead="1"` each listed button's rest and on pair must also equal the
// head's for the lane at `trackPath`.
class SAssertButtonContrastAction : public SAction
{
public:
    SAssertButtonContrastAction() = default;

    QString name() const override
    { return QStringLiteral( "assert-button-contrast" ); }
    QStringList knownAttributes() const override
    { return { QStringLiteral( "trackPath" ), QStringLiteral( "headHeight" ),
               QStringLiteral( "buttons" ), QStringLiteral( "min" ),
               QStringLiteral( "contains" ), QStringLiteral( "absent" ),
               QStringLiteral( "mixerTrack" ), QStringLiteral( "arrangement" ),
               QStringLiteral( "sameAsHead" ) }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString trackPath_ = QStringLiteral( "0" );
    int     headHeight_ = 160;
    QString buttons_ = QStringLiteral( "M,S,R,T,G,I,A" );
    double  min_ = 4.5;
    QString contains_;
    QString absent_;
    QString mixerTrack_;     // QBX-395: non-empty = judge this mixer strip
    QString arrangement_;
    bool    sameAsHead_ = false;
};


/**
 * `piano-roll-key` - the piano roll's KEYBOARD AUDITION (QBX-434, eventui
 * inv. 24), through REAL pointer events on the REAL key column.
 *
 *   clip     = ""        root-qualified clip the editor binds first (empty =
 *                        what it holds). A different clip IS a clip switch.
 *   phase    = "press"   press | move | release | tap | focus-out | close-editor
 *                          press   a mouse press on `key`'s row of the key
 *                                  column (or a touch point's press);
 *                          move    the held pointer moves onto `key`'s row
 *                                  (a glissando);
 *                          release the pointer lets go;
 *                          tap     press, pump the event loop `durationMs`,
 *                                  release;
 *                          focus-out  a real FocusOut event to the view;
 *                          close-editor  the event editor dock is hidden
 *                                  (SMainWindow's visibility handler).
 *   key      = "60"
 *   pointer  = "mouse"   "mouse", or a touch point id (0, 1, ...): each touch
 *                        point holds its own key, so a chord is several.
 *   durationMs = "0"     tap only.
 *
 * A press stamps the MIDI-in reference time (`smidiin::setLastInjectedHostNs`)
 * so `assert-audio-onset afterMidiIn="1" fromMidiIn="1"` measures the key's
 * onset from it. Not undoable, and drives nothing that is.
 */
class SPianoRollKeyAction : public SAction
{
public:
    SPianoRollKeyAction() = default;

    QString name() const override { return QStringLiteral( "piano-roll-key" ); }
    QStringList knownAttributes() const override
    { return { QStringLiteral( "clip" ), QStringLiteral( "phase" ),
               QStringLiteral( "key" ), QStringLiteral( "pointer" ),
               QStringLiteral( "durationMs" ) }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString clip_;
    QString phase_ = QStringLiteral( "press" );
    int     key_ = 60;
    QString pointer_ = QStringLiteral( "mouse" );
    int     durationMs_ = 0;
};

/**
 * `assert-audition` - SKeyAudition::describe() (QBX-434, shell inv. 101):
 *
 *   held=<0|1>|keys=<k;k…>|track=<edited>|consumer=<name|->|channel=<c>|
 *   velocity=96|hold=<held tracks|->|live=<0|1>|out=<port:ch,…|->|
 *   hint=<text|->|tailMs=<ms>|sent=<n>|
 *
 *   contains = "", absent = "". Not undoable.
 */
class SAssertAuditionAction : public SAction
{
public:
    SAssertAuditionAction() = default;

    QString name() const override { return QStringLiteral( "assert-audition" ); }
    QStringList knownAttributes() const override
    { return { QStringLiteral( "contains" ), QStringLiteral( "absent" ) }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString contains_;
    QString absent_;
};

#endif // _SEVENTUITESTACTIONS_H_
