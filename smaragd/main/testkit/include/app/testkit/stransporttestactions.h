#ifndef STRANSPORTTESTACTIONS_H
#define STRANSPORTTESTACTIONS_H

#include "app/actions/saction.h"

#include <QList>

// Testkit transport verbs for headless playback tests:
//
//   <set-locator position="192000"/>
//       Moves the global locator (playback start position), in frames.
//
//   set-track-mute has MOVED to app/objects/track/ssettrackmuteaction.h — it is
//   a real, undoable edit now (the mute button submits it), no longer a
//   test-only verb. Its XML, index form included, is unchanged.
//
//   <assert-locator position="96000"/>
//       A STATIC read of the current global locator, in frames. Unlike
//       wait-playhead this needs no playback: wait-playhead POLLS for
//       movement and requires the transport running, while Home/End (item j)
//       and Space/Shift+Space's resume-position (item o) move or read the
//       locator with the transport STOPPED.
//
//   <wait-playhead minAdvance="240000" timeoutMs="15000"/>
//       Records the playhead, then pumps the event loop until it has
//       advanced by at least minAdvance frames. Rejects on timeout, so a
//       stalled playback fails the test.
//
//   <wait-playhead position="490000" timeoutMs="5000"/>
//       ABSOLUTE form: waits until the locator REACHES position. A case that
//       wants playback to arrive somewhere specific (so a decode at that
//       position means something) cannot express it as a relative advance
//       without knowing where playback started. Both attributes may be given,
//       in which case both conditions must hold. `position` was already being
//       written in a committed case and read by NOBODY — see
//       split_plain_screenshot.
//
//   <undo count="1"/>
//   <redo count="1"/>
//       Drives the real undo stack (SActionHistory), so a case can assert what
//       an action's INVERSE actually restores. Nothing covered that before, and
//       an inverse that silently rebuilt the wrong thing — or refused to apply
//       at all — looked identical to a working undo from outside.
//
//   <press-play shift="0"/>
//       Drives SMainWindow::startPlaying() (shift="0", the Space shortcut) or
//       startPlayingFromCurrent() (shift="1", Shift+Space) DIRECTLY — i.e. the
//       exact resume-position logic those two shortcuts run (item o), toggling
//       to a stop when already playing exactly as the real key does.
//       `toggle-playback` deliberately does NOT exercise this: it drives
//       SAppContext::setPlaybackRunning() straight, the older mechanism with no
//       resume-position distinction, so it cannot stand in for either shortcut
//       here. REJECTS when there is no main window (a headless run always has
//       one — see sactionrunner.cpp).
//
//   <press-stop/>
//       Drives SMainWindow::stopPlaying() DIRECTLY — the real Stop
//       button/shortcut. While playing it just stops; while ALREADY stopped it
//       resets the locator to 0, a mechanism that is DELIBERATELY separate
//       from item o's "last navigated" tracking (it does not call
//       noteUserNavigatedLocator). `toggle-playback play="0"` cannot stand in
//       for the second case: it stops the engine but has no
//       already-stopped branch at all. REJECTS when there is no main window.
//
// All are transient/test-support actions: not undoable themselves.

class SSetLocatorAction : public SAction {
public:
    SSetLocatorAction() = default;
    explicit SSetLocatorAction(qulonglong position) : position_(position) {}

    QString name() const override { return QStringLiteral("set-locator"); }
    QStringList knownAttributes() const override {
        return {QStringLiteral("position"), QStringLiteral("back")};
    }
    SApplyResult apply(SProject *project) override;
    void writeXml(QDomElement &elem) const override;
    bool readXml(const QDomElement &elem, int version) override;

private:
    qulonglong position_ = 0;
    // QBX-538: >= 0 = seek to the engine clock's next frame less this many
    // frames (while playing), instead of `position`.
    qlonglong  back_     = -1;
};

class SAssertLocatorAction : public SAction {
public:
    SAssertLocatorAction() = default;
    explicit SAssertLocatorAction(qulonglong position) : position_(position) {}

    QString name() const override { return QStringLiteral("assert-locator"); }
    QStringList knownAttributes() const override { return {QStringLiteral("position")}; }
    SApplyResult apply(SProject *project) override;
    void writeXml(QDomElement &elem) const override;
    bool readXml(const QDomElement &elem, int version) override;

private:
    qulonglong position_ = 0;
};

/**
 * assert-playback-readahead - THE RUNNING ENGINE'S ROOT READ-AHEAD (proposal
 * 60 M8, QBX-413). Reads twSpeaker::describeReadAhead():
 * `readAhead=<in force>|pending=<target>|flips=<n>|fade=<N>|timeline=<pos>|`,
 * or `engine=none` while stopped. `contains` / `absent` are substrings
 * (empty = not checked; at least one). `flips` counts the running flips the
 * RT made (a latency change while playing; never a start, locate or re-root,
 * which adopt the target with their seek); `fade` is the last flip's
 * crossfade length in engine frames.
 */
