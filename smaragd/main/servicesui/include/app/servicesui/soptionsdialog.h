#ifndef SOPTIONSDIALOG_H
#define SOPTIONSDIALOG_H

#include <QDialog>
#include <QHash>
#include <QList>
#include <QVariant>

class QTreeWidget;
class QStackedWidget;
class QComboBox;
class QDoubleSpinBox;
class QCheckBox;
class QLabel;
class QListWidget;
class QListWidgetItem;
class QPushButton;
class QSpinBox;
class QTimer;
class QLineEdit;

// Per-user preferences dialog: a category tree on the left, one option page per
// category on the right (QStackedWidget), with OK / Cancel / Apply. Reads from
// and writes to SSettings. Categories: Mouse navigation, Event Editor, Audio,
// MIDI, Log, Plugins, Media, Mixing, Recording, Vault -- in that order, which is the
// order of both the tree and the stack.
//
// The tree item and the stack page for a category MUST be added in the same
// order: the mapping is by top-level index, nothing else.
//
// The MIDI page (proposal 37 P7b) mirrors the Audio one deliberately: the same
// build/load/apply triple, the same "the device list comes from the backend"
// rule. It asks SApplication's MIDI-out pump for the port lists rather than
// minting a MidiOutput of its own - the capture backend registers the most
// recently constructed instance as the one the testkit reads, so a throwaway
// port here would unregister the live one when it died.
class SOptionsDialog : public QDialog
{
    Q_OBJECT
public:
    // initialPage indexes the tree/stack pair below (0 = Mouse navigation,
    // 1 = Event Editor, 2 = Audio, ...); out-of-range falls back to 0. Lets a
    // caller (e.g. the "audio device unavailable" dialog) open straight to
    // the Audio page instead of making the user find it.
    //
    // -1 (the default) is a SENTINEL, not "out of range": it means "the
    // caller named no page", so the ctor opens on `SOpt::OptionsLastPage`
    // instead (AC-b1) -- the page this same dialog was last CLOSED on, OK or
    // Cancel, in this session or a previous one. An explicit non-negative
    // page always wins over the remembered one, which is what lets
    // `openOptionsDialogAt(2)` still land on Audio for the "device
    // unavailable" path regardless of what the user last had open.
    explicit SOptionsDialog( QWidget *parent = nullptr, int initialPage = -1 );

