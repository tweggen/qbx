#include "app/testkit/stransporttestactions.h"
#include "app/actions/sactionregistry.h"
#include "app/shell/sapplication.h"
#include "app/shell/smainwindow.h"
#include "app/actions/sactionhistory.h"
#include "app/model/sproject.h"
#include "app/model/slink.h"
#include "app/objects/mixer/sstdmixer.h"
#include "app/objects/track/strack.h"
#include "app/model/sobjectpath.h"
#include "app/model/splacements.h"
#include "app/model/sautomationlane.h"
#include "app/objects/track/sautomationactions.h"
#include "app/objects/midi/smidicut.h"
#include "app/objects/midi/smidisequence.h"
#include "app/model/sclipwindow.h"
#include "tw/core/twfraction.h"
#include "tw/playback/twspeaker.h"
#include <QApplication>
#include <algorithm>
#include <QCoreApplication>
#include <QDomElement>
#include <QElapsedTimer>
#include <QThread>
#include <QDebug>

// ---------------------------------------------------------------- set-locator

SApplyResult SSetLocatorAction::apply(SProject *project)
{
    if (!project) {
        return {false, nullptr};
    }
    // The scripted stand-in for a user clicking the ruler/timeline to seek —
    // a direct navigation (item o), so it updates lastNavigatedLocatorPos_
    // exactly as sstdmixerview.cpp's real click handler does.
    offset_t to = (offset_t)position_;
    if (back_ >= 0) {
        // QBX-538: a seek BACK by `back` frames from where the ENGINE is now
        // (its clock's next frame, the position the live pump paces on), so a
        // case can seek back by less than the pump's lead plus a block - a
        // distance no absolute position can hit while the clock runs.
        std::shared_ptr<twSpeaker> spk = SApplication::app().getSpeaker();
        const twEnginePosition p = spk ? spk->engineClock().read() : twEnginePosition{};
        if (!spk || !p.valid()) {
            qWarning() << "set-locator FAILED: back= needs a running engine clock";
            return {false, nullptr};
        }
        to = std::max<offset_t>(0, (offset_t)p.nextFrame - back_);
        qInfo().noquote() << "set-locator back=" << back_ << "engine at" << (qlonglong)p.nextFrame
                          << "->" << (qlonglong)to;
    }
    SApplication::app().setGlobalLocatorPos(to);
    SApplication::app().noteUserNavigatedLocator(to);
    return {true, nullptr};
}

void SSetLocatorAction::writeXml(QDomElement &elem) const
{
    elem.setAttribute("position", QString::number(position_));
    if (back_ >= 0) elem.setAttribute("back", QString::number(back_));
}

bool SSetLocatorAction::readXml(const QDomElement &elem, int /*version*/)
{
    position_ = elem.attribute("position", "0").toULongLong();
    back_     = elem.hasAttribute("back") ? elem.attribute("back").toLongLong() : -1;
    return back_ >= -1;
}

static const bool s_reg_set_locator = (
    SActionRegistry::instance().registerType(
        QStringLiteral("set-locator"),
        []{ return new SSetLocatorAction; }
    ), true
);

// set-track-mute used to live here. It is a real, undoable edit now (the mute
// button submits it), so it moved to
// main/objects/track/src/ssettrackmuteaction.cpp next to set-track-solo. Its
// XML is unchanged, index form included, so the committed cases are untouched.

// --------------------------------------------- assert-playback-readahead (M8)

SApplyResult SAssertPlaybackReadAheadAction::apply(SProject *)
{
    std::shared_ptr<twSpeaker> spk = SApplication::app().getSpeaker();
    const QString desc = spk ? QString::fromStdString(spk->describeReadAhead())
                             : QStringLiteral("speaker=none");
    bool ok = true;
    if (!contains_.isEmpty() && !desc.contains(contains_)) {
        qWarning().noquote() << "assert-playback-readahead FAILED: got" << desc
                             << "want contains" << contains_;
        ok = false;
    }
    if (!absent_.isEmpty() && desc.contains(absent_)) {
        qWarning().noquote() << "assert-playback-readahead FAILED: got" << desc
                             << "want absent" << absent_;
        ok = false;
    }
    if (ok) qInfo().noquote() << "assert-playback-readahead OK" << desc;
    return {ok, nullptr};
}

void SAssertPlaybackReadAheadAction::writeXml(QDomElement &elem) const
{
    if (!contains_.isEmpty()) elem.setAttribute("contains", contains_);
    if (!absent_.isEmpty())   elem.setAttribute("absent", absent_);
}

bool SAssertPlaybackReadAheadAction::readXml(const QDomElement &elem, int)
{
    contains_ = elem.attribute("contains");
    absent_   = elem.attribute("absent");
    return !contains_.isEmpty() || !absent_.isEmpty();
}

static const bool s_reg_assert_playback_readahead = (
    SActionRegistry::instance().registerType(
        QStringLiteral("assert-playback-readahead"),
        []{ return new SAssertPlaybackReadAheadAction; }
    ), true
);

// -------------------------------------------------------------- assert-locator

