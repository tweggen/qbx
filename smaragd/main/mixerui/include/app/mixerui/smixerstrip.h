#ifndef SMIXERSTRIP_H
#define SMIXERSTRIP_H

#include <functional>

#include <QColor>
#include <QPointer>
#include <QString>
#include <QWidget>

#include "tw/metering/tw_level_probe.h"

class QCheckBox;
class QLabel;
class QPushButton;
class QHBoxLayout;
class QScrollArea;
class QSlider;
class QVBoxLayout;

class SAction;
class SLevelMeter;
class SPluginEffectStrip;
class SSendStrip;
class SStdMixer;
class STrack;

/**
 * ONE CHANNEL STRIP (proposal 48 M1 / D5).
 *
 * Top to bottom: the name header, the INSERTS (`SPluginEffectStrip`), the
 * SENDS (`SSendStrip`), then M/S/R beside the meter and the fader.
 *
 * **The M/S/R + meter + fader block sits OUTSIDE the strip's scroll area.**
 * `STrackDetailPanel`'s own rule and its own words: those are what a user
 * looks at while the transport runs, so they stay put however far the FX
 * content above them is scrolled.
 *
 * **NOTHING HERE IS A SECOND SPELLING OF AN ARRANGER RULE.** The fader curve
 * is `sfadercurve.h`, the broadcast targets are `strackbroadcast::targetsFor`,
 * audibility is `ssolo::isLaneAudible`, the meter is `SLevelMeter` and the
 * inserts and sends are the arranger's own widgets mounted here. See
 * `main/mixerui/CONTRACT.md` for why that is an invariant rather than a
 * preference.
 *
 * The strip is REBUILT by its owner on a structure change and updated IN
 * PLACE otherwise (CONTRACT inv. 7): a pane that rebuilt on every model
 * signal would delete the fader under the hand mid-drag.
 */
class SMixerStrip : public QWidget
{
    Q_OBJECT

public:
    /// The width of a NARROW strip and of a wide one. AC1.7 gates the layout
    /// at exactly these two.
    static constexpr int NARROW_WIDTH = 60;
    static constexpr int WIDE_WIDTH   = 96;

    /// `rootName` is the ARRANGEMENT this strip belongs to, empty for the
    /// master. It is stamped on every action the strip submits (D12): a pane
    /// showing one arrangement must not commit into whichever tab happens to
    /// be active, which is what `stimeline::submitActive` would do.
    SMixerStrip( SStdMixer *mixer, STrack *track, const QString &rootName,
                 QWidget *parent = nullptr );
    ~SMixerStrip() override;

    STrack *track() const { return track_.data(); }

    /// Narrow keeps M/S/R, the meter and the fader; it hides the name text
    /// beyond an elision, the inserts and the sends (D9). NOT a density
    /// ladder: a strip's width is the USER's choice, unlike a lane's height.
    void setNarrow( bool narrow );
    bool isNarrow() const { return narrow_; }

    /// Which sections this strip shows at all (the pane-wide toggles, M2).
    /// M1 wires the plumbing and always passes every section.
    void setSectionsVisible( bool inserts, bool sends, bool meter, bool fader );

    /// `name=|narrow=|mute=|solo=|arm=|db=|role=|faderDb=|inserts=|sends=
    /// |compact=|live=|color=|meter=` — where `db` is the MODEL's volume and
    /// `faderDb` the WIDGET's position (a Read-family lane moves one without
    /// the other), and `color` is AC4.3's resolved header colour. Since
    /// QBX-395 it ENDS with `|ink=M.rest:<face>/<letter>,M.on:…,S…,R…`, the
    /// track head's `ink=` spelling read off M/S/R's own style sheets.
    QString describe() const;