class SAssertPlaybackReadAheadAction : public SAction {
public:
    QString name() const override { return QStringLiteral("assert-playback-readahead"); }
    QStringList knownAttributes() const override
    { return {QStringLiteral("contains"), QStringLiteral("absent")}; }
    SApplyResult apply(SProject *project) override;
    void writeXml(QDomElement &elem) const override;
    bool readXml(const QDomElement &elem, int version) override;

private:
    QString contains_;
    QString absent_;
};

/**
 * assert-priming - HOW LONG THE FROZEN LANE WAS SILENT after the transport
 * started.
 *
 * `twSpeaker` holds the frozen lane in BUFFERING until the readahead has
 * covered `AudioEngine::primingFrames()` beyond the playhead, and it polls
 * every 10 ms while it waits. The count reported here is those polls, so 0
 * means the very first check answered PLAYING - the pages were already frozen
 * and the readahead only had to walk them.
 *
 * That is the whole claim of the count-in warm-up, and it is the RIGHT shape
 * of assertion for it: a wall-clock bound would be a bound on how fast this
 * box freezes a graph, which is not what the fix changes. What the fix changes
 * is WHEN the freezing happens.
 */
/**
 * set-speaker-attach-hold - QBX-275 test seam: hold every frozen-lane start
 * for `holdMs` between starting the new engine's readahead and publishing it
 * (twSpeaker::setAttachHoldMsForTest). 0 turns it off.
 */
class SSetSpeakerAttachHoldAction : public SAction {
public:
    SSetSpeakerAttachHoldAction() = default;

    QString name() const override { return QStringLiteral("set-speaker-attach-hold"); }
    QStringList knownAttributes() const override {
        return {QStringLiteral("holdMs")};
    }
    SApplyResult apply(SProject *project) override;
    void writeXml(QDomElement &elem) const override;
    bool readXml(const QDomElement &elem, int version) override;

private:
    int holdMs_ = 0;
};

/**
 * set-speaker-device-start-hold - QBX-397 test seam: hold the buffering task
 * for `holdMs` right after it started the device, with the device already
 * calling back (twSpeaker::setDeviceStartHoldMsForTest). 0 turns it off.
 */
class SSetSpeakerDeviceStartHoldAction : public SAction {
public:
    SSetSpeakerDeviceStartHoldAction() = default;

    QString name() const override { return QStringLiteral("set-speaker-device-start-hold"); }
    QStringList knownAttributes() const override {
        return {QStringLiteral("holdMs")};
    }
    SApplyResult apply(SProject *project) override;
    void writeXml(QDomElement &elem) const override;
    bool readXml(const QDomElement &elem, int version) override;

private:
    int holdMs_ = 0;
};

class SAssertPrimingAction : public SAction {
public:
    SAssertPrimingAction() = default;

    QString name() const override { return QStringLiteral("assert-priming"); }
    QStringList knownAttributes() const override {
        return {QStringLiteral("maxPolls")};
    }
    SApplyResult apply(SProject *project) override;
    void writeXml(QDomElement &elem) const override;
    bool readXml(const QDomElement &elem, int version) override;

private:
    int maxPolls_ = 0;
};

class SWaitPlayheadAction : public SAction {
public:
    SWaitPlayheadAction() = default;
    SWaitPlayheadAction(qulonglong minAdvance, int timeoutMs)
        : minAdvance_(minAdvance), timeoutMs_(timeoutMs) {}

    QString name() const override { return QStringLiteral("wait-playhead"); }
    QStringList knownAttributes() const override {
        return {QStringLiteral("minAdvance"), QStringLiteral("position"),
                QStringLiteral("timeoutMs")};
    }
    SApplyResult apply(SProject *project) override;
    void writeXml(QDomElement &elem) const override;
    bool readXml(const QDomElement &elem, int version) override;

private:
    qulonglong minAdvance_ = 0;
    qulonglong position_ = 0;   // 0 = no absolute target
    int timeoutMs_ = 10000;
};

class SPressPlayAction : public SAction {
public:
    SPressPlayAction() = default;
    explicit SPressPlayAction(bool shift) : shift_(shift) {}

    QString name() const override { return QStringLiteral("press-play"); }
    QStringList knownAttributes() const override { return {QStringLiteral("shift")}; }
    SApplyResult apply(SProject *project) override;
    void writeXml(QDomElement &elem) const override;
    bool readXml(const QDomElement &elem, int version) override;

private:
    bool shift_ = false;
};