SApplyResult SAssertLocatorAction::apply(SProject *project)
{
    if (!project) {
        return {false, nullptr};
    }
    const offset_t actual = SApplication::app().getGlobalLocatorPos();
    if ((offset_t)position_ != actual) {
        qWarning() << "assert-locator FAILED: expected" << (qulonglong)position_
                   << "but the locator is at" << (qulonglong)actual;
        return {false, nullptr};
    }
    return {true, nullptr};
}

void SAssertLocatorAction::writeXml(QDomElement &elem) const
{
    elem.setAttribute("position", QString::number(position_));
}

bool SAssertLocatorAction::readXml(const QDomElement &elem, int /*version*/)
{
    position_ = elem.attribute("position", "0").toULongLong();
    return true;
}

static const bool s_reg_assert_locator = (
    SActionRegistry::instance().registerType(
        QStringLiteral("assert-locator"),
        []{ return new SAssertLocatorAction; }
    ), true
);

// ---------------------------------------------------- set-speaker-attach-hold

SApplyResult SSetSpeakerAttachHoldAction::apply(SProject *)
{
    std::shared_ptr<twSpeaker> spk = SApplication::app().getSpeaker();
    if (!spk) {
        qWarning() << "set-speaker-attach-hold: no speaker";
        return {false, nullptr};
    }
    spk->setAttachHoldMsForTest(holdMs_);
    qInfo() << "set-speaker-attach-hold:" << holdMs_ << "ms";
    return {true, nullptr};
}

void SSetSpeakerAttachHoldAction::writeXml(QDomElement &elem) const
{
    elem.setAttribute("holdMs", QString::number(holdMs_));
}

bool SSetSpeakerAttachHoldAction::readXml(const QDomElement &elem, int /*version*/)
{
    bool ok = false;
    holdMs_ = elem.attribute("holdMs", "0").toInt(&ok);
    return ok && holdMs_ >= 0;
}

static const bool s_reg_set_speaker_attach_hold = (
    SActionRegistry::instance().registerType(
        QStringLiteral("set-speaker-attach-hold"),
        []{ return new SSetSpeakerAttachHoldAction; }
    ), true
);

// ---------------------------------------------- set-speaker-device-start-hold

SApplyResult SSetSpeakerDeviceStartHoldAction::apply(SProject *)
{
    std::shared_ptr<twSpeaker> spk = SApplication::app().getSpeaker();
    if (!spk) {
        qWarning() << "set-speaker-device-start-hold: no speaker";
        return {false, nullptr};
    }
    spk->setDeviceStartHoldMsForTest(holdMs_);
    qInfo() << "set-speaker-device-start-hold:" << holdMs_ << "ms";
    return {true, nullptr};
}

void SSetSpeakerDeviceStartHoldAction::writeXml(QDomElement &elem) const
{
    elem.setAttribute("holdMs", QString::number(holdMs_));
}

bool SSetSpeakerDeviceStartHoldAction::readXml(const QDomElement &elem, int /*version*/)
{
    bool ok = false;
    holdMs_ = elem.attribute("holdMs", "0").toInt(&ok);
    return ok && holdMs_ >= 0;
}

static const bool s_reg_set_speaker_device_start_hold = (
    SActionRegistry::instance().registerType(
        QStringLiteral("set-speaker-device-start-hold"),
        []{ return new SSetSpeakerDeviceStartHoldAction; }
    ), true
);

// ------------------------------------------------------------- assert-priming

SApplyResult SAssertPrimingAction::apply(SProject *)
{
    std::shared_ptr<twSpeaker> spk = SApplication::app().getSpeaker();
    if (!spk) {
        qWarning() << "assert-priming: no speaker";
        return {false, nullptr};
    }
    const int polls = spk->lastPrimingPolls();
    if (polls > maxPolls_) {
        qWarning() << "assert-priming FAILED: the frozen lane was held in"
                   << "BUFFERING for" << polls << "poll(s) (~10 ms each) after"
                   << "the transport started; expected at most" << maxPolls_
                   << "- the readahead had to freeze pages that should already"
                      " have been warm";
        return {false, nullptr};
    }
    qDebug() << "assert-priming: OK -" << polls << "buffering poll(s) ( <="
             << maxPolls_ << ")";
    return {true, nullptr};
}

void SAssertPrimingAction::writeXml(QDomElement &elem) const
{
    elem.setAttribute("maxPolls", QString::number(maxPolls_));
}

bool SAssertPrimingAction::readXml(const QDomElement &elem, int /*version*/)
{
    maxPolls_ = elem.attribute("maxPolls", "0").toInt();
    return true;
}

static const bool s_reg_assert_priming = (
    SActionRegistry::instance().registerType(
        QStringLiteral("assert-priming"),
        []{ return new SAssertPrimingAction; }
    ), true
);

// -------------------------------------------------------------- wait-playhead

