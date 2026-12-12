#include "app/testkit/slanelayouttestactions.h"
#include "app/actions/sactionregistry.h"
#include "app/shell/smainwindow.h"
#include "app/shell/sapplication.h"

#include <QApplication>
#include <QDir>
#include <QDomElement>
#include <QDebug>
#include <QRegularExpression>

// The arranger lives under the main window, and testkit may not include
// app/timeline (tools/check_layering.py) — so both actions reach it through
// the shell, the same route drag-clip-edge uses.
static SMainWindow *mainWindow()
{
    for (QWidget *w : QApplication::topLevelWidgets()) {
        if (SMainWindow *win = qobject_cast<SMainWindow*>(w)) return win;
    }
    return nullptr;
}

SApplyResult SSetLaneViewAction::apply(SProject * /*project*/)
{
    SMainWindow *win = mainWindow();
    if (!win) {
        qWarning() << "SSetLaneViewAction: no main window";
        return {false, nullptr};
    }
    if (!win->arrangerSetLaneView(laneScaleRow_, laneScale_, toggleTakesRow_,
                                  baseTrackHeight_, topRow_)) {
        qWarning() << "SSetLaneViewAction: could not apply the requested view state";
        return {false, nullptr};
    }
    // Automation lane visibility (proposal 37 P6) — the same per-track,
    // never-saved kind of view state.
    if (showAutomation_ >= 0) {
        if (automationTarget_.isEmpty()) {
            qWarning() << "SSetLaneViewAction: showAutomation needs automationTarget";
            return {false, nullptr};
        }
        if (!win->showAutomationLane(automationTrack_, automationTarget_,
                                     automationSlot_, showAutomation_ != 0)) {
            qWarning() << "SSetLaneViewAction: no track at"
                       << automationTrack_ << "for" << automationTarget_;
            return {false, nullptr};
        }
    }
    if (clipEnvelopes_ >= 0 && !win->setClipEnvelopeEdit(clipEnvelopes_ != 0)) {
        qWarning() << "SSetLaneViewAction: no arranger for clipEnvelopes";
        return {false, nullptr};
    }
    // Horizontal zoom / pan (fix/track-list-polish m). Drives the SAME calls
    // the zoom buttons/wheel make, so it is also what a save that follows
    // will persist — unlike every other field on this action.
    if (secondWidth_ > 0.0 || scrollX_ >= 0) {
        if (!win->arrangerSetZoomPan(secondWidth_, scrollX_)) {
            qWarning() << "SSetLaneViewAction: no arranger for secondWidth/scrollX";
            return {false, nullptr};
        }
    }
    return {true, nullptr};   // view state: nothing to undo
}

void SSetLaneViewAction::writeXml(QDomElement &elem) const
{
    if (laneScaleRow_ >= 0) {
        elem.setAttribute("laneScaleRow", laneScaleRow_);
        elem.setAttribute("laneScale", laneScale_);
    }
    if (toggleTakesRow_ >= 0)  elem.setAttribute("toggleTakesRow", toggleTakesRow_);
    if (baseTrackHeight_ > 0)  elem.setAttribute("trackHeight", baseTrackHeight_);
    if (topRow_ >= 0)          elem.setAttribute("topRow", topRow_);
    if (showAutomation_ >= 0) {
        elem.setAttribute("automationTrack", automationTrack_);
        elem.setAttribute("automationTarget", automationTarget_);
        elem.setAttribute("showAutomation", showAutomation_);
        if (automationSlot_ >= 0) elem.setAttribute("automationSlot", automationSlot_);
    }
    if (clipEnvelopes_ >= 0)   elem.setAttribute("clipEnvelopes", clipEnvelopes_);
    if (secondWidth_ > 0.0)    elem.setAttribute("secondWidth", secondWidth_);
    if (scrollX_ >= 0)         elem.setAttribute("scrollX", (qlonglong) scrollX_);
}

