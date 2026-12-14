# app/objects/track — CONTRACT

Purpose: the track object. STrack (ONE twTrackMix of the project's channel
width — the per-bus mixers retired at proposal 36 B4, see inv. 9 — clip
synchronization to it, MapPosFn wiring), its renderers, strackpath (path
resolution
used by ALL placement actions), and track/placement actions: add/remove/
move/reparent/restore-track, set-track-volume, move-clip, remove-clip.

Public headers: app/objects/track/*.h

Depends on (engine): tw/core, tw/graph, tw/mix, tw/plugins, tw/events. App
edges: per tools/check_layering.py. NOT app/objects/midi, deliberately: the
track consults MIDI-ness only through SObject::contentKind() and
SObject::resolveEventClip() (proposal 37 3.5).

Invariants (normative detail: CLIP_MODEL.md):
1. Clips are keyed by SLink* in every insertClip/updateClip/removeClip —
   never by component.
2. Every insertClip passes the mapPosFn
   (child.getSObject().mapTimelineToComponentPos) — a clip inserted without
   it plays from source position 0.
3. trackChildDurationChanged: sender() is the SObject — resolve links by
   scanning childLinks(); update EVERY link referencing the sender.
4. trackChildWasMoved: sender() IS the SLink (startTimeChanged is a link
   signal).
5. strackpath resolution: comma-separated child indices from the root
   mixer; reparent guards against self/descendant cycles.

5b. EVENT CHILDREN GO INTO THE EVENT CLIP SET, NOT THE TRACK MIX (proposal
   36 3.2). A child whose contentKind() is Event is inserted into the track's
   ONE twEventClipSet - same slots, same SLink* key rule as the track mix. (The
   sentence here used to contrast "one set per track rather than one per bus";
   since B4 a track has one mix, so there is no longer a plural to contrast
   with, and the event set's shape is simply the same as the mix's.) It is
   never inserted as a ClipEntry: a MIDI clip has no page to freeze, and doing
   so would cost a dummy freeze per page per clip plus a twView warning per
   freeze (fact M5/F12). The resolver is the generic
   SObject::resolveEventClip(), resolved ONCE per collect at the window start -
   the same coherence rule twView::resolve gives the audio path.
   Every event edit invalidates [a, INFINITY): the consumer of an event stream
   is class-1 (a synth voice carries state across pages), so a change at one
   position can
   be heard at any later one (F9). The app-side walk is the ONLY path that
   carries a clip change up to the root (F13), so touchClip alone is not enough
   - invalidateRenderPathRange must follow it.

5c. THE FEED IS REBUILT ON EVERY READ (3.2.1). STrack::eventFeed() is a stable
   twEventMerge object whose SOURCE LIST is recomputed per call: its own clip
   set plus the feed of every child track that bubbles events up (no instrument
   slot and no MIDI-out, unless the serialized midiRouting says otherwise), with
   muted and solo-excluded children contributing nothing under the shared
   ssolorules.h resolution. Rebuilding rather than dirty-flagging is deliberate:
   SOLO IS GLOBAL, so a flag would have to be poked from anywhere in the
   project, which is exactly the coupling ssolorules.h exists to avoid. The
   merge object identity is stable, so a consumer may hold it.

6. A track's plugin chain is referenced by the ATTRIBUTE pluginChainId, and
   adopted LATE (proposal 08 M4). SPluginChain is not an SLink child of the
   track — SObject::childEvent treats every child link as a clip placement — so
   the reference cannot use the loader's <SLink objectId> ordering and STrack
   registers a SProjectLoader::deferResolve() lambda instead, which runs when
   the object dictionary is complete. adoptPluginChain() then does what a
   loaded chain's slotInserted signals never could (they were emitted while the
   chain had no owner): CHANNEL count on every slot FIRST — it selects the
   channel-mismatch mapping — then one insert per slot appended to the track's
   twPluginChain in slot order.

8b. VOLUME REACHES THE POST-FX GAIN STAGE, MUTE STAYS STRUCTURAL (proposal 37
   P3a / D5). onTrackVolumeChanged() targets cpGainStage_, the twGainStage
   STrack wires between cpDspChain_ and cpRewire_, so the fader is applied AFTER
   the inserts; twTrackMix::setTrackGain is a no-op until P5 deletes it. The
   gain stage is part of the render chain like any other component:
   setChannels() sets its width, bumpRenderChainEpoch()/…Range() must include
   it, and ~STrack drops it. Missing it from either bump makes a fader change
   inaudible until some unrelated edit invalidates.
   MUTE IS NOT ROUTED THERE. onTrackMuteChanged/solo keep nulling the parent's
   input plug (twMixer) and skipping the clip entry (twTrackMix, for folder
   lanes), because mute belongs to the summing CHANNEL — an asset windowing a
   muted track must still capture its material. twGainStage HAS a ramped audio
   mute; nothing calls it until P5's `self:Muted` lane does.

9. A TRACK IS ONE twTrackMix + ONE twPluginChain + ONE twGainStage + ONE
   twRewire, N CHANNELS
   WIDE, AND N IS THE PROJECT'S (proposal 36 B4). It used to be N parallel
   width-1 twTrackMix + twPluginChain pairs, one per "bus", built by
   setNBusses() — which could only GROW (a shrink was Q_ASSERT_X( false, ... ),
   compiled out of the shipped build, so it returned SILENTLY and left stale
   wiring) and had to back-fill every existing clip into each new mixer without
   double-inserting it. setChannels() replaces it: the components are built on
   the FIRST call and a later call only re-widths them, so nothing is created or
   destroyed and 8 -> 2 is an assignment. It is a slot, connected to
   SProject::channelsChanged, and it is the ONLY writer of the width.

10. THE nBusses ATTRIBUTE IS NO LONGER WRITTEN, AND IS READ AND IGNORED
   (proposal 36 B4). A track has no bus count; it has the project's width,
   which is persisted once, as <SProject channels='N'>. A second per-track copy
   would be a second authority, and that exact drift has already cost this
   project once — the loader defaulted the attribute to "1" while the
   constructor built 2, so a file omitting it asked for a shrink. A file that
   still carries one gets exactly one warning per track and no effect; pinned by
   project_channels_test's testTrackIgnoresLegacyBusCount.
7. STrack holds an SLink REFERENCE to its chain (cpPluginChainRef_), for the
   constructor-made chain as much as an adopted one. An SObject whose refcount
   reaches zero deleteLater()s itself, and the loader's temporary handle links
   die in ~SProjectLoader — so without a reference of our own an adopted chain
   would be destroyed moments after adoption. Holding one in BOTH paths also
   keeps nRefs (a serialized attribute) identical between a new and a loaded
   project, which is what lets a save/load/save comparison be byte-equivalent.
   Dropping the old reference is also what retires the empty chain the
   constructor made.
   Because it is NOT a child link, STrack publishes it from
   ownedRefLinks() (model/CONTRACT.md 6b) — the track -> chain edge is
   otherwise invisible to anything walking the reference graph, and
   ~SProject's survivor ordering then freed the chain before the track.
8. A slot's wire schema is descriptor_ VERBATIM, never effective_
   (spluginslot.cpp). effective_ carries the registry's resolved module path;
   serializing it would silently absolutize a relative path and make the
   project machine-specific. SPluginSlot::serializeSelfAttributes calls
   SObject::serializeSelfAttributes FIRST — that is what emits id=, and without
   it SProjectLoader::createObjects aborts the WHOLE load.
9. MIDI output (proposal 37 P7b) is three serialized attributes and nothing
   more: `midiOutPort` is a PORTABLE device NAME (never a machine-local id —
   `SSettings` maps the name to a WinMM index / CoreMIDI uniqueID / ALSA
   "client:port" per machine, the same split the audio output device uses),
   `midiOutChannel` is 0-BASED 0..15 with -1 meaning "as authored", and
   `midiOutOffsetMs` is a signed +-500 ms send offset where POSITIVE means SEND
   EARLIER. All three are written ONLY when they are not the default, so every
   project written before proposal 37 re-serializes byte-identically. The track
   itself opens no port and sends nothing: `SMidiOutPump` (main/shell) reads
   `hasMidiOut()` and the feed.
10. hasMidiOut() feeds `bubblesEventsUp()`, so GAINING OR LOSING A PORT changes
   the `auto` routing rule ("consumed here, or bubbled up") and therefore what
   the PARENT's feed — and its instrument — receives. `setMidiOutput` range-
   invalidates `[0, inf)` on that transition and only on it; a channel or
   offset change moves no audio and invalidates nothing.

11. THE INSTRUMENT IS SLOT 0 WITH A ROLE, AND THE ROLE AND THE POSITION ARE ONE
   FACT (proposal 37 P3b, design D3). `STrack::instrumentSlot()` is the ONLY
   definition: slot 0 of the plugin chain when `getDescriptor().isInstrument`,
   else null. It reads the STORED descriptor, not the resolved one, so a track
   whose instrument is not installed on this machine still looks like an
   instrument track (the placeholder keeps the declared shape — plugins inv.
   17). Everything derived hangs off it and nothing is stored twice: the head's
   "I" glyph, the FX strip's `kind=instrument` row, `bubblesEventsUp()` ("an
   instrument CONSUMES the events here, so they do not bubble"), and the tail in
   `getDuration()`. The three rules the ACTIONS enforce: an instrument
   descriptor lands at index 0 whatever `slotIndex` asked for; a SECOND
   instrument is REFUSED (one event feed per track — a second one would either
   duplicate every note or silently take none); `reorder-plugin` across slot 0
   is refused in both directions.
12. SLOT 0 GETS THE TRACK'S FEED; EVERY OTHER SLOT HAS IT TAKEN AWAY
   (`syncInstrumentSlot`, proposal 37 P3b). The processor holds a
   `twEventSource*` and never walks the model, so the merge's SOURCE LIST — which
   moves when a child is added, re-parented, muted, solo-excluded or re-routed —
   is rebuilt on the MAIN thread by `refreshInstrumentFeed()`, called from
   `bumpRenderChainEpoch()` and `bumpRenderChainEpochRange()`. Those are exactly
   the points every model change that reaches this track already passes through,
   and the call is guarded on there BEING an instrument, so a project without one
   pays two pointer hops. An event edit reaches the slot-0 insert's pages by the
   same route a bypass does — the track's own `bumpRenderChainEpochRange` into
   `cpDspChain_->invalidatePagesInRange`, because an `SPluginChain` is not an
   `SLink` child and the root-down walk cannot find a slot (inv. 5's pitfall).
   The range is OPEN-ENDED on the right for an event edit: the consumer is
   class-1 (design F9), and `applyChildTrackAudibility()` widens to
   `EVENT_DIRTY_END` too when this track holds an instrument, because a muted
   child stops contributing EVENTS as well as audio.
13. THE PROJECT END OF AN INSTRUMENT TRACK IS "LAST EVENT CLIP END +
   tailFrames()" (proposal 37 P3b, design 3.1). `eventEndTime()` is the event
   extent alone — own Event children plus the same question of every child that
   bubbles up, WITHOUT the mute/solo resolution, because a project must not get
   shorter because a lane happens to be muted right now — and `getDuration()`
   takes the max of the audio extent and `eventEndTime() + tailFrames()`. The
   tail is added to the EVENT extent only: an audio clip must not gain a synth's
   release. `SPluginSlot::tailFrames()` never materializes a processor, because
   `getDuration()` is reachable from a render thread.
14. **The RUN BARRIER finds its instrument tracks by WALKING, not by a
   registry** (proposal 37 P3c). `sinstruments::collectInstrumentTracks(root,
   out)` (`app/objects/track/sinstrumenttracks.h`) is a depth-first walk of the
   LANE tree — `isLane()` only (proposal 41 D3 split lane-state from the more
   general `isPathContainer()`), exactly as `ssolo`'s walks do, so a
   folder track's own instrument and a leaf's are both found, and a fragment
   (which is a path container but never a lane) is never descended into. It
   lives here and not in the shell because it is a fact about how a track
   tree is shaped.
   Deliberately not a maintained list: a registry would have to be kept in step
   with insert/remove/reorder-plugin, the undo of each, track add/remove/
   reparent and project load — nine places, every one of them a chance to hand
   the barrier a dangling pointer — and the walk runs once per transport start,
   never per page, per block or per edit.

`move-clip` TO ANOTHER LANE asks the whole-graph cycle guard before the link
moves (QBX-267): `sarrangements::placementWouldCycle( clip's object, dest )`,
which with the shell's walk installed follows NassauDigital sampler asset
links too (objects/sampler inv. 22). It refuses an asset placement moved into
its own container's tree — a PLAIN reference cycle move-clip never refused
before — and one whose asset reaches a sampler that links an asset over the
destination, each with its own line. A same-lane move (the edit-group
broadcast's only kind) changes no containment and is not asked. Gated by
`sampler_late_cycle_move_clip.qxa`.

Self-registration (Phase 5): strack.cpp registers "STrack" and
spluginslot.cpp registers "SPluginSlot" with SProjectLoader from a static
initializer (spluginchain.cpp registers "SPluginChain").

How to test: render_split_slip_offset.qxa (move-clip across tracks +
removeClip), render_sawtooth_with_effects.qxa (reparent),
test_track_*.qxa (UI), plugin_slot_roundtrip.qxa + plugin_missing_placeholder.qxa
(the slot/chain round trip and the missing-plugin placeholder);
track_list_view_roundtrip.qxa (inv. 24 — fold state is a plain STrack
attribute now, and survives save/load exactly);
mc_track_width.qxa (the track root really carries N distinct channels, and the
master is their sum), mc_width_change.qxa (2 -> 8 -> 2 including the undo
direction), mc_legacy_pull_wide.qxa (the same, with SMARAGD_REVAL_WORKERS=0 so
there is no scheduler at all) and project_channels_test (the project's width
reaches the track, and the legacy attribute does not).
The instrument slot (proposal 37 P3b): instrument_sine_render.qxa (three
formats, closed-form level and pitch per second), instrument_mixed_track.qxa
(the pass-through sum, and `x + 0.0f == x` as a byte compare),
instrument_edit_reaches_render.qxa (an event edit reaches the slot-0 insert's
pages, and the reposition before it is inaudible),
instrument_transpose_and_velocity.qxa, instrument_bypass_keeps_voices.qxa,
instrument_slot_rules.qxa (the three slot rules, the derived glyphs and the
project end) and instrument_folder_drums.qxa (one instrument on a folder playing
its children's patterns, with mute and the two-overlapping-notes rule).
STEREO IS GATED SINCE 2026-08-17 -- the cases above read CHANNEL 0 only,
because P3b predates the wide sink (36-B5): instrument_stereo_render.qxa walks
the four generator mapping rows per channel out of a rendered file (DirectGen,
GenFold, the refused narrow-generator row, and MonoSpread's deliberately EQUAL
channels), and automation_stereo.qxa does the same for a self:Volume ramp and a
slot param: step.
The run barrier's walk (proposal 37 P3c) is exercised by
instrument_render_determinism.qxa, its cross-process driver
instrument_render_determinism_xproc and instrument_locate_continuity.qxa.

Known debt: strackpath being here forces objects/track edges from every
action slice — a path-resolution service extraction is a Phase 6 candidate.

## Automation lanes (proposal 37 P5, design D5 / §3.3)

11. **LANES ARE OWNER-HELD AND ARE NEVER `SLink` CHILDREN.** An `SAutomationLane`
    is a plain `QObject` in a `std::vector<std::unique_ptr<>>` on `SObject`, and
    it is serialized INLINE as `<automation><lane …><p …/></lane></automation>`.
    That is the persistence contract, not a shortcut: the project loader orders
    and resolves on `<SLink>` children only, so an older build reads the element,
    recognises nothing and ignores it. A lane as an `SObject` would need an id, a
    link, a place in the load order and a policy for what happens when its owner
    is dropped — for a breakpoint table with no independent existence.

12. **A TRACK OWNS `self:Volume` AND `self:Muted`, AND BOTH REACH `twGainStage`
    (POST-FX).** `STrack::pushTrackAutomation()` is the only writer;
    `onAutomationChanged()` pushes and then calls `invalidateRenderPathRange()`
    with the EXACT range, because a gain stage is class infinity and pure.
    `applyAutomationToEngine()` is the load-path replay, called once the chain
    exists. `self:Pan` is deliberately absent, and the ORIGINAL reason has
    expired: it read "until the sink is stereo (36-B5)", and the sink went wide
    at B5 — `automation_stereo.qxa` now asserts a volume lane on both channels,
    so there IS somewhere to hear one. What is missing is the pan itself: no pan
    law and no pan stage in the graph, no clip/track model carrying one, and
    `SObject::pan_` still serialized with **zero consumers** (proposal 36 §7
    trap 3). Proposal 36 §8 names panning a non-goal and proposal 37 §12 leaves
    it to a later proposal. A pan lane would still store a number nothing could
    hear — but it is now **unblocked rather than impossible**.

13. **A CLIP's `cut:Gain` REACHES THE MIX THROUGH THE TRACK, NOT THROUGH THE
    CUT.** The curve lives on the WINDOW (an `SCut`), which is not allowed to
    know its track, and it is consumed by the track's `twTrackMix` clip ENTRY.
    `STrack::refreshClipGainCurves()` re-reads every child's lane and pushes it,
    and it runs from `bumpRenderChainEpoch[Range]()` — the one place on the MAIN
    thread that every model change already funnels through, exactly as
    `refreshInstrumentFeed()` does and for the same reason. A take stack is
    asked for its ACTIVE take (`windowTakeAt(-1)`), so an inactive take keeps
    its own envelope and contributes nothing until it is selected.
    Since proposal 49 M1 it also pushes the window's PAN (`setClipPan`), from
    the SAME window `parametersOf` resolves: a wrapped column pans by the
    WRAPPER, a direct one by its ACTIVE TAKE. `SLaneFragment::
    refreshClipGainCurves()` mirrors it; forgetting the twin makes a pan inside
    a fragment inaudible exactly the way proposal 41 M2b found for volume.

14. **A SLOT's `param:` LANE INVALIDATES `[a, INT64_MAX)`, AND IT NEEDS THE
    TRACK TO DO THE WALK.** `SPluginSlot::onAutomationChanged()` pushes the
    curves into the processor and emits `audioInvalidatedRange(start, end)`;
    `STrack::onPluginSlotAudioInvalidatedRange()` turns that into
    `invalidateRenderPathRange()`. `SObject::invalidateRenderPathRange()` FROM
    THE SLOT is a no-op — the walk goes down from the project root through
    `childLinks()` looking for `this`, and an `SPluginChain` is deliberately not
    an `SLink` child of its track (the proposal 08 M5 finding, pluginui inv. 6).
    The range is open-ended because a plugin is CLASS 1: its DSP state at any
    position depends on everything before it (design F9).

15. **A STATIC EDIT ON A READ-FAMILY LANE BECOMES A POINT AT THE LOCATOR.**
    `set-track-volume` / `set-track-mute` on a track whose lane's mode is
    read/touch/latch/write commit a one-point `set-automation-points` instead of
    writing the static value, and return ITS inverse. Without that the fader
    moves, the render does not, and the undo stack carries a step nobody can
    hear. Trim and Off are NOT redirected — there the static value is still the
    thing being edited (design §11 decision 3). The locator comes from
    `SAppContext::getGlobalLocatorPos()`, which P5 added for exactly this.

## Live input / monitoring (proposal 21 L1b, design D9)

16. **`trackInput` is a PORTABLE STRING and `isLiveOwnedLane` is a WIRING
    PREDICATE.** The input selector is stored as written
    (`none | audio:<device>:<mask> | midi:<port>:<ch|any> | keyboard`) and
    parsed once, by the plan builder, on the main thread — the model's job is
    to round-trip it, and an unknown spelling must survive a save/load rather
    than be normalised away. `monitorMode` is `auto|on|off` with AUTO the tape
    machine (input while STOPPED or RECORDING) for an AUDIO input and always
    live for a MIDI input (`hasMidiTrackInput()`, QBX-431, shell inv. 100;
    `monitorEffective()` is the one place that says so) -- and, since QBX-141, `default`,
    a new track's mode, which follows the user's option (inv. 50, which also
    owns the file spelling). Both are written only when they
    are not the default, so every project written before this phase
    re-serializes byte-identically, and `liveOwnedLane_` is NEVER written: it
    describes this session's monitoring, not the project.

17. **`isLiveOwnedLane()` is consulted at the two places solo already is and
    NOWHERE ELSE** — `SStdMixer::reconnectTracksToMixer` nulls a top-level
    closure member's plug, `STrack::applyChildTrackAudibility` `setClipMuted`s
    a nested one — and it is deliberately kept OUT of `ssolo::isLaneAudible`.
    Folding it in would drop a live child's EVENTS from a folder instrument's
    feed and darken its meters, which are exactly the two things a monitored
    track must keep doing.

17a. **`applyChildTrackAudibility()` OWNS EVERY CLIP ENTRY'S MUTE, not only a
    nested lane's** (QBX-256). `twTrackMix::setClipMuted` has no other caller
    anywhere, so this pass is the single writer, and since the solo scope
    became an option it hands a plain clip entry a flag as well.

    It is `false` for every clip unless ONE case holds: `Global` scope, solo in
    force, and this lane audible ONLY because it reaches the soloed lane
    through a placement (`ssolo::ownMaterialSoloed()` is what tells that apart
    from "this lane is what was soloed"). Then each clip that does not itself
    reach a soloed lane is muted, because the lane has to stay wired -- cut it
    and the path to the soloed lane goes with it -- while the material it
    holds of its own is not what the user soloed. Measured before the clip
    half existed: a carrier lane with one copy of its own played 0.1333 where
    the soloed lane alone is 0.06665, and `solo_scope_project_wide.qxa` stage
    G pins it with G2 as the control, since a clip muted and never unmuted
    would satisfy G too.

    Outside that case every clip is handed `false`, which `setClipMuted`
    reports as an empty range, so an ordinary project and `Arrangement` scope
    pay one comparison per clip and change nothing.

17b. **`applyChildTrackAudibility( SObject *root )` TAKES ITS ROOT, and three
    other sites in this file ask `rootHolding()` for theirs** (QBX-245).
    The root is the top of the tree the solo rule walks for a soloed
    ANCESTOR, and all four sites asked `splacements::rootContainer()` — the
    MASTER — so for a track living in an arrangement they answered about a
    tree it is not in: `anySoloInForce` read the wrong tree in per-root scope
    and `underSoloedAncestor` never found the track's real folder ancestors.

    The signature differs between them on purpose. This pass is the hot
    top-down one — `SStdMixer::applyAudibility()` drives it on every mute and
    every solo change and it recurses through every folder — and the driver IS
    the root, so it passes `this` and the recursion hands the same one down;
    resolving per level would be a whole-tree search per folder. `eventFeed`,
    `trackChildWasAdded` and `collectChildSumEnvelope` hold only their own
    identity, so they ask `splacements::rootHolding()`, object first, once per
    call. `childTrackMuteChanged` is a gesture that starts here and does the
    same. There is no default: defaulting to the master is the defect the
    signature removes.

    **GATED BY `arrangement_folder_solo_scoped.qxa`, AND ONLY IN
    `arrangement` SCOPE.** In the `global` default `isLaneAudible` does not
    consult `root` at all and `anySoloInForce` folds over every root, so the
    argument is INERT there and a master-rooted read answers exactly what a
    correct one does — measured: restoring the master read changed nothing in
    531 other tests. The case also needs a folder that is AUDIBLE while one
    of its children is not (audible because it holds a soloed lane, with a
    second child that is not that lane): an inaudible folder has had its plug
    nulled by the root mixer already, and a folder whose every child is
    audible has nothing to mute. Two coherent copies measure 0.1333 against
    one at 0.06665, and the same stages pin `collectChildSumEnvelope` at ±50
    against ±25 with tolerance 0, so what is heard and what the overlay draws
    cannot drift apart.

    **NOT GATED: `eventFeed`'s root.** Witnessing it needs a folder
    INSTRUMENT with nested MIDI lanes inside an arrangement — a plugin and
    MIDI fixture no case has — and the sabotage that restores the master read
    there changes nothing any case measures. Recorded rather than papered
    over; the line itself is the same one-call `rootHolding()` the two gated
    siblings use.

18. **`ArmedForRecording` is INERT ON LOAD.** The flag round-trips through the
    file untouched, but a track that arrived armed is not a monitoring source
    until the user arms it in THIS session (`SLiveMonitor::projectChanged()`
    records the set). Opening a project must not open the microphone.

19. **A LIVE RECORDING GOES INTO NEITHER THE BUS MIXERS NOR THE EVENT CLIP
    SET** (proposal 21 L3b, design D7). `trackChildWasAdded` /
    `WasRemoved` / `DurationChanged` route on `SObject::isLiveRecording()`
    BEFORE they route on `contentKind()`, and the route is "do nothing but the
    duration bookkeeping". The argument is exactly the one invariant 5b makes
    for a MIDI clip: a growing recording has no root component, so inserting it
    as a clip entry would cost a dummy freeze per page per clip AND make
    `twView::getComponent() returned nullptr` fire once per freeze forever —
    and its length moves ten times a second, which is the traffic design D7
    says must not reach the root. The predicate is on the BASE CLASS for the
    same reason `contentKind()` is: the track must route by it without knowing
    the concrete type, and `objects/track` has no edge to `objects/wave`.

20. **WHILE A LANE IS LIVE-OWNED, THE ROOT WALK IS DEFERRED AND ISSUED ONCE AT
    DISARM.** `invalidateRootWalkOrDefer()` accumulates the union of the ranges
    and `setLiveOwnedLane(false)` flushes exactly one
    `invalidateRenderPathRange()` (design D7). The walk is the expensive half
    of a clip edit — from the project root down, per hop, mapping domains —
    and while the pump owns the lane its frozen output is not being summed at
    all, so a walk per edit buys nothing. Note this is the GENERAL rule for
    edits during monitoring; the growing recording clip is covered by 19 and
    never reaches it.

19. **A `midi:` / `keyboard` `trackInput` makes the CONSUMER a live source, not
    the track** (proposal 21 L2, design D4). `trackInputMidiPort()` /
    `trackInputMidiChannel()` parse the spelling; who SOUNDS the notes is the
    live monitor's question and it answers it with `sliveplan::midiConsumerFor`,
    which walks the routing up the way `eventFeed()` walks it down. `keyboard`
    is a whole spelling rather than a scheme because there is exactly one such
    port and it exists on every machine; `midi:keyboard:any` means the same
    thing.

21. **`SPluginSlot::reportedLatencyFrames()` is REPORTED, and since proposal 60
    M4 (QBX-409) compensated in the FROZEN graph** (proposal 21 L5). It exists
    here for the same reason `paramRows()` does: the FX strip and the transport
    readout have to show it, and the number belongs to the plugin the slot owns.
    **What compensates for it**: the render graph (every sum aligns its inputs
    by path, the render reads the root ahead by path(root); tw/graph CONTRACT
    L1-L3), so a TRACK's latent insert costs a render nothing, since M5
    (QBX-410) neither does one on a send lane, before a return's aux or on a
    key lane (the send bus and the master are sums, and a keyed insert aligns
    its key with its main input), and since M6 (QBX-411) playback reads the
    root ahead too, so it costs playback nothing either. Since M7 (QBX-412)
    an asset capture and a sampler bounce cost nothing either: they read
    their content ahead and store aligned pages (D8), and a placed cut is a
    latency SOURCE to its clip sum (`SObject::isLatencySource()`, passed to
    `twTrackMix::insertClip`). Since M10 (QBX-414) the live lane compensates it
    too, by delaying the BACKING by the latest live path (shell inv. 97), unless
    constrain is on (shell inv. 98), and every mount that displays it says so
    (the mounts' wording finished there). 0 for a Missing or Unsupported slot,
    and 0 for the many plugins that report nothing.

    **Since proposal 60 M3 (QBX-407) it is the slot's CACHE**,
    `twPluginSlotProcessor::latencyFrames()` -- the number the graph's
    `ownLatencyFrames()` reads -- never a fresh query of the plugin, so the
    badge and the render cannot disagree about a slot. An instrument's latency
    counts (it was the effect pre-roll's 0 before). The cache is written on
    the main thread only: at every prepare; after a saved state is replayed
    into the instances (`ensureChannels`, `restoreState`, `reloadPlugin` --
    `ensureChannels` prepares BEFORE it loads, so the prepare's value was the
    plugin's default, QBX-406); and on a REAL change found by the slot's
    latency guard.

    **THE RESTART GUARD IS THE SLOT'S** (D7, moved from
    `SPluginNativeEditor::handleRestart`). A plugin's request to be looked at
    -- CLAP `request_restart` / `clap_host_latency::changed()`, VST3
    `kLatencyChanged`, an open editor's restart report -- buys ONE look at its
    latency and parameter count, compared with the cache and the slot's
    parameter-count baseline. An EXTERNAL CLAP `request_restart` is honoured
    FIRST -- the format's restart, then the look (the author's ruling,
    convention `clap-request-restart-honoured-echoes-ignored`; requests raised
    during that restart are echoes, drained unanswered; plugins CONTRACT, the
    latency bullet); every other request compares BEFORE anything happens.
    Identical: logged at debug ("restart with no observable change") and
    nothing else moves. A latency change:
    the format's restart, the cache, `latencyChanged()` for the badge, and
    -- since proposal 60 M8 (QBX-413) -- `realignForLatency_()`:
    `SProject::publishLatency()` at once (it stales exactly what the walk
    finds moved and reaches a running engine, which flips its read-ahead
    under the crossfade) and, on the next event-loop turn,
    `SAppContext::pluginLatencyChanged()`, which republishes the live plan
    (`realigns=` in `describeLatency()`). A parameter-count change:
    `notifyPluginEdited()`, as the editor always did. A HOST parameter edit
    (`notifyPluginEdited()`) first SETTLES: the CLAP instances get their
    queued edits now and the request that raises is answered before the edit
    stales anything (plugins CONTRACT, the latency bullet), so the next render
    after an edit made while stopped is aligned. Gated by `qxa.
    latency_fixture_render` (B), `qxa.latency_runtime_change_playback` and
    `qxa.latency_change_republishes_live_plan`.
    The comparison is against the CACHE, not against what a window last saw,
    so there is no "first restart after opening is acted on" exception and no
    window is needed: a 100 ms main-thread timer (`SPluginSlot::
    kLatencyPollMs`) polls EVERY slot, and the poll TRY-locks the processor --
    a render in flight leaves the request for the next tick, so the main
    thread never waits for a page. Gated by `qxa.latency_cache_follows` (a
    state, a runtime change through the editor-less poll, fifty same-value
    resets with 0 changes and 0 invalidations, the VST3 twin, a project load),
    `qxa.plugin_restart_no_livelock` (the editor route) and `plugins_test`
    "proposal 60 M3".

22. **`hasChildTracks()` IS THE ONE DEFINITION OF "THIS IS A FOLDER"**
    (proposal 39 M3). Any child link whose object is an `STrack`. The arranger
    spelled it locally in `sstdmixerview.cpp` to decide whether a row gets a
    fold triangle; the folder-sum overlay asks the same question, and two
    spellings of it is one more than there should be. The local copy is gone.

23. **`collectChildSumEnvelope()` IS A SUM OF ENVELOPES, AND IT NEVER TOUCHES
    THE ENGINE** (proposal 39 M3, design D3). The walk, in full:

    - Direct children first: each starts at ITS OWN linear gain
      (`pow(10, volumeDbSnapshot()/20)`), and recursion multiplies each further
      level in. So a descendant's contribution carries the product of the gains
      of every track from its own track up to but **EXCLUDING** the track being
      asked. **Our own fader is nowhere in our own answer**, which is M2's rule
      applied to the lane the overlay is drawn on; a child one level down is
      not that lane, so its fader does count.
    - **Audibility is `ssolo::isLaneAudible`**, resolved once per walk against
      the project root, never a local `isMuted()`/`isSolo()` chain. An
      inaudible lane contributes nothing. `main/timeline/CONTRACT.md` inv. 10
      records what the local copies cost the last time: a solo nested inside a
      folder was a no-op and the meters disagreed with the ear. Note this is
      audibility ONLY — `isLiveOwnedLane()` is deliberately not consulted, for
      the same reason inv. 16-18 give: a live-owned lane's clips still exist.
    - A clip is asked through `SObject::getInlineRenderer()->collectEnvelope()`
      — never by concrete type — and is given **its own pixel span**, sized the
      way `STrackRendererInline`'s clip loop sizes the rect it draws that clip's
      waveform into. Handing a clip the whole lane window would be silently
      wrong rather than imprecise: a cut's collect clamps a negative
      clip-relative position to 0, so a clip starting after the window's left
      edge would smear its audio across every column. Gate:
      `envelope_offset_window.qxa`, the only case whose clips AND window both
      start somewhere other than 0 — which is why `folder_sum_preview.qxa`
      passes with the span reverted and this one fails 18 assertions.
    - **The accumulator is `int32` and the clamp to [-127,127] happens ONCE, at
      the end.** `preview_t` is a `signed char`: accumulating in it wraps, and a
      wrap makes two loud children draw QUIETER than one — a failure that looks
      like a feature. `folder_sum_preview.qxa` gates both directions (exact
      doubling where it fits, exactly 127 where it does not).
    - **False, writing nothing, when nothing contributed**, so the painter draws
      nothing at all rather than a flat line at zero.

    It runs on the MAIN thread from `paintEvent` and must never block, freeze,
    demand a page or wait — every probe is an index into an array a child's
    preview already built. The exact answer (this track's own `getPreview()`,
    which really is the summed output) goes through `requestPage()` and is
    therefore unusable here; see `main/timeline/CONTRACT.md` inv. 22.

24. **FOLD STATE IS A PLAIN SERIALIZED ATTRIBUTE ON `STrack`** (fix/
    track-list-polish m), `isCollapsed()`/`setCollapsed()`, written as
    `collapsed='true'` only when true — same non-default-only rule as
    `midiOutPort`/`trackInput`/`monitorMode` above, so every project saved
    before this attribute existed re-serializes byte-identically. It used to
    live only in a view-owned `QSet<STrack*>` on `SStdMixerView`
    (`main/timeline/CONTRACT.md` inv. 18's "fold set"), which meant it reset
    to expanded on every load and needed its own entry in `pruneUiState()`'s
    per-track pruning walk to avoid a dangling key when a track was removed.
    Neither is true any more: being an ordinary object attribute, it survives
    save/load for free and dies with the object automatically. It changes no
    audio and nothing in the render path reads it — purely a UI fact that
    happens to be worth remembering across a reload.

## Feel Flow (proposal 40 M2)

25. **`SFeelFlowTrackBounce::feelFlowForUi()` is an atomically-swapped
    shared_ptr UI cache, the `SPlainWave::onsetsForUi()` pattern verbatim**
    (`main/objects/wave/CONTRACT.md`). The FIRST call after a fresh,
    successful bounce does ONE `twSidecarStore::loadAny()` (never a demand);
    a MISS or "no bounce yet" caches an EMPTY result so a repaint never
    re-hits the store; the analysis job's completion resets the slot to null,
    forcing exactly one reload — whether that job succeeded, found nothing
    analyzable, or the content was already valid and only the epoch snapshot
    moved. `STrack::feelFlowForUi()` forwards to the holder and returns
    nullptr ONLY when no bounce has ever been started (the holder itself does
    not exist yet); freshness is a SEPARATE question, deliberately not folded
    in — a caller (the lane painter, `main/timeline/CONTRACT.md` inv. 49)
    checks `feelFlowStale()` itself.

    **The band's colour law is PALETTE MEMBERSHIP from ONE authoritative LUT,
    `STrackRendererInline::feelFlowPalette()`** (2026-08-21 follow-up, over
    the requester's explicit request for AGGRESSIVE visibility — "rainbow, in
    case I miss shades of grey" — against the original partial-alpha tint
    mixed from the lane fill). A quantized 24-step hue ramp, red (low
    compliance) through yellow to green (high compliance), full saturation,
    value ~0.85, fully OPAQUE (alpha 255); `feelFlowPaletteIndex(compliance)`
    is the one quantization function. Both the painter
    (`drawFeelFlowBand`) and the pixel gate (`SMainWindow::describeLaneOverlay`'s
    band-mode exact-RGB classification, `main/timeline/CONTRACT.md` inv. 49)
    read this SAME array — never a second copy of the ramp. Chosen over the
    old lane-fill-relative interpolation deliberately: the palette no longer
    depends on a track's own fill colour, which is what makes an exact-RGB
    LUT match possible at all. The gate got STRONGER for it, not weaker: an
    absent-or-stale band is now asserted as an EXACT zero LUT pixels
    (`maxLutPixels="0"`), where the pre-existing luminance-relation gate could
    only name a measured noise floor with margin (a clip's own waveform paint
    lands inside that relation too). Computed once (function-local static);
    no per-column allocation anywhere in the paint path (inv. 1).

## Feel Flow tuning panel + trained mode (proposal 40 M3)

26. **Trained-mode state is serialized on `STrack` as an INLINE, NON-`SLink`
    element** (`<feelflow mode='adaptive'|'trained'><trained data='...'/>
    </feelflow>`, base64 = `twGrooveTrainedStructureSerialize`'s wire
    format) — the automation-lane discipline (inv. 11), not a second one:
    `STrack` overrides `serialize()`/`readPostChildrenAttributes()` FULLY
    (mirroring `SObject::serialize()`'s own body, the way
    `SMidiSequence::serialize()` does for its `<events>` payload) rather than
    hooking into a shared seam, because `SObject` offers none there. Written
    ONLY when `feelFlowMode_ != Adaptive` or a trained structure exists, so a
    project that has never touched Feel Flow's mode re-serializes
    BYTE-IDENTICAL to a pre-M3 build and every existing golden is untouched.
    An older build simply ignores the element, exactly as it already ignores
    `<automation>`.
27. **The analysis params blob carries `mode`/`trained` ADDITIVELY, and ONLY
    for `mode == Trained`** (`twGrooveAnalysisParams::serialize`,
    `tw/sidecar/twgrooveaspect.h`) — a default-constructed params blob (every
    M1/M1b/M2 caller, and every track that has never touched the mode) stops
    at exactly the pre-M3 byte sequence, so its `paramsHash` and every cached
    `groove.res`/`groove.ev` store entry keyed from it are UNCHANGED. Only a
    track actually switched to Trained mode mints a new (and by construction
    DIFFERENT) key — which is also what makes AC 4's param-aware staleness
    work with no engine-side epoch bump: `SFeelFlowTrackBounce::isStale()`
    rebuilds the track's CURRENT effective params (`STrack::feelFlowMode()` +
    `feelFlowTrainedStructure()`), hashes them the same way, and compares
    against `paramsHashAtBounce_` — recorded from the SAME `twGrooveAnalysisParams`
    the bounce+analysis job actually ran under, built on the calling
    (main) thread by `SFeelFlowTrackBounce::start()`, NEVER re-read from the
    track inside the background job (which runs arbitrarily later, on
    another thread, with no synchronization of its own over `STrack`'s
    mode/trained members).
28. **`twGroovePendulumTrainStructure`'s `trainedHasRegion` is ALWAYS sized
    to the front end's region count, never empty, even on total training
    failure** (`twgroovependulum.cc`) — so "has this track EVER been
    trained" (`STrack::feelFlowHasTrainedStructure()`, a null check on the
    `unique_ptr`) and "did THIS training pass recover anything"
    (`std::any_of` over `trainedHasRegion`, `SLearnFeelFlowAction::apply()`)
    are two DIFFERENT questions answered two different ways — conflating
    them (checking `.empty()` for the second) would make `learn-feel-flow`
    silently accept a selection with no recoverable groove and store an
    all-false structure that never falsifies. The SAME `.empty()` check is
    correct at the `twGrooveAnalysisParams::trained`/`buildEffectiveGrooveParams`
    layer, because there it is asking the FIRST question (a
    default-constructed `twGrooveTrainedStructure` has `trainedHasRegion`
    genuinely empty — no `TrainStructure` call has ever populated it).

29. **A RESIDUAL-EXPORTING PLACEMENT IS DUAL-INSERTED, KEYED BY THE SAME
    `SLink*`** (proposal 41 D4/M3). `trackChildWasAdded` inserts an audio-kind
    child into `cpTrackMix_` as always, then ALSO asks
    `child.getSObject().resolveEventFeed(0)` — a base-class `SObject` virtual,
    never a fragment-specific check — and, when it answers non-empty, inserts
    the SAME `SLink*` into `eventClips_` too, with `resolveEventFeed` as the
    resolver instead of `resolveEventClip`. `trackChildWasRemoved` /
    `trackChildWasMoved` / `trackChildDurationChanged` therefore never early-
    return after touching ONE of the two sets — both are always attempted, and
    a key absent from either is a harmless no-op (`twTrackMix`/`twEventClipSet`
    match nothing and return an empty range). **A container asset (an
    `STrack`/`SStdMixer` placed elsewhere) exports NOTHING through this path
    because neither overrides `resolveEventFeed()`** — the base default is
    "Event content only", and a container's own `contentKind()` stays Audio —
    so D4's "no double-trigger" rule costs zero special-case code, not a
    predicate that has to be called correctly at every site. The resolver
    closure ALSO applies D6's channel remap (`SLink::getEventChannelOverride()`)
    — on the `SLink`, not the content, because D2 shares one `SCut` across
    every placement of an asset and a remap stored on the content would move
    them all; this closure is the one place that already holds both.


30. **The metric-lab series (`SFeelFlowUiData::metrics`) are DERIVED ONCE per
    UI-cache reload, and the band selection is RUNTIME-ONLY** (proposal 40
    M3b). `feelFlowForUi()`'s reload additionally does one `loadAny()` for
    "groove.ev" and calls the pure `twGrooveDeriveMetrics()` over the SAME
    decoded records everything else on the snapshot comes from — read-side
    constants are the section 2.3 literature defaults (`twGrooveReadParams{}`;
    per-user tuning is M5's Options page), so panel strip, panel describe()
    and lane band all read ONE immutable array set and the paint path stays
    read-only/no-demand. Metric IDS are stable across warm and cold runs: a
    warm-store first bounce leaves `physUnitNames_` empty (inv. 25's
    documented gap), so the per-unit series names fall back to the DEFAULT
    ensemble's own names when the column count matches it, never to a
    run-dependent spelling. `STrack::feelFlowBandMetricId()` — which series
    the arranger band paints, since M3d a comma-separated LIST normalized in
    the ONE setter (split, trimmed, empty -> {"compliance"}), painted as
    stacked band sub-rows in list order with the row count capped so every
    row keeps >= 2 px of the fixed band area — is a plain runtime member,
    default "compliance" (the shipped scalar, one full-height row, so every
    pre-M3b gate is byte-unchanged by construction), NEVER serialized, NEVER
    part of staleness, set only by plain calls (the panel's check-list,
    `set-feel-flow-metric`); the setter
    repaints through `notifyCaptureRevalidated()` and bumps no epoch. A
    value < 0 in any series is the NO-DATA sentinel: the band skips the
    column (neutral, never red — trap 9's fill/break rule) and the strip
    paints it grey. Since M3c the reload ALSO does one `loadAny()` for
    "groove.dyn" and hands the decoded records to the same derivation —
    a miss (a pre-M3c store entry) yields the Tier A series only, and both
    analysis jobs' skip-checks require all THREE aspects so such a store
    re-analyzes once and gains dyn.

## `SPluginSlot::slotDestroying()` fires BEFORE `proc_` dies (fixed 2026-08-23)

`SPluginSlot::~SPluginSlot()` is no longer `= default`: its body's first (and
only) statement is `emit slotDestroying()`, a new signal declared beside
`bypassChanged`/`pluginReloaded`/`paramsChanged`.

**Why this exists, found chasing a SIGSEGV**, not by inspection: both
`SPluginNativeEditor` and `SPluginEffectStrip`'s generic editor used to close
their window by connecting to the QObject BASE CLASS's own `destroyed()`
signal. That signal fires from `~QObject()`, which — being the base class —
runs strictly AFTER `~SPluginSlot()`'s body and every MEMBER destructor,
`proc_` (the `std::shared_ptr<audio::twPluginSlotProcessor>` holding the live
plugin instance) included. So a listener that waited for `destroyed()` to
close a native editor was calling `twPluginEditor::detach()` on an
ALREADY-DESTROYED plugin — reproduced with a three-action script (insert a
plugin, open its native editor, never close it, let the project tear down):
SIGSEGV inside `twClapEditor::detach()`, touching a dangling CLAP GUI
extension pointer.

`slotDestroying()` is emitted from a point where the slot — and the plugin
behind it — are still fully alive, so a `close()` triggered from it can safely
run the plugin's own teardown. `main/pluginui/CONTRACT.md` records both
listeners that switched to it and the SECOND crash (a deferred-delete /
process-exit ordering issue) found chasing the first fix.

**The lesson generalises beyond this one bug**: any future listener that wants
to act "before this slot's plugin is gone" must connect to `slotDestroying()`,
never to `QObject::destroyed()` — the base class fires last, not first, and a
plugin's own resources are members, which are gone well before that.

## Non-parameter state of a live instance (proposal 56 Q0, QBX-250)

A plugin whose state is not a parameter list — NassauDigital's program and
samples, handed over through tw/sampler's `twSamplerHost` — had two ways to be
lost: a push through the bare `getProcessor()->plugin()` pointer races the
render (the processor's mutex is private), and every REBUILD
(`setChannelCount()`, `reloadPlugin()`, a rescan's `setFactory()`)
re-instantiates every instance from the factory and drops what was pushed into
the old ones. Two GENERIC seams close both; neither names the sampler, and
`objects/track` still knows nothing of `tw/sampler` (proposal 56 invariant 12,
enforced by `check_layering.py`: `tw/sampler` is not in this slice's
`APP_ENG`).

1. **THE INSTANCE INITIALIZER: A FRESH INSTANCE IS BORN CURRENT** (proposal 56
   invariant 4). `SPluginSlot::setInstanceInitializer(fn)` stores `fn` in a
   holder SHARED with every factory `makeFactory()` hands out, and the factory
   passes each instance it makes through `fn` BEFORE the processor sees it
   (inside the rebuild, under the processor's mutex). Shared, not copied, so an
   initializer set after the processor exists still reaches its next rebuild.
   It does NOT touch the instances that already exist — that is item 2. An
   empty function clears it. Gated by `sampler_slot_test` (2 -> 1 project
   channels: the render after the rebuild is EXACTLY `0.5f * (L + R)` of the
   render before) and `qxa.sampler_q0_engine_seam` (the same through the whole
   render path, and back to 2 channels byte-identical to the golden).
2. **EVERY MUTATION OF A LIVE INSTANCE IS `applyToInstances`** (proposal 56
   invariant 3). `SPluginSlot::applyToInstances(fn)` is
   `twPluginSlotProcessor::applyToInstances()` (under the processor's mutex,
   with a param-epoch bump; tw/plugins inv. 15a) followed by the half the
   processor cannot do: `invalidateAbove()` and `paramsChanged()`, which is
   `notifyPluginEdited()` minus the second epoch bump. It materializes nothing:
   a slot with no processor has no instances, returns 0, and gets its state
   from the initializer when it is built. Use the two together — initializer
   first, then `applyToInstances` with the same function — or a later rebuild
   forgets what the current instances were given.
3. **NEITHER WRITES THE PROJECT.** What an initializer installs is not
   serialized by the slot; the slot's wire schema is still descriptor + bypass
   + the plugin's own state chunk (inv. 8). For NassauDigital the chunk is an
   8-byte header and the program will live in the model (Q1, an `SObject` child
   of the slot, proposal 56 B4), so a 10 MiB sample adds 0 bytes to the saved
   project (`sampler_slot_test`, Q0.4).
4. **MODEL CHILDREN, AND THE CHILD-ADOPTED HOOK** (proposal 56 B4, Q1,
   QBX-253). A slot may hold `SObject` children through its `SLink` loop:
   `SPluginSlot::adoptChild(obj)` links one at run time, and
   `instantiateFromDomElement` now ATTACHES the `<SLink>` children it used to
   ignore (it had always written them; nothing ever read them back). Every
   child that arrives either way is handed to the static
   `SPluginSlot::setChildAdoptedHook()` hook — installed by the SHELL
   (`ssamplerwiring.cpp`), which binds a NassauDigital program to its slot by
   item 1 and 2. GENERIC: the slot never learns what its child is, and this
   slice still does not depend on `objects/sampler` (Q-6, answered
   2026-10-27; proposal 56 invariant 12). A slot with no children writes
   exactly what it wrote before, so every pre-Q1 file and golden is unchanged.
   **`SPluginSlot` is a CONTAINER element kind** since then: a child the file
   lost, or a child element an older build does not know, costs that child's
   link and never the slot and its state chunk (proposal 37 D8a), gated by
   `qxa.sampler_q1_newer_program`'s lost-program section.
   **`remove-plugin` + undo KEEPS the model children** (QBX-254). The undo
   rebuilds a NEW slot from descriptor and blob, and a model child is in
   neither, so `remove-plugin` hands its inverse the children THEMSELVES:
   `SInsertPluginAction::setModelChildren()` pins each (`addRef`, released in
   the action's destructor), the forward action then deletes the slot's child
   links itself (the slot is only `deleteLater()`'d, and a removed slot still
   holding them would put a child under two slots after an undo), and the
   inverse re-adopts them in order through `adoptChild()` BEFORE its link is
   parented, so the hook binds them before the instances exist. The pin lives
   on the INVERSE because qbx's history keeps one inverse for every undo and
   redoes by re-running the forward action (whose own fresh inverse is
   discarded): the same objects must outlive every redo's removal. Live
   state, not XML: a serialized inverse carries no children (like the slot
   object itself). Generic: nothing here names the child's type. Gated by
   `qxa.sampler_remove_plugin_undo` (`objects/sampler/CONTRACT.md`). NOT
   GATED: the explicit detach of the child links (removing it passes the
   case; it is defensive against the deferred delete).
   **`remove-plugin` + undo KEEPS the slot's automation** (QBX-327). A
   `param:` lane is owner-held on the slot (`model/sobject.h`, design 3.3),
   in neither the descriptor nor the blob, so the undo used to bring the
   slot back unautomated -- and playing at whatever value the last chase had
   left in its state chunk. Unlike the model children the lanes travel as
   VALUES: `SInsertPluginAction::setAutomationLanes()` copies target,
   recovery name, mode and points out of the dying slot, so nothing is
   pinned and nothing points into it; the inverse writes them onto the new
   slot BEFORE its link is parented (the load path's order: the
   `setChannelCount()` from `slotInserted` pushes them to the processor).
   The removal also drops the slot's ARRANGER ROWS
   (`STrack::remapShownLaneSlots_`); `setShownRowsOf()` carries them and the
   inverse re-inserts each at the position it held, under the index the slot
   lands at, AFTER parenting (which renumbers the list). Each redo re-runs the
   forward removal, which captures again from the slot the last undo built.
   Live state, not XML. Gated by `qxa.plugin_remove_undo_keeps_lanes`
   (lanes, points and mode read back, the render byte-identical to before
   the removal, the rows, a redo/undo cycle and `verify-undo`). Sabotaged:
   dropping the lanes, restoring them after the processor push, dropping the
   rows, and holding the lanes by unpinned pointer (fails with and without
   `drain-pending-deletes`: since QBX-306 a removed slot dies in a queued
   functor the runner's per-action `processEvents()` delivers).

## The PUPPET POSE (proposal 40 M3e AC 4)

`app/objects/track/sfeelflowpose.h` — `sFeelFlowPoseAt( const SFeelFlowUiData&,
offset_t ) -> SFeelFlowPose`, plus `sFeelFlowPoseDescribe()`, the ONE spelling
of a pose's describe line (the widget's note, the testkit's assertion and the
PNG grab all read that one function, so a gate and a paint cannot drift apart —
proposal 41 M7's `tagChipRect()` lesson).

31. **THE POSE IS A PURE FUNCTION OF ONE IMMUTABLE SNAPSHOT.** It takes an
    `SFeelFlowUiData` and a frame; it reads no track, no project, no store and
    no clock, and it never demands, freezes or blocks. That is what lets the
    paint path (`main/timeline/CONTRACT.md`) and the gate
    (`main/testkit/CONTRACT.md`) call the SAME function and be guaranteed the
    same answer — and it is why STALENESS is deliberately NOT consulted here:
    this function never sees the track. **Stale is the PAINTER's decision**,
    made identically in `SMainWindow::updateFeelFlowPuppet_` and in
    `assert-feel-flow-pose`, exactly as inv. 25 already documents for
    `feelFlowForUi()`'s own caller.

    Nothing is synthesized. A part's displacement is `sqrt(unitPower) * cosPhi`,
    both read from the decoded aspects at the frame's hop and linearly
    interpolated between adjacent hops; there is no oscillator and no nominal
    frequency anywhere in it. A puppet animated from a tempo would move
    beautifully and mean nothing, which is the failure mode a feature about
    honest physical correlation cannot afford — the level meters', MIDI-out's
    and the metronome's rule, a fourth time.

32. **`cosPhi` IS USED RAW, UN-RENORMALIZED, AND THAT IS THE FEATURE.** The
    aspect's cos/sin channels are BIN-AVERAGED separately, which IS the
    circular mean's numerator, so `hypot(cosPhi,sinPhi) <= 1` and the shortfall
    MEASURES the in-bin phase spread (measured range on `a_offset15.wav`:
    [0.598, 1]). Dividing by that magnitude to recover a "pure" phase would
    invent full-amplitude motion out of a bin whose phase was incoherent. Left
    raw, an incoherent bin damps the excursion by construction: the display
    gets quieter exactly where the physics is less certain, for free.

33. **THE UNIT→PART MAPPING IS BY NAME, AND THE NAME LIST IS ONE LIST.**
    `bounce`→pelvis vertical, `sway`→torso lean, `limbs`→arm swing (drawn in
    antiphase), `reference`→head nod, `twobar`→hip x-shift, resolved out of
    `SFeelFlowUiData::unitNames`. An unknown or absent name leaves that part at
    0 — never a fallback to a neighbouring unit, and never an index-based
    mapping: a trained structure can carry a different unit set in a different
    order, and a puppet silently driven by whatever happened to be at index 2
    is worse than one that stands still.

    **`SFeelFlowUiData::unitNames` therefore carries the M3b default-ensemble
    FALLBACK, resolved once beside `nUnits` in the reload.** That fallback used
    to live in a LOCAL used only for the metric ids, and the pose exposed the
    gap on its second run: `physUnitNames_` is in-memory job state that stays
    empty when the first bounce of a process hits a warm store (inv. 25), so
    every warm run produced a `valid=1` pose with all five components at
    exactly 0 while every metric row read fine. Metric ids and the pose are now
    built from ONE list; a custom ensemble whose size does not match the
    default leaves the list EMPTY, so derive falls to its own `unit<i>` naming
    and the pose leaves every part at 0 rather than guessing which unit is
    somebody's pelvis.

34. **PAST THE MATERIAL IS `valid=true` AND ALL ZEROS.** Three "no motion"
    outcomes, deliberately distinct because a caller has to tell them apart:
    **invalid** (no snapshot at all — `hopFrames == 0`, an empty or mismatched
    `dyn`, a negative frame; the widget draws the neutral figure dimmed with a
    note); **past the material** (`valid = true`, everything 0 — the puppet
    STANDS STILL; it does not freeze on the last pose, which would read as
    "still grooving" over silence, and it does not go invalid, which would read
    as "no analysis"); and a genuinely still moment inside the material, which
    is the same all-zero answer and deliberately indistinguishable — both mean
    "this part is not moving right now".

    `dyn.size() != compliance.size()` is an INVALID, not a clamp: the two
    payloads are then not on one grid, and indexing them with one hop number
    would silently pair a power with somebody else's phase.

Gates: `qxa.feel_flow_puppet`, `action_roundtrip_test`.

**A SYSTEM LANE is an ordinary `STrack`** (proposal 45 D1). `systemRole()`
returns `Master`, `Send` or `Conductor` for a lane the PROJECT owns rather than
the user; `None` for every track a user made. It is IMMUTABLE — set once at
construction by whoever mints the lane, with no verb and no undo entry — and it
is serialized only when it is not `None`, so every project written before
system lanes re-serializes byte-identically.

Being an `STrack` rather than a new type is the whole design, and the reason is
measured: `dynamic_cast<STrack *>` appears 98 times across 40 files in `main/`,
and every one is a site a second lane type would have to be audited at. What it
buys, already gated: the plugin chain and all five plugin verbs, the gain
stage and its automation, level metering, the automation lane UI, the FX strip,
the arranger row, the head, and serialization — all reached through the
ordinary `trackPath`, with no change of their own.

The cost is a POLICY surface. `acceptsClips()` is false for every system lane
(a master must not directly carry sample or event material, though it may carry
child lanes), and it is consulted at ONE narrow seam rather than at each verb.
The surface is a DEFAULT-OPEN BLACKLIST: a track verb written later accepts a
system lane unless someone remembers to refuse it, which is why proposal 45
AC5.6 requires an enumerated accept/refuse row per registered track-addressed
verb rather than trusting the list to stay complete.

An UNKNOWN `systemRole` spelling loads as `None`, deliberately: a file naming a
role this build does not have describes a track the user can still see, move
and delete, rather than an untouchable lane nothing understands.

## The MASTER lane's own `twRewire` is DISCONNECTED (proposal 45 AC2.8, T5)

`STrack::wireAsMasterLane()` puts the lane's `twPluginChain` and `twGainStage`
between the mixer's bus sum and the MIXER's `twRewire`, and then disconnects the
lane's OWN `cpRewire_` input. `getRootComponent()` answers with the mixer's
rewire for the Master role (D12), so the lane's own carries nothing and is read
by nobody.

**It was NOT disconnected for two milestones, and the AC that says it was is how
that got noticed — the wrong way round.** `STrack`'s constructor wires
`cpRewire_.input = cpGainStage_.output`, and `wireAsMasterLane()` originally
only ALSO fed the mixer's rewire from the same gain stage. The lane's rewire
therefore carried the IDENTICAL signal: **redundant, not inert**. Nothing was
audibly wrong, which is exactly why it survived.

**What made it worth fixing is that it left D12's override unprovable.**
Removing `getRootComponent()`'s Master branch used to leave
`master_meter_postfx` fully green — the lane's own rewire answered with the same
audio the mixer's would have — so the override was kept on the argument that it
is the one correct answer (the mixer's rewire is the page cache the invalidation
path actually bumps; the lane's own is a second cache nobody invalidates and
could only go stale), never on evidence. With the disconnect in, the same
sabotage **fails three `assert-meter` assertions**: the probe reads a miss and
DECAYS, which is what proposal 34 says a miss must do.

Two properties a change here must preserve:

1. **`cpRewire_->setInput` has exactly ONE other call site**, inside the
   one-time component-creation block of `setChannels()`. That is what makes the
   disconnect stick — a second wiring site would silently restore it.
2. **The component stays ALIVE.** It goes on taking `setChannels()` and
   `bumpContentEpoch()` from `bumpRenderChainEpoch()`; only its INPUT is
   cleared. `twComponent::setInput( idx, nullptr )` is a real disconnect — it
   deletes the plug from the producing latch, decrements `inputsSet_` and clears
   the parent tracking — not a dangling pointer.

Gate: `master_meter_postfx`, whose D12 sabotage is now load-bearing rather than
decorative.

## The FOUR pieces of per-track VIEW state (proposal 46 M3, 2026-09-06)

`collapsed`, `laneHeightScale`, `takesExpanded` and `shownAutomation` are
ordinary `STrack` attributes, each serialized **only when it is not its
default** — so every project file and every committed golden written before
they existed re-serializes byte-identically.

`fix/track-list-polish (m)` moved the first of them here. M3 moved the other
three, which were still `STrack*`-keyed containers on the view
(`SStdMixerView::trackScale_`, `SStdMixerView::takesExpanded_`,
`SAutomationLaneUi::shown_`), for the reasons `isCollapsed()`'s own comment
already gives:

1. each is a per-TRACK fact, so a second view-owned copy is a copy to keep in
   step with nothing;
2. **living on the object means it dies with the object**, which retired
   `SStdMixerView::pruneUiState()` and `SAutomationLaneUi::pruneTo()` outright
   — and with them the dangling-`STrack*` hazard those walks existed to
   contain. Proposal 45 AC4.6 records what that hazard actually cost: the walk
   did not reach SYSTEM lanes, so the master lane's height scale, take
   expansion and shown automation lanes were being pruned on **every** row
   rebuild, which presented as three unrelated bugs;
3. it survives a save/load for free.

**`shownAutomation` has ONE spelling and it is here.**
`encodeShownAutomation()` / `decodeShownAutomation()` produce and parse a
semicolon-separated list whose entries are `target` or `target@slot`
(`self:Volume;param:12@0`); a target spelling contains neither `;` nor `@`, so
it is unambiguous. `app/timeline` converts to its own `SAutoLaneRef` and never
re-implements the encoding — two spellings of one lane identity is how a lane
comes back from a load under a name nothing recognises. `decode()` **skips** an
entry it cannot parse rather than failing the load: a file naming a lane
spelling this build does not have describes a view preference, and losing one
is not worth losing the project over.

`setLaneHeightScale()` clamps to `[LANE_HEIGHT_SCALE_MIN, MAX]`, and
`SStdMixerView::LANE_SCALE_MIN/MAX` are defined FROM those — so a hand-edited
file and a mouse drag are bounded by one rule rather than by two that can
drift.

**None of the four is undoable and none marks the project dirty**, exactly as
`collapsed` has not since it moved here. A session that only rearranged lanes
and quit still loses them; the state is written on the next save the user makes
for another reason. Whether a view gesture should dirty a project is a policy
question that belongs to all four together, not to three of them.

Gated by `qxa.lane_view_persists` (watched failing under two sabotages: the
serializer not writing the three attributes, and the view ignoring
`takesExpanded()`).

---

## A track as a SEND source, and a send lane's own wiring (proposal 47 M1)

**`wireAsSendLane( sum )` is `wireAsMasterLane` with exactly one difference,
and that difference is the whole of proposal 47 D1: a SEND LANE KEEPS ITS OWN
REWIRE.**

The master lane's real output is the MIXER's rewire, which is why it hands its
gain stage to a rewire the caller owns, disconnects its own, and needs a
master-only `getRootComponent()` override. A send lane is an ORDINARY
contributor to the master sum, so its own `cpRewire_` genuinely is its output
and **no override is wanted**. Getting that backwards points every meter,
preview and live-plan channel map at the wrong component — proposal 45 T5's
failure, which reads as a broken meter rather than as a wiring bug.

Its `twTrackMix` goes inert the same way the master's does: the chain's input
is re-pointed away from it. It is left connected to nothing rather than
deleted, so a send lane that later gains clips is a re-wire and not a rebuild.

**`sendTapComponent( preFader )` is asked OF THE TRACK, never resolved in the
mixer.** `app/objects/mixer` may not name `twPluginChain` at all — the same
division `wireAsMasterLane` already draws, where the mixer passes endpoints and
owns the wiring while the track decides what its own internals are. The first
version resolved the tap point in the mixer and compiled nowhere.

  * PRE  = post-FX, pre-fader — the plugin chain's output.
  * POST = post-fader — the gain stage's output.

A pre-**FX** tap would need a third tap point and no reference DAW defaults to
one. Named so the absence is a decision rather than an oversight.

**`unwireSendLane()` MUST be called while the bus is still alive.** See
`main/objects/mixer/CONTRACT.md` inv. 23: it exists because a component holds
an input plug into its producer's latch, and the alternative is a segfault on
undo.

## A RETURN TRACK (proposal 55 M2)

**A return is an ordinary user track with an AUX SOURCE** `(source track,
slot id, bus)` -- `isReturnTrack()` is "the bus is set" (D1). The track holds
the source by `QPointer` (a deleted track is never inherited by a later object
at the same address, T6) and the slot by `SPluginSlot::slotId()`, a stable
random 63-bit number minted when a return first names the slot and written as
`slotId=` from then on (never 0 on the wire, so a project that never routed
re-serializes byte-identically). The file carries `<auxSource track= slot=
bus=/>` inline, only on a return; the track id resolves by `deferResolve`, the
slot id needs no lookup. A source that did not resolve keeps the bus and a null
track: the return stays a return, silent, and re-saves as `track='0'`.

1. **`acceptsClips()` is false on a return**, so every placement refuses it at
   `splacements::placementLaneAt()`, with its own message (`is a RETURN
   track`, via `SObject::isReturnLane()`).
2. **`wireAsReturnTrack( source, reason )` is the mixer pass's, and only its**:
   `tap -> cpDspChain_ -> cpGainStage_ -> cpRewire_`, the `twTrackMix`
   disconnected (45 T5 / 47 T2), the return's OWN rewire kept as its root
   (47 D1). The tap is ALWAYS the chain's input; `source` null means "do not
   route" and the tap's input is nulled -- silent, never the clip mix. The tap
   is rebuilt when the width, bus or bus width differs (D4 decides once).
   `auxInsert_` keeps the source insert alive while the tap plugs into it, so
   a slot removed between two passes leaves no plug into a dead latch.
3. **The tap is in `bumpRenderChainEpoch[Range]()`**: it has its own page
   cache in front of the chain, stamped against its own epoch.
4. **`setAuxSource()` asks the root to re-run the pass**
   (`SObject::routingInputsChanged()`, skipped while loading), and so do a
   slot insert, remove or reorder on a track some return names
   (`auxReferenced()`), and a width change on a return.
5. **The slot questions are answered here in app types**
   (`auxBusRoutable`, `pluginSlotId`, `pluginSlotIndexOf`,
   `pluginSlotRoutedMask`) because `objects/mixer` may not name a tw/plugins
   type. `auxBusRoutable` reads the bus count and width from the LIVE plugin
   (`SPluginSlot::auxOutBusCount/Channels`): an in-repo fixture inserted by
   path was never scanned, so its descriptor knows no buses.

## A KEYED SLOT (proposal 55 M4)

**A slot may carry a SIDECHAIN**: a key lane (held by `QPointer`, T6) and a tap
point (`pre` = the lane's chain output, the default; `post` = its fader
output). The file carries `<sidechain source='<objectId>' tap='pre'/>` inside
the `<SPluginSlot>` element, ONLY WHEN SET (T8); the source resolves by
`deferResolve`, and one that does not keeps the sidechain set with a null
source -- the key fails closed and re-saves as `source='0'`.

1. **The model half only.** `STrack::setPluginSlotSidechain()` edits it and
   asks the root for its routing pass; `wireSlotKey()` is the pass's, and only
   its (mixer inv. 37). No refusal lives here -- the verbs refuse.
2. **`SPluginSlot::applyKey()` is idempotent** and holds the key producer
   (`keyHold_`) while port 1 reads it, so a key lane deleted off the undo
   stack cannot leave a plug into a dead latch (47's unwireSendLane lesson).
3. **`remove-plugin`'s inverse carries the sidechain** (T5):
   `SInsertPluginAction::setSidechain()` puts it on the NEW slot before the
   link is parented, so `onPluginSlotInserted` asks for the pass that wires it.
   Live state, not serialized.
4. **`sidechainRoutable()` answers D9 in app types**: no slot, a DualMono slot,
   a plugin that is not loaded, a plugin with no sidechain input bus
   (`SPluginSlot::sidechainBusChannels()`, from the LIVE plugin as
   `auxOutBusCount` is).

## A FIFTH piece of per-track view state (proposal 48 M2)

`mixerStripNarrow` joins `collapsed`, `laneHeightScale`, `takesExpanded` and
`shownAutomation` on exactly their terms: serialized only when it is not the
default, not undoable, and it does not dirty the project.

**It is here although proposal 48 D9 says it cannot be**, and the deviation is
recorded rather than quiet. D9 excludes it because "narrow is a per-USER view
preference and `STrack` attributes are serialized with the arrangement", and
prescribes a pane-owned `STrack*`-keyed set joined to
`SStdMixerView::pruneUiState`. Both halves are stale: that walk was RETIRED by
proposal 46 M3, and the three sets D9 names as still being in it moved onto
this class in the same milestone — every one of them a per-user view
preference serialized with the arrangement, so the reason excludes the four
equally. D9's own next sentence is the one that holds: *"if the narrow flag can
live on the track, it needs no pruning at all."*

## Track pan (proposal 49 M2)

`SObject::pan_` on an `STrack` is its TRACK pan. `panChanged` is self-connected
to `onTrackPanChanged`, which pushes the value into `twGainStage::setPan` and
walks `invalidateRenderPath()` — never an epoch bump alone (proposal 45
measured a muted master render coming back byte-identical with only the bump).
The value is also pushed when the gain stage is (re)built in `setChannels`, so
a lane created after its pan was loaded does not silently start centred. The
verb is `set-track-pan`; the conductor lane refuses it. Every system lane with
a gain stage (master, sends) is panned by it and heard.

### The `self:Pan` lane (proposal 49 M3)

`pushTrackAutomation()` pushes a `self:Pan` lane's snapshot into
`twGainStage::setPanCurve( curve, absolute )` beside the `self:Volume` one, with
`absolute = pan && pan->mode() != SAutomationMode::Trim` — the SAME spelling the
fader uses, so the two targets cannot drift into two readings of what Trim
means. A track with no pan lane pushes a NULL curve, which is the scalar path,
which at pan 0 is no arithmetic at all (D5): that is why no golden moved.

**`set-track-pan` on a Read-family lane writes a POINT at the locator and does
NOT touch `pan_`**, exactly as `set-track-volume` and `set-track-mute` do, and
through the same two helpers (`sautomation::readLaneFor`,
`sautomation::pointAtLocatorAction`). Trim and Off are deliberately not
redirected — there the stored pan is still the thing being edited. Without the
redirect the knob moves, the render does not, and undo carries a step nobody can
hear. Only a check on the STORED value can see the difference, which is what
`assert-track-pan` exists for: `qxa.automation_pan_trim_read` asserts the point was
written AND that `getPan()` still reads what it read before.

### `refreshClipGainCurves` DECIDES NOTHING ABOUT THE AUTO-FADE (plan 53 §8 P5, QBX-183)

The playback auto-fade is applied at clip edges here, and none of it is
*decided* here. The policy, the ms-to-frames conversion, the seamless test and
the per-lane walk that answers which joins are seamless are all in
`sautofade` (`app/model/sautofade.h`); this function reads two of its answers
and hands the result to `twTrackMix::setClipFade` as part of the same value a
hand-drawn fade travels in.

The reason is that the SAME FEATURE is applied at comp boundaries in
`objects/cut` (`STakeStack::publishCompColumn`), and this slice may not see that
one — the rule that put `clipFade()` and `contentKind()` on `SObject` as
base-class seams. The Clip Properties panel is a third reader, of `laneSeams`,
for the exempt-edge status line it shows the user.

**THE MIX LEARNS NOTHING ABOUT WHERE A LENGTH CAME FROM**, deliberately:
`twTrackMix` stays a function of the fade it is handed, so there is exactly one
place that can be asked why an edge does or does not fade.

**AND THE CLIPS ARE SORTED BY START TIME.** `childLinks()` is the container's
own order and is NOT sorted by time — `SObject::windowStep`'s contract says so
in as many words ("the caller then walks childLinks() by start time"). Plan 53
§P5's claim that this function "already walks the lane's links in order" is
wrong; `sautofade::laneSeams` does the sort, and without it the seamless
exemption would depend on the order the clips happened to be added in, which
would reproduce on a reload and not on the edit.

**AND THE DURATIONS ARE READ WITH THE BLOCKING FORM** -- here and inside
`laneSeams`. This is an edit path, and `getDuration()`'s try-lock fallback can
answer with a pre-edit length under worker contention; see
main/model/CONTRACT.md's section on `sautofade` for why that is the
`takes_group_broadcast` flake in the audio, and why blocking is safe on this
thread.

## An insert that MOVES between chains (QBX-225)

1. **A chain knows its track, and a slot its chain.** `STrack::connectPluginChain`
   sets `SPluginChain::setOwnerTrack(this)` (constructor and adoption alike);
   `SPluginChain::childEvent` sets `SPluginSlot::setOwnerChain()` on link and
   clears it on unlink. `SPluginSlot::ownerTrack()`/`indexInChain()` are what an
   editor window asks at each commit, because `move-plugin` takes a slot to
   another track with its window open.
2. **`SPluginChain::moveSlotBetween()` relinks the SAME slot object**: pinned,
   unlinked from one chain (slotRemoved: the old track drops its insert by
   identity and DISCONNECTS the slot's invalidation signals from itself), linked
   under the other (slotInserted: width, insert, routing pass), then moved to its
   index through `reorderSlot()`. Nothing the slot owns is rebuilt.
3. **The shown-lane list follows its slots.** `shownAutomation_` names a `param:`
   lane by slot INDEX; `remapShownLaneSlots_` renumbers it on every insert,
   removal and reorder of the chain (a removed slot's entries are dropped), so the
   arranger never shows a lane row for whatever plugin moved into an index.
   `move-plugin` carries the moved slot's entries to the destination itself.

## The DEFAULT monitor mode (QBX-141)

50. **A track's monitor mode has a fourth state, DEFAULT, which FOLLOWS the
    user's default monitoring option; the file spells it by leaving the
    attribute out.** The author's decisions (2026-12-12, thinktank convention
    `monitor-mode-default-follows-option`):
    - **What it is.** `STrack::MonitorMode::Default` is every track's mode
      until the user sets one by hand (the member's initial value), the
      master's and the other system lanes' included. It means "whatever the
      per-user `recording/defaultMonitorMode` says" (Auto by default, so
      nothing audible changed). A mode set by hand -- Auto included -- is
      explicit and ignores the option.
    - **Two accessors, never one.** `getMonitorMode()` is the mode AS SET
      (Default is a value of it); `resolvedMonitorMode( userDefault )` is the
      mode IN FORCE and is never Default. This module may not read settings,
      so the option arrives as a parameter, and `monitorEffective()` TAKES it
      (no default argument: a caller cannot forget the option). The shell
      holds the one reader, `SLiveMonitor::defaultMonitorMode()`; the live
      closure, the track head and the testkit all ask it (shell inv. 99).
    - **The file spelling** (`monitorModeFromFile` / `monitorModeFileToken`,
      apart from the verb spelling on purpose):

      | mode | written | read back from |
      |---|---|---|
      | Default | nothing (attribute absent) | absent, or a literal `auto` |
      | Auto set by hand | `monitorMode='auto-explicit'` | `auto-explicit` |
      | On / Off | `on` / `off` | `on` / `off` |
      | -- | -- | any other token: Auto, as it always read |

      A project that never set a mode therefore re-saves byte for byte, and
      no golden file moved. No build before QBX-141 ever WROTE `auto` (Auto
      was the unwritten default), so a literal `auto` is hand-written XML,
      which the author's rule reads as Default. An OLDER build reads
      `auto-explicit` as Auto through `monitorModeFromString`'s fallback --
      the mode the track has here (measured with main at bf84f043 on
      `monitor_mode_files.qxp`; not a CI gate, which has no older binary).
    - **The verb spelling** is `default | auto | on | off`
      (`monitorModeFromString` / `monitorModeToString`): `set-monitor-mode
      mode="auto"` is a hand-set Auto, `mode="default"` hands the lane back to
      the option. Undoable both ways like any mode.

    Gates: `monitor_default_load` (every spelling read, the save writing
    exactly the explicit modes, the round trip, hand edits both ways),
    `monitor_default_option` (the resolved mode following the option for
    Default lanes and not for explicit ones; the verb to and from Default,
    undo and redo), `master_refuses_arm_and_structure` (a system lane is
    Default and `set-monitor-mode` refuses `default` there too).
