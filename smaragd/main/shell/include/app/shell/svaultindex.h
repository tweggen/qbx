#ifndef _SVAULTINDEX_H_
#define _SVAULTINDEX_H_

#include <QHash>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

class QFileSystemWatcher;
class QThreadPool;
class QTimer;

// THE VAULT'S PER-MACHINE INDEX (plan 59 V1, QBX-357; §3.3, §3.4, §3.5, §3.11).
//
// It answers "which bytes are where" for the vault SVault has open: hash ->
// path(s) and path -> (size, mtime, hash). It never decides WHERE the vault is
// (SVault does; this re-binds on SVault::changed()).
//
// IDENTITY (§3.3, D4, inv. 1) is SHA-256 of the file's BYTES, through
// QCryptographicHash, written `sha256:<64 lowercase hex>`. Not twcontenthash,
// which hashes decoded PCM and is a cache key.
//
// LAZY (§3.5). A scan only STATS: a path whose (size, mtime) matches what the
// index already holds keeps its hash and is not read. Everything else is
// queued for ONE worker thread (a private QThreadPool of one); the result is
// applied on the GUI thread, and dropped when the file's size or mtime moved
// while it was read (a sync tool still writing it), in which case the next
// scan queues it again. `rehashes()` counts the hashes APPLIED, per process.
//
// WHERE IT LIVES (§3.5, D5, inv. 3): `<base>/<vault id>/index`, where <base>
// is SMARAGD_VAULT_INDEX_DIR when set (tests, in the pattern of
// SMARAGD_SIDECAR_DIR) and otherwise `CacheLocation/vault`. NEVER inside the
// vault: a base that would put it there is refused and nothing is written.
// It is JSON, written whole through QSaveFile, safe to delete: a missing or
// unreadable index is rebuilt by the next scan.
//
// WHAT IS AN ITEM. Every regular file below the root, except:
//   - anything whose name starts with '.', and everything below such a folder
//     (`.vault/`, `.prefs/`, `.trash/`, and the sync tools' own `.stfolder`,
//     `.stversions`, `.syncthing.*.tmp`, `.dropbox.cache`, `.~lock` ...);
//   - sidecars (`*.qbxv`), which are read, not indexed;
//   - sync-tool CONFLICT COPIES (§3.11): Nextcloud's `(conflicted copy …)`,
//     Syncthing's `.sync-conflict-…`, Dropbox's `(… conflicted copy …)`. They
//     are listed in conflicts(), reported ONCE per process naming both files,
//     and never indexed. A conflict copy of a sidecar is a conflict, too;
//   - folders reached through a symbolic link (a link cycle would never end).
// Two files with one hash are ONE item with two locations: noted (logged once)
// and counted, neither touched.
//
// SIDECARS (§3.4). `<file>.qbxv`, JSON {format, hash, size, tags, note,
// added}. Read on every scan. An item's tags and note come from the sidecar
// BESIDE one of its files; failing that, from a sidecar whose own file is gone
// (it was moved away without it) and whose `hash` names the item -- RE-PAIRED
// BY HASH; a scan does not move the stray sidecar. A file without a sidecar
// is an item all the same. writeSidecar() is the ONLY writer, and only a
// user's tag or "Add to vault" calls it (inv. 2: qbx never writes a user
// file; a sidecar is qbx's own). It MERGES every stray sidecar of the item
// into the one it writes beside the file, then removes the strays (QBX-367):
// only sidecars move.
//
// THE WATCHER. A QFileSystemWatcher on every indexed folder; a change rescans
// after a short debounce. Plus a scan at bind (startup or a new vault), so
// what a sync tool brought in while qbx was closed is picked up.
//
// GUI-thread only, except the hashing itself. A singleton beside SVault.
class SVaultIndex : public QObject
{
    Q_OBJECT
public:
    static SVaultIndex &instance();

    // Hooks onto SVault::changed() and binds to the vault open now. Called
    // once by SApplication's constructor, right after SVault::init().
    void bind();
    // Stops the worker (queued hashes are dropped, a running one finishes).
    void shutdown();

    // Bound to a present vault, with a usable index location.
    bool isActive() const { return active_; }
    QString root() const { return root_; }
    // The index file, empty when inactive.
    QString indexPath() const { return indexPath_; }

    // Stats the whole vault now, updates the index, queues what needs a hash.
    void rescan();
    // No scan scheduled, no hash queued or running.
    bool isIdle() const;
    // Pumps the event loop until isIdle() or `timeoutMs` passed.
    bool waitIdle( int timeoutMs );

