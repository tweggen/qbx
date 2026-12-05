#ifndef _SROAMINGPREFS_H_
#define _SROAMINGPREFS_H_

#include "app/shell/sprefgroups.h"

#include <QHash>
#include <QJsonObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVariant>

class QSettings;

// THE VAULT HALF OF SSettings (plan 59 V6, QBX-358): `<vault>/.prefs/<group>.json`,
// one file per roaming group (sprefgroups.h).
//
// NOT A PUBLIC API. SSettings owns the one instance and is the only caller:
// precedence -- the vault's group file, then the INI, then the built-in
// default -- is decided in SSettings::value() and nowhere else, so no reader
// can skip a step. This class only reads, writes and migrates the files.
//
// THE FILE. `{ "format": 1, "group": "<stem>", "values": { "<key>": <value> } }`,
// written whole through QSaveFile (plan 59 §3.11), with Qt's sorted keys so the
// same values are always the same bytes. A write RE-READS the file from disk
// first and changes one entry: whatever else the file holds -- another
// device's values, a newer build's keys -- is kept. Each group is its own
// file, so a write to one never touches another (inv. 3: no file is shared
// between groups), and the newest write of a group wins whole.
//
// READING. A file is parsed once and cached against its size, mtime and
// ctime, so a file a sync tool replaced while qbx runs is read again. A file
// that exists but cannot be parsed (a sync caught half-way) reads as holding
// nothing -- the INI answers -- and is NEVER rewritten: a write to that group
// is refused, logged, and lands in the INI alone.
//
// FIRST USE. bind() copies the INI's values of a group into the vault when
// that group's file does not exist yet, ONCE per vault per machine: the INI
// key `vault/prefsMigrated` lists the vault ids this machine has migrated
// into. A group file that exists is never overwritten by migration -- it is
// another device's (or an earlier start's) and it wins. The marker is written
// only when something was copied, so a first use with nothing to copy writes
// nothing at all.
//
// CONFLICT COPIES. Only `<stem>.json` is ever read. A sync tool's conflict
// copy beside it (Nextcloud/ownCloud `(conflicted copy …)`, Dropbox `(…'s
// conflicted copy …)`, Syncthing `.sync-conflict-…`, ownCloud `_conflict-…`)
// is reported once per process, naming both files, and otherwise ignored.
class SRoamingPrefs
{
public:
    enum class WriteResult { Unchanged, Written, Refused, Unbound };

    bool    isBound() const { return !root_.isEmpty(); }
    QString root() const    { return root_; }
    QString vaultId() const { return id_; }

    // Binds to `<vaultRoot>/.prefs`, migrates on first use (reading and
    // marking `ini`), and scans for conflict copies. bind() with an empty root
    // is unbind().
    void bind( const QString &vaultRoot, const QString &vaultId, QSettings &ini );
    void unbind();

    // The value the group file holds for `key`; false when unbound, when the
    // file is absent or unreadable, or when it has no such entry.
    bool read( sprefgroups::Group g, const QString &key, QVariant *out ) const;

    WriteResult write( sprefgroups::Group g, const QString &key, const QVariant &val );
    WriteResult remove( sprefgroups::Group g, const QString &key );

    // `bound=..|root=..|migrated=..|migrationWrites=..|groupWrites=..|
    // conflictReports=..|conflicts=..|files=..|unreadable=..|refused=..`.
    // Counters are per process. Fields are APPENDED, never inserted.
    QString describe() const;

    int groupWrites() const     { return groupWrites_; }
    int migrationWrites() const { return migrationWrites_; }
    int conflictReports() const { return conflictReports_; }

    // A sync tool's conflict-copy name -> the group file it copies
    // (`mixer-sampler (conflicted copy 2026-12-04 101010).json` ->
    // `mixer-sampler.json`); empty when `fileName` is not a conflict copy.
    static QString conflictOriginal( const QString &fileName );

private:
    struct Cached {
        bool        exists = false;
        bool        valid  = false;
        qint64      size   = -1;
        qint64      mtime  = -1;
        qint64      ctime  = -1;
        QJsonObject whole;
    };

    QString dir_() const;
    QString path_( sprefgroups::Group g ) const;
    Cached  load_( sprefgroups::Group g ) const;
    const Cached &cached_( sprefgroups::Group g ) const;
    bool    writeWhole_( sprefgroups::Group g, const QJsonObject &whole );
    void    scanConflicts_();
    void    migrate_( QSettings &ini );

    QString root_;
    QString id_;
    mutable QHash<int, Cached> cache_;

    bool        migrated_ = false;
    QStringList conflicts_;        // conflict copies seen at the last scan
    QSet<QString> reported_;       // absolute paths already reported
    int groupWrites_     = 0;
    int migrationWrites_ = 0;
    int conflictReports_ = 0;
    int refused_         = 0;
};

#endif