bool SSetLaneViewAction::readXml(const QDomElement &elem, int /*version*/)
{
    laneScaleRow_    = elem.attribute("laneScaleRow", "-1").toInt();
    laneScale_       = elem.attribute("laneScale", "0").toDouble();
    toggleTakesRow_  = elem.attribute("toggleTakesRow", "-1").toInt();
    baseTrackHeight_ = elem.attribute("trackHeight", "0").toInt();
    topRow_          = elem.attribute("topRow", "-1").toInt();
    automationTrack_  = elem.attribute("automationTrack", "0");
    automationTarget_ = elem.attribute("automationTarget", "");
    automationSlot_   = elem.attribute("automationSlot", "-1").toInt();
    showAutomation_   = elem.hasAttribute("showAutomation")
                          ? elem.attribute("showAutomation").toInt() : -1;
    clipEnvelopes_    = elem.hasAttribute("clipEnvelopes")
                          ? elem.attribute("clipEnvelopes").toInt() : -1;
    secondWidth_      = elem.attribute("secondWidth", "0").toDouble();
    scrollX_          = elem.hasAttribute("scrollX")
                          ? (qlonglong) elem.attribute("scrollX").toULongLong() : -1;
    if (showAutomation_ >= 0 && automationTarget_.isEmpty()) {
        qWarning() << "SSetLaneViewAction: showAutomation needs automationTarget";
        return false;
    }
    if (laneScaleRow_ >= 0 && laneScale_ <= 0.0) {
        qWarning() << "SSetLaneViewAction::readXml: laneScaleRow needs a positive laneScale";
        return false;
    }
    return true;
}

SApplyResult SAssertLaneAlignmentAction::apply(SProject * /*project*/)
{
    SMainWindow *win = mainWindow();
    if (!win) {
        qWarning() << "SAssertLaneAlignmentAction: no main window";
        return {false, nullptr};
    }
    const QString problem = win->arrangerLaneAlignment();
    if (!problem.isEmpty()) {
        qWarning() << "assert-lane-alignment FAILED:" << problem;
        return {false, nullptr};
    }
    if (rows_ >= 0) {
        const int have = win->arrangerRowCount();
        if (have != rows_) {
            qWarning() << "assert-lane-alignment: rows" << have
                       << "but expected" << rows_;
            return {false, nullptr};
        }
    }

    // The PNG is coverage, never an oracle (design 6.4): it is the only thing
    // that proves drawAutomationLane paints at all.
    if (!grabPng_.isEmpty()) {
        if (grabPng_.contains('/') || grabPng_.contains('\\')
            || grabPng_.contains("..")) {
            qWarning() << "assert-lane-alignment: grabPng contains path"
                          " separators:" << grabPng_;
            return {false, nullptr};
        }
        SApplication &app = SApplication::app();
        if (app.testOutputDir().isEmpty() || !app.ensureOutputDirExists()) {
            qWarning() << "assert-lane-alignment FAILED: no usable test output"
                          " directory";
            return {false, nullptr};
        }
        const QString out = QDir(app.testOutputDir()).filePath(grabPng_);
        if (!win->grabArrangerLanes(out, grabWidth_, grabHeight_)) {
            qWarning() << "assert-lane-alignment FAILED: could not grab the"
                          " arranger into" << out;
            return {false, nullptr};
        }
    }
    return {true, nullptr};
}

void SAssertLaneAlignmentAction::writeXml(QDomElement &elem) const
{
    if (!grabPng_.isEmpty()) {
        elem.setAttribute("grabPng", grabPng_);
        if (grabWidth_ > 0)  elem.setAttribute("grabWidth", grabWidth_);
        if (grabHeight_ > 0) elem.setAttribute("grabHeight", grabHeight_);
    }
    if (rows_ >= 0) elem.setAttribute("rows", rows_);
}

bool SAssertLaneAlignmentAction::readXml(const QDomElement &elem, int /*version*/)
{
    grabPng_    = elem.attribute("grabPng", "");
    grabWidth_  = elem.attribute("grabWidth", "0").toInt();
    grabHeight_ = elem.attribute("grabHeight", "0").toInt();
    rows_       = elem.attribute("rows", "-1").toInt();
    return true;
}

