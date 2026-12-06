# app/media — CONTRACT

Purpose: the media SOURCE layer of the media browser (proposal 38). The
addressable identity of a media item (`SMediaRef` / `SMediaEntry`), the
category → suffix table, the abstract `SMediaSource` ABI every provider
answers through, the id → source registry, the local file-system provider,
(gate 4) the Nextcloud/WebDAV connector, and (gate 3) the content-addressed
fetch CACHE plus the DROP helper that turns a `media:` payload into one
`add-sample` over a local path. The dock is a DIFFERENT module
(`main/mediabrowser`, app_ui).

Public headers: app/media/{smediaref,smediatypes,smediasource,smediaregistry,
slocalmediasource,smediacache,smediadrop,sdelayedlocalsource,
smediacredentials,swebdavclient,swebdavmediasource}.h

**`smediacredentials.h` (GATE 5b) is the credential SEAM, header-only and
deliberately so.** It declares `smedia::CredentialProvider` ("give me the
Authorization header value for this source id") and a process-wide
install/get pair, implemented entirely as `inline` functions over a
function-local static — proposal 38 §C restricts this gate to "adding the
credentials header" under `main/media/src`, not a new translation unit, and a
`.cpp` here would need `SSecretStore` reachable from a module that must never
see it (`main/shell`'s `SMediaAccountManager` is the one and only
implementation, installed at `SApplication` construction). No production code
in THIS module calls `credentialProvider()` — `SWebDavMediaSource`'s
Authorization header is computed by its CALLER and handed to its constructor
(§B.8a) — the seam exists for code that only knows a source's id, which as of
gate 5b is nothing yet.

**`SWebDavClient`/`SWebDavMediaSource` ARE NO LONGER UNIT-TEST ONLY, and as
of GATE 5c not in any half.** Gate 5b (`main/shell`) gave them a real caller —
`SMediaAccountManager` constructs a live `SWebDavMediaSource` per persisted
Nextcloud account and registers it with `SMediaRegistry`. Gate 5c gave them a
real USER: `qxa.media_webdav_browse` drives the REAL `SMediaBrowserPanel`
against an in-process stub through the gate-2 verbs unchanged, and
`qxa.media_webdav_drop` runs the whole chain — PROPFIND → GET → cache →
project copy → `add-sample` → a clip whose RENDERED AUDIO is asserted against
the fixture's own per-second energy. `main/media/tests/webdav_source_test.cpp`
is no longer the only thing that has ever driven this code, and the dock now
browses a remote source in a headless gate.

**What that does NOT mean:** the server on the other end is
`main/testkit`'s `SWebDavStub`. Plain HTTP, no TLS, no redirects, no rate
limiting, no `WWW-Authenticate` challenge, one canonical PROPFIND dialect.
Everything gated is OUR half of the conversation; a real Nextcloud server
stays the manual runbook's job (`docs/MEDIA_BROWSER_MANUAL_GATE.md`).

**THE CREDENTIAL IS CHECKED, since gate 6, and it was not before.** Gate 5c
shipped a stub that never inspected the `Authorization` header it was sent, so
the chain `SSecretStore` -> `smedia::CredentialProvider` -> `SWebDavClient`'s
header -> the wire was EXERCISED end to end and never VERIFIED: those same
files would have been served just as happily for an empty or malformed header,
and "the credential path works" was an assumption inside a suite whose whole
purpose is to remove assumptions. `SWebDavStub::setExpectedAuthorization()`
(driven by `media-webdav-stub expectAuth=`) now answers **401** to any request
whose header is not byte-for-byte the value the case wrote down, ahead of any
injected fault. `qxa.media_webdav_browse` sets it to `Basic
cXhhdXNlcjpxeGFwYXNz` for every PROPFIND it makes and carries the negative
control — a wrong password is a banner, not a silent pass — without which a
stub that ignored the setting would pass every row count in the file. It is
still an exact string compare against one value, and nothing like a real
server's authentication.

Depends on (engine): tw/core, tw/graph (the base every app module gets).
`tw/core/twlog.h` is the only one actually used. It must NEVER grow an edge to
another engine module — a provider that knows what a page is has started doing
the engine's job.

App edges: `model` ONLY. It must never grow an edge to `objects/*`, and since
gate 3 that is a LAYER fact rather than a preference: this module is app_core
and `SAddSampleAction` is app_objects, one layer UP, so the placement cannot be
constructed here at all and no edit to `tools/check_layering.py` would change
it. The placement is a HOOK the shell installs
(`smediadrop::setPlacementHook`), exactly as the shell injects the plugin scan
cache's path. `model` itself is used for real now: `SProject::externFiles()`
(the eviction pin), `SProject::projectFilePath()` (the copy target, which is
what `SFilePathRef`'s project-relative spelling needs), `SAppContext` and
`strackpath::pathOf`.

Qt edges: `Qt::Network` (gate 4's `QNetworkAccessManager`, the first HTTP
client in this tree) and `Qt::Concurrent` (the PROPFIND XML parse, off the
GUI thread) arrive linked on the `app_core` LAYER rather than the module —
see `main/CMakeLists.txt`'s comment beside `target_link_libraries(app_core
...)`. `Qt::Xml` (`QDomDocument`, the PROPFIND parser) needs no new link line:
it is already PUBLIC on `app_model` and propagates up.

Threading: every request is answered OFF the main thread and delivered ON it.
`SLocalMediaSource` walks on `smedia::mediaThreadPool()` — a private, bounded
(2-thread) `QThreadPool`. `SWebDavMediaSource`/`SWebDavClient` need no such
pool: `QNetworkAccessManager` is async by construction, and the PROPFIND XML
parse runs via `QtConcurrent::run` + a `QFutureWatcher` owned by the client,
which is the standard Qt pattern for "deliver on the thread that owns the
watcher" and carries none of `SLocalMediaSource`'s hand-back hazard (T16) —
there is no raw pointer for a worker thread to dereference; the free parse
function takes everything it needs BY VALUE and never touches the client.
No `std::thread` anywhere in this module, ever: proposal 19's rule that a
non-Qt thread must never emit a Qt signal (Qt adopts the thread and the
teardown join deadlocks) applies here exactly as it does in the engine.

**NO WIDGET, EVER.** `#include <QWidget|QTreeWidget|QDialog|QMenu|QPainter|
QPixmap>` may not appear anywhere under `main/media/`. The compiler will NOT
catch a violation — `app_model` links `Qt::Widgets` PUBLIC, so every widget
header is reachable from every layer — so this is a contract plus a grep
(gate 1 AC 11).

## Invariants (proposal 38 §B.2 inv. 1-6, verbatim)

1. **Everything is async and id-tagged.** A recursive walk of a sample library
   is seconds of work; a `PROPFIND` is a network round trip. Neither may run on
   the GUI thread. `SLocalMediaSource` walks on a **private, bounded**
   `QThreadPool`; `SWebDavMediaSource` uses `QNetworkAccessManager`, which is
   async by construction. **No `std::thread` anywhere in this module**:
   proposal 19's rule that a non-Qt thread must never emit a Qt signal (Qt
   adopts the thread and the teardown join deadlocks) applies here exactly as
   it does in the engine.

   **THE CROSS-THREAD HAND-BACK IS A WORKER `QObject` WITH A SIGNAL, NEVER
   `QMetaObject::invokeMethod` ON A RAW POINTER.** An earlier draft specified
   the latter and it is a use-after-free: the pool thread dereferences the
   source to post the event, and a source can be deleted at any moment — gate 5
   AC 11 deletes one on account removal, and teardown deletes them all. A
   `QPointer` does not fix it either; `QPointer` is only safe to read on the
   thread that owns the object, so T3's guard covers handlers already ON the
   main thread and nothing else. The walk therefore lives in a `QObject` whose
   `batchReady` signal is connected to the source with `Qt::QueuedConnection`,
   because **Qt tears connections down under its own mutex when the receiver
   dies** — a queued emission to a destroyed receiver is dropped, not crashed.
   The worker is owned by the pool task and `deleteLater`s itself. Gate 1 AC 12
   destroys a source mid-walk and is the only thing that will catch a subagent
   improvising the raw-pointer version, because the safe and unsafe forms are
   indistinguishable on a machine that never loses the race.

   **A private pool, not `QThreadPool::globalInstance()`, and a named hang.**
   Two threads, dedicated to this module. `cancel()` is checked between
   entries, so a walker blocked inside a single `stat()` — a dead network mount,
   a spun-down drive — **never sees it and pins its thread until the OS
   returns**. That is an accepted limitation, stated because it cannot be
   designed away without an out-of-process walker; what the private pool buys
   is that it cannot starve `QtConcurrent` or anything else Qt runs on the
   global pool.

2. **Supersession is by ID, never by a flag.** The view keeps the id of the
   request it is displaying and **drops any batch whose id is not that one**.
   A late result from a cancelled walk therefore cannot repaint over a newer
   one — by construction, not by a race the cancel is supposed to win. Same
   shape as proposal 21's "superseded by replacing the handle".

3. **Results STREAM.** `entriesReady` is called with batches (every ~200
   entries or ~100 ms, whichever first) with `final=false`, then once with
   `final=true`. That is what makes the search *incremental* in the sense the
   user asked for: a recursive walk shows its first hits immediately.

4. **A truncation is ANNOUNCED, never silent.** `truncatedCount > 0` on the
   final batch means the walk hit its bound (`kMaxSearchEntries = 5000`,
   `kMaxSearchDepth = 12`, `kMaxInFlightPropfinds = 4`) and the view must say
   so in a footer line. The repo's own rule: "if a workflow bounds coverage,
   log what was dropped — silent truncation reads as *covered everything*".

5. **A provider never touches the model and never submits an action.** It
   returns entries and local paths. Placement is the dock's and the drop
   handler's business.

6. **`cancel()` is advisory and results after it must be safely droppable.**
   The walker checks an atomic flag between entries; a reply already in flight
   is `abort()`ed and its finish handler must tolerate being called anyway.

## How gate 1 discharges each of them, and the details the design left open

- **inv. 1.** `SMediaWalkTask` (a `QRunnable`, `src/smedialocalwalker.h`) holds
  **no pointer to the source** — it cannot touch a destroyed one even in
  principle. It owns an `SMediaWalkWorker` created on the MAIN thread with **no
  parent** (parenting it to the source would destroy it under the pool thread's
  feet) and `deleteLater()`s it from `~SMediaWalkTask`. Cancellation reaches
  the task through a `shared_ptr<std::atomic_bool>` that outlives the source.
  `smedia::mediaThreadPool()` is a function-local static `QThreadPool` with
  `maxThreadCount == 2`; it is an OBJECT and not a leaked pointer so that
  `~QThreadPool` joins a walk still running at process exit.
- **inv. 2/6.** `SLocalMediaSource::onWorkerBatch` drops any batch whose request
  id is no longer live. `cancel()` clears the id and sets the flag; `cancel()`
  on an unknown id is a no-op. A cancelled request therefore never sees
  `final=true` — completion and cancellation are different endings.
- **inv. 3.** `kBatchEntries = 200`, `kBatchMs = 100`, flushed by whichever
  comes first, then exactly one `final=true`.
- **inv. 4.** `truncatedCount` is a **LOWER BOUND** on what was not delivered,
  never an exact tally: the walk stops at the cap, so what lies beyond it is by
  definition uncounted. Non-zero means "incomplete", which is the whole claim.
  A bounded search also logs one `TW_LOGW( "media", … )` naming both caps.
- **inv. 5.** Nothing here includes `app/objects/…` or `app/actions/…`.

Decisions gate 1 had to make that §B.2 did not spell out:

- **The suffix filter is source STATE** (`SMediaSource::setSuffixFilter`), not a
  `listDirectory()` parameter, because the dock has ONE filter control
  governing both modes and a lazily-expanded tree issues a `listDirectory()`
  per expanded row with no caller in a position to re-supply it. `search()`
  keeps its explicit `suffixes` argument: a search request is a snapshot of the
  whole query, so a filter change mid-walk cannot make a result disagree with
  the request that asked for it.
- **The filter applies to FILES only.** Directories are always listed — a user
  must be able to navigate past a filter into a folder it hides.
- **A search reports FILES only.** A directory is a container to walk, not a
  result; §B.4's search mode is a flat result list.
- **A search matches the entry's WHOLE NAME**, extension included, case
  insensitively. That is what a user typing in a search box means, and it is
  why the needle `"a"` matches every `.wav` in the fixture.
- **A directory's `sizeBytes` is -1** ("unknown"), never `QFileInfo::size()`,
  which is platform junk and would make an exact-count gate disagree between
  Windows and Linux.
- **Symlinks are listed but never followed** (§B.4). It bounds a loop without
  relying on `kMaxSearchDepth`.
- **The registry does not OWN its sources.** It connects to
  `QObject::destroyed` and forgets one that dies — the only arrangement under
  which `source(id)` stays honest when gate 5 removes an account, and the only
  one gate 1 AC 12 can be written against.
- **`SMediaRef`'s URI is not a `QUrl`.** A source id may contain a colon
  (`nextcloud:<accountId>`), which `QUrl` reads as a port, and the path is
  stored DECODED. The format is `smedia://<sourceId>/<path>` split at the first
  `/` after the authority, which leaves `C:/samples/kick.wav` intact.
- **`SLocalMediaSource::caps()` omits `NeedsFetch`.** A local file is already
  local; `fetch()` completes on the next main-thread turn with the path it was
  given, so a caller never has to special-case which source it is talking to.

## How gate 4 discharges the same invariants for WebDAV, and what it had to add

`SWebDavMediaSource` is the second `SMediaSource` implementation, so §B.2's six
invariants apply to it verbatim; the mechanism differs because there is no
walker thread to hand results back from.

- **inv. 1 (async, id-tagged).** `QNetworkAccessManager` is async by
  construction, so there is no pool to manage. The one thing that DOES need to
  leave the main thread is the PROPFIND XML parse (a directory of 10 000
  entries is a megabyte of XML, §B.7): `SWebDavClient::finishPropfind` hands the
  bytes to `QtConcurrent::run` and a `QFutureWatcher` owned by the client
  delivers the parsed `QVector<Entry>` back on the client's own thread when
  `finished()` fires. This carries NONE of `SLocalMediaSource`'s hand-back
  hazard (T16): the free parse function takes the XML bytes and two decoded
  path strings BY VALUE and never touches the client, so there is no pointer
  for the worker thread to dereference, and the watcher is parented to the
  client and torn down (not leaked, not raced) if the client dies mid-parse.
- **inv. 2 (supersession by id).** `SWebDavMediaSource` keeps its own logical
  request-id space (`SMediaSource::nextRequestId()`) SEPARATE from
  `SWebDavClient`'s own PROPFIND/GET ids, translated through
  `propfindOwner_`/`getOwner_`. A result for a client id no longer in `live_`
  (cancelled, or the owning search already finished) is dropped before it ever
  reaches a signal emission.
- **inv. 3 (streaming).** `listDirectory()` and `search()` share ONE
  accumulator shape (`SearchState`/`appendToSearch`/`flushSearch`) with the
  same `kBatchEntries`/`kBatchMs` bounds as the local walker (declared once, in
  `slocalmediasource.h`, and reused here) -- `listDirectory` is modelled as a
  `search()` with `recursive=false` and a one-entry starting queue, which is
  its actual shape (one PROPFIND, no needle, dirs never filtered).
- **inv. 4 (announced truncation).** `kMaxSearchEntries`/`kMaxSearchDepth` are
  the SAME constants the local walker uses; `kMaxInFlightPropfinds = 4` is
  WebDAV's own bound (§B.7) and lives beside them for the same reason inv. 4
  names all three together. A bounded search logs one `TW_LOGW( "media", … )`
  naming every cap, exactly like the local walker's line.
- **inv. 5.** `SWebDavMediaSource`/`SWebDavClient` touch nothing under
  `app/objects/…` or `app/actions/…`.
- **inv. 6 (cancel is advisory).** `SWebDavClient::cancel()` `abort()`s the
  reply if one is in flight; a PROPFIND whose network round trip already
  finished and whose XML parse is still running on the concurrent pool is NOT
  interrupted -- the result still arrives, tagged with the same id, and
  `SWebDavMediaSource` drops it because the id is no longer in `live_`. Same
  two-layer shape as the local walker's atomic flag plus id check.

Decisions gate 4 had to make that §B.7 did not spell out:

- **`SWebDavClient::urlFor()` passes the DECODED path to `QUrl::setPath()`.**
  An earlier version percent-encoded each segment itself before calling
  `setPath()` -- and `setPath()` percent-encodes ITS OWN input, so a
  pre-encoded `%20` became `%2520` on the wire. A directory name with a space
  in it 404'd silently. `SMediaRef::path` is documented as "never
  percent-encoded" for exactly this reason: exactly one encoder should ever
  touch a path, and it should be the one that owns the wire format.
- **`getlastmodified` needs a fallback parse.** RFC 1123 (what HTTP/WebDAV
  actually send) always spells the zone as the literal `GMT`; `Qt::RFC2822Date`
  parses a numeric offset but rejects that literal outright. The parser tries
  the strict form first and, only if that fails and the string ends in `GMT`,
  substitutes `+0000` and retries -- it never guesses at a value Qt itself
  rejected.
- **The PROPFIND parser matches DOM elements by LOCAL NAME**, stripping any
  `prefix:` before comparing, rather than trusting a specific namespace prefix
  or requiring `QDomDocument` namespace processing to agree with a
  possibly-absent `xmlns` declaration. Real servers spell the DAV namespace
  prefix differently (`d:`, `D:`, none at all) and this is the commonest
  real-world WebDAV interop break; gate 4's own test re-runs the same listing
  under three prefix spellings against the in-repo stub.
- **A missing optional PROPFIND property is not a dropped entry.** `Entry`'s
  own defaults (`sizeBytes = -1`, an invalid `QDateTime`, an empty `etag`) ARE
  the "unknown" answer, so the parser only WRITES a field when the XML has it
  -- no entry is ever skipped for lacking one.
- **The request's own collection is excluded by comparing the response's own
  `href`** (decoded and slash-normalised) against the href the REPLY's own
  request URL resolves to -- recovered from `reply->url()` rather than
  threaded through as a second argument, so a future refactor cannot let the
  two drift out of step.
- **`SWebDavMediaSource::fetch()` and `listDirectory()`/`search()` never
  block each other**, and neither locks anything: everything here runs on the
  main thread, so the only serialisation that matters is "does a signal handler
  see state that some earlier handler already finished mutating", which the
  `searches_`/`live_` bookkeeping enforces the same way the local source's
  `live_` hash does.
- **`SWebDavMediaSource::caps()` includes `NeedsFetch`** (a remote file must
  be downloaded before it can be placed) but not `CanStream`, for the same
  reason the local provider has neither: the MVP places files by a fetched
  local path.

## Gate 3: the cache and the drop helper

### `SMediaCache` — `<configDir>/mediacache/<sourceId-hash>/<key>.<ext>`

The content key is `sha1(sourceId + path + etag|mtime + size)` (§B.6). Six
things about it that a reader would otherwise have to re-derive:

- **The key needs metadata the DRAG PAYLOAD does not carry.** A `media:` drop
  quotes an `SMediaRef` and nothing else — that is what keeps the arranger's new
  branch five lines long — so the BROWSER, the only thing in the process that
  ever holds an `SMediaEntry`, feeds one in as it lists (`noteEntry()`, called
  from `SMediaBrowserPanel::appendEntries`). A ref the cache has never seen
  still keys, over `(sourceId, path)` alone and marked as such, because a key
  that refused to exist would turn an un-listed drop into a FAILURE rather than
  into a cache that cannot detect a remote change.
- **An etag WINS over an mtime.** It is the only change token a WebDAV server
  promises to move on every write; a mtime that moved without one must not
  manufacture a second key for the same content.
- **EVERY WRITE GOES THROUGH `QSaveFile`** (trap T7) and every fetch temp is
  `<key>.<pid>.<seq>.part` — the sidecar store's exact lesson, which cost a torn
  payload that passed the reader's bounds check. A `.part` is never evictable:
  it is somebody's in-flight download.
- **A LOST RENAME IS NOT A FAILURE.** Two processes committing the same target
  can collide in `MoveFileEx` on Windows (measured: four concurrent writers, and
  it happens). The loser's answer is the winner's file, which is byte-identical
  BY CONSTRUCTION because the key *is* the content — and `publish()` also
  short-circuits when the target already exists, for the same reason. That is
  what makes gate 3 AC 8 ("two processes fetching one key leave ONE INTACT
  file") a property of the design rather than of who won the race.
- **THE LRU ORDER IS THE FILE'S MODIFICATION TIME**, touched on every hit. No
  index file, and therefore no cross-process index to tear. The touch opens
  `ReadWrite`, not `ReadOnly`: a Windows handle opened `GENERIC_READ` has no
  `FILE_WRITE_ATTRIBUTES` and `SetFileTime` fails on it.
- **EVICTION MAY NEVER DELETE A FILE THE OPEN PROJECT REFERENCES** (trap T17).
  `evictToCap()` takes the pinned set — `SProject::externFiles()`, collected by
  `smediadrop` — and a cache that cannot get under its cap because the project
  pins too much LOGS THAT AND STOPS rather than evicting anyway. Every eviction
  is logged (T12).

### `smediadrop` — what a `media:` drop MEANS

**Placement is ALWAYS the existing `add-sample` over a LOCAL path.** There is no
new action type, no placeholder clip and no `SCut` work anywhere in gate 3; the
media layer's job ends at producing that path.

- **A PENDING PLACEMENT HOLDS THE TARGET'S IDENTITY, NEVER ITS INDEX-PATH**
  (§B.5, trap T18). An index-path is a position in a tree the user is free to
  edit while a 40 MB file downloads, and a clip landing silently on the WRONG
  lane is worse than not landing at all. It is a `QPointer`, which is that
  identity plus the one thing a bare pointer or a serialized `id` cannot offer:
  it cannot be confused by an address the allocator handed to a NEW track.
- **The test is REACHABILITY FROM THE ROOT, not liveness.** `remove-track` is
  undoable and PINS the removed track on the action object, so a removed track
  is still alive. `strackpath::pathOf()` returning `{}` is the answer, read the
  same way `SMVActualView::dropEvent` already reads it (a drop target is never
  the root).
- **A pending placement is dropped when the project is CLOSED OR SWITCHED**, so
  the cancel is wired on `SApplication::setCurrentProject` — a close is one case
  of a change, not the only one — and `finishPlacement` re-checks project
  identity anyway.
- **The project copy** (§B.6): the name is SANITISED for this file system
  (WebDAV permits `:` `?` `*` `|`, a trailing dot and a trailing space; Windows
  permits none of them — T19), the path is capped so `<projectdir>/media/<name>`
  stays inside `MAX_PATH`, a collision NEVER overwrites (`name (2).ext`), and a
  repeat drop of the SAME CONTENT reuses the existing copy. The two are told
  apart by HASHING the existing file, and only on a collision — so it costs
  nothing in the common case, and the reuse rule holds across sessions rather
  than only within one.
- **UNDO OF A DEFERRED DROP REMOVES THE CLIP AND LEAVES THE COPIED FILE
  BEHIND.** The copy is not part of `SAddSampleAction`, so its undo cannot know
  about it. This is ACCEPTED, not a bug to be fixed by hooking the action: the
  resources dock's *Cleanup...* dialog is the precedent for exactly this class
  of orphan. Recorded here rather than in a bug report six months from now.
- **TWO CONCURRENT DEFERRED PLACEMENTS LAND IN FETCH-COMPLETION ORDER**, which
  is not the order they were dropped in. Nothing promises otherwise and nothing
  should: each placement is independent, and the alternative would mean holding
  a finished download back behind a slower one. It cost a flake to learn —
  `media_drop_deferred` asserted `clip 0,0 startTime=48000` and got the other
  drop's frame in 4 runs of 10 — and the case now puts the two concurrent drops
  on two different tracks, which states the real claim.

### The ABI's two optional parts (plan 59 V5, QBX-362)

The media browser's **Vault** source (`SVaultMediaSource`, in `main/shell`
beside the index it reads -- this module cannot see it) needed two things a
file-system or WebDAV source does not, and both are OPTIONAL virtuals whose
defaults keep every existing source exactly as it was:

- **`dragPayload( path )`** -- the payload a FILE row carries, when a source
  places through something other than the panel's capability rule (`file:`
  without `NeedsFetch`, `media:<uri>` with it). Default `""`: the rule. The
  vault answers `vaultitem:<vault path>`, because a drag from it places a
  REFERENCE (plan 59 D3); the payload stays the whole interface to the
  arranger, as `file:` and `media:` are.
