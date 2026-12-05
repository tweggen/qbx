# Proposal 59 — The user vault

**Ticket:** QBX-353. **Status:** PROPOSED (2026-12-03). The decisions in §1
are the author's, from an interview held the same day in six rounds; each
round is logged in thinktank as stated conventions. §8's questions were
answered the same day (logged on QBX-353). Nothing is built. Written against
`origin/main` `103b17d7`.

**Why.** The author: *"presets should be part of your personal vault of sonic
treasures."* Presets were deferred until the storage underneath them is
planned. Today nothing in qbx belongs to a USER across devices: "per-user"
means this OS account's INI on this machine. This plan defines that storage:

- the **vault**: one personal folder that follows the user between devices
  and holds samples, presets, templates and work-style preferences;
- how projects and presets **refer** to what is in it;
- how anything is made **self-contained** for sharing.

Presets themselves (plugin states, sampler programs, chains, templates) get
their own plan on top of this one. Here they appear only as vault items and
reference holders.

## 0. Reading list

- Plan 38 (media browser): the `SMediaSource` ABI, the cache (§B.6), the
  Nextcloud/WebDAV connector (§B.7), credentials (§B.8), what was built (§I).
- Plan 32 (project versioning, draft): `SFilePathRef`, named roots (§C.2),
  "large media is never duplicated", open questions §G.
- Plan 27 (analysis sidecars): the content-hashed sidecar store and
  `tw/core/twcontenthash.h`.
- Plan 56 and nassau-digital `docs/DESIGN.md` §8, §10 and §12: sampler
  libraries (base + overlay, `libraryVersion`, drift), and the exported
  program shape (program plus `audio/`).
- Plan 54 (plugin identity) §4.1: a state chunk is valid for the binary that
  wrote it.
- Plan 51 §2–3 and `tools/check_product_name.py` job 2: the frozen identity
  keys (the QSettings tuple and the `QStandardPaths` roots).
- `smaragd/main/model/include/app/model/sfilepathref.h`, `SProject::externalMediaPaths()`
  (`sproject.h`), the media CONTRACT (`collect-external-media`, the cache) and
  the shell CONTRACT, inv. 42–47 (secret store).

## 1. The author's decisions (2026-12-03)

