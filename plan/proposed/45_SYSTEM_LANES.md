# Proposal 45 — System lanes: the master track, its inserts, and the shape send tracks will take

> **STATUS: EXECUTED, M0-M8, 2026-09-06.** Each milestone below carries an
> "as executed" section with what was measured and what the design did not
> anticipate. Read those before the design text they follow — several of them
> record that the design's own reading was wrong.
>
> **What was deliberately NOT built: the send TAP and everything routing.**
> A send lane exists, is named, carries a chain and a fader, sums into the
> master and round-trips — and nothing can feed it. D10 sizes the tap, feedback
> prevention for A -> B -> A, and PDC across a send at "at least the size of
> this proposal". M7 asserts the ABSENCE of routing rather than implying its
> presence.
>
> *(Correction, QBX-369, 2026-12-09: PDC is in scope now, as proposal 60 (`60_PLUGIN_DELAY_COMPENSATION.md`).
> Its D5 compensates sends, aux/returns and sidechain keys, which reverses
> this proposal's exclusion of PDC across a send (here, D10, the non-goals and
> the master note below). A latency-reporting MASTER insert is compensated too:
> it is one more node on the graph's path (60 D1).)*
>
> *(Correction, QBX-410, 2026-12-11: PDC across a send is BUILT, by 60 M5: a
> latent send lane, the send bus as a sum, and the send lane's fader lanes,
> gated by `latency_send_lane`. Playback hears it from 60 M6.)*

> **Status: M0 and M1 EXECUTED (2026-09-01); M2 onward proposed.** The milestones below are
> ordered so that the two genuinely dangerous changes (M2's shape check and M3's
> Closure wiring) land before any UI can reach the situation they cover.
>
> **Revision 2** after an adversarial review against the tree. Three claims in
> revision 1 were WRONG and are corrected in place rather than quietly dropped,
> because each of them was the reason for a design decision:
>
> - **D4/T1 said the first master insert would silently turn monitoring OFF.**
>   It would not. `twlive::checkMasterShape` inspects only the `twMixer`'s input
>   levels and the `twRewire`'s channel map, so a plugin chain interposed
>   *between* them is **invisible to it** — monitoring stays on in LinearSplit,
>   the live rung bypasses the master chain, and the user hears a wet/dry
>   mismatch with no log line. Silently wrong is worse than off, and the fix
>   moves into **M2** (D4a).
> - **D6 said the clip policy could be enforced at one existing seam,
>   `splacements::laneAt()`.** It cannot: `laneAt(` has **71 call sites across
>   45 files** and is the general lane resolver for `set-track-volume`,
>   `arm-track`, the automation verbs and the meter test verbs — a refusal
>   inside it would break the master fader this proposal exists to ship. A
>   distinct placement seam is needed (D6).
> - **D9 said "the parse gains one branch".** Paths are `QList<int>` end to end
>   (`sobjectpath.h:45-51`), `"$master".toInt()` is **0** — it silently resolves
>   to the first user track — and `pathOf()` walks `childLinks()`, so it returns
>   `{}` for the master lane, which is the address of **the root mixer**. Every
>   head control derives its commit address that way. D9 is redesigned and
>   promoted into M1.

Prerequisite reading, in this order — the first two are not optional, because
each contains a sentence that invalidates the obvious design:

1. `smaragd/main/shell/CONTRACT.md` **inv. 18a** — "The `Closure` master mode is
   REFUSED, not approximated … whoever adds a master insert chain lands here
   first." That is this proposal.
2. `smaragd/tw303a/playback/include/tw/playback/twliveplan.h:180-209` and
   `smaragd/tw303a/playback/src/twliveplan.cc:76-124` — the algebra the live
   lane rests on, **and the exact two components the check looks at**.
3. `smaragd/main/objects/mixer/CONTRACT.md` (inv. 1, 5, 6),
   `smaragd/main/objects/track/CONTRACT.md`,
   `smaragd/main/timeline/CONTRACT.md` (inv. 1, 10, 28),
   `plan/proposed/41_LANE_FRAGMENTS.md` §D3 (why `isPathContainer()` and
   `isLane()` are two questions),
   `plan/proposed/21_REALTIME_DATAFLOW_INTEGRATION.md` D2/D3.

---

## Why

**1. There is no master track, and the object standing in for it cannot grow
one.** The root of an arrangement is an `SStdMixer`: one `twMixer` summing every
top-level track, feeding one `twRewire`
(`main/objects/mixer/src/sstdmixer.cpp:489-520`, and `setNBusses` wiring
`cpRewire_->setInput( i, mix->linkOutput( 0 ) )`). That chain has **no plugin
chain and no gain stage**. There is nowhere to put a master limiter, a master EQ
or a master fader, and no amount of UI work creates one — the components are not
there.

**2. The master already has a fader field, and it is dead.** `SStdMixer`
inherits `SObject::volume_` and answers `isLane()` true (proposal 41 D3: "the
root mixer is itself a lane"). Nothing applies it — `set-track-volume`'s own
source says so in a comment: *"Volume is an STrack property (the root mixer is a
lane but has no fader)"* (`ssettrackvolumeaction.cpp:48-49`). **Dragging a master
fader today would move a number nobody reads.** Any design that leaves the field
in place ships two master faders.

**3. There are no send tracks, and no shape for one.** `grep -rni
"sendtrack\|auxsend\|send bus"` over `main/` returns nothing. A send lane needs
exactly what the master needs — a lane with inserts and a fader that is *not* a
place clips go — so building the master's answer twice is the failure mode to
avoid.

**4. Nothing that is not a top-level `STrack` can be a row in the arranger.**
`SStdMixerView::appendRowsFor` (`sstdmixerview.cpp:4358-4381`) iterates
`childLinks()` and `continue`s on anything that is not an `STrack`;
`STrackRow::track` is typed `STrack *` (`sstdmixerview.h:66`); the head widget is
`SSMVMixerControl( …, STrack & )`. So "represent the master in the arrangement"
is, concretely, "make the master something those three already accept".

---

## The rule this proposal adopts

> **A system lane is an ordinary `STrack` that answers a `systemRole()` other
> than `None`. It is not a new kind of object; it is a track the project owns
> rather than the user, with a policy attached.**

The reason is measured rather than aesthetic: **`dynamic_cast<STrack *>` appears
98 times across exactly 40 files** in `main/`. Every one is a site a new lane
*type* would have to be audited at, and this repo's record says what happens
when parallel implementations are introduced and only one half is later changed
(proposal 41 M7: paint and hit-test disagreed on z-order, green for two
milestones; proposal 39 M2: the fader multiply; proposal 37 P6: the `slots:`
access specifier). A system lane that IS an `STrack` inherits, already gated:
the plugin chain and all five plugin verbs, the gain stage and its automation,
level metering, the automation lane UI, the FX strip, the Track Detail dock, the
arranger row, the head, and serialization.

The rule has **two** costs, and the proposal is honest that the second one is
structural:

- a **policy** surface — a track that must refuse things ordinary tracks accept
  (D6);
- a **default-open blacklist**. Every track-addressed verb written after this
  proposal ships *accepting* system lanes unless someone remembers to refuse
  them. `fix/take-lane-click-and-slip` found ~10 verbs that had silently missed
  an analogous case for years. AC5.6 is the mitigation: an enumerated
  accept/refuse row for *every* registered track-addressed verb, checked by
  `action_roundtrip_test`, so a new verb with no row is a failing test rather
  than a latent hole.

---

## Part A — the model

### D1. `SObject::systemRole()`, on the base class, never a `dynamic_cast`

```c++
enum class SSystemRole { None = 0, Master, Send, Conductor };
virtual SSystemRole systemRole() const;   // default None
```

On `SObject` for the reason `contentKind()`, `resolveEventClip()`, `isMissing()`
and `isLaneFragment()` are: **`app/model` must ask it** — the placement service
(`splacements`) and the path resolver (`sobjectpath.h`) both sit below
`objects/track` and cannot see an `STrack` policy header.

(Revision 1 also justified this by claiming `app/timeline` cannot include
`objects/track`. That is false — the edge is declared in
`tools/check_layering.py:194-197` and `sstdmixerview.h:14` includes `strack.h`
today. The `app/model` leg is the real one and is sufficient.)

Stored as a field on `STrack`, set once at construction and **immutable** — a
lane does not become the master. Serialized as `systemRole='master'` only when
it is not `None`, the same non-default-only discipline `editGroup`,
`midiRouting`, `collapsed` and `colorIndex` follow, and what keeps every
existing project file and both goldens byte-unchanged.

It must NOT be spelled as a conjunction of existing predicates. "A lane that is
not in `childLinks()`" happens to describe the master today and nothing else —
an accidental agreement, which is exactly what proposal 41 M0 exists to stop
relying on.

### D2. The master lane is NOT a `childLinks()` member

The load-bearing structural decision, and it is forced rather than chosen.

