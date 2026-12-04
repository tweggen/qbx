#ifndef SVAULTDIALOG_H
#define SVAULTDIALOG_H

#include <QDialog>
#include <QString>

class QLineEdit;

// WHERE THE VAULT GOES (plan 59 §8.1, V0, QBX-356).
//
// The first time anything needs the vault, this dialog proposes
// `<Documents>/<product name> Vault` (SVault::proposedRoot()) and lets the user
// pick another folder -- for instance one a sync client already syncs. NOTHING
// is created until the user confirms: the dialog only returns a path, and
// SVault::choose() is what creates or adopts it. Options -> Vault -> Choose
// opens the same dialog, so there is one place that asks.
class SVaultDialog : public QDialog
{
    Q_OBJECT
public:
    // `firstUse` changes the wording only: the first-use prompt explains what
    // a vault is; the Options button just asks for the folder.
    SVaultDialog( QWidget *parent, const QString &proposal, bool firstUse );

    QString chosenPath() const;

    // The modal question. HEADLESS FIRST, and it answers NO (the standing rule
    // for modal confirmations, SCleanupTakesDialog::ask): a --test-case run can
    // never dismiss a modal, and the answer it gives instead must be the one
    // that creates nothing. Returns true with `*chosen` set only on a confirmed,
    // non-empty folder.
    static bool ask( QWidget *parent, const QString &proposal, QString *chosen,
                     bool firstUse );

    // "Something needs the vault": SVault::request() with this dialog as its
    // question. Returns whether a vault is open afterwards. What later
    // milestones call (the index, the media browser's Vault source, presets).
    static bool request( QWidget *parent );

    // A confirmed folder SVault::choose() refused: tell the user why. Not
    // shown in a --test-case run (a modal headless is a hang).
    static void warnRefused( QWidget *parent, const QString &reason );

private:
    void browse_();

    QLineEdit *path_ = nullptr;
};

#endif // SVAULTDIALOG_H
