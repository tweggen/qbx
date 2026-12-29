#include "app/testkit/sactionrunner.h"
#include "app/testkit/sactionscript.h"
#include "app/testkit/sassertlogaction.h"
#include "app/actions/saction.h"
#include "app/shell/sapplication.h"
#include "app/model/sproject.h"
#include "app/actions/sactionhistory.h"
#include "app/objects/mixer/sstdmixer.h"
#include "app/objects/track/strack.h"
#include "app/model/slink.h"
#include "app/model/splacements.h"
#include "tw/graph/tw_freeze_context.h"
#include "tw/playback/twlivepump.h"
#include <QCoreApplication>
#include <QDomDocument>
#include <QFile>
#include <QDir>
#include <QUndoStack>
#include <QTextStream>

namespace {

// A root's name as a reader should see it: the master's name is the EMPTY
// string everywhere in the path scheme, which is unreadable in a failure.
QString rootLabel(const QString &name)
{
    return name.isEmpty() ? QStringLiteral("<master>") : name;
}

// EVERY ROOT'S TRACK COUNT, keyed by root name (empty = the master).
//
// Assets are deliberately absent: a fragment is a path container but never a
// lane (proposal 41 D3), so it has no tracks to count and dynamic_cast filters
// it out in any case. Arrangements are what carry lanes besides the master.
QMap<QString, int> trackCountsByRoot(SProject *project)
{
    QMap<QString, int> out;
    if (!project) return out;
    QList<QString> names;
    names << QString();                      // the master, spelled as it always is
    names += project->arrangementNames();    // already sorted
    for (const QString &name : names) {
        SObject *root = splacements::rootNamed(project, name);
        if (SStdMixer *mixer = dynamic_cast<SStdMixer *>(root))
            out.insert(name, mixer->getNTracks());
    }
    return out;
}

QString describeCounts(const QMap<QString, int> &m)
{
    QStringList parts;
    for (auto it = m.constBegin(); it != m.constEnd(); ++it)
        parts << QStringLiteral("%1=%2").arg(rootLabel(it.key())).arg(it.value());
    return parts.join(QLatin1Char(','));
}

}  // namespace