- **`CanTag` + `tagsOf( path )` / `setTags( path, tags )`** -- user tags per
  file, synchronous (small, local metadata). Default: no tags, `setTags`
  refuses with a reason.
- **`canDrag( path )`** (QBX-370) -- whether a FILE row may be dragged at
  all. Default `true`. A row answered `false` is BROWSE-ONLY: the panel
  clears its drag flag and `mimeForItem` builds NO payload for it, so the
  capability rule above cannot turn it into a `file:` either. The vault
  answers `false` for everything in its Trash folder (`.trash/...`), whose
  items no longer resolve and must not be placed.

### The one decompressor (`smediaarchive`, plan 59 V4, QBX-361)

`app/media/smediaarchive.h` is the ONLY zip reader in the product (the
author's decision of 2026-12-05): miniz (MIT), vendored in
`smaragd/third_party/miniz` with its LICENSE and built as the `qbx_miniz`
target; no miniz type crosses the header. It lives here because both of its
callers reach this module: the shell's `import-into-vault` (shell CONTRACT
inv. 87) and the drum mapper's zip input (QBX-351 stage 4, objects/sampler,
through its declared `media` edge). It knows of no vault and no project:
the DESTINATION FOLLOWS WHERE THE USER IMPORTS TO, and the caller passes it.