static const bool s_reg_setlaneview = (
    SActionRegistry::instance().registerType(
        QStringLiteral("set-lane-view"),
        []{ return new SSetLaneViewAction; }
    ), true
);

static const bool s_reg_assertlanealignment = (
    SActionRegistry::instance().registerType(
        QStringLiteral("assert-lane-alignment"),
        []{ return new SAssertLaneAlignmentAction; }
    ), true
);

// --- collapse-track (proposal 39 M3a) -------------------------------------

SApplyResult SCollapseTrackAction::apply(SProject * /*project*/)
{
    SMainWindow *win = mainWindow();
    if (!win) {
        qWarning() << "SCollapseTrackAction: no main window";
        return {false, nullptr};
    }
    if (!win->setTrackCollapsed(trackPath_, collapsed_)) {
        qWarning() << "SCollapseTrackAction: no lane at" << trackPath_;
        return {false, nullptr};
    }
    return {true, nullptr};   // view state: nothing to undo
}

void SCollapseTrackAction::writeXml(QDomElement &elem) const
{
    elem.setAttribute("trackPath", trackPath_);
    elem.setAttribute("collapsed", collapsed_ ? 1 : 0);
}

bool SCollapseTrackAction::readXml(const QDomElement &elem, int /*version*/)
{
    trackPath_ = elem.attribute("trackPath", "0");
    collapsed_ = elem.attribute("collapsed", "1").toInt() != 0;
    return true;
}

static const bool s_reg_collapsetrack = (
    SActionRegistry::instance().registerType(
        QStringLiteral("collapse-track"),
        []{ return new SCollapseTrackAction; }
    ), true
);

// --- assert-lane-view (fix/track-list-polish m) ---------------------------

// Pan snapshots, by name. Same shape and lifetime as assert-envelope's: a
// plain process-global map, so a snapshot taken by one action is visible to
// every later one in the same script and nowhere else.
namespace {
QMap<QString, qlonglong> &panSnapshots()
{
    static QMap<QString, qlonglong> s;
    return s;
}
}  // namespace

