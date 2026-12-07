#include "app/actions/sactionhistory.h"
#include "app/actions/sactionqueue.h"
#include "app/actions/sactionundocommand.h"
#include "app/actions/saction.h"
#include "app/model/sproject.h"
#include "app/model/sappcontext.h"
#include "tw/core/twlog.h"

#include <QUndoStack>

SActionHistory::SActionHistory(QObject *parent)
    : QObject(parent),
      queue_(new SActionQueue),
      undoStack_(new QUndoStack(this))
{
}

SActionHistory::~SActionHistory()
{
    delete queue_;
}

void SActionHistory::submit(SAction *forward, bool skipHistory)
{
    // Phase 1: synchronous drain on GUI thread.
    // Phase 2 would defer this to engine thread + async signal.

    SProject *project = SAppContext::get().getCurrentProject();
    if (!project || !forward) {
        delete forward;
        return;
    }

    if (skipHistory) {
        // Apply directly without adding to history (for undo operations).
        // Don't delete the action: it's owned by the undo command and will be deleted
        // when the undo command is destroyed. Just apply it and discard the inverse.
        delete reapply(forward);
    } else {
        // Normal path: add to queue and undo history.
        quint64 id = queue_->enqueue(forward);
        inFlight_.append({id, forward});
        drain_();
    }
}

SAction *SActionHistory::reapply(SAction *forward)
{
    SProject *project = SAppContext::get().getCurrentProject();
    if (!project || !forward) return nullptr;
    SApplyResult result = applyPropagatingRoot(forward, project);
    if (result.applied) {
        project->notifyArrangementChanged();   // invalidate cached renders
    } else if (result.inverse) {
        // Nothing applied, so nothing this could undo.
        delete result.inverse;
        return nullptr;
    }
    return result.inverse;
}

void SActionHistory::drain_()
{
    SProject *project = SAppContext::get().getCurrentProject();
    if (!project) {
        // No active project; skip.
        return;
    }

    quint64 id;
    SAction *action;
    while ((action = queue_->dequeue(&id)) != nullptr) {
        SApplyResult result = applyPropagatingRoot(action, project);

        if (result.applied) {
            project->notifyArrangementChanged();   // invalidate cached renders
            onApplied_(id, result.inverse);
            // ownership of action transferred to undo command (or deleted there
            // when there is no inverse) — don't delete here.
        } else {
            // onRejected_ already deletes the action (it owns the in-flight
            // entry, mirroring onApplied_). Deleting it here too was a
            // double-free that corrupted the heap on every rejected action.
            onRejected_(id, result.reason);
        }
    }
}

void SActionHistory::onApplied_(quint64 id, SAction *inverse)
{
    // Remove from in-flight.
    for (int i = 0; i < inFlight_.count(); ++i) {
        if (inFlight_[i].id == id) {
            SAction *forward = inFlight_[i].forward;
            inFlight_.removeAt(i);

            // Read BEFORE `forward` can be deleted below.
            const bool markClean = forward->marksProjectClean();
            const bool markModified = forward->marksProjectModified();

            // Push to QUndoStack as an SActionUndoCommand.
            if (inverse) {
                undoStack_->push(new SActionUndoCommand(forward, inverse, this));
            } else {
                // Non-undoable action: don't add to undo stack, but still clean up.
                delete forward;
            }

            // AFTER the (possible) push: setClean() marks the CURRENT
            // top-of-stack index, and a push moves that index forward by one.
            // Called before the push it would mark the position the push then
            // leaves BELOW the new command — dirty again immediately. Today
            // this only ever fires from the `else` branch (save-project is
            // not undoable), but the ordering is correct either way.
            if (markClean) undoStack_->setClean();
            // A NON-undoable change to what the next save writes (QBX-319):
            // no push moved the stack off its clean index, so say it here.
            if (markModified && !markClean) undoStack_->resetClean();
            return;
        }
    }
}

QString SActionHistory::genericRefusalMessage()
{
    return QStringLiteral( "That edit isn't possible here." );
}

QString SActionHistory::refusalMessage( const QString &reason )
{
    return reason.isEmpty() ? genericRefusalMessage() : reason;
}

void SActionHistory::onRejected_(quint64 id, const QString &reason)
{
    rejectedCount_++;

    for (int i = 0; i < inFlight_.count(); ++i) {
        if (inFlight_[i].id == id) {
            SAction *forward = inFlight_[i].forward;
            inFlight_.removeAt(i);

            // A REFUSAL REACHES THE USER (QBX-176). Until this it incremented
            // the counter and was deleted, so from the user's side a refused
            // edit was indistinguishable from one that never happened.
            //
            // The name is read BEFORE the delete. The LOG carries the verb
            // and the reason; the USER is told the reason alone (the shell's
            // status bar, via refusalAnnounced) -- the author's split.
            const QString verb = forward ? forward->name() : QString();
            TW_LOGW( "actions", "refused '%s': %s",
                     verb.toUtf8().constData(),
                     reason.isEmpty()
                         ? "(the action gave no reason)"
                         : reason.toUtf8().constData() );

            lastRefusal_.verb      = verb;
            lastRefusal_.reason    = reason;
            lastRefusal_.serial    = rejectedCount_;
            lastRefusal_.announced = ( callerReports_ == 0 );

            delete forward;

            // LAST, after every member is consistent: a slot may submit.
            if( lastRefusal_.announced )
                emit refusalAnnounced( verb, reason, rejectedCount_ );
            return;
        }
    }
}

void SActionHistory::undo()
{
    // Two-tier undo: try to cancel in-flight first, else use QUndoStack.

    if (!inFlight_.isEmpty()) {
        // Most recent is at the end.
        InFlight &latest = inFlight_.back();
        if (queue_->tryCancel(latest.id)) {
            // Cancelled before engine drained it.
            delete latest.forward;
            inFlight_.pop_back();
            return;
        }
    }

    // Already applied; fall through to standard undo.
    undoStack_->undo();
}

void SActionHistory::redo()
{
    undoStack_->redo();
}

QUndoStack *SActionHistory::undoStack() const
{
    return undoStack_;
}

void SActionHistory::markModified()
{
    if (undoStack_) undoStack_->resetClean();
}
