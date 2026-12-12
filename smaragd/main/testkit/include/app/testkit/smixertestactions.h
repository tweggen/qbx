#ifndef SMIXERTESTACTIONS_H
#define SMIXERTESTACTIONS_H

#include <QString>
#include <QStringList>

#include "app/actions/saction.h"
#include "tw/core/twtypes.h"

/**
 * The MIXER PANE verbs (proposal 48 M1).
 *
 * The measurement lives in `SMainWindow` (`describeMixerPane` /
 * `describeMixerStrip` / `describeMixerLayout` / `mixerStripToggle`), not
 * here: `app/testkit` may not include `app/mixerui` any more than it may
 * include `app/timeline`. Same split as `assert-track-detail-layout` and
 * `assert-send-strip`.
 */

/// `assert-mixer-pane` — the strip LIST, or one strip's own state.
///
/// With no `track`, checks the pane: `strips`, `master`, `contains`, `absent`
/// against `strips=N|master=0|1|names=a,b,c`. With `track`, checks that one
/// strip's `describe()` instead. **`strips` may never be compared with the
/// arranger's visible ROW count** — the pane ignores fold, so the two
/// legitimately differ (proposal 48 D2, and `mixerui/CONTRACT.md` inv. 2).
class SAssertMixerPaneAction : public SAction
{
public:
    SAssertMixerPaneAction() {}
    SApplyResult apply( SProject *project ) override;
    QString name() const override
    { return QStringLiteral( "assert-mixer-pane" ); }
    QStringList knownAttributes() const override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString track_;       ///< empty = the pane; else the strip for this track
    QString arrangement_; ///< empty = the master (D12)
    int     strips_ = -1; ///< -1 = not checked
    int     master_ = -1; ///< -1 = not checked; 1 = a master strip is present
    QString contains_;
    QString absent_;
    /// T6's LANE PAIR, the mixer's copy of `assert-meter`'s `minLaneRmsDelta`.
    /// The strip's `describe()` carries the meter's per-lane dB; this asserts
    /// the two differ by at least this much. **Only a real per-channel meter
    /// passes it AND its rejection twin** — `test_sawtooth.wav`'s two channels
    /// are byte-identical, so a meter fed channel 0 twice passes every bound on
    /// lane 0 and is caught only by requiring the delta to be ABSENT there.
    double  minLaneDbDelta_ = -1.0;   ///< < 0 = not checked
    /// The meter's LANE 0 dB, bounded. A RELATION with margin rather than an
    /// exact string: the widget's ballistics round to one decimal and decay
    /// between ticks, so `contains="db=-2.0,-2.0"` is a brittle way of saying
    /// "louder than a single source" and breaks on a fixture change that means
    /// nothing. 1e30 = not checked.
    double  minMeterDb_ = 1e30;
    double  maxMeterDb_ = 1e30;
};

/// `assert-mixer-layout` — AC1.7's geometry gate, on BOTH axes.
///
/// Builds the pane off screen at `paneWidth` x `paneHeight` with strips at
/// `stripWidth`, settles it, and asserts `crushed` and `overlap`. A geometry
/// relation, never a screenshot: `screenshot` grabs the SCREEN's root window,
/// which is blank under `QT_QPA_PLATFORM=offscreen`.
///
/// `minFaderPct` is QBX-115's gate and a FLOOR, not an equality: the fader's
/// height as a percentage of its strip's, over the SHORTEST fader on the pane.
/// A floor because the exact percentage is the platform's font and style
/// metrics, while the defect was a pure stretch-factor bug that moved the
/// number by tens (at a 500 px dock, 16% before and 63% after).
class SAssertMixerLayoutAction : public SAction
{
public:
    SAssertMixerLayoutAction() {}
    SApplyResult apply( SProject *project ) override;
    QString name() const override
    { return QStringLiteral( "assert-mixer-layout" ); }
    QStringList knownAttributes() const override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    int paneWidth_   = 640;
    int paneHeight_  = 260;
    int stripWidth_  = 96;
    int maxCrushed_  = 0;
    int maxOverlap_  = 0;
    int scrollNeeded_ = -1;   ///< -1 = not checked
    int minFaderPct_  = -1;   ///< -1 = not checked
    QString contains_;
};

/// `mixer-strip-toggle` — drive one strip's `mute` / `solo` / `arm` / `narrow`.
///
/// It CLICKS the real button and lets Qt deliver the signal, so a missing
/// `connect()` FAILS. A gesture verb: it adds no undo step of its own, because
/// the control's own handler submits the real action.
class SMixerStripToggleAction : public SAction
{
public:
    SMixerStripToggleAction() {}
    SApplyResult apply( SProject *project ) override;
    QString name() const override
    { return QStringLiteral( "mixer-strip-toggle" ); }
    QStringList knownAttributes() const override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString track_;
    QString arrangement_;
    QString control_ = QStringLiteral( "mute" );
    bool    on_      = true;
};