SApplyResult SAssertLaneViewAction::apply(SProject * /*project*/)
{
    SMainWindow *win = mainWindow();
    if (!win) {
        qWarning() << "SAssertLaneViewAction: no main window";
        return {false, nullptr};
    }
    if (expectCollapsed_ >= 0) {
        if (trackPath_.isEmpty()) {
            qWarning() << "SAssertLaneViewAction: collapsed needs trackPath";
            return {false, nullptr};
        }
        const bool got = win->isTrackCollapsed(trackPath_);
        if (got != (expectCollapsed_ != 0)) {
            qWarning() << "assert-lane-view FAILED: trackPath" << trackPath_
                       << "collapsed=" << got << "expected"
                       << (expectCollapsed_ != 0);
            return {false, nullptr};
        }
    }
    // --- the three that joined `collapsed` on STrack (proposal 46 M3) -----
    if (expectLaneScale_ >= 0.0 || expectTakesExpanded_ >= 0
        || hasExpectAutomation_) {
        if (trackPath_.isEmpty()) {
            qWarning() << "SAssertLaneViewAction: laneScale/takesExpanded/"
                          "automation need trackPath";
            return {false, nullptr};
        }
        const QString desc = win->describeLaneView(trackPath_);
        if (desc.isEmpty()) {
            qWarning() << "assert-lane-view FAILED: no track at" << trackPath_;
            return {false, nullptr};
        }
        if (expectLaneScale_ >= 0.0) {
            const QRegularExpression re(QStringLiteral("laneScale=([-0-9.]+)"));
            const QRegularExpressionMatch m = re.match(desc);
            const double got = m.hasMatch() ? m.captured(1).toDouble() : -1.0;
            if (!m.hasMatch() || qAbs(got - expectLaneScale_) > 1e-6) {
                qWarning() << "assert-lane-view FAILED: laneScale=" << got
                           << "expected" << expectLaneScale_ << "in" << desc;
                return {false, nullptr};
            }
        }
        if (expectTakesExpanded_ >= 0) {
            const bool got = desc.contains(QStringLiteral("takesExpanded=1"));
            if (got != (expectTakesExpanded_ != 0)) {
                qWarning() << "assert-lane-view FAILED: takesExpanded=" << got
                           << "expected" << (expectTakesExpanded_ != 0)
                           << "in" << desc;
                return {false, nullptr};
            }
        }
        if (hasExpectAutomation_) {
            // `automation=` is the LAST field, so everything after it is the
            // value — including the empty string, which is a legitimate
            // expectation ("this track shows no automation lane").
            const int at = desc.indexOf(QStringLiteral("automation="));
            const QString got = at < 0
                ? QString() : desc.mid(at + 11);
            if (at < 0 || got != expectAutomation_) {
                qWarning() << "assert-lane-view FAILED: automation=" << got
                           << "expected" << expectAutomation_ << "in" << desc;
                return {false, nullptr};
            }
        }
    }
    if (expectSecondWidth_ >= 0.0 || expectScrollX_ >= 0
        || expectHScroll_ >= 0 || expectHScrollAgrees_
        || !snapshot_.isEmpty() || !compareTo_.isEmpty()
        || minScrollX_ >= 0) {
        const QString view = win->arrangerDescribeView();
        if (view.isEmpty()) {
            qWarning() << "SAssertLaneViewAction: no arranger to read"
                          " secondWidth/scrollX from";
            return {false, nullptr};
        }
        if (expectSecondWidth_ >= 0.0) {
            const QRegularExpression re(QStringLiteral("secondWidth=([-0-9.]+)"));
            const QRegularExpressionMatch m = re.match(view);
            const double got = m.hasMatch() ? m.captured(1).toDouble() : -1.0;
            if (!m.hasMatch() || qAbs(got - expectSecondWidth_) > 0.01) {
                qWarning() << "assert-lane-view FAILED: secondWidth=" << got
                           << "expected" << expectSecondWidth_ << "in" << view;
                return {false, nullptr};
            }
        }
        if (expectScrollX_ >= 0) {
            const QRegularExpression re(QStringLiteral("scrollX=([0-9]+)"));
            const QRegularExpressionMatch m = re.match(view);
            const qlonglong got = m.hasMatch()
                ? (qlonglong) m.captured(1).toULongLong() : -1;
            if (!m.hasMatch() || got != expectScrollX_) {
                qWarning() << "assert-lane-view FAILED: scrollX=" << got
                           << "expected" << expectScrollX_ << "in" << view;
                return {false, nullptr};
            }
        }
        // QBX-255: the SCROLL BAR's own value. Checked separately from
        // `scrollX` and never derived from it -- the whole point is that the
        // two can disagree, and did after every project open.
        if (expectHScroll_ >= 0) {
            const QRegularExpression re(QStringLiteral("hScroll=([0-9]+)"));
            const QRegularExpressionMatch m = re.match(view);
            const qlonglong got = m.hasMatch()
                ? (qlonglong) m.captured(1).toULongLong() : -1;
            if (!m.hasMatch() || got != expectHScroll_) {
                qWarning() << "assert-lane-view FAILED: hScroll=" << got
                           << "expected" << expectHScroll_ << "in" << view;
                return {false, nullptr};
            }
        }
        // QBX-423: bar and canvas agree, with no number named.
        if (expectHScrollAgrees_) {
            const QRegularExpressionMatch mx =
                QRegularExpression(QStringLiteral("scrollX=([0-9]+)")).match(view);
            const QRegularExpressionMatch mh =
                QRegularExpression(QStringLiteral("hScroll=([0-9]+)")).match(view);
            if (!mx.hasMatch() || !mh.hasMatch()
                || mx.captured(1) != mh.captured(1)) {
                qWarning() << "assert-lane-view FAILED: hScroll does not agree"
                              " with scrollX in" << view;
                return {false, nullptr};
            }
        }
        // --- the RELATIVE pan checks (see the header for why they exist) ---
        if (!snapshot_.isEmpty() || !compareTo_.isEmpty() || minScrollX_ >= 0) {
            const QRegularExpression re(QStringLiteral("scrollX=([0-9]+)"));
            const QRegularExpressionMatch m = re.match(view);
            if (!m.hasMatch()) {
                qWarning() << "assert-lane-view FAILED: no scrollX in" << view;
                return {false, nullptr};
            }
            const qlonglong got = (qlonglong) m.captured(1).toULongLong();
            if (minScrollX_ >= 0 && got < minScrollX_) {
                qWarning() << "assert-lane-view FAILED: scrollX=" << got
                           << "expected at least" << minScrollX_ << "in" << view;
                return {false, nullptr};
            }
            if (!compareTo_.isEmpty()) {
                if (!panSnapshots().contains(compareTo_)) {
                    qWarning() << "assert-lane-view FAILED: no snapshot named"
                               << compareTo_ << "(take one with snapshot= first)";
                    return {false, nullptr};
                }
                const qlonglong was = panSnapshots()[compareTo_];
                if (got != was) {
                    qWarning() << "assert-lane-view FAILED: scrollX=" << got
                               << "differs from snapshot" << compareTo_
                               << "=" << was;
                    return {false, nullptr};
                }
                qDebug() << "assert-lane-view: scrollX" << got
                         << "matches snapshot" << compareTo_;
            }
            if (!snapshot_.isEmpty()) {
                panSnapshots()[snapshot_] = got;
                qDebug() << "assert-lane-view: snapshot" << snapshot_
                         << "= scrollX" << got;
            }
        }
    }
    return {true, nullptr};
}