class SPressStopAction : public SAction {
public:
    QString name() const override { return QStringLiteral("press-stop"); }
    SApplyResult apply(SProject *project) override;
    void writeXml(QDomElement &elem) const override;
    bool readXml(const QDomElement &elem, int version) override;
};

class SUndoAction : public SAction {
public:
    SUndoAction() = default;
    explicit SUndoAction(int count) : count_(count) {}

    QString name() const override { return QStringLiteral("undo"); }
    SApplyResult apply(SProject *project) override;
    void writeXml(QDomElement &elem) const override;
    bool readXml(const QDomElement &elem, int version) override;

private:
    int count_ = 1;
};

class SRedoAction : public SAction {
public:
    SRedoAction() = default;
    explicit SRedoAction(int count) : count_(count) {}

    QString name() const override { return QStringLiteral("redo"); }
    SApplyResult apply(SProject *project) override;
    void writeXml(QDomElement &elem) const override;
    bool readXml(const QDomElement &elem, int version) override;

private:
    int count_ = 1;
};

// `assert-transport-readout` (QBX-215): matches the transport toolbar's
// position / time-selection readout, `pos=<shown>|sel=<shown>|mode=<bars|time>`,
// read off the labels themselves after every input is re-read. `contains` is a
// contiguous substring, `absent` must not occur.
class SAssertTransportReadoutAction : public SAction {
public:
    QString name() const override { return QStringLiteral("assert-transport-readout"); }
    QStringList knownAttributes() const override;
    SApplyResult apply(SProject *project) override;
    void writeXml(QDomElement &elem) const override;
    bool readXml(const QDomElement &elem, int version) override;

private:
    QString contains_;
    QString absent_;
};

// `assert-transport-row` (QBX-364): matches SMainWindow::describeTransportRow(),
// one `<objectName>=<0|1>` per widget of the transport toolbar (1: its width
// cannot follow what it shows), then `|latency=<shown>`. `contains` is a
// contiguous substring, `absent` must not occur; at least one is required.
class SAssertTransportRowAction : public SAction {
public:
    QString name() const override { return QStringLiteral("assert-transport-row"); }
    QStringList knownAttributes() const override;
    SApplyResult apply(SProject *project) override;
    void writeXml(QDomElement &elem) const override;
    bool readXml(const QDomElement &elem, int version) override;

private:
    QString contains_;
    QString absent_;
};

// `show-latency-reading` (QBX-364): hands SMainWindow::showLatencyReading()
// a round trip of `ms` milliseconds (one decimal shown), the call the
// meterTick refresh makes, so a case can put the widest plausible reading on
// the REAL label. Display only: it changes no latency anywhere, and the next
// real change of the latency report overwrites it. Not undoable.
class SShowLatencyReadingAction : public SAction {
public:
    QString name() const override { return QStringLiteral("show-latency-reading"); }
    QStringList knownAttributes() const override { return { QStringLiteral("ms") }; }
    SApplyResult apply(SProject *project) override;
    void writeXml(QDomElement &elem) const override;
    bool readXml(const QDomElement &elem, int version) override;

private:
    QString ms_;
};

// `assert-latency-report` (QBX-417): matches SApplication::latencyReport(),
// the transport bar's latency readout and its tooltip ("in N fr (x ms) | out
// N fr (x ms) | round trip N fr (x ms)"), read off the devices open NOW.
// `contains` is a contiguous substring, `absent` must not occur; at least one
// is required. Read-only, not undoable.
class SAssertLatencyReportAction : public SAction {
public:
    QString name() const override { return QStringLiteral("assert-latency-report"); }
    QStringList knownAttributes() const override;
    SApplyResult apply(SProject *project) override;
    void writeXml(QDomElement &elem) const override;
    bool readXml(const QDomElement &elem, int version) override;

private:
    QString contains_;
    QString absent_;
};

// `assert-heard-position` (proposal 60 M11, shell inv. 6): matches
// SApplication::describeHeardPosition() -- "out=<o>|backingDelay=<D>|heard=
// <o+D>|meterLag=<L>|drawnLag=<L>|playing=<0|1>|", the lags being what the
// metering pump and the playhead poll EMITTED, each against the raw locator
// it was computed from -- followed by "viewLag=<L>|readoutLag=<L>|": the
// master arranger's drawn cursor (SMVActualView::localPlayhead(), through
// SMainWindow::viewPlayheadFor) against a raw locator read on both sides of
// it, and the transport readout's last shown frame against the raw locator
// the playhead poll last converted. While the transport runs (and past the
// first heard frame) every lag is out + D: meters and playhead agree, and
// both follow what is heard. `contains` / `absent` as assert-latency-report;
// at least one is required. Read-only, not undoable.
class SAssertHeardPositionAction : public SAction {
public:
    QString name() const override { return QStringLiteral("assert-heard-position"); }
    QStringList knownAttributes() const override;
    SApplyResult apply(SProject *project) override;
    void writeXml(QDomElement &elem) const override;
    bool readXml(const QDomElement &elem, int version) override;

private:
    QString contains_;
    QString absent_;
};