    // One line per fact the MIDI page is showing, for headless coverage
    // (the house pattern: build the REAL widget off screen, assert on its
    // describe() string). Never parsed by production code.
    QString describeMidiPage() const;
    // Same house pattern, for the Media page (proposal 38 GATE 5b). Reports
    // the backend in use, whether Remember is offered (and why not, when it
    // is not), and one line per account with `password=set|unset|
    // undecryptable` -- NEVER the secret itself, its length or a prefix
    // (AC 15).
    QString describeMediaPage() const;
    // Same house pattern for the Mixing page (QBX-256): one line, the widget
    // state only. What the option DOES is gated on rendered audio
    // (qxa.solo_scope_project_wide), which is a stronger claim than any
    // describe string could make; this exists so the round trip through the
    // REAL dialog -- load, Apply, re-read -- is assertable too.
    QString describeMixingPage() const;
    // A TEST SEAM for the Mixing page (QBX-136), used only by the
    // `set-mixing-options` verb, in setRecordingControl()'s shape: `field` is
    // a describe field name (today only masterSide) and `value` its INI
    // spelling. Empty on success, otherwise why it was refused -- a value the
    // combo does not offer -- so a case cannot reach a state the mouse cannot.
    QString setMixingControl( const QString &field, const QString &value );
    // Same house pattern for the Plugins page's per-user preference (QBX-435):
    // `stateMarkDebounceMs=<n>`, what the spin box shows. Appended, never
    // inserted.
    QString describePluginsPage() const;
    // A TEST SEAM for the Plugins page (QBX-435), setMixingControl()'s shape,
    // used only by `set-plugin-options`: `field` is a describe field name
    // (today only stateMarkDebounceMs) and `value` its INI spelling. Empty on
    // success, otherwise why it was refused -- a value outside the spin box's
    // range -- so a case cannot reach a state the mouse cannot.
    QString setPluginsControl( const QString &field, const QString &value );
    // Same house pattern for the Recording page (QBX-192): the four per-user
    // plan-53 settings as the INI spells them, `recordModeShown=` (the label
    // the record-mode combo is showing, in plan 53's vocabulary), and the
    // page's own position: `page=` (the page currently showing), `treeIndex=`
    // and `stackIndex=` (where the Recording tree item and the Recording
    // stack page sit). The last two must be EQUAL -- the tree and the stack
    // map by index and nothing else -- and must stay 8, because the page was
    // APPENDED and every page above it keeps its number. Never parsed by
    // production code; fields are appended, never inserted.
    QString describeRecordingPage() const;
    // A TEST SEAM for the Recording page (QBX-192), used only by the
    // `set-recording-options` verb. Sets one control as the user would:
    // `field` is a describe field name (autoFadeMs, recordMode,
    // locatorAfterRecord, expandOnLanding) and `value` its INI spelling.
    // Returns an empty string on success, otherwise why it was refused -- a
    // combo value the combo does not offer, an out-of-range number -- so a
    // case cannot drive the page into a state the mouse cannot reach.
    QString setRecordingControl( const QString &field, const QString &value );
    // The Recording page's own share of apply(), public for the same verb.
    // apply() calls exactly this; the verb calls it ALONE, because the whole
    // apply() also writes the Audio page's device keys and resizes the log
    // ring, and a case has no business doing either to the developer's real
    // smaragd.ini (options_last_page.qxa records the same reason for using
    // Cancel). The wiring of this call into apply() is checked by hand.
    void applyRecordingPage();
    // The tree item label of the page currently showing (e.g. "Audio"), for
    // headless coverage of AC-b1's remembered-page round trip. Never parsed
    // by production code.
    QString currentPageName() const;
    // Same house pattern for the Vault page (QBX-356, plan 59 V0):
    // `state=` (SVault's), `shown=` (the status text), `idShown=`, whether
    // `choose=` and `forget=` are offered (1/0), and `treeIndex=` /
    // `stackIndex=` (both 9: the page was APPENDED). Never parsed by
    // production code; fields are appended, never inserted.
    QString describeVaultPage() const;
    // A TEST SEAM for the Vault page, used only by `vault-options-press`:
    // presses `choose` or `forget` as the mouse would. A greyed button is
    // REFUSED (returns why) rather than clicked, since QAbstractButton::click()
    // fires whatever the enabled state. Empty string on success.
    QString pressVaultButton( const QString &button );
    // Same house pattern for the Audio page's loopback measurement (QBX-457,
    // shell inv. 106): `output=` and `input=` (the ids the two combos name),
    // `inputChannels=` (the selected input's channel count as the page knows
    // it, 0 = unknown), `loopbackInputs=` (how many inputs the picker
    // offers), `loopbackInput=` (the one it shows, 1-based), then the last
    // measurement this dialog ran: `measured=none|found|refused|error`, and
    // for a run `measuredInput=` (1-based), `requestedMask=0x<hex>` (the mask
    // handed to requestChannels()), `roundTripFrames=` and `why=` (the
    // runner's or the open's reason, empty on a find). Never parsed by
    // production code; fields are appended, never inserted.
    QString describeAudioPage() const;
    // A TEST SEAM for the Audio page (QBX-457), setMixingControl()'s shape,
    // used only by `set-audio-options`: `field` is `outputDevice` or
    // `inputDevice` (a device id a combo offers) or `loopbackInput` (1-based,
    // one the picker offers). Empty on success, otherwise why it was refused,
    // so a case cannot pick a device or an input the mouse cannot.
    QString setAudioControl( const QString &field, const QString &value );
    // A TEST SEAM: "Measure with a loopback cable..." pressed, with its
    // confirmation answered OK (the case says the cable is in) and the offer
    // that follows a find answered No (the offset spin box is not touched).
    // The SAME refusals as the button (two devices, a running transport) are
    // returned as the reason and nothing runs; otherwise the measurement runs
    // on the selected devices and input, exactly as the button's does, and
    // its outcome lands in describeAudioPage(). Empty when it ran.
    QString pressMeasureLoopback();

private slots:
    void apply();             // write all pages to SSettings (no close)
    void accept() override;   // apply + close
    // Opens the DRIVER's own window (proposal 35 Phase 5). BLOCKS until the
    // user closes it — the driver's call is modal — and re-reads the numbers
    // afterwards, because on a driver like the US-16x08 the buffer size lives
    // in that window and nowhere else.
    void onOpenDriverPanel();
    // Runs a LOOPBACK CALIBRATION (proposal 21 L6a): emits a probe on the
    // output, finds it on the input, and OFFERS the residual. It never applies
    // anything by itself — see the .cpp for why that is not timidity.
    void onMeasureLoopback();
    // An ASIO input entry's channel count is unknown from listDevices() alone
    // (its driver is not loaded just to fill a combo box — see
    // AsioInput::listDevices()). Selecting one here is a deliberate
    // "configure this device" gesture, so THIS is where it is safe to open the
    // driver briefly and cache the real count in SSettings — never from the
    // arm button's context menu, which can appear mid-session during playback
    // or recording.
    void onAudioInputDeviceSelected( int index );
    // Media page (proposal 38 GATE 5b). Add/Save both go through
    // onMediaSaveAccount() -- "Add" only clears the form to a fresh accountId
    // first; the persistence call is the SAME one either way, which is what
    // keeps the dialog and the testkit verbs (`set-media-account`) on one
    // code path (AC 13's "refused at the dialog" is this call refusing).
    void onMediaAccountSelected( QListWidgetItem *current, QListWidgetItem *previous );
    void onMediaAddAccount();
    void onMediaSaveAccount();
    void onMediaRemoveAccount();
    void onMediaTestConnection();

private:
    // done() is the ONE place QDialog::accept() and the default reject()
    // both funnel through (QDialog::{accept,reject}() each call done() with
    // their own result code), so it is the single hook that fires whether
    // the dialog closed via OK, Cancel, the window's close box or Escape --
    // "closing is closing" (AC-b1). Remembers the current page BEFORE
    // handing off to QDialog::done(), which is what actually hides the
    // window.
    void done( int r ) override;