SApplyResult SWaitPlayheadAction::apply(SProject *project)
{
    if (!project) {
        return {false, nullptr};
    }

    SApplication &app = SApplication::app();
    const offset_t start = app.getGlobalLocatorPos();

    QElapsedTimer timer;
    timer.start();

    // Two independent conditions, both optional, both must hold:
    //   minAdvance — RELATIVE: "playback moved". Survives not knowing where
    //                playback started.
    //   position   — ABSOLUTE: "playback arrived HERE". The one a positional
    //                assertion needs, since it is the position, not the
    //                distance, that the following decode is about.
    // The relative measurement re-anchors on a backwards jump (loop wrap, a
    // seek); the absolute one deliberately does not — a wrap past the target
    // means the target was reached.
    offset_t current = start;
    offset_t anchor = start;
    bool reachedPosition = (position_ == 0);
    for (;;) {
        const bool advanced = (qulonglong)(current - anchor) >= minAdvance_;
        if (advanced && reachedPosition) {
            break;
        }
        if (timer.elapsed() > timeoutMs_) {
            qWarning() << "wait-playhead: TIMEOUT after" << timeoutMs_ << "ms;"
                       << "playhead advanced" << (qulonglong)(current - anchor)
                       << "of" << minAdvance_ << "frames (start"
                       << (qulonglong)start << "now" << (qulonglong)current << ")"
                       << (position_ ? QString("; target position %1 %2 reached")
                                           .arg(position_)
                                           .arg(reachedPosition ? "was" : "NOT")
                                     : QString());
            return {false, nullptr};
        }
        QCoreApplication::processEvents();
        QThread::msleep(10);
        current = app.getGlobalLocatorPos();
        if (position_ != 0 && current >= (offset_t)position_) {
            reachedPosition = true;
        }
        if (current < anchor) {
            // Locator jumped backwards (loop wrap or user seek): re-anchor so
            // the advance measurement stays meaningful.
            anchor = current;
        }
    }

    qDebug() << "wait-playhead: playhead advanced" << (qulonglong)(current - anchor)
             << "frames in" << timer.elapsed() << "ms, now at"
             << (qulonglong)current << "(OK)";
    return {true, nullptr};
}

void SWaitPlayheadAction::writeXml(QDomElement &elem) const
{
    elem.setAttribute("minAdvance", QString::number(minAdvance_));
    elem.setAttribute("timeoutMs", QString::number(timeoutMs_));
    if (position_ != 0) {
        elem.setAttribute("position", QString::number(position_));
    }
}

bool SWaitPlayheadAction::readXml(const QDomElement &elem, int /*version*/)
{
    minAdvance_ = elem.attribute("minAdvance", "0").toULongLong();
    position_ = elem.attribute("position", "0").toULongLong();
    timeoutMs_ = elem.attribute("timeoutMs", "10000").toInt();
    return true;
}

static const bool s_reg_wait_playhead = (
    SActionRegistry::instance().registerType(
        QStringLiteral("wait-playhead"),
        []{ return new SWaitPlayheadAction; }
    ), true
);

// -------------------------------------------------------------- undo / redo

// These drive the REAL undo stack rather than re-applying a hand-built inverse,
// so a case exercises exactly what Ctrl-Z does in the GUI — including an
// inverse that refuses to apply (SApplyResult.applied == false), which used to
// look like a no-op from the outside.
SApplyResult SUndoAction::apply(SProject * /*project*/)
{
    SActionHistory *history = SApplication::app().actionHistory();
    if (!history) {
        return {false, nullptr};
    }
    for (int i = 0; i < count_; ++i) {
        history->undo();
    }
    return {true, nullptr};
}

void SUndoAction::writeXml(QDomElement &elem) const
{
    elem.setAttribute("count", QString::number(count_));
}

bool SUndoAction::readXml(const QDomElement &elem, int /*version*/)
{
    count_ = elem.attribute("count", "1").toInt();
    if (count_ < 1) count_ = 1;
    return true;
}

static const bool s_reg_undo = (
    SActionRegistry::instance().registerType(
        QStringLiteral("undo"),
        []{ return new SUndoAction; }
    ), true
);

SApplyResult SRedoAction::apply(SProject * /*project*/)
{
    SActionHistory *history = SApplication::app().actionHistory();
    if (!history) {
        return {false, nullptr};
    }
    for (int i = 0; i < count_; ++i) {
        history->redo();
    }
    return {true, nullptr};
}

void SRedoAction::writeXml(QDomElement &elem) const
{
    elem.setAttribute("count", QString::number(count_));
}

bool SRedoAction::readXml(const QDomElement &elem, int /*version*/)
{
    count_ = elem.attribute("count", "1").toInt();
    if (count_ < 1) count_ = 1;
    return true;
}

static const bool s_reg_redo = (
    SActionRegistry::instance().registerType(
        QStringLiteral("redo"),
        []{ return new SRedoAction; }
    ), true
);

// -------------------------------------------------------------- press-play

