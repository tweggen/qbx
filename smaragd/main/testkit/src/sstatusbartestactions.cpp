#include "app/testkit/sstatusbartestactions.h"

#include "app/actions/sactionhistory.h"
#include "app/actions/sactionregistry.h"
#include "app/shell/sapplication.h"
#include "app/shell/smainwindow.h"

#include <QApplication>
#include <QDebug>
#include <QDomElement>

namespace {

SMainWindow *mainWindow()
{
    for (QWidget *w : QApplication::topLevelWidgets()) {
        if (SMainWindow *win = qobject_cast<SMainWindow *>(w)) return win;
    }
    return nullptr;
}

}  // namespace

// ------------------------------------------------------- assert-status-bar

QStringList SAssertStatusBarAction::knownAttributes() const
{
    return {QStringLiteral("contains"), QStringLiteral("absent")};
}

SApplyResult SAssertStatusBarAction::apply(SProject * /*project*/)
{
    SMainWindow *win = mainWindow();
    if (!win) {
        qWarning() << "assert-status-bar: no main window";
        return {false, nullptr};
    }
    const QString got = win->describeStatusBar();
    if (!contains_.isEmpty() && !got.contains(contains_)) {
        qWarning().noquote() << "assert-status-bar FAILED: status bar reports"
                             << ("\"" + got + "\"") << "which lacks"
                             << ("\"" + contains_ + "\"");
        return {false, nullptr};
    }
    if (!absent_.isEmpty() && got.contains(absent_)) {
        qWarning().noquote() << "assert-status-bar FAILED: status bar reports"
                             << ("\"" + got + "\"") << "which contains"
                             << ("\"" + absent_ + "\"");
        return {false, nullptr};
    }
    qDebug().noquote() << "assert-status-bar: OK -" << ("\"" + got + "\"");
    return {true, nullptr};
}

void SAssertStatusBarAction::writeXml(QDomElement &elem) const
{
    if (!contains_.isEmpty()) elem.setAttribute("contains", contains_);
    if (!absent_.isEmpty())   elem.setAttribute("absent", absent_);
}

bool SAssertStatusBarAction::readXml(const QDomElement &elem, int /*version*/)
{
    contains_ = elem.attribute("contains");
    absent_   = elem.attribute("absent");
    return true;
}

static const bool s_reg_assertstatusbar = (
    SActionRegistry::instance().registerType(
        QStringLiteral("assert-status-bar"),
        []{ return new SAssertStatusBarAction; }
    ), true
);

// ------------------------------------------------------ assert-last-refusal

QStringList SAssertLastRefusalAction::knownAttributes() const
{
    return {QStringLiteral("none"), QStringLiteral("verb"),
            QStringLiteral("reason"), QStringLiteral("shown"),
            QStringLiteral("announced")};
}

SApplyResult SAssertLastRefusalAction::apply(SProject * /*project*/)
{
    // NEVER BLOCKING, checked first and unconditionally: a refusal surface
    // that opened a modal would hang a --test-case run, and if the run got
    // here anyway (a nested event loop), the modal is still up.
    if (QWidget *modal = QApplication::activeModalWidget()) {
        qWarning().noquote() << "assert-last-refusal FAILED: a modal widget is"
                             << "active (" + QString::fromLatin1(
                                    modal->metaObject()->className()) + ")"
                             << "- a refusal must never block";
        return {false, nullptr};
    }
    SActionHistory *hist = SApplication::app().actionHistory();
    if (!hist) {
        qWarning() << "assert-last-refusal: no action history";
        return {false, nullptr};
    }
    // A COPY: this action's own refusal, should it fail, overwrites the
    // record -- and the case has failed by then anyway.
    const SActionHistory::Refusal r = hist->lastRefusal();
    const QString desc = QStringLiteral("verb=%1|reason=%2|serial=%3|announced=%4")
                             .arg(r.verb, r.reason).arg(r.serial)
                             .arg(r.announced ? 1 : 0);

    if (none_) {
        if (r.serial != 0) {
            qWarning().noquote() << "assert-last-refusal FAILED: expected no"
                                 << "refusal, got" << ("\"" + desc + "\"");
            return {false, nullptr};
        }
        qDebug() << "assert-last-refusal: OK - none";
        return {true, nullptr};
    }
    if (r.serial == 0) {
        qWarning() << "assert-last-refusal FAILED: no refusal since the last"
                      " assert-last-refusal";
        return {false, nullptr};
    }
    if (hasVerb_ && r.verb != verb_) {
        qWarning().noquote() << "assert-last-refusal FAILED: verb want"
                             << ("\"" + verb_ + "\"") << "got" << ("\"" + desc + "\"");
        return {false, nullptr};
    }
    if (hasReason_ && r.reason != reason_) {
        qWarning().noquote() << "assert-last-refusal FAILED: reason want"
                             << ("\"" + reason_ + "\"") << "got" << ("\"" + desc + "\"");
        return {false, nullptr};
    }

    if (shown_ >= 0 || announced_ >= 0) {
        SMainWindow *win = mainWindow();
        if (!win) {
            qWarning() << "assert-last-refusal: no main window";
            return {false, nullptr};
        }
        // What the WINDOW did and what its status bar HOLDS -- never the
        // history's own idea of it (r.announced is only in the description).
        const bool announced = win->refusalShownSerial() == r.serial;
        const QString msg = win->statusMessage();
        const QString want = SActionHistory::refusalMessage(r.reason);
        const bool shown = (msg == want);
        if (announced_ >= 0 && announced != (announced_ == 1)) {
            qWarning().noquote() << "assert-last-refusal FAILED: announced want"
                                 << announced_ << "got" << (announced ? 1 : 0)
                                 << "(window serial" << win->refusalShownSerial()
                                 << ")" << ("\"" + desc + "\"");
            return {false, nullptr};
        }
        if (shown_ >= 0 && shown != (shown_ == 1)) {
            qWarning().noquote() << "assert-last-refusal FAILED: shown want"
                                 << shown_ << "- the status bar reads"
                                 << ("\"" + msg + "\"") << "and the refusal's"
                                 << "message is" << ("\"" + want + "\"")
                                 << ("\"" + desc + "\"");
            return {false, nullptr};
        }
    }

    qDebug().noquote() << "assert-last-refusal: OK -" << ("\"" + desc + "\"");
    hist->clearLastRefusal();
    return {true, nullptr};
}

