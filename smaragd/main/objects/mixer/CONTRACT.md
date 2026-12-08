# app/objects/mixer — CONTRACT

Purpose: the root container object (SStdMixer: ordered tracks, asset
management) and SPluginChain (per-track plugin hosting model), with asset
actions (create/place/remove/rename-asset, remove-asset-placement) and plugin
actions (insert/remove-plugin).

Public headers: app/objects/mixer/*.h

Depends on (engine): tw/core, tw/graph, tw/mix, tw/plugins. App edges: per
tools/check_layering.py.

Invariants:
1. getNTracks() counts TOP-LEVEL children only (reparenting under a group
   reduces it — assertions in tests rely on this).
2. Assets are objects owned by the project and placed via links; removing
   the last placement does not delete the asset (remove-asset does).
   `rename-asset` (QBX-266) moves only the registry's NAME: the body keeps its
   identity, so every placement and every sampler asset link (an SLink to the
   body) is untouched; the new entry is registered before the old one is
   dropped, so the body's refcount never passes through zero (the other
   order survives only through SObject::event's resurrection guard, whose
   warning `rename_asset.qxa` asserts absent). Gated by `rename_asset.qxa`
   and `sampler_q3_asset_link.qxa`.
   `remove-asset` of a FILE-BACKED asset (an SCut over an extern file, as
   objects/cut's `create-file-asset` registers a sampler recording, proposal 56
   Q6) inverts to `create-file-asset` with the same file, window and name. The
   container walk finds no path to a file, so before QBX-272 such a removal was
   refused outright. Gated through `sampler_q6_record`'s undo.
   **A verb here that attaches X under Y asks `sarrangements::reaches(X, Y)`
   BEFORE it mutates, and refuses with the reason** (QBX-267): `place-asset`
   (which always asked), `reparent-track` (which asked only
   `isSelfOrDescendant`, the tree, and so also missed a PLAIN cycle through a
   placement the moved track holds) and `dissolve-arrangement` (which asked
   nothing). With the shell's walk installed the question follows
   NassauDigital sampler asset links too, so a late edit cannot close the
   cycle `set-layer` refuses when a link is made (objects/sampler inv. 22).
   Each refusal writes a line only it writes: "…would close a sampler
   asset-link cycle (<hops>)" or "…would close a reference cycle".
   `dissolve-arrangement` asks about the graph it LEAVES — its moves are
   `PendingEdges` — and decides each track's landing BEFORE the teardown by
   replaying the plan on virtual child lists (the plan's paths mean the tree
   as it is at that track's turn, after the placement's lane went and the
   earlier tracks came back); the move loop uses those landings, so the
   guard and the move cannot disagree. `extract-arrangement`, `pack-clips`,
   `pack-selection` and `unpack-clips` cannot close a cycle (they only
   interpose or remove a container on paths that already existed: nothing
   old becomes reachable from anything old); `pack-clips` keeps its own
   `reaches` check, which now follows sampler links as well. Gated by
   `sampler_late_cycle_{place_asset,reparent_track,dissolve,dissolve_replay}.qxa`.
3. SPluginChain mirrors its model into tw/plugins chain components; wiring
   rebuilds go through rebuildWiring() after input changes.
4. Track selection is a SET with one distinguished PRIMARY, and both are
   held as QPointers — a removed track survives on the undo stack but dies
   when that command is discarded, so raw pointers here would dangle until
   the next click. Every mutator funnels through setSelectedTracks(), which
   is the one place that normalizes (no nulls, no duplicates), decides the
   primary (a member, else the last entry), and emits: selectedTracksChanged()
   for the set, then selectedTrackChanged() for the primary. The primary is
   what "the selected track" means everywhere else (activeLane(), the Track
   Detail dock); the SET only matters to the arranger, which decides what a
   gesture acts on (app/timeline/CONTRACT.md inv. 12). Selection is NOT
   serialized and is not an action — it is view state.

   **The QPointer is not the whole lifetime story (QBX-232).** It clears on
   DELETE, which covers a removed track, but NOT on a MOVE: the destination
   adds its ref before the source drops one, so a moved track stays alive and
   the selection keeps pointing at it. After `extract-arrangement` the master
   therefore went on selecting a lane that now lived in the arrangement.
   A verb that MOVES tracks calls `pruneSelectionToTree()` once the move has
   settled, which drops every selected track no longer REACHABLE here.

   Reachability, not membership of `childLinks()`: selection is TREE-WIDE,
   because `strackpath::pathOf` recurses into path containers, so a nested
   lane is addressable and selectable at `2,0`. (That same index space holds a
   lane's CLIPS, so a folder carrying its own clip puts the clip at `2,0` and
   the child lane at `2,1`.)

   And deliberately NOT inside `removeTrack()`, though that is where a
   departure looks like it belongs. Every mover is remove-THEN-insert, so
   mid-move the track is in neither tree and "has it left?" has no truthful
   answer; a track whose parent is a FOLDER is detached with `delete ownLink`
   and never reaches `removeTrack()` at all; and `reparent-track` moves within
   one root, so its track never leaves the tree and must stay selected.
   Measured: a drop inside `removeTrack()` both misses the nested extraction
   and deselects a folder drag — `extract_leaves_master_selection.qxa`
   sections (c) and (d) are each one of those.

Self-registration (Phase 5): sstdmixer.cpp and spluginchain.cpp register
"SStdMixer" / "SPluginChain" with SProjectLoader from static initializers.

How to test: render_sawtooth_with_effects.qxa; asset actions have roundtrip
coverage via action_roundtrip_test.

Known debt: mixer→timeline/pluginui edges (getDetailEditWidget creates
views) — the renderer/editor factory extraction is the Phase 6 fix.

5. **The master's two components are reachable (proposal 21 L1b).**
   `masterMixComponent()` / `masterRewireComponent()` exist so the live plan
   builder can hand both to `twlive::checkMasterShape` — the "root(unarmed) +
   ring" split is exact only while the master is a UNITY SUM followed by an
   IDENTITY MAP, and that precondition is CHECKED on every plan build rather
   than assumed. `getRootComponent()` already handed out the rewire; the
   summing mixer had no accessor at all.

6. **`reconnectTracksToMixer` carries a SECOND, SEPARATE audibility term.**
   A live-owned lane gets a NULL input plug exactly the way an inaudible one
   does, but the predicate is `STrack::isLiveOwnedLane()` and not
   `ssolo::isLaneAudible` — see objects/track inv. 17 for why the two must not
   be folded. A top-level closure member is always the TOPMOST one by
   construction, which is why the rule here is simply "in the closure ⇒ null
   the plug".

7. **`pack-selection` PARTITIONS; `pack-clips` PACKS — and the split is not
   cosmetic.** `pack-clips` is single-lane BY CONTRACT (proposal 41 D8 /
   AC2.5: it refuses a two-lane selection naming both lanes, and
   `fragment_pack_multilane_refused.qxa` gates exactly that refusal). The
   arranger's "Pack clips into fragment" item, however, acts on a selection
   that routinely crosses lanes. Widening `pack-clips` with a mode flag would
   have blunted the one gate keeping a fragment single-lane, so the partition
   is a verb ABOVE it: `SPackSelectionAction` groups the paths by lane, packs
   every lane holding two or more of them, leaves a lane holding exactly one
   alone, and delegates each actual pack to an UNMODIFIED `SPackClipsAction`
   inside one `SCompositeAction` — the "a planner verb is a composite of
   primitives" shape `place-recording` and `duplicate-asset-here` already use,
   and what makes a multi-lane gesture ONE undo step.

   Two consequences worth knowing rather than rediscovering:

   - **The members are independent by construction**, which is why their
     order is free. Packing lane A removes clips from A and adds a placement
     to A, which cannot shift an index in lane B; no track is added or
     removed, so no LANE path moves either.
   - **The naming works only because each pack registers its asset before the
     next member runs.** `pack-selection` has no `name` attribute at all (one
     name cannot serve N lanes), so every lane takes `pack-clips`' generated
     first-unused "\<lane name\> N" — and two lanes with the SAME name come
     out as "Riff 1" and "Riff 2" purely because `generatePackName`'s
     `hasAsset()` sees the first registration. `fragment_pack_selection.qxa`
     names both packed lanes "Riff" on purpose to pin that.

   Refusing when NO lane holds two or more clips is deliberate: an
   applied-but-empty action would put a no-op on the undo stack.

   **The partition rule is ONE function**, `spackselection::groupByLane` /
   `packableLaneCount`, shared by the action and by the arranger menu item's
   enabled state. Those are the same question — "what would this pack?" — and
   proposal 41 M7 already paid for what happens when two call sites each
   derive the same rule separately (paint and hit-test disagreeing on z-order,
   green for two milestones).

8. **Every arrangement root owns exactly one MASTER LANE, and it is NOT a
   child link** (proposal 45 D1/D2). It is an ordinary `STrack` answering
   `systemRole() == Master`, minted by the constructor — so `masterLane()` is
   never null, no caller needs a "what if there is no master" branch, and every
   root created at runtime (`create-arrangement`, `extract-arrangement`) gets
   one for free. It is constructed HIDDEN.

   Keeping it out of `childLinks()` is FORCED, not chosen, and a change that
   moves it in breaks four things at once: every index path in every `.qxa`,
   every fixture and both goldens shifts by one; inv. 1 above becomes false;
   `reconnectTracksToMixer()` sums it alongside the tracks it is meant to
   PROCESS; and `ssolo::anySoloInTree` joins it to the solo set.

   So it is an OWNED REFERENCE LINK published through `ownedRefLinks()`, the
   shape `STrack` already uses for its plugin chain — *including* the reason
   that shape must be published at all (objects/track's header records the
   `~SProject` survivor-ordering crash that came of not publishing one).
   Dropping the ref in `~SStdMixer` is also what stops a removed arrangement
   leaving an orphan lane behind that would serialize forever: the lane is a Qt
   child of `SProject`, so nothing else would collect it.

9. **`masterLaneId` is refused when it does not name a master-roled track.**
   Serialization is regenerated from live objects and there is no
   unknown-attribute passthrough, so an OLDER build re-saving a project drops
   `systemRole=` and `masterLaneId=` alike; a file can legitimately come back
   naming a track that is now an ordinary one. Adopting it would make a user
   track the master — silently accepting clips, arming, and being summed twice.
   The constructor's own lane is kept, and the refusal is ANNOUNCED
   (`TW_LOGW`), never silent. Gate: `master_lane_bad_reference.qxa` over the
   committed fixture `tests/master_lane_role_lost.qxp`.

10. **The master lane is addressed by a NEGATIVE INDEX SENTINEL**, spelled
   `$master` (`app/model/sobjectpath.h`, proposal 45 D9). Both directions are
   load-bearing and the WRITE side is the one that would ship broken:
   `strackpath::pathOf()` walks `childLinks()`, so without its sentinel branch
   it answers `{}` for the master lane — which is also the address of the root
   itself, and every track head derives its commit address from it. The READ
   side fails CLOSED: an unparsable component becomes `SPATH_INVALID` rather
   than `QString::toInt()`'s 0, because before that a mistyped `"$mastr"`
   resolved silently to the FIRST USER TRACK.

11. **THE MASTER LANE'S CHAIN IS IN THE SIGNAL PATH, AND THE ROOT COMPONENT IS
    STILL THE `twRewire`** (proposal 45 M2 / D3). `wireMasterChain()` puts the
    lane's `twPluginChain` and `twGainStage` between the bus sum and the
    rewire. What every consumer resolves — the master meter, `RenderSession`,
    `AudioEngine`, `twSpeaker`, all through
    `SProject::getRootComponent()->getRootComponent()` — does not move, and
    the master meter becomes post-master-FX by construction rather than by a
    second tap. Making the LANE's own rewire the project root was rejected: it
    moves what all of those resolve to, for nothing.

12. **THE LANE'S OWN `twTrackMix` AND `twRewire` ARE INERT AND MUST NOT BE
    "WIRED FOR CONSISTENCY"** (T5). An `STrack` builds trackmix → chain → gain
    → rewire; M2 re-points the CHAIN's input at the mixer's sum and takes the
    GAIN's output into the mixer's rewire. The lane has no clips (D6), so its
    trackmix has nothing to sum; a second rewire in the path would be a second
    page cache to invalidate.

13. **INVALIDATION MUST BE ISSUED AT THREE LEVELS, NOT TWO, AND THE THIRD IS
    SILENT WHEN MISSING** (D3a). `bumpRenderChainEpoch[Range]()` covers the bus
    mixers and the rewire; the master lane's chain and gain stage sit BETWEEN
    them and carry their own page caches. Without `bumpMasterChainEpoch[Range]`
    the rewire re-freezes, `fetchInputPage` serves the gain stage's still-valid
    stale page, and an ordinary clip or track edit is **inaudible** — no error,
    no log line. This is the commonest path in the app (every user has an empty
    master chain and edits clips). Measured: `mc_golden_stereo`'s own mute
    negative control flipped, its re-render coming back byte-identical to the
    unmuted golden.

14. **THE MIXER OWNS ITS MASTER LANE'S RENDER PATH, and says so through
    `SObject::renderPathOwner()`** (D11). `invalidateRenderPath()` walks down
    from the project root through `childLinks()`, and a system lane is
    deliberately not among them, so the walk does not find it and bumps only
    the lane's own caches — the fader moves and the render does not change.
    The mixer sets itself as the owner when it mints the lane and again when it
    adopts one from a file; a lane that lost that pointer would go silent in
    exactly this way. It is a DIFFERENT edge from invariant 13 and neither
    subsumes the other: 13 carries an ordinary track edit PAST the master, 14
    carries a master edit DOWN to the rewire. Each is watched failing with the
    other reverted.
    **A master edit goes DOWN to the rewire and not BELOW the master (QBX-333).**
    `SObject` hands the edited lane to `invalidateRenderPathForOwned()`, and
    for the master lane the mixer runs its ordinary walk with the bus sum
    left out of `bumpRenderChainEpoch[Range]()`: the lane's chain and gain
    stage, the rewire and every container of the mixer still go stale. The
    sum holds nothing the master lane does (D3), and it is the root a Closure
    re-roots the frozen lane to, so staling it made a master insert edit right
    after the plan flip discard the re-root's first block. A send lane takes
    the ordinary walk: it feeds the sum. Gate: `reroot_master_edit_gap`;
    `master_insert_heard` and `master_fader_heard` still gate the rewire half.

15. **`remove-arrangement` PINS ITS ROOT, and its inverse re-registers THE SAME
    object** (proposal 45 AC1.6). Rebuilding an empty root by name loses every
    piece of state that hangs off the root rather than off a child link — which
    since M1 means the MASTER LANE and everything on it: inserts, fader,
    automation, hidden flag. The `childCount() > 0` refusal cannot cover that,
    because a system lane is deliberately not a child link. The pin is held by
    the INVERSE, `restore-arrangement`, since QBX-345 (see "Who holds an undo
    pin" below); it releases it once the registry has taken its own
    reference, or the arrangement could never be destroyed again.

    **`dissolve-arrangement` pins the same way** (QBX-284, the author's
    decision of 2026-11-05). Its forward action pins the ROOT, EVERY ASSET
    over it (not only the one named after it: snippets and user assets too)
    and the master LANE its placement sat on when the dissolve removes that
    lane; the inverse, `restore-dissolved-arrangement` (undo-stack only, never
    registered), re-registers those objects under their names, moves the
    tracks out of the master and back into THAT root in their order, puts the
    lane back at its master index, rebuilds the placement link from every
    field an `SLink` carries (start time, ticks, timebase, channel override)
    at its index on its lane, and restores the `arrangement/restorePlan/<name>`
    property to the value the dissolve found, unset included. Then it drops
    the pins. Pins are held only while dissolved, and by the INVERSE since
    QBX-345 (taken when `apply()` constructs it, dropped by the undo, taken
    afresh by a redo into the new inverse, dropped by the inverse's
    destructor when the command is discarded dissolved); the moved tracks and
    a kept lane are held
    weakly (`QPointer`), and the undo refuses, before mutating, if one has
    gone or a name came back. Nothing in the model reaches an action, so no
    pin can close a refcount cycle. **As `extract-arrangement`'s own inverse
    the dissolve pins NOTHING** (`setPinsForUndo(false)`): that command's redo
    re-extracts, so a pin would only keep a dead root alive.
    It used to rebuild through `extract-arrangement` (QBX-270 carried the
    window, `none` for a created root): a fresh root with a blank master
    lane, only the asset named after the arrangement, always placed, refused
    with no tracks, and a plan property a created root never had. QBX-284
    retired that, and `window="none"`, which nothing else used, with it.
    Gated by `dissolve_undo_{keeps_other_assets,unplaced_asset,keeps_master_lane,
    empty_with_asset,restore_plan_property}.qxa` and
    `dissolve_created_arrangement_undo.qxa`; `assert-ref-count` reads that the
    counts before the dissolve and after each undo agree.

16. **THE CONDUCTOR LANE IS AN ORDINARY CHILD LINK OF THE MASTER LANE, NOT A
    SECOND SENTINEL** (proposal 45 M6 / D7). Its address is `{-1, 0}`
    (`$master,0`): one system step to the master, then a plain index. That is
    what makes it cost almost nothing — no new path machinery (`resolveByPath`
    already walks both halves), no new serialization (it is an `<SLink>` child
    of the master's own element, exactly like a nested user track), no new
    refusal (`STrack::acceptsClips()` has been false for every `systemRole`
    since M5) and no new hiding rule (`SObject::laneHiddenByDefault()` since
    M4). `conductorLane()` finds it BY ROLE rather than by index: index 0 is
    where `ensureConductorLane()` puts it, but a lookup that TRUSTED index 0
    would answer "the conductor" for whatever a later milestone parents to the
    master first.

    **It contributes no audio for TWO independent reasons**, and both are
    recorded because either alone would suffice and a later milestone that
    gives it real content must not lean on the wrong one: it carries no clips
    and no instrument, AND the master lane's own `twTrackMix` drives nothing at
    all (inv. 12) — so a CHILD of the master lane is summed by a component that
    reaches no output.

    `ensureConductorLane()` is idempotent and runs both at construction and
    after `adoptMasterLane()`, so a project written before M6 gains one on load.

17. **A SEND LANE IS WIRED BY `reconnectTracksToMixer` ITSELF, NEVER BESIDE IT**
    (proposal 45 M7 / D10, trap T3). This is the one thing about send lanes
    that had to be got right rather than merely added.

    That function sizes the bus mixer's input count FROM THE TRACK COUNT and
    rewires EVERY input, and it runs on every audibility, solo, mute and arm
    change. So a send lane wired into a spare input from anywhere else — at
    creation, at load, from a verb — is silently CLOBBERED by the next pass, and
    the symptom is a send that works until the user presses a button somewhere
    else entirely. The inputs are therefore RESERVED after the tracks and filled
    in the same loop, which is what makes the wiring idempotent under
    repetition.

    **Every send input is at UNITY, and that is load-bearing rather than a copy
    of the track line above it.** `twlive::checkMasterShape` walks
    `getNInputs()` and refuses the LINEAR master split on ANY non-unity input
    (D4a rule 2), so a send wired at anything else does not merely sound wrong —
    it drops live monitoring into the Closure path for every armed track in the
    project. A send's own level is its `twGainStage`, exactly as a track's is.

    MUTE is deliberately NOT applied here, unlike a track's: a system lane's
    mute is `twGainStage`'s AUDIO mute (inv. 18), so nulling the plug too would
    be the same silence twice and would make the ramp unreachable.

    **SOLO REACHES A SEND THROUGH ITS FEEDS, AND ITS PLUG ONLY ON A WET PATH**
    (QBX-398, `solo-send-is-wet-only` / `track-solo-keeps-its-sends`; the rule
    is model inv. "solo's scope", item 5). Under any solo a send stays wired
    and carries what its feeds carry: a feed contributes when its source is
    audible (`ssolo::isLaneAudible`, so a soloed track keeps its sends) OR when
    the send is on a WET PATH (`ssolo::wetSendsOf`: soloed, or feeding a
    soloed send) and the source is not muted (47 D5). The one send plug this
    pass nulls is a send that is on a wet path only because it FEEDS a soloed
    send and that no audible source keeps: its output is the soloed send's
    material, and wired it would play dry. A send soloed itself is always
    wired. The solo flag of a send reaches `trackSoloChanged()` (connected in
    `adoptSendLane`, cut in `detachSendLane`, which re-runs it when a soloed
    send leaves), and `sendRoutingChanged()` runs the full `applyAudibility()`
    pass — plus the `Global` fan-out while a send is soloed — because a tap
    added or removed changes which lanes feed it.

    **No audio assertion can see a clobbered send**, because in M7 nothing can
    feed one and a correctly wired lane is silent too. `assert-master-inputs`
    reads the input count and levels off the live mixer and is the only thing
    that bites; measured, with the send wiring removed, `send_lane_shape` PASSES
    and only `send_lane_survives_rewire` fails.

18. **A SYSTEM LANE'S MUTE IS THE GAIN STAGE'S AUDIO MUTE; ITS SOLO IS REFUSED
    ON THE MASTER AND THE CONDUCTOR** (proposal 45 M5 / AC5.4 / D6; narrowed by
    QBX-398: a SEND's solo is accepted and heard wet, inv. 17). Both follow from one fact — a system lane has
    no summing parent. A user track's mute and solo are applied BY ITS PARENT
    (this mixer nulls its input plug; a folder `STrack` mutes its clip entry),
    and neither reacts for a lane that is in nobody's `childLinks()`.

    So `set-track-mute` on one drives `twGainStage::setMuted()` — the ramped
    audio mute proposal 37 P3a built and left unwired for everything but a
    `self:Muted` lane — through `STrack::onTrackMuteChanged`, and it is HEARD.
    `set-track-solo` is REFUSED on the master and the conductor
    (`splacements::refusesSolo()`): solo has no meaning on the sum every solo
    is heard through, nor on a lane with no audio, and a flag there would be
    state no audibility rule consults — the `SStdMixer::volume_` defect in a
    new field. Until QBX-398 a SEND was refused for that reason too; the solo
    rule now reads a send's flag, so a send is accepted.

    **The invalidation is `invalidateRenderPath()`, never a bare
    `bumpRenderChainEpoch()`** — measured: with the epoch bump alone the muted
    render came back BYTE-IDENTICAL to the unmuted one. USER TRACKS ARE
    UNTOUCHED: their mute stays STRUCTURAL, which is what keeps a muted track's
    own capture full of its material so an asset windowing it is not silence.

19. **`remove-send-lane` PINS THE LANE AND ITS INVERSE RE-ADOPTS THAT OBJECT**
    (proposal 45 M7 follow-up), the `SRemoveTrackAction` idiom unchanged. The
    first version returned `add-send-lane` as its inverse, which re-created the
    lane BY NAME — so a removed send came back EMPTY on Ctrl-Z, losing its
    inserts, their state and its fader. "Nothing can hear a send's chain yet" is
    an argument about the AUDIO, not about the user's work.

    The pin is taken BEFORE `detachSendLane()` deletes the mixer's own `SLink`,
    so the refcount never touches zero; since QBX-345 it is held by the
    inverse, which `apply()` constructs before the detach, and a redo pins
    afresh into the new inverse it returns. `SRestoreSendLaneAction` is
    deliberately NOT registered with the action registry — it holds a pin on a
    live lane, there is no pinned object in a file, and its `readXml()`
    refuses; `action_roundtrip_test` caught the first draft's registration
    immediately.

    Only the LAST send lane may be removed, and the refusal is announced: the
    sentinel `-2 - k` IS the address, so removing one from the middle shifts
    every lane after it and silently re-points every path that named one.

---

## Send ROUTING (proposal 47 M1-M4)

Proposal 45 M7 built a send lane that nothing could feed. These invariants are
what feeds it.

20. **A SEND LANE'S INPUT IS ITS OWN `twMixer`, and this mixer owns it.**
    `sendBuses_` is index-parallel to `sendLanes_`: bus k belongs to the lane
    the sentinel `-2 - k` addresses. It is the MASTER lane's shape one level
    down — `STrack::wireAsSendLane( sum )` takes the bus into the lane's
    plugin chain exactly as `wireAsMasterLane` takes the master sum into the
    master lane's.

    The bus is owned HERE rather than by the lane because the WIRING is owned
    here (inv. 21). A bus the lane owned would be a second place to wire it
    from, which is the whole failure inv. 21 exists to prevent.

21. **ALL send-bus wiring happens inside `reconnectTracksToMixer()`, through
    `rewireSendBuses()`, and nowhere else** — proposal 45's trap T3, re-paid.
    That pass rewires EVERY input on every audibility, solo, mute and arm
    change, so a bus wired from `adoptSendLane`, from a verb, or at load works
    until the user toggles a solo somewhere else entirely. Filling both halves
    in one pass is what makes the wiring idempotent under repetition, which is
    what "survives a rewire" means.

22. **`twMixer` REFUSES ZERO INPUTS by contract** (`if( n <= 0 ) return -2`),
    so "this lane has no taps" is ONE UNWIRED input and never a request for
    none. Measured with `setNInputs( 0 )`: the refusal went unhandled, the bus
    kept the plug it already had, and removing the last tap left the send
    sounding at the pre-removal level forever — a render read 0.34671 where
    0.115752 was due. The refusal is right; expressing the empty case is the
    caller's job.

23. **A LANE IS UNWIRED FROM ITS BUS WHILE THE BUS IS STILL ALIVE.**
    `detachSendLane` calls `STrack::unwireSendLane()` BEFORE dropping the bus,
    and drops the bus at the SAME index rather than leaving `rewireSendBuses()`
    to trim the tail.

    A component holds an input PLUG into its producer's latch. Dropping the bus
    first leaves the lane's plugin chain holding a plug into a destroyed
    `twMixer`, and the next `setInput()` dereferences that dead latch to detach
    it — **SEGFAULT**, found by `qxa.send_lane_remove_undo` (a proposal 45
    case) on the UNDO. Trimming only the tail is also silently wrong for a
    removal from the middle: the two lists stop being index-parallel and lane j
    inherits lane j+1's bus. The verb forbids that today; this code does not
    lean on it.

24. **A TAP EDIT NEEDS `invalidateRenderPath()`, and nothing lighter.**
    `sendRoutingChanged()` re-runs the pass and then invalidates. Without the
    invalidation a `set-send` is wired correctly and INAUDIBLE, because the
    render serves pages frozen before the edit — proposal 45 measured the
    identical shape for the master mute, where an epoch bump alone left the
    muted render byte-identical to the unmuted one.

    Bumping the send lanes' `bumpRenderChainEpoch()` and the buses'
    `bumpContentEpoch()` beside it was tried and REMOVED: each was ablated
    separately and the gate passed without either, so both were code no
    sabotage could bite. 45's rule reached independently — **invalidate, never
    bump**.

25. **A SOURCE THAT IS INAUDIBLE OR LIVE-OWNED FEEDS NOTHING, and those are
    TWO terms.** Audibility is `ssolo::isLaneAudible`, resolved once per pass
    and never re-spelled (`main/timeline/CONTRACT.md` inv. 10 records that two
    local copies of that rule are how the meter and the ear came to disagree
    about a nested lane). Mute therefore kills a PRE-fader send too, which is
    not derivable from the tap point and is a decision: every reference DAW
    silences sends on mute.

    `isLiveOwnedLane()` is the SECOND term and is never folded into the first
    (proposal 21 L1b): a live-owned track is still audible in every other
    sense. **A LIVE LANE DOES NOT FEED A SEND** (proposal 47 D9, requester
    decision): it is excluded from the frozen sum and rendered by the pump, so
    the gain-stage pages a tap would read are not being produced at all. The
    monitored signal is therefore DRY, and that is the behaviour rather than a
    defect. Gated by `qxa.send_live_lane_does_not_feed` — at the WIRING, because
    a render SUSPENDS every live lane and by the time there is audio the
    condition is gone.

26. **A SEND CYCLE IS BROKEN HERE, not only refused at the verb.**
    `add-send` refuses one, but the LOADER does not go through the verb —
    `<sends>` is read by `SObject::readSends()`, so a hand-edited or foreign
    `.qxp` carries whatever it likes. `rewireSendBuses()` accepts an edge only
    when it does not close a cycle among the edges ALREADY accepted, walking
    lanes in index (= file) order, and ANNOUNCES every edge it drops.

    That drops exactly ONE edge of a cycle. Asking the FULL tap graph instead
    finds both edges cyclic and drops BOTH, silencing a lane that has a good
    reason to sound.

    **IT IS NOT ABOUT A HANG, and proposal 47 D6 said it was.** D6 predicted
    the page scheduler would leave two nodes each waiting on the other until
    the watchdog killed the render. MEASURED against `tests/send_cycle.qxp`: a
    cyclic project renders in about one second, completes, and is
    byte-identical across `SMARAGD_REVAL_WORKERS` 1 / 4 / 8 over six runs —
    `FreezeContext::isComponentInStack` breaks the recursion at render time.
    The refusal is right for a weaker and truer reason: the audio a broken
    cycle produces is whatever that break happens to yield.

    **Since proposal 55 M0 the walk is SHARED** (inv. 28): the pass wires the
    subgraph `sroute::acceptInOrder` accepts from `routingCandidates_( true )`,
    and `add-send`/`set-send` ask `routingGraph().wouldCloseCycle()`. The two
    send-only copies (`ssendtapactions.cpp`'s `reaches`, this file's
    `sendReaches`) are gone. The candidate order is the one the old loop used,
    so the break and its warnings are unchanged (`send_cycle_broken` passes
    as before; watched failing with the candidates fed in REVERSE).

27. **A SEND BUS'S INPUT LEVELS MAY BE NON-UNITY; THE MASTER SUM'S MAY NOT.**
    The send level IS the bus's own per-input level (`twMixer::setInputLevel`),
    so a send needs no new DSP anywhere. `twlive::checkMasterShape` inspects
    the MASTER mixer and never a send bus, so a send at −6 dB does not disturb
    live monitoring — unlike a non-unity MASTER input, which drops it into the
    Closure path for every armed track (45 D4a rule 2).

## The ROUTING GRAPH (proposal 55 M0, D7)

28. **ONE graph decides what a routing cycle is, for the verbs and the pass.**
    `sroute::Graph` (`app/model/sroutinggraph.h`) over four edge kinds, each
    pointing from the lane whose output is READ to the lane that reads it:
    containment (child lane -> folder), send (source -> send lane), and aux and
    key, which M2 and M4 add. `routingCandidates_( enabledOnly )` produces the
    edges in a FIXED order: containment depth-first in child order, then sends
    lane by lane in index order with each lane's sources in source order (the
    top-level tracks, then the send lanes; a tap on a NESTED lane is stored and
    never wired, exactly as 47 M1 built it). `routingGraph()` is the model's
    graph, every edge added unchecked so a verb sees a cycle a file already
    carries; the pass's graph is the ACCEPTED subgraph. Containment can close
    no send cycle (a send edge only enters a send lane, and a send lane is in
    no folder) and is in the graph for D7's containment-only shapes -- a key
    from its own folder, a return inside its own source. Gated by
    `routinggraph_test` over synthetic graphs with all four kinds.

29. **INVALIDATION FOLLOWS THE ROUTING GRAPH.** The containment walk
    (`SObject::invalidateRenderChainsContaining*`) reports the chains it bumped
    and the root calls `invalidateRoutingDependents()` with them; this mixer
    hands the SAME ranges (whole chains on the whole-chain walk) to every
    routing dependent of a bumped lane, transitively, over the ACCEPTED graph
    -- a dropped cycle edge is not followed, and a dependent reached twice is
    handed only ranges it has not had. For a SEND LANE that is two things,
    both load-bearing: its bus (`invalidatePagesInRange` /
    `bumpContentEpoch`) and its own chain (`bumpRenderChainEpoch[Range]`).
    The master sum it feeds was already bumped by the containment walk whose
    root this mixer is. An edit ON a send lane is found by no containment walk
    (45 D11), so `SObject` hands the lane itself to its owner's hook as well.

    **MEASURED BEFORE M0: an edit to a send's SOURCE was inaudible on the send
    lane.** `send_source_edit_heard.qxa` read the second render byte-identical
    to the first over the region the edit had emptied. inv. 24's
    "invalidate, never bump" is about ROUTING edits, which re-wire every plug
    and re-stamp through the wiring; a source edit re-wires nothing, and
    `invalidateRenderPath()` on a send lane cannot reach its bus, which is
    ours. Each part was sabotaged alone and each failed the case: the hook
    (all five sections), the bus bump (whole: C/D/E; range: A/B/E), the lane
    bump (whole: C/D; range: A/B/E), the transitive step (B, C), the
    whole-chain and range root hooks (C/D/E and A/B), and the two system-lane
    owner hooks (D and E, one each).

30. **A SOLO IS EVERY ROOT'S BUSINESS, AND NOTHING TOLD THE OTHERS**
    (QBX-256). `insertTrack` connects a lane's `soloChanged` /
    `subtreeSoloChanged` to `trackSoloChanged()`, which runs our own pass --
    exactly what a MUTE does through `trackMuteSoloChanged()` -- and then, in
    `Global` scope only, calls `SProject::notifySoloTopologyChanged()`. Every
    root subscribes to that signal in its constructor and answers with
    `applyAudibility()` + `bumpRenderChainEpoch()`.

    Both halves are load-bearing and neither is reachable the other way. An
    arrangement root is reachable from no `SLink` in the master tree, so no
    signal of ours reaches it; and the containment walk bumps only the chains
    that CONTAIN the lane whose flag moved, so a solo on a master lane leaves
    an arrangement's asset capture VALID and stale -- its staleness is keyed
    on the CONTENT root's content epoch (`SCut::contentEpochForCapture_`),
    which no walk from the master ever touches. Mute keeps the old slot
    because mute is local in both scopes; solo has a slot of its own rather
    than a branch inside that one.

    The re-entry is safe and deliberately unguarded: our own pass has already
    run when the project's signal comes back to us, `applyAudibility()` is
    idempotent, and `twTrackMix::setClipMuted` reports an empty range when the
    flag is already right. In `Arrangement` scope nothing is published at all
    -- the other roots' answers genuinely did not change, and bumping their
    chains would be invalidation nobody asked for.

    **AND A SECOND SIGNAL, SAID UNCONDITIONALLY** (QBX-257).
    `trackSoloChanged()` also calls `SProject::notifySoloSetChanged()`, before
    the scope test and in BOTH scopes. The two are different questions and
    answering them with one signal is what would be wrong: the topology signal
    says "whose audibility must be recomputed", which in `Arrangement` scope
    is nobody else's, while the set signal says "has the set of soloed lanes
    changed", which is true in both. A consumer that merely REPORTS the solo
    -- the status bar's indicator -- would otherwise go blind in the per-root
    scope, and widening the topology signal to serve it would hand every other
    root an invalidation this invariant's last paragraph says it must not get.
    Nothing re-wires on the set signal; its only subscribers are readers.

## RETURN TRACKS (proposal 55 M2, D1/D3/D7/D8/D9)

30. **A RETURN IS WIRED BY THE PASS, NEVER BESIDE IT.** `rewireReturns()` is
    called from `reconnectTracksToMixer()` after `rewireSendBuses()` and from
    nowhere else (47 D4). It walks EVERY track of the tree (a return may sit
    in any folder), and for each return asks `STrack::wireAsReturnTrack()` --
    this module may not name `twPluginAuxTap`, so the track builds and owns
    its tap. Every pass re-points the tap's input (re-stamping it: M1's note
    that a tap's pages are stamped against its own epoch). A track whose aux
    source was cleared is handed back to its own `twTrackMix`
    (`unwireReturnTrack()`), while the source insert is still alive.
31. **A ROUTE THAT MOVED IS FOLLOWED BY `invalidateRenderPath()` ON THE
    RETURN.** Re-pointing re-stamps the return up to its own rewire and NOT
    the master lane chain and mixer rewire downstream. Measured: a return whose
    source track was deleted rendered byte-identical to the routed render
    until this was added (inv. 24's lesson, for the aux edge). **An UNWIRED
    return's route moved too** (QBX-273): a track handed back to its own
    `twTrackMix` (inv. 30) is invalidated the same way, and the walk follows
    its routing edges -- a slot KEYED from the former return kept ducking from
    its cached pages on the render after `clear-return-source` (measured: 0.25
    x dry, through both `tw.test.clap.split` and the sampler) until this was
    added. Gated by `sampler_q8_duck`.
32. **IT FAILS CLOSED, AND SAYS SO ONCE PER STATE.** No route -- a source that
    is gone, not in this tree, the master, a dropped cycle edge, a second
    return of the same `(source, slot, bus)` (the first in tree order wins,
    D9/Q4), a slot that is gone, unloaded or DualMono -- leaves the tap as the
    return's chain input with nothing wired into it: silent, never the
    return's own clip mix. `[RETURN] '<name>' is SILENT: <why>` on entering
    the state, `[RETURN] '<name>' is routed again` on leaving it; a solo
    toggle repeats neither.
33. **THE ROUTED MASK IS DERIVED HERE.** After wiring, every track's slots are
    handed the OR of the buses the ROUTED returns name
    (`STrack::applyRoutedAuxMasks`), and a slot no return names is cleared; a
    changed mask re-prepares the plugin (plugins inv. 60), so the source's
    render path is invalidated. Tracks a return names are flagged
    (`setAuxReferenced`), so a slot inserted, removed or reordered on them asks
    the root to re-run the pass (`SObject::routingInputsChanged`): remove-plugin
    + undo re-routes at once (T5), not at the next solo toggle.
34. **AUX EDGES ARE IN THE ONE ROUTING GRAPH, after the send edges** (inv. 28),
    so a cycle mixing kinds drops the AUX edge, announced as `[ROUTE] cycle:`.
    `invalidateRoutingDependents()` follows an aux edge as a CONTAINMENT walk
    from this root to the return, which also bumps every folder above it, and
    passes everything that walk bumped on (a send from a return is followed).
    Its T8 guard is "no send lane AND no return at the last pass".
35. **NOT WHILE LOADING.** The return half skips while `SProject::isLoading()`:
    tracks are inserted before the deferred resolvers give a return its source
    or a source its chain, and a pass then announced loaded returns silent
    that were not. A post-load pass registered here routes every loaded return
    once (`routeReturnsAfterLoad`).
36. **Q1 (a), ANNOUNCED ONCE PER ARM.** A live-owned source's slot renders only
    for the pump, so its returns are silent for the arm (47 D9's decision, for
    aux buses); the pass logs it once per arm and leaves the return wired.

Gated by `return_track_split_cmp` (X2.1, `cmp`), `return_track_instrument`,
`return_track_routing`, `return_track_persistence`, `return_track_refusals`
and `return_track_live_source`; the sabotage each one was watched failing
under is listed in the QBX-251 PR.

## SIDECHAIN KEYS (proposal 55 M4, D5/D6/D7/D8)

37. **A KEY IS WIRED BY THE PASS, NEVER BESIDE IT.** `rewireKeys()` is called
    from `reconnectTracksToMixer()` after `rewireReturns()` (a key may read a
    return whose tap that half just rebuilt) and from nowhere else. It walks
    every slot of every track in `allTracks_()` -- user tracks, returns, send
    lanes and the master lane: any lane with a chain may be KEYED -- and asks
    `STrack::wireSlotKey()`, which wires port 1 of the slot's insert to the
    key lane's `sendTapComponent( pre )` (this module may not name
    `twPluginInsert`). The chain's own rebuild re-wires port 0 only, so the
    pass is what keeps a key across `reorder-plugin` (T4); a slot insert,
    remove or reorder on a track with a keyed slot asks for the pass.
38. **IDEMPOTENT, OR EVERY SOLO TOGGLE RE-RENDERS EVERY KEYED SLOT.**
    `twPluginInsert::setKeySource()` stales the insert and resets the plugin
    (M3), so `SPluginSlot::applyKey()` calls it only when the plug does not
    already read that producer at that width. When it did move, the keyed
    track's render path is invalidated: setKeySource stales the insert alone,
    and every page above it -- chain, fader, rewire, folders, master -- would
    serve the old key (inv. 31's lesson, for the key edge).
39. **A KEY IGNORES MUTE AND SOLO (D6).** Nothing in the key half asks
    `ssolo::isLaneAudible`. A user track's mute is structural (its parent
    nulls its plug), so a muted key lane's chain still carries its material,
    and a solo elsewhere darkens the key lane at the master without touching
    the plug the key reads.
40. **IT FAILS CLOSED, AND SAYS SO ONCE PER STATE.** A key source that is gone,
    not a lane, not in this tree, the master or the conductor (refused by
    role: the master's sum is not in the routing graph), or whose key edge was
    dropped as a cycle leaves port 1 UNWIRED -- the plugin hears a silent
    sidechain, never a stale one. `[SIDECHAIN] '<track>' slot <n>: the key is
    SILENT: <why>` on entering the state, `... the key is wired again` on
    leaving it.
41. **KEY EDGES ARE IN THE ONE ROUTING GRAPH, after the aux edges** (inv. 28,
    34): a cycle mixing kinds drops the KEY edge, announced as `[ROUTE]
    cycle: the key edge from ... is DROPPED`. `invalidateRoutingDependents()`
    follows a key edge exactly as an aux edge (a containment walk from this
    root to the keyed track; the keyed insert sits inside its chain, whose
    invalidation forwards to its inserts), a key on a SEND LANE through the
    send-lane branch, and a key on the MASTER LANE through the master chain
    (already covered by this root's own bump). Its T8 guard is "no send lane,
    no return and no keyed slot at the last pass".
42. **NOT WHILE LOADING**, for inv. 35's reason; `routeReturnsAfterLoad()`
    runs the post-load pass when the tree has a return OR a keyed slot.
43. **Q1 (a) FOR KEYS, ANNOUNCED ONCE PER ARM.** When the keyed track or the
    key lane is live-owned, the pass logs `[SIDECHAIN] ... is not heard while
    ... is armed` once per arm and leaves the key wired.

Gated by `sidechain_duck_from_return` (X2.2), `sidechain_routing`,
`sidechain_persistence`, `sidechain_refusals`, `sidechain_cycle_broken` and
`sidechain_depth`; the sabotage each one was watched failing under is listed
in the QBX-262 PR and in proposal 55 "M4 as built".

## The ONE lane walk and the ONE broadcast rule (proposal 48 M0)

`slaneorder::flattenTrackLanes()` and
`strackbroadcast::{targetsFor, orderByLane, pruneNestedTargets}` live here
rather than in `app/model` for one reason: they have to name `STrack`, and
`strack.h` is two layers above `app/model`, whose include dirs a lower layer
cannot see. `objects/mixer` is the lowest layer that can express the type.

**What deliberately does NOT extract is the SUBMIT.** `SAppContext` exposes no
submit and no undo stack, so a `submitOverSelection` down here would mean
widening it for one convenience. The three-line macro is duplicated at each
mount ON PURPOSE; what may never be duplicated is the target COMPUTATION.

**`orderByLane` preserves "a track with no visible lane sorts LAST", and that
was an ARTIFACT before M0 rather than a decision** — it fell out of
`rowIndexOfTrack()` answering -1. It survives because the arranger's row list
IS the flattened walk with fold and hidden honoured, so a track absent from it
is exactly a track with no row. The one shape that distinguishes the two
orders is a multi-selection spanning a COLLAPSED folder, which nothing in the
qxa suite covers — `laneorder_test` is what says which order holds.

**BOTH MOUNTS WALK `SystemLanes::All`** (QBX-104), which is proposal 45's
"sends above, master last", and `All` is the `Options` default. Until then both
asked for `MasterSubtree`, so a send lane was in the model, carried a chain and
a fader, was AUDIBLE (proposal 47) and could not be seen or selected. The
change needed a second half: `SObject::laneHiddenByDefault()` is now false for
a SEND lane, because a hidden default would have kept it out of both walks
and nothing in the UI can un-hide a lane. Gated by `laneorder_test` (through
`slaneorder::arrangerOptions()` and `SMixerPane::walkOptions()`, never a copy of
them) and `qxa.send_lane_rows`.

## Moving and copying an insert (QBX-225)

`move-plugin` and `copy-plugin` (smovepluginactions.cpp) live here, not in
objects/track, because their refusals are routing questions: a moved or copied
KEYED slot must be a legal key on the destination (set-plugin-sidechain's rules,
asked of `routingGraph()` and `sarrangements::reaches`), and the returns that
read a MOVED slot follow it (`setAuxSource` to the destination, in the same
step), subject to add-return-track's rules for the new edge. Each end of either
verb names its own root, because a move may cross arrangements and the inverse
swaps the ends. A copy deep-duplicates the slot's model children through
`sobjectclone::deepCopy` (app/persistence): a save and a load of the one object,
its own SLink targets shared. Gates: `plugin_drag_*`.

## Who holds an undo pin (QBX-345)

A removal that must give back THE SAME object -- a track with its subtree, a
send lane with its chain, an arrangement root with its master lane -- keeps it
alive with an `addRef()` pin across the undo gap. **The INVERSE holds that
pin, never the forward.** The forward constructs the inverse BEFORE the detach
that drops the model's reference (so the count never reaches zero), and the
inverse's constructor takes the reference; the inverse releases it after a
successful re-attach (the model's new link or registry entry holds it from
then on) or in its destructor. The forward keeps nothing from an apply, so it
may die the moment `apply()` returns, and a redo pins afresh into the new
inverse it returns, which the undo command adopts (actions CONTRACT inv. 7).
Each pin-holding inverse deletes its copy constructor and assignment.

| forward | inverse that holds the pin | what it pins |
|---|---|---|
| `remove-track` | `restore-track` | the removed track (and so its subtree) |
| `remove-send-lane` | `restore-send-lane` | the removed send lane (and so its chain) |
| `remove-arrangement` | `restore-arrangement` | the unregistered root (and so its master lane) |
| `dissolve-arrangement` | `restore-dissolved-arrangement` | the root, every asset over it, and the master lane its placement sat on when the dissolve removes it (`pinRemovedLane()`) |

`dissolve-arrangement` as `extract-arrangement`'s own inverse
(`setPinsForUndo(false)`, QBX-284) builds NO inverse, so it pins nothing.

Until QBX-345 each forward held its pin (`heldTrack()`, `heldLane()`,
`heldRoot()`, `held()`, with `dropStalePin()` before every apply and
`releaseHeld()` called by the inverse) and the inverse BORROWED it through
`owner_`. That was safe only while the forward outlived the inverse -- true of
the undo command, which owns both halves, and false of a composite built on the
stack, where the forward dies when `apply()` returns: the class QBX-172 met as
a SIGBUS for `remove-sample` (objects/cut CONTRACT, QBX-173). None of these
forwards was in such a composite, so it was latent.

One consequence: where a removal is itself an inverse (`remove-track` for
`add-track` and `add-return-track`, `remove-send-lane` for `add-send-lane`,
`remove-arrangement` for `create-arrangement`), an undo applies it and
`SActionHistory::submit(…, true)` deletes the restore it returns at once, so
the removed object is collected then instead of being kept alive by the
removal until the next redo or the command's discard.

Gates (measured in QBX-345; every case named has `drain-pending-deletes`
between the removal and the undo). With the inverse's own `addRef()` removed:

- `remove-track`: `remove_nested_track`, `return_track_persistence` and
  `sidechain_persistence` SEGFAULT.
- `remove-send-lane`: `send_lane_remove_undo` and `send_lane_rows` SEGFAULT.
- `remove-arrangement`: `master_lane_lifecycle` SEGFAULTs.
- `dissolve-arrangement`: the ROOT pin -- six `dissolve_*` /
  `sampler_late_cycle_dissolve_replay` cases SEGFAULT and
  `dissolve_undo_keeps_master_lane` fails; the LANE pin --
  `dissolve_undo_keeps_master_lane`, `dissolve_undo_restore_plan_property`
  and `sampler_late_cycle_dissolve_replay` SEGFAULT; the ASSET pins -- four
  `dissolve_undo_*` cases fail on `assert-ref-count` only.

That arm leaves the release in place, so it also over-releases after the
re-attach. The LIFETIME claim alone was measured with the pin taken out
entirely (neither `addRef()` nor release): the same cases fail for the
track, send-lane and arrangement pairs; for dissolve, only the cases with no
asset over the root (`dissolve_created_arrangement_undo`,
`dissolve_undo_restore_plan_property`) for the root, the three above for the
lane, and NOTHING for the assets -- the CaptureRevalidator's keep-alive
(`revalPins_`) holds a registered asset headless, as QBX-284 found, so the
asset pins' lifetime half is ungated and only their count is.

**The drain is not what makes these bite.** Since QBX-306 an unreferenced
object dies through a queued re-checking functor, which the runner's
`processEvents()` delivers between actions: every no-pin arm above fails the
same way with every `drain-pending-deletes` stripped (measured on copies of
the cases). The drains are kept so the gates do not rest on that.

