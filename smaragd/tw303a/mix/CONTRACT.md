# tw/mix — CONTRACT

Purpose: arrangement composition — twTrackMix (clips on a timeline, THE
consumer of the clip model), twMixer (bus summing), twGainStage (the track
fader), twRewire (fan-out).

Public headers: twtrackmix.h, twmixer.h, twgainstage.h, twrewire.h,
twpanlaw.h.

Depends on: tw/core, tw/pages, tw/graph. Forbidden: tw/sources (the mixer
sees only components via twView), app headers.

Invariants (normative detail in CLIP_MODEL.md and POSITION_DOMAINS.md):
1. ClipEntry identity is the opaque caller key (the app passes the SLink*);
   NEVER match clips by component pointer.
2. twTrackMix hands clips CLIP-RELATIVE positions; twView's MapPosFn does
   the domain translation.
3. freezePage_nolock clamps mixed child pages to the clip end
   (framesToMix = min(validFrames, clipEnd - mixStart)) — frozen pages carry
   full pages of material.
4. clip.previousPage chains per-clip DSP state across track pages.
5. seekTo_nolock seeks ALL clips (not just nearby ones) so no stale cursors
   survive a jump.
6. freezePage CLAMPS the requested length to twOutputPage::FRAME_CAPACITY.
   Unlike the base twComponent::freezePage_nolock — which ignores inputLength
   and always renders a full page — twTrackMix takes it at face value for both
   the page fill and the endPos of the clip-overlap walk, so an over-long
   length is a buffer overrun AND drags every clip in the track into one
   page's mix. Callers do size it from content: SCut::buildCapture_ passes the
   whole remaining capture length. inputLength == 0 means "no input data
   supplied" (RenderSession pulls the graph root that way), never "render
   nothing" — it maps to a full page.

7. ALL THREE COMPONENTS ARE N CHANNELS WIDE, AND N IS setChannels()'s
   (proposal 36 B4). A track is ONE twTrackMix and the master ONE twMixer; the
   N-parallel-width-1 arrangement they replaced is gone, and with it the idea
   that a "bus" and a "channel" are the same thing.
   - twTrackMix::freezePage allocates its OWN page and therefore BYPASSES the
     width wiring in twComponent::freezePage — it must pass getOutputChannels()
     by hand (§7 trap 19). Its clip mix is a LOOP over the page's channels, one
     IOVector per channel, and the SOURCE channel is twPageClampChannel'd: a
     clip's page carries the width of ITS source, so a mono file plays on every
     channel (§4.4). That clamp is exactly what the retired N-mixer arrangement
     achieved by rendering the same channel-0 page into each bus.
   - twMixer's INPUTS are tracks and its CHANNELS are channels. renderPageWide()
     accumulates `out[c] += src[clamp(c)] * factor` over the inputs in ASCENDING
     index order into a zeroed buffer — the same order and precision as the
     readStreamingData path it replaces, which is what keeps channel 0
     byte-identical while the graph widens underneath it.
   - twRewire is the channel-mapping component (`setChannelMap`): output channel
     c is input channel map[c], identity by default, clamped against the page in
     hand. A WIDE rewire is SINGLE-PLUG — that is the collapse — while the
     N-plug patch bay is untouched at width 1.
   - setChannels() bumps the content epoch. That is not what makes a runtime
     width change safe (§4.5 already reads an old-width page as a miss); it is
     what makes it converge instead of serving silence until some other edit
     invalidates.

