// app/media/smediadrop.h — what a `media:` drop MEANS.
//
// Proposal 38 §B.5/§B.6, gate 3. The arranger's new branch is five lines and
// this is everything under them:
//
//     } else if( payload.startsWith( QStringLiteral( "media:" ) ) ) {
//         const SMediaRef ref = SMediaRef::fromUri( payload.mid( 6 ) );
//         smediadrop::placeWhenLocal( ref, track, timePos );
//     }
//
// PLACEMENT IS ALWAYS THE EXISTING `add-sample` OVER A LOCAL PATH. There is no
// new action type, no placeholder clip and no SCut work anywhere in this file:
// the media layer's job ENDS at producing that path. Everything else follows
// from that sentence.
//
// Three things that are not obvious and that a "simplification" would break:
//
//   * THE PENDING PLACEMENT HOLDS THE TARGET'S IDENTITY, NEVER ITS INDEX-PATH
//     (§B.5, trap T18). An index-path is a position in a tree the user is free
//     to edit while a 40 MB file downloads: delete a track above the target, or
//     reorder a folder, and a path captured at drop time now names A DIFFERENT
//     TRACK — a clip landing silently on the wrong lane, which is worse than
//     not landing at all. It is held as a QPointer, which is that identity plus
//     the one thing a bare pointer or a serialized `id` cannot offer: it cannot
//     be confused by an address the allocator handed to a new track. A vanished
//     track places NOTHING and says so.
//   * THE PLACEMENT ITSELF IS A HOOK, and that is a LAYER fact rather than a
//     taste. This module is app_core; SAddSampleAction is app_objects, one
//     layer UP, so nothing here can construct one — the include does not
//     resolve and no edit to tools/check_layering.py would make it. The shell
//     installs the hook once, exactly as it injects the plugin scan cache's
//     path (SApplication::initPluginRegistry). A unit test installs its own.
//   * UNDO OF A DEFERRED DROP REMOVES THE CLIP AND LEAVES THE COPIED FILE
//     BEHIND. The project copy is not part of SAddSampleAction, so its undo
//     cannot know about it. That asymmetry is ACCEPTED and documented (§B.6 and
//     main/media/CONTRACT.md); the resources dock's Cleanup… dialog is the
//     precedent for this class of orphan. Do not "fix" it by hooking the
//     action.
//
// NO WIDGET, EVER (CONTRACT.md) — which is why the status message is a hook
// too, rather than a QWidget* the design sketch passed in.

#ifndef SMEDIADROP_H
#define SMEDIADROP_H

#include "app/media/smediaref.h"

#include "tw/core/twtypes.h"

#include <QString>
#include <QStringList>

#include <functional>

class SObject;
class SProject;