/// `mixer-meter-tick` — ONE meter tick, driven the way `SApplication::meterTick`
/// drives one (proposal 48 M3).
///
/// **NO TRANSPORT.** `assert-meter` set the precedent: it requests the page
/// covering the position and runs the production `twLevelProbe` directly, so
/// the measurement is deterministic instead of racing a real playback run.
/// This verb does the same and then enters at exactly the point the broadcast
/// enters — `SMixerPane::onMeterTick` — so the dock gate, the audibility rule,
/// the live-owned branch, the lane sync and the probe binding are all the
/// production ones. A verb that pushed a level into the widget instead would
/// gate none of them.
class SMixerMeterTickAction : public SAction
{
public:
    SMixerMeterTickAction() {}
    SApplyResult apply( SProject *project ) override;
    QString name() const override
    { return QStringLiteral( "mixer-meter-tick" ); }
    QStringList knownAttributes() const override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString  arrangement_;
    offset_t position_    = 0;
    bool     live_        = true;
    bool     requestPages_ = true;
    /// "true" / "false" set the pane's hidden state before ticking; empty
    /// leaves it alone. AC3.5's mechanism: with the dock hidden the pane must
    /// not walk its strips at all, which `tickWork=` in the pane's describe
    /// reports and this attribute is how a case gets there.
    QString  hidden_;
    qint64   nowMs_       = -1;   ///< -1 = a monotonically advancing default
    /// How much fake time this tick represents, in ms (default 100). The
    /// ballistics are driven by wall-clock dt, so this is how a case says
    /// "long enough to decay to the floor" without counting out twenty ticks.
    qint64   advanceMs_   = 0;
};

/// `mixer-strip-set` — drive one strip's VALUE control (proposal 48 M3a).
///
/// The twin of `mixer-strip-toggle` for things that carry a number. It moves
/// the REAL fader and lets Qt deliver the signal, so `applyVolumeDb_`'s offer
/// to `SAutomationRecorder` is on the path — which is the whole of AC3a.1.
/// `gesture="double-click"` takes the reset route instead (AC3a.3).
class SMixerStripSetAction : public SAction
{
public:
    SMixerStripSetAction() {}
    SApplyResult apply( SProject *project ) override;
    QString name() const override
    { return QStringLiteral( "mixer-strip-set" ); }
    QStringList knownAttributes() const override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString track_;
    QString arrangement_;
    QString control_ = QStringLiteral( "fader" );
    QString gesture_ = QStringLiteral( "set" );
    double  value_   = 0.0;
};


/// `mixer-strip-menu` — run ONE of the strip context menu's track commands
/// (proposal 48 AC4.2): `remove-track`, `group-track`, `ungroup-track`.
///
/// **This is not a menu verb and this repo has none.** It calls
/// `SMixerStrip::runMenuCommand()`, which is exactly what the menu item's own
/// lambda calls — the same discipline proposal 41 M2 settled on for the
/// arranger's pack/unpack items. The popup, the labels and the enabled states
/// stay hand-verified. The command's BODY is `strackgestures`, shared with the
/// arranger's own menu, and the strip's submitter stamps its arrangement (D12).
class SMixerStripMenuAction : public SAction
{
public:
    SMixerStripMenuAction() {}
    SApplyResult apply( SProject *project ) override;
    QString name() const override
    { return QStringLiteral( "mixer-strip-menu" ); }
    QStringList knownAttributes() const override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString track_;
    QString arrangement_;
    QString command_;
    /// `false` asserts the command is REFUSED — a system lane offers none of
    /// them, and a refusal that happens by accident is not gated by hoping.
    bool    expect_ = true;
};

// assert-mixing-options - the Options -> Mixing page, built off screen.
//
// The house pattern of assert-midi-options and assert-media-options:
// construct the REAL SOptionsDialog (never shown - a qxa run on Windows uses
// the real platform plugin, so a shown dialog would appear on the developer's
// screen), and match against SOptionsDialog::describeMixingPage(). Its
// constructor runs loadMixingPage(), which is the code under test: that the
// page SHOWS what the INI holds, and so that a user who opens Options after
// a .qxa (or another app session) wrote the key does not see a stale default
// and write it back.
//
//   contains        a substring of the describe() dump
//   soloScope       the exact value, "global" | "arrangement"
//   monitorArming   the exact value, "armed-only" | "any" (QBX-260)
//   masterSide      the exact value, "right" | "left" (QBX-136)
//
// Each named attribute matches its own FIELD of the dump rather than the whole
// string. It was an equality against the whole dump while there was one field,
// which is a check that breaks the moment a second is appended -- and
// appending is the rule here (SOptionsDialog::describeMixingPage).
class SAssertMixingOptionsAction : public SAction
{
public:
    SAssertMixingOptionsAction() = default;

    QString name() const override
    { return QStringLiteral( "assert-mixing-options" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString contains_;
    QString soloScope_;
    QString monitorArming_;
    QString masterSide_;
};

// set-mixing-options -- set Mixing-page controls as the user would, then
// press the dialog's OK (QBX-136).
//
// Builds the REAL SOptionsDialog off screen (so the page LOADS first), sets
// each named control through SOptionsDialog::setMixingControl() -- a value the
// control does not offer is REFUSED and nothing is pressed -- and presses OK,
// which runs every page's apply. OK writes only the controls that CHANGED
// (servicesui inv. 15), so this writes the named keys and nothing else.
//
//   masterSide      "right" | "left"
//
// Not undoable: a per-user preference, like set-option.
class SSetMixingOptionsAction : public SAction
{
public:
    SSetMixingOptionsAction() = default;

    QString name() const override
    { return QStringLiteral( "set-mixing-options" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString masterSide_;
};

#endif // SMIXERTESTACTIONS_H
