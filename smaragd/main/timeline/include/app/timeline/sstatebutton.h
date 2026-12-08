#ifndef SSTATEBUTTON_H
#define SSTATEBUTTON_H

#include <QColor>
#include <QString>

#include "app/model/sautomationlane.h"   // SAutomationMode

class QPushButton;

// THE TRACK HEAD'S STATE BUTTONS -- M, S, R, T, G, I and A, and the monitor
// speaker after the name (QBX-143) -- and the ONE place their colours are named
// (QBX-354).
//
// Each button carries its own style sheet, so the widget style never reaches
// it (theme CONTRACT, "Two things this style does NOT do"): whatever this file
// says is what is painted, under the shipped dark theme and under `system`
// alike. That is deliberate. The head's body is custom-painted dark blue in
// EVERY theme (SSMVMixerControl::paintEvent), so a button whose face followed
// the platform palette would be a light square on a dark head under `system`,
// and its letter could not be one colour that reads on both.
//
// THE RULE THIS FILE KEEPS: every letter reaches WCAG AA, 4.5:1 against the
// face it sits on, in every state. Before QBX-354 the released state set only
// `color:#303030` -- chosen on 2026-08-19 for the light native face, two days
// before the dark theme shipped -- and under that theme it sat on the style's
// #3C3634 at 1.1:1, i.e. invisible. The author's direction was a light grey on
// a dark face; the engaged states keep their identity colours (mute red, solo
// yellow, record red, takes blue, group green, instrument violet), two of them
// darkened just enough for a white letter to reach 4.5:1.
//
// Every face is declared WITH a border, and that is load-bearing: a QPushButton
// rule without one keeps the style's NATIVE panel, and SBrownProStyle paints
// that panel from its own tokens rather than from the palette the sheet sets,
// so the declared background would never reach the screen. With a border,
// QStyleSheetStyle draws the whole box itself.
namespace SStateButton {

// Monitor is the speaker after the track name (QBX-143). Its ENGAGED state
// is "lit": the track's input is audible right now (SLiveMonitor::
// isInputMonitored); its mode is the glyph, not a colour.
enum class Kind { Mute, Solo, Arm, Takes, Group, Instrument, Monitor };

// A face and the letter painted on it.
struct Ink {
    QColor face;
    QColor letter;
};

// The released state of every CHECKABLE kind -- one neutral dark face and one
// light-grey letter, so "off" reads the same on every button.
Ink released();
// The pointer-over and held variants of `released()`: they change the face
// only, and the letter must still read on them.
Ink releasedHover();
Ink releasedPressed();
// The engaged (checked) state of `k`. For Instrument, which is not checkable,
// its one and only state.
Ink engaged( Kind k );
// The automation button "A": its face follows the track's automation MODE
// rather than a checked state (proposal 37 P6). Off is the released look.
Ink automation( SAutomationMode m );

// The complete style sheet for a button of kind `k` / for "A" in mode `m`,
// built from the functions above and from nothing else.
QString styleSheet( Kind k );
QString automationStyleSheet( SAutomationMode m );

// WHAT A BUTTON'S OWN STYLE SHEET MAKES IT PAINT, read back from the sheet the
// widget carries -- the same text QStyleSheetStyle paints from -- never from
// the functions above. A face only counts when its rule also declares a
// border (see the header comment); otherwise it is left invalid, and so is a
// colour the sheet does not state. `hasEngaged` says whether the sheet has a
// `:checked` rule at all.
struct Painted {
    Ink  rest;          // `QPushButton { ... }`
    Ink  engaged;       // `QPushButton:checked { ... }`, over `rest`
    bool hasEngaged = false;
};
Painted painted( const QPushButton *b );

// The describe() spelling of one button, for the head's `ink=` field:
//   M.rest:#3a3a3a/#d0d0d0,M.on:#d04040/#ffffff
// `rest` is the button's own rule (released, for a checkable kind); `on` is
// its `:checked` rule over it, present only when the sheet has one.
// A colour the sheet does not state (or a face without a border) is spelled
// `native`. `tag` is the button's letter as the head names it.
QString describe( const QString &tag, const QPushButton *b );

// A SECOND MOUNT: the mixer strip's M/S/R (QBX-395, mixerui CONTRACT inv. 63)
// carry `styleSheet( Kind::Mute | Solo | Arm )` too, and report them through
// `describe()` in their own `ink=`. They read this table, never a copy of it.

} // namespace SStateButton

#endif // SSTATEBUTTON_H