    // Paths are RELATIVE to the vault root, '/'-separated.
    bool        contains( const QString &relPath ) const;
    QString     hashOf( const QString &relPath ) const;     // "" = not hashed yet
    QStringList pathsOf( const QString &hash ) const;       // sorted
    QStringList tagsOf( const QString &hash ) const;        // sorted
    QString     noteOf( const QString &hash ) const;

    // BY PATH (plan 59 V5, QBX-362): the tags and note of the item at
    // `relPath`. A hashed item answers as tagsOf()/noteOf() its hash; one not
    // hashed yet answers from the sidecar BESIDE it when that sidecar records
    // the file's size (a sidecar a sync tool brought in before the hasher
    // reached its file), and otherwise has none.
    QStringList tagsAt( const QString &relPath ) const;
    QString     noteAt( const QString &relPath ) const;

    // EVERY ITEM, for the media browser's Vault source (plan 59 V5): one
    // entry per indexed file (unsorted), with the tags and note the rules
    // above give it -- computed in ONE pass over the sidecars, so a search
    // snapshot of a large vault costs O(files + sidecars), not a sidecar
    // walk per file.
    struct Item {
        QString     rel;
        qint64      size  = -1;
        qint64      mtime = 0;    // ms since the epoch, UTC
        QString     hash;         // "" until hashed
        QStringList tags;         // sorted
        QString     note;
    };
    QVector<Item> items() const;

    // The ONLY sidecar writer: tags and note for the item at `relPath`,
    // hashing it first (synchronously) when the index has no hash yet. Keeps
    // `added` from a sidecar already there; writes nothing when the bytes
    // would not change. Returns "" or why it refused.
    //
    // STRAYS (QBX-367): every sidecar whose own file is gone and whose hash
    // names this item is merged in -- the UNION of the tags; the note
    // written now, followed by each stray's note that is non-empty and not
    // already contained in it (both are kept when they differ); the earliest
    // `added` -- and, once the merged sidecar is written (atomically, beside
    // `relPath`), removed. With several locations, the strays go with
    // `relPath`. A stray that cannot be removed is logged and kept.
    QString writeSidecar( const QString &relPath, const QStringList &tags,
                          const QString &note );

    // `sha256:<hex>` of a file's bytes, "" (and *err) when it cannot be read.
    static QString hashFile( const QString &absPath, QString *err = nullptr );
    // Whether `fileName` (no folder) is a sync tool's conflict copy; then
    // *original is the name it is a copy of and *tool the tool's name.
    static bool isConflictCopy( const QString &fileName, QString *original = nullptr,
                                QString *tool = nullptr );

    int rehashes() const { return rehashes_; }

    // RESOLUTION (plan 59 V2, QBX-359; §3.7, inv. 1). Where are the bytes
    // `hash` names? By HASH ONLY: a reference's name and hint are not even
    // parameters. In order:
    //   1. a path the index holds for `hash` whose file is unchanged since it
    //      was hashed (size, mtime); a changed one is hashed again first;
    //   2. an entry not hashed yet whose size is `size` (> 0), hashed NOW,
    //      synchronously ("hashed on demand before giving up");
    // and otherwise nothing. A pending startup scan runs first (a project
    // opened at startup is loaded before the event loop would run it).
    // `sizeMatches` counts the files of that size whose bytes are NOT these:
    // a size match with a hash mismatch, reported in `why`, never used.
    struct Found {
        QString rel;          // relative to the root; "" = not found
        QString why;          // why not
        int     sizeMatches = 0;
    };
    Found find( const QString &hash, qint64 size );
    // The hash of the item at `relPath`, hashing it now (on demand) when the
    // index has none yet; "" when it is not an item or cannot be read.
    QString ensureHashed( const QString &relPath );
    // TEST SEAM (rescan-vault holdHashing=): while held, what a scan queues
    // is NOT handed to the worker, so a case can load a project against
    // entries that are indexed and not hashed. Releasing queues them again.
    void setHashingHeld( bool held );
    bool hashingHeld() const { return hashingHeld_; }
    int onDemandHashes() const { return onDemand_; }

    // Installs svaultref's resolver (the model's hook, app/model/svaultref.h):
    // SVault's state first (disabled, absent, unavailable), then find().
    // Called once by SApplication's constructor, after bind().
    static void installResolver();