SActionRunner::Result SActionRunner::run(SActionScript &script, SApplication &app,
                                         bool teardownProject)
{
    Result result;
    result.passed = true;

    // Step 1: Set up project (new or load).
    // Phase 1: only "new" is supported; loading deferred to Phase 1b.
    SProject *project = new SProject();
    if (!project) {
        result.passed = false;
        result.failures.append("Failed to create project");
        return result;
    }

    // Resolve the script's relative sample paths against the .qxa's directory,
    // not the process working directory (proposal 19 Phase 0).
    project->setSampleBaseDir(script.baseDir());

    // Initialize with a root mixer (standard for new projects).
    project->setRootComponent(new SStdMixer(project));

    app.setCurrentProject(project);
    app.rewireSpeaker();

    // Step 2: Execute each action in sequence.
    const auto &actionsMeta = script.actionsMeta();
    const auto &actions = script.actions();

    for (int i = 0; i < actions.size(); ++i) {
        SAction *action = actions[i];
        bool expectReject = (i < actionsMeta.size()) ? actionsMeta[i].expectReject : false;
        int nestedRejects = (i < actionsMeta.size()) ? actionsMeta[i].nestedRejects : 0;
        QString actionName = action->name();

        // Submit via the normal action history path.
        // This ensures coalescing, undo stack, and Phase 2 draining are all exercised.
        // Note: submitAction takes ownership; actions in the script are consumed.
        int rejectedBefore = app.actionHistory() ? app.actionHistory()->rejectedCount() : 0;

        // Move assert-log's window to here, so an assertion reads what the
        // action right before it logged rather than the whole run (an
        // assert-log does not move it — see SAssertLogAction::beginAction).
        SAssertLogAction::beginAction(actionName);

        app.submitAction(action);

        // Pump the event loop to drain Qt events and allow UI updates.
        QCoreApplication::processEvents();

        // THE PROJECT IS RE-READ, not remembered: `close-project` deletes the
        // one this run built and installs a fresh one (on the processEvents()
        // just above). Every later use of `project` here - the assertions, the
        // undo check, the teardown's delete - would otherwise be a freed
        // pointer.
        project = app.getCurrentProject();

        // Drain the engine queue (Phase 2 API).
        // Phase 1 note: This is a placeholder. In Phase 2, we'll have the actual
        // async draining mechanism. For now, assume synchronous.
        // app.actionHistory()->waitForEngineQueue();  // TODO: implement in Phase 2

        // Phase 4: expectReject handling. The drain is synchronous, so the
        // history's rejection counter tells us whether THIS action failed.
        // A failed action (e.g. assert-audio-energy out of range) fails the
        // test unless the script marked it expectReject; an expectReject
        // action that unexpectedly succeeds fails the test too.
        const int rejectedNow = app.actionHistory()
            ? app.actionHistory()->rejectedCount() : rejectedBefore;
        const int rejectedHere = rejectedNow - rejectedBefore;

        // AN ACTION WHOSE INTERNALS REFUSE ON PURPOSE (plan 53 B6, QBX-164).
        // The counter cannot tell this action's own outcome from that of
        // anything it submitted while applying, so a verb with a legitimate
        // internal refusal reads as broken -- `record-stop` commits a pass, and
        // a lane whose planner refuses it makes `record-stop` look failed.
        //
        // `nestedRejects="N"` declares exactly how many refusals belong to the
        // internals. EXACT, not a flag: the action itself failing would make
        // the count N+1 and still fail the case, which `expectReject` would
        // not. See ActionMeta::nestedRejects for why this is a narrow
        // instrument rather than the real fix.
        if (nestedRejects > 0 && !expectReject) {
            if (rejectedHere == nestedRejects) {
                result.actionsApplied++;
            } else {
                result.passed = false;
                result.failures.append(
                    QString("Action %1 (#%2) expected %3 nested rejection(s) "
                            "but saw %4")
                        .arg(actionName).arg(i + 1)
                        .arg(nestedRejects).arg(rejectedHere));
            }
            continue;   // the loop body ends here; nothing to unwind
        }

        bool wasRejected = rejectedHere > 0;
        if (wasRejected) {
            result.actionsRejected++;
            if (!expectReject) {
                result.passed = false;
                result.failures.append(QString("Action %1 (#%2) failed to apply")
                    .arg(actionName).arg(i + 1));
            }
        } else {
            result.actionsApplied++;
            if (expectReject) {
                result.passed = false;
                result.failures.append(QString("Action %1 (#%2) applied but expectReject was set")
                    .arg(actionName).arg(i + 1));
            }
        }
    }

    // Every action just handed to app.submitAction() is now owned elsewhere
    // (SActionHistory::submit()/onApplied_()/onRejected_() deletes each one
    // exactly once, one way or another -- see SActionScript::releaseActions()'s
    // doc comment). Forget them here so ~SActionScript() does not ALSO delete
    // them: a double-free that --test-case never reaches (main.cpp std::exit()s
    // before the script local goes out of scope there) but --run-actions does,
    // on every run, the moment the script finishes.
    script.releaseActions();

    // Step 3: Evaluate assertions (Phase 2).
    if (!script.assertions().isEmpty()) {
        if (!evaluateAssertions_(script, project, result.failures)) {
            result.passed = false;
            result.assertionsFailed = result.failures.size();
        }
    }

    // Step 4: Verify undo/redo (Phase 3).
    if (script.verifyUndo()) {
        if (!verifyUndo_(project, app, result.failures)) {
            result.passed = false;
        }
    }

    // Step 5: Collect artifacts from output directory (Phase 2).
    // Enumerate any files in the test output directory to report artifacts generated
    // during test execution (screenshots, renders, etc.).
    QString outputDir = app.testOutputDir();
    if (!outputDir.isEmpty()) {
        QDir dir(outputDir);
        QStringList files = dir.entryList(QDir::Files);
        for (const QString &filename : files) {
            // Report relative path for clarity; absolute paths can be reconstructed.
            result.artifacts.append(filename);
        }
    }

    // Note: unexpected rejections already set passed=false per-action above;
    // expectReject'd rejections count in actionsRejected but are not failures.
    result.passed = result.passed && (result.assertionsFailed == 0);

    // Step 6: ORDERLY teardown (proposal 27 M2 root-cause fix) — but ONLY for
    // a caller that is done with the project the instant the script ends
    // (--test-case). The project was leaked here, so its CaptureRevalidator
    // workers outlived main() and ran into static destruction — any engine
    // static they touched in that window (the sidecar store deterministically;
    // logging/pools before it, intermittently: the long-standing "teardown
    // segfault after PASS" family) was already destroyed. Deleting the project
    // joins every worker before return, exactly like the production
    // File→Close path. Detach it from the app first so nothing dangles at the
    // app layer, and pump once so queued worker→UI invokes
    // (notifyCaptureRevalidated) deliver to a live object instead of being
    // purged mid-flight.
    //
    // A `--run-actions` caller (teardownProject == false) is NOT done: the
    // script's whole point there is to leave a project on screen, and tearing
    // it down here would cancel whatever the script kicked off (e.g. a bounce
    // RenderSession) out from under it the moment the last action returns.
    // The project stays the app's current project and main.cpp rides
    // SMainWindow's ordinary project-close path (closeEvent -> closeProject())
    // for its eventual, equally orderly teardown.
    if (teardownProject) {
        project = app.getCurrentProject();
        app.setCurrentProject(nullptr);
        app.rewireSpeaker();
        QCoreApplication::processEvents();
        delete project;
    }

    // Step 7: NOTHING MAIN-THREAD-ONLY RAN ON A WORKER (QBX-420). A process-
    // wide invariant, so it is asked of EVERY case rather than of the few that
    // were written about it: the comp column is rebuilt from the model on the
    // main thread only (`STakeStack::publishCompColumn`), and a worker that
    // reaches that rebuild, or writes the column by any other route, is
    // counted -- which no assertion inside
    // a case could see, because the render it happened in still sounds right
    // almost every time. Asked AFTER the teardown above, which joins the
    // workers, so a late page cannot slip past it.
    const std::uint64_t offMain = twRtThreadGuard::mainThreadRefusals();
    if (offMain > 0) {
        result.passed = false;
        result.failures.append(
            QString("%1 main-thread-only call(s) ran off the main thread "
                    "(twRtThreadGuard::mainThreadRefusals; the log names the "
                    "first)").arg((qulonglong) offMain));
    }

    // Step 8: THE LIVE LANE'S OWNER TABLE AGREED WITH THE MASKS (QBX-499,
    // plan 61 M1, playback inv. 38). The table runs in shadow mode: the
    // masks decide, the table mirrors every transfer, and every pump wake
    // compares the two. A process-wide invariant like Step 7's, asked of
    // every case so that every live_* case gates it; after the teardown,
    // which stops the pump.
    const std::uint64_t shadow = LiveGraphPump::ownerShadowDisagreementsTotal();
    const std::uint64_t idDups = LiveGraphPump::ownerIdentityDuplicatesTotal();
    if (shadow > 0 || idDups > 0) {
        result.passed = false;
        result.failures.append(
            QString("the live pump's owner table disagreed with the masks %1 time(s), "
                    "and %2 adopted plan(s) held a duplicate track identity "
                    "(LiveGraphPump::ownerShadowDisagreementsTotal; the log names "
                    "the first)").arg((qulonglong) shadow).arg((qulonglong) idDups));
    }

    return result;
}