    /// The ARRANGEMENT of the pinned block, read from widget geometry
    /// (QBX-100): `msrColumn` = M, S and R share a left edge and stack top to
    /// bottom; `msrBesideFader` = the column ends left of the fader and starts
    /// within its vertical span; `panAbove` = the pan control ends above both.
    /// Each is 1/0, or -1 when a widget it needs is hidden. Only meaningful on
    /// a laid-out, shown strip (the layout seam settles the pane first).
    QString describeArrangement() const;

    /// Re-apply the state that depends on things OUTSIDE this strip's own
    /// track — today the project's channel count, which decides whether the
    /// pan control is offered at all (proposal 49 D1). Public because the PANE
    /// drives it: a channel change is not a structure change, so the guarded
    /// rebuild correctly does nothing and this is what reaches the strips.
    void refreshEnabledState();

    /// Drive a control the way a HAND would: `mute` / `solo` / `arm` click the
    /// real button so Qt delivers the signal, which is what makes a missing
    /// `connect()` FAIL (proposal 47 M5's lesson, and the reason the sends
    /// strip's own verb exists). `narrow` toggles the strip width.
    bool driveControl( const QString &control, bool on );

    /// Drive a VALUE control (proposal 48 M3a). `control` is `fader` (dB);
    /// `gesture` is `set` (move the real slider, so `applyVolumeDb_`'s offer to
    /// SAutomationRecorder is on the path) or `double-click` (the reset route,
    /// which must go through the recorder too while a pass is open).
    bool driveValue( const QString &control, const QString &gesture,
                     double value );

    /// THE THREE TRACK-STRUCTURE COMMANDS the strip's context menu offers
    /// (proposal 48 AC4.2): `remove-track`, `group-track`, `ungroup-track`.
    /// The MENU ITEM calls exactly this, so a test that drives the command
    /// drives the item's own code path -- which is as close as this repo gets
    /// to gating a context menu, and it is what proposal 41 M2 and 45 already
    /// settled for. Returns false for an unknown command or an empty target
    /// list; the menu greys those out rather than offering them.
    bool runMenuCommand( const QString &command );

    /// The strip header's colour, resolved through `sclipcolors` from the
    /// PROJECT root -- the same call `sClipBodyOf()` makes for the arranger's
    /// own pixel gates, so the two mounts cannot disagree (AC4.3).
    QColor headerColor() const;

    /// Drop every reference into the project: the track, the probe's tap and
    /// the two mounted widgets. Called from the pane's `detachProject()`
    /// (CONTRACT inv. 4 / D13) BEFORE the project is deleted.
    void detachProject();

    /// ONE METER TICK, called by the PANE rather than connected to the app's
    /// broadcast: the dock gate has to be answered before the per-strip walk
    /// (CONTRACT inv. 5). Returns true when it did probe work, which is what
    /// the pane's counter counts.
    bool onMeterTick( offset_t pos, qint64 nowMs, bool live );

protected:
    /// ONE WHEEL NOTCH IS ONE dB over the fader (AC4.4). Filtered rather than
    /// left to QAbstractSlider, whose own wheel step is in SLIDER units.
    bool eventFilter( QObject *watched, QEvent *ev ) override;
    void contextMenuEvent( QContextMenuEvent *ev ) override;


private slots:
    void onFaderMoved( int value );
    void onFaderPressed();
    void onFaderReleased();
    void onMuteToggled( bool on );
    void onSoloToggled( bool on );
    void onArmToggled( bool on );
    void onTrackVolumeChanged( double db );
    void onTrackPanChanged( double pan );
    void onTrackMutedChanged( bool on );
    void onTrackSoloChanged( bool on );
    void onTrackArmedChanged( bool on );

private:
    void submit_( SAction *a ) const;
    void buildUi_();
    void applyVolumeDb_( double db );
    /// The pan twin (proposal 49 M4): offers the value to the automation
    /// recorder first, then submits through submit_() so the strip stamps its
    /// OWN arrangement (D12).
    void applyPan_( double pan );
    /// Disabled with a tooltip at width != 2 and on the conductor lane.
    void syncPanEnabled_();
    // QBX-114: the fader's counterpart -- disabled on the conductor, which
    // carries no audio.
    void syncVolumeEnabled_();
    void setFaderSilently_( double db );
    void setPanSilently_( double pan );
    /// The pass-and-macro shape every M/S/R button shares. `apply` builds the
    /// one action for one track; the macro wrapper is D3's deliberate
    /// three-line duplication (the SUBMIT does not extract, only the TARGETS).
    void broadcast_( const char *macroLabel,
                     const std::function<bool( STrack * )> &needsChange,
                     const std::function<void( STrack * )> &submitOne );
    void pumpReadValue_( offset_t pos );
    /// The pan twin (proposal 49 M4).
    void pumpReadPan_( offset_t pos );
    int  syncMeterLanes_();
    void applyHeaderColor_();
    /// describe()'s `ink=` value (QBX-395): SStateButton::describe of M, S, R.
    QString mixerInk_() const;
    // QBX-396: R when the strip SHOWS it, else null -- a system strip has
    // none (arm-track refuses the lane). describe()'s `armShown=` and the
    // `arm` gesture both read this, so neither can press or report a hidden R.
    QPushButton *armShownBtn_() const;
    // QBX-398: S when the strip SHOWS it, else null -- the master and the
    // conductor have none (set-track-solo refuses them; a send keeps its S).
    // describe()'s `soloShown=` and the `solo` gesture both read this.
    QPushButton *soloShownBtn_() const;