// Drives the REAL Space / Shift+Space handlers (item o), not a re-spelling of
// them, exactly as `undo`/`redo` above drive the real undo stack — see the
// header comment for why `toggle-playback` cannot stand in for this.
SApplyResult SPressPlayAction::apply(SProject * /*project*/)
{
    SMainWindow *win = nullptr;
    for (QWidget *w : QApplication::topLevelWidgets()) {
        if ((win = qobject_cast<SMainWindow *>(w))) break;
    }
    if (!win) {
        qWarning() << "press-play: no main window";
        return {false, nullptr};
    }
    if (shift_) win->startPlayingFromCurrent();
    else        win->startPlaying();
    // Not undoable: transport state is transient, like toggle-playback.
    return {true, nullptr};
}

void SPressPlayAction::writeXml(QDomElement &elem) const
{
    elem.setAttribute("shift", shift_ ? "1" : "0");
}

bool SPressPlayAction::readXml(const QDomElement &elem, int /*version*/)
{
    const QString s = elem.attribute("shift", "0");
    shift_ = (s == "1" || s == "true");
    return true;
}

static const bool s_reg_pressplay = (
    SActionRegistry::instance().registerType(
        QStringLiteral("press-play"),
        []{ return new SPressPlayAction; }
    ), true
);

// -------------------------------------------------------------- press-stop

// Drives the REAL Stop button/shortcut — see the header comment for why it
// matters that this is stopPlaying() itself and not toggle-playback.
SApplyResult SPressStopAction::apply(SProject * /*project*/)
{
    SMainWindow *win = nullptr;
    for (QWidget *w : QApplication::topLevelWidgets()) {
        if ((win = qobject_cast<SMainWindow *>(w))) break;
    }
    if (!win) {
        qWarning() << "press-stop: no main window";
        return {false, nullptr};
    }
    win->stopPlaying();
    // Not undoable: transport state is transient, like toggle-playback.
    return {true, nullptr};
}

void SPressStopAction::writeXml(QDomElement & /*elem*/) const
{
}

bool SPressStopAction::readXml(const QDomElement & /*elem*/, int /*version*/)
{
    return true;
}

static const bool s_reg_pressstop = (
    SActionRegistry::instance().registerType(
        QStringLiteral("press-stop"),
        []{ return new SPressStopAction; }
    ), true
);

// ------------------------------------------------- assert-transport-readout

QStringList SAssertTransportReadoutAction::knownAttributes() const
{
    return {QStringLiteral("contains"), QStringLiteral("absent")};
}

SApplyResult SAssertTransportReadoutAction::apply(SProject * /*project*/)
{
    SMainWindow *win = nullptr;
    for (QWidget *w : QApplication::topLevelWidgets()) {
        if ((win = qobject_cast<SMainWindow *>(w))) break;
    }
    if (!win) {
        qWarning() << "assert-transport-readout: no main window";
        return {false, nullptr};
    }
    const QString got = win->describeTransportReadout();
    if (!contains_.isEmpty() && !got.contains(contains_)) {
        qWarning().noquote() << "assert-transport-readout FAILED: readout reports"
                             << ("\"" + got + "\"") << "which lacks"
                             << ("\"" + contains_ + "\"");
        return {false, nullptr};
    }
    if (!absent_.isEmpty() && got.contains(absent_)) {
        qWarning().noquote() << "assert-transport-readout FAILED: readout reports"
                             << ("\"" + got + "\"") << "which contains"
                             << ("\"" + absent_ + "\"");
        return {false, nullptr};
    }
    qDebug().noquote() << "assert-transport-readout: OK -" << ("\"" + got + "\"");
    return {true, nullptr};
}

void SAssertTransportReadoutAction::writeXml(QDomElement &elem) const
{
    if (!contains_.isEmpty()) elem.setAttribute("contains", contains_);
    if (!absent_.isEmpty())   elem.setAttribute("absent", absent_);
}

bool SAssertTransportReadoutAction::readXml(const QDomElement &elem, int /*version*/)
{
    contains_ = elem.attribute("contains");
    absent_   = elem.attribute("absent");
    return true;
}

static const bool s_reg_asserttransportreadout = (
    SActionRegistry::instance().registerType(
        QStringLiteral("assert-transport-readout"),
        []{ return new SAssertTransportReadoutAction; }
    ), true
);

// ------------------------------------------ assert-transport-row (QBX-364)

QStringList SAssertTransportRowAction::knownAttributes() const
{
    return { QStringLiteral("contains"), QStringLiteral("absent") };
}

SApplyResult SAssertTransportRowAction::apply(SProject * /*project*/)
{
    SMainWindow *win = nullptr;
    for (QWidget *w : QApplication::topLevelWidgets()) {
        if ((win = qobject_cast<SMainWindow *>(w))) break;
    }
    if (!win) {
        qWarning() << "assert-transport-row: no main window";
        return {false, nullptr};
    }
    // The readout first, so its labels show what the project says (the
    // same retarget assert-transport-readout does), then the row.
    (void) win->describeTransportReadout();
    const QString got = win->describeTransportRow();
    if (!contains_.isEmpty() && !got.contains(contains_)) {
        qWarning().noquote() << "assert-transport-row FAILED: row reports"
                             << ("\"" + got + "\"") << "which lacks"
                             << ("\"" + contains_ + "\"");
        return {false, nullptr};
    }
    if (!absent_.isEmpty() && got.contains(absent_)) {
        qWarning().noquote() << "assert-transport-row FAILED: row reports"
                             << ("\"" + got + "\"") << "which contains"
                             << ("\"" + absent_ + "\"");
        return {false, nullptr};
    }
    qDebug().noquote() << "assert-transport-row: OK -" << ("\"" + got + "\"");
    return {true, nullptr};
}