bool SActionRunner::evaluateAssertions_(const SActionScript &script, SProject *project,
                                        QStringList &failures) const
{
    bool allPass = true;

    for (const SActionScript::Assertion &assertion : script.assertions()) {
        bool pass = false;

        if (assertion.kind == "assert-track-count") {
            pass = assertTrackCount_(assertion, project, failures);
        } else if (assertion.kind == "assert-project-matches") {
            pass = assertProjectMatches_(assertion, project, failures);
        } else {
            failures.append(QString("Unknown assertion: %1").arg(assertion.kind));
            pass = false;
        }

        allPass = allPass && pass;
    }

    return allPass;
}

bool SActionRunner::assertTrackCount_(const SActionScript::Assertion &a, SProject *project,
                                      QStringList &failures) const
{
    if (!project) {
        failures.append("assert-track-count: no project");
        return false;
    }

    // WHICH ROOT (QBX-246). An absent `root=` is the master, exactly as every
    // action verb reads an absent pathRoot, and `root="Drums"` counts that
    // arrangement's tracks.
    //
    // This is the trailing <assertions> block EVERY case ends with, and it
    // could only ever see the master -- so a case that built an arrangement
    // and broke it still reported the master's unchanged count as correct.
    // A gate that cannot see the arrangement cannot fail for the arrangement,
    // which is why QBX-230..234 each had to be found by a human clicking.
    const QString rootName = a.args.value("root");
    SObject *root = splacements::rootNamed(project, rootName);
    SStdMixer *mixer = dynamic_cast<SStdMixer*>(root);
    if (!mixer) {
        // NAMING THE ROOT MATTERS HERE: rootNamed() fails CLOSED on a name it
        // does not know rather than falling back to the master, so this is also
        // the message a mistyped arrangement produces.
        failures.append(QString("assert-track-count: no mixer root named '%1'")
            .arg(rootName.isEmpty() ? QStringLiteral("<master>") : rootName));
        return false;
    }

    int actual = mixer->getNTracks();
    int expected = a.args.value("equals", "-1").toInt();

    if (actual != expected) {
        failures.append(QString("assert-track-count: expected %1, got %2")
            .arg(expected).arg(actual));
        return false;
    }

    return true;
}