8. TWGAINSTAGE IS THE TRACK FADER, AND IT IS POST-FX (proposal 37 P3a / D5).
   A track's chain is `twTrackMix -> twPluginChain -> twGainStage -> twRewire`,
   so the scalar is applied AFTER the inserts and BEFORE the track's root. The
   fader used to be `twTrackMix::trackGainDb_`, i.e. PRE-FX; that setter is now
   a NO-OP kept only until P5 deletes it and the field together, and the
   `factor != 1.0` guards it fed can therefore never fire.
   - The move is not observable to a LINEAR insert (a gain and a fader commute),
     which is why it is gated by a CLIPPER rather than by a byte compare:
     qxa.fader_post_fx case (b). Case (a) pins what must NOT change.
   - It implements BOTH render paths: renderPageWide() (the authoritative wide
     render, one upstream page in one pass, inv. 7's rule) and calcOutputTo(),
     which is both the legacy streaming pull and — through the base
     renderFrames() — the width-1 render. `page x gain`, nothing else.
   - CLASS INFINITY, PURE: a frame's output is a function of that frame's input,
     the scalar, and the frame's POSITION (the mute ramp's only state is an
     anchor). So reset() is empty and range invalidation over it is EXACT.
   - AT 0 dB, UNMUTED, IT DOES NO ARITHMETIC AT ALL — the render is a copy. That
     is what makes the committed golden corpus byte-identical across the move by
     construction rather than by luck (no golden combines a non-unity fader with
     a plugin; every `volume=` in tests/goldens/mc_{mono,stereo}.qxp is '0').
   - THE FADER'S EPOCH IS NOW THE ONE THE REWIRE'S PRODUCER CARRIES, which
     retires proposal 34's "the legacy pull does not observe a gain change made
     after a position was first frozen" caveat: setGainDb() bumps exactly the
     epoch twStreamingLatch::copyData gates the rewire's cached input page on.
     Gate: qxa.meter_gain_after_probe.
   - MUTE HERE IS THE AUDIO MUTE, ramped over ~1.5 ms from an anchor position,
     and P5's `self:Muted` automation lane is what will drive it. The mute
     BUTTON and the solo rules stay STRUCTURAL — the parent nulls the child's
     input plug (twMixer) or skips its clip entry (twTrackMix) — because mute is
     a property of the summing CHANNEL, never of a track's own output. Nothing
     in the app calls setMuted() yet.

Threading: clips_ mutations (insert/update/remove) are UI-thread under the
component mutex; render paths hold the same mutex during page assembly.
twGainStage guards its three parameters with a private mutex and snapshots them
ONCE per page into a local (THREADING rule 2), never re-reading mid-render.

How to test: `ctest -R mix_test` (clip windows, MapPosFn, clamp, key-based
update/remove against a scripted component — mix/tests/);
qxa.render_split_slip_offset and qxa.render_sawtooth_multiple_clips
end-to-end; for invariant 7, qxa.mc_track_width (distinct channels at the track
root, and the master equalling the per-channel sum of its tracks),
qxa.mc_width_change (2 -> 8 -> 2) and qxa.mc_legacy_pull_wide (the same with no
scheduler at all). For invariant 8, the twGainStage block of `mix_test`
(bit-exact unity, the exact scaled product, epoch staling, the mute ramp's
position-determinism, the width-1 path) plus qxa.fader_post_fx and
qxa.meter_gain_after_probe end-to-end. For the pan law, `ctest -R panlaw_test`
(proposal 49 AC0.1: centre bit-exact, far side exactly 0.0 at +-1, the cos
sweep, mirror, near side at unity, monotone over the 201 control ticks).

Known debt: calcOutputTo allocates buffers per block. twTrackMix::setTrackGain
and trackGainDb_ are dead weight until proposal 37 P5 removes them.
twGainStage's mute ramp is implemented and unit-tested but UNWIRED — P5's
`self:Muted` lane is its caller. CLIP pan is audible since proposal 49 M1 and
TRACK pan since M2 — see below. `self:Pan` automation is M3.