void SAssertTransportRowAction::writeXml(QDomElement &elem) const
{
    if (!contains_.isEmpty()) elem.setAttribute("contains", contains_);
    if (!absent_.isEmpty())   elem.setAttribute("absent", absent_);
}

bool SAssertTransportRowAction::readXml(const QDomElement &elem, int /*version*/)
{
    contains_ = elem.attribute("contains");
    absent_   = elem.attribute("absent");
    // Neither, and the verb asserts nothing.
    return !contains_.isEmpty() || !absent_.isEmpty();
}

static const bool s_reg_asserttransportrow = (
    SActionRegistry::instance().registerType(
        QStringLiteral("assert-transport-row"),
        []{ return new SAssertTransportRowAction; }
    ), true
);

// ------------------------------------------ show-latency-reading (QBX-364)

SApplyResult SShowLatencyReadingAction::apply(SProject * /*project*/)
{
    SMainWindow *win = nullptr;
    for (QWidget *w : QApplication::topLevelWidgets()) {
        if ((win = qobject_cast<SMainWindow *>(w))) break;
    }
    bool ok = false;
    const double ms = ms_.toDouble(&ok);   // C locale, never strtod
    if (!win || !ok || ms < 0.0) {
        qWarning().noquote() << "show-latency-reading: REJECTED -"
                             << (win ? "ms= must be a number >= 0" : "no main window");
        return {false, nullptr};
    }
    // The CURRENT report, so the meterTick refresh (which pushes only when
    // the report changes) does not overwrite the reading before it is read.
    win->showLatencyReading(ms, SApplication::app().latencyReport());
    return {true, nullptr};   // display only, not undoable
}

void SShowLatencyReadingAction::writeXml(QDomElement &elem) const
{
    elem.setAttribute("ms", ms_);
}

bool SShowLatencyReadingAction::readXml(const QDomElement &elem, int /*version*/)
{
    ms_ = elem.attribute("ms");
    return !ms_.isEmpty();
}

static const bool s_reg_showlatencyreading = (
    SActionRegistry::instance().registerType(
        QStringLiteral("show-latency-reading"),
        []{ return new SShowLatencyReadingAction; }
    ), true
);

// ------------------------------------------ assert-latency-report (QBX-417)

QStringList SAssertLatencyReportAction::knownAttributes() const
{
    return { QStringLiteral("contains"), QStringLiteral("absent") };
}

SApplyResult SAssertLatencyReportAction::apply(SProject * /*project*/)
{
    // THE FUNCTION THE PRODUCT SHOWS: the meterTick refresh hands exactly
    // this string to SMainWindow::showLatencyReading() (label and tooltip).
    // Nothing is recomputed here, so a case reading it reads the readout.
    const QString got = SApplication::app().latencyReport();
    if (!contains_.isEmpty() && !got.contains(contains_)) {
        qWarning().noquote() << "assert-latency-report FAILED: report is"
                             << ("\"" + got + "\"") << "which lacks"
                             << ("\"" + contains_ + "\"");
        return {false, nullptr};
    }
    if (!absent_.isEmpty() && got.contains(absent_)) {
        qWarning().noquote() << "assert-latency-report FAILED: report is"
                             << ("\"" + got + "\"") << "which contains"
                             << ("\"" + absent_ + "\"");
        return {false, nullptr};
    }
    qDebug().noquote() << "assert-latency-report: OK -" << ("\"" + got + "\"");
    return {true, nullptr};
}

void SAssertLatencyReportAction::writeXml(QDomElement &elem) const
{
    if (!contains_.isEmpty()) elem.setAttribute("contains", contains_);
    if (!absent_.isEmpty())   elem.setAttribute("absent", absent_);
}

bool SAssertLatencyReportAction::readXml(const QDomElement &elem, int /*version*/)
{
    contains_ = elem.attribute("contains");
    absent_   = elem.attribute("absent");
    // Neither, and the verb asserts nothing.
    return !contains_.isEmpty() || !absent_.isEmpty();
}

static const bool s_reg_assertlatencyreport = (
    SActionRegistry::instance().registerType(
        QStringLiteral("assert-latency-report"),
        []{ return new SAssertLatencyReportAction; }
    ), true
);

// ------------------------------------- assert-heard-position (proposal 60 M11)

QStringList SAssertHeardPositionAction::knownAttributes() const
{
    return { QStringLiteral("contains"), QStringLiteral("absent") };
}

