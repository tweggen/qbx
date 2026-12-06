#ifndef SVAULTENTRYUI_H
#define SVAULTENTRYUI_H

#include <QList>
#include <QString>
#include <QStringList>

class QWidget;
class SProject;

/**
 * THE GESTURES of plan 59 V4's entry into the vault (QBX-361; shell CONTRACT
 * inv. 87): what the extern file list's, the media browser's and the sampler
 * editor's "Add to vault…", File > Import Zip / Folder into Vault…, and the
 * self-contained banner's "Convert outside files…" run. Each asks (the vault
 * first, through SVaultDialog::request, when there is none yet), submits the
 * VERB a script runs (svaultentry.h), and reports. They are widgets: nothing
 * here runs headless, and the verbs carry everything that is gated.
 */
namespace svaultentryui {

// Every folder of the vault an item lies in (vault-relative, sorted), with
// "Inbox" always offered: the "Add to vault" folder picker's list.
QStringList vaultFolders();

// "Add to vault…" for one LOCAL file (a clip's file, a media-browser sample).
// When the open project uses the file, the dialog offers to reference the
// vault copy (checked), which makes it one undo step.
void addFileToVault( QWidget *parent, const QString &absPath );

// The two halves the sampler editor composes around its own submit (it
// addresses its instrument itself): the "Add to vault" question over the
// files `names` -- the vault folder, and, when `usedHere`, whether the
// project should use the vault copy (checked) -- false on Cancel, or when
// there is no vault and the user does not choose one (SVaultDialog::request
// asks first); and the report of the last add-to-vault.
bool askAddToVault( QWidget *parent, const QStringList &names, bool usedHere, QString *into,
                    bool *reference );
void reportAdded( QWidget *parent, const QString &what );

// "Import into vault…" of a zip archive or a folder (§3.9): always a NEW vault
// folder named after it; the report lists what was refused, and why.
// `answer` (QBX-373) stands in for the user at the yes/cancel question (null:
// the real question, which a --test-case run answers NO); with an answer, or
// in a --test-case run, the report is logged instead of shown in a box.
// True when something was imported.
bool importIntoVault( QWidget *parent, const QString &absPath, const bool *answer = nullptr );

// The banner's "Convert outside files…" (D7): one row per OLD outside file,
// each "Add to vault and reference", "Collect into the project" or "Leave as
// it is"; OK submits ONE convert-outside-media.
void convertOutsideFiles( QWidget *parent, SProject *project );

}  // namespace svaultentryui

#endif
