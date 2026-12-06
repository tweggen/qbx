#ifndef _SUNUSEDRECORDINGSVIEW_H_
#define _SUNUSEDRECORDINGSVIEW_H_

#include <QStringList>
#include <QWidget>

class QLabel;
class QListWidget;
class QPushButton;

/**
 * THE "UNUSED FILES" DOCK (plan 53 §6.3, P6; widened by QBX-374) — read-only.
 *
 * NAMED "Unused files" SINCE QBX-374 (shell CONTRACT inv. 90), and it lists
 * TWO GROUPS, one heading each: "Recordings" (what follows below: the
 * recording scan and the session's skipped lanes) and "Media folder" (files
 * below `<project>/media/` nothing in the project references, which is where
 * an undone import's copies stay: sunusedfiles::scanMedia). Both come from
 * ONE call, sunusedfiles::scan(), which is also what `assert-unused-files`
 * reads, so a file is listed once. The class keeps its name and the dock its
 * objectName (`dock_unused_recordings`, the key `ui/windowState` places it
 * by): renaming either would only lose a user's dock placement.
 *
 * This is where X7 ends. Three things can leave a capture file with nothing
 * playing it: a lane REFUSED the pass (§5.4, which QBX-164 made reportable), the
 * backend never wrote the file, or the user simply UNDID the take. In every
 * case the audio is on disk and, until this dock, the user's only notice was a
 * `qWarning` nobody reads — their take appeared to have evaporated.
 *
 * TWO SOURCES, AND THEY ARE DIFFERENT QUESTIONS:
 *
 *  - `srecfiles::scanUnused( project )` — what the project holds that nothing
 *    places, asked fresh every time the list is built. A question about NOW,
 *    so an undo that puts a take back takes its file off the list.
 *  - THE SESSION'S SKIPPED LANES, accumulated here as they are reported. The
 *    recorder's own `skippedLanes()` is reset at the start of every pass (its
 *    header says so), and what a user wants is everything this session lost,
 *    not just the last press. Accumulating in the VIEW rather than widening
 *    the recorder is deliberate: "what have I been told so far" is view state,
 *    and the recorder has no business growing a session-lifetime list for a
 *    dock to read.
 *
 * IT HOLDS NO POINTER INTO THE PROJECT — only strings — so unlike the mixer
 * pane (shell/CONTRACT.md inv. 61) it needs no entry on
 * `destroyDocksToolbars()`'s detach list: there is nothing here to dereference
 * after `closeProject()` deletes the project. That is a property worth stating
 * rather than discovering, because the obvious implementation (keep the
 * `SExternFile *` you found, so the row can act on it) would have exactly the
 * crash inv. 61 records.
 *
 * READ-ONLY, and that is §6.3's design rather than a shortcut: the list is
 * "the same scan without the removal", and the removal is `cleanup-takes`. A
 * dock that could bin a file would be a second route to a destructive
 * operation, with its own confirmation to get wrong.
 *
 * IT IS STILL READ-ONLY SINCE QBX-195, and the "Clean up takes..." button is
 * not an exception to that rule but an application of it. The button REMOVES
 * NOTHING: it emits `cleanupRequested()`, and the shell runs the same gesture
 * the Edit menu runs -- one route, one confirmation, one undo step. What the
 * paragraph above forbids is a second destructive path with its own
 * confirmation to get wrong, and the button is the opposite of that. It is
 * here because this dock is where the user is looking when they want the
 * sweep: reading a list of recordings nothing plays and then having to go
 * find a menu is the gap QBX-195 was filed about.
 */
class SUnusedRecordingsView : public QWidget
{
    Q_OBJECT
public:
    explicit SUnusedRecordingsView( QWidget *parent = nullptr );

public slots:
    /** Re-run the scan and repopulate. Cheap, idempotent, and safe with no
     *  project (it then lists only what the session reported). */
    void refresh();

    /**
     * Record what a pass lost, from `SApplication::recordingLanesSkipped`.
     *
     * It pulls the full list off the recorder at that moment rather than
     * trusting the signal's two arguments: the signal carries a COUNT and the
     * FIRST reason, which is all a status-bar line needs, while this dock
     * wants every lane and its own reason.
     */
    void onRecordingLanesSkipped( int count, const QString &firstWhy );

public:
    /**
     * What the list shows, for a gate (QBX-374):
     * `recordings=N|media=M|skipped=K|row0=<text>|row1=<text>...`, the rows
     * in display order, headings included. Fields are only ever APPENDED.
     */
    QString describe() const;

signals:
    /**
     * The user asked for the clean-up sweep from this dock. The SHELL runs it
     * (SMainWindow::cleanupTakesFromMenu), exactly as it runs the Edit menu's
     * item -- this dock may not reach the arranger and must not grow its own
     * removal. See the header's read-only note.
     */
    void cleanupRequested();

private:
    QListWidget *list_    = nullptr;
    QLabel      *summary_ = nullptr;
    QPushButton *refresh_ = nullptr;
    QPushButton *cleanup_ = nullptr;

    /// What the last refresh() found, for describe().
    int recordings_ = 0;
    int media_      = 0;

    /// Everything this SESSION reported as skipped, newest last. Strings only
    /// (see the class comment).
    QStringList sessionSkipped_;
};

#endif // _SUNUSEDRECORDINGSVIEW_H_