    // FIND MISSING (§3.7): walks `folders` (absolute, recursive, symbolic
    // links to folders not followed) for files whose bytes are one of
    // `wanted` (hash -> size, size -1 = unknown). Only files of a wanted size
    // are hashed unless some size is unknown. Returns hash -> the first
    // absolute path found, in sorted walk order. `*hashed` = files hashed.
    static QHash<QString, QString> searchFolders( const QStringList &folders,
                                                  const QHash<QString, qint64> &wanted,
                                                  int *hashed = nullptr );
    // Copies `absSource` into the vault folder `intoRel` (created if missing)
    // under its own name, or "<base> (2).<ext>", ... when that name is taken
    // by other bytes; the same bytes already there are reused, nothing is
    // overwritten. Then rescans and waits for the index. Returns "" and the
    // vault-relative path in *rel, or why it refused.
    QString copyIntoVault( const QString &absSource, const QString &intoRel, QString *rel );

    // `active=..|root=..|index=..|indexOutsideVault=..|files=..|hashed=..|
    // pending=..|items=..|duplicates=..|conflicts=..|sidecars=..|
    // orphanSidecars=..|repaired=..|rehashes=..|scans=..|sidecarWrites=..|
    // indexWrites=..|watched=..|conflictList=a>b;c>d|onDemand=..|resolves=..|
    // mismatches=..|strayMerges=..|sidecarPaths=a;b`. For assert-vault-index;
    // never parsed by production code. Fields are APPENDED, never inserted.
    QString describe() const;

signals:
    // The index's content changed (a scan, a hash, a sidecar).
    void indexChanged();

private:
    SVaultIndex();
    ~SVaultIndex() override;

    struct Entry {
        qint64  size  = -1;
        qint64  mtime = 0;    // ms since the epoch, UTC
        QString hash;         // "" until hashed
    };
    struct Sidecar {
        QString     hash;
        qint64      size = -1;
        QStringList tags;
        QString     note;
        QString     added;
        bool        valid = false;
    };
    struct Conflict {
        QString path;         // the conflict copy
        QString original;     // the file it is a copy of
        QString tool;
    };

    void rebind_();
    void loadIndex_();
    void saveIndex_();
    void scheduleSave_();
    void walk_( const QString &absDir, QSet<QString> *seenFiles,
                QStringList *dirs );
    void queueHash_( const QString &rel, const Entry &e );
    void applyHash_( quint64 gen, const QString &rel, qint64 size, qint64 mtime,
                     const QString &hash, bool stable );
    void rebuildByHash_();
    void noteDuplicates_( const QString &only = QString() );
    // The sidecar that gives an item its tags (see the header), or null.
    const Sidecar *sidecarFor_( const QString &hash ) const;
    // ...and the one for the item at `rel` (see tagsAt()), or null.
    const Sidecar *sidecarAt_( const QString &rel ) const;
    QString absOf_( const QString &rel ) const;
    QString relOf_( const QString &abs ) const;

    bool    bound_  = false;
    bool    active_ = false;
    QString root_;
    QString vaultId_;
    QString indexPath_;
    bool    indexOutsideVault_ = true;

    QHash<QString, Entry>   entries_;    // rel path -> entry
    QHash<QString, QStringList> byHash_; // hash -> sorted rel paths
    QHash<QString, Sidecar> sidecars_;   // rel path OF THE SIDECAR -> content
    QVector<Conflict>       conflicts_;
    QSet<QString>           reportedConflicts_;   // per process
    QSet<QString>           reportedDuplicates_;  // per process
    QHash<QString, QPair<qint64, qint64>> inFlight_;  // rel -> (size, mtime)

    QThreadPool        *pool_    = nullptr;
    QFileSystemWatcher *watcher_ = nullptr;
    QTimer             *debounce_ = nullptr;
    QTimer             *saveTimer_ = nullptr;
    quint64             gen_ = 0;
    bool                scanScheduled_ = false;

    qint64 hashedBytes_ = 0;
    qint64 hashMs_      = 0;

    // find()'s synchronous hash of one entry; "" when unreadable.
    QString hashNow_( const QString &rel );

    int rehashes_      = 0;
    int onDemand_      = 0;
    bool hashingHeld_  = false;
    QStringList heldRels_;
    int resolves_      = 0;
    int mismatches_    = 0;
    int scans_         = 0;
    int sidecarWrites_ = 0;
    int indexWrites_   = 0;
    int strayMerges_   = 0;
};

#endif