    QWidget *buildMousePage();
    QWidget *buildEventEditorPage();
    QWidget *buildAudioPage();
    QWidget *buildLogPage();
    QWidget *buildMidiPage();
    QWidget *buildPluginsPage();
    QWidget *buildMediaPage();
    QWidget *buildMixingPage();
    QWidget *buildRecordingPage();
    QWidget *buildVaultPage();
    void refreshVaultPage();
    void loadMousePage();
    void loadEventEditorPage();
    void loadAudioPage();
    void loadLogPage();
    void loadMidiPage();
    // Fills the two port lists and the status line from the live backend;
    // `wanted` are the input ids to show selected. Shared by loadMidiPage()
    // and refreshMidiPorts() (QBX-386).
    void fillMidiPorts( const QStringList &wanted );
    // A port came or went while the page is open (QBX-386, shell inv. 95):
    // rebuild the lists, keep what the user selected.
    void refreshMidiPorts();
    void loadPluginsPage();
    void loadMediaPage();
    void loadMixingPage();
    void loadRecordingPage();
    void applyMousePage();
    void applyEventEditorPage();
    void applyAudioPage();
    void applyLogPage();
    void applyMidiPage();
    void applyPluginsPage();
    void applyMixingPage();
    // The loopback picker follows the selected INPUT device (QBX-457): one
    // entry per input it has (input 1 alone when the count is unknown), the
    // input stored for that device shown -- or input 1 when none is stored or
    // the device no longer has it -- and remembered as SHOWN, so a device
    // switch is not an edit (servicesui inv. 15).
    void fillLoopbackInputs();
    // Why the loopback measurement may not run now (two devices, a running
    // transport), as the sentence the user is shown; empty when it may. One
    // check for the button and for pressMeasureLoopback().
    QString loopbackRefusal() const;

