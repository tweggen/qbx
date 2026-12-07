#ifndef SACTIONHISTORY_H
#define SACTIONHISTORY_H

#include <QObject>
#include <QList>
#include <QMutex>

class SProject;
class SAction;
class SActionQueue;
class QUndoStack;

// Undo/redo bridge: in-flight action tracking + QUndoStack integration.
// Phase 1: synchronous drain on GUI thread.
// Phase 2: drain on engine thread between audio callbacks.
class SActionHistory : public QObject {
    Q_OBJECT

public:
    explicit SActionHistory(QObject *parent = nullptr);
    ~SActionHistory();

    // Submit a forward action from the GUI. Enqueues and drains synchronously (Phase 1).
    // If skipHistory is true, applies without adding to undo stack (for undo/redo operations).
    void submit(SAction *forward, bool skipHistory = false);

    // Re-apply an action the undo stack already OWNS (a redo), without adding
    // to history, and hand back the inverse that application produced -- the
    // caller owns it. nullptr when nothing applied or no inverse came back.
    //
    // A redo must keep THIS inverse rather than the first one (QBX-276): an
    // inverse may borrow state from the application that made it, and a verb
    // that re-plans on every apply (place-recording, place-midi-recording)
    // frees the previous plan's children -- which
    // is exactly what the first inverse borrowed.
    SAction *reapply(SAction *forward);

    // Undo the most recent action: try cancel if in-flight, else pop QUndoStack.
    void undo();

    // Redo the most recent undone action.
    void redo();

    // Access to the undo stack (for binding to UI, QUndoView, etc.).
    QUndoStack *undoStack() const;

    // Mark the project MODIFIED by a change that is not an action, so it has
    // no undo step: the stack's clean marker is dropped (QUndoStack::
    // resetClean()) and only the next save sets it again. The unsaved-changes
    // prompt reads that marker and nothing else, so this is the one way a
    // non-action change asks for a save. Callers: Collect Media (it copies
    // files, which no undo can put back) and a plugin reporting that state it
    // owns changed (QBX-313: VST3 setDirty, CLAP mark_dirty) - the plugin
    // holds that state, so the host has nothing to restore.
    void markModified();

    // Total actions whose apply() returned failure since construction. The test
    // runner samples this around each submit to detect rejected actions (e.g. a
    // failed assert-audio-energy), which previously vanished silently; so do
    // the submitters that report a refusal on a surface of their own (the
    // recorder, the sampler editor, the drum-kit builder). Each refusal also
    // numbers its Refusal record (`serial` == this count just after it).
    int rejectedCount() const { return rejectedCount_; }

    // --- A REFUSAL REACHES THE USER (QBX-176) ----------------------------
    //
    // Every action whose apply() refuses is, here and nowhere else:
    //
    //   1. LOGGED at warn level, naming the verb (`name()`) and the reason;
    //   2. RECORDED as lastRefusal(), which the testkit's assert-last-refusal
    //      reads and which a submitter with its own report may read for the
    //      words;
    //   3. ANNOUNCED through refusalAnnounced(), unless a CallerReports scope
    //      is open -- the shell shows it as a TRANSIENT, NON-BLOCKING status
    //      bar message, replaced by the next one, never a dialog.
    //
    // The user reads the REASON alone (the action's SApplyResult::reason, or
    // genericRefusalMessage() when it gave none); the verb name is for the
    // log. That split is the author's decision of 2026-12-07.
    struct Refusal {
        QString verb;            // the refused action's name()
        QString reason;          // as the action gave it; may be empty
        int     serial = 0;      // rejectedCount() just after it; 0 = none
        bool    announced = false;   // false inside a CallerReports scope
    };
    const Refusal &lastRefusal() const { return lastRefusal_; }
    // Forget the record (the testkit consumes one per assertion, so a stale
    // refusal can never satisfy the next one).
    void clearLastRefusal() { lastRefusal_ = Refusal(); }

    // What the user reads for a refusal that gave `reason`.
    static QString refusalMessage( const QString &reason );
    // ...and for one that gave none.
    static QString genericRefusalMessage();

    // A SUBMITTER THAT REPORTS REFUSALS ON A SURFACE OF ITS OWN opens one of
    // these around its submits, so the user is told ONCE: the refusal is
    // still logged and recorded, but refusalAnnounced() is not emitted. The
    // recorder (its skipped-lane notice), the sampler editor (its own status
    // line) and the drum-kit builder (its report) do. Nests; scoped.
    class CallerReports {
    public:
        explicit CallerReports( SActionHistory *h ) : h_( h )
        { if( h_ ) ++h_->callerReports_; }
        ~CallerReports() { if( h_ ) --h_->callerReports_; }
        CallerReports( const CallerReports & ) = delete;
        CallerReports &operator=( const CallerReports & ) = delete;
    private:
        SActionHistory *h_;
    };

signals:
    // A refusal for the USER (see above): `reason` may be empty; show
    // refusalMessage( reason ). `serial` is the Refusal record's.
    void refusalAnnounced( const QString &verb, const QString &reason,
                           int serial );

private:
    // Internal: drain the queue synchronously, apply each action, populate undo stack.
    void drain_();

    // Called when an action is successfully applied.
    // Removes from in-flight, pushes to QUndoStack.
    void onApplied_(quint64 id, SAction *inverse);

    // Called when an action fails to apply: logs, records and announces the
    // refusal (QBX-176), then deletes the action.
    void onRejected_(quint64 id, const QString &reason);

    struct InFlight {
        quint64   id;
        SAction  *forward;
    };

    QList<InFlight> inFlight_;     // GUI-thread only; FIFO order
    SActionQueue   *queue_;
    QUndoStack     *undoStack_;
    int             rejectedCount_ = 0;
    Refusal         lastRefusal_;
    int             callerReports_ = 0;   // open CallerReports scopes
};

#endif // SACTIONHISTORY_H