void SAssertLaneViewAction::writeXml(QDomElement &elem) const
{
    if (!trackPath_.isEmpty()) elem.setAttribute("trackPath", trackPath_);
    if (expectCollapsed_ >= 0) elem.setAttribute("collapsed", expectCollapsed_);
    if (expectLaneScale_ >= 0.0) elem.setAttribute("laneScale", expectLaneScale_);
    if (expectTakesExpanded_ >= 0)
        elem.setAttribute("takesExpanded", expectTakesExpanded_);
    if (hasExpectAutomation_) elem.setAttribute("automation", expectAutomation_);
    if (expectSecondWidth_ >= 0.0)
        elem.setAttribute("secondWidth", expectSecondWidth_);
    if (expectScrollX_ >= 0)
        elem.setAttribute("scrollX", (qlonglong) expectScrollX_);
    if (expectHScroll_ >= 0)
        elem.setAttribute("hScroll", (qlonglong) expectHScroll_);
    if (expectHScrollAgrees_) elem.setAttribute("hScrollAgrees", 1);
    if (!snapshot_.isEmpty())  elem.setAttribute("snapshot", snapshot_);
    if (!compareTo_.isEmpty()) elem.setAttribute("compareTo", compareTo_);
    if (minScrollX_ >= 0)      elem.setAttribute("minScrollX", (qlonglong) minScrollX_);
}

bool SAssertLaneViewAction::readXml(const QDomElement &elem, int /*version*/)
{
    trackPath_ = elem.attribute("trackPath", "");
    expectCollapsed_ = elem.hasAttribute("collapsed")
        ? elem.attribute("collapsed").toInt() : -1;
    expectSecondWidth_ = elem.hasAttribute("secondWidth")
        ? elem.attribute("secondWidth").toDouble() : -1.0;
    expectScrollX_ = elem.hasAttribute("scrollX")
        ? (qlonglong) elem.attribute("scrollX").toULongLong() : -1;
    expectHScroll_ = elem.hasAttribute("hScroll")
        ? (qlonglong) elem.attribute("hScroll").toULongLong() : -1;
    expectHScrollAgrees_ = elem.attribute("hScrollAgrees", "0").toInt() != 0;
    expectLaneScale_ = elem.hasAttribute("laneScale")
        ? elem.attribute("laneScale").toDouble() : -1.0;
    expectTakesExpanded_ = elem.hasAttribute("takesExpanded")
        ? elem.attribute("takesExpanded").toInt() : -1;
    hasExpectAutomation_ = elem.hasAttribute("automation");
    expectAutomation_    = elem.attribute("automation");
    snapshot_   = elem.attribute("snapshot");
    compareTo_  = elem.attribute("compareTo");
    minScrollX_ = elem.attribute("minScrollX", "-1").toLongLong();
    return true;
}

