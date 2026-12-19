
#ifndef _SSMVMIXERCONTROL_H
#define _SSMVMIXERCONTROL_H

#include <qwidget.h>
#include <QList>
#include "app/model/sobjectrenderer.h"
#include "tw/metering/tw_level_probe.h"
#include "app/model/sautomationlane.h"
// STrack::MonitorMode appears in a member signature, so a forward
// declaration will not do (proposal 21 L1b).
#include "app/objects/track/strack.h"

class SLevelMeter;
class SStdMixer;
class QGridLayout;
class QBoxLayout;
class SStdMixerView;
class SLink;
class QPushButton;
class QSlider;
class QLabel;
class QLineEdit;
class QMenu;
class SMonitorSpeaker;

class SSMVMixerControl
    : public QWidget
{
    Q_OBJECT
public:
    SSMVMixerControl(
        QWidget *parent, SStdMixerView &, STrack & );
    virtual ~SSMVMixerControl();
    virtual QSize sizeHint() const override;

    // The track this control drives (used to re-match controls to tracks after
    // a reorder).
    STrack &getTrack() const { return tk_; }

    // Tree presentation: indent depth, whether this is a foldable parent, and
    // its fold state. The control indents its content, draws a fold triangle for
    // parents, and offsets its grip handle accordingly.
    void setTreeInfo( int depth, bool foldable, bool collapsed );
    int depth() const { return depth_; }

protected:
    // A grip strip across the top of the control is the drag handle for
    // reordering this track; the rest of the control is its normal channel strip.
    void paintEvent( QPaintEvent * ) override;
    void mousePressEvent( QMouseEvent * ) override;
    void mouseMoveEvent( QMouseEvent * ) override;
    void mouseReleaseEvent( QMouseEvent * ) override;
    // Right-click on a head shows the arranger's track menu (see
    // SStdMixerView::showTrackContextMenu) — the heads have none of their own.
    void contextMenuEvent( QContextMenuEvent * ) override;
    void resizeEvent( QResizeEvent * ) override;
    // A head has no time axis, so the wheel means what it means over the
    // arranger canvas: the configured scroll / zoom gestures. Child widgets
    // that ignore the wheel (buttons, labels, the meter) propagate here on
    // their own; the FADER keeps its own wheel (1 dB per notch) and is the one
    // deliberate exception.
    void wheelEvent( QWheelEvent * ) override;
    // Watches the fader for a double-click, which resets it to 0.0 dB.
    bool eventFilter( QObject *, QEvent * ) override;

protected slots:
    void sliderValueChanged( int value );
    void sliderValueChanged( double value );

    // Button -> model.
    void muteToggled( bool );
    void soloToggled( bool );
    void armToggled( bool );
    // Name field -> model, through set-track-name so a rename is undoable and
    // actually reaches the project file. Fires on Enter and on focus-out; a
    // no-op when the string did not change, so merely clicking through a head
    // never puts an entry on the undo stack.
    void commitTrackName();
    // Button -> view: expand/collapse this track's take lanes (UI-only state
    // on SStdMixerView; the rebuild this triggers deletes this control via
    // deleteLater, which is safe from inside the handler).
    void takesToggled( bool );
    // "I": open the instrument slot's parameter editor (slot 0). The button is
    // shown only when slot 0 IS an instrument, so this cannot be reached
    // otherwise; the native-editor route is proposal 33 M3.
    void instrumentClicked();
    // "A": automation mode (proposal 37 P6, design D5/6.1). A LEFT click
    // CYCLES Off -> Trim -> Read -> Touch -> Latch -> Write -> Off; a right
    // click picks one from a menu.
    //
    // WHICH LANE IT GOVERNS: **every automation lane the track owns**, its own
    // `self:` lanes and its plugin slots' `param:` lanes alike, in one undo
    // macro. That is the reference-DAW reading of a per-track automation mode
    // (a write pass records what the hand touches, whatever it touched), and
    // it is the only reading under which a single button on the head is not
    // ambiguous the moment a track owns two lanes. A track that owns NO lane
    // yet gets a `self:Volume` lane created in the mode being cycled to, so
    // the button always does something the user can see.
    void automationClicked();
    void showAutomationModeMenu();
    // "G": edit-group shortcut — lock this track's subtree together, or
    // dissolve the whole group it belongs to (one undo macro of
    // set-edit-group actions).
    void groupToggled( bool );
    void onEditGroupChanged( int );
    // Model -> button (keeps the buttons in sync if the flag changes elsewhere).
    void onMutedChanged( bool );
    void onSoloChanged( bool );
    void onArmedChanged( bool );

    // Recording channel selection context menu
    void showChannelMenu();
    void setRecordingChannels( uint32_t channels );
    // The two live-input verbs (proposal 21 L1b, design D9), over the
    // selection like every other head toggle, plus the tooltip that
    // ANNOUNCES the live state - including a refused rate.
    void setTrackInput_( const QString &device, unsigned mask );
    // The MIDI/keyboard half (proposal 21 L2, design D9): submits a spec that
    // is ALREADY the portable spelling STrack wants - "keyboard" or
    // "midi:<port>:<ch|any>" - rather than one this control assembles from a
    // device id and a mask. Shares setTrackInput_'s over-the-selection macro
    // discipline and its tooltip refresh.
    void setTrackInputSpec_( const QString &spec );
    void setMonitorMode_( STrack::MonitorMode mode );
    // THE MONITOR SPEAKER (QBX-143). fillMonitorMenu_ is the ONE builder of
    // the Monitor menu: the arm button's right-click menu adds it as its
    // "Monitor" submenu (buildChannelMenu_), the speaker's right-click opens it
    // as the whole menu (buildSpeakerMenu_). A left click on the speaker asks
    // for the next mode (monitorSpeakerClicked_); refreshMonitorSpeaker_ paints
    // the mode as the glyph and SLiveMonitor::isInputMonitored as the face.
    void fillMonitorMenu_( QMenu *mon );
    void buildSpeakerMenu_( QMenu &menu );
    void showSpeakerMenu_();
    void monitorSpeakerClicked_();
    void refreshMonitorSpeaker_();
    // "Auto" / "On" / "Off": an explicit mode's word on the Monitor menu, for
    // its "Default (Options: X)" row (QBX-141).
    static QString monitorModeWord_( STrack::MonitorMode m );
    // The arm button's whole right-click menu, built and not shown; false when
    // there is no project or no audio input backend. showChannelMenu execs it.
    bool buildChannelMenu_( QMenu &menu );
    void refreshArmTooltip_();
    QString armTooltipText_() const;

    // Track selection highlight (the primary moved / the set changed).
    void onSelectedTrackChanged( STrack *track );
    void onSelectionChanged();

private:
    // The tracks this head's M / S / R / G toggles act on: the whole selection
    // when this lane is part of it, this lane alone otherwise. See
    // SStdMixerView::selectionTargets.
    QList<STrack *> toggleTargets() const;

    // Resolve this control's track index within the mixer model (-1 if gone).

    // Push the slider position to the value v (in dB) without re-submitting
    // an action (model -> view update).
    void setSliderSilently( double v );

    // Apply a new track volume (in dB) through the action system. Shared by the
    // fader drag and the double-click-to-reset path.
    void applyVolume_( double dB );

    // Push the pan slider to `p` ([-1, 1]) without re-submitting an action.
    void setPanSliderSilently( double p );

    // Apply a new track pan through the action system (proposal 49 M4). The
    // pan twin of applyVolume_, split for the same reason: the double-click
    // reset must commit EXACTLY 0.0 (SPAN_DEFAULT), and an integer tick is not
    // where that value should come from.
    void applyPan_( double pan );

    // Pan is defined for TWO channels only (49 D1) and the conductor lane
    // refuses it (D2), so the control is DISABLED with a tooltip naming why
    // rather than silently committing something the verb will refuse.
    void syncPanEnabled();
    // QBX-114: the fader's counterpart -- disabled on the conductor lane,
    // which carries no audio.
    void syncVolumeEnabled();

    // Responsive layout management. The strip has to fit whatever lane height
    // it is given — lanes are individually sized and vertical zoom runs down to
    // a few pixels — so the layout adapts to BOTH dimensions. Anything that
    // does not fit is hidden, never clipped.
    void updateLayout();

    // Where the track name sits. The name belongs NEXT TO the M/S/R/T/G
    // buttons; which layout that is depends on how the buttons are arranged and
    // on whether the column is wide enough to hold both:
    //   BesideButtons — Full density: the buttons are a column, so the name goes
    //                   at the top of the right-hand column, beside them.
    //   InButtonRow   — Compact/Tiny: the buttons are a row and the name rides
    //                   at its end, taking the leftover width.
    //   OwnLine       — the fallback when that leftover is too narrow to read
    //                   (a five-button row already fills the 120 px column).
    enum class LabelSpot { BesideButtons, InButtonRow, OwnLine };
    void placeLabel( LabelSpot );
    // Whether a readable name still fits beside `btn`-sized visible buttons.
    bool nameFitsInButtonRow( int btn ) const;
    // Whether a COLUMN of nBtns `btn`-sized buttons still fits this lane's
    // height. It is what decides the strip's shape in Compact density.
    bool buttonColumnFits( int btn, int nBtns ) const;
    // The narrowest name field worth having; below it the name gets its own line.
    static constexpr int NAME_MIN_W = 56;
    LabelSpot labelSpot_ = LabelSpot::BesideButtons;   // where the ctor puts it

public:
    // Test face for the meter (see SMainWindow::describeTrackMeter). Non-const
    // because it re-applies the density rules for the current size first.
    QString describeMeter();

    // Test face for the STRIP (proposal 37 P4, design 6.1). Same shape and
    // same reason as describeMeter: it re-applies the density rules for the
    // current size first, because Qt delivers no resizeEvent to a widget that
    // was never shown. Reads
    //
    //   density=Full|w=120|h=160|btns=M,S,R,T,G,A|I=0|A=1|fitW=1|fitH=1|name=beside
    //
    // `I`/`A` are the instrument and automation buttons' VISIBILITY, and
    // fitW/fitH say the visible strip still fits the lane it was given - the
    // "hiding beats clipping" rule made assertable rather than eyeballed.
    QString describeHead();
    /// The widget the track's NAME is drawn in (QBX-102): its font is the
    /// "small font" every other mount is meant to match. For the ui-font seam.
    const QWidget *nameWidget() const;

    // The track's automation mode: the common mode of every lane it owns, or
    // the mode of the first one when they disagree, or Off when it owns none.
    SAutomationMode trackAutomationMode() const;
    // Set that mode on EVERY lane the track owns, as one undo macro. Creates a
    // `self:Volume` lane when the track owns none.
    void setTrackAutomationMode( SAutomationMode m );
    // TEST ENTRY POINT: push a measured level straight into this head's meter.
    // A head built for a grab is never SHOWN, so onMeterTick's isVisible() gate
    // (the first layer of the repaint-storm defence) would make every tick a
    // no-op and the grab would show a meter sitting at the floor — a picture of
    // the layout with the thing under test invisible in it. Returns the lanes
    // the meter is drawing.
    int tkPushMeterLevel( const twLevelSampleSet &s, qint64 nowMs );

    // TEST ENTRY POINT: press one of this head's toggle buttons ("mute",
    // "solo", "arm", "takes", "group") as a user does, driving the button's
    // own signal — which is what makes the selection BROADCAST the thing under
    // test rather than a re-spelling of it. No-op (true) when the button is
    // already in the requested state; false for an unknown name.
    bool tkClickToggle( const QString &which, bool on );

    // TEST ENTRY POINT (item j): send a synthetic Home/End key press directly
    // to the fader (qVolume_), exactly as Qt delivers a real keystroke to a
    // focused widget — this is what exercises eventFilter()'s Home/End
    // interception under QT_QPA_PLATFORM=offscreen, where nothing ever really
    // has OS-level keyboard focus. Returns false for an unknown key name.
    /// Proposal 45 AC4.4: drive this head's fader to `db` through the REAL
    /// valueChanged chain. False when there is no fader or the tick is
    /// unchanged (setValue would emit nothing and assert nothing).
    bool tkSetFaderDb( double db );
    /**
     * TEST ENTRY POINT for ONE HELD FADER DRAG (QBX-206) -- what tkSetFaderDb
     * above cannot express. It holds the handle down, streams `steps`
     * intermediate values and lets go, so the whole burst carries ONE gesture
     * token and must land as ONE undo entry, while a SECOND call must land as
     * a second. Nothing else in the testkit can tell those two claims apart:
     * setValue() alone emits no sliderPressed, so every tick would look like
     * its own gesture and a gate built on it would pass whatever the wiring
     * does. False when there is no fader or the target tick is the current one.
     */
    bool tkDragFaderDb( double db, int steps );
    bool tkSendFaderKey( const QString &key );

    // TEST ENTRY POINTS for the monitor speaker (QBX-143). tkClickMonitor()
    // clicks the REAL button (its clicked() signal, the wire a user's click
    // takes); false when this head has no speaker (a system lane).
    // tkDescribeMonitorMenu() builds the Monitor menu of `which` -- "speaker"
    // (its right-click menu) or "arm" (the "Monitor" submenu of the arm
    // button's right-click menu) -- through the same builder the gesture uses,
    // and spells it
    //   Monitor[Auto (tape machine)=1{<tooltip>}|On=0{<tooltip>}|Off=0{<tooltip>}]
    // (=1 is the check mark); empty when there is no such menu.
    // tkPickMonitorMenu() builds the same menu and TRIGGERS the item labelled
    // `label`; false when there is none.
    bool tkClickMonitor();
    QString tkDescribeMonitorMenu( const QString &which );
    bool tkPickMonitorMenu( const QString &which, const QString &label );
    // TEST ENTRY POINT for the ARM button's right-click menu (QBX-465). It
    // builds that menu through buildChannelMenu_ -- the builder the gesture
    // uses -- walks `path` (item labels separated by '>', e.g.
    // "Input device > File input (...) > Mono > 2") and TRIGGERS the leaf, so
    // the input pick runs exactly the code a user's click runs (the verb, the
    // recording channels, the second verb, one macro). False when any step of
    // the path is missing, disabled or not a submenu where one is needed.
    bool tkPickArmMenu( const QString &path );

private slots:
    // Proposal 34: one metering tick. Reads this track's frozen page at the
    // (already latency-compensated) position and feeds the meter, or decays it.
    void onMeterTick( offset_t pos, qint64 nowMs, bool live );
    // Proposal 37 P6: while a Read-family `self:Volume` lane exists, the fader
    // DISPLAYS the curve's value at the position being heard. Driven off the
    // metering tick because that is the one main-thread pump that keeps ticking
    // at a static position and for a tail after the transport stops - a fader
    // frozen at the value the curve had when playback stopped would be a lie.
    void pumpReadValue( offset_t pos );
    // The same for a Read-family `self:Pan` lane (proposal 49 M4).
    void pumpReadPan( offset_t pos );

private:
    static constexpr int WIDE_MODE_THRESHOLD = 156;  // ~130% of minimal width (120px)
    bool wideMode_ = false;
    // Vertical density, by available height:
    //   Full    — name + M/S/R/T/G column + vertical fader + dB readout
    //   Compact — name + one row of small buttons + horizontal fader
    //   Tiny    — name only (plus M/S if they still fit)
    enum class Density { Full, Compact, Tiny };
    static constexpr int DENSITY_FULL_MIN_H    = 132;
    static constexpr int DENSITY_COMPACT_MIN_H = 46;
    Density density_ = Density::Full;
    Density densityFor( int h ) const;
    void applyDensity( Density );

    // Tree presentation state (see setTreeInfo).
    int depth_ = 0;
    bool foldable_ = false;
    bool collapsed_ = false;

    // Track selection state for styling: in the selection at all, and the
    // PRIMARY of it (the lane the Track Detail dock follows).
    bool selected_ = false;
    bool primary_ = false;

    // Track-reorder drag: armed on press in the grip strip, active once the
    // pointer moves past a small threshold.
    bool dragArmed_;
    bool dragging_;
    QPoint dragPressPos_;

    SStdMixerView &smv_;
    STrack &tk_;
    // QBX-300: the connections whose SENDER OUTLIVES THE PROJECT (the app's
    // meter tick and meter reset, the live monitor's skipsChanged). Every
    // other sender this head listens to is the track, its mixer or its
    // project, and those connections go when that sender dies. These do not:
    // a head is retired with deleteLater() (rebuildControlColumn, a closed
    // view), a --test-case run never delivers DeferredDelete, and the project
    // is deleted synchronously -- so a retired head outlived its track and the
    // next skipsChanged read the freed STrack through tk_. They are cut when
    // the TRACK is destroyed, the one moment that ends what tk_ refers to.
    QList<QMetaObject::Connection> outlivingConnections_;
    void onTrackDestroyed_();
    QGridLayout *qLayout_;
    // Kept as QBoxLayouts (not QV/QHBoxLayout) so the density modes can flip
    // their direction instead of rebuilding the strip.
    QBoxLayout *qBtnCol_;    // M / S / R / T / G
    QBoxLayout *qFaderCol_;  // fader + dB readout
    QBoxLayout *qFaderRow_;  // fader column next to (or above) the meter
    QBoxLayout *qRightCol_;  // track name over the fader row
    QBoxLayout *qStripRow_;  // buttons next to (or above) the right column
    QSlider *qVolume_;
    QLabel *qVolLabel_;
    // The pan control (proposal 49 M4, D4). A compact HORIZONTAL SLIDER rather
    // than the dial D4's table calls a "knob": one widget type across all four
    // mounts is what D4 is actually for, and a QDial's minimumSizeHint is the
    // thing most able to break proposal 48's measured 60 px narrow-strip floor.
    // Full density only - it is the first thing to go, like the dB readout.
    QSlider *qPan_;
    QLabel *qPanLabel_;
    QLineEdit *qTrkLabel_;
    // QBX-143: the name and, after it, the monitor speaker, in ONE box, so
    // wherever the density rules put the name (placeLabel) the speaker rides
    // with it. qMon_ is null on a SYSTEM lane: set-monitor-mode is refused
    // there for every mode, so there is no mode to show and nothing to click.
    QWidget *qNameBox_ = nullptr;
    SMonitorSpeaker *qMon_ = nullptr;
    static constexpr int MON_W = 16;
    // QBX-396: does this lane refuse the live-input verbs (arm-track,
    // set-monitor-mode, ...)? splacements::refusesSystemLaneVerbs(), the very
    // test those verbs make, asked ONCE (a lane's system role is immutable)
    // and read for BOTH controls it removes: no speaker and no R. One member,
    // so the two cannot be decided by two different rules.
    bool liveInputRefused_ = false;
    // QBX-398: does this lane refuse set-track-solo? splacements::refusesSolo(),
    // the solo verb's own test -- NARROWER than liveInputRefused_: true on the
    // master and the conductor, false on a send, which keeps its S. Asked
    // once, read for S at every density and by the `solo` toggle seam.
    bool soloRefused_ = false;
    // Is the speaker room for this lane height? It needs its 16 px plus the
    // head's top and bottom margins; below that it hides with nothing clipped.
    bool monitorSpeakerFits() const;
    QPushButton *qMute_;
    QPushButton *qSolo_;
    QPushButton *qArm_;
    QPushButton *qTakes_;   // "T": show/hide this track's take lanes
    QPushButton *qGroup_;   // "G": edit-group lock (proposal 17 phase 4)
    QPushButton *qInstr_;   // "I": instrument slot editor (proposal 37 6.1)
    QPushButton *qAuto_;    // "A": automation mode  (proposal 37 6.1)

    // Paint the "A" button for the current mode and refresh its tooltip.
    void refreshAutomationButton();

    // THE RECORD-MODE MARK (QBX-170, plan 53 §5.2): "a track whose resolved
    // mode differs from the project's shows it in its head". A small dot in
    // the arm (R) button's corner, coloured for the RESOLVED mode, plus a line
    // in the arm button's tooltip -- the place a lane's monitor mode is shown.
    // It rides ON the R button, so it takes no room in the head at any height;
    // R hides on a Tiny lane and the mark goes with it. A child of qArm_ and
    // transparent to the mouse, so a click on the dot is a click on R.
    QLabel *qRecModeMark_ = nullptr;
    // The two modes, from the recorders' own resolver (srecmode). ONE function
    // for the mark, the tooltip line and describeHead()'s `recMode=`.
    struct RecordModeState { QString resolved; QString project; };
    RecordModeState recordModeState_() const;
    // Show/hide and colour the mark, and refresh the arm tooltip. Runs at
    // construction and on the project's arrangementChanged (every applied
    // action, undo and redo included), since a folder ancestor's mode can
    // change without this lane hearing of it.
    void refreshRecordModeMark_();
    // True while pumpReadValue()/an external change writes the slider, so the
    // resulting valueChanged never turns a DISPLAY into a new action.
    bool applyingReadValue_ = false;
    // The dB the read display last wrote, so a static position costs nothing.
    double lastReadDb_ = 1e30;
    // The same for the pan read display.
    double lastReadPan_ = 1e30;
    // THE CURRENT DRAG, per control (QBX-206) -- SMixerStrip carries the same
    // pair for the same reason. One press/release pair is one undo step; 0
    // means no drag, and SAction::setGesture() ignores it, so a wheel notch or
    // a Home/End keystroke keeps its own unique token.
    quint64 volumeGesture_ = 0;
    quint64 panGesture_ = 0;

    // Does this track carry an INSTRUMENT in slot 0? The one question the "I"
    // button's visibility turns on; asked of the model every time the density
    // is applied, because an insert-plugin can change the answer.
    bool hasInstrumentSlot() const;

    // Proposal 34 — level meter beside the fader, and the probe that feeds it.
    // The probe is bound ONCE to the track's root component (its twRewire): the
    // only per-track component that caches pages, and post-fader/post-FX, so the
    // reading is the track's actual contribution to the mix.
    SLevelMeter *qMeter_;
    twLevelProbe probe_;

    // Proposal 36 B8 — tell the meter how many lanes to draw and how many the
    // project has. Returns the drawn count, which is also what the probe is
    // asked for. Called from the ctor, from every tick and from describeMeter(),
    // because a headless caller never gets a tick and would otherwise describe a
    // one-lane meter on a six-channel project.
    int syncMeterLanes();
};

#endif