- **Refused with a reason, the rest still extracted**: encrypted entries
  (the traditional or strong flag, or AES, method 99), Deflate64 (method 9),
  any method but stored (0) and Deflate (8), a symbolic link, a path that
  leaves the destination (`..`, a drive letter), an entry larger than the
  space left, an entry that fails to decompress (a CRC mismatch). A leading
  `/` is read as relative.
- **Skipped and counted**: folder entries (folders are made as files need
  them), hidden entries (any component starting with `.`), `__MACOSX/`.
- **Placed by the copy rules** (`materialiseIntoDir`, below): each entry is
  decompressed into a hidden temporary beside its destination, then copied
  to its sanitised name -- never an overwrite, `"name (2).ext"` on a clash,
  the same bytes reused (`reused`). The temporary never survives.
- **Read through `QFile`** (miniz's custom reader), so a path outside the
  ANSI code page opens on Windows. Synchronous; constructs `QFile`s, so not
  for a raw OS thread that claims to be Qt-free (`twqtfree.h`).

- **Into a project, ONE folder** (QBX-373): every caller that extracts into
  the project asks `smediadrop::archiveFolderInProject( zip, project )` for
  `<project dir>/media/<archive name>/` (sanitised, never hidden; "" for an
  untitled project) -- `map-drum-folder` over a zip (objects/sampler inv. 42)
  and `import-into-project`, a zip dropped on the asset store (shell inv.
  89) -- so the same zip always lands in the same folder and reuses it.
- **"Archives" is a media category** (QBX-373, `smediatypes.h`):
  `smedia::Archive` = 4, spelled `archives`, whose one suffix (`kArchive`) is
  `zip` -- what this decompressor reads, and nothing it cannot.

Gate: `media_archive_test` (every archive generated in the test by
`app/testkit/stestzip.h`, which writes the format by hand so an entry can
claim Deflate64 or carry the encrypted flag) and `vault_zip_import.qxa`.

### `SDelayedLocalSource` — TEST ONLY

Registered as `testdelay` **only when `SMARAGD_MEDIA_TEST_SOURCE=1`**. It
inherits the local walk verbatim and differs in three methods: `id()`, `caps()`
(it reports `NeedsFetch`, which is the whole point — that is what makes the
browser emit a `media:` payload) and `fetch()` (a `QTimer`, a copy, a
configurable delay and a configurable failure). Gate 3 has no network, so
without it the deferred branch could only be tested against a real server's
timing. Same instinct as `twtestclap`.

## Knobs

| Knob | Effect |
|---|---|
| `SMARAGD_MEDIA_CACHE_DIR=<path>` | Relocates the fetch cache. Read ONCE per process, and it WINS over the shell's injection — the knob exists so `ctest -j4` can isolate four processes, and a later injection winning would defeat that. |
| `SMARAGD_MEDIA_CACHE_DIR=off` | Disables it: every lookup misses, `publish()` returns the fetched temp unchanged, nothing is reused. The result is unchanged, only slower — the same contract `SMARAGD_SIDECAR_DIR=off` has. |
| `SMARAGD_MEDIA_TEST_SOURCE=1` | Registers `SDelayedLocalSource` as `testdelay`. A user must never find "Delayed local (test)" in the source combo, which is why this is a runtime knob and not a build flag. |
| `SOpt::MediaCacheCapMB` | The LRU cap in MB, 2048 by default, pushed down by `SApplication::initMediaLayer()` because app_core cannot see `SSettings`. `<= 0` means no cap. |

## How to test

`ctest -R media_source_test` (gate 1, local provider),
`ctest -R media_cache_test` (gate 3, the cache and the project copy, including
the four-process AC 8 check that this binary drives by re-execing itself),
`ctest -R webdav_source_test` (gate 4, WebDAV connector), and the qxa cases
`media_drop_deferred` (gate 3 end to end, through the REAL drop handler),
`media_webdav_browse` and `media_webdav_drop` (gate 5c: the dock browsing a
REAL registered WebDAV source over a real TCP socket, and a drop out of it
whose rendered audio is asserted). Every media qxa case declares in its
header which `media/*` keys it OWNS; only `media_drop_deferred` (an 800 ms
wall-clock window) and the Windows-only `dpapi` pair are still `RUN_SERIAL`
(QBX-343). The local fixture
tree is committed at `smaragd/tests/media/` and its shape is what makes every
count a closed form:

```
tests/media/lib/kick.wav          768044 bytes (a copy of test_sawtooth.wav)
tests/media/lib/snare.wav         768044
tests/media/lib/notes.txt         the thing the Audio filter must omit
tests/media/lib/sub/hat.wav       768044
tests/media/lib/sub/deep/tom.wav  768044
```

Four wavs in total, two of them directly in `lib/`. The batching, cancel and
mid-walk-destruction cases build a LARGER tree in a `QTemporaryDir` at run
time, because a five-entry fixture cannot produce more than one 200-entry
batch and the real batching rule is the thing worth gating.

`webdav_source_test` builds every fixture PROGRAMMATICALLY against
`SWebDavStub` (`main/testkit/src/swebdavstub.{h,cpp}`) rather than a committed
tree, because the shapes it needs -- a directory with a space and a `#` in a
name, a wide 8-subdirectory tree for the concurrency-cap assertion, a
5000+-entry directory for the truncation assertion -- are cheaper to build at
run time than to commit, and the stub binds `127.0.0.1:0` (an OS-assigned
port), which is what keeps it safe under `ctest -j4`.

## Known debt

Gate 3's, first:

- **Undo of a deferred drop leaves the project copy behind** (above). Accepted
  and documented; *Cleanup...* is the housekeeping route.
- **AC 5 — the project CLOSED or SWITCHED — is not reachable from a qxa
  script.** No verb closes or swaps the current project (`load-project` loads
  INTO the existing `SProject` object rather than replacing it), so the cancel
  wired on `setCurrentProject` and the pending entry's own project-identity
  check are code-reviewed and unexercised by the suite.
- **No real network fetch is exercised anywhere in gate 3.** `testdelay` copies
  a local file; what is under test is the deferred BRANCH, never the physics of
  a download. Nothing here has ever run against a server.
- **The cache is trimmed only on a drop.** `evictToCap()` is called from
  `finishPlacement`, so a cache that goes over its cap and is then never dropped
  into again stays over it. There is no periodic sweep and none at startup.
- **`SOpt::MediaCacheCapMB` has no UI control.** It is read at startup from
  `smaragd.ini`; only a hand edit or `set-option` writes it.
- **A cache reference is never relocated at SAVE time** (§B.6, §F): a clip placed
  while the project was unsaved keeps its absolute cache path, and saving
  afterwards does not copy it in. The warning at drop time is the whole of the
  mitigation.

- `cancel()` cannot interrupt a walker blocked inside one `stat()` (inv. 1,
  local provider only -- `SWebDavClient::cancel()` has no equivalent gap, it
  `abort()`s a real `QNetworkReply`).
- `truncatedCount` is a lower bound (inv. 4).
- ~~No provider is registered anywhere yet.~~ **Closed by gates 2 and 5b**:
  the dock registers the local source at construction and
  `SMediaAccountManager` registers one `SWebDavMediaSource` per persisted
  Nextcloud account. `SMediaRegistry` is now exercised by the qxa cases as
  well as by `media_source_test`.
- The `kMaxSearchEntries` / `kMaxSearchDepth` truncation paths are NOT gated by
  gate 1's local provider: reaching either needs 5000 files or a 13-deep tree
  built at run time, and neither is worth the seconds it costs there. Gate 4
  DOES gate `kMaxSearchEntries` for WebDAV (a single big PROPFIND response is
  cheap to build), but not `kMaxSearchDepth` -- a 13-deep stub tree needs 13
  real PROPFIND round trips per branch and was judged not worth the seconds
  either. The batching, cancel, supersession and mid-walk-destruction paths ARE
  gated for both providers.
- **CLOSED by gate 5c.** This bullet used to read "`SWebDavClient`/
  `SWebDavMediaSource` are UNIT-TEST ONLY (gate 4) -- no account, no
  credential, no UI, no qxa case has ever driven them". `qxa.media_webdav_browse`
  and `qxa.media_webdav_drop` close it: the dock browses and searches a real
  registered WebDAV source, and a drop out of it places a clip whose rendered
  audio is asserted. What remains ungated is the SERVER, not the client -- see
  the note at the top of this file and the bullet below.
- Not gated by gate 4, named plainly rather than implied: a real Nextcloud
  server (TLS, real app-password auth, redirects, rate limiting -- manual
  runbook only, §C.6 of the proposal), network physics (throughput, latency, a
  flaky link), a resumed/partial transfer (not implemented at all), and a very
  large download's memory behaviour (the stub serves fixtures up to ~200 KB;
  nothing here streams to disk in a way that would behave differently at
  100 MB, but that claim itself is untested).