// `assert-playhead-edit` (QBX-427, shell inv. 6): matches
// SApplication::describePlayheadEdit() -- "editFrom=<raw locator the last
// playheadEditPos() converted>|editPos=<what it answered>|editLag=<the two's
// difference>|playing=<0|1>|" then the automation recorder's
// "tick=<f>|tickLag=<L>|passEnd=<f>|passEndLag=<L>|" -- and, when asked,
// what the model now HOLDS against that same raw locator: with `owner` +
// `target` (+ `slotIndex`, `take`) "lastPointLag=<editFrom - the lane's last
// point frame>|", with `clip` "clipLag=<editFrom - that placement's start>|",
// with `noteClip` + `noteKey` (a step note, stored in TICKS) "noteAtEdit=<1 if
// the latest such note sits on the tick editPos names in that clip>|
// noteRawTickLag=<the tick editFrom names - the note's tick>|".
// While the transport runs every lag is out + D: an edit at the playhead acts
// at the heard position. `contains` / `absent`, at least one. Read-only.
class SAssertPlayheadEditAction : public SAction {
public:
    QString name() const override { return QStringLiteral("assert-playhead-edit"); }
    QStringList knownAttributes() const override;
    SApplyResult apply(SProject *project) override;
    void writeXml(QDomElement &elem) const override;
    bool readXml(const QDomElement &elem, int version) override;

private:
    QString contains_;
    QString absent_;
    QString owner_;
    QString target_;
    int     slotIndex_ = -1;
    int     take_ = -1;
    QString clip_;
    QString noteClip_;
    int     noteKey_ = 60;
};

// The record BUTTON and its dialog (QBX-290). `press-record` triggers the
// real record QAction (SMainWindow::onRecordTriggered: a press starts a take
// and shows the dialog, a press during one stops it); `recording-dialog`
// `action` = "stop" (the dialog's Stop button) | "close" (its window);
// `assert-recording-dialog` matches `contains` / `absent` against
// SRecordingProgressDialog::describe(), or "dialog=none" before the first take.
class SPressRecordAction : public SAction {
public:
    QString name() const override { return QStringLiteral("press-record"); }
    QStringList knownAttributes() const override { return {}; }
    SApplyResult apply(SProject *project) override;
    void writeXml(QDomElement &) const override {}
    bool readXml(const QDomElement &, int) override { return true; }
};

class SRecordingDialogAction : public SAction {
public:
    QString name() const override { return QStringLiteral("recording-dialog"); }
    QStringList knownAttributes() const override { return {QStringLiteral("action")}; }
    SApplyResult apply(SProject *project) override;
    void writeXml(QDomElement &elem) const override;
    bool readXml(const QDomElement &elem, int version) override;

private:
    // "stop" so a default-built verb round-trips; a script that names no
    // action is still REJECTED on read.
    QString action_ = QStringLiteral("stop");
};

class SAssertRecordingDialogAction : public SAction {
public:
    QString name() const override { return QStringLiteral("assert-recording-dialog"); }
    QStringList knownAttributes() const override
        { return {QStringLiteral("contains"), QStringLiteral("absent")}; }
    SApplyResult apply(SProject *project) override;
    void writeXml(QDomElement &elem) const override;
    bool readXml(const QDomElement &elem, int version) override;

private:
    QString contains_;
    QString absent_;
};

// `drag-range` (QBX-215): a REAL drag in the active arranger's ruler band from
// `from` to `to` (FRAMES), through the arranger's own range handlers - grid
// snapping included. A press inside an existing range moves or resizes it,
// exactly as a hand's would. `phase` = "all" (default) | "press-move" (stop
// before the release, so a case can look at the range MID-drag) | "release"
// (only the release, at `to`).
class SDragRangeAction : public SAction {
public:
    QString name() const override { return QStringLiteral("drag-range"); }
    QStringList knownAttributes() const override;
    SApplyResult apply(SProject *project) override;
    void writeXml(QDomElement &elem) const override;
    bool readXml(const QDomElement &elem, int version) override;

private:
    qulonglong from_ = 0;
    qulonglong to_   = 0;
    QString    phase_ = QStringLiteral("all");
};

#endif // STRANSPORTTESTACTIONS_H
