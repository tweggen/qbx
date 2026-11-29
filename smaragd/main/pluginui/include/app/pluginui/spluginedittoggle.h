#ifndef SPLUGINEDITTOGGLE_H
#define SPLUGINEDITTOGGLE_H

// spluginedittoggle.h — WHAT AN EDIT GESTURE DOES TO AN EDITOR THAT IS
// ALREADY OPEN (QBX-208).
//
// Edit on a plugin entry (the mixer's insert row, the Track Detail dock's row,
// its double-click, its context menu) toggles the plugin's window, by the
// author's rule (thinktank, QBX-208 log, 2026-11-28):
//
//   closed                          -> open it;
//   open and IN FRONT               -> close it;
//   open but not in front (buried)  -> raise and activate it, do NOT close it,
//                                      so a click never closes a window the
//                                      user cannot see;
//   open as a FLOATING CLAP window  -> close it (a plain toggle: the window is
//                                      the plugin's own, and the host can
//                                      neither raise it nor tell whether it is
//                                      in front).
//
// "IN FRONT" CANNOT BE "IS THE ACTIVE WINDOW NOW", and that is what this file
// is about. Every Edit affordance lives in the MAIN window, and the press that
// starts the gesture activates the main window before any handler runs
// (click-to-activate, on Windows, macOS and the usual X11 window managers). Read
// literally, the editor is never active when Edit runs, and Edit would never
// close anything. The author's decision (option A): the editor is in front when
// it was the active window JUST BEFORE this gesture's own press activated the
// main window. Hence two pieces:
//
//   1. An ACTIVATION HISTORY: which top-level window is active, which one was
//      active before it, and when the change happened. Fed by
//      QGuiApplication::focusWindowChanged (popups excluded -- a context menu is
//      not a window the user can "have in front").
//   2. A GESTURE SNAPSHOT taken at every mouse press and key press outside a
//      popup: the window that was in front when that input began, by
//      frontWindowAt(). An Edit command reads the LATEST snapshot, which for the
//      button is its own press, for a double-click the first press of the pair
//      (the second arrives as a MouseButtonDblClick, which takes no snapshot),
//      and for the context menu the right-press that opened it (nothing inside
//      the open popup takes one).
//
// THE RULE, frontWindowAt(t): the window active at t -- unless it became active
// LESS THAN kActivationGraceMs before t, in which case that activation is taken
// to be the press's own, and the answer is the window active before it. On
// Windows and macOS the activation is delivered before the press; on X11 the
// window manager may focus the window AFTER the press is delivered, in which
// case the history has not moved yet and the first half of the rule answers.
//
// THE TESTKIT'S SEAM IS THE INPUT, NOT THE RULE. A --test-case run never maps a
// window, so nothing ever becomes active. noteActivation() is what the
// focusWindowChanged handler itself calls, and a case calls it to write a
// history ("the editor became active 500 ms before the press, the main window
// 10 ms before it"); the rule, the snapshot and the decision are the product's.
//
// Main thread only.

#include <QPointer>
#include <QString>
#include <QWidget>

#include <cstdint>

namespace spluginedittoggle {

// How close before a press an activation must be to count as that press's own.
// The activation a click causes and the press itself are delivered in one
// event-loop pass, so they should sit a few ms apart; 100 ms is the author's
// bound, clear of that and well short of the time a user takes between
// clicking the main window and reaching for Edit. Every Edit toggle logs the
// gap it saw (`edit toggle: ... gap N ms`) so a real desktop can confirm it.
constexpr std::int64_t kActivationGraceMs = 100;

// Milliseconds on the monotonic clock this module keeps its history on.
std::int64_t nowMs();

// Install the focus listener and the input snapshot filter, once. Idempotent;
// every SPluginEffectStrip constructor calls it.
void ensureInstalled();

// Record that `window` (a top-level widget, or nullptr for "none of ours":
// another application is in front) became the active window at `atMs`.
void noteActivation( QWidget *window, std::int64_t atMs );

// The window that was in front when an input arriving at `atMs` began (the
// rule above). Null when none of ours was.
QWidget *frontWindowAt( std::int64_t atMs );

// Take the gesture snapshot for an input arriving at `atMs`. The event filter
// calls it for every press outside a popup; a gesture seam calls it where its
// synthetic input stands in for a press the app filter would have seen.
void noteGestureInput( std::int64_t atMs );

// The window that was in front when the latest gesture began.
QWidget *frontAtGesture();

// How long before the latest gesture's input the last activation happened, in
// ms, or -1 when none was seen. Large when the press's own activation had not
// arrived yet (the X11 order), small when it came first. Logged by every Edit toggle, which is how the
// grace below is measured on a real desktop.
std::int64_t gestureActivationGapMs();

// What one Edit gesture does to a slot's editor, decided from:
//   open       is any editor of this slot open?
//   floating   is it a floating CLAP window?
//   inFront    is its window frontAtGesture()?
enum class Decision { Open, Close, Raise, CloseFloating };
Decision decide( bool open, bool floating, bool inFront );
QString  decisionName( Decision d );   // "open" | "close" | "raise" | "close-floating"

// Bring an open editor window forward: un-minimise, show, raise, activate.
// Under --test-case it puts nothing on screen (the app's headless rule) and
// only counts. raiseCount() is the number of times it was asked, so a case can
// tell "the raise branch ran" from "nothing happened".
void raiseWindow( QWidget *w, bool showWindow );
int  raiseCount();

}  // namespace spluginedittoggle

#endif
