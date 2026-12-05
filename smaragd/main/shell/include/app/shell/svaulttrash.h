#ifndef SVAULTTRASH_H
#define SVAULTTRASH_H

#include <QString>
#include <QStringList>
#include <QVector>

#include "app/actions/saction.h"

class SProject;

// THE VAULT'S TRASH (plan 59 V7, QBX-363; §3.12, §8.6, D15; shell CONTRACT
// inv. 84).
//
// Deleting a vault item MOVES it, with the sidecar beside it, to
// `<vault>/.trash/<folder>/<its path in the vault>`; nothing in qbx deletes an
// item outright. `<folder>` is the local date, `yyyy-MM-dd`, or `yyyy-MM-dd-2`,
// `-3`, ... when that date's folder already holds a file at the same path (an
// item deleted, replaced and deleted again the same day), so a trash entry is
// never overwritten. The index skips the trash (a dot-folder, inv. 80), so a
// trashed item stops resolving at once; references are by HASH, so moving it
// back makes every user resolve again, wherever it is referenced from.
//
// THE KNOWN USERS (§3.12, §8.6). There is no registry of which projects use an
// item (it would put a write into the synced folder on every save), so the
// warning lists the users THIS machine can see: the open project (its unsaved
// state, serialized in memory), the recent projects (their files), and the
// files in the vault's own `Presets/` and `Templates/`. A document USES an
// item when its text names the item's hash -- a `<vaultref>`, a wave's
// `filename='vault:…'`, a layer's `src="vault:…"` all spell it. The warning
// always says that projects this computer has never opened cannot be checked.
//
// GUI-thread only. Everything here works on SVault's open vault and keeps
// SVaultIndex current by rescanning after a move; nothing else in the vault is
// written (inv. 2: no user file is rewritten; `.trash/` is qbx's own).
// The confirmation is SVaultTrashDialog (servicesui), which answers NO
// headless; the verbs below are the CONFIRMED acts, as purge-unused-clips is.
namespace svaulttrash {

// Who uses the item at a vault path, as far as this machine can tell.
struct KnownUsers {
    QString     rel;              // the item's path in the vault
    QString     hash;             // its identity; "" when it cannot be hashed
    bool        openUses = false; // the open project names the hash
    QString     openLabel;        // the open project's file, or "(untitled)"
    QStringList recent;           // recent projects (absolute) naming the hash
    QStringList recentUnread;     // recent projects that could not be read
    int         recentChecked = 0;
    QStringList vaultFiles;       // Presets/… and Templates/… naming the hash
    QStringList otherCopies;      // other vault paths holding the same bytes

    // `hash=..|open=<0/1>:<label>|recent=a;b|recentUnread=..|recentChecked=n|
    // vault=a;b|copies=a;b`. For assert-vault-trash.
    QString describe() const;
};

// Refused (empty `hash`, with *why) when there is no vault or `rel` is not an
// item of it. `open` may be null (no project).
KnownUsers knownUsers( const QString &rel, SProject *open, QString *why = nullptr );

// The warning the confirmation shows (plain text, several lines). Always ends
// with the sentence about projects this computer has never opened.
QString warningText( const KnownUsers &u );

// The move. Returns "" and the trash entry (`<folder>/<rel>`) in *entry, or
// why it refused; nothing is changed when it refuses. Rescans the index.
QString moveToTrash( const QString &rel, QString *entry = nullptr );

// Moves a trash entry (`<folder>/<rel>`) back to `<rel>`, with its sidecar.
// Refused, changing nothing, when a file (or a sidecar the entry brings) is
// already at the original path: a restore never overwrites. Removes the trash
// folders it leaves empty. Rescans the index.
QString restore( const QString &entry, QString *rel = nullptr );
// The NEWEST entry whose original path is `rel`, or "".
QString newestEntryFor( const QString &rel );

// Emptying the trash: the ONE permanent delete, and only on request. Removes
// `.trash/` with everything in it. `*removed` = items (sidecars not counted).
QString empty( int *removed = nullptr );

struct Entry {
    QString entry;       // `<folder>/<rel>`
    QString folder;
    QString rel;
    bool    sidecar = false;
};
// Every item in the trash, sorted by entry.
QVector<Entry> entries();

// The last confirmation's outcome and text, for the gates and the log.
void noteGesture( const QString &outcome, const KnownUsers &u, const QString &text );

// `entries=<n>|list=<entry>[+sidecar];…|moves=..|restores=..|emptied=..|
// refusals=..|gesture=<declined|trashed|refused|emptied|…>|users=<KnownUsers>|
// warning=<text, newlines as ' / '>`. Fields are APPENDED, never inserted.
QString describe();

}  // namespace svaulttrash

/// `trash-vault-item path=` -- the CONFIRMED delete: moves the item at `path`
/// (inside the vault) and its sidecar into `.trash/`. Not undoable (it edits
/// no project); `restore-vault-item` is the way back. The user's route asks
/// first (SVaultTrashDialog::deleteItem, which answers NO headless).
class STrashVaultItemAction : public SAction
{
public:
    QString name() const override { return QStringLiteral( "trash-vault-item" ); }
    QStringList knownAttributes() const override { return { QStringLiteral( "path" ) }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString path_;
};

/// `restore-vault-item (entry= | path=)` -- moves a trash entry back to its
/// original path, with its sidecar; `path` names the NEWEST entry for that
/// original path. Refused when something is already there. Not undoable.
class SRestoreVaultItemAction : public SAction
{
public:
    QString name() const override { return QStringLiteral( "restore-vault-item" ); }
    QStringList knownAttributes() const override
    { return { QStringLiteral( "entry" ), QStringLiteral( "path" ) }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString entry_;
    QString path_;
};

/// `empty-vault-trash` -- the CONFIRMED, permanent emptying of `.trash/`. The
/// user's route asks first (SVaultTrashDialog::emptyTrash). Not undoable.
class SEmptyVaultTrashAction : public SAction
{
public:
    QString name() const override { return QStringLiteral( "empty-vault-trash" ); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;
};

#endif // SVAULTTRASH_H
