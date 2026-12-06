#ifndef SDRUMKITUI_H
#define SDRUMKITUI_H

// sdrumkitui.h — "Build drum kit from folder…", the UI entry points of the
// drum auto-mapper (QBX-351, stage 3; objects/sampler CONTRACT invariant 40).
//
// The mapper itself is the verb `map-drum-folder` (stages 1 and 2,
// smapdrumfolderaction.h). This file is the ONE flow both entry points run,
// so the sampler editor's button and the media browser's folder menu cannot
// ask different questions or show different reports:
//
//   1. a FOLDER: the editor asks for one (chooseFolder); the browser has the
//      folder row the menu was opened on, and offers it when the row has a
//      local folder (kitFolderOf: a local source's, or since QBX-388 a VAULT
//      folder, resolved against the vault, whose files the mapper writes as
//      `vault:` references); a FOLDER DROPPED on the editor (QBX-388) is one
//      too. The chooser has a third entry since QBX-388, "From the vault…"
//      (objects/sampler CONTRACT 47). Or a ZIP (QBX-351
//      stage 4, objects/sampler CONTRACT 42): the editor's chooser asks
//      "from a folder or from a zip archive" first, the browser offers its
//      items on a local zip row too; when a vault is open the user picks the
//      DESTINATION (into the vault: import-into-vault, then vault references;
//      with the project: the verb extracts it into the project);
//   2. a TARGET: the editor's own instance; in the browser the selected
//      track's NassauDigital instance, or a NEW track that gets one
//      (targets());
//   3. the QUESTION: the mapping REPLACES the program (the author's decision
//      of 2026-12-03), so an instance whose program plays a zone is asked
//      about first (replaceQuestion). A new track has nothing to lose;
//   4. ONE SUBMIT: map-drum-folder on the instance, or on a new track the
//      composite add-track + set-track-name + insert-plugin + map-drum-folder,
//      so ONE undo takes the whole kit back (and the track with it);
//   5. the REPORT: SDrumKitReportDialog, from the program's own
//      drumMapReport(), the seam assert-drum-map reads.
//
// UI TEXT IS GENERIC (the legal rule of 2026-12-03): "drum kit from folder",
// the program and the new track named after the user's folder; no machine,
// brand or pack name anywhere.
//
// A --test-case run shows no window and must never block in a modal, so the
// two modal answers (the folder chooser, the replace question) can be QUEUED
// by the testkit (`drum-kit-queue`); with nothing queued such a run answers
// "cancel" / "no" and says so in the log. The question ASKED is kept
// (lastQuestion), so a gate can tell "asked and refused" from "never asked".

#include <QString>
#include <QStringList>
#include <QVector>

class QWidget;
class SMediaBrowserPanel;
class SProject;
struct SMediaBrowserRow;