    QPointer<SStdMixer> mixer_;
    QString             rootName_;
    QPointer<STrack>    track_;

    QScrollArea *scroll_      = nullptr;   ///< the SCROLLED half
    QWidget     *scrollBody_  = nullptr;
    QLabel      *nameLabel_   = nullptr;
    QPushButton *narrowBtn_   = nullptr;
    SPluginEffectStrip *inserts_ = nullptr;
    SSendStrip         *sends_   = nullptr;

    QWidget     *fixedBlock_  = nullptr;   ///< the PINNED half (D5)
    /// M/S/R as a COLUMN beside the fader since QBX-100 (was a row above it).
    QVBoxLayout *msrLayout_   = nullptr;
    QHBoxLayout *faderLayout_ = nullptr;
    QPushButton *muteBtn_     = nullptr;
    QPushButton *soloBtn_     = nullptr;
    QPushButton *armBtn_      = nullptr;
    QSlider     *fader_       = nullptr;
    /// The pan control (proposal 49 M4), above the fader. A short HORIZONTAL
    /// slider, not a dial: this strip is 60 px wide in narrow mode and a dial's
    /// minimumSizeHint is what would break that measured floor.
    QSlider     *pan_         = nullptr;
    QHBoxLayout *panRow_      = nullptr;
    /// True while the strip writes the pan control from the model.
    bool         updatingPan_ = false;
    QLabel      *dbLabel_     = nullptr;
    SLevelMeter *meter_       = nullptr;

    twLevelProbe probe_;
    QColor       headerColor_;

    bool narrow_          = false;
    bool showInserts_     = true;
    bool showSends_       = true;
    bool showMeter_       = true;
    bool showFader_       = true;
    bool updating_        = false;   ///< model->view write in progress
    double lastReadDb_    = 1e30;    ///< the Read-family pump's last value
    double lastReadPan_   = 1e30;    ///< the same, for the pan pump
    /// THE CURRENT DRAG, per control (QBX-206). A slider streams valueChanged
    /// while it is held, so every action between sliderPressed and
    /// sliderReleased carries ONE token and the burst is one undo step; 0
    /// means no drag is in progress, and SAction::setGesture() ignores it, so
    /// a wheel notch, a double-click reset or a model write keeps the unique
    /// token the action was born with and is its own step.
    quint64 volumeGesture_ = 0;
    quint64 panGesture_    = 0;
};

#endif // SMIXERSTRIP_H