static const bool s_reg_assertlaneview = (
    SActionRegistry::instance().registerType(
        QStringLiteral("assert-lane-view"),
        []{ return new SAssertLaneViewAction; }
    ), true
);

// --- assert-scroll-range (fix/track-list-polish l) -------------------------

SApplyResult SAssertScrollRangeAction::apply(SProject * /*project*/)
{
    SMainWindow *win = mainWindow();
    if (!win) {
        qWarning() << "SAssertScrollRangeAction: no main window";
        return {false, nullptr};
    }
    const QString desc = win->arrangerDescribeScrollRange();
    if (desc.isEmpty()) {
        qWarning() << "SAssertScrollRangeAction: no arranger, or no rows,"
                      " to describe";
        return {false, nullptr};
    }
    if (!expectFullyVisible_.isEmpty()) {
        const bool want = expectFullyVisible_ == QStringLiteral("true");
        const bool got = desc.contains(QStringLiteral("fullyVisible=true"));
        if (got != want) {
            qWarning() << "assert-scroll-range FAILED: expected fullyVisible="
                       << want << "got" << desc;
            return {false, nullptr};
        }
    }
    if (expectMaxAtLeast_ >= 0 || expectMaxAtMost_ >= 0) {
        const QRegularExpression re(QStringLiteral("maxScroll=(-?[0-9]+)"));
        const QRegularExpressionMatch m = re.match(desc);
        const int got = m.hasMatch() ? m.captured(1).toInt() : -1;
        if (expectMaxAtLeast_ >= 0 && got < expectMaxAtLeast_) {
            qWarning() << "assert-scroll-range FAILED: maxScroll=" << got
                       << "expected >=" << expectMaxAtLeast_ << "in" << desc;
            return {false, nullptr};
        }
        if (expectMaxAtMost_ >= 0 && got > expectMaxAtMost_) {
            qWarning() << "assert-scroll-range FAILED: maxScroll=" << got
                       << "expected <=" << expectMaxAtMost_ << "in" << desc;
            return {false, nullptr};
        }
    }
    return {true, nullptr};
}

void SAssertScrollRangeAction::writeXml(QDomElement &elem) const
{
    if (!expectFullyVisible_.isEmpty())
        elem.setAttribute("expectFullyVisible", expectFullyVisible_);
    if (expectMaxAtLeast_ >= 0)
        elem.setAttribute("expectMaxAtLeast", expectMaxAtLeast_);
    if (expectMaxAtMost_ >= 0)
        elem.setAttribute("expectMaxAtMost", expectMaxAtMost_);
}

bool SAssertScrollRangeAction::readXml(const QDomElement &elem, int /*version*/)
{
    expectFullyVisible_ = elem.attribute("expectFullyVisible", "");
    expectMaxAtLeast_ = elem.hasAttribute("expectMaxAtLeast")
        ? elem.attribute("expectMaxAtLeast").toInt() : -1;
    expectMaxAtMost_ = elem.hasAttribute("expectMaxAtMost")
        ? elem.attribute("expectMaxAtMost").toInt() : -1;
    return true;
}

static const bool s_reg_assertscrollrange = (
    SActionRegistry::instance().registerType(
        QStringLiteral("assert-scroll-range"),
        []{ return new SAssertScrollRangeAction; }
    ), true
);