namespace smediadrop {

// Submit the placement. Returns false when the target is no longer placeable
// (a deleted track, a dangling path), which is what turns into "placed
// nothing, and said so".
using PlaceSampleFn =
    std::function<bool( SObject *track, const QString &localPath,
                        offset_t timePos )>;
// One line for the user. The shell routes it to the status bar; a unit test
// collects it.
using StatusFn = std::function<void( const QString &message )>;

void setPlacementHook( PlaceSampleFn fn );
void setStatusHook( StatusFn fn );

// THE drop entry point. Places at once when the content is already local
// (exactly one undo step, synchronously); otherwise starts a fetch and places
// when it lands, at the frame and the TRACK the drop named.
void placeWhenLocal( const SMediaRef &ref, SObject *track, offset_t timePos );

// The current project was closed or SWITCHED. Every pending placement made
// against the outgoing project is dropped and its fetch cancelled (§B.5: a
// close is one case of a change, not the only one).
void projectChanged();

// Bookkeeping. `media-drop-wait` waits on pendingCount(); the rest exist so a
// gate can say "placed nothing" as a positive assertion rather than as the
// absence of a clip somewhere.
int  pendingCount();
int  placedCount();
int  failedCount();
int  abandonedCount();     // target track or project gone at completion
void resetCounters();

// --- the project copy (§B.6), exposed for media_cache_test ---------------

// A remote name sanitised for THIS file system. WebDAV permits ':', '?', '*',
// '|', a trailing dot and a trailing space; Windows permits none of them, and
// this repo is tested on Windows first. Never empty.
QString sanitiseFileName( const QString &name );

// THE COPY RULES (plan 38 §B.6; plan 59 §3.8 reuses them for "Make
// self-contained" and the export bundle). Copy `localPath` into `dir` as
// <sanitised name>, disambiguating a collision as "name (2).ext" — NEVER
// overwriting — and reusing an existing copy whose bytes are already the same
// file, unless `mayReuse` (when given) says no for that path: a caller whose
// references must not share one file forbids the names they already hold.
// Returns the copy's absolute path, or "" and `why`.
QString materialiseIntoDir( const QString &localPath, const QString &displayName,
                            const QString &dir,
                            const std::function<bool( const QString & )> &mayReuse = {},
                            QString *why = nullptr );

// materialiseIntoDir into <projectDir>/media/. Returns the path the clip
// should reference; falls back to `localPath` itself (with a warning) when
// there is no project directory to copy into, or the copy failed.
QString materialiseIntoProject( const QString &localPath,
                                const QString &displayName,
                                SProject *project );

// A LOCAL FILE DROPPED INTO THE PROJECT (QBX-380; shell CONTRACT inv. 92):
// what a drop of a file from disk -- an OS drop, or a `file:` row of the media
// browser's local source -- references, decided by ONE rule for the arranger
// and the sampler editor alike ("a file dropped from disk is copied into the
// project"; plan 59: a path outside the project is never newly written). The
// first that applies:
//   * the project is UNTITLED (no project file, so no folder: never build a
//     path from projectDir(), which is "" then): USED WHERE IT LIES, and the
//     caller says on its status line that it was not copied;
//   * the file is INSIDE the project's folder (the project file's directory or
//     below, symbolic links resolved, as map-drum-folder's rule, sampler
//     CONTRACT 41): USED IN PLACE, nothing copied;
//   * anywhere else: COPIED into <project>/media/ by materialiseIntoDir ("name
//     (2).ext" on a clash, never an overwrite, the same bytes reused).
// `path` is ALWAYS absolute: a relative `droppedPath` (a script's) is read
// next to the project's sample base dir when it exists there, else against
// the working directory, as SProject::linkToFile reads it. Call it only once
// the drop's target is known to take the file, so a refused drop copies
// nothing. An undo of the placement leaves the copy (plan 38), and Unused
// files lists it (shell inv. 90).
struct DroppedFile
{
    enum How { Copied, InPlace, Untitled, Failed };
    How     how = Failed;
    QString path;   // absolute: the file the placement references
    QString why;    // Failed: the reason
};
DroppedFile bringIntoProject( const QString &droppedPath, SProject *project );
// "copied" | "in-place" | "untitled" | "failed" (log lines, describe seams).
QString howName( DroppedFile::How how );

// THE FOLDER A ZIP EXTRACTS INTO, inside a project (QBX-351 stage 4,
// QBX-373): <project dir>/media/<archive name>/, the name the archive's base
// name sanitised for this file system and never hidden (a leading '.' gets a
// '_'). ONE spelling for every caller that extracts into the project
// (map-drum-folder over a .zip, import-into-project: a zip dropped on the
// asset store), so the same zip always lands in the same folder and the one
// decompressor reuses what is there. "" when the project has never been
// saved (it has no folder).
QString archiveFolderInProject( const QString &zipPath, SProject *project );

// "Collect external media" became "Make self-contained" (plan 59 V3,
// QBX-360): the pass lives in the shell (sselfcontained.h), which sees the
// sampler's layer sources and the vault as well as the extern files, and it
// copies with materialiseIntoDir above.

}   // namespace smediadrop

#endif // SMEDIADROP_H