    // OK writes only what the user CHANGED (QBX-365, servicesui inv. 15).
    // Each load*Page() ends by remembering what its setting controls show
    // (rememberShown); edited() answers whether a control now shows
    // something else, and re-remembers it, so a second Apply writes nothing.
    // A control no load remembered counts as edited (the old write-
    // everything behaviour) and says so in the log: a forgotten control must
    // never lose a user's change in silence.
    QVariant controlValue( const QWidget *control ) const;
    void rememberShown( const QList<QWidget *> &controls );
    bool edited( QWidget *control );
    QHash<const QWidget *, QVariant> shown_;
    // Plugins page helpers.
    void addPluginDir();
    void removePluginDirs();
    void resetPluginDirsToDefaults();
    void rescanPluginsNow();
    void updatePluginScanStatus();
    // Media page helpers.
    void refreshMediaAccountList();     // rebuild mediaAccountList_ from the manager
    void loadMediaAccountIntoForm( const QString &accountId );
    void clearMediaForm();

    QTreeWidget    *tree_;
    QStackedWidget *stack_;

    // Mouse-navigation page.
    QComboBox *wheelPlain_;
    QComboBox *wheelShift_;
    QComboBox *wheelCtrl_;
    QComboBox *wheelCtrlShift_;
    // One percentage scaling all four wheel gestures (SOpt::WheelSensitivityPct).
    QSpinBox  *wheelSensitivity_;
    QCheckBox *zoomToCursor_;
    QCheckBox *invertZoom_;
    QCheckBox *followPlayhead_;

    // Event editor (piano roll) mouse-wheel page. Own SOpt namespace, same
    // shape as the arranger's page above (SOpt::EventWheelPlain and co.).
    QComboBox *eventWheelPlain_;
    QComboBox *eventWheelShift_;
    QComboBox *eventWheelCtrl_;
    QComboBox *eventWheelCtrlShift_;
    QSpinBox  *eventWheelSensitivity_;
    QCheckBox *eventZoomToCursor_;
    QCheckBox *eventInvertZoom_;

    // Audio page.
    QComboBox *audioDevice_;         // Output device
    QComboBox *audioInputDevice_;
    QSpinBox  *recordingOffsetMs_ = nullptr;  // per input DEVICE (proposal 21 L3b)
    // Transport polish (proposal 21 L5): per-USER, not per project.
    QSpinBox  *metronomeLevel_ = nullptr;     // accented click, 0..100 %
    QSpinBox  *countInBars_    = nullptr;
    QSpinBox  *preRollBars_    = nullptr;
    // Proposal 60 M10: SOpt::ConstrainDelayCompensation (the transport
    // toggle reads the same key).
    QCheckBox *constrainDelayComp_ = nullptr;    // Input device (for recording)
    QComboBox *bufferSizeCombo_;     // Buffer size (ALSA and ASIO)
    // The DRIVER's own settings window (proposal 35 Phase 5). Shown only
    // for a backend that has one — WASAPI does not, because a shared-mode
    // endpoint's settings live in the Windows sound control panel.
    QPushButton *driverPanelBtn_ = nullptr;
    QPushButton *measureLoopbackBtn_ = nullptr;
    // WHICH INPUT the loopback cable returns on (QBX-457): items "Input n",
    // data the channel index n-1. Stored per input device on OK when edited
    // (`audio/loopbackInputChannel/<device>`, a machine fact, shell inv. 81).
    QComboBox *loopbackInput_ = nullptr;
    // The last measurement's outcome, as describeAudioPage() reports it.
    QString lastLoopback_ = QStringLiteral( "measured=none" );
    QLabel *outputLatencyLabel_;     // Output latency display
    QLabel *inputLatencyLabel_;      // Input latency display