SApplyResult SAssertHeardPositionAction::apply(SProject * /*project*/)
{
    SApplication &app = SApplication::app();
    SMainWindow *win = nullptr;
    for (QWidget *w : QApplication::topLevelWidgets()) {
        if ((win = qobject_cast<SMainWindow *>(w))) break;
    }
    // THE PUMPS' OWN VALUES: what the metering pump and the playhead poll
    // emitted, each beside the raw locator it converted. Nothing recomputed.
    QString got = app.describeHeardPosition();

    // THE ARRANGER'S CURSOR: localPlayhead() as paintEvent asks it, between
    // two reads of the raw locator. The RT thread publishes about every
    // device block, so a pair that straddles a publication is read again.
    QString view = QStringLiteral("-");
    if (win) {
        win->ensureViewShell();   // the master arranger, as assert-view-playhead
        for (int attempt = 0; attempt < 50; ++attempt) {
            const offset_t before = app.getGlobalLocatorPos();
            offset_t pos = 0;
            bool sounding = false;
            if (!win->viewPlayheadFor(QString(), pos, sounding)) break;
            if (app.getGlobalLocatorPos() != before) continue;
            view = QString::number((qlonglong) (before - pos));
            break;
        }
    }
    // THE TRANSPORT READOUT: refreshed by the playhead poll's own signal, so
    // its last frame pairs with the raw locator that poll converted.
    QString readout = QStringLiteral("-");
    offset_t shown = 0;
    if (win && win->transportReadoutFrames(shown))
        readout = QString::number((qlonglong) (app.lastDrawnFromLocator() - shown));
    got += QStringLiteral("viewLag=%1|readoutLag=%2|").arg(view, readout);
    // QBX-424, APPENDED: the hold and the settle.
    got += app.describeHeardHold();

    if (!contains_.isEmpty() && !got.contains(contains_)) {
        qWarning().noquote() << "assert-heard-position FAILED: seam is"
                             << ("\"" + got + "\"") << "which lacks"
                             << ("\"" + contains_ + "\"");
        return {false, nullptr};
    }
    if (!absent_.isEmpty() && got.contains(absent_)) {
        qWarning().noquote() << "assert-heard-position FAILED: seam is"
                             << ("\"" + got + "\"") << "which contains"
                             << ("\"" + absent_ + "\"");
        return {false, nullptr};
    }
    qDebug().noquote() << "assert-heard-position: OK -" << ("\"" + got + "\"");
    return {true, nullptr};
}

void SAssertHeardPositionAction::writeXml(QDomElement &elem) const
{
    if (!contains_.isEmpty()) elem.setAttribute("contains", contains_);
    if (!absent_.isEmpty())   elem.setAttribute("absent", absent_);
}

bool SAssertHeardPositionAction::readXml(const QDomElement &elem, int /*version*/)
{
    contains_ = elem.attribute("contains");
    absent_   = elem.attribute("absent");
    return !contains_.isEmpty() || !absent_.isEmpty();
}

static const bool s_reg_assertheardposition = (
    SActionRegistry::instance().registerType(
        QStringLiteral("assert-heard-position"),
        []{ return new SAssertHeardPositionAction; }
    ), true
);

// ------------------------------------- assert-playhead-edit (QBX-427)

QStringList SAssertPlayheadEditAction::knownAttributes() const
{
    return { QStringLiteral("contains"), QStringLiteral("absent"),
             QStringLiteral("owner"), QStringLiteral("target"),
             QStringLiteral("slotIndex"), QStringLiteral("take"),
             QStringLiteral("clip"), QStringLiteral("noteClip"),
             QStringLiteral("noteKey") };
}

