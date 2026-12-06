# app/mediabrowser — CONTRACT

Purpose: the Media Browser DOCK (proposal 38 gate 2) and nothing else — a
source picker, a media-type checkbox menu, an editable path, a debounced
search box with a recurse checkbox, a tree that serves as both the browse tree
and the flat search result list, an inline error banner with Retry, and a
footer carrying the counts, the truncation and the busy flag.

Public headers: `app/mediabrowser/smediabrowserpanel.h`.

Layer: **app_ui**, at the rank of `pluginui` / `eventui` — a UI slice hosted by
the shell. The provider layer (`app/media`, app_core) is a DIFFERENT module and
no widget may ever appear in it.

App edges: `media` (the provider ABI it drives), `shell` (`SSettings`),
`servicesui` (`SOpt` — the module that OWNS the per-user option table; a second
spelling of a key is how a setting silently stops round-tripping), and
`actions`, declared for gate 3's deferred placement. **It must never reach
`app/timeline`**: the drag payload is the whole interface between the browser
and the arranger, and a browser that knew what a lane looked like would have
started doing the arranger's job.

Engine edges: `tw/core`, `tw/graph` (the base every app module gets);
`tw/core/twlog.h` is the only one used.

Threading: main thread only. Every request the panel issues is answered off the
main thread BY THE PROVIDER and delivered back on it (app/media inv. 1); this
module starts no thread of its own and touches no other one.

## Invariants

1. **SUPERSESSION IS BY REQUEST ID, never by a cancel winning a race**
   (app/media inv. 2, design §B.2). The panel keeps `rootRequest_` — the id of
   the request it is DISPLAYING — plus one id per pending lazy expand, and
   `onEntriesReady` DROPS any batch tagged with anything else. Issuing a new
   root request replaces the id before the old walk can possibly answer, so a
   late batch from a superseded search cannot repaint over a newer one *by
   construction*. `cancel()` is also called, but only to save the walk: it is a
   courtesy, not the correctness property. A change that makes the drop
   decision consult a "was this cancelled?" flag instead of the id breaks this.

2. **NOTHING IS CONTACTED AT CONSTRUCTION** (design §B.4). The constructor
   REGISTERS the built-in local source (which does no I/O) and restores the
   remembered state into the controls, and stops there. A source is OPENED —
   `openCurrentSource()`, the one place a request is issued for a newly chosen
   source — when it is SELECTED: by the combo, by `selectSource()`, or by the
   dock first becoming visible (`showEvent`). A dock restored with
   `media/lastSourceId` pointing at a dead server therefore costs a banner at
   the next click, never a hang at launch. A headless run never shows the dock,
   which is what keeps a qxa case from opening a source no verb asked for.

3. **THE PANEL IS BUILT OFF SCREEN AND NEVER SHOWN under `--test-case`**
   (design trap T10), so every test verb pushes it its state explicitly and
   `describe()` is the oracle. Nothing here may depend on having been painted,
   on a layout having run, or on a widget having a real size.

4. **A LOCAL ROW EMITS `file:<absolute path>`**, under
   `application/x-smaragd-resource` — byte for byte the payload
   `SExternFileList::startDrag` emits and `SMVActualView::dropEvent` has always
   accepted (design §A.1). That identity is why gate 2 changes not one line of
   `app/timeline`. A DIRECTORY row is not draggable (`mimeForItem` returns
   null and the item loses `Qt::ItemIsDragEnabled`).

   **Since gate 3, a row whose source reports `NeedsFetch` emits
   `media:<uri>`** instead, and the arranger's one new branch hands that to
   `smediadrop::placeWhenLocal`. The fork is on the CAPABILITY, never on the id
   `"local"`: a source that does not report `NeedsFetch` already has its file on
   this file system, which is exactly what the `file:` branch wants, so a second
   local-shaped provider needs no entry in a list here.

   **Since plan 59 V5 (QBX-362), a source may name its OWN payload**
   (`SMediaSource::dragPayload()`), and `mimeForItem` asks it FIRST: the
   Vault source answers `vaultitem:<vault path>`, which the arranger hands to
   `place-vault-item` (a REFERENCE; Alt held at the drop places a project
   COPY). Still a question to the SOURCE, never a list of ids here: a source
   that answers `""` gets the capability rule above, unchanged.