Tracks are addressed by an **index path from the arrangement root**
(`main/model/include/app/model/sobjectpath.h`; "`[]` is the root, `{2}` its 3rd
child"). Every `.qxa` case, every `trackPath=` in `docs/ACTIONS.md`, every
committed `.qxp` fixture and both goldens are written against the current
indices. A master lane inserted as a child of `SStdMixer` shifts all of them, and
`main/objects/mixer/CONTRACT.md` **inv. 1** ("`getNTracks()` counts TOP-LEVEL
children only — assertions in tests rely on this") becomes false in the same
edit.

It also breaks the audio twice: `reconnectTracksToMixer()` wires **every** child
into the sum (`sstdmixer.cpp:192-238`), so a master lane there would be summed
alongside the tracks it is meant to process; and `ssolo::anySoloInTree` walks the
root's `childLinks()` for lanes, so the master would join the solo set.

So the master lane is an **owned reference link**, the shape `STrack` already
uses for its plugin chain:

- `SStdMixer` holds `SLink *masterLaneRef_`, published through `ownedRefLinks()`
  and **not** through `childLinks()` (`strack.cpp:1297`; the header comment at
  `strack.h:73-80` explains why publishing matters for `~SProject`'s survivor
  ordering — a trap that already killed a build once).
- The lane object is a QObject child of `SProject`, so `SProject::serialize()`'s
  child loop writes it as a top-level element (`sproject.cpp:59-65`) — the
  mechanism `SPluginChain` already uses.
- `<SStdMixer masterLaneId='…'>` references it, resolved in
  `SProjectLoader::deferResolve`, because a plain attribute is invisible to the
  loader's `<SLink>`-based dependency ordering (`strack.cpp:1492-1503` says this
  about `pluginChainId`).

**Consequence, and it is not small: index paths cannot reach the master.** D9 is
what answers that, and it is a prerequisite of M1 rather than a footnote.

### D3. The audio topology, and why the goldens do not move

Today:

```
tracks → twMixer (sum) → twRewire → [project root component]
```

After M2:

```
tracks → twMixer (sum) → twPluginChain → twGainStage → twRewire → [root]
                          \____________________________/
                            owned by the master lane
```

- **The root component is still the `twRewire`.** The master meter
  (`sapplication.cpp:492-506`, `masterLevel` tapping `rootComponent()`),
  `RenderSession`, `AudioEngine` and `twSpeaker` all reach the graph through
  `SProject::getRootComponent()->getRootComponent()`. None changes, and the
  master meter becomes post-master-FX by construction rather than by a second
  tap.
- **An empty chain and 0 dB are arithmetically identical to today.**
  `twPluginChain::freezePage` forwards to its last insert and, with no inserts,
  forwards its input page verbatim; `twGainStage` at 0 dB unmuted does no
  arithmetic (proposal 37 P5). That is the same argument P5 used to keep every
  golden byte-unchanged. Note `twGainStage::renderPageWide` does render its
  **own** page rather than forwarding one (`twgainstage.cc:317-355`), so
  **AC2.1's `cmp` is a real measurement, not a formality** — keep it.
- **The master lane's own `twTrackMix` and `twRewire` are inert.** An `STrack`
  builds `twTrackMix → twPluginChain → twGainStage → twRewire`
  (`strack.cpp:1076-1097`). The master lane's `twTrackMix` has no clips (D6) and
  its `twRewire` is redundant with the mixer's. M2 wires the *mixer's* sum into
  the *lane's* chain and takes the lane's gain-stage output back into the
  *mixer's* rewire. Making the master lane's rewire the project root is rejected:
  it moves what every tap above resolves to, for nothing.

### D3a. Invalidation must travel THROUGH the master chain, and today it cannot

`SStdMixer::bumpRenderChainEpoch()` bumps `cpMixers_` and `cpRewire_` and
nothing else (`sstdmixer.cpp:156-177`); `bumpRenderChainEpochRange` likewise.
After D3 the master lane's `twPluginChain` and `twGainStage` sit **between**
them, each with its own page cache, and each bumped by **nobody** on an ordinary
clip or track edit. The rewire re-freezes, `fetchInputPage` serves the gain
stage's still-valid stale page, and **the edit is inaudible**.

This is the commonest path in the app — every user has an empty master chain and
edits clips — and it is silent. `SStdMixer::bumpRenderChainEpoch[Range]` must
extend to the master lane's components, and the gate for it is an *ordinary*
edit with the master wired and its chain **empty** (AC2.5). It is a different
edge from D11's "invalidation *from* the master" and neither subsumes the other.

### D4. Live monitoring: the algebra, and what actually breaks

Live monitoring rests on one identity:

```
master(unarmed ∪ live) == master(unarmed) + master(live)
```

true sample-for-sample **iff the master is a unity sum followed by an identity
map**. `twlive::checkMasterShape` is asked on every plan build, and today a
non-linear answer turns monitoring **off** with one log line, because the
`Closure` alternative is half-built: the plan builder can express it
(`sliveplanbuilder.cpp:329-349` assembles the master node with the unarmed
tracks as `frozenInputs`), but **nothing outside those two files reads
`twLivePlan::masterLinear`** — `twSpeaker` adds the frozen root page whenever the
frozen lane is playing, so a Closure plan would be summed on top of a root page
that already contains those tracks and the arrangement would be heard
**doubled**.

### D4a. **The shape check is BLIND to a master chain, and that is the real bug**

`checkMasterShape( const twMixer *, const twRewire *, idx_t width )` reads
exactly three things (`twliveplan.cc:76-124`): the two components' widths, every
`twMixer` input level, and the `twRewire` channel map. **A plugin chain and a
gain stage interposed between them are not arguments and are not inspected.**

So after D3's re-wiring, a user who drops a limiter on the master gets
`LinearSplit` — monitoring stays **on**, the RT adds the frozen root page (now
processed by the limiter) to a live ring that **bypassed the master chain
entirely**, and the two halves no longer belong to the same signal. A master
fader at −6 dB does the same thing to the split. There is no log line, because
nothing detected anything.

Revision 1 got this backwards and it changes the milestone plan:

- **M2 must extend the check** so that a non-empty master chain, a non-unity
  master gain, or a master mute reports `Closure`. That restores today's honest
  refusal (inv. 18a) for the whole window between M2 and M3, and it is a gate
  in M2 rather than a note in M3.
- **M3 then wires Closure**, at which point the refusal becomes audible
  monitoring.

### D4b. **Closure's hard part is not the summing — it is who owns the
processors**

"`twSpeaker` stops adding the frozen root page" is necessary and **not
sufficient**. The AudioEngine readahead demands **root** pages
(`audio_engine.cc:861,971`; `synthOutput_` is the mixer's rewire), and so does
`twSpeaker::warmFrozenLane` (`twspeaker.cc:353`, the count-in priming). Under
D3, freezing a root page runs the master lane's `twPluginSlotProcessor`s — and
under Closure the *pump* must render those same instances, on its own thread, to
produce the master's audio at all. Two threads, one plugin instance: exactly
what proposal 21's ownership protocol exists to prevent, and the master has **no
null-able input plug** for the closure exclusion to work through.

A related gap: the plan builder's master node today carries **no processors** —
`sliveplanbuilder.cpp:334-349` sets only `liveChildren`, `frozenInputs` and
`channelMap`. Attaching the master lane's inserts, gain envelope and mute to it
is unwritten work that M3 owns.

Three options, and M3 must **pick one in the design**, not discover one:

1. **Re-root the frozen demand below the master chain.** While a Closure plan is
   live, the readahead and `warmFrozenLane` demand the `twMixer`'s pages rather
   than the rewire's; the pump reads those as `frozenInputs` and runs the master
   processors itself. One owner at a time, which is the protocol's own rule.
   Cost: `AudioEngine`'s buffering-ready check and `startPlayback`'s frontier
   wait are expressed against `synthOutput_` and must follow the re-rooting —
   the same class of change `fix/loop-behaviour` (h) had to make when the
   frontier stopped being linear.
2. **Live-own the master's processors** the way an armed track's are owned. This
   contradicts AC3.3 as revision 1 wrote it (`liveOwnedRefusals == 0`), because
   root freezes would then legitimately refuse.
3. **Give the pump second instances.** Rejected: two DSP streams over one patch
   diverge in state, and D2's own measured hand-back cost (one phase step) is
   the evidence.

**Recommendation: option 1**, with option 2's refusal counter kept as the
diagnostic. AC3.3 is rewritten accordingly.

### D5. The master fader is the gain stage, and `SStdMixer::volume_` is retired

`twGainStage` is already the fader for every track, already post-FX, already
automatable via `self:Volume`, already ramped, and already the one thing
`set-track-volume` writes. The master lane owning one means there is exactly one
master fader and it is the same object as every other fader.

**"Retired" must be behavioural, not a grep.** `getVolume()` is inherited, not
overridden — there is no `SStdMixer::getVolume` text to find, and
`SObject::serializeSelfAttributes` reads `getVolume()` on every object including
the mixer (`sobject.cpp:157`). So the retirement is defined as:

- `set-track-volume` with an **empty** path (which today resolves the root mixer
  — `laneAt(root,{})` returns the root, whose `isLane()` is true) is
  **redirected to the master lane**, and a case proves the redirect is *heard*;
- the mixer's `volume_` keeps serializing as it does today (changing that moves
  existing files), and a CONTRACT line records that it is inert.

### D6. Policy: a system lane refuses clips — at a NEW seam, not an existing one

The requester's rule — *a master track must not directly contain sample or MIDI
cuts, but may have child tracks* — becomes:

```c++
virtual bool acceptsClips() const;      // SObject, default true
```

false for every `systemRole() != None` lane.

Revision 1 placed the check inside `splacements::laneAt()` on the grounds that it
is "the placement destination resolver". **It is not only that.** `laneAt(` has
**71 call sites across 45 files**, and they include `set-track-volume`
(`ssettrackvolumeaction.cpp:43`), `set-track-mute`, `set-track-name`,
`arm-track` (`sliveinputactions.cpp:22`), the automation verbs, the MIDI record
verbs and the meter test verbs. A refusal there would break the master fader
this proposal exists to ship.

So the seam is **new and narrow**: `splacements::placementLaneAt()` — `laneAt()`
plus the `acceptsClips()` test — and M5's first job is to **enumerate the
placement callers** (`place-clip`, `move-clip`, `place-recording`,
`place-midi-recording`, `add-sample`, `place-asset`, `pack-clips`' lane check,
and the arranger's `dropEvent`) and convert exactly those. That enumeration is
an audit, and AC5.1 says so instead of claiming the callers are untouched.

Three more refusals, same milestone:

- **No arm, and no monitor.** `arm-track` **and `set-monitor-mode on`** are
  refused: the live set is `{armed && monitorEffective} ∪ {monitor == on}`, so
  refusing only the first leaves a second door to the same contradiction with
  D4. `set-track-input` likewise. **Correction, 2026-11-01 (QBX-260):** the
  second term now needs `mixer/monitorArming=any`, so on the default that door
  is shut for a master nobody armed. BOTH refusals stay, and this is why they
  do: a refusal that holds only on the default setting is not a refusal.
- **No instrument.** Slot 0 of a system lane's chain may not be an instrument.
- **No structural edit.** `remove-track`, `reparent-track`, `move-track` refuse.
  It is not the user's object.

Every refusal is **announced** — a message naming the lane and the reason,
reaching the status line and `TW_LOG` — never a silent no-op ("A bound is
ANNOUNCED, never silent", proposal 38).

Mute and solo differ:

- **Mute on the master is legitimate** and is what `twGainStage`'s audio mute
  already does; a `self:Muted` lane on the master is a usable feature.
- **Solo on the master is meaningless and must be refused** — not merely
  useless: the master is not in `childLinks()`, so `anySoloInTree` cannot see
  it, and a solo flag there would be state nothing reads. That is the
  `SStdMixer::volume_` defect again, in a new field.

### D7. Conductor lanes are the *framework* here, not the content

"Child tracks like time or time signature" become **conductor lanes**:
`systemRole() == Conductor`, children of the master lane, `acceptsClips()` false,
hidden by default.

This proposal builds their ability to *exist, nest, hide, show, be addressed and
round-trip*. It deliberately does **not** build their content:

> `twTempoMap` is THE tempo authority and `SProject::getBPMTempo()` a derived
> view — "tempo is stored as SMF's own unit, µs per quarter (an integer), so BPM
> and the map cannot disagree" (proposal 37 P1). `set-tempo` is the ONLY tempo
> write, and it is an action.

A tempo lane must be a **VIEW of `twTempoMap`**, never a second store, and its
edits must funnel into `set-tempo`. Doing that properly needs a curve model for
ramps and is a proposal of its own. M6 gates the container.

### D8. Hiding is ONE mechanism: `isHidden()`, serialized when true, undoable

```c++
bool isHidden() const;                  // SObject; false by default
```

Serialized `hidden='true'` only when true — the `collapsed` precedent
(`strack.cpp:125`, `1449`). A system lane is *constructed* hidden, so the
attribute is present for it and absent everywhere else.

**One departure from that precedent, stated rather than smuggled:** `collapsed`
is serialized but its toggle is *not* undoable (`collapse-track` drives
`toggleTrackCollapsed()` directly). Hiding **is** undoable here, because hiding a
lane that carries inserts and automation is closer to an arrangement edit than to
a fold. The menu item **Show system lanes** is one `SCompositeAction` over the
per-lane verb — the `pack-selection` shape (`objects/mixer` inv. 7).

Rejected alternative: a per-user `SSettings` toggle *alongside* the serialized
flag. Two authorities for one question; and proposal 33 D2's split does not apply
— whether the master lane is on screen belongs to the arrangement, not to the
monitor.

**Hidden is a VIEW property and never an audio one.** A hidden master lane is
fully in the signal path. That needs saying: `isLiveOwnedLane()`,
`ssolo::isLaneAudible` and `isCollapsed()` are three existing flags that look
like they might mean "not heard" and do not.

### D9. Addressing — redesigned, and it is a milestone, not a footnote

D2 puts the master outside `childLinks()`, so it is unaddressable. Revision 1
proposed a `"$master"` string token and claimed "the parse gains one branch".
Three measured facts kill that as written:

- **Paths are `QList<int>` end to end.** `stringToPath` does `p.toInt()`
  (`sobjectpath.h:45-51`), `resolveByPath` takes `const QList<int> &`, and many
  action classes store a `QList<int>` member. A string token has no
  representation in the type.
- **`"$master"` today resolves to track 0.** `toInt()` on a non-numeric string
  is 0 — the "resolved against the wrong root SUCCEEDS" silent-corruption class
  `sobjectpath.h`'s own comment warns about.
- **The WRITE side aliases the master to the root mixer.** `pathOf()` walks
  `childLinks()` and returns `{}` — which is *also* "the root itself"
  (`sobjectpath.h:128-135`). `SSMVMixerControl` derives every commit address that
  way (volume, mute, solo, edit-group, the automation recorder's `ownerPath`)
  and already carries a guard for that exact ambiguity. So D11's "the head works
  unchanged because a system lane IS an `STrack`" was **false**: the master
  head's fader would move and commit nothing, or commit to the mixer.

**The recommended mechanism keeps the type.** A **negative index sentinel** in
the existing `QList<int>`:

```
{-1}          the arrangement's master lane
{-1, 0}       its first conductor child   (ordinary indices below the master)
{-2 - k}      the k-th send lane
"$master", "$master,0", "$send:Reverb"     surface spellings only
```

- `resolveByPath` gains one branch **before** `childAt()`: a negative step at an
  `SStdMixer` resolves a system lane.
- `pathOf` gains the matching branch, so the master lane has a representable,
  non-aliasing address.
- `stringToPath`/`pathToString` map the surface spelling to and from the
  sentinel, and `stringToPath` **rejects** an unrecognised `$`-token rather than
  `toInt()`-ing it to 0.
- **Every stored `QList<int>` action member is unchanged**, which is the whole
  return.

The cost is an audit: every consumer that indexes with a path step must reject
negatives rather than passing them to `childAt()`. That audit is **AC1.7**, and
it is the reason D9 belongs to M1 — M1's own AC ("round-trips with its inserts")
cannot be written without it.

The alternative — carrying the system role as a separate field on
`strackpath::QualifiedPath` — is viable and is *cleaner in the abstract*, but
every action that stores a bare `QList<int>` would have to grow a second member.
Recorded here so the decision is not re-litigated silently.

**EXECUTED (M1), and two things came out of it that the design did not
anticipate:**

- **A send name may not contain a colon.** `parseQualified` splits the root
  qualifier on the first ':' (`"Drums:0"`), so `$send:Reverb` parses as root
  `$send`. The reserved spelling is index-based (`$send0`) until M7 picks the
  name form; `$master` is unaffected.
- **Failing closed immediately found three fossils.**
  `plugin_order_divergence`, `plugin_remove_and_undo` and
  `plugin_stereo_chain` addressed `trackPath="/mixer/0"` — a spelling that
  exists nowhere in the code and worked only because `toInt()` answers 0. They
  had meant "track 0" by coincidence for years, and would have gone on
  silently addressing track 0 whatever they meant. This is the read-side
  hazard the sentinel exists to close, found in production data on its first
  run rather than argued for.

### D10. Send lanes: the shape is fixed here, the routing is NOT built

A send lane is a system lane (`systemRole() == Send`) with a plugin chain, a gain
stage, `acceptsClips()` false, a **name** (there can be several; D9 addresses one
by `$send:<name>`), and an output reaching the master sum.

**Not built here, and each of these is real work:**

- the **send itself** — a per-track, per-destination tap with a level and a
  pre/post-fader choice: a new auxiliary output on the track side, a model
  object, verbs, and an invalidation edge. At least the size of this proposal.
- **feedback prevention.** Send A → B → A is a graph cycle, and the scheduler's
  dependency counting will deadlock or spin on it rather than fail cleanly.
- **latency compensation across a send** (PDC is unimplemented, proposal 37 P9).
  *(Correction, QBX-369, 2026-12-09: now proposal 60 (`60_PLUGIN_DELAY_COMPENSATION.md`), D5.
  Built by 60 M5, QBX-410, 2026-12-11.)*
- **`reconnectTracksToMixer` must learn about system inputs.** It sets the
  mixer's input count from the track count and rewires **all** inputs on every
  audibility, solo or arm change (`sstdmixer.cpp:196-238`), so a send lane wired
  into a spare input is **clobbered by the next pass**. And `checkMasterShape`
  iterates `getNInputs()` levels, so a send input must be unity or monitoring
  dies for a new reason.

M7 is therefore *shape only*: a send lane exists, carries inserts and a fader,
sums into the master, hides, refuses clips and round-trips — with **nothing able
to feed it**. Deliberately a lane that does nothing audible yet, said out loud.

### D11. Invalidation FROM the master, and the arranger

**Invalidation from a master edit.** `SObject::invalidateRenderPathRange()` walks
**down from the project root through `childLinks()`** — the pitfall
`objects/track` inv. 13 records for an `SPluginSlot`, whose fix was to have the
*track* do the walk. The master lane is not in `childLinks()`, so **`SStdMixer`
must issue its invalidation**. Untested this is silent: the fader moves and the
render does not change — the shape proposal 41's
`fragment_nested_edit_reaches_all_placements` found, which only a RENDERED-audio
assertion caught.

**The arranger.** `appendRowsFor` gains a second phase after the recursive walk:
the arrangement's system lanes, in a fixed order (sends above, master last,
conductor lanes as the master's children under the existing `depth+1`
recursion), each appended only when `!isHidden()`, each followed by
`appendAutomationRowsFor` exactly as a user track is.

Four properties, each with a specific way of going wrong here:

- **`STrackRow::track` stays non-null**, so `rowHeightOf`, `drawTakeLane`,
  `pruneUiState` and the control column are unchanged. The largest single piece
  of evidence for D1.
- **`pruneUiState` walks the MODEL** to decide which per-track UI keys survive
  (there was no pruning before proposal 37 P6, and a removed track left a
  dangling key a later track at the same address inherited). It walks
  `childLinks()`. **A master lane outside that walk would have its height scale,
  fold state and shown-automation set pruned on every rebuild.**
- **Reorder is refused in the MODEL, not in the head.** The grip drag resolves
  through `move-track`, which D6 refuses; the head additionally draws no grip,
  but the head is cosmetic and the verb is the gate.
- **The system rows are not a clip drop target**, and the drop is not *accepted*
  visually either — a cursor promising a gesture the model then refuses is
  precisely the defect `fix/loop-behaviour` (b) fixed for the loop drag.

### D12. Metering: the tap, decided

Both meter mounts call `track.getRootComponent()` uniformly
(`ssmvmixercontrol.cpp`, `strackdetailpanel.cpp`). After D3 the audible signal
leaves the master's **gain stage** and enters the **mixer's** rewire, so a probe
pointed at the master lane's own (inert) rewire reads silence forever — and
`twLevelProbe` answers a miss by **decaying**, so it looks like a broken meter
rather than a wiring bug (proposal 34: "A page miss must DECAY the meter").

**Decision: `STrack::getRootComponent()` is overridden for the master role** to
return the mixer's rewire, rather than special-casing the two mounts. One
answer, at the one place every consumer already asks. The consequences are named
so they are not discovered: that override is also what `resolveClip()`, preview
building and the live plan builder's `channelMap` read, and for the master lane
each of those is *correct* under D3 — the mixer's rewire genuinely is that
lane's output. **T5** records that the lane's own trackmix and rewire stay inert
and must not be "wired for consistency" later.

### D13. Arrangement lifecycle

Arrangement roots are `SStdMixer` instances created and destroyed at runtime —
`create-arrangement` (`screatearrangementaction.cpp:45`),
`extract-arrangement` (`sextractarrangementaction.cpp:195`),
`remove-arrangement`, `dissolve-arrangement`. "Every arrangement root owns
exactly one master lane" therefore means those verbs **mint and destroy master
lanes**, and D2 parents the lane to `SProject` rather than to the mixer — so
**deleting an arrangement root does not delete its master lane**: it survives as
an orphan that serializes forever.

M1 owns this: creation mints, removal destroys (or explicitly re-parents), and
**undo of `remove-arrangement` resurrects the lane with its chain, gain and
automation intact** — an inverse built from a path is not enough, because the
lane is not at a path in the removed tree.

---

## Non-goals

- Sends themselves (D10). A send lane with nothing feeding it is the deliverable.
- Tempo, time-signature and marker *content* (D7).
- Plugin delay compensation (proposal 37 P9). *(Correction, QBX-369, 2026-12-09:
  in scope now, as proposal 60 (`60_PLUGIN_DELAY_COMPENSATION.md`).)*
- A master-lane **input**: not armable, not monitorable, not recordable (D6).
- Changing `SStdMixer::isLane()`. It stays true; the master *lane* is a different
  object with a different job.
- Multi-output routing / hardware output busses. One master per arrangement.
- Retiring `SStdMixer` in favour of a master `STrack` at the root — a much larger
  refactor with the same D2 path problem and no user-visible gain.

---

## Traps

**T1. The shape check is blind to a master chain (D4a).** Between M2's re-wiring
and an extended `checkMasterShape`, a master insert leaves monitoring **on and
wrong**, with no log line. This is the single most dangerous window in the plan.

**T2. Index paths shift if the master is a child link (D2).** Every `.qxa`, every
fixture, both goldens, and `objects/mixer` inv. 1.

**T3. `reconnectTracksToMixer` sums every child**, and rewires **all** inputs on
every audibility change (D10) — so it both mis-sums a child master and clobbers
a send wired into a spare input.

**T4. `SStdMixer::volume_` is a live field nothing reads (D5).** Ship a master
fader without retiring it behaviourally and there are two.

**T5. The master lane's own `twTrackMix` and `twRewire` are inert (D3, D12).** A
future reader wires one "for consistency" and either doubles the sum or moves the
root component. Note also that `STrack::bumpRenderChainEpoch` will bump those
inert components on every master edit — harmless, and a red herring for whoever
debugs D3a next.

**T6. Invalidation THROUGH the master chain (D3a)** — silent, and it hits the
*empty*-chain case that every user has.

**T7. `ownedRefLinks()` must publish the master link.** `strack.h:73-80` records
what happened when the plugin-chain link was not published: `~SProject`'s
survivor ordering deleted the chain first and the destructor `removeRef()`'d
freed memory.

**T8. An older build DROPS the master lane's identity on a round trip.**
Serialization is regenerated from live objects; there is **no unknown-attribute
passthrough** (`sobject.cpp:131ff` writes an enumerated list). An old build
instantiates the top-level `<STrack>` with no parent, then re-saves it **without**
`systemRole` and **without** `hidden`, and re-saves `<SStdMixer>` **without**
`masterLaneId`. On return to a new build the reference is severed and the role is
gone: either a fresh master lane is minted beside a role-less orphan track, or
`masterLaneId` points at a `systemRole() == None` track that accepts clips and
can be armed. **A defensive load rule is required** — a `masterLaneId` target
that does not answer `Master` is coerced or rejected, never adopted as-is — and
it needs a hand-crafted fixture.

**T9. `pruneUiState` walks `childLinks()` (D11).** A master lane outside it loses
its UI state on every rebuild.

**T10. `SMidiOutPump` cannot see the master — and that is the hazard.**
`collectTracks` walks `childLinks()` from the root
(`smidioutpump.cpp:311-321`), so a master lane with `midiOutPort` set would
**never emit**. The refusal is still right; the reason is the *inverse* of what
revision 1 wrote — it is the `volume_` defect shape, a settable field that
silently does nothing. `set-monitor-mode` and `set-track-input` are the same
shape (D6).

**T11. Invalidation FROM the master (D11)** — the root-down walk cannot reach it.

**T12. `render_while_armed` byte-identity.** Proposal 21's gate asserts an armed
render equals an unarmed one. M3 changes what `twSpeaker` does while a live plan
is up; renders suspend live lanes, so it should hold — a prediction, and
therefore something to check.

**T13. `getNTracks()` and `assert-arrangements`** must keep counting user tracks.

**T14. Goldens** are byte-identical only while the master chain is empty and its
gain is 0 dB (D3). Any milestone shipping a default master insert (none is
planned) re-freezes them under a recorded licence, as B4 and B5 did.

**T15. Arrangement lifecycle leaks (D13).** A `SProject`-parented lane does not
die with its mixer.

**T16. `pathOf` aliasing inside the master subtree.** A conductor lane at
`{-1,0}` is invisible to `findPathRec`, so a UI gesture on a conductor row that
derives its address the usual way gets `{}` → the mixer. D9's `pathOf` branch has
to descend into the master lane too.

**T17. The count-in and a record start under Closure.** `warmFrozenLane` demands
the **root** explicitly, and `startPlayback` waits on the readahead frontier of
the root; D4b option 1 re-roots both. A count-in with a master insert up is a
distinct case from plain playback and needs its own gate.

**T18. The mid-play flip has no trigger yet.** `pumpEdits`' plan signature covers
closure members' chains; a master insert or removal must reach
`SLiveMonitor::refresh` through some master-lane analogue of
`SAppContext::liveLanesChanged`.

---

## Milestones, acceptance criteria and gates

Every milestone ends green on: `./build.sh`, `python3 tools/check_layering.py`,
`python3 tools/check_logging.py`, `ctest --test-dir smaragd/build -j4
--output-on-failure`, a **reconciled** registered/run/skipped count (measure it;
never quote it), and **byte-identical goldens** (`smaragd/tests/goldens/`,
16-bit PCM, `cmp`) unless the milestone says otherwise.

**Every new gate must be watched FAILING on the pre-fix binary**, and the PR must
say which sabotage bit which assertion — a single sabotage that fails everything
proves nothing. This repo has shipped a green gate over a broken paint or a
broken audio path four times (proposal 39 M2, proposal 41 M5,
`fix/take-lane-domain`, `fix/take-lane-capture-align`).

### M0 — `systemRole`, `isHidden`, `acceptsClips` on `SObject` (pure refactor)

- **AC0.1** All three exist on `SObject` with defaults `None` / `false` / `true`;
  nothing overrides them yet.
- **AC0.2** No caller spells any of them as a conjunction of existing predicates
  (proposal 41 D3) and no new `dynamic_cast` is introduced. *This is a review
  item, not a grep-able gate, and is listed as one.*
- **AC0.3** Zero behaviour change.
- **Gate:** full `ctest`; `cmp` on both goldens; one definition each by grep.

### M1 — Addressing, the master lane, ownership, lifecycle (still silent)

D9 lands here because M1's own round-trip AC cannot be written without it.

- **AC1.1** Every arrangement root owns exactly one master lane: an `STrack` with
  `systemRole() == Master`, reachable through `SStdMixer::masterLane()`,
  published in `ownedRefLinks()` (T7) and **absent from `childLinks()`** (D2).
- **AC1.2** `getNTracks()`, every existing `trackPath`, `assert-arrangements` and
  both goldens are unchanged — the lane is in the file and in no signal path
  (T2, T13).
- **AC1.3** **Addressing (D9).** `resolveByPath` and `pathOf` handle the sentinel;
  `pathOf( root, masterLane )` returns `{-1}` and **not** `{}`; `stringToPath`
  maps `"$master"` to it and **rejects** an unknown `$`-token instead of
  resolving it to track 0.
- **AC1.4** It serializes as a top-level element with
  `<SStdMixer masterLaneId='…'>`, resolved in `deferResolve`, and round-trips
  with its inserts, gain, automation lanes and `hidden` flag.
- **AC1.5** **Defensive load (T8).** A hand-crafted fixture whose `masterLaneId`
  points at a track that does **not** answer `Master` is coerced or rejected,
  never adopted; and a pre-M1 project (no `masterLaneId`) is given a fresh master
  lane with nothing audible changed.
- **AC1.6** **DONE 2026-09-02, and the last clause was FALSE when it was
  written.** `remove-arrangement`'s inverse was `SCreateArrangementAction`,
  which does `new SStdMixer` — a fresh, EMPTY master lane. Its
  `childCount() > 0` guard exists precisely so undo cannot lose lanes (its own
  comment says so), but a master lane is not a child link (D2) so the guard
  never saw it. Measured: insert a plugin and pull the fader on a named
  arrangement's master, remove, undo → `plugins=0 volume=0`. Latent while the
  lane was in no signal path; **audible state since M2**.
  Fixed with the repo's existing PIN pattern (`SRemoveTrackAction`): the action
  `addRef()`s the root before unregistering and hands its inverse a pointer to
  itself, so `SRestoreArrangementAction` re-registers THE SAME mixer. Widening
  the refusal instead was rejected — it makes an ordinary undo impossible
  rather than correct, and would need widening again for every future system
  lane. Gate: `master_lane_lifecycle.qxa`.
  **A PRE-EXISTING DEFECT BLOCKED THE GATE AND HAD TO BE FIXED TO WRITE IT:**
  `insert-plugin` and `remove-plugin` peeled the arrangement qualifier into
  `pathRoot_` and then resolved against `project->getRootComponent()` — the
  DEFAULT root — unconditionally, so `trackPath="Drums:$master"` silently
  edited the DEFAULT arrangement's master. That is the "resolved against the
  wrong root SUCCEEDS" class `sobjectpath.h` warns about. Both now use
  `splacements::rootNamed()`, as `set-track-volume` always has.
  `smovetrackaction.cpp` and `sreparenttrackaction.cpp` have the same shape and
  are **NOT** fixed here — no case needs them yet and each deserves its own.
- **AC1.6 (original text)** **Lifecycle (D13, T15).** `create-arrangement` and
  `extract-arrangement` mint a master lane; `remove-arrangement` and
  `dissolve-arrangement` destroy it; **undo of a removal restores the lane with
  its chain, gain and automation.**
- **AC1.7** **The negative-index audit.** Every consumer that indexes with a path
  step rejects a negative rather than passing it to `childAt()`; enumerated in
  the PR.
- **AC1.8** *(MOVED TO M4.)* The master lane has no arranger row until M4, so
  there is no per-track UI state for `pruneUiState` to keep or drop yet.
  Asserting it here would assert nothing.
- **AC1.9** *(RESOLVED WITHOUT A CODE CHANGE.)* The retirement of
  `SStdMixer::volume_` is behavioural, per D5 — and the behaviour was already
  correct: `set-track-volume` resolves its lane and then requires an `STrack`
  (`ssettrackvolumeaction.cpp:48-52`, whose own comment reads "the root mixer
  is a lane but has no fader"), so an EMPTY path is REFUSED rather than
  silently writing a number nobody reads. `$master` is therefore the one
  spelling of the master fader, no verb ever writes the mixer's `volume_`, and
  the field is documented inert in `objects/mixer/CONTRACT.md`. Redirecting
  the empty path was considered and rejected: it would give the master fader a
  second address for no gain.
- **Gate:** new `systemlane_test` (ownership, serialization, the sentinel's
  resolve/`pathOf` round trip, teardown order under ASAN where available);
  new qxa `master_lane_roundtrip`, `master_lane_lifecycle`,
  `master_lane_bad_reference`; `action_roundtrip_test`; `cmp` on both goldens.
- **Watched failing (DONE, three independent sabotages, each isolated):**
  (1) `pathOf`'s sentinel branch removed → exactly the three `expectPath`
  assertions fail (#9, #15, #18) and nothing else; (2) `"$master"` no longer
  parsed and unparsable text back to `toInt()` → `role` (#3) and
  `inChildLinks` (#7) fail, and the negative control (#8) reports *"applied
  but expectReject was set"* — the mistyped `$mastr` SUCCEEDS, resolving to
  track 0, which is the silent corruption D9 exists to prevent, demonstrated
  rather than argued; (3) the defensive role check deleted → `assert-log` and
  the `plugins`/`volume` assertions of `master_lane_bad_reference` fail while
  `master_lane_roundtrip` stays green.
- **Measured:** suite 330/330 green (335 registered, 5 disabled — the 3 macOS
  `au_*` plus the 2 Windows-only media cases), both goldens byte-identical.
  AC1.7 resolved by construction: every path consumer indexes through
  `SObject::childAt(int)`, which bounds-checks negatives, so a sentinel fails
  closed at one accessor and no call site needed changing.

### M2 — The master lane is in the signal path, and the shape check learns about it

- **AC2.1** With an empty chain at 0 dB, a render is **byte-identical** to the
  pre-M2 render — `cmp`, not a tolerance (D3).
- **AC2.2** A gain plugin (`tw.test.clap.gain`) on the master at 2.5× is heard:
  rendered RMS is 2.5× the pre-insert RMS to a closed form over
  `tests/test_autosaw.wav`, on **both** paths — the offline render and the
  playback capture backend.
- **AC2.3** The master fader is heard and it is `twGainStage`: −6 dB halves the
  amplitude, and a `self:Volume` ramp on the master is heard per second in closed
  form (the `automation_volume_ramp` shape).
- **AC2.4** A **master** edit invalidates (T11): render, insert a master plugin,
  render again *in the same process*, second render reflects it. A case that
  renders only afterwards cannot see this and is not the gate.
- **AC2.5** An **ordinary** edit invalidates **through** an empty master chain
  (D3a, T6): render, change a clip and a track fader, render again in-process,
  second render reflects both. This is the commonest path in the app and it is
  silent when wrong.
- **AC2.6** The master meter reads post-master-FX and is ONE probe (D12): after
  AC2.2's insert the transport meter and the master head meter agree, and neither
  decays.
- **AC2.7** **`checkMasterShape` learns the chain (D4a, T1).** A non-empty master
  chain, a non-unity master gain, or a master mute reports `Closure`, so
  `SLiveMonitor` refuses monitoring exactly as inv. 18a does today — an honest
  refusal for the whole M2→M3 window rather than silent wrongness.
- **AC2.8** The master lane's own `twTrackMix`/`twRewire` are unwired, asserted
  through accessors read by `systemlane_test` (T5) — not "asserted structurally".
- **Gate:** new qxa `master_insert_heard`, `master_fader_heard`,
  `master_edit_invalidates`, `track_edit_invalidates_through_master`,
  `master_meter_postfx`, `master_insert_refuses_monitoring`; `cmp` on both
  goldens for AC2.1; `metering_test`; `playback_test` for AC2.7's predicate.
- **Watched failing:** AC2.7 by reverting the check extension (monitoring stays
  on with an insert up); AC2.5 by reverting the epoch extension (the second
  render is byte-identical to the first when it must not be).

#### M2 PART 1 — **DONE 2026-09-02: the lane is in the path and every edge invalidates**

D3, D3a and D11 are executed; AC2.1-AC2.5 are met and gated. AC2.6, AC2.7 and
AC2.8 are **NOT** started — see the bottom of this block.

**D3, the wiring.** `SStdMixer::wireMasterChain()` puts the master lane's
`twPluginChain` and `twGainStage` between the bus sum and the rewire, called
from the constructor (after minting) and from `adoptMasterLane` (after
replacing — without it the sum keeps running through the RETIRED lane's chain,
which is about to be deleted). The lane's own `twTrackMix` and `twRewire` go
inert, as T5 requires.

**AC2.1 HOLDS AND IT IS A REAL MEASUREMENT.** `mc_stereo.wav` is byte-identical
to the committed golden with the chain in the path — an empty `twPluginChain`
forwards its input page verbatim and `twGainStage` at 0 dB unmuted does no
arithmetic, exactly as proposal 37 P5 argued. Both goldens `cmp` clean.

**D3a WAS FOUND BY AN EXISTING GATE, NOT BY READING.** With the wiring in and
the epoch extension missing, `mc_golden_stereo`'s own negative control flipped:
its `set-track-mute` plus re-render produced a file **byte-identical to the
unmuted golden**, so the assertion that exists to prove the comparison can fail
reported *"applied but expectReject was set"*. A mute had stopped being
audible. `bumpMasterChainEpoch[Range]()` fixes it.

**D11 NEEDED A NEW SEAM ON `SObject`, and the milestone plan did not say so.**
`SObject::invalidateRenderPath()` walks DOWN from the project root through
`childLinks()`; a system lane is deliberately not among them, so the walk does
not find it and only the lane's OWN caches are bumped. New virtual
`SObject::renderPathOwner()` (null for every ordinary object; the mixer for its
master lane, set at mint and at adopt) is consulted in the existing `!found`
branch of both invalidation entry points. Delegating there rather than at every
call site is what stops the next edit kind from being silently inaudible.

**Measured, all closed forms over `tests/test_autosaw.wav`** (480 Hz sawtooth,
period exactly 100 frames, so a whole-second window is an exact number of
periods and its RMS is `A/sqrt(3)` with no windowing error). Base over
[48000, 96000) channel 0: **0.230956**, i.e. A = 0.40003.

| | closed form | measured |
|---|---|---|
| master insert at 2.5x (AC2.2) | 0.577390 | **0.577391** |
| master fader at −6 dB (AC2.3) | 0.115747 | **0.115754** |
| master fader at −12 dB | 0.058013 | (banded) |

2.5x peaks at **0.99999**, inside full scale, so the gain this proposal names
is usable as written rather than needing headroom — checked rather than
assumed, because the render is 16-bit PCM and would have clipped silently.

**Watched failing, two sabotages, each isolated — neither edge subsumes the
other, demonstrated rather than argued:**

| Sabotage | Fails | Stays green |
|---|---|---|
| D3a reverted (the master chain is not bumped) | `track_edit_invalidates_through_master`, both goldens | `master_insert_heard`, `master_fader_heard` |
| D11 reverted (a master edit reaches nothing downstream) | `master_insert_heard`, `master_fader_heard` | `track_edit_invalidates_through_master`, both goldens |

**A TRAP THAT COST TWO WRONG DIAGNOSES and belongs in any new plugin case:**
`insert-plugin` without `path="twtestclap.clap"` finds no module, quietly builds
the **transparent placeholder**, and every level assertion then reads the base
RMS. That failure looks exactly like a broken signal path and is not one.

**NOT DONE in this part**, and each is a gate the milestone still owes:
AC2.6 (the master meter post-FX — D12's `getRootComponent()` override for the
master role is not written, so a probe pointed at the lane reads its inert
rewire and decays), AC2.7 (`checkMasterShape` still cannot see a master chain,
so a limiter on the master leaves monitoring ON and the two halves of the split
no longer belong to the same signal — the honest refusal inv. 18a used to give
is absent for the whole M2→M3 window), and AC2.8 (the lane's own trackmix and
rewire are inert by construction but nothing asserts it).

#### M2 PART 2 — **DONE 2026-09-02: AC2.6 and AC2.7; AC2.8 is DISPROVED**

**AC2.7 (D4a) — the shape check learns the chain.** `checkMasterShape` gains a
required `twMasterChainState` argument (insert count, gain dB, mute, and an
automation flag). **Required, with no default, on purpose**: a defaulted "no
chain" is exactly how a future caller would silently get the pre-M2 answer and
leave monitoring on over a signal that no longer matches. Passed as VALUES
because `tw/playback` may not include `tw/plugins`. One shared reader,
`sliveplan::masterChainStateOf()`, so the plan builder and `SLiveMonitor`
cannot disagree about whether monitoring is legal — a disagreement that would
be silent, since the plan is what the RT reads and the refusal is what the user
sees. Four distinct reasons, not one, so the status line names which control
turned monitoring off. `automated` is checked SEPARATELY from `gainDb`: a
constant scale is at least a fixed factor, an automated one is not even that,
and a lane that happens to sit at unity right now must still refuse.

Watched failing twice: the whole block disabled (pre-M2 behaviour), and — the
one that matters — **only `insertCount` read**, which fails too, so the four
controls are shown to be checked separately rather than one standing for all.

**AC2.6 (D12) — the master meter.** `STrack::getRootComponent()` returns the
mixer's rewire for the master role. Measured: with a 2.5x master insert the
master meter reads **0.568995** against a base of 0.227598 (exactly 2.5x)
while the TRACK meter stays at 0.227598, and a −6 dB master fader moves it
again. A render sits between the edit and the probe because proposal 34
deliberately ACCEPTS stale-but-frozen pages.

**AC2.8 IS DISPROVED, AND THE SABOTAGE FOR AC2.6 IS WHAT DISPROVED IT.**
Removing the D12 override leaves `master_meter_postfx` **green**. The reason is
that the master lane's own `twRewire` is **not inert**, as D12 and T5 both
assume: `STrack`'s constructor wires `rewire.input = gainStage.output`, and
`wireAsMasterLane()` does not disconnect it — it only takes the gain stage's
output into the MIXER's rewire *as well*. So the lane's rewire is **REDUNDANT,
carrying the same signal**, not silent, and a probe pointed at it would read
correct audio rather than decaying.

Consequences, none of them fixed at the time:
- **AC2.8 as written ("the lane's own twTrackMix/twRewire are unwired") is
  FALSE.** The trackmix genuinely is unwired; the rewire is not.
- The override is kept on the **weaker basis** that it is the one correct
  answer — the mixer's rewire is the page cache the invalidation path actually
  bumps, so the lane's own is a second cache nobody invalidates and could go
  stale — not because anything proves it necessary today.
- T5's "must not be wired for consistency later" should read "must be
  DISCONNECTED", and that is a change with its own blast radius (the lane's
  rewire is what `getRootComponent()` returned before the override, so
  anything still reaching it would go silent).

#### AC2.8 — **CLOSED 2026-09-05, by making it true rather than by rewriting it**

`STrack::wireAsMasterLane()` now ends with `cpRewire_->setInput( 0, nullptr )`.
The disconnect was checked to be safe before it was made: `cpRewire_->setInput`
has exactly **one** other call site, inside the one-time component-creation
block of `setChannels()`, so nothing re-wires it afterwards; and
`twComponent::setInput( idx, nullptr )` is a real disconnect (it deletes the
plug from the producing latch, decrements `inputsSet_` and clears the parent
tracking) rather than a dangling pointer. `cpRewire_` itself stays alive and
goes on taking `setChannels()` and `bumpContentEpoch()`; it is its INPUT that
goes, which is the one thing that made it carry audio.

**The point is not tidiness — it is that D12's override becomes PROVABLE.**
Before the disconnect, removing the override left `master_meter_postfx` fully
green, which is what disproved AC2.8 in the first place and left the override
resting on an argument rather than on a measurement. After it, the same sabotage
**fails three `assert-meter` assertions** (#4, #8, #12): with the lane's own
rewire silent, a probe pointed at it decays exactly as proposal 34 says a page
miss must.

So one change settles three things at once: AC2.8 is true as written, T5's
"must be DISCONNECTED" is done, and a green gate that could not fail now can.

**Also settled here:** D5's body text (line ~327) still says `set-track-volume`
with an empty path "is **redirected to the master lane**". AC1.9 rejected that
redirect. `master_fader_heard.qxa` now asserts the refusal, so the two cannot
drift apart silently; D5's sentence is the stale one.

### M3 — **The `Closure` master mode, wired** (T1, D4b)

- **AC3.1** The processor-ownership question is **answered in the design**: the
  frozen demand is re-rooted below the master chain while a Closure plan is live
  (D4b option 1), `AudioEngine`'s buffering-ready check and frontier wait follow
  the re-rooting, and `twSpeaker` stops adding the frozen root page.
- **AC3.2** The plan builder's master node carries the master lane's **inserts,
  gain envelope and mute** (absent today, `sliveplanbuilder.cpp:334-349`).
- **AC3.3** The unarmed tracks are neither **doubled** nor **lost**, measured
  three ways because they are three different failures: a closed-form **RMS**
  level (a doubling is present from the first frame and produces no *step*, so
  `maxStep` alone would not bite), plus `assert-audio-continuity`'s `maxStep`
  for the flip transient and `maxGapFrames` for the dropout.
- **AC3.4** No two-thread access to one plugin instance: root freezes and pump
  renders never overlap on the master's processors, with `liveThreadRefusals`
  **0**. `liveOwnedRefusals` is **reported, not asserted zero** — under D4b that
  number is a diagnostic of the chosen option, and asserting 0 would push an
  implementer toward the racy one.
- **AC3.5** `SLiveMonitor` no longer refuses a master carrying an insert: the
  refusal message is absent and monitoring is **audible**, asserted.
- **AC3.6** Flipping linear ↔ Closure **while the transport runs** costs at most
  the house bound of **1024 frames** (proposal 21 L2) — anything tighter asserts
  what the design does not offer — and the flip has a **trigger** (T18).
- **AC3.7** **Count-in and record start under Closure** (T17): a count-in with a
  master insert up still primes (proposal 21 L5's "0 buffering polls" shape), and
  a record start places its take at the same frame as with a linear master.
- **AC3.8** `render_while_armed` still produces a byte-identical render (T12).
- **Gate:** `playback_test` gains a Closure case at widths 1/2/6 with no device
  opened (the `twmonitor::pullChannels` precedent); new qxa
  `monitor_master_insert`, `monitor_master_flip_midplay`,
  `record_count_in_master_insert` — all `RUN_SERIAL` at
  `SMARAGD_CAPTURE_SPEED=1` against the paced `file:` input;
  `render_while_armed` unchanged.
- **Watched failing:** with AC3.1 reverted, `monitor_master_insert`'s **RMS**
  assertion must show the doubling, with the measured numbers in the PR.

#### M3 — **GROUNDWORK ONLY, 2026-09-02. CLOSURE IS BUILT AND NOT ENABLED.**

Built and inert: `twMasterShape::fromMasterLane` (which CLASS of reason caused
Closure), `twSpeaker::setLiveMasterClosure()` (AC3.1's speaker half — the RT
stops adding the frozen root page), and AC3.2 (the plan builder's master node
now carries the master lane's inserts and gain envelope, which it did not
before and whose absence is why Closure could never have been right: the node
summed the closure and the frozen siblings and then applied NOTHING).

**M3 IS ENABLED.** A LANE-caused non-linear master is now rendered as a
Closure; a MIXER-caused one is still refused. What follows is the diagnostic
that got here, kept in full because three of its four first-round findings were
artifacts of my own harness and the shape of each is instructive.

**THE DIAGNOSTIC RAN IN TWO ROUNDS; THE FIRST ROUND'S FINDINGS WERE ALL
MEASUREMENT ARTIFACTS AND THE SECOND FOUND THE REAL DEFECT.** Both rounds are
recorded, because the artifacts are instructive: every one of them was a
plausible-looking number produced by a broken harness.

**Round 1 — three artifacts, none of them real.**

| claimed | what it actually was |
|---|---|
| "linear reference 0.23158" | a probe built with `grep -v`, which stripped the first line of a two-line `<insert-plugin>` and orphaned the continuation. A malformed script. |
| "ratio 3.07" | computed against that reference |
| "AC3.1 reverted is SMALLER, not doubled" | inside run-to-run noise (0.709752 x4, 0.653316 x1 for one binary) |
| "the LINEAR split delivers one source, not two" | the measurement window ran **past the end of the 4-second fixture**, halving the root and leaving a number that looked like "ring alone" |

**Two windowing traps, and any M3 gate must avoid both.** The window has to sit
AFTER the monitor priming lag (`twSpeaker` defers the device start until the
readahead is primed, ~2.3 s) and BEFORE the end of the material. Between them
`test_autosaw.wav` gives about 1.5 usable seconds; the harness below places the
fixture twice to get 8 s.

**Round 2 — the corrected harness, and the linear split is CORRECT.** Sources
made UNCORRELATED (root `test_autosaw.wav`, ring `test_sawtooth.wav`) so the
sum is a closed form regardless of relative phase, root at −12 dB so the two
are separable, 8 s of material, window [168000, 216000):

| | measured | closed form |
|---|---|---|
| root alone, no live lane | **0.0580135** | 0.230956 x 0.2512 = 0.05801 |
| ring alone (root muted) | **0.328284** | — |
| **root + ring, LINEAR** | **0.333388** | sqrt(0.0580135² + 0.328284²) = **0.333371** |

**Five significant figures.** There is no missing source; the linear split adds
both exactly. Round 1's headline finding is withdrawn.

**Round 2 — and under CLOSURE the unarmed track IS lost.**

| | measured |
|---|---|
| Closure, 2.0x master, ring only | 0.586859 |
| Closure, 2.0x master, root + ring | 0.586992 |
| Closure, 2.0x master, root **raised 12 dB** | 0.589537 |

A present root at 0 dB gives `2 x sqrt(0.230956² + 0.328284²) = 0.802806`.
Raising the root by 12 dB moved the output by **0.46 %**. It is not there.

**One number in that table is unexplained and is left so.** Ring-only under
Closure reads 0.586859, which is ~11 % BELOW 2 x its own linear counterpart
(2 x 0.328284 = 0.656568). It was not chased, because the presence
discriminator above does not rest on it: the 12 dB test compares Closure
against Closure and is indifferent to any constant factor the Closure path
carries. Anyone writing AC3.3's gate has to account for it; anyone reading
this table should not treat 0.586859 as a verified level.

**THE ROOT CAUSE, and it is in AC3.1's speaker half as this branch implemented
it.** Instrumenting the demand pump:

| | `start=` | `frozenMisses` | output |
|---|---|---|---|
| suppression ON (as committed) | **0 for the whole 5.2 s run** | **62** | 0.589537 |
| suppression OFF (sabotage) | **196608** (advancing) | **4** | 0.77812 |

**And the sabotage row is the confirmation:** with the pull restored the output
reads **0.77812** against the 0.802806 closed form — 3 % low, consistent with
the 4 remaining misses — i.e. the root IS there the moment the frozen lane is
pulled again.

`twSpeaker` publishes the transport position from `engine->currentPosition()`
**after** pulling the frozen lane. Suppress the pull and **nothing advances the
playhead**: `SLiveMonitor::pumpDemands()` then re-demands page 0 for ever while
the pump reads at its own advancing position, so every frozen input past the
first page misses and the unarmed track goes silent.

> **AC3.1 CANNOT BE IMPLEMENTED AS "STOP PULLING THE FROZEN LANE". The
> transport clock is a side effect of that pull.** D4b option 1 has to keep the
> engine pulling — so the position advances and the demands follow it — and
> suppress only the SUMMING of its output into the device buffer. Or the
> position has to be advanced by something else, which is a new owner for the
> clock and a decision in its own right.

D4b did not anticipate this: it framed the problem as processor ownership, and
the clock is a second thing the frozen lane owns.

**A recipe for AC3.3's gate, from the above:** uncorrelated sources, a window
inside the material and past the priming lag, and a level change on one source
as the presence discriminator — a level BAND alone cannot tell "present" from
"absent" when the two sources are the same signal at an unknown phase.

**AC3.1 REBUILT: THE SUPPRESSION DROPS THE SUM AND KEEPS THE PULL.** In
`twSpeaker::renderCallbackBody`, `frozenPlaying` gates three things — the
`pullBlock`, the position publication plus the engine-clock stamp, and the live
gate's position authority (`gate.haveRoot` / `gate.wantPos = blockStart`). Only
the audio may stand down, so `closureLive` no longer folds into that flag; it
zeroes the planar scratch after the pull instead. Re-measured with an 8-second
corpus, uncorrelated sources, the armed track through a 0.25 gain and the root
at −12 dB (headroom, so the 2.0× master does not clip), window
[168000, 216000):

| | measured | closed form |
|---|---|---|
| ring alone, Closure ×2 | **0.164143** | 0.164142 |
| root + ring, LINEAR | 0.101661 | 0.100505 |
| root + ring, Closure ×2 | **0.201039** | 0.201010 |
| root at −6 dB + ring, Closure ×2 | **0.283832** | 0.283790 |

The root-presence discriminator — raise the unarmed track 6 dB, watch the
output — reads **1.4118 against a closed form of 1.4118**. It read **1.0046**
before the rebuild.

**AND THE ~11 % "UNEXPLAINED" SHORTFALL ABOVE WAS CLIPPING**, not a mystery:
that probe put a 2.0× master over full-scale sources and the 16-bit capture
peaked at exactly 1.0000. Recorded because it very nearly went into this
document as an engine finding.

**A SEPARATE, PRE-EXISTING DEFECT THE GATE EXPOSED, NOW FIXED.**
`SLiveMonitor::refresh()` reaches `publishPlan()` by two routes: the full
arm/disarm path, and a `sameSet` fast path taken whenever the closure
MEMBERSHIP did not move. The master-shape check lived only on the first. A
track whose monitor mode is **on** is in the live set *before* it is armed, so
arming it never changed the membership, the fast path was taken, and the master
shape **was never consulted at all**. Under M2 — where every non-linear master
was refused — that meant a limiter dropped on the master while a track was
monitoring silently kept the LINEAR split: the RT went on adding a frozen root
page the master had processed to a ring that had bypassed it. That is exactly
the doubling D4a exists to prevent, with no log line because nothing had
looked. The check is now `SLiveMonitor::masterShapeRefusesMonitoring()` and
both routes ask it.

**Gates** (all `RUN_SERIAL`, `SMARAGD_CAPTURE_SPEED=1`, the paced `file:` input
carrying `test_sawtooth.wav`): `master_lane_closure_monitoring` (which PATH is
taken — the rewritten, no-longer-vacuous successor to
`master_insert_refuses_monitoring`), `master_closure_linear_ring`,
`master_closure_heard_ring`, `master_closure_heard_root`,
`master_closure_heard_root_raised`.

**Watched failing, one sabotage per claim:**

| sabotage | fails |
|---|---|
| AC3.1 reverted to suppressing the PULL | the three Closure audible cases |
| Closure enabling reverted (`!shape.linear()` alone) | those three **and** the path case |
| the same, with the `sameSet` extraction also reverted | **only the path case** — which is the measurement of what the extraction is worth |
| `twSpeaker`'s closure mode latched on | nothing — see below |
| a CLEAN master reports Closure | only the path case |

**NOT GATED, and the list is longer than I would like:**

- **A LATCHED closure mode.** A case that inserts a 2.0× master, arms, disarms,
  removes the insert and measures was written and abandoned for two measured
  reasons. The playback capture is **cumulative within one process**, so the arm
  that enters the closure puts its own monitored audio in front of the window
  (0.105867 where the clean run reads 0.082071) — this is also why every audible
  case above is ONE measurement in its own file, after a four-phase version
  returned the identical 0.100520 four times over. (The second reason this case
  was abandoned — "a master insert made while a lane is already monitoring does
  not rebuild the live plan at all" — was a REAL DEFECT and is now **FIXED**;
  see the section below.)
- **The MIXER-caused refusal branch.** No verb in this repo can set a master
  input level or a master channel map, so the path that is still refused has no
  headless gate. `master_insert_refuses_monitoring`'s old name implied
  otherwise.
- **`master_closure_linear_ring` does not bite on its own**, by construction: a
  Closure whose master node has no inserts and unity gain is a no-op, which is
  why the linear split is legitimate. It is the reference half of a 2× pair
  whose other half is gated.
- (Nothing. **M3 IS COMPLETE** — AC3.1's engine half, AC3.4, AC3.6, AC3.7 and
  AC3.8 are all done; see the sections below. What remains ungated is listed
  under M3c.)

### M3a — A master edit made while a lane is ALREADY live

Found while gating M3, recorded there as ungated, and fixed here.

**`SLiveMonitor` has exactly one rebuild trigger for an edit that does not move
the live SET**: the 40 ms `pumpEdits()` tick, which republishes when
`planSignature()` differs. That signature walked `current_.ordered` — the
CLOSURE MEMBERS — and **the master lane is deliberately not one of them** (D2:
a master lane is not a `childLinks()` member). So an insert, a fader move, a
mute or an automation lane **on the master** changed nothing in the signature,
`pumpEdits()` never fired, and the live plan kept whatever master shape it was
built with for the whole life of the arm.

Every other master gate in the suite builds the master chain BEFORE arming, so
the plan is right on its first publication and nothing has to rebuild it. That
is exactly why this survived M2 and M3.

**It is not cosmetic staleness.** Under the LINEAR split the freeze path applies
the new master insert to the frozen root page while the ring bypasses it, and
the RT adds the two together — the halves stop belonging to the same signal,
which is the mismatch D4a's shape check exists to prevent, undetected because
nothing re-asked.

**Measured**, with `master_closure_heard_ring`'s fixture and window and the
master insert applied 2.6 s into the run instead of before the arm:

| | measured | closed form |
|---|---|---|
| master built LATE, pre-fix | **0.082073** | 0.082071 — *the linear split* |
| master built LATE, fixed | **0.164142** | 0.164142 — *2× through the master* |

A factor of two, and the pre-fix number is the no-master reference to five
significant figures: the insert was **completely inaudible** on the live lane.

**Two changes, and only one of them is gated.**

1. **`planSignature()` now covers the master lane**, through the same
   `appendTrackSignature()` helper a closure member goes through — one spelling,
   so a third property added later cannot reach only one of them. **Gated**:
   reverting it fails `master_insert_while_monitoring` on BOTH its assertions
   (the Closure log line absent, and the audio at 0.082073).
2. **`pumpEdits()` re-asks `masterShapeRefusesMonitoring()`** before
   republishing, so a master edit that makes monitoring ILLEGAL is noticed while
   a lane is live rather than only at the next arm/disarm/transport edge.
   **NOT GATED, and it was watched NOT failing**: reverting it leaves the new
   case green, because no verb in this repo can produce a mixer-caused
   non-linear master (the same gap the row below already records). It is kept
   on reasoning, not on evidence, and this paragraph is the honest label.

### M3b — AC3.1's ENGINE half, and what made AC3.4 real

**Done 2026-09-05, as D4b option 1: re-root the frozen demand below the master
chain.**

The speaker half alone was never sufficient and D4b said so. The readahead and
`warmFrozenLane` demand ROOT pages (`synthOutput_` is the mixer's rewire), and
under D3 freezing a root page runs the master lane's `twPluginSlotProcessor`s —
while under Closure the PUMP must render those same instances to produce the
master's audio at all. One plugin instance, two threads.

**`AudioEngine::setFrozenDemandRoot()`** installs the mixer's `twMixer` — the bus
sum, BELOW the master chain — as what the frozen lane demands and reads. Every
frozen-lane use of `synthOutput_` went through one `frozenRoot()` accessor: the
readahead's probes and demands, the legacy synchronous path, and the RT's own
`updateFrozenPage` epoch/width/page reads.

**Two things it deliberately does NOT change**, each for a reason:

- **`graphChannels()` still reports `synthOutput_`'s width.** That number is the
  PROJECT's width and feeds twSpeaker's device rule. A re-rooting is about which
  component's pages are demanded, never about how wide the project is.
- **`startPlayback()`'s buffering-ready check needed no change at all**, which
  D4b expected to be a cost ("expressed against `synthOutput_` and must follow
  the re-rooting"). It reads `readaheadComputedUpTo_` — a frontier counter the
  readahead maintains against whatever root it demands — so it follows the
  re-rooting for free. The `fix/loop-behaviour` (h) comparison does not apply.

**THE ROOT IS HELD ON THE SPEAKER, NOT PUSHED AT THE ENGINE**, and that is not
tidiness. A transport start from stopped MINTS A NEW `AudioEngine` (D5's handle
swap). An app that had pushed the re-rooting at the old engine would silently
lose it and the new one would freeze root pages through the master again, with
no log line. `twSpeaker::setLiveMasterClosure` now carries the flag and the root
together, and every engine the speaker attaches inherits it.

#### What turned AC3.4 from a vacuous assertion into a real one

D4b's recommendation was "option 1, **with option 2's refusal counter kept as
the diagnostic**", and that second clause is the whole of AC3.4.

`twPluginSlotProcessor` already counts `liveOwnedRefusals` — "somebody who is
not the pump rendered a live-owned processor". The master lane's processors were
never marked live-owned, so the counter could not see this hazard at all: every
M3 case asserted `liveOwnedRefusals="0"` and would have gone on asserting it
with the hazard fully present.

They are now live-owned while a Closure plan is live (`setMasterLaneOwned`), so:

| | `liveOwnedRefusals` |
|---|---|
| re-rooted (as landed) | **0** |
| ownership on, re-rooting REVERTED | **nonzero** — the assertion fails |

Measured by sabotage: reverting `frozenRoot()` to `synthOutput_` fails
`assert-render-policy` on BOTH `master_closure_heard_ring` and
`master_insert_while_monitoring`. The exact count is not quoted because it
reaches the log ring rather than stdout; what is measured is that the assertion
flips, which is the claim.

**ORDER IS LOAD-BEARING AND ASYMMETRIC**, for the same reason proposal 21 L1a's
disarm order is: the guard fires on whoever is not the pump.

- **Entering** a closure: re-root FIRST, then take ownership.
- **Leaving** one: release ownership FIRST, then re-root back.

**A hazard the re-rooting introduced, and the one this cost most care.** The
speaker's `closureLive` is `liveOn && liveMasterClosure()`, so a STALE flag on a
closed lane is harmless — `liveOn` is false and the frozen lane resumes by
itself. Two of the three lane-close paths relied on exactly that and never
cleared the flag. **The re-rooting has no such gate**: it lives on the ENGINE,
and an engine left rooted at the bus sum keeps reading pages that stop short of
the master chain — so an ordinary playback would lose the master's inserts and
fader entirely, silently, for the rest of the session. `endMasterClosure()` is
therefore called on **every** route out: the empty-set branch, `finishDisarm`,
`suspendForRender` and the refusal teardown.

**NOT gated, and named rather than implied:**

- **The count-in's priming is covered, and a first draft of this section
  wrongly called it unreachable.** `warmFrozenLane` demands through
  `context_->rootComponent()` — a different accessor from the readahead's, so
  it needed its own line. It IS reachable in the hazardous state: monitor AUTO
  is "input while stopped OR recording", so a track monitored through a master
  carrying an insert has a Closure plan live with the transport STOPPED, and a
  record start with a count-in demands priming pages from exactly there. It now
  re-roots from the same stored root. **Not gated** — a case would have to
  combine a count-in, a monitored track and a master insert, and the count-in
  cases take a different input fixture.
- **The mixer-caused refusal branch**, unchanged and still unreachable from a
  script.
- **AC3.6, AC3.7, AC3.8.**

### M3c — AC3.6, AC3.7, AC3.8, and the race the gate found

**Done 2026-09-05.** M3 is complete.

#### AC3.6 — flipping linear ↔ Closure mid-play, both directions

`monitor_master_flip_midplay` inserts a master plugin **at unity** while the
transport rolls and removes it again. Unity is the whole design of the case:
`masterChainStateOf` counts INSERTS, so a unity plugin makes the shape
non-linear exactly as a 2.0× one does, but changes no level — so the output must
be **continuous and unchanged** across both flips and a gap, a step or a level
move is the defect with nothing to disentangle it from. A 2.0× master would put
a real 6 dB step at each flip and force every bound loose enough to admit it.

Two independent measurements, because a flip can fail two ways: continuity
(no run of silence longer than the 1024-frame house bound) and three energy
windows (the level is the same before, between and after).

**A FIXTURE ERROR THIS COST, worth recording because the failure looked like an
engine defect.** The first draft measured three windows against one band on
`test_sawtooth.wav` and failed two of them. That fixture **ramps** in amplitude
over its 4 s and loops, so the RMS of a window depends on where the window sits
and no fixed band is a closed form at an arbitrary position. The case moved to
`test_autosaw.wav`, which is constant amplitude, and all three windows then read
the same closed form. Nothing was wrong in the engine.

#### THE RACE THE GATE FOUND, and it was a real defect in AC3.1

The case failed its **entering-flip** assertion in **5 runs of 8**, and adding a
mid-case assertion made a run pass — which looked like the assertion mattering
until `assert-render-policy` was checked and found NOT to reset the counters. It
was a race, and the pass was luck.

Re-rooting the frozen lane stops the readahead **demanding** root pages, but it
cannot un-queue the ones already demanded. Those nodes sit in the scheduler at
priority 9 and execute on workers AFTER the re-rooting — freezing REWIRE pages,
which runs the master lane's processors, which by then are live-owned.

`retireMasterLaneNodes()` is called BETWEEN the re-rooting and taking ownership:
the re-root stops new demands, this kills the queued ones, and only then are the
processors owned. It is the same shape and the same fix as `retireClosureNodes`,
which the exclusion has always needed for exactly this reason.

**Measured: 3 of 8 before, 8 of 8 after.**

#### AC3.7 — a count-in and a record start under a Closure

`record_count_in_master_insert` is `record_count_in_primed` plus a 2.0× master
insert placed before the record start, so the live lane the count-in raises is a
Closure. Three claims, each surviving the other two being wrong: the count-in
still **primes** (`assert-priming maxPolls="1"`), the take lands at the **same
frame** as with a linear master, and **no freeze worker met a live-owned master
processor**.

**This closes the gap the previous commit named as not gated.** Reverting
`warmFrozenLane`'s re-rooting fails it **3 runs of 3**, deterministically — the
count-in's priming demand goes through a different accessor from the readahead's
and needed its own line.

#### AC3.8 — a render taken while a Closure is live

`render_while_master_closure` renders the same project twice, master insert in
place both times, and requires the bytes to be identical.

**Why the byte compare bites, and it is not render_while_armed's reason.** Under
a Closure the master lane's processors are live-owned, and the ownership guard
answers SILENCE to any renderer that is not the pump — and a render freezes
pages on workers. Without `suspendForRender`'s `endMasterClosure()`, every page
the render froze through the master would come back silent. Watched failing: the
sabotage fails **both** `assert-file-identical` and `assert-render-policy`.

A render shares no code with the monitor path, so AC3.1's re-rooting cannot
reach `RenderSession` by construction. That is the obvious worry and it is not
the real one: the hazard is OWNERSHIP.

#### The unit half: a Closure plan at widths 1 / 2 / 6, no device

`playback_test` gains the `twmonitor::pullChannels` precedent applied to the
master node: a plan whose output track is a master carrying a gain envelope and
summing one live child must deliver `child × masterGain` on **every** channel at
widths 1, 2 and 6. A master node that summed its children and applied nothing
would read 0.5 where the closed form is 0.25 — precisely the defect the M3
diagnostic found in the plan builder. Watched failing at all three widths by
removing the pump's `applyGain`.

#### Still NOT gated after M3

- **The MIXER-caused refusal branch.** No verb can set a master input level or a
  channel map, so the one shape that is still refused has no headless gate.
- **`master_closure_linear_ring` does not bite alone**, by construction.
- **A latched closure mode** — the playback capture is cumulative within one
  process.
- Real device latency and jitter, as everywhere in this subsystem.

### M4 — The master lane on screen

- **AC4.1** A row in the arranger when shown, pinned below every user lane, with
  a head carrying its fader, meter, mute and FX access (D11).
- **AC4.2** Hidden by default; `set-lane-hidden` toggles as one undo step; **Show
  system lanes** is one composite (D8).
- **AC4.3** Hidden ≠ silent: with the lane hidden and a master insert up, AC2.2's
  level assertion still holds.
- **AC4.4** **The head's fader commit is HEARD**, through the real
  `applyVolumeDb`/`applyVolume_` handler (the `automation_write_pass` shape).
  This is the assertion that bites D9's write-side defect — a head whose slider
  moves and whose action never fires.
- **AC4.5** Existing lane geometry unchanged: `assert-lane-alignment` passes with
  a visible master, and user tracks' take/automation groups are unmoved.
- **AC4.6** The master's own automation sub-lanes appear and honour the
  shown-automation set keyed by `STrack *`.
- **Gate:** new qxa `master_lane_rows`, `master_lane_hidden_still_audible`,
  `master_head_fader_heard`; `assert-track-head`; `assert-lane-alignment`;
  `action_roundtrip_test`.

#### M4 PART 1 — **the row, the flag and the verb. DONE 2026-09-05.**

**AC4.1, AC4.2 and AC4.5 are done. AC4.3, AC4.4 and AC4.6 are NOT started.**

**The row is APPENDED, not walked to.** `appendRowsFor()` walks `childLinks()`
and D2 keeps the master lane out of that list on purpose, so there is nothing to
find. `appendSystemRows()` adds it once at the end — which is also exactly what
"pinned below every user lane" means: there is no row after it to drop onto, so
the ordering needs no rule to enforce it.

**The row carries a null `link`**, deliberately. Only one thing read it (the
lane paint) and it is guarded; a system lane carries no clips to draw anyway.
The alternative — minting a synthetic `SLink` so the view has something to hold
— would put a model object into existence for the view's convenience and then
have to be kept out of every walk that enumerates children.

**Hidden is MODEL state, because AC4.2 asks for one undo step** and an undo step
is an action. The consequence is deliberate: visibility travels with the
PROJECT, not the machine, as the metronome switch does. The default is **per
role** (`laneHiddenByDefault()`), so "hidden by default" needs no minting step,
and `laneHidden` serializes only when it differs from that default — which keeps
every project file written since M1 byte-unchanged.

**THE ROW COUNT HAD TO BE INVENTED AS AN OBSERVABLE.** `assert-track-head`
cannot gate AC4.1: `describeTrackHead` builds a THROWAWAY head straight from the
model lane and never consults the arranger's rows, so it answers identically
whether the row exists or not — a case built on it would pass on the pre-M4
binary. `assert-lane-alignment` gained an exact `rows` count, and that is the
one number separating the two binaries.

**`set-lane-hidden` is REFUSED on an ordinary track**, and that is a scope guard
rather than a policy. `appendRowsFor()` does not consult the flag, so honouring
it for a user lane would change the model and nothing on screen — a verb
reporting success and doing nothing, the worst of the three options. Widening it
is one line plus a blast radius M4 does not ask for: selection, drag targets,
the reorder drop rules, and what a hidden FOLDER does to its children.

**Watched failing** — and the two halves are NOT separable by this case, which
is worth saying rather than implying: removing `appendSystemRows()` and leaving
the refresh guard un-widened each fail the SAME three `rows="4"` assertions
(#6, #10, #12), while both leave the `rows="3"` ones green.

Gate: `master_lane_rows.qxa`, plus `action_roundtrip_test`.

#### M4 PART 2 — **AC4.3, AC4.4 and AC4.6. M4 IS COMPLETE, 2026-09-05.**

**AC4.4 found what it was written to find.** `SSMVMixerControl::applyVolume_`
derives its commit address from `strackpath::pathOf( mixer, &tk_ )`, and D9's
sentinel branch is the only reason that answers anything for a system lane —
without it `pathOf()` returns `{}`, which is ALSO the address of "the root
itself", so the fader would move on screen and commit to the mixer or to
nothing. **That path became reachable for the first time in M4**, because the
head exists only once the lane has a row, and it had never been exercised.
Watched failing: removing D9's branch leaves the fader moving and the render
unchanged — `master_head_fader_heard` fails its −6 dB assertion.

The new `head-fader` verb drives the SLIDER, not `applyVolume_`, so the whole
real chain runs (`valueChanged` → `sliderToDB` → `applyVolume_` → `pathOf()` →
`set-track-volume`). Calling the handler directly would skip precisely the part
that was in doubt. It is REFUSED on a lane with no head, which is what a hidden
lane is — and the case asserts that refusal first, so the later success means
"the head exists and its fader committed" rather than "some path resolved".

**AC4.6 FOUND A SECOND, LARGER DEFECT, and the automation lane was only the
symptom.** `pruneUiState()` prunes every per-track UI-state set against
`collectTracks()`, which walked `childLinks()` only — so the master lane was
never in the "live" set and its UI state was pruned on **every row rebuild**.
Shown automation lanes were what surfaced it; the same walk also governs take
expansion and the **lane height scale**, each of which would have looked like a
separate bug. `collectTracks()` now sweeps the system-lane sentinels first, the
way `findPathRec()` does. Watched failing: reverting that sweep fails the
AC4.6 assertion while everything else stays green.

**AC4.3** asserts the level on BOTH sides of a visibility change against the
same closed form, plus a byte compare of the two renders — the stronger
statement, that showing a lane changes nothing rendered rather than nothing the
band can resolve. It would be easy to call this covered already and wrong to:
every pre-M4 master case ran with the lane hidden because there was no row to
hide it from, and none of them can say the level is the same on both sides of a
change that did not exist.

Gates: `master_lane_rows` (extended with AC4.6), `master_head_fader_heard`,
`master_lane_hidden_still_audible`.

**NOT gated in M4:** the head's METER, MUTE and FX access as pixels (AC4.1
names them; what is gated is that the head exists, sits on its lane and that its
FADER commits — `SSMVMixerControl` builds the rest from the same track either
way); the "Show system lanes" COMPOSITE of AC4.2 (there is one verb per lane and
no composite yet, and no menu item — there is no testkit verb for a context menu
anywhere in this repo); and user-lane hiding, which `set-lane-hidden` refuses
rather than half-honours.

### M5 — The policies, each refused and each announced

- **AC5.1** A clip dropped on, moved to, or placed on a system lane is REFUSED
  with a message naming the lane. The check lives in the new
  `splacements::placementLaneAt()`, and the PR **enumerates the placement callers
  converted** (D6) rather than claiming none were edited.
- **AC5.2** `arm-track`, **`set-monitor-mode`**, **`set-track-input`**,
  `remove-track`, `reparent-track`, `move-track`, `set-track-solo` and
  `set-track-midi-output` are refused on a system lane, each with its own message
  (D6, T10).
  *Correction (2026-12-08, QBX-398):* `set-track-solo` is now refused on the
  MASTER and the CONDUCTOR only (`splacements::refusesSolo()`); a SEND accepts
  it and is soloed wet (the author's convention `solo-send-is-wet-only`).
- **AC5.3** An instrument in slot 0 of a system lane's chain is refused; an
  ordinary effect is accepted.
- **AC5.4** Mute IS accepted on the master and is audible, including as a
  `self:Muted` automation lane.
- **AC5.5** Every refusal leaves the model untouched and puts nothing on the undo
  stack.
- **AC5.6** **The enumerated verb table.** Every registered track-addressed verb
  has an explicit accept/refuse row, checked by `action_roundtrip_test`, so a
  verb added later with no row fails the suite rather than silently accepting a
  system lane (the default-open-blacklist mitigation).
- **Gate:** new qxa `master_refuses_clips`, `master_refuses_arm_and_structure`,
  `master_refuses_instrument`, `master_mute_audible`; each refusal watched failing
  by removing **its own** check and confirming which assertion bites.

#### M5 as executed (2026-09-05) — four findings the design did not anticipate

1. **THE THREE STRUCTURAL REFUSALS DO NOT BITE AS BEHAVIOUR, AND SAYING SO IS
   THE GATE.** `remove-track`, `move-track` and `reparent-track` address a
   track as "its parent, plus its index in that parent". A master lane is not
   a `childLinks()` member (D2), so `$master` splits into an empty parent path
   and the index `-1`, `childAt(-1)` answers null, and all three ALREADY
   refused before this milestone — silently, by an accident of the sentinel's
   numeric value. Measured: with each explicit check deleted the case stayed
   green on `expectReject` and `assert-system-lane` alone. What the accident
   does not do is ANNOUNCE, so the gate is D6's own "a bound is ANNOUNCED,
   never silent": one `assert-log` per verb. The accident also stops holding
   the moment M6 nests a conductor lane one level down or M7 gives a send a
   name form, which is why the explicit checks stay.
2. **AC5.4 NEEDED WIRING, NOT JUST PERMISSION.** A user track's mute is
   STRUCTURAL — the summing parent nulls its plug (`SStdMixer`) or mutes its
   clip entry (a folder `STrack`). **The master lane has no summing parent**,
   so neither reacts, and `set-track-mute` on `$master` set a flag no render
   path ever read: a control that appears to work and changes nothing, i.e.
   the exact `SStdMixer::volume_` defect D6 refuses SOLO to avoid. It now
   drives `twGainStage`'s AUDIO mute, which P3a built and left unwired for
   everything but P5's `self:Muted` lane. `invalidateRenderPath()`, not
   `bumpRenderChainEpoch()` — measured: with the epoch bump alone the muted
   render came back byte-identical to the unmuted one.
3. **AC5.6's FIRST DETECTOR REPRODUCED THE HOLE IT GUARDS.** Reading
   `knownAttributes()` to decide "is this verb track-addressed" is
   default-OPEN, because that method is an optional override — so
   `set-track-solo`, `set-track-mute`, `remove-track`, `move-track`,
   `reparent-track` and `insert-plugin`, the verbs M5 is *about*, all reported
   "not track-addressed" and escaped the audit. Measured: 37 verbs detected
   that way against **80** when the question is put to `readXml()` instead —
   hand the verb an element naming `$master` and see whether it writes that
   address back. Watched: with the declarative detector restored, the table
   passes with `set-track-solo` unrowed.
4. **AC5.3's CHECK POSITION IS LOAD-BEARING.** It sits after
   `desc.isInstrument` is settled, not beside the resolve, because the refusal
   is on the FLAG: the master insert chain is the gesture M3's whole Closure
   path exists to serve. A check placed earlier refuses the effect too, and a
   refusal-only case would still pass. `master_refuses_instrument` asserts
   both halves over the same lane in one run.

**NOT gated in M5, and named rather than implied:** whether a USER track may be
reparented INTO a system lane (AC5.2 asks about the ADDRESSED object; D3 gives
the master child tracks, so a destination refusal is a design decision, not a
policy one); `group-track` / `set-edit-group` / `set-track-midi-routing` on a
system lane, which carry `NotApplicable` rows — decisions recorded, behaviour
not proved; the twenty-two read-only `assert-*` rows, which are classification
rather than assertion; and the ~1.5 ms mute ramp itself, which both
`master_mute_audible` windows deliberately sit far away from.

### M6 — Conductor lanes: the container only

- **AC6.1** A conductor lane exists as a child of the master lane, addressable as
  `$master,0` (`{-1,0}`), hidden by default, refusing clips, contributing no
  audio, round-tripping.
- **AC6.2** It carries **no tempo state of any kind** — `twTempoMap` stays the one
  authority and `set-tempo` the one write (D7), asserted by grep the way the P1
  gate asserts `bpmTempo_`'s writers.
- **AC6.3** **A gesture on a conductor row commits to the conductor lane** (T16),
  not to the mixer — the `pathOf`-descent half of D9.
- **AC6.4** Nesting changes no `getNTracks()`, no user `trackPath`, no golden.
- **Gate:** new qxa `conductor_lane_container`, `conductor_lane_addressing`; the
  AC6.2 grep; `action_roundtrip_test`; `cmp` on both goldens.

#### M6 as executed (2026-09-06) — the container cost almost nothing, and four things it exposed

**The milestone itself is small, and that is the design working.** A conductor
lane is an ORDINARY CHILD LINK of the master lane, not a second sentinel: its
address is `{-1,0}` (`$master,0`), one system step then a plain index. So it
needed no new path machinery (`resolveByPath` already walks both halves), no new
serialization (an `<SLink>` child of the master's own element, exactly like a
nested user track), no new refusal (`STrack::acceptsClips()` has been false for
every `systemRole` since M5/D6) and no new hiding rule
(`SObject::laneHiddenByDefault()` since M4/D8). The mixer gained
`conductorLane()` / `ensureConductorLane()` and nothing else.

**It contributes no audio for TWO independent reasons**, and both are recorded
because either alone would suffice and a later milestone must not lean on the
wrong one: it carries no clips and no instrument, AND the master lane's own
`twTrackMix` drives nothing at all — `wireAsMasterLane()` takes the mixer's sum
straight into the lane's plugin chain (AC2.8/D3), so a CHILD of the master lane
is summed by a component that reaches no output.

Four things the design did not anticipate, each found by measuring:

1. **`systemRowsOutOfDate()` KNEW ONLY ABOUT THE MASTER LANE**, which is the
   exact defect M4's own comment describes one level up: a `set-lane-hidden` on
   a conductor lane changed the model, the staleness test answered false, the
   rows were never rebuilt, and the lane appeared only after an unrelated edit
   forced one. Measured as a row count of **2 where 3 was due**. It now compares
   the WANTED system lanes against `rows_` intersected with the whole master
   SUBTREE — and the obvious spelling (intersect with *wanted*) is wrong in one
   direction: with nothing wanted the intersection is empty whether a stale row
   is there or not, so hiding the master again left its row on screen. Measured
   as **4 where 3 was due**, on `master_lane_rows`' own undo step.
2. **`appendRowsFor()` DID NOT CONSULT `laneHidden()`**, so a conductor lane
   could never be hidden. It does now, which is D8's "hiding is ONE mechanism"
   read properly: the call is a no-op for every user lane (their default is
   false, and `set-lane-hidden` refuses them outright). `master_lane_rows`'
   header stated the opposite as the REASON for that refusal and has been
   corrected in place — the refusal stands on its other, real argument.
3. **`assert-system-lane`'s `hidden=` read the WRONG FLAG.** `SObject::isHidden()`
   is a plain field the master lane's constructor sets and that nothing else in
   the app consults — every other `isHidden()` in the tree is `QWidget`'s.
   `laneHidden()` is what the row walk asks. A conductor lane is hidden by that
   DEFAULT and sets no flag, so the verb reported it visible while the arranger
   drew no row for it. The verb now asks what the view asks.
4. **AC6.3's DISCRIMINATING ASSERTION IS NOT THE OBVIOUS ONE.** Deleting
   `findPathRec`'s system-lane descent makes `pathOf` answer `{}` for a
   conductor lane, and the head's fader then commits to the wrong object — but
   the conductor's OWN `volumeDb="-6"` check keeps PASSING, because the head
   control writes the value into the track it was built for whatever address it
   subsequently commits to. What catches it is the "and nowhere else" pair:
   `assert-track-volume` on `$master` reads **-5.93336 dB** where 0 was due. A
   case asserting only "the target moved" would have gone green over the whole
   defect.

**AC6.2 is a SCRIPT, not a documented grep.** `tools/check_tempo_authority.py`
enforces both halves — no tempo MEMBER on the track or mixer slices, and the
`setBPMTempo` / `bpmTempo_` writers confined to three files — because a
documented grep nobody runs rots, and D7's whole point is that the conductor's
content must never become a second tempo store. Its first member pattern was
anchored at a word boundary and **`conductorTempo_`, the single most likely name
for the field it exists to forbid, sailed straight past it**; watched failing on
exactly that member, plus `laneUsPerQuarter_` and `timeSigNumerator_`, while a
`twTempoMap *cachedTempoMap_` handle is correctly exempt — a reference to the
one authority is what D7 asks for, not a second store.

**NOT gated in M6, and named rather than implied:** the conductor lane's CONTENT
in every sense — it has none, by design, and a tempo lane needs a curve model
for ramps and is a proposal of its own; a SECOND conductor lane, or a conductor
lane nested inside a conductor lane (`conductorLane()` returns the first by
role, and nothing creates a second); what a conductor row LOOKS like (no pixel
gate, and its head is `SSMVMixerControl` unchanged); a `set-tempo` issued
through the conductor lane rather than the project (there is no such path, which
is the point); and a project written before M6 whose master lane was adopted
from the file — `ensureConductorLane()` mints one there and the load path is
gated, but no committed fixture is old enough to exercise the adoption branch
specifically.

### M7 — Send lanes: shape only, routing explicitly NOT built

- **AC7.1** A send lane can be created by verb, is named, carries a plugin chain
  and a gain stage, sums into the master, hides and shows, refuses clips, and
  round-trips.
- **AC7.2** Addressable as `$send:<name>`; the five plugin verbs reach it
  unchanged (D9).
- **AC7.3** **Nothing feeds it**: with no source it contributes silence and both
  goldens are byte-identical. The milestone asserts the absence of routing rather
  than implying its presence.
- **AC7.4** **The send survives a `reconnectTracksToMixer` pass** (T3, D10): the
  gate toggles a solo or an arm — which forces a full rewire — **before**
  rendering. Without that step this gate goes green over the clobbering defect.
- **AC7.5** Two send lanes coexist; a name collision is refused.
- **Gate:** new qxa `send_lane_shape`, `send_lane_survives_rewire`; `cmp` on both
  goldens; `action_roundtrip_test`.
- **Splittable.** If M7 becomes its own proposal, M0-M6 stand alone.

#### M7 as executed (2026-09-06) — five findings, and AC7.4's warning was right

**AC7.4's premise held exactly.** Measured, not argued: with the send wiring
removed from `reconnectTracksToMixer` (an empty send list, which reproduces the
pre-M7 pass token for token), **`send_lane_shape` PASSES and only
`send_lane_survives_rewire` fails**, on 8 `assert-master-inputs` assertions.
D10 predicted that the obvious gate goes green over the clobbering defect, and
it does. The pass is now the thing that wires the sends — the input count is
`nTracks + sends.size()` and the sends fill the reserved trailing inputs in the
same loop — so the wiring is idempotent under repetition, which is what
"survives a rewire" means.

1. **NO AUDIO ASSERTION ANYWHERE CAN SEE A CLOBBERED SEND**, because AC7.3 says
   a correctly wired one contributes silence too. That is the missing-sample
   placeholder's shape again — a dropped clip and a placeholder are equally
   silent — and it is why M7 needed a new verb, `assert-master-inputs`, which
   reads the live `twMixer`'s input count and levels. Its first draft included
   `tw/mix` from `app/testkit` and `tools/check_layering.py` refused it; the
   numbers are now published by `SStdMixer` itself, the same boundary that made
   `SPluginSlot::paramRows()` exist for `app/timeline`.
2. **UNITY IS NOT A LEVELLING DETAIL.** `twlive::checkMasterShape` walks
   `getNInputs()` and refuses the LINEAR master split on ANY non-unity input
   (D4a rule 2), so a send wired at −3 dB does not merely sound wrong: it drops
   live monitoring into the Closure path for every armed track in the project.
   Watched, and the log line is verbatim: `[LIVE] the master is not a unity sum
   with an identity map (a master input level is not unity); live monitoring is
   off`. The send's own level is its `twGainStage`, exactly as a track's is.
3. **WHERE THAT `assert-log` GOES IS ITSELF A MEASUREMENT, and two of the three
   plausible placements are VACUOUS.** The live plan is built — and refused —
   at **`set-monitor-mode`**, not at the arm and not at the transport edge,
   because the live set is `{armed && monitorEffective} ∪ {monitor == on}` and
   monitor "on" alone puts a track in it. Placed after `arm-track` or after
   `toggle-playback` the pair reported "OK — 0 records" over a live refusal
   (the window was literally `log records 6 .. 6`, empty). All three were tried
   under the sabotage; only the first bites. Same vacuous shape
   `master_insert_while_monitoring`'s first draft had. **Correction, 2026-11-01
   (QBX-260):** the measurement stands but the action it names MOVED. With the
   second term gone from the default live set, the plan is built at the
   **arm**, so `send_lane_survives_rewire`'s pair was relocated there -- it had
   become one of the vacuous placements this paragraph warns about, and being
   absent-shaped (`maxCount="0"`) it went on passing while gating nothing.
   The lesson generalises: a placement measured against a rule is invalidated
   by a change to that rule, silently, in exactly the cases that assert an
   absence.
4. **`$send:<name>` NEEDED THE DECISION M1 DEFERRED HERE.** `parseQualified`
   splits a spec on its first ':', so `$send:Reverb` parsed as the ROOT
   `$send` plus the path `Reverb`. The rule chosen is one condition — text
   before the first colon that begins with `$` is part of the PATH, not a root
   name — and `SProject::registerArrangement` now REFUSES a name beginning with
   `$`, so the reservation is enforced rather than assumed. A qualified send
   still splits on the first colon and still works: `Drums:$send:Reverb`.
   The NAME is an **input** spelling only: it maps to a sentinel only against a
   particular root, and `stringToPath` is pure (it is called from `readXml`,
   where there is no project), so it fails CLOSED there and is resolved by the
   new `splacements::laneBySpec`. `pathToString` keeps writing the index form.
5. **WHICH VERBS UNDERSTAND THE NAME IS A BOUNDARY, drawn deliberately.**
   `laneBySpec` is reached by the five plugin verbs — which is what AC7.2 asks,
   and three of them for free through the shared `spluginaction::chainFor` —
   and by `assert-system-lane`. Every other verb takes the INDEX form, which
   has always worked. Widening it is a per-verb edit and the same default-open
   hazard AC5.6 exists to police, so it is left to whoever needs it. It fails
   closed: an unresolved `$send:` token becomes `SPATH_INVALID` and the verb
   refuses.

**NOT built, and this is the milestone's whole point rather than a gap:** the
send TAP (a per-track, per-destination auxiliary output with a level and a
pre/post-fader choice — a new model object, verbs and an invalidation edge),
feedback prevention for A → B → A (the scheduler's dependency counting will
deadlock or spin on a cycle rather than fail cleanly), and latency compensation
across a send. D10 sizes that at "at least the size of this proposal".
*(Correction, QBX-369, 2026-12-09: the tap and the cycle refusal were built by
proposal 47. PDC across a send is proposal 60 (`60_PLUGIN_DELAY_COMPENSATION.md`), D5,
built by its M5, QBX-410, 2026-12-11.)*

**NOT gated, additionally:** SOLO's interaction with a send lane —
`ssolo::anySoloInTree` walks `childLinks()`, which a send is deliberately not
in, so a send is invisible to solo; moot while nothing can feed one, and it
belongs to the routing milestone. *(Correction, 2026-12-08, QBX-398: solo on
a send is now ACCEPTED and gated — the solo rule counts a root's send lanes,
a soloed send is heard WET with its sources still feeding it, and
`solo_send_wet`, `solo_send_wet_folder` and `solo_send_wet_arrangements` pin
it in both scopes. See main/model CONTRACT, "solo's scope", item 5.)* Removing a send from the MIDDLE is
refused outright (the sentinel is the address). And nothing pixel-level: a send
lane's row is `SSMVMixerControl` unchanged.

#### M7 follow-up (2026-09-06) — the remove/undo now preserves object identity

M7 shipped `remove-send-lane` with `add-send-lane` as its inverse, which
re-created the lane BY NAME: a removed send came back **EMPTY** on Ctrl-Z,
losing its inserts, their state and its fader. It was named in the list above on
the argument that nothing can hear a send's chain yet — **and that argument is
about the AUDIO, not about the user's work.** Losing a configured chain to a
plain undo is data loss whether or not it was audible. Fixed by the
`SRemoveTrackAction` idiom, unchanged: `apply()` pins the lane with a reference
held on the FORWARD action object (which the undo command reuses, so the pin
survives redo) and the new `SRestoreSendLaneAction` re-adopts THAT object. The
pin is taken BEFORE `detachSendLane()` deletes the mixer's own `SLink`, so the
refcount never touches zero.

**THE PIN COULD NOT BE GATED AT ALL, AND FINDING THAT OUT IS THE SUBSTANCE OF
THIS FOLLOW-UP.** Deleting the `addRef()` and re-running changed **nothing**:
the case passed. `SObject::removeRef()` answers a refcount reaching zero with
`deleteLater()`, and the action runner's `processEvents()` does **not** deliver
`QEvent::DeferredDelete` at loop level 0 — the same fact
`smaragdOrderlyShutdown()` already works around by draining them by hand before
`std::exit()`. So the unpinned lane lingered for the whole scripted run and the
undo appeared to work for a reason it did not have, while in the real app, with
a live event loop, that lane is freed between the removal and the undo and the
restore reads freed memory. A headless suite simply could not see the
difference.

Closed by a new verb, `drain-pending-deletes`, which makes the deletion happen
where a case can observe it. With it in place the same sabotage **SEGFAULTS**,
which is a legitimate gate outcome here (CTest judges by exit code, exactly as
`plugin_native_editor_teardown_safe` already relies on). Use the verb only
where a case's claim is about an object's LIFETIME; production pumps its own
event loop and needs nothing.

`SRestoreSendLaneAction` is deliberately **NOT REGISTERED**, as
`SRestoreTrackAction` is not: it holds a POINTER to the action that pins the
lane, there is no pinned object in a file, and its `readXml()` therefore
refuses. `action_roundtrip_test` caught the first draft's registration
immediately — "Failed to deserialize action from XML" — which is that audit
working.

Gate: `send_lane_remove_undo`, watched failing under two DISJOINT sabotages —
the pre-fix inverse (5 assertions: the fader, the chain, and the slot's bypass
state through both undo round trips) and the missing pin (a SegFault). Three
signals rather than one, because each is wrong differently on a re-created
lane: a fresh lane is at 0 dB, has 0 inserts, and its insert is not bypassed —
and the slot STATE is the one that proves object identity rather than "something
of the right shape was rebuilt".

**Still NOT gated:** restoring a send lane that was removed from the MIDDLE
(refused outright, so unreachable), and a restore whose lane index would have
to be remembered — `adoptSendLane()` appends, which IS the original index only
because the removal accepts the last lane alone. If that restriction is ever
lifted, the restore has to learn an index and this case will not notice.

### M8 — Contracts, docs, and the CLAUDE.md section

- **AC8.1** `main/objects/mixer/CONTRACT.md` gains the ownership, lifecycle and
  epoch-extension invariants (D2, D3a, D13, T7, T8, T15);
  `main/objects/track/CONTRACT.md` the system-role and policy invariants (D6);
  `main/model/CONTRACT.md` the sentinel addressing (D9);
  `main/timeline/CONTRACT.md` the pinned-row and hidden≠silent invariants;
  `main/shell/CONTRACT.md` **inv. 18a is rewritten** — it currently names this
  proposal as the thing that lands there.
- **AC8.2** `docs/ACTIONS.md` gains `set-lane-hidden`, `create-send-lane`, the
  `$master` / `$send:` spellings, and every refusal above documented as a
  refusal.
- **AC8.3** `CLAUDE.md` gains a section in the house style — the "read this
  before touching X, the obvious design is wrong" table — whose first row is
  D4a/T1: *the shape check cannot see a master chain.*
- **AC8.4** The PR body says what was gated **and what was not**, names every
  unreproduced flake, and reports measured registered/run/skipped counts rather
  than quoting any figure from `CLAUDE.md`.
- **Gate:** documentation review; `docs/ACTIONS.md` rows verified against the
  registered verbs by `action_roundtrip_test`.

#### M8 as executed (2026-09-06)

**AC8.1** — the contracts were written AS EACH MILESTONE LANDED rather than
here, which is why this milestone is small; what M8 found missing was
`main/timeline/CONTRACT.md` (inv. 57-62: the pinned rows, the null link, the
one hiding mechanism, hidden-is-never-audio, the `systemRowsOutOfDate` subtree
rule and the `pathOf` gesture rule) and `main/objects/mixer/CONTRACT.md`
inv. 16-19 (the conductor lane, the send lanes' wiring inside the rewire pass,
the mute/solo asymmetry, the removal pin). `main/shell/CONTRACT.md` inv. 18a
was already rewritten in M3 and needed nothing.

**AC8.2** — `docs/ACTIONS.md` gains an ADDRESSING section (the four spellings,
which verbs resolve `$send:<name>` and why the rest do not, and the
fail-closed rule) plus the accept/refuse table.

**AC8.3** — `CLAUDE.md` gains the section, headed by D4a/T1 as this AC asks.
It is organised around SIX "the obvious design is wrong" rows and, separately,
**three gate-shaped lessons that have nothing to do with system lanes** — two
of which silently produce a GREEN gate over a live defect, and are therefore
the part most worth carrying forward:

1. a refusal that already happens BY ACCIDENT is not gated by asserting the
   refusal (the three structural verbs: with each explicit check deleted, zero
   assertions moved);
2. `assert-log`'s window opens at the PRECEDING action, and one action too late
   reads "OK - 0 records" over a live failure (measured: an empty window,
   `log records 6 .. 6`, while the refusal sat one action behind);
3. `processEvents()` never delivers `QEvent::DeferredDelete`, so a
   `--test-case` run cannot see an object's LIFETIME (deleting a pin changed
   NOTHING; with the new `drain-pending-deletes` the same sabotage SEGFAULTS).

**AC8.4** — the PR body was kept current across M5-M8 and reports measured
counts.

**NOT done in M8:** nothing was re-gated. M8 is documentation, so its only
mechanical check is `action_roundtrip_test` (which verifies the verb rows
against the registry) and the four pre-commit checkers. No claim in the new
prose is asserted by a test that did not already exist — the measurements it
quotes were taken in M5-M7 and are cited there.

---

## What this proposal will NOT gate

- **Real device latency and jitter** under a Closure-mode live lane. Every
  proposal-21 measurement is against the capture backend and so is this one.
- **ASIO and WASAPI under load** with a master insert up. The `-j` gate's
  wall-clock caveats apply (`twlog_test`, `qxa.log_dock_scale`,
  `monitor_latency`): confirm the box is idle before reading a timing failure as
  a regression.
- **Sends** — nothing can feed a send lane (D10, AC7.3). Feedback cycles,
  pre/post-fader taps and send-path latency are out of scope. *(Correction,
  QBX-410, 2026-12-11: send-path latency is compensated since proposal 60
  M5, gate `latency_send_lane`; the taps and the cycle refusal are 47's.)*
- **Tempo, time-signature and marker content** (D7, AC6.2).
- **Plugin delay compensation** on the master (proposal 37 P9). A
  latency-reporting master insert is heard late by exactly its reported amount.
  *(Correction, QBX-369, 2026-12-09: in scope now, as proposal 60
  (`60_PLUGIN_DELAY_COMPENSATION.md`). A master insert's latency is on every
  path, so it is compensated where the root's output is read (60 §3.3), not
  at a sum.)*
- **Pixel aesthetics** of the master head and row — a geometry relation and a
  luminance relation, never a palette.
- **The Show-system-lanes MENU ITEM.** There is no testkit verb for a context
  menu anywhere in this repo, so what is gated is the VERB it submits and the
  predicate its enabled state reads. The wiring is hand-verified.
- **An older build's round trip** (T8). The defensive *load* rule is gated; the
  old build itself is not — there is no second build in the gate.
- **A master lane inside a nested arrangement asset.** Arrangements can be
  windowed as assets (proposal 09); D3's topology answers what a placed
  arrangement's master does, and **no case exercises it.**
- **More than one arrangement's master lanes at once.** The design is per-root
  throughout; nothing measures two.

---

## Sub-agent assignment

**M3 must not be delegated without the reading list at the top**, and neither
must **M2's AC2.7**: those two are the only places where the failure mode is
audibly wrong output rather than a refused verb, and D4b's ownership question has
to be *decided* before code is written. **M1 is larger than it looks** — it
carries D9's addressing audit and D13's lifecycle work, either of which could be
its own branch. M0 and M8 are mechanical. M5 parallelises well once M0 has
landed, because its ACs are independent refusals.