bool SActionRunner::assertProjectMatches_(const SActionScript::Assertion &a, SProject *project,
                                          QStringList &failures) const
{
    if (!project) {
        failures.append("assert-project-matches: no project");
        return false;
    }

    QString goldenFile = a.args.value("file", "");
    if (goldenFile.isEmpty()) {
        failures.append("assert-project-matches: no 'file' attribute");
        return false;
    }

    // Serialize the current project to a string.
    QString actualState;
    {
        QTextStream stream(&actualState);
        project->serialize(stream);
    }

    // Load the golden file.
    QFile file(goldenFile);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        failures.append(QString("assert-project-matches: cannot open %1").arg(goldenFile));
        return false;
    }

    QString expectedState = QString::fromUtf8(file.readAll());
    file.close();

    // Compare as text (both should be serialized project state).
    if (actualState.trimmed() != expectedState.trimmed()) {
        failures.append(QString("assert-project-matches: current state does not match %1")
            .arg(goldenFile));
        return false;
    }

    return true;
}

bool SActionRunner::verifyUndo_(SProject *project, SApplication &app, QStringList &failures) const
{
    if (!project) {
        failures.append("verify-undo: no project");
        return false;
    }

    // THE FINAL STATE OF EVERY ROOT, not of the master alone (QBX-246). This
    // read the master's count only, so a case that built tracks inside an
    // arrangement and undid them badly still passed: the master's count had
    // not moved, and nothing else was looked at.
    const QMap<QString, int> finalCounts = trackCountsByRoot(project);
    if (finalCounts.isEmpty()) {
        failures.append("verify-undo: no root is a mixer");
        return false;
    }

    // Undo all actions: repeatedly call undo() until the undo stack is empty.
    // Each undo() removes one action from the undo stack and redoes its inverse.
    SActionHistory *history = app.actionHistory();
    if (!history) {
        failures.append("verify-undo: no action history");
        return false;
    }

    int undoCount = 0;
    while (history->undoStack()->canUndo()) {
        history->undo();
        QCoreApplication::processEvents();
        undoCount++;
    }

    // Back to the initial state: EVERY root that still exists is empty.
    //
    // It walks what is there now rather than the names captured above, because
    // a root the case CREATED is legitimately gone by this point -- undoing an
    // arrangement's creation unregisters it. The zero is the pre-existing
    // assumption that a case starts from an empty project; QBX-246 widened
    // which roots it is asked of, not what it asserts.
    const QMap<QString, int> afterUndo = trackCountsByRoot(project);
    for (auto it = afterUndo.constBegin(); it != afterUndo.constEnd(); ++it) {
        if (it.value() != 0) {
            failures.append(QString("verify-undo: after undo, root %1 has %2 track(s), "
                                    "expected 0 (every root: %3)")
                .arg(rootLabel(it.key())).arg(it.value())
                .arg(describeCounts(afterUndo)));
            return false;
        }
    }

    // Redo all actions: repeatedly call redo() to get back to the final state.
    int redoCount = 0;
    while (history->undoStack()->canRedo()) {
        history->redo();
        QCoreApplication::processEvents();
        redoCount++;
    }

    // Back to the final state, root for root. Comparing the whole MAP rather
    // than looping the final names also catches a root that failed to come
    // BACK at all -- a missing key, which a per-root count check reads as
    // nothing to compare.
    const QMap<QString, int> afterRedo = trackCountsByRoot(project);
    if (afterRedo != finalCounts) {
        failures.append(QString("verify-undo: after redo the roots read %1, expected %2")
            .arg(describeCounts(afterRedo)).arg(describeCounts(finalCounts)));
        return false;
    }

    // Verify undo/redo counts match.
    if (undoCount != redoCount) {
        failures.append(QString("verify-undo: undo count %1 != redo count %2")
            .arg(undoCount).arg(redoCount));
        return false;
    }

    return true;
}