SApplyResult SAssertPlayheadEditAction::apply(SProject *project)
{
    SApplication &app = SApplication::app();
    // THE EDIT FUNCTION'S OWN VALUES (SApplication::playheadEditPos(), the
    // one every edit at the playhead calls) and the recorder's: nothing
    // recomputed here.
    QString got = app.describePlayheadEdit();
    const offset_t from = app.lastPlayheadEditFrom();

    // WHAT THE MODEL HOLDS, against the raw locator the last edit converted.
    if (!target_.isEmpty()) {
        QString root;
        const QList<int> owner = strackpath::parseInto(root, owner_);
        sautomation::OwnerRef o = sautomation::resolveOwner(
            project, root, owner, target_, slotIndex_, take_);
        SAutomationLane *lane = o.valid() ? o.owner->automationLane(target_) : nullptr;
        if (!lane || lane->pointCount() == 0) {
            qWarning() << "assert-playhead-edit: no points on" << target_
                       << "of" << owner_;
            return {false, nullptr};
        }
        const std::vector<SAutomationPoint> pts = lane->points();
        got += QStringLiteral("lastPointLag=%1|")
                   .arg((qlonglong) (from - pts.back().frame));
    }
    if (!clip_.isEmpty()) {
        QString root;
        const QList<int> idx = strackpath::parseInto(root, clip_);
        SObject *mixer = project ? splacements::rootNamed(project, root) : nullptr;
        SLink *link = mixer ? splacements::placementAt(mixer, idx) : nullptr;
        if (!link) {
            qWarning() << "assert-playhead-edit: no clip at" << clip_;
            return {false, nullptr};
        }
        got += QStringLiteral("clipLag=%1|")
                   .arg((qlonglong) (from - (offset_t) link->getStartTime()));
    }
    if (!noteClip_.isEmpty()) {
        // A STEP NOTE (virtual-key): the note is stored in content TICKS, so
        // what is compared is the tick the edit's answer (editPos) and the
        // raw locator (editFrom) each name in that clip, through the cut's own
        // conversion (the one the dock uses, POSITION_DOMAINS rule 7).
        QString root;
        const QList<int> idx = strackpath::parseInto(root, noteClip_);
        SObject *mixer = project ? splacements::rootNamed(project, root) : nullptr;
        SLink *link = mixer ? splacements::placementAt(mixer, idx) : nullptr;
        SObject *obj = link ? &link->getSObject() : nullptr;
        if (obj) if (SClipWindow *w = obj->windowTakeAt(-1)) obj = &w->asObject();
        SMidiCut *cut = dynamic_cast<SMidiCut *>(obj);
        SMidiSequence *seq = cut ? cut->sequence() : nullptr;
        if (!seq) {
            qWarning() << "assert-playhead-edit: no event clip at" << noteClip_;
            return {false, nullptr};
        }
        qint64 noteTick = -1;
        for (const SEvent &e : seq->events())
            if (e.kind == twEventKind::NoteOn && e.key == noteKey_ && e.t > noteTick)
                noteTick = e.t;
        if (noteTick < 0) {
            qWarning() << "assert-playhead-edit: no note" << noteKey_ << "in" << noteClip_;
            return {false, nullptr};
        }
        const offset_t start = link->hasStartTime() ? link->getStartTime() : 0;
        auto tickOf = [&](offset_t frame) -> qint64 {
            const qint64 rel = (qint64) frame - (qint64) start;
            const qint64 t = (qint64) cut->timelineToSourceExact(
                Fraction((int64_t) (rel > 0 ? rel : 0))).floorToInt();
            return t < 0 ? 0 : t;
        };
        got += QStringLiteral("noteAtEdit=%1|noteRawTickLag=%2|")
                   .arg(noteTick == tickOf(app.lastPlayheadEditPos()) ? 1 : 0)
                   .arg((qlonglong) (tickOf(from) - noteTick));
    }

    if (!contains_.isEmpty() && !got.contains(contains_)) {
        qWarning().noquote() << "assert-playhead-edit FAILED: seam is"
                             << ("\"" + got + "\"") << "which lacks"
                             << ("\"" + contains_ + "\"");
        return {false, nullptr};
    }
    if (!absent_.isEmpty() && got.contains(absent_)) {
        qWarning().noquote() << "assert-playhead-edit FAILED: seam is"
                             << ("\"" + got + "\"") << "which contains"
                             << ("\"" + absent_ + "\"");
        return {false, nullptr};
    }
    qDebug().noquote() << "assert-playhead-edit: OK -" << ("\"" + got + "\"");
    return {true, nullptr};
}

void SAssertPlayheadEditAction::writeXml(QDomElement &elem) const
{
    if (!contains_.isEmpty()) elem.setAttribute("contains", contains_);
    if (!absent_.isEmpty())   elem.setAttribute("absent", absent_);
    if (!owner_.isEmpty())    elem.setAttribute("owner", owner_);
    if (!target_.isEmpty())   elem.setAttribute("target", target_);
    if (slotIndex_ >= 0)      elem.setAttribute("slotIndex", slotIndex_);
    if (take_ >= 0)           elem.setAttribute("take", take_);
    if (!clip_.isEmpty())     elem.setAttribute("clip", clip_);
    if (!noteClip_.isEmpty()) {
        elem.setAttribute("noteClip", noteClip_);
        elem.setAttribute("noteKey", noteKey_);
    }
}

bool SAssertPlayheadEditAction::readXml(const QDomElement &elem, int /*version*/)
{
    contains_  = elem.attribute("contains");
    absent_    = elem.attribute("absent");
    owner_     = elem.attribute("owner");
    target_    = elem.attribute("target");
    slotIndex_ = elem.attribute("slotIndex", "-1").toInt();
    take_      = elem.attribute("take", "-1").toInt();
    clip_      = elem.attribute("clip");
    noteClip_  = elem.attribute("noteClip");
    noteKey_   = elem.attribute("noteKey", "60").toInt();
    return !contains_.isEmpty() || !absent_.isEmpty();
}

static const bool s_reg_assertplayheadedit = (
    SActionRegistry::instance().registerType(
        QStringLiteral("assert-playhead-edit"),
        []{ return new SAssertPlayheadEditAction; }
    ), true
);

// ------------------------------------- press-record / recording-dialog (QBX-290)

static SMainWindow *sMainWindow()
{
    for (QWidget *w : QApplication::topLevelWidgets())
        if (SMainWindow *win = qobject_cast<SMainWindow *>(w)) return win;
    return nullptr;
}

SApplyResult SPressRecordAction::apply(SProject * /*project*/)
{
    SMainWindow *win = sMainWindow();
    if (!win) {
        qWarning() << "press-record: no main window";
        return {false, nullptr};
    }
    if (!win->pressRecord()) {
        qWarning() << "press-record: the record button is disabled";
        return {false, nullptr};
    }
    // Not undoable: transport, like press-play. A take it starts commits its
    // own undo step at the stop.
    return {true, nullptr};
}

