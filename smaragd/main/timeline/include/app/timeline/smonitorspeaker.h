#ifndef SMONITORSPEAKER_H
#define SMONITORSPEAKER_H

#include <QPushButton>

#include "app/objects/track/strack.h"   // STrack::MonitorMode

// THE TRACK HEAD'S MONITOR SPEAKER (QBX-143), the small speaker after the
// track-name field, REAPER style. Two things are shown on it and they are kept
// apart on purpose:
//
//   * the MODE -- Auto, On or Off -- is the GLYPH: a speaker with an "A"
//     beside it, with sound waves, or struck through. Every mode is visible at
//     rest, so a glance tells a lane that will monitor from one that never
//     will. DEFAULT (QBX-141) draws the mark of the mode it RESOLVES to (the
//     Options default) with a bar under it, so a Default lane is told apart
//     from one set to that mode by hand and still shows what it will do.
//   * whether the input is AUDIBLE RIGHT NOW is the FACE: lit (the engaged
//     colour of SStateButton::Kind::Monitor) or the released face every other
//     head button has. Auto on an armed lane is lit while the transport is
//     stopped or recording and dark on plain Play.
//
// "Lit" is the button's CHECKED state, so the colour comes from the one table
// in sstatebutton.h like every other head button (the `:checked` rule), and the
// head's `ink=` read-back and `assert-button-contrast` reach it unchanged. The
// head sets it from SLiveMonitor::isInputMonitored(), the live lane's own
// answer; nothing on this widget decides it. That is why a click must NOT
// toggle it (nextCheckState is a no-op): a click asks for the next MODE, and
// whether that mode makes the input audible is for the live lane to say.
class SMonitorSpeaker : public QPushButton
{
    Q_OBJECT
public:
    explicit SMonitorSpeaker( QWidget *parent = nullptr );

    // The glyph. Set by the head from the track's mode AS SET and the mode
    // it resolves to (the same for an explicit mode; the Options default for
    // Default); repaints on a change of either.
    void setMode( STrack::MonitorMode m, STrack::MonitorMode resolved );
    STrack::MonitorMode mode() const { return mode_; }
    STrack::MonitorMode resolvedMode() const { return resolved_; }

    // The face. Set by the head from the live lane's answer.
    void setLit( bool lit );
    bool isLit() const { return isChecked(); }

    // The click cycle, Default -> On -> Off -> Auto -> Default (the author's
    // order, QBX-141; before it Auto -> On -> Off -> Auto), so the first click
    // on a new lane still asks for On.
    static STrack::MonitorMode nextMode( STrack::MonitorMode m );
    // "default" / "auto" / "on" / "off", STrack's own spelling.
    static QString modeText( STrack::MonitorMode m )
    { return STrack::monitorModeToString( m ); }

protected:
    // A click is a request for the next mode, never a change of "lit".
    void nextCheckState() override {}
    // The face and border come from the style sheet (QPushButton::paintEvent);
    // the glyph is drawn over it in the LETTER colour that same sheet states,
    // read back through SStateButton::painted, so the glyph is held to the same
    // contrast as every other button's letter.
    void paintEvent( QPaintEvent *e ) override;

private:
    STrack::MonitorMode mode_     = STrack::MonitorMode::Default;
    STrack::MonitorMode resolved_ = STrack::MonitorMode::Auto;
};

#endif // SMONITORSPEAKER_H