4b. **TAGGING IS THE SOURCE'S** (plan 59 V5). `tagRowNamed( name, tags )`
   finds the first FILE row of that name and calls the source's `setTags()`
   with the row's own path; a source without `CanTag`, a folder row or an
   unknown name is refused with the reason. The panel writes nothing itself:
   for the vault, the one sidecar writer (`SVaultIndex::writeSidecar()`)
   does, on that item alone, keeping its note. This is the seam the
   tag-editing UI calls; WHICH UI (a context-menu dialog, an inline editor,
   tags shown on the row) is an open question to the author, so the dock
   shows no tag control yet.

4c. **UP IS LEXICAL for a source whose paths are not this file system's.**
   `onUpClicked` walks a LOCAL source's path with `QDir::cdUp()` as before;
   any other source (the vault's vault-relative paths, a WebDAV path) goes up
   by dropping the last segment, "/" at the top -- `cdUp()` would ask the
   local disk whether "Drums" exists relative to the working directory.
   Not gated: no verb drives the Up button (hand check).

4a. **THE PANEL FEEDS THE CACHE WHAT A LISTING KNEW** — `appendEntries` calls
   `SMediaCache::noteEntry()` for every row. A `media:` payload carries an
   `SMediaRef` and nothing else (that is what keeps the arranger's branch five
   lines), so this dock is the ONLY thing in the process that ever holds an
   entry's etag / mtime / size, and the cache's content key needs all three to
   be able to notice that a remote file changed. Dropping this call does not
   break anything visibly — it silently turns the cache into one that can never
   detect a remote edit.

5. **A BOUND IS ANNOUNCED** (app/media inv. 4). `truncatedCount > 0` on the
   final batch reaches the footer as "N items shown; at least M more were not
   (truncated)" and a `TW_LOGW`. Silent truncation reads as "covered
   everything".

6. **A FAILED REQUEST IS AN INLINE BANNER WITH RETRY**, never a modal and never
   an empty listing. An empty folder and an unreachable one must not look the
   same; `describe()` reports `banner=` and `error=` so a script can tell them
   apart too.

7. **THE FOUR `media/*` KEYS ARE WRITTEN BY THE REAL PANEL, INCLUDING UNDER
   `--test-case`.** `media/lastSourceId`, `media/lastPath/<sourceId>`,
   `media/categoryMask`, `media/searchRecursive`. Suppressing persistence in a
   test run was considered and rejected (design AC 9): it would make the gate
   test something other than the shipping code. The consequence: every qxa
   case that drives this panel declares in its header that it OWNS those keys,
   and restores them, so `smaragd.ini` comes back with identical CONTENT.
   Under CTest that file is the case's own (QBX-194), so the cases run in
   parallel (QBX-343); the restores protect a case run by hand, which writes
   the developer's real file.

   **CONTENT, not md5, and the distinction is not pedantry.** Gate 2 measured
   it: `QSettings` rewrites the whole file from its own in-memory map and does
   not promise to preserve section ORDER across processes, so the md5 of
   `smaragd.ini` can legitimately move while every key in it is exactly as it
   was — observed on `midi_options_page` alone, with no media case in the run.
   What holds is content identity. The ownership convention (one declared
   owner per key) used to be what kept cases from racing on one shared INI;
   since QBX-194 the per-case config directory does that, and the convention
   remains as documentation of which case writes what.

8. **THE SUFFIX FILTER IS SOURCE STATE, and `smedia::kAudio` is its only
   source of truth.** One dock control governs browse and search alike; the
   panel never invents a suffix list. An EMPTY mask means "no filter" (show
   everything), not "show nothing" — the one place that decision is made is
   `smedia::suffixAccepted`.

9. **SIZING FOLLOWS `SExternFileList`'s POLICY, verbatim**:
   `QSizePolicy::Preferred/Expanding`, `minimumWidth 200`, `maximumWidth 360`.
   Its comment gives the reason and it applies here unchanged — a `QTreeWidget`
   is Expanding by default, so without the cap `QMainWindow` hands this dock
   all the resize space and pins the arranger at its minimum.

10. **A DOUBLE-CLICK ON A DIRECTORY NAVIGATES; IT DOES NOT EXPAND.**
   `onItemDoubleClicked` calls `setBrowsePath()` for a directory row and does
   NOTHING for a file row (a file is placed by dragging — §B.5 — and there is
   no audition in this MVP, so a second, invisible placement gesture would be
   a surprise, not a convenience). Two consequences that are the point rather
   than side effects: the PATH FIELD follows, because `setBrowsePath()` is the
   one place the field, the persisted `media/lastPath/<source>` and the
   re-listing are kept in step; and a SEARCH started afterwards starts THERE,
   because `refreshRoot()` passes `path_` to `source_->search()` — so "recurse"
   means "this folder and below", not "the whole source".
   `setExpandsOnDoubleClick(false)` is required, not cosmetic: the tree is
   repopulated by the navigation, so the default toggle would issue a lazy
   `listDirectory` for a row about to be deleted. The triangle still expands in
   place. Gated by `media_browser_browse` items (4a)/(4b), driven through the
   REAL `itemDoubleClicked` SIGNAL (`activateRowNamed` emits it on the widget),
   so removing the connection fails the case.

11. **The tree is ONE column (Name); size is a tooltip, not a column**
   (AC-d1, 2026-08-21). The dock is 200-360 px wide (inv. 9), and a Size
   column wide enough to read "12.3M" left too little for the name in a deep
   tree — so `makeItem()` puts the size on the Name item's tooltip instead
   (`Size: <mediaBrowserFormatSize()>`), and a directory (size unknown, -1)
   gets no size tooltip at all. `setIndentation(2 * fontMetrics().
   horizontalAdvance('M'))` replaces Qt's default per-level indent, which was
   wide enough to push a nested name off the right edge of a narrow dock well
   before the tree ran out of depth. `describe()`'s PER-ROW fields are
   UNCHANGED — it already read `kRoleSize`/`kRoleIsDir` item data, never
   column 1's text, so dropping the column moved no gate — but it grew an
   optional 4th field for the new tooltip (below), because otherwise nothing
   in the tooltip would be assertable at all.
   **A source that keeps TAGS** (`CanTag`: the vault) adds a second tooltip
   line, `Tags: a, b` (`tagsOf()`, asked synchronously in `makeItem()`), on a
   file row that has tags (QBX-372, shell inv. 86.7) -- the row's tags are
   read where its size is. A re-list (`reload()`) rebuilds it.

12. **LOCAL ROWS GO INTO THE VAULT FROM THEIR MENU** (plan 59 V4,
   QBX-361). `svaultentrybrowsermenu` (shell) is a provider on the row
   context-menu hook (`addRowMenuProvider()`, item 13, QBX-370); the panel
   adds no item of its own and learns no vault verb. On a LOCAL row only (its
   source has no `NeedsFetch` and no payload of its own -- a Vault row is a
   vault item already):
   - a FILE row: "Add to vault…" (`row-add-to-vault`): the shell's "Add to
     vault" dialog, then `add-to-vault` (shell CONTRACT inv. 87);
   - a FOLDER row, or a `.zip` file row (shown only with the suffix filter
     off: the filter is audio / MIDI): "Import into vault…"
     (`row-import-into-vault`): `import-into-vault`, a NEW vault folder named
     after it.
   Gated: which rows offer which item, through item 13's seam
   (`media-browser-menu`, in `vault_zip_import`). Not gated: triggering them
   -- their dialogs take more than a yes/no; the verbs they submit are gated
   (hand check).

13. **A ROW'S CONTEXT MENU IS BUILT FROM PROVIDERS; THE PANEL ADDS NO ITEM OF
   ITS OWN** (QBX-370). `addRowMenuProvider()` appends an
   `SMediaBrowserMenuProvider` -- `(QMenu *, const SMediaBrowserRow &,
   SMediaBrowserPanel *)` -- and a right-click (`customContextMenuRequested`)
   asks every provider, in registration order, about the row under the
   cursor; with no item from any of them no menu opens. The row is COPIED
   out of the tree item (`sourceId`, `path`, `name`, `isDir`), so a handler
   that re-lists the panel still holds what it acted on. The behaviour
   belongs to whoever registers it (the shell's `svaultbrowsermenu`, shell
   inv. 88, for the vault trash), so this module learns no source's verbs.
   A provider's handler runs on its `QAction`'s `triggered()`; a handler that
   asks a question takes `scriptedAnswer()` (null = ask the user), and one
   that changed the source's contents calls `reload()`, which re-lists the
   current path and re-expands the folders that were open as their rows
   arrive.

   THE HEADLESS SEAM is `triggerRowMenuItem( row, name, item, answer, text )`:
   the menu `buildRowMenu()` builds for the right-click, and the item whose
   label starts with `item` TRIGGERED -- a greyed item is refused as a click
   would be -- with `answer` standing in for the user at a yes/no question,
   and `text` (QBX-372, `scriptedText()`) for what the user types into a
   text dialog before OK, only while that handler runs; `rowMenuItems()`
   lists the labels (a greyed one suffixed ` [disabled]`). Verb:
   `media-browser-menu` (`answer=`, `text=`). Not reached by any verb: the
   right-click event, `itemAt()` and `QMenu::exec()` (a hand check).

   **A BROWSE-ONLY ROW** (app/media `canDrag()` false) loses its drag flag in
   `makeItem()` and `mimeForItem()` builds NO payload for it, before the
   source's own payload and the capability rule are consulted.

   **Providers** (besides the vault trash, and "Edit tags…" on a vault item
   beside it: shell inv. 86.7, QBX-372): **"Build drum kit from folder"**
   (QBX-351 stage 3, `sdrumkitui::installBrowserMenu`, objects/sampler
   inv. 40), one item per target, on a LOCAL folder row only
   (`sdrumkitui::rowIsLocalFolder`: the row's source names no payload of its
   own and needs no fetch -- mimeForItem's `file:` rule, asked by capability).
   The same items, "Build drum kit from zip …", on a LOCAL ZIP file row
   (QBX-351 stage 4, `sdrumkitui::rowIsLocalZip`, objects/sampler inv. 42).
   A zip row exists only without a category filter (the audio filter hides
   `.zip`; adding an archive category is a decision of its own, not taken).

## `describe()` — the format `assert-media-browser` matches

One state line, then one `name,size,dir[,tooltip=…]` row per row in
DEPTH-FIRST tree order (so an expanded directory's children follow it
immediately):

```
mode=browse|source=local|path=../media/lib|filter=audio|recursive=0|rows=3|truncated=0|busy=0|banner=0|error=
sub,-1,1
kick.wav,768044,0,tooltip=Size: 768k
snare.wav,768044,0,tooltip=Size: 768k
```

- `mode` is `browse` or `search`; `filter` is `smedia::categoryMaskToString`
  (`audio`, `midi`, `audio,midi`, or empty for "no filter").
- `size` is `-1` for a directory — the documented "unknown", never
  `QFileInfo::size()`, which is platform junk and would make an exact-count
  gate disagree between Windows and Linux.
- `tooltip=…` is APPENDED, never inserted, so it is a suffix on the
  `name,size,dir` triple and every existing `contains="name,size,dir"`
  substring match still matches (AC-d1, 2026-08-21). Present only on a FILE
  row (`makeItem()` sets no tooltip on a directory, whose size is unknown);
  its text is `Size: ` + `mediaBrowserFormatSize()`, the same spelling the
  removed Size column used to show, then, for a tagged file of a `CanTag`
  source, ` / Tags: a, b` -- the tooltip's line break is spelled ` / ` so the
  row stays on one line (QBX-372).
- `busy` is 1 while a root request, a lazy expand, or a search still inside its
  250 ms debounce is outstanding. A test verb WAITS on it rather than sleeping.
- `path` is machine-dependent by nature; no committed case asserts it.

## Knobs

None of its own. The four `media/*` `SOpt` keys are the persisted state; their
names and defaults live in `app/servicesui/soptions.h`.

## How to test

`ctest -R "qxa.media_browser|qxa.vault_media_source|qxa.vault_trash_browser"` — the cases below, parallel since QBX-343:

| Case | What it pins |
|---|---|
| `media_browser_browse` | the exact row set under the Audio filter, the empty-mask positive control, two levels of lazy expand, and the banner on an unreachable path |
| `media_browser_search` | recursive vs non-recursive counts, the real 250 ms debounce, the return to browse mode, and SUPERSESSION (three searches back to back, the third's results stand) |
| `vault_media_source` | plan 59 V5: the Vault source -- browse two levels with qbx's own files hidden, search by tag/name/folder, `vaultitem:` drags (reference; Alt = project copy), `tagRowNamed()` writing one sidecar |
| `vault_edit_tags` | QBX-372: "Edit tags…" on a vault item through `media-browser-menu text=`, the tags in the row's tooltip (item 11), no item on a trash row |
| `vault_trash_browser` | QBX-370: the row context menu (item 13) -- the vault trash's Move to vault trash…, Restore and Empty trash… through `media-browser-menu`, the Trash folder's listing, a browse-only row's drag refused |
| `media_browser_drum_kit` | QBX-351 stage 3: the row menu's "Build drum kit from folder" items on a local folder row only (no item on a file row or a vault folder row); its targets (the selected track's sampler, greyed with the reason when there is none; a new track); a new track named after the folder playing the kit in one undo step; the selected track's sampler, asked before replacing (`answer=`); a refused folder takes the new track back |
| `media_browser_drag_local` | the whole drag: the real `QMimeData`, the real `dragEnterEvent`/`dragMoveEvent`/`dropEvent`, a clip at frame 48000, the fixture's own RMS in the render, one undo, and the refusal of a directory row |

The verbs go through `SMainWindow` (`mediaBrowserSetSource` / `-SetPath` /
`-Search` / `-SetFilter` / `-Drag` / `describeMediaBrowser` /
`mediaBrowserBusy`), because `main/testkit` may not include `app/timeline` and
the drag has to reach both the panel and the arranger — the same route
`drag-clip-edge` and `assert-lane-alignment` already take.

**A synthetic drop is THREE events, not one.** Qt discards a bare
`QEvent::Drop`: `QApplication::notify` tracks the drag target a `DragEnter`
established, and a Drop with no active target never reaches `QWidget::event` —
measured, and true whether or not the widget is visible (a
`Qt::WA_DontShowOnScreen` `show()` does not help). `SMainWindow::mediaBrowserDrag`
therefore sends DragEnter, DragMove and Drop in order, which also makes the two
handlers that decide whether the arranger accepts this MIME type part of what
is gated.

## Known debt

- **The 250 ms debounce is gated, but the "typing four characters issues one
  walk" property is not** — a case drives one `setText`, not four keystrokes.
- **No pixel coverage.** The panel's `paintEvent` is never exercised: the
  `screenshot` verb grabs the screen's root window, blank under
  `QT_QPA_PLATFORM=offscreen`, and there is no verb that grabs this widget. The
  ghost pixmap in `SMediaBrowserTree::startDrag` is likewise unrun by any gate
  (`mediaBrowserDrag` builds the MIME without going through `startDrag`).
- **The dock's docked/floating/closed round trip is manual** (design AC 2):
  it rides entirely on `objectName` through Qt's opaque `ui/windowState` blob,
  and no verb can inspect it.
- **`SMediaBrowserTree::startDrag` and the panel's own mouse/keyboard gestures
  are unrun by any gate.** The verbs call the same `mimeForItem`, but a real
  drag begins in `startDrag`.
- **The Insert-sample dialog still builds its own filter string.** It is byte
  for byte `smedia::kAudio`'s seven suffixes and `app/media`'s CONTRACT says
  so, but the two are not yet ONE expression: unifying them needs the
  `timeline -> media` edge design §B.1 lists, and gate 2 was scoped to touch no
  timeline file. Adding a suffix therefore still means editing two places until
  that lands.
- Only `local` is registered by the panel. Gate 5 added account sources and
  plan 59 V5 the Vault (both registered by the shell); the combo, the banner
  and the per-source path key were already shaped for them.