## The copy rules, run over a whole project (`materialiseIntoDir()`)

`smediadrop::collectExternalMedia()` (2026-08-22) copied every sample the
project referenced from outside its folder into `<projectDir>/media/`. Since
plan 59 V3 (QBX-360) that pass is the shell's `make-self-contained`
(`sselfcontained.cpp`, shell inv. 83): it also covers VAULT references and
sampler layer sources, which this module cannot see (`media` depends on
`model` only), and it is ONE UNDOABLE STEP. What stays here is the part
every copy shares, `smediadrop::materialiseIntoDir( localPath, name, dir,
mayReuse, why )`:

* sanitised for this file system (`sanitiseFileName`);
* a collision NEVER overwrites: `"name (2).ext"`, … up to 999;
* the same BYTES already under a candidate name are REUSED (so a repeat pass
  costs nothing and a redo makes no second copy), unless the caller's
  `mayReuse` says no for that path (make-self-contained forbids a name
  another extern file already holds: two references may not share one
  dictionary key);
* "" and `why` on a failure; it never falls back to the source.

`materialiseIntoProject()` is the drop's wrapper (into `<projectDir>/media/`,
falling back to the source with a warning, as before). `make-self-contained`,
`export-bundle` (into `<bundle>/media/`) and `export-sampler-program` (into
`<folder>/audio/`) call `materialiseIntoDir` directly, so there is one set of
copy rules (plan 38 §B.6), not four.

`bringIntoProject( path, project )` (QBX-380, shell inv. 92) is the wrapper
for a LOCAL file dropped from disk -- an OS drop or a local browser row, on
the arranger or in the sampler editor: an untitled project uses the file
where it lies (absolute; it never builds a path from the empty
`projectDir()`), a file inside the project's folder (canonical paths) is used
IN PLACE, anything else is copied by `materialiseIntoDir` into
`<projectDir>/media/`; a failed copy is `Failed` with `why`, never a fallback
to the source. It returns HOW (`copied`, `in-place`, `untitled`, `failed`)
so each caller words its own status line.

Which items are "outside" is `SProject::externalMediaPaths()`, not a rule
restated here -- including its two contractual answers, that a SUBDIRECTORY of
the project folder counts as inside and that an untitled project reports empty.

Gates: `collect_external_media.qxa` and `collect_external_media_missing.qxa`
(through the testkit verb, which runs `make-self-contained`),
`self_contained_vault.qxa`, `self_contained_sampler_source.qxa`,
`bundle_import_vault.qxa`, `export_sampler_program.qxa`.

