# app/selection — CONTRACT

Purpose: selection state (SSelectionManager: path↔link resolution) and the
selection actions (set/add/remove/toggle/clear).

Public headers: app/selection/*.h

Depends on (engine): tw/core, tw/graph (transitively). App edges:
{actions, model} — shell-free since Phase 6 (selection state is reached via
SAppContext) and track-free (generic path helpers live in
app/model/sobjectpath.h).

Invariants:
1. Selection is stored as SLink pointers but SERIALIZED as paths — actions
   round-trip through paths so undo works across structural changes.
2. Selection actions are undoable like everything else; clearing is an
   action, not a side effect.
3. **Every `SSelectionManager` call that resolves a path threads `pathRoot_`
   through, including validation.** `SSetSelectionAction::apply()` used to
   call `isPathValid(path, project)` — omitting the action's own `pathRoot_`,
   so it validated an arrangement-tab path against the MASTER tree instead of
   the tab's own root (proposal 09 D21). It was invisible for a long time
   because the one existing cross-tab test (`tabs_selection_scoped.qxa`)
   happens to give its arrangement the SAME shape as the master, so the wrong
   root still validated by coincidence. `select_all_scope.qxa` (AC-a3) is the
   first case whose arrangement genuinely differs and would have failed on
   the pre-fix binary.

   **AND THE QUALIFIER SURVIVES THE WRITE (QBX-245).** `writeXml` emitted
   every path BARE through `pathToString`, so the root that `readXml` had
   just parsed into `pathRoot_` was dropped on the way out: a re-serialized
   script, or a replayed undo stack, addressed the master. It writes
   `qualifiedToString( pathRoot_, path )` per path now — the exact inverse of
   `readXml`'s `parseInto`, where the first qualifier wins — and a
   master-rooted path still writes no qualifier, so everything written before
   this reads and writes byte-identically. The remaining master resolution in
   `apply()`, a bare `masterRoot()` existence GUARD, is `rootNamed(
   pathRoot_ )` now as well: the master guard passed for a path qualified with
   a root nobody registered, and the verb went on to validate against the
   wrong tree. Gated by the `set-selection` fixture row in
   `action_roundtrip_test` (the only gate that can see a write-side loss) and
   by `arrangement_select_and_group_edit.qxa`.

   **The guard change is deliberately BELT-AND-BRACES and is NOT gated**:
   `isPathValid()` already threads `pathRoot_` and already refuses an
   unregistered root, so the case's `paths="Nope:0,0"` rejection holds with
   the old master guard too (measured). It is still the right line — a guard
   that passes for a root nobody registered is a guard that guards nothing,
   and the next reader of `root` here would inherit the master — but the
   honest statement is that today only the refusal downstream of it is
   witnessed.
   **TOGGLE-SELECTION AND THE CLICK SUBMITTERS (QBX-328).** Measured on
   main before the fix: a plain click on a clip in an arrangement tab
   selected NOTHING there and CLEARED the master's selection.
   `SApplication::submitSetSelectionAction` / `submitToggleSelectionAction`
   mapped the clicked link against the master; `pathOf()` answers the EMPTY
   path for an object the master does not hold, and `isPathValid()` accepts
   the empty path (it resolves to the root itself), so set-selection cleared
   the master list and added nothing. The submitters now qualify the clip by
   the root that HOLDS it (`splacements::specOf`) and root the action there;
   a clip no root reaches submits nothing. `SToggleSelectionAction` resolved
   against the master and toggled in the ACTIVE list whatever its root; it
   now guards with `rootNamed( pathRoot_ )`, validates in `pathRoot_`,
   toggles in that root's own list (`SAppContext::toggleSelectionFromPathsFor`)
   and writes its paths qualified. Gated by `arrangement_clip_click_select.qxa`
   and the `toggle-selection` row of `action_roundtrip_test`. NOT gated: a
   submitter that roots at the ACTIVE tab instead of the holder — a click
   always lands in the active tab, which holds the clip, so no gesture can
   tell the two apart.
   **ADD-TO-SELECTION AND REMOVE-FROM-SELECTION (QBX-334).** They ignored
   their root the same way, measured on main from the master tab: an add of
   `Drums:1,0` added the MASTER's 1,0 to the master's list and left Drums'
   untouched; a remove of `Drums:0,0` took the master's 0,0 out; and both
   verbs REFUSED `Drums:2,0`, a path only the arrangement holds, because they
   validated against the master. They now follow toggle-selection's three
   rules: `rootNamed( pathRoot_ )` guard, validation in `pathRoot_`, and the
   edit in that root's own list (`SAppContext::addSelectionFromPathsFor` /
   `removeSelectionFromPathsFor`), with qualified paths in `writeXml`. Gated
   by `arrangement_add_remove_selection.qxa` (the arrangement-only path is
   what gates the validation half) and the two rows of
   `action_roundtrip_test` (the write half: remove-from-selection's inverse
   is built from its own `writeXml`, but `applyPropagatingRoot` re-roots it,
   so no undo can see a bare write). The `rootNamed` guard is
   belt-and-braces here exactly as in set-selection, and NOT gated: put back
   as a master guard it fails nothing, since `isPathValid()` already refuses
   an unregistered root (measured). Still NOT decided: whether a selection
   verb should refuse an EMPTY path. `isPathValid()` accepts it (it resolves
   to the root itself) and `pathsToLinks()` then drops it, so each verb
   accepts it as a no-op; no document says which is meant. No UI path
   submits add/remove today.
4. `SSelectionManager::allClipPaths(SObject *root)` (AC-a3) walks EVERY child
   — recursing into a lane (`SObject::isPathContainer()`) rather than
   counting it as a clip, indices matching `childAt()`/`indexOfChild()`
   exactly — so a path it returns resolves through the ordinary
   `SObjectPath` machinery like any other. It takes no root NAME because the
   caller already resolved one (`splacements::rootNamed`); this stays a pure
   tree walk with no selection-list or app-context coupling.

How to test: action_roundtrip_test covers the XML; test_selection_actions.cpp
is a parked (unbuilt) unit test awaiting a harness.

Known debt: selection STATE still lives on the application behind
SAppContext; a dedicated selection service would let the context shrink.