static const bool s_reg_pressrecord = (
    SActionRegistry::instance().registerType(
        QStringLiteral("press-record"),
        []{ return new SPressRecordAction; }
    ), true
);

SApplyResult SRecordingDialogAction::apply(SProject * /*project*/)
{
    SMainWindow *win = sMainWindow();
    if (!win) {
        qWarning() << "recording-dialog: no main window";
        return {false, nullptr};
    }
    if (!win->recordingDialogGesture(action_)) {
        qWarning().noquote() << "recording-dialog: no dialog, or an unknown action"
                             << ("\"" + action_ + "\" (stop|close)");
        return {false, nullptr};
    }
    return {true, nullptr};
}

void SRecordingDialogAction::writeXml(QDomElement &elem) const
{
    elem.setAttribute("action", action_);
}

bool SRecordingDialogAction::readXml(const QDomElement &elem, int /*version*/)
{
    action_ = elem.attribute("action");
    return action_ == QLatin1String("stop") || action_ == QLatin1String("close");
}

static const bool s_reg_recordingdialog = (
    SActionRegistry::instance().registerType(
        QStringLiteral("recording-dialog"),
        []{ return new SRecordingDialogAction; }
    ), true
);

SApplyResult SAssertRecordingDialogAction::apply(SProject * /*project*/)
{
    SMainWindow *win = sMainWindow();
    if (!win) {
        qWarning() << "assert-recording-dialog: no main window";
        return {false, nullptr};
    }
    const QString got = win->describeRecordingDialog();
    if (!contains_.isEmpty() && !got.contains(contains_)) {
        qWarning().noquote() << "assert-recording-dialog FAILED: dialog reports"
                             << ("\"" + got + "\"") << "which lacks"
                             << ("\"" + contains_ + "\"");
        return {false, nullptr};
    }
    if (!absent_.isEmpty() && got.contains(absent_)) {
        qWarning().noquote() << "assert-recording-dialog FAILED: dialog reports"
                             << ("\"" + got + "\"") << "which contains"
                             << ("\"" + absent_ + "\"");
        return {false, nullptr};
    }
    qDebug().noquote() << "assert-recording-dialog: OK -" << ("\"" + got + "\"");
    return {true, nullptr};
}

void SAssertRecordingDialogAction::writeXml(QDomElement &elem) const
{
    if (!contains_.isEmpty()) elem.setAttribute("contains", contains_);
    if (!absent_.isEmpty())   elem.setAttribute("absent", absent_);
}

bool SAssertRecordingDialogAction::readXml(const QDomElement &elem, int /*version*/)
{
    contains_ = elem.attribute("contains");
    absent_   = elem.attribute("absent");
    return true;
}

static const bool s_reg_assertrecordingdialog = (
    SActionRegistry::instance().registerType(
        QStringLiteral("assert-recording-dialog"),
        []{ return new SAssertRecordingDialogAction; }
    ), true
);

// --------------------------------------------------------------- drag-range

QStringList SDragRangeAction::knownAttributes() const
{
    return {QStringLiteral("from"), QStringLiteral("to"), QStringLiteral("phase")};
}

SApplyResult SDragRangeAction::apply(SProject * /*project*/)
{
    SMainWindow *win = nullptr;
    for (QWidget *w : QApplication::topLevelWidgets()) {
        if ((win = qobject_cast<SMainWindow *>(w))) break;
    }
    if (!win) {
        qWarning() << "drag-range: no main window";
        return {false, nullptr};
    }
    const int phase = phase_ == QLatin1String("press-move") ? 1
                    : phase_ == QLatin1String("release")    ? 2 : 0;
    if (!win->dragRange((offset_t) from_, (offset_t) to_, phase)) {
        qWarning() << "drag-range: no arranger to drag in";
        return {false, nullptr};
    }
    // Not undoable: the range is view state persisted as a property, like the
    // zoom; the gesture has never been an undo step.
    return {true, nullptr};
}

void SDragRangeAction::writeXml(QDomElement &elem) const
{
    elem.setAttribute("from", QString::number(from_));
    elem.setAttribute("to", QString::number(to_));
    if (phase_ != QLatin1String("all")) elem.setAttribute("phase", phase_);
}

bool SDragRangeAction::readXml(const QDomElement &elem, int /*version*/)
{
    from_ = elem.attribute("from", "0").toULongLong();
    to_   = elem.attribute("to", "0").toULongLong();
    phase_ = elem.attribute("phase", "all");
    if (phase_ != QLatin1String("all") && phase_ != QLatin1String("press-move")
        && phase_ != QLatin1String("release")) {
        qWarning() << "drag-range: phase must be all, press-move or release, got"
                   << phase_;
        return false;
    }
    return true;
}

static const bool s_reg_dragrange = (
    SActionRegistry::instance().registerType(
        QStringLiteral("drag-range"),
        []{ return new SDragRangeAction; }
    ), true
);