void SAssertLastRefusalAction::writeXml(QDomElement &elem) const
{
    if (none_)      elem.setAttribute("none", "1");
    if (hasVerb_)   elem.setAttribute("verb", verb_);
    if (hasReason_) elem.setAttribute("reason", reason_);
    if (shown_ >= 0)     elem.setAttribute("shown", QString::number(shown_));
    if (announced_ >= 0) elem.setAttribute("announced", QString::number(announced_));
}

bool SAssertLastRefusalAction::readXml(const QDomElement &elem, int /*version*/)
{
    none_      = elem.attribute("none") == QLatin1String("1");
    hasVerb_   = elem.hasAttribute("verb");
    verb_      = elem.attribute("verb");
    hasReason_ = elem.hasAttribute("reason");
    reason_    = elem.attribute("reason");
    shown_     = elem.hasAttribute("shown")
                     ? (elem.attribute("shown") == QLatin1String("1") ? 1 : 0) : -1;
    announced_ = elem.hasAttribute("announced")
                     ? (elem.attribute("announced") == QLatin1String("1") ? 1 : 0) : -1;
    return true;
}

static const bool s_reg_assertlastrefusal = (
    SActionRegistry::instance().registerType(
        QStringLiteral("assert-last-refusal"),
        []{ return new SAssertLastRefusalAction; }
    ), true
);

// ---------------------------------------------------- click-solo-indicator

QStringList SClickSoloIndicatorAction::knownAttributes() const
{
    return {};
}

SApplyResult SClickSoloIndicatorAction::apply(SProject * /*project*/)
{
    SMainWindow *win = mainWindow();
    if (!win) {
        qWarning() << "click-solo-indicator: no main window";
        return {false, nullptr};
    }
    // REJECTS when the command is disabled -- see the header. The clear
    // itself goes on the real undo stack as its own macro, so this action
    // carries no inverse of its own: a `undo` here would undo the clear,
    // which is what a case wants, and an inverse here would undo it twice.
    if (!win->clickSoloIndicator()) {
        qWarning() << "click-solo-indicator: the command is disabled "
                      "(no solo is in force)";
        return {false, nullptr};
    }
    return {true, nullptr};
}

void SClickSoloIndicatorAction::writeXml(QDomElement & /*elem*/) const
{
}

bool SClickSoloIndicatorAction::readXml(const QDomElement & /*elem*/, int /*version*/)
{
    return true;
}

static const bool s_reg_clicksoloindicator = (
    SActionRegistry::instance().registerType(
        QStringLiteral("click-solo-indicator"),
        []{ return new SClickSoloIndicatorAction; }
    ), true
);

// ----------------------------------------------------- click-arm-indicator

QStringList SClickArmIndicatorAction::knownAttributes() const
{
    return {};
}

SApplyResult SClickArmIndicatorAction::apply(SProject * /*project*/)
{
    SMainWindow *win = mainWindow();
    if (!win) {
        qWarning() << "click-arm-indicator: no main window";
        return {false, nullptr};
    }
    // REJECTS when the command is disabled, for the reason the header gives
    // under click-solo-indicator: the refusal has to be the seam's, or the
    // assertion "the badge does nothing when nothing is armed" would hold
    // over a build that greys nothing.
    if (!win->clickArmIndicator()) {
        qWarning() << "click-arm-indicator: the command is disabled "
                      "(nothing is armed)";
        return {false, nullptr};
    }
    return {true, nullptr};
}

void SClickArmIndicatorAction::writeXml(QDomElement & /*elem*/) const
{
}

bool SClickArmIndicatorAction::readXml(const QDomElement & /*elem*/, int /*version*/)
{
    return true;
}

static const bool s_reg_clickarmindicator = (
    SActionRegistry::instance().registerType(
        QStringLiteral("click-arm-indicator"),
        []{ return new SClickArmIndicatorAction; }
    ), true
);