**THE PAN LAW, `twpanlaw.h` (proposal 49 D1, M0).** One pure function,
`twPanLaw(p)`, and every stage that pans must call it rather than spell its own:
a centre-unity equal-power BALANCE — `p == 0` is `{1, 1}` with no arithmetic,
`p > 0` holds the right side at 1 and takes the left along `cos(p·π/2)`,
mirrored for `p < 0`, and the far side is EXACTLY 0.0 at `|p| >= 1`. NaN is
centre and out-of-range values are hard pan, so no input yields a gain above
1 or a NaN. It is defined for width 2 ONLY and does not know the width: a
caller at any other width must not call it (D1 — transparent there, and the
verbs refuse a non-zero value). A caller must also keep D5's byte identity by
not multiplying at all when pan is 0, rather than multiplying by the law's
1.0.

**CLIP PAN IN THE CLIP LOOP (proposal 49 D2, M1).** `ClipEntry::pan`, pushed by
`STrack::refreshClipGainCurves()` (and `SLaneFragment`'s twin) from the same
window as `gainScalar`, is a FOURTH factor in the clip loop's per-frame
product — the only PER-CHANNEL one. Three rules, each paid for by a trap:
- It applies at an OUTPUT width of exactly 2. At any other width the entry is
  mixed as if centred and the law is not called (D1).
- A non-zero pan JOINS `hasGain`, so a panned clip at 0 dB with no curve and
  no fade still takes the scaling branch (T7); a centred clip does NOT, so its
  mix stays the straight copy (D5), and the goldens are byte-identical by
  construction.
- The factor is indexed by the OUTPUT channel `c`, never by `srcCh`, which is
  clamped: a mono clip has `srcCh == 0` for every `c`, and indexing by it
  would give both channels the left gain and silence a hard-right mono clip
  (T8).
It is PRE-FX, pre-fader and ahead of both send taps, so a clip's position
survives into the insert chain and every send.
Gates: `qxa.clip_pan_audible`, `qxa.clip_pan_wrapped_take`,
`qxa.clip_pan_folded_take`, `qxa.clip_pan_width_refused` and the licensed
sections 3-4 of `qxa.clip_volume_pan`.

## Automation (proposal 37 P5, design D5 / §4.5)

**`twGainStage` is THE fader, and since P5 it is also where a `self:Volume` and
a `self:Muted` automation lane are consumed.** `twTrackMix::setTrackGain()` and
`trackGainDb_` are **DELETED** — P3a forced them to 0 dB, P5 removed them, and
nothing in `twTrackMix` scales its own output any more. That is what makes a
track's frozen page its MATERIAL rather than its mix level, which in turn is why
an asset window over a faded track captures the unfaded audio.

19. **A CURVE IS A SNAPSHOT, SWAPPED, NEVER EDITED.**
    `setVolumeCurve(curve, absolute)` / `setMuteCurve(curve)` store a
    `shared_ptr<const twAutomationCurve>` under `paramMutex_`; `envelope()`
    reads each ONCE per page into a local (THREADING rule 2), so a page already
    being frozen finishes against the table it started with and a page frozen
    after the swap uses the new one. A swap bumps the content epoch, because the
    old curve is baked into every page already published.

20. **A NULL CURVE IS THE SCALAR PATH, and at 0 dB unmuted it is a PURE COPY
    with no arithmetic at all.** That is not an optimisation, it is the reason
    proposal 36's committed golden corpus is byte-identical across P5 by
    construction: no golden carries a lane, so no golden's samples are touched.
    `isFlat()` keeps the same property over the flat stretches of a STEP lane.
    **Since proposal 49 M2 the factor is PER CHANNEL** and the pure-copy test
    is asked of the channel's own factor (T10): a panned track's near side is
    still a pure copy, its far side is scaled, and a track at 0 dB with a
    non-zero pan never takes the copy path on the side that must fall. A
    A CONSTANT pan cannot break flatness; **a pan CURVE can, and since M3
    `isFlat()` carries the pan term** (T11). Without it a ramping pan over a
    0 dB unmuted stretch would report flat and take the pure-copy path, and the
    pan would be silently inaudible over exactly the pages it was drawn on.

20a. **TRACK PAN LIVES IN twGainStage, and `factorAt` / `applyGain` take a
    REQUIRED output channel AND page width** (proposal 49 D2, M2, trap T5).
    `Envelope::pan` is snapshotted with the fader; the law applies at a width of
    exactly 2 and only to channels 0 and 1. Neither argument has a default, on
    purpose: an optional channel defaulting to 0 would have let the live pump
    compile unchanged and scale BOTH channels with channel 0's gain, and an
    unchecked width would pan channels 0/1 of a 6-channel page. The legacy
    mono pull (`calcOutputTo`) asks as channel 0 of its own width. Post-FX and
    post-fader, so the PRE-fader send tap (the stage's input) is pre-pan and
    the POST-fader tap is post-pan. Gates: `qxa.track_pan_audible`,
    `qxa.track_pan_post_fx` (through `tw.test.clap.stereoskew`, whose cross
    term makes the two orders differ by 3x), `qxa.send_pan_taps`,
    `qxa.monitor_pan_live`; and for the CURVE, `qxa.automation_pan_ramp`,
    `qxa.automation_pan_trim_read` and `qxa.automation_pan_stereo`.

20b. **A `self:Pan` CURVE IS INTERPOLATED IN THE PAN VALUE, AND THE LAW IS
    APPLIED TO THE RESULT** (proposal 49 D3, M3). `Envelope::panCu` /
    `panAbsolute` sit beside `gainCu` / `absolute`, and `factorAt` evaluates the
    curve, folds Trim, clamps ONCE to [-1, 1], and only then calls `twPanLaw`.
    Interpolating the two GAINS instead would be a SECOND implementation of the
    law: it agrees at the endpoints and nowhere between them, which is what
    makes a closed form the only honest gate (`qxa.automation_pan_ramp` reads
    0.208924 over the second the gain-interpolated reading would put at 0.196).
    The domain is the control's own [-1, 1] (D4), not a gain and not a
    percentage, so a lane and the knob speak one number.

20c. **TRIM SUMS IN THE PAN DOMAIN AND CLAMPS ONCE; READ REPLACES.** The dB
    fader's rule (inv. 21) read in pan units: Trim is `clamp(pan + curve(pos))`,
    Read/Touch/Latch/Write is `clamp(curve(pos))` with the stored pan not
    consulted at all. A sum is the pan analogue of the dB product because the
    law is monotone in `p`, not because the units multiply.
    **THE CLAMP ITSELF IS NOT GATED AND CANNOT BE**, which the M3 sabotage
    pass established rather than assumed: `twPanLaw` saturates at `|p| >= 1`
    by construction (D1), so a clamped 1.0 and an unclamped 1.25 produce the
    identical pair of gains and deleting the clamp fails nothing in the suite.
    It is kept because D3 specifies it and because a law that stopped
    saturating would need it — recorded here so nobody reads the passing
    `qxa.automation_pan_trim_read` as covering it. What that case DOES gate
    is that Trim sums at all.

21. **TRIM SUMS IN dB; READ REPLACES.** `absolute == false` (Trim, the default —
    design §11 decision 3) evaluates `10^((gainDb + curve(pos))/20)`: a dB sum is
    a gain product, which is exactly "static value × curve". `absolute == true`
    (Read/Touch/Latch/Write) ignores the stored fader. The lane's VALUE DOMAIN is
    the fader's own dB (`app/timeline/sfadercurve.h`), and a `Linear` segment
    interpolates linearly IN dB — the design's "dB-linear in fader space" read as
    "linear in dB, in the fader's space", which is the only reading available to
    a module that may not include an app header.

22. **A MUTE LANE RAMPS AT EVERY TRANSITION, and it holds AUDIBLE before its
    first breakpoint.** `muteFactorFromCurve()` finds the last breakpoint at or
    below the position and ramps from the previous state over
    `muteRampFrames()` (~1.5 ms) starting AT that breakpoint — position-
    deterministic, so a page rendered out of order, twice, or on another thread
    produces the same samples and the component stays class infinity. Before the
    first breakpoint the answer is 1.0 (audible): "muted from frame 0" is what
    the STRUCTURAL mute says, and a lane drawn to mute a track at 1 s must not
    silence everything before it. The lane wins over `setMuted()`'s one-shot
    anchor, which remains for the button.

23. **THE PER-CLIP GAIN ENVELOPE (`cut:Gain`) IS APPLIED TO THE CHILD'S PAGE
    BEFORE `mixFrom`** — the "per-clip gain is not modeled" debt this file has
    carried since proposal 15. `ClipEntry::gainCurve` is a linear amplitude
    factor in CLIP-RELATIVE frames, swapped under `mutex()` by
    `setClipGainCurve(key, curve)` and read once per clip per page into a local.
    Output frame `destOffset + i` always corresponds to child frame
    `childPos + i` (both branches of the pair `freezePage_nolock` computes), so
    evaluating the curve at `childPos + i` makes it trim, slip and loop with the
    clip for free. It scales into a member SCRATCH buffer, never through
    `childPage`: that page is handed straight back as `clip.previousPage` (the
    child's DSP-state predecessor) and may be a page the child itself cached, so
    writing through it would corrupt both. The entry's `previousPage` is
    deliberately NOT dropped on a curve change — the envelope changes what is
    SUMMED, never the child's own state.

24. **THE FADER'S ARITHMETIC IS PUBLIC, AND IT IS THE ONLY COPY** (proposal 21
    L1a). `twGainStage::Envelope`, `envelope()`, `factorAt()`, `isFlat()` and
    `applyGain()` are public because the live pump applies a track's fader to a
    block it rendered itself, outside the frozen-page machinery, and it must be
    THE SAME arithmetic over THE SAME snapshot — otherwise an armed track's
    fader would differ from the frozen one it hands back to at disarm. Nothing
    else about the class is public, and the functions stay pure in position.

25. **THE MASTER IS A UNITY SUM WITH AN IDENTITY MAP, AND THAT IS A CHECKED
    PRECONDITION, NOT AN ASSUMPTION** (proposal 21 design D3). The live lane's
    "root(unarmed) + ring" split is legal only while

        master(unarmed ∪ live) == master(unarmed) + master(live)

    holds sample for sample, which needs `twMixer` summing at unity into a
    `twRewire` whose channel map is the identity, both at the project's width.
    `twlive::checkMasterShape(mixer, root, width)` (tw/playback) answers it over
    the two components; anything else — an insert, a non-unity input level, a
    re-map, a width disagreement — selects CLOSURE mode, in which the pump
    renders the master itself and the RT pops the ring only. `twMixer::
    inputLevel()` exists for exactly this check: a precondition that could not
    read the levels back would have to be assumed.

## twCompColumn — a take column that renders its comp map

Proposal 43 N2. `twTrackMix` resolves a clip's component ONCE PER PAGE, and a
page is 65536 frames — 1.37 s at 48 kHz. A comp boundary lands on a WORD,
~200 ms, so per-page resolution is two to seven times too coarse: **the map
cannot be honoured at the clip.** `twCompColumn` honours it one level below,
region by region, and nothing above it changes — the mix keeps resolving one
component per clip per page and `resolveClip`'s contract is untouched.

The rejected alternative was segmenting the clip inside `twTrackMix`. It would
have made `clip.previousPage` — the per-clip DSP-state predecessor — per
*(clip, take)*, grown a case in every `twPagePlan` consumer, and taught the mix
what a take column is, which is the coupling `resolveClip` exists to prevent.

**IT EXISTS ONLY WHEN A MAP DOES.** With an empty map `STakeStack` hands out
the ACTIVE TAKE's component exactly as it always has. That is not compatibility
theatre: an extra page copy is bit-exact, but routing a stretched take's DSP
state through a second component's chaining is not, and no golden should have
to prove that.

| Rule | Why |
|---|---|
| A take is frozen at the SAME position the column is asked for | A take is a window addressed in the COLUMN's own domain (`stakestack.h`: take links have `startTime == 0`), so there is no offset to apply and nothing here knows what kind of window a take is |
| `planPage` declares EVERY take the page will read, and no others | The scheduler binds exactly what a plan asks for: a take left out is a MISS and a re-freeze, a take declared and not read is a page nothing consumes. The walk is the SAME region walk `freezePage` makes, which is proposal 19 Inv-1 extended to the plan |
| `plan.epoch` must be STAMPED | The scheduler asserts it (`capture_revalidator.cc`), and an unstamped plan cannot be compared against the pages it produces. Found by that assert firing, not by reading |
| The state chain is PER TAKE, and it has GAPS | A take renders only where its regions are. That is inherent to cutting between sources and is the same situation `twTrackMix`'s non-contiguous clips are in |
| The source channel is CLAMPED | A take's page carries the width of ITS source; a mono take must play on every channel (proposal 36 §4.4) |
| The width is passed to the page BY HAND | This override allocates its own page and so bypasses `twComponent::freezePage`, the one place a page normally learns its width (proposal 36 trap 19) |
| `calcOutputTo` refuses, loudly | The legacy PULL path cannot express a map. A comp column is reached only through the freeze path, so answering silence and logging is honest where half-rendering one take would not be |

**The map is read BY POSITION at freeze time**, never precomputed and stashed.
That is the mistake this codebase has made three times — the level meters,
MIDI-out and the metronome — and it is the mirror image here: a page is frozen
far from the playhead and for positions nobody is listening to, so the only
honest answer is "what does the map say HERE".

Gate: `comp_map_audible.qxa`, over a fixture whose two takes differ in EVERY
per-second window, so a comped render equals neither. **Watched failing under a
sabotage that renders one take per PAGE** — i.e. exactly the coarse resolution
this component exists to escape.

### A comp boundary CROSSFADES (proposal 43 N3)

`twCompSegment::xfade` is the length of a crossfade **centred on that
segment's own left boundary**, so it belongs to the BOUNDARY rather than to
either take. Zero is a hard cut, which is what N2 rendered everywhere.

**EQUAL POWER, always, and the SAME curve family a clip fade uses**
(`twFadeShape`, proposal 43 N5). A crossfade is two fades that meet, and two
curve families that could disagree about the shape of one join is one more than
there should be. `sin(t·π/2)` and `sin((1−t)·π/2)` sum to constant POWER, which
is what a join between two performances of the same part wants — and it is why
the shape enum was introduced with the clip fade rather than invented here.

**Each crossfade is CLAMPED to half the distance to its neighbouring
boundaries**, so two of them may TOUCH and can never overlap. Overlapping
crossfades would need three takes live at once, and a rule that silently
produced that is a rule that produces audio nobody asked for.

`runAt_nolock()` is the ONE walk both `planPage` and `freezePage` make: it
yields runs over which the contributing SET does not change — one take outside
a crossfade, TWO inside it. **`planPage` declares BOTH** across a boundary, or
the scheduler will not have the page the fade's other half reads.

Gate: `comp_crossfade.qxa`. The fixture puts the boundary and its 0.5 s
crossfade exactly on `test_gapsaw.wav`'s EXACT-ZERO region, where the outgoing
take is silent and the incoming take is loud — so a hard cut reads **0.00000**
over the first half of the window and a crossfade reads **0.18332**. Silence
against 0.18332 is not a tolerance question. The second half separates too
(0.44931 against 0.40766), and the case asserts that nothing OUTSIDE the
crossfade moved.

**THE CLAMPED SPAN IS PUBLIC (QBX-196), AS THE RENDER'S OWN FUNCTION.**
`twCompColumn::xfadeSpanOf( map, activeTake, nTakes, autoXfade, segIndex,
extentOf )` answers the span `[start, start + len)` a boundary actually fades
over — auto-fade fallback, neighbour clamp and both extent clamps folded in —
and it is not a copy of the rule: `runAt_nolock` asks it, through
`xfadeSpan_nolock`, with the column's own state, so a painter that asks it with
the same inputs draws what is heard. A static over inputs, not an instance
query, because the instance's state is under the mutex `freezePage` holds for a
whole page, and a paint must not wait behind a freeze. Gate: `compcolumn_test`,
which freezes a page over two constant takes at each clamp, reads the fade back
out of the samples, and requires the query, the render and the rule's
hand-derived number to agree.

## A take column applies its takes' own gain, per region (QBX-185)

`twTrackMix::ClipEntry` carries four gain factors for a clip — a static linear
scalar, a gain envelope, a fade and a pan — and applies them per frame in the
clip's own domain, as a product of linear factors (inv. 21's "trim sums in
dB"). `twCompColumn::TakeGain` carries the **same four**, per take, and applies
them the **same way** in the take's own domain.

**Why they cannot both do it.** The clip entry is one entry per PLACEMENT, and
`STrack::refreshClipGainCurves` reads its values from
`SClipWindow::parametersOf` — the placement's own window, or the ACTIVE take
when it has none. A comp column renders each region from whichever take the map
selects, so the entry's single set of values could only ever be one take's,
applied to every region. That is the defect QBX-185 fixed: an inactive take's
own volume, pan and fade were carried, serialized, editable and never heard.

So for a column that resolves through `twCompColumn` the entry carries
**neutral** values and the column carries the truth. The model side of that
switch is `SObject::appliesOwnWindowGain()`, and it is FALSE for two cases that
matter:

- a **degenerate** column (no map, every take full) builds no column at all, so
  its active take's trim must keep arriving at the entry — this is what keeps
  every pre-existing project byte-identical;
- a **wrapped** column's wrapper, whose own trim belongs to the entry and
  composes with each take's.

### Two things that are not free choices

**The gain is applied BEFORE the crossfade weights it.** A comp crossfade is
equal-power between the two signals *as they will be heard*, so a take 20 dB
down has to be down before the fade weights it. Weighting first and trimming
after would scale the already-summed pair and leave the join's power dependent
on which take happened to be louder.

**The gain is cast to `sample_t` before the multiply**, matching
`twTrackMix::freezePage_nolock` bit for bit. Multiplying the sample by the gain
in full double is slightly more precise and therefore wrong here, because this
path TOOK OVER from that one: the double form moved
`merge_columns_undo_identity` by 17 bytes of 864044, one LSB each, and that case
asserts byte-identity between three separate clips and the column they merge
into (A1's criterion that merging does not change the render). When one stage
inherits another's arithmetic, inheriting its rounding is part of the contract.

### NOT GATED, and why no case can gate it

`fadeLen` is pushed as the take's own window length. For a BOUNDED take that is
also its extent length (invariant 1'), and `STakeStack::publishCompColumn` sets
an extent for **every** take — so the two candidate values are equal in every
state the model can produce, and the choice is **unobservable** rather than
merely untested. Substituting the extent length leaves the whole suite green;
measured, not assumed.

The window length is still the right answer, because it is the right answer for
the shape where they differ: `setInputExtent`'s `len < 0` means UNBOUNDED, and
a fade-out is anchored to the end of the window it belongs to, not to however
far the map happens to send the take. That shape is reachable only by an engine
caller that sets no extent, which nothing in the app is.

So this is recorded rather than gated. A case written to bite it would have to
fabricate a column the model cannot build, which tests the test and not the
product.

## Alignment at every sum (proposal 60 M4, QBX-409)

Both summing components of this module ALIGN their inputs (D1; graph CONTRACT
L1-L3 for the walk that publishes the numbers). Their rules are lettered A1-A4
so they never collide with the numbered invariants above.

A1. twMixer (the master sum, a folder-free root's bus, a send bus) reads input
    i with align(i) = max_j path(j) - path(i) as an OFFSET READ of grid pages
    [P - align, P - align + N), two at most, fetched in ascending order and
    both declared by planPage() (trap T2). The aligns are ONE immutable
    vector swapped atomically by the walk and read once per page; null is
    every align 0 and takes the pre-M4 reads byte for byte, the width-1
    streaming read included (renderPageNarrow forks on it).
A2. twTrackMix (a track's clip sum, and a FOLDER's lane sum) publishes per
    clip entry pathFrames = path(clip's component) and alignFrames = max -
    pathFrames. An aligned clip's component is frozen at P - alignFrames (a
    clip freeze already takes any position, so it is one freeze, the one
    planPage declares). The clip's WINDOW belongs to its material, so in the
    sum's domain it is [start + pathFrames + alignFrames, end + pathFrames +
    alignFrames): a latent lane's material is not cut at its window's end and
    its leading `latency` frames of pre-material are not let in. The clip's
    gain envelope and fade are evaluated at the material's clip frame
    (childPos - pathFrames + i). Both 0 is the pre-M4 window and mix byte for
    byte. A published change drops the entry's state predecessor (its read
    position moved). The legacy calcOutputTo pull is NOT aligned (nothing in
    the app reaches it). A clip inserted as a LATENCY SOURCE
    (insertClip(..., latencySource), proposal 60 M7, QBX-412) has
    pathFrames 0 by construction: its twView reports no latency inputs
    (twView::setLatencySource), whatever its getComponentFn answers. STrack
    and SLaneFragment pass SObject::isLatencySource() -- true for a cut or a
    take stack, whose material is a reader or an ALIGNED capture (D8); false
    for a folder's child track, whose path is real graph latency.
A3. A muted clip entry still counts in the clip sum's max (alignment is
    structure and does not move under a mute toggle); a mixer's muted input
    is a null plug and does not. Either way the root read-ahead absorbs the
    difference in a render.
A4. THE FADER FOLLOWS THE MATERIAL (M5, QBX-410; proposal 60 section 3.8).
    twGainStage's input latency Lin is path(its chain), published by its own
    walk step; its render evaluates the whole Envelope -- the self:Volume,
    self:Muted and self:Pan lanes and the mute ramp's anchor -- at P - Lin,
    in the page render and the width-1 pull alike, read once per page. A
    moved Lin stales the gain stage and everything downstream. Lin 0 (every
    fader of a project with no latent plugin) is the pre-M5 evaluation, byte
    for byte. THE LIVE PUMP applies the same Envelope through the public
    applyGain() at pos - `twLiveTrackPlan::faderLin`, the track's live path
    (QBX-426; constrain leaves it alone, shell inv. 98 item 5): the live
    twin of this rule, gated by `playback_test` "QBX-426" and
    `qxa.live_automation_follows`. (Until QBX-426 the pump evaluated at the
    block's position.) A live lane feeds no send (47 D9). A send's
    LEVEL is the send bus's static per-input level (47 D7) and has no lane:
    there is no position to move. A plugin's lanes have been at P - Lin since
    M4 (plugins CONTRACT).
A5. THE SEND BUS IS A SUM (M5, QBX-410; proposal 60 D5). It is a twMixer, so
    A1 aligns its taps exactly as the master's inputs: a source behind a
    latent insert and a dry source meet coherently, and the send lane's path
    is the latest tap's. A latent insert ON the send lane is aligned against
    the dry tracks at the master sum. A RETURN is not a sum: its aux tap's
    path is its insert's, and it is aligned at the master sum. Gates:
    `qxa.latency_send_lane` (lag 0 on a latent send lane, the bus as a sum,
    the send lane's fader lane), `qxa.latency_return_aux` (the return of a
    split after a latent insert against dry, the return's fader lane).

