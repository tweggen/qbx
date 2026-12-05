#ifndef SVAULTMEDIASOURCE_H
#define SVAULTMEDIASOURCE_H

#include "app/media/smediasource.h"

#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

#include <functional>

// THE MEDIA BROWSER'S "VAULT" SOURCE (plan 59 V5, QBX-362; §3.14, D14).
//
// A fourth SMediaSource (plan 38's ABI), CanBrowse | CanSearch | CanTag and
// NO NeedsFetch: the vault is a local folder, its files are on this file
// system. It is registered (as "vault") while SVaultIndex is bound to a vault
// and unregistered otherwise, so with no vault the source is ABSENT (plan 59
// inv. 9) -- the dock's combo does not offer it and selecting it by id shows
// the "not available" banner.
//
// WHAT IT SHOWS IS THE INDEX, never a second walk of the disk. SVaultIndex
// already decides what an item is (no dot-names and nothing below them --
// `.vault/`, `.prefs/`, `.trash/`, the sync tools' own folders --, no
// sidecars, no conflict copies, no folder reached through a link), so the
// browse tree and the search are a view of exactly that set, and the rule
// lives in ONE place. A folder is shown when an item lies below it; a folder
// that exists on disk and holds no item lists empty, and a path naming a
// hidden folder ('.'-segment) or one outside the vault fails, with the reason
// in the dock's banner.
//
// PATHS are relative to the vault root, '/'-separated, as the index keeps
// them ("Drums/Kick 01.wav"); "", "/" and "." name the root. That is also the
// `hint` a reference records and the `path` place-vault-item takes.
//
// SEARCH (D14) is over names, folders and tags, from the index: the needle is
// split on white space and EVERY term must occur, case-insensitively, in the
// item's file name, its folder (vault-relative) or one of its tags. Files
// only, under the request's root (directly in it unless `recursive`), the
// request's suffix list applied, sorted by path, bounded by
// smedia::kMaxSearchEntries and ANNOUNCED when bounded (app/media inv. 4).
// The index is read through a SNAPSHOT that is rebuilt lazily -- on the first
// request after SVaultIndex::indexChanged() -- so a tag written a moment ago
// is found by the next search.
//
// ASYNC AND ID-TAGGED (app/media inv. 1/2). A request returns its id at once
// and is answered from the event loop, on the main thread, in batches of
// smedia::kBatchEntries with `final` exactly once; a request cancelled (or
// superseded) before its turn costs nothing and emits nothing.
//
// THE DRAG (D3, §8.3). A row's payload is `vaultitem:<vault-relative path>`
// (dragPayload()), not the local `file:` a non-fetching source would get: the
// arranger hands it to place-vault-item, which writes a VAULT REFERENCE; with
// Alt held at the drop it places a COPY in the project instead.
//
// TAGS (D14). setTags() edits the item's sidecar through
// SVaultIndex::writeSidecar() -- the one sidecar writer, atomic (QSaveFile),
// keeping the item's note -- and writes nothing else.
//
// THE TRASH FOLDER (plan 59 §3.12, QBX-370; shell CONTRACT inv. 88). The
// vault root's listing ends with one more folder, "Trash", whose path is
// `.trash` -- the one dot-folder the browser reads, and it reads it from DISK
// through svaulttrash::entries(), never through the index (which keeps
// skipping it, so a trashed item stays out of every search and every
// resolution). `.trash` lists the date folders (`2026-12-05`, `2026-12-05-2`);
// a date folder lists its items FLAT, each row named by its ORIGINAL path
// ("Drums/Kick 01.wav") with the path `.trash/<entry>`. Everything there is
// BROWSE-ONLY: canDrag() is false, dragPayload() is "", fetch() and setTags()
// refuse, and a search rooted in it is refused with the reason. What a user
// does with a trash row (Restore, Empty trash...) is the shell's context menu
// (svaultbrowsermenu), not this source.
//
// GUI-thread only, like the index it reads.
class SVaultMediaSource : public SMediaSource
{
    Q_OBJECT

public:
    static QString sourceIdString();   // "vault"
    static QString payloadPrefix();    // "vaultitem:"
    static QString trashPath();        // ".trash", the Trash folder's path

    // True when `path` is the Trash folder or lies below it. *sub gets the
    // part below `.trash/`: "" for the Trash folder itself, `<folder>` for a
    // date folder, `<folder>/<original path>` for an item -- the ENTRY
    // svaulttrash::restore() takes.
    static bool isTrashPath( const QString &path, QString *sub = nullptr );

    explicit SVaultMediaSource( QObject *parent = nullptr );
    ~SVaultMediaSource() override;

    QString id() const override;
    QString displayName() const override;
    int     caps() const override;

    int  listDirectory( const QString &dirPath ) override;
    int  search( const QString &rootPath, const QString &needle,
                 bool recursive, const QStringList &suffixes ) override;
    // The vault is local: completes on the next main-thread turn with the
    // item's absolute path, or fails when it is not an item. Never copies.
    int  fetch( const QString &filePath, const QString &destPath ) override;
    void cancel( int requestId ) override;

    QString     dragPayload( const QString &path ) const override;
    bool        canDrag( const QString &path ) const override;
    QStringList tagsOf( const QString &path ) const override;
    QString     setTags( const QString &path, const QStringList &tags ) override;

    // Registers this source while the index is bound to a vault, and
    // unregisters it otherwise; re-evaluated on every SVault::changed().
    void followVault();

    // The vault-relative form of a browser path ("" for the root), or "" with
    // *ok false when it names a hidden folder, climbs out or is not relative.
    static QString normalise( const QString &path, bool *ok );

    // The last answered search: how many items it scanned, how many it
    // matched, and how long the match took (the snapshot rebuild, when one
    // was due, is timed apart). For the PR's latency measurement and the log.
    int    lastScanned() const  { return lastScanned_; }
    int    lastMatched() const  { return lastMatched_; }
    double lastSearchMs() const { return lastSearchMs_; }
    double lastRebuildMs() const { return lastRebuildMs_; }

private:
    struct Row {
        QString rel;          // "Drums/Kick 01.wav"
        QString folder;       // "Drums" ("" at the root)
        QString name;         // "Kick 01.wav"
        QString hay;          // case-folded "name\nfolder\ntag\ntag..."
        qint64  size  = -1;
        qint64  mtime = 0;    // ms since the epoch, UTC
    };

    void ensureSnapshot_();
    int  issue_( std::function<void( int )> answer );
    void deliver_( int requestId, const QVector<SMediaEntry> &entries,
                   int truncated );
    SMediaEntry entryFor_( const Row &r ) const;
    SMediaEntry dirEntry_( const QString &rel, const QString &name ) const;

    void answerList_( int requestId, const QString &dirPath );
    void answerTrash_( int requestId, const QString &sub );
    void answerSearch_( int requestId, const QString &rootPath,
                        const QString &needle, bool recursive,
                        const QStringList &suffixes );

    QSet<int>    live_;
    QVector<Row> rows_;
    bool         dirty_ = true;
    bool         registered_ = false;
    bool         following_  = false;

    int    lastScanned_   = 0;
    int    lastMatched_   = 0;
    double lastSearchMs_  = 0.0;
    double lastRebuildMs_ = 0.0;
};

#endif // SVAULTMEDIASOURCE_H
