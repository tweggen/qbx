#ifndef _SUNUSEDFILES_H_
#define _SUNUSEDFILES_H_

#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>

#include "app/model/srecordingfiles.h"

class SObject;
class SProject;

/**
 * THE UNUSED FILES: what the Unused files dock lists (QBX-374; shell
 * CONTRACT inv. 90, model CONTRACT "The unused-files scan").
 *
 * The author's rule of 2026-12-06: files an undone import leaves on disk STAY
 * there, but they are never left UNTRACKED. Project-side files are listed
 * here; vault-side files are among the vault's own (its index lists every
 * file below the vault root). Several verbs copy into `<project>/media/` and
 * keep the copies on undo -- a plan-38 drop copy, `map-drum-folder`'s copies
 * and its zip extraction, `make-self-contained`, `place-vault-item copy=`,
 * `convert-outside-media` -- and before this nothing listed what an undo left.
 * `import-into-project` (a zip dropped on the asset store, QBX-373) places
 * nothing at all, so its files are listed until something uses them.
 *
 * REUSABLE: scanMedia( project ) is the media half on its own (a project in,
 * the unused media paths out, `Orphan::path`), for any other view that wants
 * to show unused project media; the dock renders scan(). Both read
 * mediaFiles(), the one walk, which the project's file list renders whole
 * (QBX-377).
 *
 * TWO GROUPS, ONE LIST:
 *
 *  - RECORDINGS: `srecfiles::scanUnused`. It is also what `cleanup-takes
 *    files="1"` acts on, so it is not widened: a media copy must never become
 *    something the takes sweep offers to bin. Since QBX-375 it strikes off
 *    what this scan does (an asset body's file, a provider's file), so the
 *    sweep never bins a file this scan calls used.
 *  - MEDIA FOLDER: scanMedia() -- every regular, non-hidden file below
 *    `<project>/media/` that nothing in the project REFERENCES.
 *
 * READ FROM THE DISK, against REFERENCES, never from object lifetime (the
 * recording scan's rule, convention unused-recordings-independent-of-
 * lifetime). A copy whose clip was undone is listed whether or not the
 * clip's objects are still alive. What counts as a reference:
 *
 *  - an extern file a root PLACES now (srecfiles::collectPlacedContent, the
 *    recording scan's own walk) or an asset body holds;
 *  - a LOADED ORPHAN clip's file (sunusedclips): the project pinned it at
 *    load and saves it, so the file is still named by the project file --
 *    Edit > Purge unused clips is where that clip is offered, not here;
 *  - whatever a slice the model cannot name reports through a
 *    ReferenceProvider: objects/sampler reports the local file of every
 *    layer that PLAYS on a lane a root places (sampler CONTRACT inv. 39).
 *
 * READ-ONLY, like the recording scan: it removes nothing.
 */
namespace sunusedfiles {

/// `<projectdir>/media`, or "" for an untitled project (nothing is copied
/// into an untitled project: every copying verb refuses or references the
/// cache instead).
QString mediaDirOf( const SProject *project );

/**
 * A slice's own references to files, for a reference the model cannot see
 * (a sampler layer's `file:` source). `placed` is everything a root or an
 * asset body reaches now; a provider reports only what hangs off those
 * objects, so a program on a track an undo took away references nothing.
 * Returns absolute paths. Registered from a static initializer, as
 * SProject::registerExternalSourceProvider is.
 */
typedef QStringList ( *ReferenceProvider )( const SProject &project,
                                             const QSet<const SObject *> &placed );
void registerReferenceProvider( ReferenceProvider provider );

/// What every registered provider reports for `placed`, absolute paths, as
/// given. referencedFiles() and srecfiles::scanUnused() both ask it (QBX-375).
QStringList providedFiles( SProject *project, const QSet<const SObject *> &placed );

/// Every file the project references now (see the namespace note), each as
/// keyOf() spells it.
QSet<QString> referencedFiles( SProject *project );

/// The comparison key for a path: its canonical path when it exists, else
/// the cleaned absolute path. Both sides of the scan are compared by it, so
/// a symbolic link in the project's path (macOS's /tmp) cannot split them.
QString keyOf( const QString &path );

/**
 * EVERY regular, non-hidden file below mediaDirOf(), sorted by path, each
 * with whether the project references it -- THE ONE WALK of the media folder
 * (QBX-377). scanMedia() is this list's unused entries; the project's file
 * list (SExternFileList) shows all of it, the unused rows marked, so a file
 * the drum mapper or an undo left there is visible where the project's
 * files are. Same rules as scanMedia(): hidden files and hidden folders are
 * skipped, paths are absolute, an untitled project has none.
 */
struct MediaFile {
    QString path;
    QString key;          // keyOf( path ), computed once by the walk
    bool    used = false;
};
QList<MediaFile> mediaFiles( SProject *project );

/**
 * The files below mediaDirOf() nothing references, sorted by path. Each
 * entry's path is absolute; its `why` is one user-facing line. Hidden files
 * and everything below a hidden folder are skipped (a Finder `.DS_Store`, a
 * sync tool's bookkeeping): no import writes one (the decompressor skips
 * hidden entries). Empty for an untitled project.
 */
QList<srecfiles::Orphan> scanMedia( SProject *project );

/// What the dock shows: both groups. The recordings group is
/// srecfiles::scanUnused() minus any entry the media group also lists: one
/// file, one row, in the group that does not depend on whether its objects
/// are alive yet. Its MODEL half lists an extern file the project still
/// holds that nothing places: a media copy's extern file leaves the project
/// with its last CLIP, but one a removed file-backed asset held stays in it,
/// alive and placed by nothing, until it is collected (measured, QBX-374:
/// `remove-asset` in unused_files_drop_copy).
struct Groups {
    QList<srecfiles::Orphan> recordings;
    QList<srecfiles::Orphan> media;
};
Groups scan( SProject *project );

/// How an entry is shown: a media file by its path relative to the project
/// folder (`media/My Kit/Kick 01.wav`), anything else by its file name.
QString shownName( const SProject *project, const QString &path );

/**
 * `recordings=N|media=M|r0=<name> — <why>|...|m0=<name> — <why>|...`, built
 * from scan(). For assert-unused-files. Fields are only ever APPENDED.
 */
QString describe( SProject *project );

} // namespace sunusedfiles

#endif // _SUNUSEDFILES_H_