| # | Decision |
|---|---|
| D1 | **Sync.** The vault is a plain local folder, moved between devices by whatever sync tool the user already runs (a Nextcloud client, Syncthing, a NAS share). qbx writes it so a sync tool never sees a conflict it caused (§3.11). A built-in WebDAV sync on the same layout comes later, for devices without a sync client such as Android, fetching per item on demand (§3.13). |
| D2 | **Contents.** Presets, samples, templates and preferences. |
| D3 | **References and copies.** A project or a preset may REFERENCE a vault item, so a personal sampler preset over a large collection never duplicates it. It may also hold its own COPY. Anything meant to be shared can be made self-contained on demand. *(This revokes round 1's "always a copy".)* |
| D4 | **Identity is the content hash of the file's BYTES**, as in Git LFS, not of decoded audio. |
| D5 | **The index is rebuilt per machine.** The synced folder holds only user files and small per-item sidecars, never a shared index file. |
| D6 | **References are vault-only.** A vault preset or a project references vault items by hash, or holds copies. It never newly references an outside file by path; a third-party library is added to the vault first. |
| D7 | **Old path references stay readable and are never newly written.** The self-contained banner lists what remains, and a command converts it, either by adding it to the vault or by collecting it into the project. |
| D8 | **Entry.** Content enters the vault by explicit "Add to vault", by zip or folder import, and by files placed in the vault folder from outside, which are picked up, hashed and indexed. A file dragged in from disk (not from the vault) is **copied into the project**, as the media browser does today; it does not enter the vault. Zip/folder import into the vault supersedes QBX-351's "extract into the project", which stays as the interim until the vault exists. |
| D9 | **Preferences.** All work-style preferences roam, audible ones included (solo scope, auto-fade, record-mode defaults). Machine facts (audio device, MIDI ports, paths, the plugin scan) stay in today's INI. Roaming preferences are **one small file per preference group**, and the newest write wins per group. |
| D10 | **One personal vault.** Shared and band vaults are a later question. |
| D11 | **Plugin presets across versions.** A vault plugin preset records its plugin's identity and version. On another version it loads and reports the mismatch, as library drift is reported. A missing plugin greys it with the reason; it is never discarded. |
| D12 | **Templates.** Project templates (File > New from template), track templates (a track or folder with its chain, sends and settings) and chain presets (a plugin chain with states, applied to a track). |
| D13 | **Layout.** The user's own folders, which qbx never reorganises. qbx adds only a hidden sidecar per item and its own `.prefs/`, `Presets/` and `Templates/`. The vault stays usable from a file manager or another DAW. |
| D14 | **Finding.** A "Vault" source in the media browser, user tags stored in the item sidecars (so they roam), and incremental search over names, folders and tags. Search by sound is not in scope. |
| D15 | **Deleting a referenced item** warns with the users qbx knows of, then moves the item to `.trash/`. Because references are by hash, a restore brings every user back. |

Industry comparison that informed D3–D6 (author's question, round 2):
- Kontakt `.nki` points at samples by path within a library, and "monolith"
  `.nkm` is the self-contained form.
- Ableton's "Collect All and Save" chooses which sources to copy in, and Live
  Packs are the shareable form.
- Unity identifies assets by GUID, independent of the path; Unreal leaves
  redirectors when an asset moves.
- Git LFS stores a pointer (hash, size) in the repository and the bytes in a
  store.
- USD asset resolvers turn logical names into site paths.

The common shape is a stable identity in the document, a per-machine resolver,
and an explicit make-self-contained step. That is what §3 builds.

## 2. What exists (the inventory, 2026-12-03)

**Machine-local, built:**

- **The INI.** `QSettings( IniFormat, UserScope, "Smaragd", "smaragd" )`,
  written in `ssettings.cpp` and `smediaaccountmanager.cpp`. It holds machine
  facts, window layout, work-style preferences and the "use as default for new
  projects" seeds (QBX-167/192/350). Each seed is copied into `SProjectProps`
  once, when a project is created.
- **The plugin scan cache:** `<configDir>/plugincache.vN.json`.
- **The media cache:** `<configDir>/mediacache/`. It is keyed by SOURCE
  identity (`sha1(sourceId + path + etag|mtime + size)`), not by bytes, and is
  an LRU with a 2 GB cap. Only the open project's extern files are pinned.
- **Analysis sidecars:** `CacheLocation/sidecars`, content-addressed by
  MurmurHash3 x64-128 of the DECODED PCM. This is a cache key and not a
  security primitive (`twcontenthash.h`). It is derived data, safe to delete,
  and shared across projects.
- **The secret store:** DPAPI, Keychain, libsecret. It is bound to the user
  and the machine by design (shell inv. 43/45), and a secret never enters a
  `.qxp`.

**Remote, built (plan 38):** a read-only Nextcloud/WebDAV source. A drag
fetches the file into the cache and submits `add-sample` over a LOCAL path. A
saved project copies the file into `<project>/media/`. No `media:` reference
is ever stored. TLS has never run in a gate, and the manual gate against a
real server is still pending.

**References from a project, built:**

- `SFilePathRef` stores a path project-relative, else `~`-relative, else
  absolute.
- Missing files become placeholders that keep their clips and their stored
  spelling.
- `SProject::externalMediaPaths()` is the self-contained check, and
  `collect-external-media` copies into `media/`.
- Sampler layer `file:` sources are not `SExternFile`s. They are outside the
  self-contained check and outside collect, and they resolve against the
  project, not against a library file (`ssamplerprogram.cpp`).
- A sampler library is snapshotted into the `.qxp` (base + overlay), and a
  load never re-reads it.

**Tensions this plan resolves:**

- **Duplication.** Plan 32's "never duplicate" against everything built so far
  copying files in. D3 answers it: references avoid duplication, and copying
  is the explicit sharing step.
- **Two hash keys, neither roaming.** D4 adds a third, the identity of bytes,
  for a different job. The sidecar key stays what it is.
- **Machine-bound credentials.** They don't matter for D1's folder; they
  return with WebDAV sync (§3.13).
- **Sampler files outside the self-contained machinery.** Fixed in V3.

## 3. Design

### 3.1 Where the vault is

- One folder. On first use a dialog proposes `<Documents>/Smaragd Vault` and
  lets the user pick another folder; nothing is created until the user
  confirms (§8.1). It can be changed later in Options.
- Its path is a **machine fact**, stored in the INI under
  `vault/path`, because the same vault sits at different paths on different
  devices.
- `SMARAGD_VAULT_DIR` relocates it for tests, in the pattern of
  `SMARAGD_SIDECAR_DIR` and `SMARAGD_PLUGIN_CACHE_DIR`. `off` disables the
  vault.
- The frozen identity keys and the `QStandardPaths` roots do not move (plan
  51): the vault is a new, separate location, never a renamed one.
- The vault carries a **vault id**, a random UUID in `.vault/id`, written once.
  It tells two vaults apart (a second device whose sync isn't set up yet) and
  lets a reference say which vault it came from.

### 3.2 Layout (D13)

```
<vault>/
  .vault/id                    the vault id (written once, never rewritten)
  .vault/format                layout version, "1"
  .prefs/<group>.json          roaming preferences, one file per group (§3.10)
  .trash/                      deleted items, with their sidecars (§3.12)
  Presets/ Templates/          qbx's own folders, laid out by the presets plan
  <anything else>              the user's own folders and files, untouched
  .../<name>.<ext>.qbxv        the sidecar beside each item qbx knows (§3.4)
```

- qbx never moves, renames or rewrites a user file. It writes only `.vault/`,
  `.prefs/`, `.trash/`, its own two folders, and sidecars.
- Sidecars sit beside their item, so a user who moves a file in a file manager
  and moves its sidecar along keeps its tags. A user who moves only the file
  loses nothing that matters: identity is the hash, and the index re-pairs the
  sidecar by hash (§3.5).

### 3.3 Identity (D4)

- **SHA-256 of the file's bytes**, through `QCryptographicHash`, so there is
  no new dependency.
- Not `twcontenthash`: it hashes decoded PCM, it is a cache key, and its own
  header says it is not a security primitive. Identity across a user's whole
  library, and across bundles shared with others, wants a collision-resistant
  hash over exactly what is copied. Git LFS uses SHA-256 for the same reason.
- The written form is `sha256:<64 hex>`.
- Hashing a large collection costs time, so the index hashes lazily, in the
  background, and caches by (path, size, mtime) (§3.5). A reference is only
  ever MADE to a hashed item; "Add to vault" hashes before it returns.

### 3.4 The item sidecar

The sidecar is `<file>.qbxv`, a small JSON file written atomically (§3.11).

```json
{ "format": 1, "hash": "sha256:…", "size": 123456,
  "tags": ["kick", "dusty"], "note": "", "added": "2026-12-03T…Z" }
```

- Only the user's own metadata and the hash live here.
- Derived data (analysis, waveform overview) stays in the machine-local
  sidecar store, keyed as today.
- A file without a sidecar is a valid vault item once it is hashed: dropping
  files in (D8) writes a sidecar only when the user tags the item, or at
  "Add to vault".

### 3.5 The index (D5)

- **Per machine:** `CacheLocation/vault/<vault id>/index`. It is rebuilt from a
  scan, never synced, and safe to delete.
- It maps hash → the current path(s), and path → (size, mtime, hash), so a
  rescan rehashes only what changed. It also holds tags and names for search.
- A file system watcher plus a rescan at startup picks up files placed from
  outside (D8), including those a sync tool brings in.
- Two files with the same hash are one item, with two locations. The index
  notes the duplicate and the UI can show it. Neither file is touched.

### 3.6 The reference a project or a preset stores (D3, D6)

```xml
<vaultref hash="sha256:…" size="123456" name="Kick 01.wav"
          hint="Drums/Analog/Kick 01.wav" vault="<vault id>"/>
```

- `hash` is the identity. `size` is a cheap first check. `name` and `hint`
  (the last known path inside the vault) exist for humans and for the
  missing-item dialog; they are never used to resolve. `vault` is
  informational.
- It appears wherever a path appears today: an extern file entry, a sampler
  layer source (`src="vault:sha256:…"` in the program's value syntax), a
  preset's sample list.
- This is NOT a stored `media:`/`smedia:` URI (plan 38 never stores those). It
  is a new reference kind, resolved locally (§3.7).
- Writing: a NEW placement from the vault writes a `vaultref`. A placement from
  disk copies the file into the project (D8) and writes a project-relative path,
  as today. Nothing new writes an outside path (D6/D7).

### 3.7 Resolution

- On load, each `vaultref` resolves through the index to a local path, and
  everything downstream sees a LOCAL path. Placement still ends in `add-sample`
  over a local path (plan 38's rule); the sampler decodes a local file as it
  does now.
- An unhashed index entry whose size matches is hashed on demand before the
  load gives up.
- **Missing:** no vault, no index entry, or a hash mismatch. The existing
  placeholder applies: clips kept, the reference saved back verbatim, reported
  once. The report gives `name`, `hint` and the hash.
- **"Find missing"** searches folders the user picks for a file with that hash
  (exact, unlike name matching). Found files can be added to the vault.

### 3.8 Self-contained and export (D3)

- **Make self-contained** copies every referenced vault item into
  `<project>/media/` and rewrites those references to project-relative paths,
  in one undoable step.
  - It extends `collect-external-media`, and old outside paths (D7) are
    collected in the same pass.
  - **It covers sampler layer sources too**, which closes the gap in §2.
  - Duplicate names get "(2)", the same bytes reuse an existing copy, and
    nothing is overwritten: plan 38's rules.
- **The self-contained banner and `externalMediaPaths()`** count vault
  references and sampler sources as external. A project is self-contained only
  when it references neither.
- **Export** writes a bundle for another user: a folder (or a zip, once zip
  writing exists) with the project or preset and a `media/` holding every
  referenced item. For a sampler program this is nassau-digital DESIGN §10's
  "program plus `audio/`". Export never changes the source project.
- **Import of a bundle**: its `media/` can go into the vault (hashed, so items
  you already have are recognised) or stay with the project. The user chooses.

**As built (V3, QBX-360, 2026-12-05).** Shell CONTRACT inv. 83 holds the
rules; what the build had to decide that this section leaves open:

- *Undo and the files.* One undo puts every reference back (extern file
  keys, vault references, sampler program states, byte for byte); the COPIES
  STAY in `media/`. No undo step deletes a file, and a redo is the pass again,
  which reuses them by their bytes.
- *A library instance.* A `src` its overlay wrote is rewritten where it
  stands (its `.was` kept); a `src` its base supplies gets an overlay
  set-layer (sampler inv. 35). The base is never written.
- *Export* is written through a serialization rewrite, so the project
  changes in no way. It is refused, writing nothing, on an existing file or
  an item missing on this machine. Folder only: no zip writer exists.
- *Import* opens the bundle where it is; "into the vault" then makes each file
  of its `media/` a vault item (by hash when the vault has the bytes, else a
  copy into a folder named after the bundle) in one undoable step, and leaves
  the bundle's own `media/` alone.
- *A sampler program export* is the program the instance plays plus
  `audio/`; a live asset link is refused (baking it is not built), and
  playing the file back in qbx still resolves its `file:` sources against the
  project (§2).

### 3.9 Entry (D8)

- **Add to vault** is a command on a clip's file, a sample in the media
  browser, a sampler layer, and later a preset. It copies the file into a vault
  folder the user picks (default `Inbox/`), hashes it, writes its sidecar, and
  offers to rewrite the project's reference to a `vaultref`.
- **Zip or folder import** unpacks into a new folder of the vault named after
  the archive, then hashes and indexes it. It uses QBX-351 stage 4's
  decompressor (miniz; Deflate64 and encrypted entries are refused with a
  reason). The drum auto-mapper (QBX-351) can then map from there, writing
  `vaultref` layers.
- **Placed from outside** (a file manager or a sync tool): picked up by the
  index (§3.5).
- **Converting old projects** (D7): the banner's command offers, per outside
  file, either "add to vault and reference" or "collect into the project".

**As built (V4, QBX-361, 2026-12-05).** Shell CONTRACT inv. 87 holds the
rules; the author's zip decision of the same day settled the decompressor
(miniz, MIT, vendored; Deflate64 and encrypted entries refused with a reason;
ONE decompressor, `app/media/smediaarchive.h`, shared with QBX-351 stage 4)
and the destination (it follows where the user imports to: into the vault a
new vault folder named after the archive, into a project the project's
folder). What the build had to decide that this section leaves open:

- *Bytes the vault already holds* are not copied again by "Add to vault":
  the item is that one, wherever it is (by hash, as V3's bundle import does),
  and the report says so. The folder the user picked is used only for a new
  copy.
- *The reference* is one undo step over every clip and sampler layer that
  names the file by path; undo leaves the vault copy (no undo step deletes a
  file). A sampler layer's "Add to vault" (the editor's zone menu) takes the
  files of the selected zones' layers.
- *An import* is always a NEW folder ("<name> (2)" when taken), is hashed and
  indexed before it returns, writes no sidecar (§3.4), and is not an undo
  step. A single top folder inside an archive is kept as it is ("My Kit/My
  Kit/..."): stripping it is a question left to the author.
- *The conversion dialog* defaults each file to "Add to vault and reference"
  when a vault exists, else "Collect into the project" (the vault choice
  greyed); "Leave as it is" is the third choice. One undo step for all.
- *Zip files in the media browser*: the browser's suffix filter (audio /
  MIDI) does not show `.zip` rows, so a zip is imported from File > Import
  Zip into Vault...; the browser's row menu imports a FOLDER, and a `.zip`
  row when the filter is off.

### 3.10 Roaming preferences (D9)

- `.prefs/<group>.json`, one file per group, for example `metronome`, `mixer`,
  `sampler`, `recording`, `ui-style` and `new-project-defaults`. Which INI key
  belongs to which group, and which keys are machine facts, is a table in the
  shell CONTRACT, gated by a test that fails when a new key is in neither
  list.
- Each file is written whole and atomically, and the newest write wins per
  group. A sync tool's conflict copy of a group file is ignored and reported
  once (§3.11).
- **Precedence:** vault group file, then the INI value, then the built-in
  default. On first use, the INI's current work-style values are copied into
  the vault once.
- With no vault, or `SMARAGD_VAULT_DIR=off`, everything reads the INI as
  today.
- Audible preferences roam too (D9). The new-project seeds are still copied
  into each project at creation, so existing songs never change. Solo scope
  remains the one per-user rule that renders differently, and it now does so
  consistently on all the user's devices.

### 3.11 Writing so a sync tool never conflicts

- Every qbx write is a whole-file atomic replace (`QSaveFile`): no partial
  files, no in-place edits, no lock files.
- qbx rewrites only files it owns: sidecars, group files, `.vault/format`.
  `.vault/id` is written exactly once.
- Each item's metadata is in its own sidecar, and each preference group in its
  own file, so two devices editing different things never touch the same file.
- Conflict copies made by sync tools (Nextcloud's `(conflicted copy …)`,
  Syncthing's `.sync-conflict-…`, Dropbox's `(… conflicted copy …)`) are
  recognised by pattern. They are not indexed as items, and the user is told
  once, naming both files.

### 3.12 Trash (D15)

- Deleting a vault item moves it, with its sidecar, to `.trash/<date>/…`, and
  the trash keeps the item's original path.
- Before that, qbx warns with the users it knows of: the open project, recent
  projects, and vault presets and templates (the index can list their
  `vaultref`s). Projects qbx has never seen can't be known, and the warning
  says so.
- Restore puts the item back; references are by hash, so every user resolves
  again. Emptying the trash is explicit.

*(Built, QBX-363, 2026-12-05; shell CONTRACT inv. 84. Decisions the build
made: a second delete of the same path on the same day goes to
`.trash/<date>-2/…`, so no entry is overwritten; a restore refuses when a file
is already at the original path; a document "uses" an item when its text names
the item's hash, which covers clips, sampler layers and any preset format that
spells the hash; the open project is checked in its unsaved state. Not built:
any menu or button. This section places the delete in no UI, and the Vault
source of §3.14 (V5), where a user would meet an item, does not exist yet; nor
is there a UI to list or restore the trash. The verbs and
`SVaultTrashDialog` are what that UI will call.)*

*(UI built, QBX-370, 2026-12-05, the author's decision of that day: the trash
lives in §3.14's Vault view. Right-click a vault item → "Move to vault
trash…" (the known-users warning); a "Trash" folder at the bottom of the
view's root, read from `.trash/` on disk (the index keeps skipping it),
lists the date folders, each listing its items by original path, with
"Restore" (a refusal is shown with its reason); "Empty trash…" on the Trash
folder, behind its own confirmation, greyed while empty. Trash items are
browse-only: not draggable, not taggable, and never searched -- a search
inside the Trash is refused with the reason. Decisions the build made: the
Trash folder shows even when empty; the media-type filter applies inside it
as everywhere; a folder offers no delete. Shell CONTRACT inv. 88; the
dock's menu is a generic provider hook, mediabrowser CONTRACT item 13.)*

### 3.13 Later: built-in WebDAV sync (D1)

- For devices without a sync client. It reuses plan 38's connector, which has
  to gain write-back, Login Flow v2 or token authentication, and a gated TLS
  path.
- It uses the same layout and the same hashes. It fetches items on demand, by
  `hash` and `hint`, because a phone can't hold a large collection.
- Credentials stay per device (shell inv. 43/45), so each device signs in once.
- This is a separate milestone with its own plan section once the folder vault
  is in use.

### 3.14 The media browser's "Vault" source (D14)

- A new `SMediaSource` with `CanBrowse | CanSearch` and no `NeedsFetch`: it is
  local.
- Browsing follows the folder tree; search covers names, folders and tags from
  the index.
- A drag from it places a `vaultref`, not a copy (D3). A modifier key places a
  copy into the project instead.
- Tagging edits the sidecar.

*(As built, QBX-362, 2026-12-05: the source lives in the shell beside the
index and shows the index's items, so what is hidden is decided in one place;
a row's drag payload is `vaultitem:<vault path>`, placed by `place-vault-item`
(a reference) or, with Alt held at the drop, `place-vault-item copy="1"` (a
copy into `<project>/media/`; refused in a never-saved project). Search terms
are AND-ed over name, folder and tags. Tagging goes through the panel's
`tagRowNamed()` seam to `SVaultIndex::writeSidecar()`, keeping the note; the
tag-editing UI's form was left open for the author. Shell CONTRACT inv. 86.)*

## 4. Invariants

1. Identity is `sha256` of the file bytes. A reference never resolves by name
   or by path.
2. qbx never moves, renames or rewrites a user file in the vault.
3. Nothing in the synced folder is rewritten by more than its owner: no shared
   index, and no file shared between items or between preference groups.
4. A `vaultref` resolves to a LOCAL path before anything downstream sees it.
   Placement stays `add-sample` over a local path.
5. A missing reference is a placeholder that keeps its clips and is saved back
   verbatim. It is never dropped and never rewritten.
6. Nothing new writes an outside path (D6). Old ones are read and saved back
   verbatim until converted (D7).
7. "Self-contained" means no `vaultref`, no outside path, and no outside
   sampler source.
8. The frozen identity keys and `QStandardPaths` roots never move.
9. With no vault (or `off`), qbx behaves exactly as it does today.

## 5. What does not change

- The sidecar analysis store and its PCM hash.
- The media cache and its keys.
- The secret store.
- The `.qxp` reading of every existing reference kind.
- Plan 38's drop path: placement over a local path, copy into the project for
  non-vault sources.
- Sampler library snapshots: a library from the vault is still snapshotted into
  the project; the vault is where its file lives.

## 6. Milestones

| M | What | Depends on |
|---|---|---|
| V0 | Vault location, `.vault/id`, `SMARAGD_VAULT_DIR`, the Options entry; no behaviour change without a vault | — |
| V1 | Index: scan, lazy SHA-256, watcher, sidecar read/write, duplicates, conflict-copy recognition | V0 |
| V2 | `vaultref` in the model and the `.qxp`: write on vault placement, resolve on load, missing placeholder, "find missing" by hash | V1 |
| V3 | Make self-contained and the banner, extended to vault refs AND sampler layer sources; export bundle; bundle import | V2 |
| V4 | Entry: Add to vault, zip/folder import (shares QBX-351 stage 4's decompressor), old-path conversion | V2 (+ QBX-351 stage 4) |
| V5 | Media browser "Vault" source: browse, tags, search, drag as reference | V1, V2 |
| V6 | Roaming preferences: groups table, `.prefs/`, precedence, first-use migration, conflict handling | V0 |
| V7 | Trash with the known-users warning | V1, V2 |
| — | Presets plan (plugin presets, sampler programs, chains, track/project templates) on V2/V3 | V3 |
| — | Built-in WebDAV sync (§3.13) | V1–V3 in use |

## 7. Gates (per milestone, in the project's usual form)

- **V1.**
  - A generated folder, in which every file is a generated tone or byte
    pattern (no third-party samples), indexes to the expected hashes.
  - A file renamed outside is found again by hash.
  - A changed file is rehashed and an unchanged one is not; a counter shows it.
  - A conflict copy is recognised and not indexed.
- **V2.**
  - A `vaultref` round-trips save → load.
  - The reference survives moving the file inside the vault.
  - A missing item becomes a placeholder and is saved back byte-identical.
  - A size match with a hash mismatch is reported, not used.
- **V3.**
  - "Make self-contained" leaves `externalMediaPaths()` empty for a project
    with vault refs, outside paths AND sampler layer sources, and the project
    renders the same before and after (`assert-file-identical`).
  - One undo restores the references.
  - An export bundle opens and renders identically with the vault disabled.
- **V4.** Watch the case fail without the feature in each of these:
  - Add to vault hashes and rewrites the reference.
  - Zip import lands in a new vault folder.
  - A refused Deflate64 entry is reported.
- **V5.** The source seam, as plan 38's gates: browse, search by tag, and a
  drag places a `vaultref`.
- **V6.**
  - Precedence: vault, then INI, then default.
  - The every-key-is-classified test.
  - One device's write to one group leaves the other groups byte-identical.
- **V7.**
  - Delete, then restore, and every reference resolves again.
  - The warning names the open project.

Sabotage each claim, as usual, and state per milestone what is not gated. The
real sync tools are never gated: only their conflict-copy file names are.

## 8. The author's answers to the open questions (2026-12-03)

1. **Vault location: ask on first use.** The first time anything needs the
   vault, a dialog proposes `<Documents>/Smaragd Vault` and lets the user pick
   another folder, for instance one a sync client already syncs. Nothing is
   created until the user confirms. This replaces §3.1's silent default.
2. **SHA-256 of the bytes**, as §3.3 proposes. The sidecar MurmurHash cache key
   stays separate and unchanged.
3. **A drag from the Vault source places a reference**, and a modifier (e.g.
   Alt) places a copy into the project, as §3.14 proposes.
4. **Make self-contained works in place and is undoable**, like
   `collect-external-media`, as §3.8 proposes. There is no separate "save a
   self-contained copy as…".
5. **Window and dock layout stay a machine fact.** The roaming groups (§3.10)
   are:
   - recording and new-project defaults (record mode, auto-fade, count-in,
     metronome, the default range and the other new-project seeds);
   - mixer and sampler (solo scope, sampler default view, mixer display
     options);
   - look and feel (theme, mouse, editor preferences, log settings);
   - the media browser's options. Accounts and secrets stay per device.
   *(Correction, QBX-365, 2026-12-05: `midi/chaseNoteOns` roams in the
   recording group; V6 had filed it as a machine fact. And the Options
   dialog's OK writes only the controls the user changed, so a vault value
   this build cannot offer survives an untouched OK.)*
6. **The delete warning knows** the open project, recent projects, and vault
   presets and templates, and says that projects qbx has never seen can't be
   checked (§3.12). There is no registry of referencing projects, since it
   would add writes into the synced folder on every save.

## 9. Relation to other work

- **QBX-351** (drum auto-mapper): stage 4's zip extraction goes into the
  project as an interim and becomes V4's vault import. The mapper writes
  `vaultref` layers once V2 lands.
- **Presets**: a later plan, on V2/V3, honouring D11 and D12.
- **Plan 32**: its named roots (`${STUDIO_LIB}`) are not needed for user
  content, since the vault and the hash replace them. Whether plan 32 still
  wants them for studio NAS media is plan 32's own question. Its "never
  duplicate" holds for references, and copying is the explicit sharing step
  (D3).
- **Plan 38**: the Vault source is a fourth `SMediaSource`. The WebDAV
  write-back belongs to §3.13.