    // Log page (proposal 24). Console and level take effect immediately on
    // Apply; capacity resizes the ring, which necessarily discards its buffer.
    QCheckBox *logConsole_;
    QComboBox *logLevel_;
    QSpinBox  *logCapacity_;
    QCheckBox *logToFile_;
    // Mixing page (QBX-256): what solo is applied across.
    QComboBox *soloScope_ = nullptr;
    // Mixing page (QBX-260): whether a monitor mode needs the record arm.
    QComboBox *monitorArming_ = nullptr;
    // Mixing page (QBX-136): which side of the mixer pane the master sits on.
    QComboBox *masterSide_ = nullptr;
    // Recording page (QBX-192): plan 53's per-user seeds and preferences.
    // Behaviour, not hardware, which is why none of it is on the Audio page.
    QWidget        *recordingPage_      = nullptr;
    QDoubleSpinBox *autoFadeMs_         = nullptr;   // SOpt::AutoFadeMs
    QComboBox      *recordMode_         = nullptr;   // SOpt::MidiRecordMode
    QComboBox      *locatorAfterRecord_ = nullptr;   // SOpt::LocatorAfterRecord
    QComboBox      *expandOnLanding_    = nullptr;   // SOpt::TakesExpandOnLanding
    QComboBox      *extendReveals_      = nullptr;   // SOpt::TakesExtendReveals (QBX-472)
    QComboBox      *defaultMonitorMode_ = nullptr;   // SOpt::DefaultMonitorMode (QBX-141)
    // Vault page (QBX-356): live buttons, like the Media page's.
    QWidget     *vaultPage_      = nullptr;
    QLabel      *vaultStatus_    = nullptr;
    QLabel      *vaultId_        = nullptr;
    QPushButton *vaultChooseBtn_ = nullptr;
    QPushButton *vaultForgetBtn_ = nullptr;
    QLabel    *logPathLabel_;

    // MIDI page (proposal 37 P7b). `midiVirtualBtn_` is DISABLED where the
    // backend has no virtual-port concept (WinMM - tw/devices CONTRACT inv.
    // 18), the same "gate the offer on the capability, not on the platform"
    // shape the MP3 render option uses.
    QListWidget *midiOutputs_;
    QListWidget *midiInputs_;
    QSpinBox    *midiOffsetMs_;
    QCheckBox   *midiChaseNoteOns_;
    QPushButton *midiVirtualBtn_;
    QLabel      *midiStatusLabel_;

    // Plugins page (proposal 08 M2). "Rescan now" is a LIVE action, like the
    // log page's setConsole: it applies the directory list and kicks off a
    // background scan without waiting for OK. pluginStatusTimer_ polls the
    // engine scanner — the scan thread must not emit Qt signals.
    QListWidget *pluginDirs_;
    QPushButton *pluginRemoveBtn_;
    QPushButton *pluginRescanBtn_;
    QCheckBox   *pluginScanOnStartup_;
    QSpinBox    *pluginStateMarkDebounceMs_ = nullptr;   // QBX-435
    QLabel      *pluginStatusLabel_;
    QTimer      *pluginStatusTimer_;

    // Media page (proposal 38 GATE 5b). Save/Remove/Test connection commit
    // IMMEDIATELY through SApplication::mediaAccounts() -- a LIVE action like
    // the Plugins page's "Rescan now", because the state that matters (the
    // account list, the registered SWebDavMediaSource) lives on that
    // long-lived manager, not on this dialog. OK/Cancel/Apply therefore touch
    // nothing extra for this page.
    QListWidget *mediaAccountList_;
    QLineEdit   *mediaAccountId_;    // editable only while adding a NEW account
    QLineEdit   *mediaUrl_;
    QLineEdit   *mediaUser_;
    QLineEdit   *mediaPassword_;     // QLineEdit::Password echo mode
    QCheckBox   *mediaRemember_;
    QLabel      *mediaBackendLabel_;
    QPushButton *mediaAddBtn_;
    QPushButton *mediaSaveBtn_;
    QPushButton *mediaRemoveBtn_;
    QPushButton *mediaTestBtn_;
    QLabel      *mediaTestResultLabel_;
};

#endif // SOPTIONSDIALOG_H