namespace sdrumkitui {

// --- the modal answers, for a run that shows no window ----------------------
// The next chooseFolder() returns `path` without showing a chooser ("" = the
// user cancelled).
void queueFolder( const QString &path );
// The next replace question is answered `replace` without a message box.
void queueReplaceAnswer( bool replace );
// The next zip DESTINATION question (QBX-351 stage 4) is answered without a
// message box: "project", "vault", or anything else (e.g. "") = cancelled.
void queueDestination( const QString &destination );
// The zip (its file name) the last destination question was PUT about since
// resetSeams(); "" = none (no zip, or no vault open: nothing to ask).
QString lastDestinationAsked();
// The last replace question PUT to the user since resetSeams(); "" = none.
QString lastQuestion();
// The last outcome the flow reported to the user (status text or warning).
QString lastMessage();
// The next chooseFolder() takes the "From the vault…" entry (QBX-388) and
// its folder dialog answers `path`: relative to the vault's root, or
// absolute; "" = the dialog was cancelled. The entry's own steps still run
// (greyed: refused; no vault yet: the first-use question, which a
// --test-case run declines; the pick checked by vaultFolder()).
void queueVaultFolder( const QString &path );
// Forget the queued answers, the last question and the last message.
void resetSeams();

// --- the flow ----------------------------------------------------------------
// THE CHOOSER'S ENTRIES, in order (QBX-351 stage 4, QBX-388): "folder" (From
// a folder…), "zip" (From a zip archive…), "vault" (From the vault…). The
// vault entry is greyed, the reason in `why` and after " — " in the label,
// only where asking for a vault cannot open one: the vault is turned off for
// this run, or the environment names one that cannot be opened. With no
// vault set up yet it is ENABLED and asks for the vault's location first
// (plan 59 §8.1, the vault's first-use rule).
struct ChooserEntry {
    QString id;
    QString label;
    bool    enabled = true;
    QString why;
};
QVector<ChooserEntry> chooserEntries();
// `id;label[ [disabled]]` per entry, joined by "\n" (assert-drum-kit-report).
QString describeChooser();

// The chooser: a menu of chooserEntries(), then the entry's dialog (a folder,
// a zip, or a folder of the vault, which must lie inside it: vaultFolder()).
// "" when cancelled or refused; a refusal (not a plain cancel) also in
// *refused and lastMessage().
QString chooseFolder( QWidget *parent, QString *refused = nullptr );

// A FOLDER OF THE VAULT (QBX-388): `path` relative to the vault's root, or
// absolute. Its absolute, cleaned path when it is a folder INSIDE the open
// vault, not the vault itself and not hidden (its trash, `.vault`, `.prefs`);
// otherwise "" and *why says which rule it broke.
QString vaultFolder( const QString &path, QString *why );

// THE QUESTION: what to ask before mapping `folder` onto the instance at
// (`trackPath`, `slotIndex`); "" when its program plays no zone (nothing is
// lost, nothing is asked).
QString replaceQuestion( SProject *project, const QString &trackPath, int slotIndex,
                         const QString &folder );

struct Outcome {
    bool        ok        = false;
    bool        cancelled = false;   // the user said no: nothing was submitted
    QString     why;                 // !ok && !cancelled: the refusal, in words
    QString     trackPath;           // where the kit went
    int         slotIndex = -1;
    QStringList report;              // the program's drumMapReport()
    int         zones     = 0;
};

// Map `folder` onto an existing instance: asks first when its program plays a
// zone, then ONE submit of map-drum-folder, then shows the report (parented to
// `parent`'s window). The status text is lastMessage().
Outcome buildOnInstance( QWidget *parent, const QString &trackPath, int slotIndex,
                         const QString &folder );
// Map `folder` onto a NEW track at the end of root `root` ("" = the master)
// that gets a NassauDigital instance and the folder's name: ONE composite, so
// one undo step, and a refusal of the mapping takes the track back too.
Outcome buildOnNewTrack( QWidget *parent, const QString &root, const QString &folder );

// --- the media browser's targets ----------------------------------------------
// What the folder menu offers (each its own item, the label in full), in
// order: the SELECTED track of the active
// root (its NassauDigital instance; greyed with the reason when it has none,
// or when no track is selected), then a new track in that root.
struct Target {
    QString id;          // "selected" | "new"
    QString label;
    bool    enabled = false;
    QString why;         // !enabled: the reason, also in the label after " — "
    QString root;        // the active root ("" = the master)
    QString trackPath;   // "selected": the instance's track, root-qualified
    int     slotIndex = -1;
};
// `zip`: the items of a zip row ("Build drum kit from zip on …").
QVector<Target> targets( SProject *project, bool zip = false );

// Is the row a FOLDER whose path is this file system's (its source names no
// payload of its own and needs no fetch: mimeForItem's `file:` rule)?
bool rowIsLocalFolder( const SMediaBrowserRow &row );
// The FOLDER a row stands for, absolute, or "" (QBX-388): a local folder row
// as it is; a VAULT folder row resolved against the vault (vaultFolder; its
// trash rows are none). What the browser's "Build drum kit from folder"
// items are offered on and build from.
QString kitFolderOf( const SMediaBrowserRow &row );
// Is the row a ZIP FILE (by its suffix) whose path is this file system's
// (QBX-351 stage 4)? It gets the same items, "from zip".
bool rowIsLocalZip( const SMediaBrowserRow &row );
// Add the drum-kit items to `panel`'s row menu, as a provider on the dock's
// seam (mediabrowser CONTRACT item 13). The shell calls it once, where it
// builds the dock.
void installBrowserMenu( SMediaBrowserPanel *panel );

}  // namespace sdrumkitui

#endif
