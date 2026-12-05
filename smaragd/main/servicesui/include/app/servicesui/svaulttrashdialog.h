#ifndef SVAULTTRASHDIALOG_H
#define SVAULTTRASHDIALOG_H

#include <QString>

class QWidget;

// THE CONFIRMATIONS IN FRONT OF THE VAULT'S TRASH (plan 59 V7, QBX-363;
// §3.12, §8.6, D15; shell CONTRACT inv. 84).
//
// Deleting a vault item and emptying the trash are the two vault gestures a
// user confirms. This is their UI half, as SVaultDialog::request() is the
// location's: it gathers what the shell knows (svaulttrash::knownUsers(),
// warningText()), asks, and only on a YES runs the confirmed act
// (svaulttrash::moveToTrash(), empty()).
//
// HEADLESS FIRST, and it answers NO (the standing rule for modal
// confirmations, SPurgeUnusedClipsDialog::ask): under --test-case nothing is
// opened, the warning is logged, and nothing changes. A case that wants the
// delete supplies the answer (`vault-trash-gesture answer=`), which goes round
// the question and nowhere else.
//
// THE CALLER (QBX-370) is the media browser's Vault view: the shell's
// svaultbrowsermenu puts "Move to vault trash…", "Restore" and "Empty
// trash…" on its rows' context menu and runs them through here.
class SVaultTrashDialog
{
public:
    enum class Outcome { Declined, Done, Refused };

    // `scriptedAnswer`: null asks; otherwise it IS the answer (a test seam).
    // `*why` gets the refusal. svaulttrash::describe() reports the outcome,
    // the known users and the warning shown.
    static Outcome deleteItem( QWidget *parent, const QString &rel,
                               const bool *scriptedAnswer, QString *why = nullptr );
    static Outcome emptyTrash( QWidget *parent, const bool *scriptedAnswer,
                               QString *why = nullptr );

    // Restore one trash entry (`<folder>/<original path>`), no question
    // asked; a REFUSAL ("a file is already at ...") is SHOWN with its reason
    // (tell()). svaulttrash::describe() reports `gesture=restored` or
    // `restore-refused` with the text shown as its warning (QBX-370).
    static Outcome restoreEntry( QWidget *parent, const QString &entry,
                                 QString *why = nullptr );

    // The question itself: Cancel is the default button, so Return never
    // deletes. False headless, without opening anything.
    static bool ask( QWidget *parent, const QString &title, const QString &text,
                     const QString &yesLabel );

    // Tell the user why something was refused: a warning box; headless, a
    // logged warning and nothing opened.
    static void tell( QWidget *parent, const QString &title, const QString &text );
};

#endif // SVAULTTRASHDIALOG_H
