# tw/playback — CONTRACT

Purpose: realtime playback. twSpeaker (device lifecycle state machine +
render callback), AudioEngine (graph pull, loop boundaries, device-rate
resampling), readahead buffering, and — since proposal 21 L1a — THE LIVE LANE:
the LiveGraphPump, the position-stamped ring the RT sums, the live clock and
the immutable live plan.

Public headers: twspeaker.h, audio_engine.h, playback_context.h (the
app-implemented services interface), twliveclock.h, twlivering.h, twliveplan.h,
twlivepump.h. audio_readahead.h retired at proposal 36
B5: AudioReadaheadBuffer was a std::deque<AudioFrame> with no callers anywhere
in the tree, and AudioFrame -- whose MAX_CHANNELS == 2 was the engine's hard
stereo cap -- went with it.

Depends on: tw/core, tw/pages, tw/graph, tw/devices, tw/sources (resampler),
tw/schedule, and — since proposal 21 L1a — tw/plugins and tw/mix. The pump
renders a live-owned track BLOCK-WISE, outside the frozen-page machinery, and
the three pieces of the graph that survive block-wise are exactly
twPluginSlotProcessor::render, twGainStage::applyGain and twRewire's channel
map. Neither module depends on playback, so the DAG stays acyclic.
Forbidden: tw/sinks (nothing here writes files), app headers — all app
knowledge flows through audio::PlaybackContext.

Invariants:
1. PlaybackContext is injected once at startup and outlives the speaker;
   rootComponent()/locatorPosition() are UI-thread, locatorHeldElsewhere()/
   publishPosition() are AUDIO-thread (atomic ops only, no Qt).
2. The speaker never publishes the locator while recording owns it
   (locatorHeldElsewhere).
3. OutputState machine: STOPPED→OPENING→BUFFERING→PLAYING→STOPPING; backend
   output starts only after the readahead reports ready (monitor thread).

   AMENDED 2026-12-08 (QBX-397) - PLAYING IS PUBLISHED BEFORE THE DEVICE
   STARTS. The callback pulls the frozen lane only once it reads
   `OutputState::PLAYING`, and a device calls back as soon as it is started
   (CaptureBackend on its pump's first iteration, a driver on its first
   period). `monitorReadaheadBuffer` used to store PLAYING after
   `backend_->startOutput()` returned, so a buffering task descheduled between
   the two let the first callback(s) zero-fill a block each WITHOUT moving the
   playhead: the start slipped a block on a start page that was frozen, valid
   and found. Measured by the `[START]` line `stopOutput` logs for every start
   (INFO, WARN when it slipped): "1 block(s) zero-filled before it played
   (first saw state=2 engine=2)", start page READY, first pull found/full -
   1 of 450 starts under 24 spinners locally; the ticket's own hypothesis (the
   readiness check lets the device start before the start page is frozen) was
   refuted by the same line. Both stores happen under `mutex()`, so no
   start/stop/arm observes PLAYING without the device outcome; only the
   lock-free callback sees it early, which is the point. A failed
   `startOutput()` still moves to STOPPING. Gate: `qxa.transport_start_first_block`
   (`set-speaker-device-start-hold` holds the buffering task 80 ms right after
   the device start; on the old ordering that is 3-4 zero blocks).
   NOT closed by this: the RT's start-page lookup is still the cache's
   try-lock (`getPageIfExists`), so a start whose first callback meets a
   worker holding the root's cache lock would miss and zero-fill too. No slip
   of that kind has been observed (the `[START]` line names it:
   `lookup=MISS-lock-busy`); a re-root's warm pages already bypass the lookup
   (property 8 of "The frozen lane RE-ROOTS").
4. engineMutex_ is a LEAF lock (THREADING.md rule 3): non-RT callers snapshot
   the engine handle as a shared_ptr copy; ~AudioEngine (joins readahead) runs
   with no lock held. The render callback never takes it (invariant 12).
5. Loop wrap [start, end) happens in the engine pull, atomics only. The wrap
   rewrites the playhead without walking the page cursor there, so:
6. updateFrozenPage() DERIVES the whole read cursor (currentPageStartPos_,
   pageFrameOffset_, cachedPageValidFrames_, currentPageGeneration_) from the
   page it ends up holding and the position it was asked for — on every exit,
   including the fast path. No caller may carry pageFrameOffset_ across a
   position jump; the batch loops' `+= batchSize` is an optimization that must
   agree with the derived value, never the source of truth. A cycle region
   inside one 65536-frame page is the case that proves it: the wrap target is
   the page already held, so a carried cursor replays from the pre-wrap offset
   while the playhead reports loopStart. Gate: the "cycle:" block in
   playback/tests/playback_test.cc.
7. A page found in the cache is trusted only if its OWN startPosition matches
   the position asked for — never the map key it was found under.
8. pullBlock() serves N PLANAR BUFFERS (proposal 36 B5), and destination
   channel c is page channel `twPageClampChannel(page, c)` — the §4.4 read
   clamp, so a narrower page plays on every destination channel ("mono plays on
   every channel") and a stale narrow page served by proposal 16's fallback can
   never be an out-of-bounds read. Every exit path, including every miss path,
   writes all nFrames of every buffer. It used to be (outL, outR) with both
   filled from channelPtr(0).
9. MONITORING IS STEREO. twSpeaker owns the CHANNEL mismatch at the device
   boundary — the same seam it already owns the sample-rate mismatch at — and
   the rule is one line (requester decision, proposal 36 B5):

       L = ch0;   R = (projectWidth >= 2) ? ch1 : ch0

   and that PAIR then meets the device's own channel count exactly as it always
   has, alternating across however many outputs the device has. So a mono
   project is standard mono-to-stereo; a stereo project is itself; and a
   project WIDER THAN TWO is monitored on its FIRST TWO CHANNELS — the rest are
   computed in full and DROPPED AT THE DEVICE, deliberately, because a
   fold-down needs channel ROLES and a fold law that proposal 36 §8 names as an
   explicit non-goal. It is a decision a user can be told, not an
   implementation detail, and the callback LOGS IT ONCE per width (an atomic
   exchange, never a per-callback line) so somebody hearing four of their six
   channels missing can find out why without reading source.

   THIS IS THE DEVICE PATH ONLY. A render is RenderSession, in tw/render, and
   shares no code with this: it writes the project's FULL width (proposal 36
   AC B5.3 — a 6-channel project renders a 6-channel file). A 6-channel project
   monitored in stereo still renders six channels.

   The rule lives as a pure free function (`twmonitor::pullChannels` /
   `twmonitor::interleave`, twspeaker.h) precisely so it can be asserted
   without opening a device; playback_test does that at widths 1, 2 and 6
   against 2- and 6-channel devices. qxa.mc_playback_channels measures the
   whole path — capture backend against offline render, same numbers, same
   positions.
10. ONE twResampler PER CHANNEL. The class is documented as a converter "for a
   single mono channel" and carries interpolation phase plus an input history
   buffer; sharing one across channels would smear them together. The vector is
   sized in configureResampling(), never on the RT path.

11. THE TWO-LANE MACHINE (proposal 21 L1a, design D5). Three independent axes:
    device {CLOSED, OPEN} x frozen {IDLE, BUFFERING, PLAYING} x live {OFF, ON},
    and

        out = (frozen == PLAYING ? root : 0) + (live == ON ? ring : 0)

    - `openLive()` opens the device AND starts the backend immediately: there is
      no readahead behind a live lane and nothing to buffer, so the performer
      hears the input the moment they arm.
    - `startOutput()` ATTACHES when the device is already open — no second
      openDevice (which would clear a capture backend's recording), no second
      setRenderCallback. The callback is registered ONCE, by ensureDeviceOpen().
    - The readahead priming gates THE FROZEN LANE'S PLAYING and never the ring.
    - `stopOutput()` stops the LANE only while live is ON; the device stays open
      and the callback keeps summing the ring.
    - `closeLive()` closes the device iff the frozen lane is idle. The PUMP must
      already be stopped — the app owns it, and closing under a running producer
      would leave it writing into a ring nobody drains.
    - With live OFF every path is exactly what it was: Play opens, priming
      defers the backend start, Stop closes.
    - `setOutputDevice()` only STORES the id; the device is opened on it at the
      next openDevice. A device the live lane holds open therefore stays on
      the OLD id, and `openOutputDevice()` (the id the open session was opened
      on, "" while closed) is how the app tells (QBX-387). Re-opening it is the
      app's, in the live lane's own order: shell CONTRACT inv. 96.

12. THE ENGINE IS PUBLISHED TO THE CALLBACK, NEVER OWNED BY IT (QBX-297). A new
    AudioEngine can be minted, and the old one released, while the callback is
    RUNNING (Play and Stop under a device the live lane keeps open). Before L1a
    a plain assignment was safe only because the device could not be running
    yet; L1a made the callback take an owning `std::atomic_load` copy, which is
    a pooled mutex in libstdc++ and a copy that could be the LAST reference —
    a Stop landing mid-callback then ran `~AudioEngine`, which joins the
    readahead thread, on the audio thread. Now there are two handles and one
    writer, the same publication `AudioEngine` uses for its frozen root
    (re-rooting property 6), with the handshake factored into
    `tw/playback/twrtquiescence.h` (`twRtQuiescence`) for both:
    - **`audioEngine_`, the owning handle**, a plain `shared_ptr` guarded by
      `engineMutex_`. Non-RT readers (`setCycle`, `requestSeek`,
      `setLiveMasterClosure`, the monitor thread) take an owning copy through
      `engineSnapshot()`.
    - **`rtEngine_`, what the callback reads**: an `std::atomic<AudioEngine*>`,
      loaded once per callback inside a `callbackSeq_` block that lasts the
      whole callback. No lock, no refcount, and never the last reference.
      `getAudioEngine()` reads it too — non-owning, for tests and status.
    - **`publishEngine()`, the one writer** (`startOutput`'s publish and
      `releaseEngine`, from `stopOutput` and from the monitor thread's
      teardown). Serialised by `enginePublishMutex_` (taken before
      `engineMutex_`, never inside it, never by the callback), it swaps the
      owning handle, stores the raw pointer seq_cst, and releases the replaced
      engine only once `callbackSeq_` shows no block that may have read it is
      in flight — bounded at 250 ms. Past the bound the engine is parked in
      `retiredEngines_` and released by the next publish that finds the
      callback quiescent, or with the speaker (after its destructor closed the
      device). The release runs after both locks are dropped.

    Gate: `playback_test`'s QBX-297 case. An RT-gated root parks the callback
    inside `graphChannels()`, engine in hand, with the live lane running: (a) a
    Stop under the bound does not return and does not release the engine until
    the block ends; (b) past the bound it returns with the engine parked, and
    the next publish releases it; (c) 60 Play/Stop cycles under the running
    callback. Every section asserts `AudioEngine::destroyedOnRtThreadCount()`
    stays 0 — `~AudioEngine` counts itself when `twRtThreadGuard` says it runs
    on the RT.

13. THE RING IS A STREAM OF POSITION-STAMPED FRAMES, NOT A QUEUE OF BLOCKS,
    and the RT sum is a PURE FUNCTION (`twlive::mixStream`, extracted for the
    same reason `twmonitor::pullChannels`/`interleave` are).

    THE STAMP IS A RANGE, NEVER AN EQUALITY. The RT's block is VARIABLE on a
    real device — WASAPI asks the callback for `bufferFrames - padding`, so its
    grid is irregular by construction (design F6) — while the pump produces
    fixed-size blocks. An RT that summed an entry only when
    `entry.startPos == theFrameBeingDelivered` would align with the pump
    exactly never on hardware: every entry a mismatch, the live lane
    permanently silent. So the consumer holds a CURSOR into the head entry
    (`twLiveMixReader`, consumer-private, and it must live across callbacks) and
    for a wanted range [P, P+n):
      - entries wholly BEHIND P are dropped and counted (`dropped`);
      - an entry starting AFTER the current want position is the FUTURE and is
        KEPT — silence for the gap, counted `notYet`. Popping it would throw
        away audio the very next callback needs;
      - an overlap is summed from the entry's own offset and the entry is
        popped only when exhausted. One 2048-frame callback consumes two
        1024-frame entries; a 33-frame one consumes a sliver.
    `frames` may differ from `framesPerEntry` in BOTH directions.

    THE RUN ID is what makes "keep the future" safe. A REPOSITION abandons a
    timeline, and everything queued for it is arbitrarily far from where the RT
    now is, so the keep-the-future rule would hold it forever: the ring fills,
    the producer can never write the new position, and the lane stops dead
    (measured, on a seek back and on the STOPPED->PLAYING switch). The producer
    stamps a monotone run id, bumps it in `applyReposition()` and publishes it
    with `setRun()`; the consumer DROPS any entry not of the current run.

    THE EPOCH GATE is evaluated PER ENTRY against the ROOT PAGE IN HAND, so a
    flip that lands mid-entry takes effect mid-entry:
      the served root page's contentEpoch >= the entry's `flipEpoch` (ARM: a
      stale root still CONTAINS the armed track, so summing would double it),
      or, on the DISARM mirror, still < `flipEpochPrime` (a stale root still
      LACKS the track, so the ring keeps filling the hole).
    AMENDED BY QBX-437 (2026-12-15): an entry with no disarm epoch whose
    `planGen` is below the ring's DISARM CUT (`setDisarmCut(epoch,
    beforeGen)`, published by the app before a disarm's re-wire) is gated as a
    disarm entry on the cut's epoch - the entries queued before the pump
    adopted the tail plan hold the departing track too. The crossfade follows
    the VERDICT: out over the first span the disarm gate refuses, in on the
    first span summed after any refusal (it used to fade out on the first
    entry merely CARRYING a disarm epoch). The ring records the newest root
    epoch it was summed against (`servedRootEpoch()`), which is what ends the
    app's disarm tail (shell inv. 97 item 3).
    AMENDED BY QBX-438 (2026-12-15): an entry may carry a FLUX layer (the
    flipping members' share of it, `fluxWrite()`, `commit(..., fluxTag)`);
    the gate's verdict and the crossfade then apply to the flux alone and a
    refusal sums `full - flux` (`split()`). A cut gates a queued entry's
    flux alone only when its tag is the cut's (`setDisarmCut(..., fluxTag)`),
    the entry whole otherwise, and an arm entry under a cut is summed only
    between its two epochs. THE PAGE HOLD: `setPageHold(epoch, beforeGen)`
    and `twlive::pageHoldFor()`, asked by the RT before it pulls the root,
    name the root epoch the frozen lane must stay below while the entries
    about to be played are older than `beforeGen`; twSpeaker hands it to
    `AudioEngine::setLiveHoldEpoch()`, which does not adopt a page that new
    (it serves the page in hand or the proposal-16 stale fallback, and an M8
    flip needing such pages waits) - softly: with no older page covering the
    position it serves the new one (`liveHoldMisses()`). A hold is ignored
    after kPageHoldMaxFrames of holding (`holdTimeouts()`).
    AMENDED BY QBX-439 (2026-12-16): THE HAND-BACK SEAM IS A CROSSFADE.
    Before every pull twSpeaker also hands the engine the ring's disarm
    epoch and the ring's fade length (`AudioEngine::setLiveSeam`). When the
    frozen lane, having served a page older than that epoch, adopts one at
    least that new, it fades the new page in from the page it replaces at
    the same root position over those frames - M8's `fadeOldPage_` /
    `blendFlipFade_`, counted by `liveSeamFades()` - while the ring fades its
    copy out over the same frames. The page used to come in hard on top of
    the ring's fade-out: the departing track doubled for 120 frames. Only the
    page in hand at that position is an old stream, so a seam fades once and
    an edit's re-freeze afterwards stays hard; none while an M8 flip fade
    runs. Shell inv. 97
    item 3 (i); playback_test "QBX-439: the live hand-back seam crossfade".
    AMENDED BY QBX-444 (2026-12-17): THE ARM SEAM IS ITS MIRROR. The RT also
    hands the engine the arm epoch of the entries the pull plays
    (`twlive::armSeamFor`, `setLiveSeam`'s third argument). The page that
    ends the arm (at least that new, the page in hand older) is faded in
    from the page in hand by the same rule, the pull reports it
    (`liveArmSeamStarted()`, counted by `liveArmSeamFades()`), and twSpeaker
    restarts the ring's fade-in (`twLiveMixState`: not fading out, nothing
    done) before the sum, so the ring fades the arriving track - the flux
    alone in a split entry - IN over the same frames. It used to come in
    hard under the ring's fade-in: the track dipped for 120 frames.
    playback_test "QBX-444: the live arm seam crossfade" and "QBX-444: the
    arm seam through the real callback".
    AMENDED BY QBX-455 (2026-12-18): THE FLUX'S FADE STAYS THE FLUX'S. The
    one crossfade state (`twLiveMixState`) fades whatever the verdict
    applies to - the whole entry, or a split entry's flux alone - so it
    records which (`fluxScope`, set by every split span). A WHOLE entry that
    follows a split span starts FULLY IN (not fading out, the ramp done):
    the steady members were at unity under the flux, and a whole entry is
    steady members; its own verdict then fades it from there as before.
    It used to start on the flux's fade: the disarm cut gated the departing
    member's flux on the old plan's last entry (`fadingOut`), the disarm
    plan's first entry - no flux, the departing member gone - was summed,
    and "summed after a fade-out fades in" faded the STAYING members in
    from exactly 0 over the fade (Stay in `live_flip_staying_member` at
    147456, residual 0.152, 1 run in 12 on main; `ring=... gated:1 ...
    split=1` in that run; confirmed through the counter below in 1 of 25
    runs of both staying cases, at the second disarm: 0.0 at 243712, a
    120-frame ramp, `split=1 fluxHandoffs=1`, every clean run 0).
    Counted where it happens: `fluxHandoffs()`
    (`twLiveStreamStats::fluxHandoffs`, describe()'s APPENDED
    `fluxHandoffs=`) - whole spans that began on a flux fade left fading
    out or unfinished. The arm seam's restart (QBX-444) is
    `twLiveMixState::restartFadeIn()`, which drops the flux scope too, so a
    whole entry still fades in at an arm seam. NOT COVERED: the flux's own
    unfinished ramp at that boundary, which a whole entry cannot carry - a
    departing member's fade-out cut short is its disarm seam (QBX-440 /
    QBX-454: Flip's / Fold's channel at 146432 and 242688 stays without a
    sine window), and an arriving member whose fade-in a whole entry cuts
    short comes in at full from there (no case reaches it). Gates:
    playback_test "QBX-455: a whole entry after a gated split one keeps the
    steady member at full level on its first frame" (and the mid-ramp and
    arm-seam variants); Stay's sine window in `live_flip_staying_member`
    (A) and `live_flip_staying_folder`, looped.
    AMENDED BY QBX-447 (2026-12-17) - THE POSITION AUTHORITY IS DECIDED PER
    BLOCK. twSpeaker's gate has a root (`haveRoot`, `wantPos = blockStart`)
    exactly when this block's pull PRODUCED frames, not whenever the frozen
    lane plays. With one, a DEAD entry - one the pump committed after the RT
    had played past it, because it was descheduled between deciding the block
    and committing it - is dropped as wholly behind: the RT starves that block
    and the stream keeps its place. Without one the ring is read IN ORDER for
    that block. That is the STOPPED case below, and also a FULL frozen miss
    while playing (real or forced, under a Closure too). A dead entry at the
    head is then PLAYED there: one block of late live audio while the frozen
    lane is silent. Outside a Closure the clock stalls for that block; under a
    Closure the block's own entry is dropped after it. The next block with a
    root realigns by position, so the stream never shifts for good. Measured
    through the real callback: playback_test "QBX-447: a late commit through
    the real callback". AMENDED BY QBX-448 (2026-12-20, inv. 27): under a
    Closure a full miss keeps the engine as the authority (`enginePos`), so
    the dead entry is dropped there too; the in-order read on a full miss is
    the NO-Closure case alone. A consumer that stands for the PLAYING RT therefore reads with
    a root, as L1a T2 and T2s do. T2 used the stopped rule, so it played the
    dead entry and every later frame shifted (QBX-446's load loop, 1 run in
    20).
    While STOPPED there is no root page and the ring is the only position
    authority: out = ring, consumed sequentially from the head. The PRODUCER
    keeps its half of that: stopped, `LiveGraphPump` does not sum any
    `frozenInputs` into the ring (a folder's unarmed children, or under
    Closure every unarmed top-level track), because "no root page" means
    nothing sequenced sounds (design D2). Summing them was a bug: Stop stopped
    the UI and the arrangement played on through the ring
    (live_stopped_folder_silent, live_stopped_closure_silent). A 2-3 ms
    crossfade smooths both flips and carries across entries and callbacks.
    `AudioEngine::servedContentEpoch()` publishes the epoch: it is the page the
    RT is already holding, never a second lookup. `twlive::mixRing` survives as
    the one-entry primitive with the strict position claim, used by tests.
    A plan track with `sequenced == false` (QBX-286: one held by an
    ARRANGEMENT root, whose clips keep sounding from its capture) has its
    inserts handed the plan's transport with `feedEnabled = false` and
    `holdAutomationAt = 0`, applied in the same once-per-adoption loop: it has
    no position in the transport's domain, so a feed would play its clips a
    second time at the wrong place (live_arrangement_no_feed).

14. THE LIVE CLOCK IS ENGINE-OWNED (twliveclock.h). A seqlock stamped by the
    render callback beside publishPosition() with
    `{seq, deliveredFrame = published - bufferFramesProject, nextFrame =
    published, hostNs}`. NOT PlaybackContext (app-implemented, UI-thread
    locatorPosition) and not SApplication (unreachable from tw/). The
    publish-lag correction is applied ONCE, here, so every consumer shares one
    definition — the same one SMidiOutPump derives for its own anchor. Readers
    retry a BOUNDED number of times and then report "no reading"; the pump is
    realtime too.

    TWO READINGS, DELIBERATELY NOT ONE. `deliveredFrame` is what is being
    HEARD and is what MIDI-out and metering want; `nextFrame` is what the RT
    will PULL next and is what the PUMP paces on. They differ by one device
    buffer, and conflating them would put the live lane a buffer behind the
    arrangement.

    AMENDED BY QBX-446 — A TORN READING IS NOT AN INVALID CLOCK. "No reading"
    has two causes that mean opposite things: the clock is GONE (never
    stamped, or `invalidate()`d when the engine is released) and the clock is
    being stamped RIGHT NOW (every bounded attempt met the guard odd, i.e. the
    RT was preempted between `stamp()`'s two guard stores). `read()` returns
    `seq == 0` for both and sets `twEnginePosition::torn` only for the second,
    which means "ask again". A reader must never take a torn reading for an
    invalid clock: the pump did, and that was main's CI failure on be52a6ce
    (inv. 16).

15. THE PUMP NEVER RENDERS A PAGE AND NEVER ALLOCATES IN STEADY STATE. It marks
    itself `markLiveThread()` (RenderPolicy::Never), takes only a live-owned
    processor's own mutex_ and `getPageIfExists`'s try-lock, and pushes the
    ring. All per-plan state — scratch (owned by the plan), retained pages,
    pointer arrays — is allocated at PLAN ADOPTION, at the top of a block. A
    full ring is a counted DROP; it is never grown and never waited on. The
    plan's transport is pushed onto every processor at adoption, so the plan and
    the processors cannot disagree for a block after a rebuild.
    AMENDED BY QBX-493 (2026-12-28): AND IT FREES NO PLAN. The plan an
    adoption replaces, and a join's or tail's plan it lets go, is retired to
    a fixed queue and freed on the main thread (`drainRetired()`), and the
    delay lines' rings move between plans instead of being copied - shell
    inv. 98 item 4 as amended.
    AMENDED BY QBX-511 (2026-12-28): a ring is moved only out of a line the
    PUMP owns in the plan it comes from; a worker's line there (a job
    track's in the job's plan, a masked track's in the tail's plan,
    `workerOwnsLine`) is copied, whatever the new plan's masks say - shell
    inv. 98 item 4 as amended by QBX-511.

16. THE PUMP PACES ON THE CLOCK, and FILLING THE RING UNTIL IT IS FULL IS
    WRONG. While PLAYING it keeps `[nextFrame, nextFrame + leadFrames)` covered
    — rendering while `nextPos < nextFrame + lead` and idling otherwise. The
    original fill-until-full pump ran the ring's whole depth ahead, so the very
    next clock stamp read as a multi-block BACKWARDS jump and it repositioned,
    forgot continuity and re-rendered the covered range on every start. Pacing
    on the frames the RT actually wants removes the failure mode instead of
    widening a tolerance past it. `leadFrames < 0` means "default", which is
    TWO blocks; ZERO is a legal explicit value. `requiredRingDepth()` is
    `ceil(lead/block) + 2` and the pump warns once if the ring it was handed is
    shallower.

    AMENDED BY QBX-446 — A TORN CLOCK READING SKIPS THE WAKE. While the plan
    is playing and the pump has a position, a torn reading (inv. 14) renders
    nothing: `renderOneBlock()` counts it in `tornReads()` and returns, and
    `loop()` re-reads within its 1 ms idle wait (inv. 16a). It used to fall
    through to design D2's virtual counter, the answer for a clock that is
    GONE: one block rendered with no pace, past the lead into the ring's last
    slot, and on the next real reading `nextPos > nextFrame + lead + block`,
    i.e. the clock-moved-back branch — a reposition, the queued run dropped by
    the RT (a block of silence) and every insert's continuity forgotten.
    Measured on main's CI as `maxPending=6, repositions=1, catchUps=1` with one
    RT block silent, and reproduced exactly by one forced torn read
    (`forceTornReadsForTest()`, playback_test L1a T2s). An INVALIDATED clock
    keeps D2 unchanged: unpaced, on the virtual counter, until the ring is
    full (T2s "D2 control"). Without a position a torn reading still takes the
    adoption path, which has no pace to lose. N torn readings in a row cost at
    most the frames the lead could not cover — silence <= max(0, frames
    consumed since the last good wake - lead) — and the first good wake is a
    catch-up iff any; the pump never runs ahead on one. The occupancy bound
    `<= ceil(lead/block) + 1` stays EXACT in both T2 and T2s.

    AMENDED BY QBX-447 — WHAT THE OCCUPANCY BOUND COUNTS. A pump descheduled
    between deciding a block and committing it, for longer than the RT takes
    to play past the block, leaves a DEAD entry. The RT drops it on its next
    read (inv. 13), and the pump's next wake catches up and renders a fresh
    lead. So for one RT block the raw `pending()` can read
    `ceil(lead/block) + 2` without the pump running ahead. The bound is a
    claim about how far AHEAD the pump runs, so the threaded L1a T2 counts
    the entries the RT can still PLAY: those not wholly behind its next pull,
    whatever their run. A pump that runs past its lead and then repositions
    is still counted, and the torn-read defect above still fails it (T2's
    forced torn window). Dead entries are reported beside the count and
    bounded loosely, like lateness. T2 also asserts, exactly, that the pump
    commits each run in position order. A consumer that skips what is behind
    it cannot see a block committed twice by itself. T2s keeps the exact
    bound on the raw count, across a forced late commit too
    (`forceLateCommitForTest()`, one-shot: the hook runs on the pump's thread
    after the block is decided and its slot claimed, before the commit).

16a. THE PUMP'S IDLE WAIT MUST BE SHORTER THAN `lead - block` AT THE SMALLEST
    BLOCK, which is why it is a `PreciseWaiter` (devices inv. 24) of 1 ms and not
    a sleep (QBX-214). The default lead is TWO blocks, so at ASIO's 256 frames
    it is 10.7 ms, and Windows returns a 2 ms `sleep_for` after its 15.6 ms tick:
    every nap ended BEHIND the clock, every wake-up was a reposition, and an
    armed instrument track was reset, chased and pre-rolled once per block —
    reported as playback that "sounds garbage" on ASIO while WAV tracks (frozen
    lane) were clean. Measured headlessly by playback_test QBX-214 T6 (BLOCK =
    256, default lead, real-time pretend RT): 100 repositions in 375 blocks and
    63 % of frames silent before, none after. A STOPPED pump has no clock to
    derive a deadline from, which is why the wait is a fixed 1 ms rather than a
    deadline. The waiter is opened in `start()` and closed after the join in
    `stop()`, which wakes it first.
    AMENDED BY QBX-447: THE WAIT HAS A GATE OF ITS OWN. `loopPasses()` counts
    the passes of `loop()`'s fill-then-wait cycle. Each pass ends in the 1 ms
    wait, so the threaded L1a T2 bounds the passes loosely by wall time: at
    most 4 per ms, where an idle box measures about 0.93. A wait that returns
    at once used to be caught only by an artifact of the in-order consumer: a
    reposition onto a stale stamp turned the `requestReposition()` window bad.
    The RT with a root page does not have that artifact (inv. 13).

16b. A CLOCK STALL IS REPAID OUT OF THE INPUT BACKLOG (QBX-320, remedy 1 of
    three; author's decision 2026-11-28). Inv. 16 has a corollary nobody wrote
    down: when the engine clock STANDS STILL while the device keeps playing - a
    frozen pull that comes up short (inv. 21's clock half) - the pump idles,
    because it paces on that clock, but a STREAMING input (a device ring) does
    not: it keeps arriving at the device rate. Its backlog is then exactly the
    stalled frames deeper, and everything monitored from it stays that much late
    until disarm (QBX-318 mechanism B: one 1024-frame block per stall, measured).
    So the RT notes every short frozen pull on the live clock
    (`twEngineClock::noteStall`, cumulative), the pump folds the difference into
    a debt on every call, and before it pulls the inputs for its next rendered
    block it asks each one to `discard()` the debt - a device ring pops and
    drops that many of its OLDEST frames (`CaptureBridge::discardLive`, pump
    thread, no lock, no allocation); a positional source (the harness, the
    metronome) has no backlog and drops nothing. A source that has not received
    the whole backlog yet pays what it has and owes the rest. The debt is
    re-anchored at `start()`, so a stall from before this run of the pump is
    never repaid out of a fresh input. WHAT IT DOES NOT DO: give back the GAP -
    the block the stall cost is silence in the monitored signal either way
    (`mixStream`'s `notYet`); only not stalling avoids that (property 7 of the
    re-root section, and inv. 21's amendment). Recording is untouched: the
    pages and the WAV are fed from the bridge's other sinks, not from the live
    ring. Gates: `qxa.frozen_stall_resync` (a forced miss under a LINEAR plan,
    drift of the monitored lag 0 against 1024 unrepaid) and `playback_test`'s
    QBX-320 stream case (the material stamped at a position is exactly one
    block newer after the stall, and exactly the stalled frames were dropped).
    NOT handled: two armed tracks reading ONE input each pop that input's live
    ring for themselves (pre-existing - they split one stream between them), so
    each would also discard the debt.
    AMENDED BY QBX-323 (author's decision 2026-11-28) — A CATCH-UP OWES THE
    SAME. The clock is not the only way the pump stops pulling: a pump that
    wakes up BEHIND the clock and catches up (inv. 17's QBX-214 amendment)
    jumps `nextPos` to the clock and renders nothing for the positions in
    between, while the streaming input kept arriving the whole time. That is
    inv. 16b's latency class without any stall (seen once in 30 loaded runs of
    `closure_miss_keeps_clock`: a dropout with `stallFrames` 0 and the lag
    3072 -> 4096). So the catch-up adds the skipped frames to a second debt,
    paid by the SAME discard as the stall's, after it, and counted apart
    (`catchUpResyncFrames()`, so "`resyncFrames` == the speaker's stall count"
    still means what it says); re-anchored at `start()` like it. A REPOSITION
    owes nothing: it cannot tell a late pump from a seek, and a seek moves the
    timeline, not the input. So a pump late by MORE than
    `kLiveCatchUpMaxFrames` still leaves its lateness as latency - NOT handled,
    and not reached by any case. As with a stall, the GAP is not given back.
    Gates: `qxa.pump_catchup_resync` (`inject-pump-late` makes the pump idle
    until the clock has passed it by a block - the state a descheduled pump
    wakes in, without load; drift of the monitored lag 0, against 1024 with
    the debt not taken) and `playback_test`'s QBX-323 stream case (the pump
    not run for three callbacks: one catch-up, the material at a position at
    the same offset after it as before, exactly the skipped frames dropped and
    none counted as a stall's).

17. ONE EXPLICIT REPOSITION per start/stop/seek/wrap, decided by the pump and
    applied THROUGH THE PLAN (`applyReposition()`: move the position, count it,
    open a new RING RUN, `forgetContinuity()` on every plan processor), never by
    the app — which is not on this thread and does not know where a block
    boundary is. The rules are positional, not a drift tolerance:
      `nextPos < nextFrame`                    fell behind, or a seek FORWARD
                                               past the covered range;
      `nextPos > nextFrame + lead + block`      the clock moved BACK (a seek back
                                               or a loop wrap);
      `requestReposition()`                     the app said so — the transport
                                               knows before any clock reading
                                               can show it.
    AMENDED BY QBX-436 (2026-12-15): `requestPlanReposition()`, a new PLAN on
    the timeline being played (an arm, a finished disarm), keeps the queued
    run while playing with the clock inside what was rendered and nothing
    stronger requested: the position stays at the end of the queue, the
    processors `forgetContinuity()` and chase there, and NO new run is opened
    (`keptRepositions()`). Dropping the queued run left the RT nothing to play
    until the new plan's first block, a chase and pre-roll later - a whole
    device block of the live lane at exactly 0.
    AMENDED BY QBX-438 (2026-12-15): the app asks it for a top-level arrival
    too (it used `requestReposition()` there); the RT's page hold keeps the
    root page the kept blocks were made for under them.
    AMENDED BY QBX-449 (2026-12-18, the author's rule
    `kept-live-run-is-not-re-chased`): on a kept run the processors do NOT
    all `forgetContinuity()` and chase. A processor whose MAPPING is
    unchanged keeps its own run - its next block starts exactly where its
    last one ended, the same timeline at the same material position - and
    is counted in `keptContinuities()`. Its mapping is what the pump hands it
    that places its material: the same processor (address and a live weak
    handle, so a new one at a dead one's address is new), the same lag
    (`insertLin[k]`, QBX-426) and the same feed (the plan's `feedEnabled`
    and the track's `sequenced`), compared against the mapping it was LAST
    RENDERED with (`renderedMap_`, swapped in by the first block rendered
    under each adopted plan, so plans adopted without a block in between do
    not count). Only a processor that is new to the pump's run, or whose lag
    or feed moved, forgets continuity and chases at the end of the queue as
    QBX-436 said: its material position moved. That includes a lag that
    shrinks by at most `kLiveCatchUpMaxFrames`, which the slot's own rule
    (plugins inv. 45a) would otherwise take for a live catch-up; a lag
    change past that bound, or backwards, the slot would reposition by
    itself anyway (`mat = startPos - autoLag_ != lastEnd_`). A seek, a wrap,
    a transport edge and `requestReposition()` keep nothing and forget every
    processor, as before. The re-chase it replaces cost every staying
    instrument up to a 4 s pre-roll at every arm or disarm of ANOTHER member,
    in the one block before the clock (11 - 48 ms of a ~42 ms lead: QBX-443's
    starved ring and dropped block), and a staying note held past the 4 s cap
    came back at another PHASE (QBX-449: 0.152 at 242689 on Stay's channel in
    `live_flip_staying_member` / `_folder` on main b3f6a602). A plan adopted
    by the pump and rendered one block BEFORE its `requestPlanReposition()`
    arrives (the two are separate atomics) is that processor's last-rendered
    mapping already: a processor whose lag moved then met the move in that
    block through its own continuity rule (a reposition, or within the
    catch-up bound a catch-up), and the kept reposition leaves it there.
    NOT COVERED, left to QBX-440: the DEPARTING member's own disarm seam when
    members stay (shell inv. 97 item 3 LIMITS (2)/(4)) - Flip's / Fold's
    channel in those two cases at 146432 and 242688 has no sine window. Nor
    QBX-455, found by this gate and pre-existing (main's pump 1 run in 12):
    the staying track fading in from 0 at the disarm plan's first block when
    the departing member's flux was gated on the entry before - the ring's
    fade state, not a processor's continuity (the phase is unchanged).
    (Correction 2026-12-18: QBX-455 is fixed - inv. 13, AMENDED BY QBX-455.)
    Gates: `playback_test` "QBX-449: a kept plan reposition does not re-chase
    a kept run" (a kept processor not reset and no pre-roll; a lag shrunk by
    2048 reset; a `requestReposition()` resets both) and Stay's sine-predictor
    window through both disarms in `live_flip_staying_member` (A) and
    `live_flip_staying_folder`.
    AMENDED BY QBX-443 (2026-12-18, the author's decision
    `live-flip-chase-early-missed-block-is-a-bound`): a processor a kept
    reposition DOES re-chase (its mapping changed: a flip that moves D moves
    a folder instrument's lag 0 <-> 4800) is CHASED WHEN THE PLAN IS
    ADOPTED, not by its next block. `applyReposition()` calls
    `twPluginSlotProcessor::chaseLive(want, rate, insertLin[k])` (plugins
    inv. 45a as amended): the same reset, chase, pre-roll and live
    `requestChase()` the block would have made at its material position,
    with continuity set there, so the block renders only its own frames
    (bit-identical; `earlyChases()`). (Correction 2026-12-22: with the
    pump's join worker running, a live-owned GENERATOR whose mapping changed
    is re-chased THERE instead, and only its track waits - inv. 33;
    `chaseLive()` on the pump is the path without a worker, or with a join
    already in flight.) A processor `chaseLive()` declines (an
    effect, one not live-owned) forgets continuity as before. The kept
    reposition is decided in the call that adopts the plan, a lead (2048
    frames at 1024) plus up to a block ahead of the clock, where the
    block's own chase had at most one lead less a block of wake granularity
    (~42 ms): a reposition-block render took 25 - 33 ms quiet and up to
    48 ms loaded (QBX-443's measurement on main b3f6a602), and the 48 ms one
    reached the ring after the RT had played past it - one or two device
    blocks of the whole live lane at exactly 0. To make "at adoption" exact
    the app publishes the plan and its kept reposition TOGETHER
    (`setPlan(plan, keptReposition = true)` stores the request before the
    generation moves), so no block is rendered under the new plan before
    the request is seen. WHAT IS LEFT IS COUNTED, NOT HIDDEN: a kept
    reposition that chased anything opens an account at `want`; the first
    block committed with the clock not past its start closes it, and if
    that block starts after `want` (a dead block before it, or positions a
    catch-up or the pump's own fall-behind skipped) the RT went without
    `pos - want` frames: ONE `chaseMisses()`, those frames in
    `chaseMissFrames()`. A seek, a wrap, a transport edge or a request
    closes it uncounted; the pump's fall-behind keeps it open, so a chase
    that made the pump late beyond a catch-up is still that chase's miss.
    The clock is read after the render and before the commit, so a dead
    block is never counted in time (the RT reaching `pos` between that read
    and the commit is the one race not seen). Not solved here, QBX-453: a
    chase so slow that the pump falls behind past `kLiveCatchUpMaxFrames`
    repositions every processor and chases again in the block (counted as
    one miss while it lasts). (Correction 2026-12-18: solved - AMENDED BY
    QBX-453 below.) Gates: `playback_test` "QBX-443: a kept
    reposition chases early; a late chase is counted" (a chase taking 1536
    frames of clock misses nothing early and one block at the block; one
    taking 2560 is one counted miss of 512 and no second chase; `chaseLive()`
    then the block is bit-identical to the block's own chase),
    `live_flip_chase_miss` (a forced 100 ms chase is one counted miss and
    the hole is exactly that account) and `live_folder_child_flip`'s
    continuity window under `chaseMissGaps` with `chaseMisses` bounded
    (shell inv. 102).
    AMENDED BY QBX-453 (2026-12-18): THE PUMP NEVER REPOSITIONS A PROCESSOR
    BECAUSE ITS OWN WORK MADE IT LATE. A chase is reset + chase + up to 4 s
    of pre-roll on the pump thread; on a heavy instrument (the QBX-445
    report's prototype synth, ~27x realtime: 4 s in 140 - 158 ms) that alone
    put the next block's start past `kLiveCatchUpMaxFrames` behind the
    clock, the pump took it for a fall-behind REPOSITION, forgot every
    processor (the staying ones too), chased them again in the block - and
    was as late again: 29 consecutive 4 s pre-rolls, ring misses 190, the
    armed track never sounding. So the catch-up bound COUNTS FROM WHERE THE
    PUMP'S OWN DISCARDED WORK ENDED. `noteOwnWorkEnded()` reads the clock
    right after that work - the chases of a kept reposition at adoption
    (`applyReposition()`), a block that repositioned (its processors' chase
    in `render()`) or caught up (their gap render) - and a fall-behind with
    `nextFrame - max(nextPos, ownWorkEnd) <= kLiveCatchUpMaxFrames` is a
    catch-up of the WHOLE gap however long (`excusedCatchUps()`,
    `excusedCatchUpFrames()`, a `[live] EXCUSED CATCH-UP` warning), capped
    at the 4 s pre-roll ceiling (`rate * kMaxPreRollSeconds`): past it a
    reposition renders less than the gap would, and an instrument that slow
    cannot play live either way. Each processor is caught up there through
    `twPluginSlotProcessor::catchUpLive()` (plugins inv. 45a as amended):
    the gap rendered discarded, no reset, no chase, continuity at the
    block - the slot's own 4096 bound would otherwise re-chase it by itself.
    A catch-up's own block renews the excuse, so the catch-up after a chase
    that is itself late past the bound (a slower instrument: at 4x the 4 s
    chase leaves a 48000-frame gap that costs 12000) is excused too and the
    run converges geometrically for anything faster than realtime. Lateness
    from anything else - the OS descheduling the pump, a seek without a
    request - is held to the bound exactly as before: the excuse is a clock
    reading, and a block is rendered without catching up only with the pump
    not behind, so it is past every earlier reading. What the RT goes
    without is QBX-443's account: ONE counted chase miss (the miss account
    stays open across the catch-up). NOT COVERED: a REQUESTED reposition
    that arrives while the pump is still behind past the bound (a second
    arm inside the chase) is not kept (`keepRun` needs the clock inside
    what was rendered) and forgets every processor, as before; the chase
    itself is still synchronous on the pump thread, so the whole live lane
    goes without for its duration (the accepted bound of
    `live-flip-chase-early-missed-block-is-a-bound`) - for an ARRIVING
    track on a kept run QBX-460 moves it to the join worker (inv. 29). Gates: `playback_test`
    "QBX-453: a heavy instrument's own chase never makes the pump re-chase
    it" (deterministic: HeavyGen charges each rendered frame to a virtual
    device clock and a simulated RT pulls through `mixStream()` at every
    block boundary), `live_heavy_arm_chase` (shell inv. 102 as amended).
    MEASURED (playback_test, virtual clock, identical every run): on main
    586653e6 the FIRST arm of a 27x instrument repositioned 21 times in 3 s
    (21 resets, never heard, 137216 frames of the RT silent); a 20x arm
    onto a playing pump looped the same way, and a 4x arm repositioned 4
    times in 4 s and was never heard (the staying track reset 3 times,
    176128 frames dark). Fixed: the 27x first arm is one reposition, one
    reset, one excused catch-up of 5120 and heard 6144 frames after the
    arm; the 20x arm one kept reposition, one excused catch-up of 6144,
    heard after 9216, the staying track never reset and dark only for the
    one counted chase miss (8192); the 4x arm one reposition, one reset,
    two chained excused catch-ups (51200 frames), heard after 58368. (At
    27x a kept arm lands 4039 frames behind - inside the bound - so main
    survives it in this fixture: the queue's lead is spent first.) An
    instrument at 0.8x repositions as before (3 in 14 s): past the cap.
    Sabotage arms and the qxa's numbers: shell inv. 102 as amended.
    A jump INSIDE the covered window needs none: the RT drops what it passed and
    streams on. The reposition is applied BEFORE the ring slot is claimed, so a
    full ring cannot lose it — which matters most in the case a reposition
    creates, where the ring is full of the run being abandoned.
    AMENDED BY QBX-530 (2026-12-30) — A RESTART NEITHER STARVES THE RT NOR
    LOSES THE INPUT. The ring keeps `kCapacityFactor` (3) x depth physical
    slots; `depth()` still bounds the CURRENT run (`pending()` counts it
    alone), so the new run is written beside the abandoned one at once.
    Before, the pump could write nothing until the RT's next callback had
    dropped the abandoned entries, and that callback found nothing: a block
    of the whole lane at 0 at every stopped restart (traced in
    live_rederive_audio: drops 4, starved 1, every run). And the run's
    monitored input is given back: the run and the consumer's claim count
    are one atomic word, so `setRunCounting()` returns exactly the frames
    the RT will never play (the consumer claims an entry before it plays it
    or drops it as passed - `claimHead()`); the pump asks each stream source
    at the new run's first block to serve again what it delivered into
    those entries (each block is tagged with its ring entry,
    `tagBlock()`), less the frames the RT starved through since
    (`audio::liveRestartReplayFrames()`), and the bridge serves them before
    anything new (`CaptureBridge::rewindLive()`). The input keeps its
    depth: monitoring latency and the standing margin (QBX-529) unchanged
    across the restart (the author's rule, QBX-530). Counted in
    `restartReplays/restartUnplayed/restartReplayed/restartStarved` and the
    bridge's `inRewinds/inReplayed/inShort/inMargin`; gated by playback_test
    (QBX-530 and the amended QBX-519 block), record_bridge_test (h) and
    live_rederive_audio section A. NOT AT A SEEK (QBX-545, inv. 34 (e)): a
    ticketed seek's reposition at the real clock counts what it drops with
    the seek and replays nothing. A partly played entry counts as played:
    the rest of it, dropped at a restart, is not given back (an entry
    longer than the RT's callback only).
    AMENDED BY QBX-214 — A SMALL FALL-BEHIND IS A CATCH-UP. While playing, with
    no request and no play-state change, `0 < nextFrame - nextPos <=
    twPluginSlotProcessor::kLiveCatchUpMaxFrames` (4096) moves the position to
    `nextFrame` and counts `catchUps()`, and does NOTHING else: no new ring run
    (everything queued is behind; the consumer drops wholly-behind entries
    itself) and no `forgetContinuity()` — the processors' own catch-up rule
    (plugins inv. 45a) sees the jump and keeps their state. A larger jump, a
    seek back, a wrap, a request and a start/stop remain repositions, so
    `repositions()` still means "the run was abandoned"; a late pump shows up in
    `catchUps()`, which L1a T2 reports and bounds so a gate can still see it.

18. THE LIVE LANE REQUIRES DEVICE RATE == PROJECT RATE, and `openLive()`
    REFUSES otherwise (-1, one log naming both rates, `liveRateRefusals()`, and
    the device closed again iff the frozen lane is not using it). The lane's
    entries are stamped in PROJECT frames and summed straight into the device
    buffer; the frozen lane has a resampler at this seam and the live lane has
    nowhere to put one, because a resampler makes an entry's frame count
    fractional while an entry has to carry a position. KNOWN DEBT — the
    resolution path is a device-frame-stamped ring, or opening the device at the
    project rate (ASIO, proposal 35). The author chose the second (2026-11-09):
    on macOS the CoreAudio backend now switches the device's nominal rate to the
    project rate when it opens it (QBX-293, devices CONTRACT), so the refusal
    remains only for a device that does not offer the rate or will not let it
    be set. WASAPI shared mode still opens at the mix rate.
    WHAT THE SPEAKER ASKS FOR (QBX-296). `ensureDeviceOpen(rate)` asks the
    backend for `rate` only when `tw303aEnvironment::deviceAtProjectRate()`
    (the per-project property `deviceAtProjectRate`, default on); off, it asks
    for none (0), the device keeps its own rate, the frozen lane resamples and
    this refusal applies. `probeOutputDevice()` ALWAYS asks for none: it only
    checks that the device opens, and a rate there made every start of qbx set
    the Mac's output to 48 kHz. Gate: `device_rate_request`.

18a. THE PUMP PANS PER CHANNEL, and a PANNED MASTER is a lane Closure
    (proposal 49 D6, M2). The fader call passes the output channel and the
    width (`twGainStage::applyGain(..., c, nch)`, required arguments, trap T5),
    so a monitored track is panned by the same arithmetic as its frozen pages.
    `twMasterChainState::pan` is read by `checkMasterShape`, which answers
    `laneClosure("the master lane is panned")` for any non-zero value (T6):
    a constant pan is linear, but "a scale is a fader, faders grow curves".
    **Since M3 `twMasterChainState::panAutomated` is a SECOND term**, and it is
    not folded into the first: a master `self:Pan` lane whose curve happens to
    read 0 at the plan's instant would otherwise pass a `pan != 0` test and be
    monitored unpanned for the whole run. The closure reason names which one
    fired (`"the master lane's pan is automated"`), because a refusal that
    cannot say why is one nobody can act on.
    Gates: `qxa.monitor_pan_live`, `qxa.master_pan_closure`, and the
    `playback_test` row "49 T6".

19. THE METRONOME IS A LIVE-LANE SOURCE, GENERATED BY POSITION (proposal 21
    L5, `twmetronome.h`). `twMetronomeSource` is a `twLiveInputSource` and
    nothing else: it is never a component, never in the frozen graph, and
    therefore NEVER IN A RENDER — `SLiveMonitor::suspendForRender()` drops every
    lane, so a project rendered with the click on is byte-identical to the same
    project rendered with it off (`metronome_render_identity.qxa`).

    It is a PURE FUNCTION OF THE BLOCK POSITION out of an immutable tempo /
    time-signature snapshot. There is no "next click" cursor to get out of step
    with a seek, a loop wrap, a reposition or a count-in, and a click straddling
    a block boundary is completed by the next block because both blocks compute
    the same answer for it. A tempo or level edit builds a NEW source and
    republishes the plan — the same discipline the plan's gain envelope and
    channel map follow — and `pull()` is allocation-free (the two click
    waveforms are rendered once, in the constructor) and takes no lock.

    The beat length is a REDUCED RATIONAL and `frameOfBeat(k)` is ONE floored
    division, so beat k is never the accumulation of k roundings. The beat is
    one note of the time signature's DENOMINATOR (a quarter in 4/4, an eighth in
    6/8) and the accent is beat 1 of a bar, which is what every DAW's click
    does.

    THE ACTIVE RANGE `[rangeStart, rangeEnd)` is what makes "exactly N bars of
    click" a property of the waveform rather than a race: the pump renders one
    to two blocks AHEAD of the RT, so a count-in ended by a "stop clicking now"
    call would always let the downbeat past its end through, and the count would
    be N*beats or N*beats+1 depending on the box.

20. `twLiveMixRing::framesDelivered()` COUNTS FRAMES THE RT ACTUALLY SUMMED,
    cumulatively (proposal 21 L5). It is the only wall-clock-free measure of how
    far a STOPPED live lane has got — while stopped there is no engine clock and
    no root page, so the ring IS the transport — and it is what a count-in ends
    on. A QTimer would measure the Windows scheduler (15.6 ms of granularity)
    against a beat grid the same gate asserts to within 38 frames.

    MEASURED CONSEQUENCE OF INVARIANT 17, first seen from the outside here
    (proposal 21 L5). A live lane coming up on a STOPPED->PLAYING transition
    costs exactly one reposition: the pump starts at the locator while the
    engine clock is still invalid and delivers audio for it, the frozen lane
    then primes and publishes, and the pump repositions onto the publication -
    abandoning a run whose queued entries the consumer drops. At
    `SMARAGD_REVAL_WORKERS=1` on the reference box the audio at frame 0 came out
    EARLY in about **1 run in 50** and was swallowed in the other 49, with a
    **~5087-frame (106 ms) hole** after it either way; the steady stream after
    that is exact to five frames. A monitored INPUT pays the same cost and
    simply has no onset to make it audible, which is why it took a metronome to
    see it. It is the model's price, not a defect — recorded so the next reader
    does not diagnose it twice.

21. THE CLOSURE SUPPRESSION DROPS THE SUM, NEVER THE PULL (proposal 45 M3).
    `setLiveMasterClosure(true)` says the pump renders the master itself, so
    the frozen root page is the SAME arrangement unprocessed and must not be
    ADDED. It must still be PULLED. `renderCallbackBody`'s `frozenPlaying`
    gates three separate things - `engine->pullBlock()`, the position
    publication plus the engine-clock stamp at the bottom of the callback, and
    the live gate's position authority (`gate.haveRoot`, `gate.wantPos =
    blockStart`) - and only the AUDIO may stand down. The suppression therefore
    zeroes the planar scratch after the pull; folding `closureLive` into
    `frozenPlaying` instead is what the first implementation did, and it STOPS
    THE PLAYHEAD, because the transport position is published from
    `engine->currentPosition()` AFTER the pull. Measured: the demand position
    stayed at 0 for a whole 5.2 s run, `SLiveMonitor::pumpDemands()` re-demanded
    page 0 for ever, the pump's frozen-input misses climbed to 62 against 4, and
    the unarmed tracks were LOST - raising one by 12 dB moved the captured
    output by 0.46 %, against the 41 % the closed form calls for. Design D4b
    framed this as processor ownership; the CLOCK is a second thing the frozen
    lane owns, and it did not anticipate that.

    AMENDED BY QBX-320 (remedy 3) - A DISCARDED MISS KEEPS THE CLOCK RUNNING.
    The other half of the same fact: the pull is kept for the CLOCK, so a pull
    that comes up SHORT under a Closure stopped the playhead for the missing
    frames - the very failure this invariant was written against, in miniature
    (a block of silence in the monitored ring and a block of latency). Its
    audio was going to be zeroed anyway, so `renderCallbackBody` now advances
    the engine across the shortfall (`AudioEngine::advanceWithoutAudio`, RT
    pull thread, wrapping at the cycle end exactly as the pull does) and counts
    it (`frozenDiscardedMissFrames`) instead of noting a stall. Outside a
    Closure a short pull is still a stall - the arrangement's own audio is
    missing there and the playhead must not run past it - and inv. 16b repays
    it. Gates: `qxa.closure_miss_keeps_clock` (a forced miss under a Closure:
    no gap, `stallFrames` 0) and `playback_test`'s advanceWithoutAudio case.

    AMENDED BY QBX-522 - EXCEPT AT THE LANE'S OPENING, WHERE THE COPY FADES
    OUT. The suppression dropped the frozen copy HARD at the first block of a
    lane that opened under a Closure, while the ring - the whole master -
    came in from 0 over its first fade-in: the WHOLE MIX dipped to 0 over
    2.5 ms at every arm that opened the lane with a master insert
    (`live_arm_closure_seam`, main 2641cee4: fitted amplitude 0.177 of 0.315
    on the arming track, 0.169 on an unarmed one, the sine residual 0.295).
    Outside a Closure the engine's arm seam crossfades the page (QBX-444);
    under one `setLiveSeam` is given nothing, by design (the ring is not
    summed onto the page). So `openLive()` arms `closureOpenPending_`, and
    while it is armed a block that finds `closureLive` with a root page holds
    a frozen copy back (`cbFrozenHold_`) and adds it at 1 - d/N against the
    ring's d/N, frame for frame from the frame the ring first summed
    (`twLiveStreamStats::firstSummedAt`); before the ring brings anything the
    copy plays at unity (the ring adds nothing there). Two copies of one
    signal sum to it exactly. THE COPY IS THE PAGE THE DEVICE WAS HEARING,
    not the pull's: the re-root below the master (inv. 21's own section,
    property 6) drops the held page, so `pullBlock` keeps it instead, with
    the read-ahead it was served at (`AudioEngine::readRerootFadeSource()`,
    generation-checked, passthrough only), and the speaker releases it once
    the seam is settled. The re-root's own page is the bus sum - it misses
    the master's chain and the arriving track - and faded out it left the
    arriving track dipped and an unarmed one at the master's 1/gain over the
    fade (0.563 and 0.767 measured); it is used only where the kept page does
    not reach. The seam is owed once per opening: any ring sum that is not
    this case (no Closure, no root page, a fade already under way) settles
    it. Counted: `twSpeaker::closureOpenFades()`, appended to
    `SLiveMonitor::describe()` as ` closureOpenFades=`. An arm INTO an open
    Closure lane needed nothing: measured on main, the arriving track played
    from the pump's join at `want` sample for sample what its frozen input
    carried (inv. 29) - no step, no double. Gate: `qxa.live_arm_closure_seam`
    (two sines, a 2.0x master; a 96-frame least-squares amplitude window
    within +-3 % and the sine residual under 0.01 on each channel through the
    opening arm and four flips of the other track; sabotaged: the seam never
    armed - 0.177 / 0.169, the counter 0 - and the bus sum faded out instead
    of the kept page - 0.177 / 0.242). NOT COVERED: the LAST disarm (the
    lane closing) stalls the clock for the cold re-root back (property 7,
    ~10000 frames there, accepted); a lane that opens linear and enters a
    Closure later (a master insert while monitoring); the resampling path
    (device rate != project rate) keeps the hard drop.

22. THE HAND-BACK TAIL IS PRE-RENDERED BY THE PUMP'S WORKER, AND THE PUMP
    NEVER RENDERS A DEPARTING MEMBER AFTER IT HANDED IT OFF (QBX-454, design S;
    the author's `handback-tail-is-pre-rendered-no-second-renderer`). During a
    disarm while playing the departing members used to be rendered by the pump
    as the tail on the very instances the freeze path was re-freezing: each
    freeze render moved the generator's run, the pump's next tail block
    repositioned and pre-rolled up to 4 s ON THE LIVE THREAD - a phase step in
    the ring's own copy (QBX-445: 0.087 / 0.150 / 0.160 at the ring-side block)
    and late blocks that starved every live track (QBX-440: the staying track
    lost 1024 - 2049 frames under a latent departing chain; with a ~27x
    instrument the staying track went dark to the end).
    A HAND-BACK PLAN names the departing top-level members in
    `twLivePlan::tailTracks` and carries their `twLiveTail` (twlivetail.h) -
    over a linear master and, since QBX-527, under a Closure, where
    `tailParent` is the master node and the tail's buffer is summed before
    the master chain (the monitor's side: shell inv. 97 item 3 (k) as
    amended).
    `finalize()` derives `tailMask` (those tracks and everything below them)
    and `tailParent` (the one track that sums them; -1 when one of them IS the
    output) and drops a tail whose tracks do not share it.
      HAND-OFF. On the call that ADOPTS such a plan, before the pace
      (`decideTail()`), a PENDING tail is handed to the pump's TAIL WORKER at
      the position the pump renders next (`want` after a kept reposition or a
      catch-up) - a lead before that block is due. Not playing, or a
      reposition that leaves the timeline (a seek, a wrap, a transport edge, a
      request), and it is cancelled instead. From that call on the masked
      tracks are the TAIL's in the owner table (inv. 38), and by inv. 43's
      one rule the pump renders, repositions, pre-rolls, carries and applies
      the transport to none of them. One exception is part of the rule:
      at the hand-off plan itself, the tail not running yet, their delay
      lines and frozen inputs ARE carried, so the worker continues them;
      once it runs they are the worker's, in the plan it was handed off
      with. (Until QBX-500 this was a list of six pump paths that each
      tested the mask - the block, `applyReposition()`, an excused catch-up,
      the transport application, the kept-mapping map, `carryLatencyState()`
      - with three more in the code alone: `decidePreRoll()`, `decideJoin()`
      and the join's adoption scan.) The kept-mapping map still leaves the
      masked tracks out by MEMBERSHIP (`isTailMember()`): it records the
      mappings the pump renders under a plan, and a departing member's never
      comes back to it.
      THE WORKER (`twLiveTailWorker`): one raw std::thread per pump, started
      and joined with it; `markLiveThread()` (it renders processors that are
      still live-owned, plugins inv. 45, and a freeze from it would answer
      silence) and Qt-free (`twQtFreeScope`, THREADING.md rule 1). It renders
      the masked tracks with `twlive::renderLiveTrack()` - the pump's own
      render, lifted into twliverender.h with its per-thread state
      (`twLiveRenderState`) so the two cannot drift - block by block from the
      hand-off, ahead of the clock, and sums the tail tracks into the tail's
      buffer at the parent's width with the parent's channel clamp. Per-track
      state (the plan's scratch, its delay lines) is partitioned by the mask:
      no track is rendered by both threads. It NEVER pulls an input (a device
      stream is the pump's alone): a departing monitored input ends at the
      hand-off and its chain rings out on silence. The buffer is allocated on
      the main thread: the 4 s tail cap (kMaxPreRollSeconds) rounded down to
      whole blocks, at the sum's width - ~1.5 MB for stereo whatever the
      number of departing members. It ends at the cap with its last
      `fadeFrames` faded out, or earlier once silent for 1 s when nothing it
      renders is a generator (the monitor decides; a held or sequenced note is
      never silent for good). The job posted to it is the tail and the plan
      (the worker holds the plan; the plan holds the tail; no cycle survives
      the job).
      THE BUFFER IS THE TAIL'S RECORD (QBX-505, plan 61 M6; invs. 44-46):
      a STREAM record (a sum has no material offset), `twLiveTail::record()`,
      indexed by the block position the pump plays it at, its run from the
      hand-off's position (a restart, inv. 31, begins a new run at the
      restart's position: `restartAt()`). Its one writer is the tail's
      renderer - the worker, or the pump holding it (inv. 34's
      `pumpTake()`) - which assembles each block's sum (and the cap's fade)
      and then writes it at the frontier, then PUBLISHES it (`written()`,
      release). The pump reads it only through those published bounds,
      [`startPos()`, `startPos() + written()`) (`heldAhead()` /
      `readAhead()`): never at or past them, never before the run.
      PLAYING IT. The pump sums the tail's block at `tailParent` where the
      masked children were summed (the same unity sum, the same clamp), writes
      it as the FLUX (once, for every masked flux track), and a masked output
      publishes it itself. It commits a tail block only with the NEXT block
      published too (or the tail complete); while the RT still has a whole
      block queued before the block due (`pos - nextFrame >= block`) a block
      not yet there is WAITED for (`waits()`), never rendered without, so the
      staying members lose nothing. Past that: THE RUN-OUT FALLBACK - the
      block it has is played with its last `fadeFrames` faded out, the tail is
      cancelled and counted (`runOutFades()`; `starved()` when not even that
      block was there: the one hard edge, reachable only at the first block).
      CANCELLATION. A transport edge cancels a pending or running tail: none
      of it is played from there and the worker stops at its next block. A
      seek, a loop wrap or a `requestReposition()` away from the timeline
      RESTARTS it while the worker holds the members, and ends it only once
      the monitor has claimed it (QBX-481, inv. 31; it used to cancel it in
      every state). A kept reposition (a republish on the same timeline), a
      request made while the clock is still on the timeline being played, and
      a catch-up keep it.
      A plan that drops a tail the worker still renders cancels it and waits
      for the worker's block in flight (a backstop: the monitor never
      publishes one before the worker is done, shell inv. 97 item 3 (k)).
      That wait is a COUNTED pump wait (QBX-542, plan 61 O8):
      `tailAdoptWaits()` counts the adoptions that found the worker inside a
      block, `tailAdoptWaitExpiries()` those whose budget
      (`twLiveTail::kAdoptWaitSpins` yields) ran out with the worker still
      in it, the adoption going on (0 and 0 in the product; describe()'s
      `tailAdoptWaits=` / `tailAdoptWaitExpiries=`). It is a counted wait
      for the sweep's park too (`blockedWaitsForTest()`), and takes no
      forced timeout. Gated by `playback_test` "QBX-542" (stepped, the
      worker parked inside its block on one extra thread): no park - no
      wait; released on the count - one wait, the worker out of its block
      before the wake returns; released only after the wake - one wait and
      one expiry, under the seam's hang limit and the product's budget.
      COUNTED: `tailHandoffs()`, `tailCancels()`, `tailWorkerBlocks()`; per
      tail `framesRendered/Played()`, `waits()`, `runOutFades()`, `starved()`;
      process-wide `twLiveTail::totalFramesPlayed()` / `totalRunOuts()`
      (assert-render-policy's `minTailPlayedFrames`, `tailRunOuts`).
      BUILT TO BE REUSED (QBX-460, `live-heavy-chase-off-critical-path`): an
      arriving track's chase off the pump's critical path is the same shape
      run the other way - a job the pump posts at a block boundary, rendered
      ahead into a buffer the pump plays, the processors handed back.
      DONE (QBX-506, plan 61 M7): the tail is the DEPARTING member of the one
      live worker job (inv. 29's job rule, twlivejob.h), the tail worker's
      instance holding it alone; only a Departing member is claimed for the
      freeze side (`claimForHandBack()`).
    Gates: `playback_test` "QBX-454" (deterministic, the worker stepped on the
    test thread, QBX-453's virtual device clock): (1) the RT's output through
    the hand-back BIT-IDENTICAL to the pump rendering the departing member
    itself (122880 frames, 0 differ) and the pump rendering it on no block
    after the hand-off (0 frames, 0 resets); (2) a buffer capped at 8 blocks
    ends in the worker's fade to the staying member alone (largest step
    0.0021 where a cut steps 0.25); (3) a worker that stops after 3 blocks:
    the pump waits (2 wakes), then fades out its last block (one run-out, the
    staying member never dark, largest step 0.0021); (4) a seek forward into
    the rendered range (QBX-481: now a restart, inv. 31's gates); (5) a 27x departing instrument
    released to a freeze path that renders it twice between the pump's
    blocks: the staying track never dark, never reset, no reposition, and the
    pump renders the heavy one never. End to end: shell inv. 97 item 3 (k).
    NOT COVERED: a departing member whose input is a device stream renders
    silence for its input from the hand-off (a monitored input ends there)
    - no case monitors an audio input through a disarm while playing
    [NC-22.1]; a worker slower than the pump's slack at the FIRST block
    (`starved`) is counted, not faded [NC-22.2]; the early silence end is
    unit-untested (no case has a generator-free departing member) [NC-22.3];
    a departing member with frozen inputs (a folder's unarmed children:
    read with the pump's try-lock, a miss silence and counted,
    `frozenMisses()` on the tail) is swept since QBX-541 [NC-22.4].
    SWEPT (QBX-498, inv. 37): a worker slower than the first block is the
    forced-timeout cell `departing.inblock.seek.timeout` (passes since
    QBX-513: its P2=1000 P3=1 was inv. 37's withdrawn D3, a fixture
    artefact - the staying latent chain's own latency missing from the
    sweep's plans, so the pump's pre-roll left it out). A departing member with frozen
    inputs is `frozen.steady.disarm` (QBX-541; passes): heavy plays an
    unarmed child's frozen pages and no note of its own, then departs; the
    RT hears it without a gap through the hand-off, the claim and the
    re-summed page, and, held beside the pin, the tail's record carries the
    frozen material up to the pages' end and silence from exactly there
    (its reads past the last page: every such block counted once in the
    tail's `frozenMisses()`, none in the pump's). Sabotaged: the tail's
    render state not counting its misses fails that cell alone. Not in the
    sweep: a device-stream input, a generator-free departing member (the
    fixture has neither); each item's label is in the register below inv. 46.

23. A BUSY PAGE CACHE AT A PAGE CROSSING IS NOT A MISS (QBX-464). The RT's
    page lookup (`updateFrozenPage()`) is `twComponent::getPageIfExists()`, a
    TRY-lock on the root's state mutex, which every demand worker installing a
    page and the readahead walking the cache take too - most often exactly
    while a re-freeze runs (an arm, an edit, a read-ahead flip). Inside a page
    a busy lookup costs nothing: the held page covers the position. At the
    CROSSING into the next page nothing is held, and the pull came up short:
    the frozen lane silent for the rest of the block and, outside a Closure,
    the engine clock stalled (inv. 21's clock half), so the live lane after it
    played that many frames late (inv. 16b repays the input backlog, never the
    gap). Main CI at b06b7ac9 measured it in `live_folder_instrument_lag`'s
    constrain-on section: `Page MISSING wants=262144` while the readahead had
    computed to 458752, the block [261888, 262912) short by 768, and the onset
    difference measured across the stall 52800 + 768.
    So the pull thread LOOKS AHEAD: in the last quarter of the held page
    (steady state, `heldStillCovers`) it looks the next page up with the same
    try-lock until it holds a valid one (`nextFrozenPage_`, with its root and
    generation), and again whenever that one has gone stale or been
    repurposed; a busy attempt keeps what it had. A crossing whose OWN lookup
    finds the lock busy takes that page in place of nothing and feeds it to
    the SAME adoption ladder a lookup result goes through - the fast path when
    it is current, proposal 16's stale fallback when an edit made it stale,
    the flip hold and the live hold (QBX-438) exactly as for a looked-up page
    - so it is served as the lookup would have served it. Only when busy: a
    lookup that ran is the authority on what the cache holds. Root changes,
    seeks and read-ahead flips drop it, and a page from another root, another
    start or another generation is never used. Counted process-wide:
    `AudioEngine::busyCrossingsServed()` (printed by `assert-frozen-lane`,
    APPENDED field `busyCrossingsServed=`). The same failure at a RE-ROOT's
    first blocks is property 8's handoff (QBX-325); this is the steady-state
    half.
    Gates: `playback_test` "QBX-464" (the lock made genuinely unavailable by
    `CacheLockForTests` on another thread for the crossing pull): (A) the next
    page current - the crossing served whole, the clock +1024, as a current
    page and counted; (B) an edit after the look-ahead saw the page (its
    re-freeze slowed down) - served whole with the pre-edit audio as the
    STALE fallback, never as a current page, and the re-frozen page replaces
    it with no dropout. End to end: `live_folder_instrument_lag`, exact bounds
    kept.
    NOT COVERED: a crossing while the held page is itself stale (an edit
    whose re-freeze has not reached the playhead) looks nothing up ahead and
    misses on a busy lock as before [NC-23.1]; a cache lock held across the
    whole last quarter of a page (no attempt succeeds) misses as before
    [NC-23.2]; a lookup inside a page whose held page was dropped (a seek, a
    flip, a generation change) has no look-ahead [NC-23.3].
    SWEPT (QBX-498): not in the sweep - the frozen-page lookup is the RT's,
    outside the live lane's owners (the register's plan 61 §7 entry).

24. A CHAIN THAT STARTS OVER IS PRE-ROLLED BEFORE ITS FIRST BLOCK (QBX-442;
    the author's `live-latent-effect-is-pre-rolled-at-arm`). A live latent
    effect never starts on silence or on stale state. Before the fix the pump
    never pre-rolled a live-owned effect (plugins inv. 40's pre-roll is the
    freeze path's: `effectPreRoll_nolock()` answers 0 for a live-owned slot),
    and a run with no continuity carried on from whatever the plugin's buffer
    held: at an arm the tail of the last FROZEN page the freeze path rendered,
    seconds away (Flip played 4800 frames of other material, then stepped:
    residual 0.123 at 103104), and at a RE-ARM an emptied ring (the freeze
    path's out-of-order pages reset the fixture, which asks for a restart on
    every reset, and the slot's latency poll honours it): Flip silent
    194671+4689 (+9489 at 9600), every run.
    So `applyReposition()` decides, at every reposition, which tracks START
    OVER at `want` (`decidePreRoll()`): after one that leaves the timeline (a
    seek, a wrap, a transport edge, a request: no keepRun) every track the
    pump renders; on a kept run (an arm or disarm of another member while
    playing) a track none of whose processors the pump rendered under the
    plan before (`renderedBefore()`: an arrival). Each needs own latency +
    alignDelay, plus its parent's need when the parent starts over too; K is
    the largest need, capped at kMaxPreRollSeconds and at `want`. A track
    with no need is not rendered, nor a parent whose live child does not
    start over (it would sum that child's stale scratch). The set's
    processors are forgotten - not chased early: the pre-roll's first block
    is their reposition, a generator chasing at `want - K` - and their chains
    are rendered over [want - K, want) right there (`runPreRoll()`,
    `twlive::renderLiveTrack`'s preRoll mode: no input pulled, live children
    only from the set, frozen inputs read plainly with no page retained, no
    crossfade advanced and no miss counted, no insert handed its history),
    the output discarded. At `want` every insert, bypass line and alignment
    line of the set then holds what an uninterrupted run would. It is the
    pump's own discarded work (inv. 17's excuse, QBX-453) and opens the miss
    account like a chase (QBX-443). A track that only MOVED its mapping on a
    kept run is not in the set: its chain kept rendering, so its effects are
    refilled from the bypass line instead (plugins inv. 72), and its
    generators chased early as before (on the join worker since QBX-482,
    inv. 33). A seek, a wrap or a transport edge
    zeroes every bypass line's `timeline` count first, so no refill reads
    another timeline's frames as this one's input. That guard bites only for
    a track left OUT of the pre-roll set after such a reposition (a parent
    whose live child is masked by a hand-back tail): every track in the set
    has fed its line at least the refill's length by its first block, and a
    sabotage that skips the zeroing passes every gate below. (Correction
    2026-12-30, QBX-502, plan 61 M4: the lines are stream RECORDS now (inv.
    44-46) and `timeline` is the record's count of the frames it holds for
    the timeline being rendered, zeroed by `leaveTimeline()` - on every line
    of a track the pump renders, the alignment lines too - and carried with
    the frames; `twLiveInputHistory` offers only those (inv. 46). The zeroing
    is gated directly now: `playback_test` "QBX-442 (3)" asserts that after
    the seek Stay's alignment record counts exactly the frames written since
    while it still holds those from before, and the sabotage that skips the
    zeroing fails it; "QBX-502 (T)" holds the record's own rule.) Counted:
    `LiveGraphPump::preRolls()`, `preRollTracks()`, `preRollFrames()`.
    The latent ARM SEAM the pre-roll exposed is fixed with it: a latent
    track's arm moves the root's path latency, so the read-ahead FLIPS where
    the page that drops the track lands, and the flip's fade (old page with
    the track into the new alignment's without it) is the arm seam - but the
    pull did not report it (the flip clears the page in hand, which the
    adoption branch's seam test needs), the ring did not restart its fade-in
    and the arriving track doubled for one crossfade (0.297 against 0.157).
    `maybeFlipReadAhead_()` now reports it (`liveArmSeamStarted()`) when the
    flip carries the page across the arm epoch.
    Gates: `playback_test` "QBX-442" (closed-form material through an arm, a
    restart while live, a seek back and a re-arm after a foreign render);
    `live_flip_staying_latent` (Flip's channel through its second arm, gap,
    level and sine windows, constrain off and on, 4800 and 9600);
    `live_latent_rearm_siblings` (a restart while live, a re-arm inside the
    hand-back tail, a seek while armed, a track inside a folder).
    NOT COVERED: an audio-input track's latent effect at an arrival is
    pre-rolled on SILENCE (the device stream before the arm is not kept)
    [NC-24.1]; a positional source is not pulled in a pre-roll [NC-24.2]; a
    parent left out of the set (a staying child) starts as before, with its
    effects refilled [NC-24.3]; the pre-roll runs on the pump thread, so a
    heavy chain lengthens the arm's discarded work - on a kept run while
    playing QBX-460 moves it off the critical path (inv. 29: the join worker
    pre-rolls the arriving tracks), so what stays on the pump is a seek's, a
    wrap's, a transport edge's and a first arm's [NC-24.4].
    SWEPT (QBX-498, inv. 37): a seek that cancels the join mid-block -
    `rechased.cancelled.*`, `arriving.cancelled.*` - pre-rolls the staying
    latent chain like any seek. (Correction, QBX-513: the P2=1000 P3=1 these
    cells were pinned at, lat silent 1000 frames then a step - inv. 37's D3,
    listed as a defect by QBX-498 - was the FIXTURE's: the sweep's plans
    never ran computeLatency(), so lat's ownLatency was 0 and this
    invariant's need (own + alignDelay) left LatFx's 1000 out at every
    reposition; where heavy's chase was on the pump the hole fell in a
    pump-class block. The fixture now sets it; 25 cells re-pinned, P2 and
    P3 cleared. Sabotaged - the need without ownLatency - the 25 cells
    measure the old signature again, no other cell moves. In the product
    the chain is pre-rolled at a cancelling seek, GATED BY
    `live_join_cancelled_staying_latent`: no silent run on the staying
    track, the log's chain pre-roll over [want - own, want); sabotaged the
    same way, a 2976-frame hole at the seek in both its reference and its
    cancel, or, the term dropped only while a track is not the pump's, in
    its cancel alone. A hole at a seek target shorter than one callback
    (1024 frames) is never heard - the RT adopts the seek run one callback
    past the target (inv. 34 (e)) - so that case's latency is 4000: at
    1000 it passed with the term removed.)
    An audio-input track and a positional source: not in the sweep (the
    register's labels).

25. A RESTART INSIDE A CHAIN PRE-ROLL RUNS THE PRE-ROLL AGAIN (QBX-476;
    plugins inv. 73 (c)). inv. 24's pre-roll is many renders, and the slot's
    lock is free between them, so the latency poll may honour a restart
    there (a request the arm's or the freeze path's own reset raised -
    `tw.test.clap.latency` and iPlug2 plugins ask on every reset). The
    restart empties a latent effect the earlier blocks had filled; the later
    blocks hand no input history (inv. 24), so nothing refills it, and the
    track played the lost frames as silence at `want`. Measured before, on
    the QBX-476 branch's first fix, under load: `live_flip_staying_latent`
    (C) Flip silent 2953 frames at 98423 (its first arm; a restart 3 ms
    after the pre-roll of [88704, 98304) began), 1 run in 14. So
    `runPreRoll()` reads `twPluginSlotProcessor::restartsHonoured()` (every
    slot, process-wide) before and after the pass; when it moved, the set's
    processors forget continuity, the set's insert bypass lines zero their
    `timeline` (the second pass feeds them again; an alignment line's
    history is left alone) and the pass runs again - two reruns at most,
    then it stands. A restart of an unrelated slot reruns it too: a
    discarded render, the accepted cost. A restart AFTER the pre-roll and
    before the first block is refilled from the bypass line the pre-roll
    fed (plugins inv. 72). Counted: `LiveGraphPump::preRollReruns()`. Gate:
    `playback_test` "QBX-476" (a restart honoured from inside the second
    pre-roll block, closed-form material from `want` on).

27. A FULL FROZEN MISS UNDER A CLOSURE READS THE RING BY POSITION (QBX-448;
    author, 2026-12-19; amends inv. 13's QBX-447 paragraph). In a callback
    where the frozen lane PLAYS under a Closure but the pull produced nothing
    (a real or forced full miss), the engine stays the live lane's position
    authority: twSpeaker hands `mixStream` `wantPos = blockStart` with
    `twLiveMixGate::enginePos` set and `haveRoot` clear. Remedy 3
    (`advanceWithoutAudio`) advanced the clock for the miss, so `blockStart`
    is the right block, and the ring - the whole master under a Closure -
    plays it; a DEAD entry at its head (one the pump committed after the RT
    had played past it, QBX-447) is dropped as wholly behind, never played
    late in the right block's place. The epoch gate stays OFF in that block,
    as it is whenever no root page was served (`gateEpoch` keys on
    `haveRoot`, which has no page epoch to compare). Measured before, through
    the real callback: the miss block played the dead entry and the block's
    own entry, already in the ring, was then dropped - one block of audio
    BLOCK frames late where the right one was available. OUTSIDE a Closure
    the in-order read is kept on purpose: the clock STALLED for the miss, so
    by position the block would play [blockStart, +frames) now and leave a
    gap after it, whereas in order it plays the head during the stall and the
    next root block realigns (no lasting shift). Gates: `playback_test`
    "QBX-448 ring" (the pure consumer, with and without `enginePos`) and
    "QBX-448: a full miss after a late commit, with and without a Closure"
    (the real callback: Closure - the dead entry dropped, every live frame at
    one offset; no Closure - the dead entry played whole and in order during
    the stall, root-page frames aligned).

28. A D-ONLY FLIP FADES FROM THE PAGE IN HAND (QBX-475; the author's
    `handback-phase-step-is-a-defect`, and D applied at once under the flip
    crossfade, M10).
    A change of D alone flips the read-ahead on epoch 0
    (`twlive::backingFlipEpoch`: no page moved, every page is aligned for the
    graph as it is; "The root is read ahead" item 7), and M8's crossfade
    blends the OLD stream - the page of the old alignment at the old
    position - into the new. `maybeFlipReadAhead_()` looked for that page
    among pages OLDER than the flip epoch (`contentEpoch < fe`), which for 0
    is none: `fadeOldPage_` stayed null and the backing faded in from
    SILENCE over the crossfade, a dip to 0 at the flip's first frame. For
    epoch 0 every page is of the alignment in force, so the page in hand (or
    the cache's at that position) IS the old stream. Measured on main
    0da0d442 in `live_flip_staying_latent` (A) and (C): a latent member's
    disarm moves D at its tail's end (`finishDisarm()` republishes without
    it: 4800 -> 0, 9600 -> 4800), and the re-summed departing track was
    exactly 0 at the flip's first frame and back over 120 frames (sine
    residual 0.064 / 0.054 at 148480 / 149504, 0.090 at 244736; the phase
    and amplitude either side the same - not the jump, which is phase-exact
    for the 440 Hz sine). Constrain on (D does not move) never showed it.
    By the code, every D-only flip while playing had it (a constrain toggle,
    a live member's latency moving D: the backing dipped to silence for the
    2.5 ms fade); only the disarm was measured.
    Gates: `playback_test` "QBX-475" (a ramp root, a D-only flip of 4800:
    every sample old@old, the blend from the page in hand, or new@new, and
    the fade's first frame not silent); `live_flip_staying_latent` (Flip's
    channel through both disarms, sine windows, all four sections).
    NOT COVERED: a D-only flip whose pull starts on a page boundary with no
    page in hand and none in the cache at the old position fades from
    silence as before (the old stream does not exist) [NC-28.1].
    SWEPT (QBX-498): not in the sweep (no D-only flip: the fixture's plans
    carry no backing delay).

29. ONE LIVE WORKER JOB: WORK OFF THE PUMP'S CRITICAL PATH IS A MEMBER OF A
    `twLiveJob`, AND EACH MEMBER HAS A DIRECTION (QBX-506, plan 61 M7, §3.3
    and §3.6; this consolidates invs. 29, 31 and 33-36, which keep their
    numbers below as the rows' detail). What the pump hands its workers to
    render ahead of the clock - an arriving track's chase, a staying
    generator's re-chase, a departing track's hand-back tail - is a MEMBER of
    one job type, `twLiveJob` (twlivejob.h). Every member carries, as
    explicit fields, its DIRECTION, its RELEASE position (where the pump
    handed it over: an arrival's or a re-chase's `want`, a tail's start, moved
    by a restart), its DEADLINE (O9's, inv. 41, for ACCOUNTING ONLY, never for
    picking: an arrival's is `want`, a re-chase's the end of inv. 33's bound
    as the job controls it - `want` plus the margin's blocks - and a tail's
    the pump's read position) and the RESOURCES it holds (the processors it
    renders).
      THE RULE. From its release to its hand-back a member's processors are
      its job's alone (inv. 38's Join or Tail owner; inv. 43: the pump renders,
      repositions, pre-rolls and carries none of them); it renders ahead into
      a record the pump plays (invs. 44-46) and never pulls an input; the
      pump never waits for a worker's lock (inv. 40); late, it gives up only
      what the overload order allows (inv. 42).
      THE DIRECTION TABLE.
        Arriving   chase, pre-roll and render ahead from `want`; handed BACK
                   TO THE PUMP at its frontier, late when the pump is past it
                   (`twLiveJoin`; the ARRIVING row below, and A SECOND
                   ARRIVAL).
        Re-chased  a staying generator rendered alone, substituted into the
                   pump's chain; it fades out and back in, then is handed back
                   to the pump (`twLiveJoin` with re-chases; inv. 33, 36 (b)).
        Departing  render ahead from the hand-off up to the 4 s cap or
                   silence; handed TO THE FREEZE SIDE through the monitor's
                   claim (`twLiveTail`; inv. 22, its seek and wrap rows 31 and
                   34). Only a Departing member is ever claimed: the hand-off
                   is its direction change, and a member of any other
                   direction refuses the claim (`claimForHandBack()`).
      A CHANGE OF DIRECTION (a disarm of a track a job still renders part
      of, inv. 35/36): the part moves from the join worker's instance to the
      tail worker's by PASSING ITS RECORDS (`attachJoin()`, QBX-505's
      hand-over), and at the job's frontier the processors go to the tail,
      which continues their runs: the part is never rendered by both and
      never chased again.
      TWO WORKER THREADS, ONE INSTANCE EACH (plan 61 A7; the author's
      option A, 2026-12-31): the join worker's instance holds the Arriving
      and Re-chased members, handed in through its slot (A SECOND ARRIVAL);
      the tail worker's holds the one Departing member, built at the
      hand-off and re-posted as the same object around a restart, and steps
      it whatever its state, its answer the job's. So a tail is never queued
      behind a chase.
      THE PICK RULE (M3's, plan 61 §3.6, unchanged): among an instance's
      ready members, the class first by O10 - Departing, then Re-chased, then
      Arriving - and ROUND-ROBIN within a class, one step each; a member that
      only naps ahead of the pump gives its turn to the next.
      THE CAPACITY-MISS ACCOUNT (the counter plan 61 M9's entry criterion
      reads; the author's definition, 2026-12-31). Each step a worker runs
      STAMPS every other member of its instance that was ready meanwhile and
      shares none of its resources (`disjointSteps()`). The PUMP counts late
      frames at its late points - an arrival or a re-chase first heard past
      its deadline (by that much), a join handed back past its frontier (by
      that much, unless first heard there), a tail's run-out or starved block
      (the block), and (QBX-537) a join part a disarm tail plays (inv. 36),
      first heard there past the JOIN member's deadline (by that much:
      `twLiveTail::joinLateFrames()`, counted where `joinGapFrames()` is, on
      the tail's renderer, into the same account, which the pump shares with
      the tail; a member split between the pump and a tail is so counted at
      each side's first-heard point, each part by its own lateness) - as a
      CAPACITY miss when the late member was stamped (ready,
      its resources free, while its worker ran a member it shares nothing
      with: a second worker could have run it), else as a RESOURCE miss
      (`jobCapacityMissFrames()`, `jobResourceMissFrames()`, `jobLateEvents()`;
      describe()'s `jobCapacityMisses=` / `jobResourceMisses=`). A tail's
      WAIT is not a late point: it is the pump waiting with a block still
      queued, before the deadline (inv. 41). Under one instance per worker a
      capacity miss is always WITHIN ONE WORKER (two members of the join
      worker's instance); the tail worker's instance holds one member, so a
      tail's OWN misses are resource misses by construction - its join part
      is the join member's, classified by that member's stamp (the join
      worker's). Diagnostics, as
      every per-job counter (inv. 41): never summed as the oracle.
      Gates: `playback_test` "QBX-506" (twLiveJob on its own: (P) the pick
      order, (S) the stamp - ready and disjoint only, (A) the account's
      split, (F) the tail worker's one-member instance), "QBX-501" (0) a
      capacity miss (B ready while the worker ran A's chase) and (6) a
      resource miss with none of capacity (A alone in its job), "QBX-486/488"
      (QBX-537) a tail's join part first heard past the join member's
      deadline, in the account by exactly its late frames; QBX-488's
      "each processor is chased ONCE" holds the direction change (plan 61
      M7's arm (a), the hand-over forgetting the run, fails it), and the
      sweep's `released.*` / `takenback.*` cells and the `live_handback_*`
      qxa cases the claim (arm (b), a tail left Arriving, leaves them
      unreached and failing). The sweep's log is byte for byte M6's.
      BY DEFINITION (not a coverage gap): the deadline of a re-chase is the
      bound's fixed part, not its chase (the member's own work, which O10
      sheds).
      NOT COVERED: chosen triples of the sweep and a threaded subset under
      load, run continuously, are QBX-536 [NC-29.1].
    THE ARRIVING ROW - AN ARRIVING TRACK'S CHASE RUNS ON THE PUMP'S JOIN
    WORKER, AND ONLY THE ARRIVING TRACK WAITS (QBX-460; the author's
    `live-heavy-chase-off-critical-path`). After QBX-453 a kept arrival's
    chase - reset, chase and up to 4 s of pre-roll (QBX-443's `chaseLive()` at adoption, or inv. 24's chain
    pre-roll) - still ran on the pump thread, so the WHOLE live lane went
    without for as long as it took: with QBX-453's 20x fixture one counted
    chase miss of 8192 frames, the staying track and the RT silent for it;
    `live_heavy_arm_chase` (a 250 ms chase) Stay dark 10240 frames at 218112.
    So it runs the way QBX-454's design S runs a tail, for an arrival:
      THE JOIN. On a kept reposition while playing (`applyReposition()`, the
      call that adopts the plan) `decideJoin()` hands the ARRIVING tracks to
      the pump's JOIN WORKER - a second `twLiveTailWorker`, running the join
      worker's `twLiveJob` (the tail worker runs the other instance), so
      neither job cancels the other. A track is the join's when none of its processors was
      rendered by the pump under the plan before (inv. 24's arrival test), it
      pulls no input (a device stream is the pump's alone), it is not the
      output nor the tail's, and every live child of it is the join's too: the
      worker renders whole subtrees and no track is summed from both threads'
      scratch. A ROOT (its parent the pump's) is taken only with a live-owned
      generator under it; the rest stay on the pump's path. (QBX-501, plan 61
      M3: not one join at a time any more - see A SECOND ARRIVAL below.)
      The join's tracks (`rs_.joinMask`, read as membership through
      `isJobMember()`) are the JOB's in the owner table from the post to the
      release (inv. 38), so by inv. 43's one rule the pump renders,
      repositions, pre-rolls, carries and applies the transport to none of
      them, and zeroes none of their delay lines' timelines (the transport
      is applied at the hand-back: the worker may hold a slot's lock for a
      whole chase); their processors forget continuity when the job is
      posted.
      THE WORKER (`twLiveJoin`, twlivejoin.h) renders the join's tracks with
      `twlive::renderLiveTrack()` (rs.pump false: no input), first [want - K,
      want) as the chain pre-roll (inv. 24's formula on the join's tracks; its
      restart rerun, inv. 25, on the worker, counted in the pump's counters),
      then block by block from `want` into a circular buffer per root - since
      QBX-505 (plan 61 M6) the root's OUTPUT RECORD, a STREAM record (a sum)
      indexed by the block position the pump plays, its run from `want`,
      the worker its one writer (inv. 44), published by the frontier
      `written()` after the frames (`rootRecord()`) - until
      its frontier is `3 + ceil(fadeFrames / block)` blocks past the block the
      pump last named (`setPumpAt()`), ON THE PUMP'S GRID (a shorter block
      realigns it after a catch-up of the pump's) - then Complete. More than
      the 4 s cap behind the pump it gives up (an instrument slower than
      realtime). The first render of each processor is its reposition, so a
      generator resets, chases and pre-rolls THERE.
      PLAYING IT. While the job runs the roots are silence at their parents
      (the arriving tracks wait) and everything else renders on every block.
      At `want` itself, and only there, the pump WAITS for the worker while the
      RT still has a block queued (`bpos - nextFrame >= block`, `joinWaits()`),
      as the tail does: a light arrival's worker is done within that slack and
      the block at `want` plays it from the buffer - the samples the pump
      would have rendered, no fade, the arm seam's rules (QBX-444) as before.
      A member's buffer is read only once THAT MEMBER is Complete (never
      while written; QBX-501: per member, `joinEarlyReadsForTest()` 0 in
      every case - another member's state decides nothing), and (QBX-505)
      only through the bounds the worker published, [`want`, `written()`)
      (`twLiveOutputRecord::readAhead()`): never at or past that frontier,
      never a block the ring has lapped, never before `want`. Every reader
      already tested the frontier before it read (the pump's `pos < W`, the
      tail's `pos + n <= W`), so the record's own test is a second line,
      gated directly ("QBX-505 (A)").
      A root first heard past `want` FADES IN over `fadeFrames`
      (`joinFadeIns()`), never a cut. At the worker's frontier the pump HANDS
      BACK: the delay lines carried from the plan the worker rendered when a
      republish moved the pump to another, the transport applied, the mask
      cleared; its render at the frontier continues each processor's run (a
      fade not finished is finished on it). A pump past the frontier (the
      worker gave up, or a catch-up skipped it) hands back LATE
      (`joinLate()`): each processor's own continuity rule decides.
      ACROSS A PLAN ADOPTION the job keeps rendering its own plan; the new
      plan's tracks are mapped onto it by their first insert - every job track
      there, with the same inserts and lags, no input, not the tail's, its
      live children the join's, the roots' parents the pump's (a republish of
      the same arrival). Anything else CANCELS it, as does a reposition that
      leaves the timeline (a seek, a wrap, a transport edge, a request, a
      fall-behind) and the pump stopping (`joinCancels()`): the tracks are the
      pump's again at once if the worker is between blocks (that reposition
      then forgets and pre-rolls them with the rest), else silent until it
      lets go, then forgotten. NEVER TWO RENDERERS: from the post to the
      hand-back or the release the pump renders none of the join's
      processors, and the worker renders nothing after Complete or Cancelled.
      (Correction 2026-12-23, QBX-488: an adoption may also take PART of the
      job away without ending it - an arriving track that leaves the plan
      with no tail is dropped from the job, and one that departs with a tail
      is the tail's (inv. 36).)
      (Correction 2026-12-27, QBX-492: "with the same inserts and lags" is
      relaxed for two moves a second latent arm makes while the job runs,
      which until then cancelled it and silenced the whole lane while the
      pump chased the arriving tracks itself. (a) An ARRIVING live-owned
      GENERATOR whose lag moves (its insertLin: another member's latency, D)
      keeps the job: the pump retargets it (`twLiveJoin::retargetArrival()`,
      `joinArrivalMoves()`, a grow also `joinGrows()`), reopening a job
      already Complete, and the worker HOLDS it exactly as inv. 36 (b) holds a
      re-chased generator - rendered alone, its run continued at material +
      new lag, substituted into its chain (`twLiveRenderState::subst`), the
      difference played again from its history - since QBX-504 (plan 61 M5)
      the generator's OWN-OUTPUT RECORD, a material record of at least
      `twLiveJoin::kHistorySeconds` (invs. 44-46; inv. 36 (b)) - written by
      material position from its first block on (`twLiveRenderState::taps`),
      crossfaded over fadeFrames at the seam; material outside the record's
      [floor, frontier) - never rendered, or no longer held - is missing:
      silence and a fadeFrames fade-in (the QBX-490 decision); a shrink is
      the catch-up. It is chased once, by the job. An
      arriving EFFECT's lag change is taken as it is: the worker renders the
      job plan's lag until the hand-back, where the slot's continuity rule
      decides. (b) A LIVE CHILD the new plan adds under a job track (a member
      of the arriving folder armed while it arrives) keeps the job when it is
      no job track nor processor and not masked
      (`joinNewChildren()`): it is the pump's (chased there, as any arrival
      while a join runs), its frozen copy in the job's plan stops from that
      adoption on (`twLiveJoin::muteFrozen()`), and it is summed into its
      parent from the hand-back on, faded in over fadeFrames. NOT COVERED:
      an arriving root's alignDelay [NC-29.2] or frozen read offsets
      [NC-29.3] moving during the job (the worker renders the job plan's
      until the hand-back, which carries the delay lines; no gate measured a
      step from either; the alignDelay is swept since QBX-498). (A
      second arrival while the job runs was chased on the pump, QBX-494:
      COVERED by QBX-501, see A SECOND ARRIVAL below.) An
      alignment line growing from none was a hole (QBX-493, fixed: every
      live track's line keeps 4 s of history, shell inv. 98 item 4 as
      amended; the arriving root's is the job plan's, carried at the
      hand-back - `live_arrival_top_second_arm`).
      Gates: `playback_test` "QBX-486/488" (A) a grow inside a worker block,
      (AC) a grow once the job is Complete (reopened, nothing missing);
      `live_arrival_lag_grow`, `live_arrival_second_arm`.)
      SWEPT (QBX-498, inv. 37): an arriving root's alignDelay moving during
      the job - `arriving.posted.aligngrow`, `arriving.inblock.aligngrow`
      pass since QBX-521 (P2=14338 P3=2 before: the republish inside the
      arm's re-freeze window refused the whole lane, inv. 37's R1); a second arrival while the job runs -
      `arriving.posted.arm`, `arriving.inblock.arm` pass (the RT's arm seam
      crossfades it: `pump.steady.arm` passes).
      A SECOND ARRIVAL JOINS THE RUNNING JOIN (QBX-501, plan 61 M3, §3.5;
      the author's A6 option (ii) for a cancelled member's tracks). The join
      worker's job (the join worker's `twLiveJob`, twlivejob.h;
      `twLiveJoinJob` until QBX-506) holds up to 16 MEMBERS,
      each a `twLiveJoin` with its own state (Pending -> Running -> Complete
      or Cancelled), buffer, frontier, owner-table job id and hand-back. An
      arrival (or a re-chase, inv. 33) on a kept adoption while a job runs
      is a NEW MEMBER, built on the pump with the processor facts it needs
      read before (`twLiveJoin::Known`: a carried track is asked nothing
      under the worker's lock) and HANDED IN through the job's one slot
      (`handIn()`, a CAS; the job re-posted, so a worker that let a Complete
      job go takes it again); the worker CLAIMS it before its next step
      (Pending -> Running; `joinMaxClaimLagSteps()` <= 1). A third arrival
      while the second still waits UNCLAIMED in the slot is COMBINED with it
      into one member (the slot reclaimed, its tracks carried; `joinCombines()`).
      The worker steps the members round-robin, re-chases before arrivals
      (a staying generator's gap is the audible one), skipping a member that
      has nothing to do. Each member is played and HANDED BACK at its own
      frontier, the others going on; a tail takes a departing track's part
      from the one member that renders it (by member and entry; a Pending
      member is waited for as a running one). A CANCELLED member (a seek, an
      adoption that no longer holds its tracks) is explicit: its tracks
      stay masked and the JOB's in the owner table (`maskCancelled_()`)
      until its worker lets go - no longer handed to the pump while the
      worker may be inside a block (M2's unmasked state, gone with the
      moved-mapping scan's `isJobProcessor_()` skip). An arrival in that
      window TAKES OVER the cancelled member's tracks (`joinTakeOvers()`):
      a new job (the old one's worker may be inside its last block) whose
      member carries them, each processor FORGOTTEN BY THE WORKER at the
      member's first step (`twLiveJoin::startForgets()`), never by the pump,
      which asks those processors nothing. A cancel with the slot full takes
      the Pending member back (`reclaim()`) and frees it. Counted:
      `joinHandIns()`, `joinCombines()`, `joinTakeOvers()`, `joinJobs()`,
      `joinMaxClaimLagSteps()`; `assert-frozen-lane`'s APPENDED
      `joinHandIns=` `joinCombines=` `joinTakeOvers=`
      `joinMaxClaimLagSteps=` (`minJoinHandIns`, `minJoinTakeOvers`,
      `maxJoinClaimLagSteps`).
      MEASURED (playback_test "QBX-501", the QBX-460 virtual clock; A 2x
      slow, B 20x): main chased B on the pump (one join at a time); here B
      is a member of A's job, heard 10240 frames BEFORE A's hand-back, the
      staying track never dark, no chase miss. The sweep's cancelled cells
      (`arriving.cancelled.{arm,laggrow,lagshrink}`,
      `rechased.cancelled.{arm,laggrow,lagshrink,shrinkgrow}`): P4 5802 /
      5682 -> 0 - the take-over chases the cancelled member's tracks on the
      worker instead of releasing them to the pump (O9 pump=0 there).
      Gates: `playback_test` "QBX-501" (0) joined, heard before the first
      arrival's hand-back; (2) combined in the slot; (3) a member of its own
      once the second was claimed; (4) a cancel with the slot full, none
      leaked; (5) a disarm of a claimed member's track: the tail takes that
      member's part, none cancelled; (8) the same while the member is
      Pending, never handed over early; (6) a hand-in after Complete
      (re-posted, claimed); (7) the take-over inside the cancelled member's
      last block, the pump's wake on another thread: never blocked, no lock
      of the taken processor by the pump, one reset, by the worker; in every
      case each member claimed through the slot, no buffer read early, no
      member or job leaked. `playback_test --sweep`'s P6 (every
      arriving/rechased `.arm` cell: the arm's track first rendered by the
      join worker, never chased by the pump). `live_arrival_top_second_arm`
      (Top armed inside Fold's job, its chase slow too: one hand-in, claimed
      within a step, no chase miss).
      NOT COVERED: an arrival when the job holds 16 members stays on the
      pump (`full()`), swept since QBX-541 (below) [NC-29.4]; a member whose
      combine source is half parted (some of its parts a tail's) is not
      combined [NC-29.5]; one
      member at a time attaches to a tail (another member's departing part
      is dropped to the pump's rules, inv. 36 (c)'s form) [NC-29.6]; a
      cancelled member's processor that lands on the plan's output track is
      not masked (masking it would silence the lane): the plan's adoption
      WAITS for the member's worker instead (QBX-546, below) [NC-29.7]; a
      combined member renders all its tracks in one
      step, so a heavy member can give up its bound where two separate
      members would not [NC-29.8].
      A PLAN THAT WOULD GIVE A CANCELLED MEMBER'S PROCESSOR TO THE PUMP
      WAITS (QBX-546, plan 61 O1/O2). A cancelled member keeps its
      processors until its worker lets go: `maskCancelled_()` gives it every
      track of a new plan that holds one, but not the output track (nor a
      departing track, whose tail hand-off waits for the worker itself,
      `tailDeferrals()`). A plan that puts one of them on such a track - in
      the product, move-plugin of an arriving track's effect onto the master
      lane inside the seek-cancelled member's last block - is NOT ADOPTED
      while the member's worker may be inside that block
      (`adoptionWaits_()`): the pump renders the plan it holds (the member's
      tracks masked there, silent), the kept reposition published with the
      waiting plan waits with it (never applied to the held plan, where its
      join decision would take the moved tracks over), and the plan is
      adopted at the first wake after the worker has let go, as it would
      have been at once. Bounded by the worker's one block. Counted:
      `joinAdoptWaits()` (once per plan that waited; describe()'s
      `joinAdoptWaits=`). The two-renderer count `ownerPredicateConflicts()`
      (describe()'s `ownerConflicts=`) counts a pump-owned track's processor
      a live member's worker may still render (a running member, or a
      cancelled one not idle) and is 0. MEASURED on main 7299c476:
      `live_join_cancelled_to_master` ownerConflicts=13/16/19 (3/3; the
      folder's effect moved while the worker sleeps in the arriving sine's
      chase), the cell `arriving.cancelled.tooutput` P1=4. Now 0 and P1=0
      (the cell passes since QBX-513 withdrew D3, inv. 37). Gates:
      `live_join_cancelled_to_master` (ownerConflicts=0, joinAdoptWaits
      >= 1, Stay continuous), `playback_test --sweep
      arriving.tooutput`. SABOTAGED (each arm from its own saved bytes,
      rebuilt, restored, rebuilt, the marker grepped): (a) the wait removed
      - the qxa (ownerConflicts ~1900, 3/3) and the cell (P1=4) each fail;
      (b) the kept reposition applied to the held plan while the new one
      waits - the cell fails alone (lock=1, P4=5682: the reposition's join
      took the cancelled tracks over in the held plan, and the adoption's
      release then asked a lock of a processor the old worker was inside);
      (c) the two-renderer count back to any live member's processor - the
      qxa fails alone (a cancelled member idle but not yet released in the
      wake that adopts the plan).
      SWEPT (QBX-541): the `full()` arrival is `full.steady.arm` (passes):
      one job that has accepted 16 hand-ins (a slow anchor member keeping
      it running, 15 light arrivals, each claimed before the next and handed
      back, so the pump's member table has room and the job's own limit is
      what refuses) meets kid's arm, which the pump chases - held beside
      the pin: the one job, 15 hand-ins before and after, the arrival's
      first render the pump's, and it sounds to the window's end.
      Sabotaged: the pump's `full()` test removed (the arrival masked as a
      member no job holds, never rendered) fails that cell alone.
      NO WORKER, NO JOIN: a synchronous harness that drives
      `renderOneBlock()` without `setJoinStepForTest()` keeps the pump's path
      (QBX-443 / QBX-453's gates run there unchanged).
    Counted: `joins()`, `joinHandBacks()`, `joinLate()`, `joinCancels()`,
    `joinWaits()`, `joinFadeIns()`, `joinSoundFrames()` (want to first sound,
    summed), `joinWorkerBlocks()`; `assert-frozen-lane`'s APPENDED `joins=`
    `joinHandBacks=` `joinLate=` `joinCancels=` (`minJoins`, `maxJoinLate`);
    QBX-492's `joinArrivalMoves=` `joinNewChildren=` (`minJoinArrivalMoves`,
    `minJoinNewChildren`).
    MEASURED (playback_test "QBX-460", QBX-453's virtual clock with the pump and
    the worker as two virtual threads, identical every run), join OFF (main's
    path) -> ON, an arm onto a playing pump with a staying light track:
      20x - one counted chase miss of 8192 frames, the
      staying track and the RT dark 8192, the arrival heard 9216 after the
      arm -> no chase miss, no excused catch-up, the staying track and the RT
      never dark, one join handed back on time, heard 11264 after the arm
      (faded in); 27x - miss 5120, dark 5120, heard 6144 -> none, none,
      heard 8192; 4x - miss 57344 (two excused catch-ups), dark 57344, heard
      58368 -> none, none, heard 61440. The arriving track is heard about two
      blocks later than on main (the worker's margin plus the fade's block),
      which is the price of the rest of the lane never stopping. A light
      arrival (L) is 89088 frames compared, 0 differ.
    Gates: `playback_test` "QBX-460" (20x / 27x / 4x: the staying track never
    dark, no chase miss, the RT never silent, one join handed back on time,
    one chase, the arriving track heard within the chase on the worker plus
    its catch-up and margin, the pump rendering it on no block while the
    worker held it, a late join's largest step < 0.01; (L) a light arrival
    bit-identical to the join off, no fade; (R) a republish while joining
    keeps the join; (G) a device-clock skip of 1536 frames inside the join, a
    catch-up that moves the pump's block grid, still hands back on time; (S)
    a seek cancels it and the track still sounds);
    `live_heavy_arm_chase` (shell inv. 102 as amended: Stay continuous with
    no chase-miss allowance, one join, none late, no chase miss).
    (A RE-CHASED staying processor - its lag moved on a kept run, QBX-443 -
    was still chased on the pump at adoption, a design question left to the
    author. Correction 2026-12-22: the author decided it, and a re-chased
    GENERATOR now runs on this worker too - inv. 33. An arrival while a join
    is in flight was chased on the pump: covered by QBX-501, above.)
    NOT COVERED: a FIRST arm (a fresh pump, not a kept reposition: QBX-453
    (2)) chases in its block as before [NC-29.9]; an arriving track with a
    device input stays on the pump's path [NC-29.10]; a cancelled join's
    tracks start over on the pump (a synchronous chase, as every
    processor's at the seek that cancelled it) when no arrival takes them
    over [NC-29.11].
    SWEPT (QBX-498, inv. 37): an arrival while a join is in flight -
    `arriving.posted.arm` passes; a cancelled join - `arriving.cancelled.*`
    and `rechased.cancelled.*`: P2=0 P3=0 since QBX-513 withdrew D3 (a
    fixture artefact, inv. 24), the arm, disarm and lag cells passing; the
    seek, wrap and alignment cells keep D2's and D7's P4. A first arm on a fresh pump and a device input: not in
    the sweep (its pump is kept).

30. THE PAGE IN HAND IS SERVED WHATEVER THE READAHEAD FRONTIER SAYS, AND A
    PLAYHEAD JUMP RESTARTS THE FRONTIER WITHOUT A DIP (QBX-483).
    `readaheadComputedUpTo_` is the readahead's bookkeeping: a LOWER bound on
    what is frozen, raised only by the readahead's own passes. `pullBlock()`
    limited every batch to it and read `pos >= frontier` as an underrun
    (`PullExit::Frontier`) - a short pull with a valid page in hand and,
    outside a Closure, a stalled clock (inv. 21). Two things put the frontier
    behind such a page:
    (a) THE FRONTIER LAGS OTHER FREEZERS. A demand worker (the scheduler, the
        live lane's demands) installs the page under a seek's playhead; the
        frontier moves on the readahead's next pass - 20 ms, or a whole
        callback later on a loaded box. So `pullBlock()` (both paths) no
        longer reads the frontier at all: the page `updateFrozenPage()` left
        in hand is its own proof (valid aspects - a mid-render placeholder
        never has them -, its own start, a usable width; current, or
        proposal 16's stale fallback, which exists to be played rather than
        silence), and its range bounds the batch. A position with no such
        page is a `NoPage` miss as before. `PullExit::Frontier` is no longer
        produced. The frontier's other readers are unchanged:
        `startPlayback()`'s priming gate, `maybeFlipReadAhead_()`, the
        window's coverage.
    (b) THE JUMP DIPPED. When the readahead sees the playhead jump (a seek
        back, or forward past the frontier; not an anticipated cycle wrap,
        which adopts its pre-fetch) it restarts its chain at the playhead's
        page, and stored the frontier there, at `pageStart`, behind the
        playhead, until its window loop raised it again page by page. It is
        now probed like a re-root's ("The frozen lane RE-ROOTS", property 7):
        stored once, at the end of the contiguous run of current pages from
        the playhead's page (the blocking `getPagesInRange()`, never the RT's
        try-lock), with that run's last page as the chain's predecessor -
        what the window loop would have reached over those pages - and at
        `pageStart` only when the run is empty. The jump's log line names
        where it restarts.
    THE LIVE LANE IS WHERE IT WAS HEARD. A short pull at a seek's next block,
    outside a Closure, takes the in-order read (inv. 27): the RT plays the
    ring's head during the stall, and the next root block asks for the
    stalled position again, which the in-order read has consumed - one block
    of the whole live lane dark. Measured under 10 CPU spinners on main
    eb0a4e1c, `live_latent_rearm_siblings` (C): 4 failures in 55 runs, every
    one `[146432, 147456)` dark on both channels. A temporary trace of the
    pump's commits and the RT's verdicts showed every live block committed in
    time, and the callback before the dark one a `Found` current page with
    the frontier at 0 and `PullExit::Frontier`. (b) alone did not fix it (2
    in 8): at the jump the seek's page was STALE (the arm's re-freeze runs
    from the playhead forward, never behind it), so the probe rightly restarted
    at 0 and the window (a) stayed open until the readahead's next pass after
    the re-freeze.
    The `[slot] render() ... NOT live-owned` warnings at 259392 - 266240 in
    the same case are not this: they are plugins inv. 71's documented window
    for a disarm on a STOPPED transport (the case disarms right after each
    stop), and they appear in quiet passing runs too.
    Gates: `playback_test` "QBX-483" ((b), deterministic: the readahead PARKED
    right after the jump's frontier store, `armReadaheadJumpHoldForTest`, and
    the frontier past the current run) and "QBX-483 (2)" ((a): parked after a
    jump onto a stale page, the frontier rightly at 0: the stale page served
    whole, then the page re-frozen current by the test thread and the next
    pull whole, `PullExit::Full`, the fresh audio), and
    `live_latent_rearm_siblings` under load (0 in 60 runs).
    NOT COVERED: a jump onto a position with no page at all still misses
    until one is frozen [NC-30.1]; a busy cache try-lock at the seek's own
    lookup (inv. 23's item NC-23.3: no look-ahead after a seek) is a miss as
    before [NC-30.2].
    SWEPT (QBX-498): not in the sweep (a frozen-page miss, outside the live
    lane's owners).

31. A SEEK OR A WRAP RESTARTS A HAND-BACK TAIL WHILE THE WORKER HOLDS ITS
    MEMBERS (QBX-481, inv. 22's CANCELLATION as amended; the author's scope
    addition of 2026-12-19: "so the departing track keeps sounding through
    the page latency").
    A CONSEQUENCE (QBX-507, plan 61 M8) of inv. 29's DEPARTING row and
    O1-O10: a seek or a wrap leaves the timeline, so every track the PUMP
    owns starts over (inv. 24); a tail's members are not the pump's (O1,
    inv. 38: the Tail owner until the claim), so they start over only in
    their owner's step - the worker's restart here, the pump's after its
    `pumpTake()` transfer since QBX-485 (inv. 34 (a)) - and never under two
    renderers (O2, inv. 43). A claimed member is the freeze side's, which
    only a take-back returns (inv. 34 (c)). The departing member's deadline
    is the pump's read position (O9, inv. 41): what it misses there is a
    counted miss, the come-in faded (A4), never doubled. The rule as built,
    kept under this number for the references:
    A seek or a loop wrap inside the pre-render used to
    cancel the tail, so the departing track was SILENT at the new position
    until its re-summed page landed. That was 38912 frames at a page parked
    for 800 ms, and with a wrap the note's onset after the wrap was lost
    (`live_handback_seek_restart`, MEASURED ON MAIN 3f2ef321).
    THE PROTOCOL (twlivetail.h's state table). A tail is restarted from
    Running or Complete: `requestRestart(at)` (any thread) moves it to
    `Restart`, carrying the position when the caller knows it (the pump at its
    seek; the monitor's `seeked()` knows none and only keeps it from being
    claimed). The WORKER makes the restart at its next block, under the busy
    protocol `waitIdle()` relies on. It takes the newest position named, drops
    what it had written, forgets the members' continuity, PRE-ROLLS them
    (inv. 24's formula: own latency plus alignment up the masked parents,
    capped at 4 s and at the position, with inv. 25's rerun), and renders
    on from there. `restarts()` counts the restarts it made. The pump treats the
    restart as made only when that count has moved past the one it read at
    its request AND the buffer starts where it asked. Until then it plays
    nothing of the tail and, while the RT has a block queued, WAITS for it
    as for any tail block. The restarted tail then COMES IN once the worker
    has its two blocks at the position (inv. 22's commit rule), faded in over
    `fadeFrames` when it comes in after the position (`tailRestartFadeIns()`),
    never with a step. `Restart` is PLAYABLE: a request that reaches the pump
    while its clock is still on the old timeline (the monitor's, ahead of the
    RT's seek) leaves the old buffer valid where it is, and the pump keeps
    playing it until it names a position. That request is a forced
    reposition with `keepsTimeline`, and it restarts nothing.
    THE CLAIM. The hand-back takes the tail with `claimForHandBack()`
    (Complete to `Released`, a CAS against `Restart`): either the claim wins,
    and from it the worker renders nothing (the members are the freeze
    path's), or the restart wins, and the monitor's poll waits for the
    restarted buffer. A seek after the claim ENDS the tail as before
    (`tailCancels()`): no second renderer, ever. A `Released` tail is still
    played up to its end.
    Pump counters: `tailRestarts()`, `tailRestartFadeIns()`. Test seam:
    `twLiveTail::setPaceForTest(N)` (`set-live-tail-pace`) paces the worker
    to N x realtime.
    Gates: `playback_test` "QBX-454" (4) seek forward, (6) wrap back, (7) the
    tail Complete at the seek, (9) a LATENT departing chain (the CLAP latency
    fixture, 1000 frames). In each the RT's output is BIT-IDENTICAL, from the
    come-in on, to the pump rendering the departing member itself through the
    same seek (30720 - 81920 frames, 0 differ). Before it the member is missing
    for at most the come-in (3 blocks and the fade), the largest step after
    the seek is the reference's own (0.096, the generator's sawtooth), and the
    pump renders the member on no block. (8) A seek after the claim ends the
    tail, the worker renders nothing after the claim, and none of it is played
    at the new position. `live_handback_seek_restart` (S)/(H)/(P)/(W) bound
    the come-in end to end (2048, 2048, 3072 frames; the wrap silent only up
    to the onset) and assert one sine after it.
    WAS UNGATED, CORRECTED BY QBX-485 (inv. 34), as first written here: (1)
    a seek AFTER the claim (the Handback stage) ended the tail, the track
    silent at the new position until its page - it TAKES THE TAIL BACK now,
    a clean ownership transfer, not a second renderer; (2) THE COME-IN
    RESIDUAL - a real seek has nothing queued at the new position, so the
    departing member missed the block at it and the worker's first blocks
    (2048 frames for the test sine, 3072 for a paced worker, more for a
    latent chain's pre-roll; the staying members never waited for it) -
    the PUMP makes the restart now, so there is no come-in; (4) the
    monitor's own positionless `requestRestart()` (a seek the pump never
    saw as leaving its timeline left the tail in `Restart` until
    `kDisarmTailMaxMs`) - the monitor holds its claim instead. Each is
    swept (QBX-498, inv. 37): (1) `released.steady.seek` P4=3401 (the
    departing track itself sounds; the 3401 are the staying latent
    track's alignment line after the seek), (2) `departing.posted.seek`,
    `departing.inblock.seek` P4=3401 (the same). AFTER A SEEK OR A WRAP A
    TRACK WITH AN ALIGNMENT DELAY PLAYS alignDelay - 1 block FRAMES OF
    MISPLACED MATERIAL (plus an effect's own latency), THEN JUMPS
    uncrossfaded (`pump.steady.seek` P4=3754, every seek/wrap cell; D2,
    QBX-518, and the QBX-509 family).
    NOT COVERED: a restart chases a note-on before the position as the
    freeze path does, so a note held past the 4 s cap is QBX-445's limit,
    unchanged (not in the sweep) [NC-31.1].

32. THE LIVE LANE'S GATE IS TAKEN PER SERVED PAGE, NOT PER PULL (QBX-481).
    A CONSEQUENCE (QBX-507, plan 61 M8) of the ring/root epoch protocol
    plan 61 §7 keeps (instance sharing with the freeze path, shell inv. 97
    item 3) and O9 (inv. 41): a departing member's material has two copies,
    the ring's and the root page's, and a frame is counted once at what the
    RT consumed - so the ring's verdict is taken for each span of one epoch
    the RT served, never once for a pull that crosses epochs. The rule as
    built: one pull can cross a page boundary into a page of ANOTHER epoch. The
    re-summed page that brings a departing track back can end at the
    boundary while the next page is still proposal 16's stale fallback,
    which lacks the track, or the other way round. The ring's verdict
    (`gateEpoch()`) was taken once per pull, from `servedContentEpoch()`,
    which is the LAST page's. So the ring was summed over the re-summed page
    too, and the track DOUBLED up to the boundary and then stepped (measured:
    512 frames, sine residual 0.136, in 4 of 15 runs of
    `live_handback_seek_restart` (S) before this invariant; a pull that
    crossed the other way dropped it under the fade-out).
    `AudioEngine::servedSpans()` gives the epoch of every batch the last pull
    served (merged per epoch; passthrough path only), and twSpeaker gates the
    ring SPAN BY SPAN (`twlive::mixStreamSpans()`: each span is a shorter
    stream call, and the reader and the fade carry across). A span edge that
    crosses the disarm cut's epoch is hard on the page side, because a frozen
    page carries no predecessor to fade from. So the ring goes with it at
    once: in at unity where the page drops the track, out where the page
    brings it back. Its own ramp there would be a dip to 0, or a doubling.
    Counted: `twSpeaker::liveSpanSplits()`, `liveSpanHardEdges()`
    (`describe()`'s `spanSplits= spanHardEdges=`).
    Gates: `playback_test` "QBX-481 (inv. 32)": the engine reports a pull
    across a current page and a stale one as two spans (512 @ now, 512 @
    stale) and a pull inside one page as one; the ring over four spans of
    alternating epochs is 1.0 on every frame with 3 hard edges, where one
    verdict loses 7 of 16 frames. End to end: `live_handback_seek_restart`
    (S)'s sine residual, 0 bad in 24 runs (6 of them split).
    QBX-485 (inv. 34): the hard edge is where a span crosses into or out of
    a page that HOLDS the departing members, the disarm cut's epoch or a
    retake window's edge alike (`twlive::departingHeld()`); a take-back's
    own seam at one position is the engine's retake seam, not a span edge.
    NOT COVERED: the RESAMPLING pull path (device rate not the project rate)
    reports no spans and keeps the one verdict [NC-32.1]. An ARM seam at a
    page boundary (the mirror, QBX-444) is gated per span but not made hard
    [NC-32.2]. At a hard edge where the page's copy and the ring's differ (a
    note held past the cap, QBX-445), the edge steps by that difference
    [NC-32.3].
    SWEPT (QBX-498): not in the sweep (the sweep's RT pulls at the project
    rate, and spans are the engine's).

33. A STAYING GENERATOR WHOSE MAPPING MOVED IS RE-CHASED ON THE JOIN WORKER,
    AND ONLY THAT TRACK WAITS (QBX-482; the author's `live-rechase-of-
    staying-track-on-join-worker`).
    A CONSEQUENCE (QBX-507, plan 61 M8) of inv. 29's RE-CHASED row and
    O1-O10: the moved generator is an INSERT OVERRIDE (O1, inv. 38), so by
    O2 (inv. 43) the pump renders its track but not that insert, and by O8
    (inv. 40) asks it nothing under the worker's lock; the worker writes
    its output to the re-chase's own record (O3/O4, invs. 44-45); material
    it never rendered is missing, silence then a fade-in (O6, inv. 46); its
    deadline is inv. 29's bound (O9, inv. 41), and late it sheds before a
    tail and never at a staying member's cost (O10, inv. 42). The rule as
    built, kept under this number for the references:
    Inv. 29 took an ARRIVING track's chase off
    the pump; a STAYING one whose lag moved on a kept run (D 0 <-> 4800 when
    another member arms or disarms a latent effect: a folder instrument's
    lag is D minus its own path) was still chased by QBX-443's `chaseLive()`
    at adoption, on the pump thread, so the whole lane - the other staying
    tracks, the frozen inputs, the live input - went without for it (QBX-453's
    20x fixture: one counted chase miss of 8192 frames, the light staying
    track and the RT dark 8192; `live_heavy_rechase` on main, every chase
    250 ms: two misses, 33792 frames, Back dark 22528 at the arm).
      WHAT IS RE-CHASED. `decideJoin()` takes, beside the arriving tracks, every
      live-owned GENERATOR on a track that is neither masked nor the join's,
      that the pump rendered under the plan before (`renderedBefore()`) and
      whose mapping is NOT kept (`keptMapping()`: lag or feed changed). An
      UNCHANGED mapping keeps its continuity and is never re-chased (inv. 17's
      rule, unchanged). It is the PROCESSOR that goes to the worker, not its
      track: the worker renders it alone (no input; a generator never reads
      one - the host adds the pass-through) at its NEW lag into a circular
      buffer of its own (`twLiveJoin::Rechase`, `copyRechase()`; since
      QBX-505 its own STREAM record, inv. 36 (b)), in the same
      job as any arrival of the same republish (QBX-501: a member of its own
      when a job already runs - inv. 29's A SECOND ARRIVAL). The pump
      keeps rendering its track - its input, its children, its frozen
      inputs, its effects - and at that insert substitutes the pass-through
      plus the buffered block (`twLiveRenderState::subst`,
      `renderLiveTrack()`): its effects after it run on every block, on the
      pump, as before. A held generator is an INSERT OVERRIDE in the owner
      table (inv. 38: the job's, on a track that stays the pump's), so by
      inv. 43 `applyReposition()`, the transport application and an excused
      catch-up skip it as they skip the join's tracks (`rechaseHeld()` until
      QBX-500); `decidePreRoll()`'s restart rerun (inv. 24/25) concerns the
      chains around it and is unchanged.
      THE FADE-OUT. When the job is posted the pump renders the old run's
      continuation at `want` for `min(fadeFrames, block)` frames at the OLD
      lag (`twPluginSlotProcessor::renderLiveFadeOut()`, plugins inv. 76),
      then forgets the processor's continuity (the worker's first render is
      its reposition: reset, chase, pre-roll there). If the worker is not
      done at `want` the block at `want` plays that continuation faded to 0
      over the crossfade (`rechaseFadeOuts()`), and the track is the rest of
      its material until the buffer comes in - never a cut. A light re-chase
      is done within inv. 29's slack at `want` (the pump waits there while the
      RT has a block queued): the block plays the buffer, the samples the
      pump would have rendered, with no fade at all (bit-identical, (L)).
      THE FADE-IN AND THE GAP. Read only once the job is Complete, from the
      first block the buffer holds; first heard past `want` it FADES IN over
      `fadeFrames` (`rechaseFadeIns()`; `rechaseGapFrames()` sums want to
      first sound). The gap is inv. 29's arrival bound - the chase on the
      worker, its catch-up to the pump, the worker's margin of
      `3 + ceil(fadeFrames / block)` blocks - and the fade length is the
      plan's `fadeFrames` (2.5 ms), the lane's one crossfade, as the join's.
      THE HAND-BACK at the worker's frontier gives the processor back with
      the transport applied: the pump's render there continues its run (a
      fade-in not finished is finished on the pump's own render, the ramp
      on the generator's contribution only). Late (the pump past the
      frontier) or after a cancel, the slot's continuity rule decides and the
      pump's render ramps the generator in over `fadeFrames` instead.
      ACROSS A PLAN ADOPTION the entry is mapped onto the new plan by its
      processor: still on an unmasked, unjoined track at the same lag and
      width. A plan that moves the lag again, masks the track or drops the
      processor CANCELS the job (`joinCancels()`), as a seek, wrap, transport
      edge, request or the pump stopping does (inv. 29).
      A PLAN PUBLISHED WITHOUT A KEPT REPOSITION that moves a staying
      generator's mapping asks for one itself, at adoption
      (`selfKeptRepositions()`): a folder child's disarm publishes the plan
      without the child first (its lag already moved: D changed) and only
      then, from `finishDisarm()`, the kept one, and a pump that rendered a
      block in between left the generator to its own block - reset, chase
      and pre-roll on the pump, the whole lane dark and NO miss counted
      (first seen on CI in `live_heavy_rechase`: 34816 frames at the
      disarm; (U) without it: 16384 dark, 0 misses). Only while playing on a
      known position, for a live-owned generator the pump rendered under the
      last plan whose own block would reposition it (not a lag shrinking by
      at most a catch-up, which the slot renders through: QBX-430), and
      never over a stronger request. It holds with no worker too (QBX-443's
      early chase then). CORRECTED BY QBX-486 (inv. 35): that scan asked
      `isGenerator()` - the slot's lock - of every insert before it asked
      whether the join held it, so a republish adopted while a job ran
      parked the pump behind the worker's whole render; it now asks the
      lock-free questions first (`joinHolds()`; since QBX-500 the owner
      table, `mayRender()` on the insert, inv. 43).
      NEVER TWO RENDERERS: from the post to the release the pump renders
      none of the held generators; a DISARM of the track holding one while
      the worker runs cancels the job and DEFERS the tail's hand-off (inv.
      22) until the worker lets go, so the tail worker never renders it
      beside the join's (gated since QBX-486: inv. 35).
      (Correction 2026-12-23, QBX-488: that disarm no longer cancels the job:
      the tail plays the job's buffer for the generator and the join hands
      it to the tail at its frontier - inv. 36. A plan that SHRINKS a held
      generator's lag retargets the job instead of cancelling it; one that
      grows it still cancels. The deferral stays for a job an earlier plan
      cancelled.)
      (Correction 2026-12-27, QBX-490: a plan that GROWS the lag retargets
      the job too - the generator holds its run and repeats the difference
      from its history: inv. 36 (b) as amended.)
    Counted: `rechases()`, `rechaseFadeOuts()`, `rechaseFadeIns()`,
    `rechaseGapFrames()`; `assert-frozen-lane`'s APPENDED `rechases=`
    `rechaseFadeOuts=` `rechaseFadeIns=` `rechaseGapFrames=` (`minRechases`,
    `maxRechaseGapFrames`). A re-chase alone is not a `joins()` (that counts
    arrivals); its hand-back is a `joinHandBacks()`.
    MEASURED (playback_test "QBX-482", QBX-460's fixture: a light staying
    track and a heavy one, both live from the start, the heavy one's lag
    moved 0 -> 4800 on a kept run; identical every run), join OFF (main's
    path) -> ON: 20x - one counted chase miss of 8192 frames, the light track
    and the RT dark 8192, the heavy track cut (step 0.75) -> no miss, the
    light track and the RT never dark, the heavy track alone missing 10351
    frames from `want` (faded: largest step 0.0021, a
    cut steps 0.25 here); 27x - miss 5120, dark 5120 -> none, none, heavy gap
    7279; 4x - miss 57344, dark 57344 -> none, none, heavy gap 60527. The
    re-chased track is about two blocks longer without than on main (the
    worker's margin and the fade's block) - the price of the rest of the
    lane never stopping, as inv. 29's arrival. A light re-chase (L) is 89088
    frames compared, 0 differ, no fade. End to end, main e123e03b -> the fix, 5 quiet
    runs and 10 under ten CPU spinners each (12 cores): `live_heavy_rechase`
    (every chase 250 ms) - two counted misses of 32768 - 33792 frames in 14
    of 15 runs (one: one miss of 22528 and a 36864-frame hole), Back and
    Fold's sine dark 22528 at the arm -> no miss in 15 of 15, Back's longest
    gap 1 frame, Fold's sine alone missing 23434 - 24458 frames at the arm
    (Late's chase and its own, 250 ms each, run in one job) and 12288 at the
    disarm (`rechaseGapFrames=` 35840 - 37888), its largest step 0.045 (the
    sine's own slope; main's cut steps 0.79); `live_flip_chase_miss` (100
    ms) - one miss of 3072 frames, Back dark 3072, in 15 of 15 -> none in
    15 of 15, Back's longest gap 1, Fold's instrument heard 9216 - 10240
    after the arm; `live_folder_child_flip` - 4 early chases and no miss in
    15 of 15 on this box -> 4 re-chases, no miss, Fold's instrument heard at
    `want` at every flip in 13 of 15 runs and 2048 frames late (faded) at
    one flip in 2.
    Gates: `playback_test` "QBX-482" (20x / 27x / 4x: the light track never
    dark, no chase miss, the RT never silent, one re-chase handed back on
    time and no early chase, the heavy generator chased once and the light
    one never, its gap one bounded run, faded out and in with every step
    < 0.01, the pump rendering it on no block while the worker held it, and
    main's path still one counted miss; (L) bit-identical; (R) a republish of
    the same mapping keeps it; (S) a seek cancels it and it sounds after;
    (U) the moved plan published without a kept reposition is re-chased on
    the worker all the same);
    `live_heavy_rechase` (Back and the rest of the lane continuous with no
    allowance, two re-chases, no chase miss, Fold's sine missing only for a
    bounded run that the sine predictor finds faded);
    `live_flip_chase_miss` and `live_folder_child_flip` as amended (no chase
    miss, no chaseMissGaps allowance).
    SABOTAGE (each arm from its own saved bytes, rebuilt, restored, rebuilt):
    S1 no re-chase on the worker (main's early chase) fails "QBX-482" at
    every speed, (L), (R), (S), and the three cases (chase misses, Back dark
    3072 / 22528); S2 no fade-out and S3 no fade-in fail the fade check
    (every speed and (R)) and `live_heavy_rechase`'s sine residual (0.63 at
    218113, 0.61 at 242688); S4 the pump rendering the held generator too
    fails "QBX-482" (renders while joined, resets, gap) and all three
    cases; S5 a KEPT mapping re-chased fails "QBX-460" and "QBX-482" (the
    staying track reset, dark) and `live_heavy_arm_chase` (Stay dark 25481).
    S6, the disarm deferral removed, passed every gate then (gated since
    QBX-486: inv. 35).
    S7 no self-requested kept reposition fails (U) (16384 frames dark, the
    heavy generator reset twice, the light one once, 0 misses counted).
    BY DESIGN (not a coverage gap): there is no re-chased EFFECT - a
    live-owned effect's lag cannot move without its generator's, and an
    effect whose chain pre-roll restarts is inv. 24's, on the pump.
    (Was ungated, now covered: a re-chase while a join is already in flight
    was chased on the pump (QBX-443's early chase) - since QBX-501 a member
    of the running job, inv. 29's A SECOND ARRIVAL, swept in
    `rechased.posted.laggrow`, `rechased.inblock.laggrow` and the
    `rechased.*.arm` cells with P6; the disarm-during-a-re-chase deferral -
    gated since QBX-486 (inv. 35), the departing track's own material at
    that disarm built by QBX-488 (inv. 36), swept in
    `rechased.posted.disarm` and `rechased.inblock.disarm`, both passing.)
    NOT COVERED: a first arm on a fresh pump (not in the sweep) [NC-33.1];
    Windows and macOS [NC-33.2].

34. A SEEK OR A WRAP INSIDE A HAND-BACK TAIL COSTS THE DEPARTING TRACK
    NOTHING, BEFORE THE CLAIM OR AFTER IT (QBX-485; the author's
    `seek-inside-handback-no-gap` and `seek-after-handback-claim-takes-tail-
    back`, 2026-12-21).
    A CONSEQUENCE (QBX-507, plan 61 M8) of inv. 29's DEPARTING row at a
    seek or a wrap, either side of the claim, and O1-O10: each of the three
    edges it uses - the pump's take (`pumpTake()`, Tail -> Pump and back),
    the claim (Tail -> Freeze) and the take-back (Freeze -> Tail) - is one
    ownership transfer (O1, inv. 38; the Dekker pair and the monitor keep
    their authority, T1/T2), so no processor ever has two renderers (O2,
    inv. 43); the departing member's deadline is the pump's read position
    (O9, inv. 41), which the pump meets by rendering the restart itself
    while it owns the members. The rule as built, kept under this number
    for the references:
    Inv. 31 restarted the tail on the WORKER, so the
    departing track came in 2048 - 3072 frames late at the new position,
    faded; and a seek after the monitor's CLAIM ended the tail, the track
    silent until its re-summed page (38912 frames with the page parked 800
    ms, `live_handback_seek_restart` (H) as measured on 3f2ef321). And a
    cheap tail is claimed about 10 ms after the disarm, before the RT's jump
    reaches the pump: on CI's fast runner `live_handback_no_doubling`'s seek
    found its tail claimed and ended it (0 restarts, 1 cancel; main red
    since #584).
    (a) THE PUMP MAKES THE RESTART (`LiveGraphPump::restartTailOnPump()`). At
    a seek or a wrap, before the block at the new position, the pump TAKES
    the tail (`twLiveTail::pumpTake()`: the worker's block in flight is
    awaited and the worker starts none while the pump holds it - Dekker on
    `busy_` and `pumpHeld_`, seq_cst, so one renderer at a time), applies the
    plan's transport to the members, and renders exactly the worker's work
    on its own thread (`pumpStep()`, unpaced): the restart, the reposition
    and inv. 24's chain pre-roll, and the blocks up to two past the position
    - or, when the restart took long enough for the clock to move (a heavy
    member's 4 s pre-roll), two past where the clock is now plus one, so the
    catch-up that follows cannot run the buffer out. Then it gives the tail
    back and re-posts it to the worker. A Pending tail at a seek is handed
    off there and rendered the same way. THE SEEK'S OWN REQUEST
    (`seeked()`'s `requestReposition()`, which reaches the pump before the RT
    has moved: keepsTimeline; SINCE QBX-538 only an UNTICKETED one - a
    ticketed seek's request is a seek run, (e)) KEEPS THE QUEUED RUN while a tail is in flight
    (`tailKeptRequests()`): starting over at an unmoved clock dropped the
    blocks the pump had rendered of the departing members before their
    hand-off, which only a chase with no lead left could re-render (measured:
    1024 frames at the hand-off block in (S), (H) and (C)); and the jump that
    follows it is a seek, never excused into a catch-up (QBX-453's excuse
    would carry the tail on the timeline left). A reposition that still drops
    the queue in front of the tail's buffer (another forced one) is
    re-rendered by the tail on the pump from the clock. If the worker's
    block does not end within 50 ms the restart falls back to inv. 31's
    (counted, `tailPumpTakeMisses()`). The cost is the members' own seek
    chase on the live thread: what it costs there while the track is still
    armed (the staying tracks chase in the same block; inv. 29's rule -
    chases off the critical path - covers arrivals and kept runs, not a
    seek, which re-chases every track).
    (b) THE CLAIM HOLD. `SApplication::setGlobalLocatorPos()` calls
    `SLiveMonitor::aboutToSeek()` BEFORE `twSpeaker::requestSeek()`. A tail
    still pre-rendered is held (`holdForSeek()`): `claimForHandBack()` fails
    until the pump drops the hold at the seek's restart (`dropSeekHold()`;
    not at a re-render on the seek's own request, which comes first), or the
    monitor drops it after `kSeekHoldMaxMs` (1000; a locate the pump never
    sees as leaving its timeline; `tailHoldExpiries`). This replaces inv.
    31's positionless `requestRestart()` from `seeked()`.
    (c) THE TAKE-BACK (Released -> Restart). A tail already claimed is TAKEN
    BACK (`SLiveMonitor::takeBackTail_()`), in the arm's order (shell inv.
    104): the asset captures asked, the lane owned, THE RETAKE WINDOW and an
    arm's page hold published before the bump (`twLiveMixRing::setRetake(T,
    T2, tag)`: root pages of epochs [T, T2) hold the members, T the disarm
    epoch, T2 the bump's), the exclusion, the drain, and only then the
    ownership (`setClosureOwned(true)`: each slot's own lock, so a freeze
    render of a member in flight has ended when it returns, and the
    ownership guard refuses any after it). Then the tail moves on to
    `Restart` with no position (`retake()`), the stage is the pre-render
    again, and the tail plan is republished. A tail in `Restart` with no
    position is played as a complete buffer (never run out) until the pump
    names the position. Announced (`aboutToSeek()`), the take-back is made
    before the engine jumps and the pump restarts the tail at the seek as in
    (a). A WRAP is announced by nobody, but SEEN COMING (QBX-487, (d)
    below); one the monitor has not answered for by the time the clock
    moves back is the fallback: the pump, seeing a reposition with the tail
    Released, ASKS (`requestTakeBack(at)`) and plays none of the old buffer;
    the monitor's poll (10 ms) takes the members back, and the pump restarts
    the tail where it then is, faded in (`tailLateTakeBacks()`, counted on
    the tail too: `twLiveTail::lateTakeBacks()`).
    THE GATE (`twlive::departingHeld()`): an entry of the departing members
    (its flux tagged as theirs) is refused over a root page that holds them
    and summed over one that lacks them: before the disarm, inside a retake
    window, after a retaken disarm's window - whatever the entry's own
    disarm epoch (0 once taken back). Up to `kRetakeRecords` (4) windows,
    seqlock records like the page holds, cleared at `finishDisarm()`; inv.
    32's hard span edges follow the same predicate. THE RETAKE SEAM: a page
    of epoch >= T2 replacing, at the same position, a page in hand of [T,
    T2) - the in-hand page holds the members, the new one lacks them while
    the ring sums them again - is crossfaded and the ring faded in over the
    same frames (`AudioEngine::setLiveSeam()`'s retake pair,
    `liveRetakeSeamFades()`).
    THE ARM WINDOW: the tail plan carries no arm gate, so a restart after
    a wrap or a seek onto a root page frozen before the departing members
    armed (a readahead slow to re-freeze, or a cycle's pre-fetched loop
    start) summed the tail over a page that still HOLDS them - measured
    doubled for 9 blocks in (W), 3 of 8 runs under the 10-spinner load. At
    the disarm the monitor records the members' arm epoch A as a window
    [1, A) (`setRetake`), so their entries are refused over such a page.
    A lane whose output IS the departing member has no flux layer: the
    plan keeps the flux's tag as `wholeFluxTag` and its entries carry it as
    `twLiveRingEntry::wholeTag`, gated whole by the same windows (the
    retake windows above included).
    (d) A WRAP SEEN COMING (QBX-487; the author's `seek-inside-handback-
    no-gap` names the wrap with the seek). The clock carries the cycle end
    (`twEngineClock::setCycle()`, written by `twSpeaker::setCycle()`
    beside the engine's loop bounds, in timeline frames as `nextFrame`; end
    -1 with no cycle). Every wake that read the clock and is not itself a seek
    or a wrap, the pump weighs it (`LiveGraphPump::anticipateWrap()`):
    WITHIN `kWrapWindowMs` (200) of the cycle end - before it, and as long
    after should the RT not wrap there - a tail the worker still holds
    (Running, Complete, Restart) gets THE WRAP HOLD (`twLiveTail::
    holdForWrap()`: `claimForHandBack()` fails, as under a seek's hold, and
    apart from it so neither drops the other's), and a tail already
    Released is ASKED BACK AHEAD of the wrap (`requestTakeBack(E)`; not
    `tailTakeBackWanted_`, so the old buffer plays on). The monitor takes
    the members back at its poll as in (c) (Restart with no position), and
    the wrap's restart is the announced seek's: on the pump, before the
    block at the loop start, no gap and no fade. The wrap's restart drops
    the hold (`seekMade`). OUT OF THE WINDOW WITH NO WRAP MADE (the cycle
    switched off, its end moved, the RT past it): the hold is dropped, an
    ask not answered yet is withdrawn (`withdrawTakeBack()`), and a
    take-back made for nothing is UNRETAKEN (`twLiveTail::unretake()`, the
    pump: Restart with no position -> Complete, the old buffer - which
    nobody rendered meanwhile - as it was); the monitor claims it again and
    hands the members back once more. THE COST: a claim due inside the
    window waits for the wrap (the tail is restarted at the loop start and
    claimed about 10 ms after it, as any tail), and a claimed tail is
    re-owned up to 200 ms before the wrap instead of at it. A CYCLE SHORTER
    THAN TWICE THE WINDOW (400 ms) is not anticipated: the RT would never
    leave the window, every claim would be held and the tail restarted at
    each wrap until `kDisarmTailMaxMs` cancelled it; such a loop keeps the
    fallback (a late take-back at a wrap after the claim, as on main).
    Counters (`describe()`, APPENDED): `tailTakeBacks= tailSeekHolds=
    tailHoldExpiries= tailPumpRestarts= tailPumpFrames= retakeSeamFades=`,
    then (QBX-487) `tailWrapHolds= tailWrapAsks= tailWrapNoShows=
    tailLateTakeBacks=` (the tail's `wrapHolds() wrapAsks() wrapNoShows()
    lateTakeBacks()`, folded over every tail);
    `tailRestarts=` counts restarts at a seek or a wrap only, not a
    re-render at a seek's own request (`twLiveTail::rerenders()`). Pump:
    `tailPumpRestarts() tailPumpFrames() tailPumpTakeMisses()
    tailTakeBackAsks() tailTakeBacks() tailLateTakeBacks()`. Test seams:
    `LiveGraphPump::inTailRestartForTest()`; the qxa verb `wait-live-
    handback` (the monitor's stage). `set-live-tail-pace` now sleeps
    OUTSIDE the worker's busy window, so it slows the worker's throughput
    and not the pump's take (a paced block in flight held the take 10.7 ms
    and lost the block after the seek in (P), 5 of 9 runs).
    Gates: `playback_test` "QBX-454" (4), (6), (7), (9): the RT's output is
    BIT-IDENTICAL to the pump rendering the departing member itself from the
    FIRST frame after the seek (0 of 30720 - 81920 frames differ, 0 in the
    old come-in window, no fade-in), the pump renders the member only inside
    its own restart (178448 frames there: the 4 s chase pre-roll and the
    blocks), nothing renders a released processor. (7h) CI's order,
    deterministic: the tail complete, the seek announced, the claim tried
    before the pump sees the jump - it fails, the pump restarts. (8) the
    claim made, the seek announced: taken back, bit-identical from the seek.
    (8w) a wrap after the claim, the cycle end on the clock: asked back
    ahead of the wrap, taken back one block later, BIT-IDENTICAL from the
    first frame after the wrap (0 of 77824 differ; on main 03c68f43 the
    member was absent 2048 frames, then faded in). (8n) the claim due
    inside the window: held (refused 11 times), restarted at the wrap,
    bit-identical, no take-back. (8x) taken back ahead of a wrap that never
    comes (the cycle off inside the window): unretaken, claimed again,
    bit-identical to the pump rendering the member throughout (0 of 61440
    differ), never cancelled. (8l) the fallback, a wrap the pump does not
    see coming (a cycle of 8 blocks, under twice the window: no hold, no
    ask ahead), the monitor answering one block
    late: the member absent 2048 frames, then faded in and its own chased
    run (a note held past the cap is chased where it restarts, QBX-445). (10) a 27x
    departing instrument restarted on the pump at a seek: the staying track
    dark 6144 frames, as with the track still armed (6144), and the tail
    goes on (no run-out). QBX-540: (8u) the ask ahead of a wrap withdrawn
    (the cycle off, the monitor not answering), then an announced seek's
    take-back: unretaken by the pump's next wake, the seek finds the tail
    Complete (no-shows 2: the withdrawal and the unretake) and restarts it
    bit-identically (0 of 47104 frames differ); (11a) an unticketed seek's
    request first, the RT's jump inside the pump's next wake (its own work
    ending past the jump): a reposition, never a catch-up, bit-identical
    from the seek; (11b) the RT's jump (20 blocks) inside the restart a
    take-back answer lets the pump make after such a request: the restart
    reaches 2048 frames, not the jumped clock, and the next wake restarts
    the tail at the seek. Sabotage, each arm built from its own saved bytes
    and failing its case alone: the withdrawn ask forgotten (the seek finds
    the tail in Restart, no-shows 1); the catch-up excuse without
    `tailSeekExpected_` (a catch-up, no restart, every frame after the seek
    differs); the restart's reach without the guard (22528 frames).
    `live_takeback_inflight_freeze`: inv. 104's `set-arm-interleave
    mode="dependent"` armed after the claim, fired by the take-back of the
    announced seek: `liveOwnedRefusals=0`, one take-back; the ownership
    taken before the exclusion (sabotaged) fails it 3 of 3 with a refusal,
    while `live_arm_inflight_freeze`, `live_handback_seek_restart`,
    `_no_doubling`, `_wrap_claim` and `_wrap_staying` pass.
    "QBX-485 (inv. 34)" (7c): the retake window's
    verdicts, and a pull over pages on both sides of a take-back, 0 frames
    off with 3 hard edges. `live_handback_seek_restart` (S), (H), (P) and
    (C) (the seek after the claim, waited for with `wait-live-handback`): no
    silent run over 8 frames at the seek, like the armed reference (none of
    64 frames or more over capture 140000 - 160000), and 5 tails restarted
    with 1 taken back, none cancelled. `live_handback_no_doubling`'s seek
    now holds the claim whichever order the runner gives.
    `live_handback_wrap_claim` (QBX-487): a note held across the cycle
    [48000, 240000); (C) the wrap 0.8 s after the claim, (N) the disarm
    under 100 ms before the wrap: no silent run over 8 frames from capture
    200000 to 290000, as the armed reference (R) (main 03c68f43: 2048 frames
    at 240640 in (C) and (N), 3 of 3 runs), one sine after the wrap, and
    `tailWrapHolds=2 tailWrapAsks=1 tailWrapNoShows=0 tailLateTakeBacks=0`. Without the hold (sabotaged) (N) still
    sounds - its claim, made inside the window, is asked back ahead of the
    wrap too - and only the counters fail there; the hold's own sound is
    gated by (8n).
    (1) A wrap after the claim was not seen coming: CORRECTED BY QBX-487
    ((d)). A monitor that has not answered the ask within the window (a
    main thread blocked over 200 ms) takes the fallback - the member absent
    until the answer, then faded in (counted: `tailLateTakeBacks`) - GATED
    BY THE UNIT CASE `playback_test` (8l); the no-show is GATED BY THE UNIT
    CASE (8x). SWEPT (QBX-498, inv. 37): a take-back then a seek -
    `takenback.steady.seek` P4=3401 (the seek family of inv. 31); a worker
    that holds the members past the pump's wait -
    `departing.inblock.seek.timeout`, `departing.inblock.wrap.timeout`
    (pass since QBX-513: their P2=1000 P3=1 was the withdrawn D3, a
    fixture artefact, inv. 24).
    NOT COVERED: (1) no qxa reaches the late answer (8l) [NC-34.1] or the
    no-show (8x) - no qxa switches the cycle off inside the window
    [NC-34.2]; a take-back `aboutToSeek()` makes while the pump withdraws an
    ask is unretaken too (the seek then restarts the tail from Complete, as
    a seek before the claim), GATED BY THE UNIT CASE `playback_test` (8u)
    (QBX-540; stepped: the sweep's wrap carries no cycle end, so the ask and
    its withdrawal never run there), no qxa [NC-34.3]. (2) The
    restart's chase pre-roll is charged to the live thread at a seek, like
    an armed heavy track's (a seek already re-chases every live track
    there); a budgeted or worker-side restart that still meets the first
    block is not done [NC-34.4]. (3) A seek the monitor is not told of first
    (a caller that moves the engine without `setGlobalLocatorPos()`) after
    the claim is a pump-side ask, as a wrap; the product has no such caller
    [NC-34.5]. (4) The order inside the take-back (ownership last) is the
    arm's, GATED BY `live_takeback_inflight_freeze` (QBX-540: inv. 104's
    seam at the take-back; a qxa because the order is the monitor's and what
    it protects is a root page's freeze in flight, which the sweep does not
    model) [NC-34.6]. (5) CORRECTED BY QBX-538 ((e)
    below): a seek BACK by less than the pump's lead plus a block was not
    repositioned, with or without a tail in flight, and every live track was
    silent for the seek's length. (6) Two guards are
    defensive and no arm catches them now that the seek's own request keeps
    the queued run: the jump after that request is never excused as a
    catch-up (`tailSeekExpected_`), and the restart does not render on past
    a clock that jumped by more than the catch-up bound (both sabotaged
    together: `live_handback_seek_restart` 6 of 6 passed). SINCE QBX-538
    they act only at an UNTICKETED seek ((e)). GATED BY THE UNIT CASES
    `playback_test` (11a) and (11b) (QBX-540; stepped: each acts only when
    the RT's jump lands inside a chosen pump step, the request first, which
    the sweep's generated events - its seek requests after its jump - do not
    reach), no qxa [NC-34.8]. (7) The
    arm window and `wholeTag` are gated only by the unit verdicts and by (W)
    under load (the stale page is served in about 3 runs of 8 under 10
    spinners, so a sabotaged arm fails in about 1 of 8) [NC-34.9]. Windows
    and macOS [NC-34.10].
    (e) THE SEEK RUN (QBX-538; the author's decision, plan 61 §3.7). WHAT WAS
    WRONG, measured on main bcd8bb10 (`live_handback_short_seek_back`, 3 of 3
    runs): a seek back by d under the lead plus a block left EVERY live track
    silent for exactly d frames (512 -> 512, 1536 -> 1536), with or without
    a tail in flight; 2560 was gapless. The pump saw a seek only through the
    clock, and the RT stamps the clock at the target plus one callback (the
    callback that adopts the seek plays the live lane at the old position:
    `blockStart` is read before the pull), so a move back by at most one
    callback never reads as one, and one under the lead plus a block fails
    the distance test. THE TICKET: `twSpeaker::requestSeek()` numbers every
    seek (monotone, never 0) and `AudioEngine::requestSeek(T, ticket)` posts
    the pair under a sequence word; the pull that adopts it records the
    ticket (`takeAdoptedSeek()`; a pair torn by a second request reads 0,
    untracked). `SApplication::setGlobalLocatorPos()` hands (T, ticket) to
    `SLiveMonitor::seeked()`, which asks `LiveGraphPump::requestSeekTo(T,
    ticket)` while playing (a plain `requestReposition()` otherwise). THE
    SEEK RUN: the wake that reads a new ticket is a seek at T whatever the
    clock reads - a reposition there, neither the queue nor the timeline
    kept (so a tail in flight is restarted at T on the pump, as in (a)) - and
    its run is a seek run (`twLiveMixRing::beginSeekRun()`): the entries
    carry the new run, the consumer's current run does not move, so the old
    queue plays on until the jump. Until the RT has adopted the ticket, and
    until the clock has published the new timeline, the pump reads its clock
    as the target (`readClock_()`: the pace, lateness, a move back, a tail
    restart's reach and a chase's account all read T). Any other reposition
    that drops the queue meanwhile starts another seek run for the same
    ticket. The seek run is armed at the top of the wake that read the
    ticket, before its work (a tail restart, a chase at T) - armed after it,
    2 of 4 seeks in `live_handback_seek_restart` missed the jump - and a tail
    restarted at the target renders three blocks past it (by the real clock
    if the RT adopted meanwhile). THE ADOPTION: after the callback in which the engine adopted the
    ticket - its live mix and its clock stamp done - twSpeaker calls
    `twLiveMixRing::adoptSeek(ticket, clockSeq)`: the armed run of that
    ticket becomes the current run (the claim word moves with it), so from
    the next callback the old run is abandoned and the seek run plays. A
    seek run's entry the RT reaches before the adoption is HELD (silence,
    kept; `twLiveStreamStats::seekHeld`). The pump, seeing the adoption,
    settles the old run's unplayed frames (QBX-530's count, not served
    again) and reads the real clock from the publication `clockSeq` names.
    NOT READY IN TIME (pump class, O9/O10, counted): the RT adopted before
    the pump saw the request, or before the seek run was armed - a
    reposition at the REAL clock, whatever the distance (`seekRunsLate`);
    the run armed but not rendered far enough (a heavy chase at T) - the RT
    starves until it lands and the usual catch-up follows; the old queue
    dry before the jump - held silence; never adopted within
    `kSeekAdoptMaxMs` (200) - dropped, a reposition at the real clock
    (`seekRunsAbandoned`); a second seek first - a new seek run for the newer
    ticket. An unticketed request (a re-root's seek, a caller that moves the
    engine without `setGlobalLocatorPos()`) keeps (a)'s rules, the seek's own
    request keeping the queued run while a tail is in flight. A WRAP TAKES
    NO TICKET (QBX-543; the author, "accept, gate the rest"): it keeps
    (a) and (d), the clock moving back; with a cheap chase every live track
    is gapless at it, with a tail in flight and after a take-back
    (`live_handback_wrap_staying` (R), (D), (B)), and a wrap whose chase
    outlasts the pump's slack is the not-ready-in-time case above,
    ACCEPTED (measured with a 60 ms chase: every live track silent 2048 -
    3072 frames, with or without a tail; the sweep's `departing.*.wrap` and
    `takenback.steady.wrap` show it as pump class, plan 61 §7
    sweep-model-limits). Counters:
    `LiveGraphPump::seekRuns() seekRunsAdopted() seekRunsLate()
    seekRunsAbandoned() seekRunUnplayed()`. Gates: `live_handback_short_seek_back`
    (R) both tracks armed, back 1536; (S) a tail in flight, back 1536; (T)
    back 512; (U) back 2560: no silent run over 8 frames on either track's
    channel over capture 140000 - 170000 (main: 1536, 1536, 512 frames at
    145408); the sweep's `seekback` cells (pump.steady, departing.posted /
    inblock / complete: back 437 in the product's order), pinned passing
    with a gap in front of queued future entries counted in P2 (main: 437
    frames in each departing cell), and held: the RT never meets the future
    there. Sabotage (the pump ignoring the ticket): the qxa fails (1536 /
    1536 / 512 frames) and the four cells fail (P2=874 and 413, the held
    check), each on its own.
    NOT READY IN TIME, FORCED (QBX-544): `playback_test`'s QBX-544 block,
    stepped, gates (3) the old queue dry - held, silent exactly past its end,
    counted starved, gapless from the jump; (4) never adopted - given up by
    the first wake after `kSeekAdoptMaxMs` and none before, gapless at the
    real clock; (5) a second seek first - the first ticket's adoption
    switches nothing, gapless from the second; and QBX-530 across a seek
    run - the old run's unplayed frames counted exactly, not served again.
    One sabotage arm each fails its case (plan 61 §3.7).
    A SEEK GIVES NO INPUT BACK (QBX-545; the author's decision, a replay
    across a seek is a defect). The reposition a ticketed seek makes at
    the REAL clock - the RT jumped first (`seekRunsLate`) or the seek run
    given up (`seekRunsAbandoned`) - was a plain restart, so QBX-530's
    CaptureBridge replay served the input of the entries it dropped again
    (measured on main 9254fa46: 2048 frames and a rewind at (4)'s give-up,
    1024 and a rewind when the RT jumped first). It now keeps the seek's
    rule, as the adoption does: what it drops is counted in
    `seekRunUnplayed`, never served again, and a replay owed from an
    earlier restart is dropped with it (`applyReposition()`, marked by the
    wake that makes the seek's reposition). QBX-530's replay stays for
    every restart that is not a seek (inv. 17 as amended). Counted in
    `restartReplaysSinceSeek() restartUnplayedSinceSeek()` (0 across a
    seek). Gates: the QBX-544 block's (4) (`restartUnplayedFrames`
    unchanged, no replay, no rewind, the seek run's frames counted exactly)
    and (L) (the RT jumps first: the same, the old queue's 1024 counted);
    `live_seek_no_replay` at product level through `inject-seek-late`
    (`LiveGraphPump::deferNextSeekForTest()`). Sabotage (the seek's
    reposition counted as a restart): (4), (L) and the qxa fail, each on its
    own. A SEEK WHILE STOPPED IS STILL QBX-530'S RESTART: a plain
    `requestReposition()`, and it replays; making it a seek brought
    QBX-530's empty pulls back (`inShort` 3 - 7, `inMargin=0`). The author
    decided (2027-01-01) that it keeps the replay: while stopped, input has
    no timeline position, and the frames served again are ones the RT never
    played, so nothing is heard twice (plan 61 §3.7).

35. A DISARM OF THE TRACK WHOSE GENERATOR THE JOIN WORKER RE-CHASES, WHILE
    THE CHASE RUNS, NEVER GIVES THE GENERATOR TWO RENDERERS, AND NO
    REPUBLISH WHILE A JOB RUNS WAITS FOR THE WORKER (QBX-486).
    A CONSEQUENCE (QBX-507, plan 61 M8) of inv. 29's A CHANGE OF DIRECTION
    (Re-chased -> Departing) while the worker is inside a block, and O1-O10:
    a processor passes from the join to the tail in one transfer (O1, inv.
    38), so the tail may render it only once the join has let go (O2, inv.
    43), and no pump call waits for a lock on a processor the pump does not
    own (O8, inv. 40). The rule as built, kept under this number for the
    references:
    Inv. 33's
    deferral had no gate (QBX-482's S6 passed everything): a synchronous
    harness steps the pump and its workers one after another, so the pump
    never decides while the worker is INSIDE a block - the only time the
    deferral matters.
      THE DEFERRAL. The adoption of the disarm cancels the job (inv. 33:
      the track is masked now); while the worker is still inside a block of
      it (`!join_->idle()`), `decideTail()` leaves the tail Pending
      (`tailDeferrals()`, one per wake) and decides again at the next wake;
      once the worker has let go the tail is handed off as any (inv. 22).
      Between two blocks there is nothing to wait for: handed off at the
      adoption.
      NO WAIT FOR THE WORKER'S LOCK (D1, a defect on main since QBX-482).
      The worker holds a slot's lock for a whole render, and an arrival's or
      a re-chased generator's first render is its reset, chase and 4 s
      pre-roll. Inv. 33's adoption scan for a self-requested kept reposition
      asked `isGenerator()` of every unmasked insert first, the join's
      included, so any plan adopted while a job ran (a disarm, a fader move)
      parked the pump behind the worker and the whole lane went without:
      `live_disarm_mid_rechase` on main, Back (the rest of the lane) dark
      37889 frames and Fold's sine missing 50058, against 13313 and 36746 -
      37770 with the fix. The scan asks the lock-free questions first:
      the pump's by the owner table (`mayRender()` on the insert since
      QBX-500, inv. 43; `joinHolds()` before it: a re-chased generator's
      override or any processor of the job's tracks), live-owned, rendered
      by this pump before. Rule: the pump never calls a locking slot method
      on a processor the join worker holds (inv. 40, held from M2).
    Counted: `tailDeferrals()`; `assert-frozen-lane`'s APPENDED
    `tailDeferrals=` (`minTailDeferrals`).
    Gates: `playback_test` "QBX-486" (QBX-482's fixture with three virtual
    threads, the pump and both workers on clocks of their own; an arrival
    rendered before the re-chased generator in each of the job's blocks,
    and the disarm made from INSIDE the arrival's render on the worker, the
    pump's wake on a real second thread given 2 s; (1) in the job's first
    block, (3) in a block after the generator's chase, (B) between blocks,
    (S) with a seek at the same wake): the wake never blocked, deferred
    inside a block and immediate between blocks, the tail worker renders the
    generator only once the join let go, the join never after it, the pump
    never after the disarm, one chase on each worker, the staying track
    never dark (but at the seek of (S), which re-chases every track: inv.
    34), no chase miss, no doubling. `live_disarm_mid_rechase` (every chase
    250 ms, all lanes disarmed 60 ms after the arm: Fold's sine missing only
    for the re-chase's bound, 40000 frames, never stepping) is registered
    DISABLED: 2 of 25 quiet runs (0 of 10 under ten spinners) take the
    flaky path described below (main's state before QBX-488); it passes in
    the rest and is run by hand.
    SABOTAGE (each arm from its own saved bytes, rebuilt, restored,
    rebuilt): S6 (QBX-482's: the deferral removed) fails "QBX-486" (1), (3)
    and (S) - handed off inside the block, the tail worker rendering the
    generator 48 times while the join held it and the join 45 times after,
    one extra chase in (3) and (S); `live_disarm_mid_rechase` does not see
    it (the product's disarm below). D1 (the scan asking `isGenerator()` first,
    main's code) fails "QBX-486" (1) and (3) (the wake blocked) and, run by
    hand, `live_disarm_mid_rechase` (Fold's sine missing 50058 > 40000).
    (Correction 2026-12-23, QBX-488: the decision is made - the author's
    O1, `disarm-mid-rechase-hands-join-buffer-to-tail` - and built: inv. 36.
    The disarm no longer cancels the job, so THE DEFERRAL above is reached
    only for a job an earlier plan cancelled (a lag that grew, a seek) whose
    worker is still inside a block; `live_disarm_mid_rechase` is ENABLED.
    The paragraph below is main's state before QBX-488, kept as measured.
    Correction 2026-12-31, QBX-505, plan 61 M6: what the tail is handed is
    the job's RECORDS - the re-chase's record of its assembled block and an
    arriving root's output record, inv. 36 - not a buffer of the job's that
    the tail asks the job to copy.)
    WAS AN OPEN DECISION, DECIDED AND BUILT BY QBX-488 (inv. 36; swept since
    QBX-498 in `rechased.posted.disarm` and `rechased.inblock.disarm`, both
    passing): THE DEPARTING TRACK'S OWN MATERIAL AT THAT DISARM. As
    measured before QBX-488: the job that was re-chasing the generator is cancelled, so
    the tail worker must chase it at the tail's first block; the run-out
    rule (inv. 22) finds nothing published there and cancels the tail, and
    the departing track - the generator AND the rest of its material - is
    silent until the re-summed page. `live_disarm_mid_rechase`: Back,
    Fold's own frozen input and audible up to the disarm, dark 13313 frames
    at the tail's first block (tail RUN-OUT, 0 of 191488 frames published).
    "QBX-486": a step of 0.25 where the disarm took the generator before
    its re-chase faded it out, or a one-block cut-in at the hand-off, then
    the tail run out; (S) a seek at a deferred wake loses inv. 34's restart
    on the pump (handed off one block after the seek, as a plain hand-off).
    And in 2 of 25 quiet runs of `live_disarm_mid_rechase` the tail plan is
    adopted at a reposition that drops the queued run, so the hand-off is
    inv. 34's restart on the PUMP, which chases the departing generators
    there (250 ms each): the whole lane dark about 0.75 s (an excused
    catch-up of 23552 frames), Fold's sine missing 59273 frames. Where that
    reposition comes from is not established.
    A hand-back drop (live-handback-no-doubling-not-accepted); the fix is a
    design choice (QBX-486's report: keep the job and hand its buffer to the
    tail, or let the tail come in faded after its own chase) and is not
    made (then; QBX-488 made it).
    NOT COVERED: the monitor publishes the tail plan about 265 ms after the
    disarm's first plan in that case (about the worker's 250 ms chase), so
    the product never reached the deferral on this box; since QBX-488 the
    deferral is reached only after a cancel, swept in
    `rechased.cancelled.disarm` (passes since QBX-513; its P2=1000 P3=1
    was the withdrawn D3, inv. 24) [NC-35.1]; Windows and macOS [NC-35.2].

36. A DISARM OF A TRACK THE JOIN WORKER STILL RENDERS PART OF HANDS THE
    JOB'S BUFFER TO THE TAIL; THE JOB IS NOT CANCELLED (QBX-488; the
    author's `disarm-mid-rechase-hands-join-buffer-to-tail`, the O1 of
    QBX-486's report).
    A CONSEQUENCE (QBX-507, plan 61 M8) of inv. 29's A CHANGE OF DIRECTION
    (Arriving or Re-chased -> Departing) and O1-O10: the part moves to the
    tail worker's instance by passing its RECORDS, each keeping its one
    writer until the hand-over at the job's frontier (O3, inv. 44) and
    nothing below that frontier rewritten (O4, inv. 45); from the frontier
    the tail owns the processors and continues their runs (O1/O2, invs. 38,
    43), so the part is never rendered by both workers and never chased
    twice; a lag that grows holds the run and replays the difference from
    the generator's material record, material it never rendered being
    missing (O6, inv. 46). The rule as built, kept under this number for
    the references:
    "Part" is a generator the job re-chases (inv. 33) or
    a track the job brings in (inv. 29). Inv. 35 cancelled the job there. The
    tail worker then had to chase the generator again at the tail's first
    block, found nothing published and ran out, and the departing track, its
    generator AND the rest of its material, went dark until the re-summed
    page: a hand-back drop (live-handback-no-doubling-not-accepted).
      THE ADOPTION. A plan that carries a tail may take the departing parts
      of a running job without ending it. A re-chase entry whose processor
      sits on a masked track of the same width, at the same lag or a smaller
      one, becomes the TAIL's. So does a root of the job whose whole subtree
      departs with the same inserts and lags. Only a tail still Pending and
      not yet given a job may take parts, and only when the job's plan holds
      no tail of its own (the tail would hold that plan: a cycle). Parts
      claimed by a plan whose tail is never handed off are decided again at
      the next adoption. `decideTail()` hands off AT ONCE (no deferral;
      `tailDeferrals()` stays 0) and gives the tail the job, the parts, and,
      when the hand-off is at the job's `want`, the pump's fade-out of those
      generators (inv. 33's, rendered at the post). From then on the pump
      plays none of those parts and waits for none of them: the wait at the
      job's first block asks the owner table whether a track the pump
      renders, or an override on one, is still the job's
      (`jobPartOnPump_()`; `joinPumpOwns()` read the job's own `rootOwner_`
      / `rechaseOwner_` until QBX-500).
      ALSO NOT CANCELLED: (a) AN ARRIVAL THAT LEAVES THE PLAN WITHOUT A TAIL
      (a child of a member that stays, so the freeze path owns it again) is
      DROPPED from the job (`twLiveJoin::dropTrack()`): the job no longer
      renders it and goes on with the rest (`joinDrops()`). A re-chased
      generator gone from the plan is dropped likewise. (b) A plan that
      SHRINKS a held generator's lag RETARGETS the job
      (`twLiveJoin::retargetRechase()`, `joinRetargets()`): before its next
      block the worker renders the generator's material forward by the
      difference (`catchUpLive()`, output discarded, the excused catch-up's
      mechanism), and a generator not chased yet simply chases at the new
      lag. (Correction 2026-12-30, QBX-503, plan 61 A5
      `rechase-shrink-skipped-material-kept`: the output is KEPT - within
      `catchUpLive()`'s bound, whose test `catchUpLiveAccepts()` now asks,
      the worker brings the generator through the skipped range in the
      slot's own chunks with its output written into the history, so a
      shrink then a grow back past it replays the real material, where it
      had replayed ring frames never written for that material; beyond the
      bound the history starts again at the new material and the replay
      below it is missing, as before. Correction 2026-12-31, QBX-535: the
      live event source is held back through that range
      (`twPluginSlotProcessor::holdLiveEvents()`), as the catch-up never
      collected it, so a live event mapped before the shrink's block lands at
      the block's first frame, not in the skipped range nobody hears.) No
      second chase. A lag that GROWS still cancels (the material
      would have to go back). This is the product's first disarm plan:
      the latent arrival that moved D leaves, so D moves back.
      (Amended 2026-12-27, QBX-490: (b) for a lag that GROWS, below; (c) a
      part departing under a tail already handed off.)
      THE TAIL. `twLiveTail::attachJoin()`, then per block
      (`joinBlock()`): below the job's frontier it PLAYS THE JOB'S BUFFER,
      while the job still runs too. (QBX-505, plan 61 M6: THE HAND-OVER
      PASSES A RECORD - each part the tail takes names the job's record it
      is played from, `JoinRechase::rec` / `JoinRoot::rec`: the re-chase's
      own stream record of the block the job ASSEMBLED - its history
      replay, the seam crossfade and the fade-in after missing material are
      the job's, made once, never the readers' (plan 61 N3: a seam made by
      each reader would need its fade state carried between them, the A9
      class) - or an arriving root's output record; the tail reads it as
      the pump does, `readAhead()` through [`want`, `written()`).) Frames
      below the frontier are final, and the worker - done
      `margin` blocks past the pump's block, which the tail is at or past -
      never laps them in its `margin` + 4 block buffer; the tail is at most 3
      blocks past the pump, inside the margin, so the job's target needs no
      second consumer). It plays a re-chased generator through the insert
      substitution of `twlive::renderLiveTrack()` (no longer the pump's alone)
      and an arriving root as a block summed at its parent, faded in when
      first heard after `want`. At the frontier THE JOIN HANDS THE PROCESSORS
      TO THE TAIL (`joinHandOvers()`): the tail renders them from there,
      continuing the job's run (delay lines carried from the job's plan, a
      fade-in still owed finished on the tail's own render). Before the
      frontier, when the pump has `kJoinAheadBlocks` (3) blocks of the tail
      in hand (2 once the buffer sounds: the run-out rule's), the tail WAITS
      for the job and renders nothing (`joinWaits()`). Short of that it
      renders the block without the job's part (`joinSilentBlocks()`: the
      part's gap, as on the pump; once the buffer sounded, a dropped block
      that fades in again). The pump passes its block to the tail
      (`setPumpAt()` in `tailBlockAt()`). A silence end is not taken while
      the job holds a part.
      NEVER TWO RENDERERS. The tail renders a job's processor only after the
      hand-over, and the job never renders it after that: the job renders up
      to the frontier and is done at that block; the tail hands over only
      once the job is Complete, or Cancelled AND idle (then late, the
      processors forgotten, `joinLateHandOvers()`). A tail that ends with
      parts still the job's (cancelled, complete at its cap) drops them
      from the job (`abandonJoin()`), and `waitIdle()` also waits out the
      job's block in flight, so the monitor's hand-back never gives the
      freeze path a processor the job is still rendering.
      A SEEK OR A WRAP. The seek cancels the job (inv. 29). A restart of the
      tail (inv. 34, on the pump or the worker) first drops the job once its
      worker is idle (`dropJoinForRestart()`, counted late); the restart then
      repositions the processors with every member. On the pump it waits
      for that up to 50 ms (one worker block), else the worker's restart is
      the fallback (`tailPumpTakeMisses()`).
      THE 2-IN-25 WHOLE-LANE DARK (QBX-486's open item, inv. 35, found here). The
      product's disarm is two plans. The first (the arrival out, D back)
      cancelled the job; when the cancelled job let go, `releaseJoin(forget)`
      gave the generator back to the PUMP with its continuity forgotten, and
      the pump's next render of it was a 250 ms reset and chase ON THE PUMP.
      The pump fell behind, the tail plan was adopted at that fall-behind's
      reposition, and a hand-off at a reposition is inv. 34's restart on the
      pump, which chased the departing generators there. (a) and (b) above
      remove that cancel, and with it the whole chain.
    Counted: `tailJoins()`, `joinRetargets()`, `joinDrops()` (pump);
    `joinHandOvers()`, `joinLateHandOvers()`, `joinGapFrames()` (from `want`
    to the first block of the buffer heard), `joinWaits()`,
    `joinSilentBlocks()` (tail); `SLiveMonitor::describe()`'s APPENDED
    `tailJoinHandOvers= tailJoinLate=` (shell CONTRACT), folded at each
    hand-back. Not `assert-log`: the live threads' log records are dropped
    under contention (TwLog's try_lock), measured 10 of 50 under load.
    Gates: `playback_test` "QBX-486/488" (inv. 35's fixture with modes (1),
    (3), (B), (S) and three new ones: (N) the ARRIVING track disarmed in the
    job's first block, (L) the arrival leaving with no tail, (P) the
    product's two passes, the arrival out and the lag 4800 -> 0, then the
    tail plan). For each: the job is never cancelled (except by (S)'s seek),
    there is no deferral, and the tail is handed the departing part. The join
    hands over at its frontier, late=0, and the buffer is heard within
    QBX-482's re-chase bound (`backBy`, 21572 frames at 20x). (S) is counted
    late once. Dropped and retargeted exactly in (L) / (P). The tail renders
    a job processor only after the hand-over, the join never after it, the
    pump never after the disarm. Each processor is chased ONCE ((S): once
    more at the seek). The departing track's frames below level after the
    disarm form ONE run within that bound, and it sounds up to its tail's
    end. (L): the leaver is silent and the re-chase completes. Stay is never
    dark, there are no misses, nothing doubles, and no step exceeds 0.01 on
    either channel (but (S)). MEASURED (virtual clock, identical every
    run): the departing part's gap 12288 frames from `want` ((1), (N), (P)),
    against 10351 for the same re-chase with no disarm (QBX-482 (U)): the
    tail's 2 blocks ahead of the pump are 2 blocks of the part's gap; (3)
    and (B) 4212 / 9332 frames after the disarm; resets 1. On main ((1)):
    the tail starved, the generator was missing 175220 of 176400 frames, and
    it was chased twice. `live_disarm_mid_rechase`, ENABLED again: LEFT (Back,
    Fold's own material) longest gap 1 frame (on main 13313, and in 2 of 25 runs the whole lane dark), and Fold's sine missing
    23434 - 28554 frames (bound 40000). `tailJoinHandOvers=1 tailJoinLate=0`. 50 of 50 quiet runs and 50 of 50 under ten spinners pass (largest sine residual 0.0065).
    SABOTAGE (each arm from its own saved bytes, rebuilt, restored,
    rebuilt): A1 (the insert substitution the pump's alone again) fails
    "QBX-486/488" in (1), (3), (B) and others: the tail renders the
    generator 47 times while the join holds it, and the join renders it 45
    times after that, with a second chase and a 0.25 step. A6 (the pump's
    fade-out not handed to the tail) fails (1): a 0.25 step at the hand-off.
    A7 (the tail never waits for the job) fails (1), (3), (B), (N), (P):
    172 blocks rendered without the job, no hand-over, the generator missing
    174075 frames. A3 (a shrunk lag cancels, as on main) fails (P), and
    `live_disarm_mid_rechase` fails too: no hand-over, and Fold's sine is
    missing 37770 frames, against the 40000 bound for a job never cancelled
    (24458 when it is not). A4 (an arrival that leaves the plan cancels)
    fails (L) and (P), and the case (no hand-over, 36746). A8 (main's cancel
    and deferral in place of the hand-over) fails every mode but (L), and
    the case (no hand-over, 37770). A5 (a restart that does not drop the
    job first) fails (S): the hand-over is counted both late and at the
    frontier. A9 (the pump's fade-in state not carried) fails (C) only, on
    `joinGapFrames()`. The fixture does not reproduce the audible step that
    3 of 50 quiet runs of the case showed before the fix (a sine residual of
    0.13 - 0.61 at the hand-off: the pump had played the finished job's
    buffer, and the tail started a second fade-in). The case's run under A9
    passed. An earlier arm, the job's done target ignoring the tail
    (`setTailAt()`), failed nothing. The target was redundant (the tail
    renders inside the margin) and was removed.
    (As of QBX-488 two cases were ungated, both covered since QBX-490,
    below: a lag that GROWS while the job runs cancelled it - now held,
    swept in `rechased.inblock.laggrow`, passing; a tail plan adopted while
    the tail is already Running (a second disarm inside the first tail) did
    not take a job's parts - now (c), dropped from the job.)
    NOT COVERED: a second disarm inside a running tail - the monitor
    finishes the first hand-back first (SLiveMonitor::reconcile); swept in
    `departing.posted.disarm`, `departing.complete.disarm` P3=1,
    `departing.inblock.disarm` P3=2: the first departing track is cut hard
    from the ring and absent until its re-summed page lands (inv. 37's D6,
    QBX-515) [NC-36.1]. A job processor whose plan maps it to a pump track
    (re-armed after its tail was cancelled) ends the job, as before: its
    tracks start over on the pump [NC-36.2]. Windows and macOS [NC-36.3].
    AMENDED (QBX-490): A LAG THAT GROWS WHILE THE JOB HOLDS THE GENERATOR,
    AND A PART THAT DEPARTS UNDER A TAIL ALREADY HANDED OFF, KEEP THE JOB.
    Each processor is still chased ONCE.
      (b) FOR A GROW. The generator's material moves BACK by the difference,
      and a generator cannot render backwards. A second chase is what main
      did (cancel, then the pump or the tail chased it again). Instead the
      worker keeps each re-chased generator's output in a HISTORY indexed by
      material position: since QBX-504 (plan 61 M5) the generator's
      OWN-OUTPUT RECORD (`twLiveOutputRecord`, MATERIAL domain, invs. 44-46;
      `twLiveJoin::historyForTest()`), holding at least
      `twLiveJoin::kHistorySeconds` of material and never less than the
      job's buffer. Its `frontier` is the material the generator's run has
      reached (the slot's continuity: each render continues there and
      appends what it rendered, O4); its `floor` the first material held -
      the run's start (its chase, a shrink beyond the catch-up's test, an
      arriving generator's new run: `restartAt()`), or `frontier - cap` once
      the run is longer than the ring. The join worker is its one writer
      (O3), inside the member's step; it is read only by material
      (`readMaterial()`, O6). The seam assembly - the fade-in after missing
      material, the crossfade from the old run, the lag rendered last -
      stays with the job (plan 61 N3), and what it assembles is written
      into the re-chase's OWN stream record (QBX-505, M6:
      `twLiveJoin::rechaseRecord()`), the block the consumers play - apart
      from the history, which holds the generator's raw output by
      material. At the block where the worker takes the grown
      lag the generator HOLDS its run: the job plays the difference AGAIN
      from the history, crossfaded over the plan's `fadeFrames` from the old
      run's continuation (which the worker renders on for that crossfade),
      the form of the alignment delay's growth (the author's convention
      dec11a35: the difference is repeated once, crossfaded). Material the generator never
      rendered (before its chase, or older than the history) is SILENCE,
      and the first frames after it fade in from there
      (`twLiveJoin::missingFrames()`). The job completes only once every held
      generator renders IN STEP again (its material at the job's frontier
      is that frontier minus its lag, no seam in progress): whoever renders it from
      the frontier (the pump, or the tail after a hand-over) continues its
      run, so neither re-chases it (a consumer's render that saw the
      material jump back would reset it). Until then a worker more than
      `margin` + 2 blocks ahead of the pump naps (200 us, outside its block)
      instead of lapping the buffer.
      A grow that reaches a job already COMPLETE but not handed back REOPENS
      it (`twLiveJoin::reopen()`, Complete -> Running, posted to the worker
      again; `joinReopens()`): the pump then plays the buffer below the
      frontier as a running job's, and when its block is past the frontier
      with slack in the ring it WAITS for the worker (the wait rule of the
      job's `want`); a block it cannot wait for is dropped and faded in
      again (`joinReopenSilent()`, 0 in every gate).
      A shrink is as before (rendered through, no seam). A lag that moves
      for an ARRIVING root of the job (inv. 29's mapping) still cancels.
      (Correction 2026-12-27, QBX-492: no longer - an arriving generator's
      moved lag is held the same way: inv. 29's QBX-492 correction.)
      (c) A PART DEPARTING UNDER A TAIL ALREADY HANDED OFF (a second disarm
      inside the first tail, or a tail no longer Pending) can no longer be
      taken by that tail; it is DROPPED from the job (`dropTrack()` /
      the re-chase entry's drop, `joinDrops()`), which goes on with the
      rest. It was a cancel. The departing generator then sounds only as
      the freeze path's page, the hand-back rule's subject (inv. 22).
    Counted: `joinGrows()` (plans that grew a held lag), `joinReopens()`,
    `joinReopenSilent()` (pump); `twLiveJoin::regrows()`, `heldFrames()`
    (frames played again from the history), `missingFrames()`, folded into
    the pump's test seams at each job's end; `assert-frozen-lane`'s APPENDED
    `joinGrows= joinReopens= joinDrops=` (`minJoinGrows`, and `maxJoinCancels`
    on the existing `joinCancels=`).
    Gates: `playback_test` "QBX-486/488" grew five modes. (G) Dep's lag
    grows 4800 -> 9600 inside a worker block after its chase; (GD) the same,
    then Dep departs (the tail takes the grown part); (GC) the grow (4800 ->
    14400, more than the job's buffer) once the pump plays the finished
    job's buffer, which reopens it; (R) Dep departs under a tail already
    handed off; (GL) a light Dep, grown two blocks after `want`. For each:
    the job is never cancelled, never late, handed back once; each processor
    is chased once; Stay is never dark, nothing doubles, no step above 0.01
    on Stay's channel. For a grow: `joinGrows()` = `joinRetargets()` =
    `regrows()` = 1, a reopen only in (GC)/(GL), `joinReopenSilent()` = 0.
    DepGen TAGS its output with its material position (1e-5 x (material mod
    500)), so the fixture reads which lag it hears: after the grow only the
    new lag, never the old one again but the seam's crossfade (at most one
    `fadeFrames`). (G)/(GD): the gap is one run within the join's bound;
    (GC): played again from the history (`heldFrames()` > 0), nothing
    missing, no frame below level after the grow; (GL): missing at most the
    grow (4800), silent only there. (R): one drop, the arriving track one
    run. And (C2): mode (C) with a crossfade three blocks long, so inv. 33's
    fade-in owed at the hand-off spans blocks: the step A9 left unseen.
    "QBX-504" (plan 61 M5) reads the history's record itself: (F) a
    material record whose floor is the chase's material and whose frontier
    is the material the run reached; a read one frame below the floor and
    one at the frontier are MISSING, the frames between are the real
    material (a reference render); past the ring the floor trails the
    frontier by exactly the capacity (>= kHistorySeconds); (G) a grow of
    7200 plays the history ONCE (`heldFrames()` = 7200 + the 120-frame
    seam the old run renders ahead, nothing missing); (W) across a chase, a
    shrink's bring-forward and a grow, floor and frontier never move back
    and the frames written equal the frontier's advance (nothing written
    twice). SABOTAGED (QBX-504, each arm from its own saved bytes, rebuilt,
    restored, rebuilt, the marker grepped): (a) the pump may render a
    generator the job owns (its override read as the pump's) - 83 FAIL
    lines of `playback_test` (QBX-482's "the pump renders the re-chased
    generator on NO block while the worker holds it (never two renderers)"
    among them) and 42 sweep cells (P5, P4; the sweep's P1 stays 0); (b) the
    1 s capacity floor dropped (the history only the job's buffer) - QBX-490
    "staying track never goes without" and (GC), QBX-492's and (AC),
    QBX-504 (F), and `rechased.{complete,reopened}.shrinkgrow`; (c) the
    shrink's bring-forward written 64 frames off its material index -
    QBX-503 (A)/(A2) and `rechased.complete.shrinkgrow` (P4 2404).
    `live_grow_mid_rechase`: live_disarm_mid_rechase's construction plus
    Later, a sine through tw.test.clap.latency armed with latency 0; Late's
    arm re-chases Fold's sine (chases 250 ms), and 330 ms later Later's
    latency is raised to 9600: D 4800 -> 9600, Fold's lag GROWS while the
    worker holds it (a latency republish: the arrivals' own lags stay).
    `maxJoinCancels=0 minJoinGrows=1 maxChaseMisses=0`; LEFT (Back) longest
    gap 64; RIGHT (Fold's sine) gap 40000 and residual 0.02.
    MEASURED (virtual clock, identical every run). On main 76a1c3fd: (G)
    cancelled, Dep reset 3 times, the WHOLE lane (Stay) dark 16384 frames,
    a 0.75 step; (GD) cancelled and deferred, the tail cancelled after 1024
    frames, Dep never heard again; (GC) as (G); (R) cancelled, New re-chased
    on the pump (dark 1024 frames, a 0.25 step), Dep silent. With QBX-490:
    (G) one reset, Stay never dark, Dep one gap of 10347 frames (QBX-482's
    (U) 10351), 4920 frames played again, 3776 missing (inside the gap,
    never heard); (GD) the tail hands over at the frontier, gap 13312; (GC)
    reopened, 9720 frames played again, nothing missing: 2838 frames at the
    old lag, a 119-frame crossfade, the new lag from there, no gap; (R) one
    drop, New intact; (GL) 704 frames missing, one faded dip of 814
    frames. `live_grow_mid_rechase` on main's playback module, 5 of 5: the
    job cancelled, the whole lane dark (Back silent 72704 - 73728 frames
    from 242688), Fold's sine missing 97161 - 98185 frames, residual 0.30.
    With QBX-490: Back's longest gap 1 frame, Fold's sine missing 24458 -
    25483 frames, largest residual 0.0065, `joinGrows=1 joinCancels=0`: 50
    of 50 quiet runs and 50 of 50 under ten spinners. `playback_test` 50 of
    50 quiet and 50 of 50 under ten spinners; `live_disarm_mid_rechase` 50
    of 50 under ten spinners.
    SABOTAGE (each arm from its own saved bytes, rebuilt, restored,
    rebuilt; FAIL lines of playback_test): B1 (a grow cancels, as on main)
    25, every grow mode and the case (whole lane dark 71680 frames, sine
    missing 96137). B2 (a second chase at the grow) 8: one chase per
    processor, (GC), (G) gap, (GL), Stay's step. B3 (no crossfade at the
    seam) 2: (GC) and Stay's step. B4 (done without being in step) 5: the
    consumer re-chases, (GC), Stay's step. B5 (a Complete job never
    reopened) 9. B6 (the pump reads a reopened job as a finished one) 3:
    (GC) and Stay's step. B7 (a part under a handed-off tail cancels, as on
    main) 4: (R). B8 (no fade-in after missing history) 1: Stay's step.
    A9 (the pump's fade-in state not carried to the tail) 5, AUDIBLY now:
    (C) a 0.25 step at the hand-off (the fixture's step check now sees the
    tail's second fade-in, besides `joinGapFrames()`), (C2) a 0.083 step
    there.
    B10 (the worker never naps out of step) 4, only with (GC)'s grow larger
    than the buffer ((GC) at 9600 did not reach it: 0).
    (A lag that moves for an ARRIVING root of a running job cancelled the
    job - covered since QBX-492, inv. 29's QBX-492 correction; swept in
    `arriving.*.laggrow`.)
    NOT COVERED: a light generator grown before its history reaches back far
    enough is silent for the material it never rendered ((GL)'s dip): the
    price of one chase per processor (A4) [NC-36.4]. A shrink's seam is not
    crossfaded (as before; D5, QBX-516) [NC-36.5].
    SWEPT (QBX-498, inv. 37): the shrink's seam - `rechased.complete.lagshrink`
    P4=1 (one hard jump); shrink then grow back - `rechased.posted.shrinkgrow`
    and `rechased.inblock.shrinkgrow` pass, `rechased.complete.shrinkgrow`
    P3=2 P4=1 (P3=0 since QBX-503: the grow replayed 2400 frames the
    history never held; inv. 36 (b)), `rechased.reopened.shrinkgrow` P4=1,
    `rechased.cancelled.shrinkgrow` passes (P4 0 since QBX-501; P2 and P3
    0 since QBX-513 withdrew D3).
    THE RENDERED-AHEAD RECORDS (QBX-505, plan 61 M6) are a representation
    change (inv. 39): the sweep's log is byte for byte main's, and every
    `playback_test` measurement is unchanged (only wall-clock lines differ,
    as between two runs of main). Gates: `playback_test` "QBX-505" (A) a
    read is the frames written at those indices, across the ring's end, and
    nothing at or past the PUBLISHED frontier (a block the record holds but
    has not published included), lapped, or before the run; `whole` all or
    nothing; (N) a new run holds nothing of the old; (S) a null channel
    writes silence; (C) across a grow's seam the re-chase record holds the
    job's crossfade of the old run into the replay, both read back from the
    history, then the replay alone. SABOTAGED (each arm from its own saved
    bytes, rebuilt, restored, rebuilt, the marker grepped): (a) the read
    ahead allows a block at the frontier - "QBX-505 (A)" and (N)/(S) fail,
    nothing else: every reader tests the frontier itself before it reads,
    so the record's test is a second line (QBX-454 (1) does not see it);
    (b) the tail reads the handed records a block early - 8 sweep cells,
    P4 905 - 7051
    (`{arriving,rechased}.{posted,inblock,complete,reopened}.disarm`);
    `playback_test` passes; (c) the seam crossfade
    made by the readers (the job writes the replay raw; the pump and the
    tail each crossfade it from the history with fade state of their own) -
    "QBX-505 (C)", QBX-503 (A) and 9 sweep cells, P4 1 - 2
    (`arriving.reopened.{arm,disarm,laggrow,lagshrink,aligngrow,alignshrink}`,
    `arriving.complete.laggrow`, `rechased.reopened.{laggrow,aligngrow}`),
    not the (C)/(C2) A9 gates: a
    reader-side seam is reached there only when one seam spans the
    hand-over.

37. A NEW LIVE TRANSITION CASE IS A SWEEP CELL (QBX-498, plan 61 O7, M0). A
    fix to a live transition adds or flips a cell of the interleaving sweep
    (`playback/tests/live_sweep.cc`, run as `playback_sweep.<context>.<event>`,
    one ctest entry per pair), never only a hand-written pairwise case. A
    cell is (the target's owner state, its phase, a second event): contexts
    pump, arriving, rechased, departing, released, takenback, and (QBX-541)
    full (a join job that has accepted kMaxMembers hand-ins; its event an
    arm) and frozen (a member playing a frozen input; its event a disarm);
    phases steady,
    posted, inblock (the worker parked inside the target's render, the
    pump's wake on a second thread), complete, reopened, cancelled; events
    arm, disarm, lag and alignment grow and shrink, seek, wrap, and
    shrink-then-grow and seek-then-align-grow (QBX-509). On QBX-453's virtual
    clock, so a cell is deterministic. The oracle is plan 61 §4's P1-P4: P1
    one renderer (an observer seam in `twPluginSlotProcessor`,
    `setObserverForTest`, tags each advancing call with its party's role and
    the call is judged against the owner the product's state names before
    and after that party's step); P2 only the affected track waits; P3 every
    seam a crossfade (0.01); P4 no doubled, dropped or misplaced material
    (QBX-490's tag, one channel per track as the per-track tap). O9's miss
    count is printed per track and role, measured only. Every cell's
    signature is PINNED in `live_sweep_baseline.inc`, failing cells
    included: a defect is pinned as measured and listed, not fixed in the
    sweep's PR, and a fix flips its cells in its own PR. A cell that is
    unreached, a silent observer, a wait that took its timeout path where
    the cell did not force it, or a signature that moved fails the gate.
    Test seams beside the observer: `twLiveTail`'s unbounded wait mode and
    forced timeout (`setUnboundedWaitsForTest`, `forceWaitTimeoutForTest`,
    counters), `LiveGraphPump::joinHoldsForTest`/`joinStateForTest`.
    THE TAP IS WHAT THE RT OUTPUTS: the ring through `twlive::mixStream`
    summed onto a MODEL frozen lane (epochs; the page hold, the disarm cut
    and the retakes the model monitor publishes before each bump, as
    SLiveMonitor does; the engine's seam crossfade and twSpeaker's
    `restartFadeIn()` at an arm seam; an ideal page copy served a fixed
    re-freeze latency after its bump) - so a seam the RT crossfades is
    judged crossfaded, and a gate refusal is never excused as a pump miss.
    MEASURED (QBX-498, main 45d6a6b8): 134 cells, 53 pass, 81 fail, 0
    unreached; P1=0 in every cell. Product families (live_sweep_baseline.inc
    names the cells): D2 a seek or a wrap plays an alignment line's
    misplaced material, then jumps; D3 a cancelling seek leaves a staying
    latent chain silent 1000 frames - WITHDRAWN by QBX-513, a fixture
    artefact (the sweep's plans carried no ownLatency; inv. 24's
    correction): 25 cells re-pinned, 141 cells, 80 pass, 61 fail; D4 a lag change under a running tail
    jumps; D5 a lag shrink jumps; D6 an arrival or a second disarm during a
    tail cuts the departing member hard until its page lands; D7 an
    alignment change after a take-back plays misplaced material; D8 (moved
    by QBX-497; FIXED by QBX-511, the cell passes) a 2401-frame hole in a
    completed arrival's disarm tail; R1 a
    republish gated on the root's epoch inside an arm's re-freeze window
    silences the whole lane until the arm's page lands - FIXED by QBX-521
    (shell inv. 97 item 3 (g) as amended; the model monitor carries the arm
    window's members as the republish's flux, as SLiveMonitor does):
    re-pinned 61 pass, 73 fail, the eight arriving.{posted,inblock} shape
    cells passing. Not swept: an arm
    under a Closure, which has no RT seam - the arriving track's frozen
    copy is the pump's frozen input and ends at the plan's adoption
    unfaded (twlivepump.cc, QBX-492's muteFrozen comment). (Correction
    2026-12-28, QBX-522: measured at product level, an arm INTO an open
    Closure lane is continuous - the join plays the arriving track at
    `want` with what its frozen input carried; the arm that OPENS the lane
    dipped the whole mix and is crossfaded now: inv. 21 as amended.) Sabotaged: the
    pump rendering a masked track, the re-chase fade skipped, one tail block
    dropped, the observer off, the park off, the wake on the parked
    worker's thread - each fails the gate.
    What the sweep leaves to the monitor side is labelled item by item in
    the register below inv. 46, each with its label (the `live_*` case
    where one gates it).
    NOT COVERED: the pump's adoption wait on the tail's worker (a counted
    wait since QBX-542, inv. 22; no cell reaches it, the unit case gates it)
    [NC-37.1]; an unannounced wrap's anticipation window
    (QBX-487's gates; so a tail context's wrap cell is model-limited:
    `released.steady.wrap`, U1) [NC-37.2]; PDC's backing delay D and its
    flips (a sweep plan moves one lag, not the graph's alignment) [NC-37.3];
    a real re-freeze time (the model's is fixed) [NC-37.4]; device inputs
    [NC-37.5]; frozen inputs (beyond one departing member's pages, read by
    its tail: `frozen.steady.disarm`, QBX-541), pages and spans [NC-37.6];
    Windows and macOS
    [NC-37.7].
38. EVERY TRACK OF THE LIVE LANE HAS ONE OWNER (QBX-499, plan 61 O1, M1) -
    MAINTAINED BY THE PUMP, AND SINCE M2 (QBX-500, inv. 43) THE PUMP'S ONE
    OWNERSHIP READ. The owner is the freeze path, the
    pump, or one worker job (the join or the hand-back tail), and it owns
    the track's processors, delay lines, held frozen pages and scratch; one
    insert may carry an OVERRIDE: a staying generator the join re-chases
    (inv. 33) is the job's while the rest of its chain is the pump's. The
    pump keeps the owner table (`twliveowner.h`, `LiveGraphPump::owners_`):
    pump-only (no worker reads it), indexed by the pump's ADOPTED plan and
    remapped at each adoption by IDENTITY - a track's key when non-zero,
    else its first insert; a track with neither starts at the pump in each
    plan (`twLivePlan::identityDuplicates`, counted by `finalize()`, must be
    0). Each entry packs owner, criticality class (§3.6: pump firm, jobs
    soft, freeze anticipative) and job id in one atomic word. The table
    MIRRORS where the authority lives today: `transfer_()` records each edge
    of plan 61 §3.1's table where the pump makes it or first observes it -
    arm, a tail's hand-off and a track leaving at the adoption; the join's
    post before `post()` (after the pump's own last calls on the job's
    processors); its release before the pump's first call on them; the
    pump's take of a tail at a seek at `pumpTake()` and its give-back at
    `pumpRelease()` (T1: the Dekker pair stays the authority); the
    monitor's claim and take-back where the pump reads the tail's state.
    The claim holds (`seekHold_`, `wrapHold_`) are not ownership and stay
    out. `mayRender(track, insert, who)` answers from the table, and since
    M2 every ownership decision the pump makes asks it (inv. 43); in M1
    the masks still decided (`masked()`, `jm()`, `rechaseHeld()`).
    THE SHADOW CHECK: every `renderOneBlock()` ends by comparing the table
    with the MEMBERSHIP the jobs were built from - the tail's members
    (`isTailMember()`), the join's tracks (`isJobMember()`) and processors,
    its re-chases - for every track and insert of the held plan
    (`shadowCheck_()`; it stays in every build, the author's decision); a disagreement is counted per pump
    (`ownerShadowDisagreements()`) and process-wide, and the sweep (every
    cell), `playback_test` (every case) and the qxa runner (every case, so
    every `live_*` case) fail on a non-zero total. `SLiveMonitor::describe()`
    appends `owners=pump:/join:/tail:/freeze:/overrides:`, `transfers=` and
    `ownerShadow=`. A diagnostic beside it, `ownerPredicateConflicts()`,
    counts checks at which membership and the table disagree in a way the
    check itself tolerates (a processor of the live job,
    `isJobProcessor_()`, on a track the table gives the pump: a job
    cancelled at an adoption, whose worker may still be inside a block;
    QBX-501: that state is gone - a cancelled member's tracks stay masked
    and the job's, inv. 29 - so the counter stays as a witness, 0). Sabotaged: the tail
    hand-off's mirror skipped, the same mirror one wake late, the
    take-back's mirror skipped - each gives disagreements in the cells that
    reach it. BY DESIGN (not coverage gaps): a main-thread edge between two
    of the pump's reads of the tail's state is mirrored at the second (the
    check reads the same observation); the adoption's own edges are derived
    from the plan it adopts, so the check sees a wrong adoption edge only
    in the wakes after it.
39. A REPRESENTATION MILESTONE IS BIT-IDENTICAL (plan 61 O5; M1, M2, M4,
    M5-M7; not M3 or M4b, which change behaviour by design). Every
    sample-comparing gate and every pinned sweep cell (inv. 37) is unchanged
    by it. M1 (QBX-499) holds it: the table and its check only read the
    masks, and the sweep matches `live_sweep_baseline.inc` unchanged. M2
    (QBX-500) holds it: before the masks' reads were removed, a build ran
    every converted site with the old mask expression beside the new
    `mayRender()` read and aborted on any difference; the sweep (134 cells),
    `playback_test` and the live qxa cases ran on it with none, and the
    sweep matches its baseline unchanged (62 pass, 72 failing as pinned).
    M4 (QBX-502) holds it: the alignment and bypass lines became stream
    records (inv. 44-46) with no re-pin - the sweep's whole log is byte for
    byte main's (134 cells, 62 pass, 72 failing as pinned, 0 shadow
    disagreements), `playback_test`'s deterministic output is unchanged,
    and "QBX-502 (R)" compares the record's stream read with main's delay
    line (kept in the test as the reference) sample for sample. M5
    (QBX-504) holds it: the generator history became its own-output record
    (a material record, inv. 36 (b)) with no re-pin - the sweep matches its
    baseline (134 cells, 62 pass, 72 failing as pinned, 0 shadow
    disagreements) and its log is byte for byte a pre-M4b build's but for
    the one cell M4b flipped, which matches its pin; `playback_test`'s QBX-486..503 measurements
    (`heldFrames`, `missingFrames`, every count) print the same.
40. THE PUMP NEVER BLOCKS ON A PLUGIN RESOURCE IT DOES NOT OWN (plan 61 O8,
    the author-backed `pump-never-blocks-on-plugin`, §3.6) - HOLDS (counted
    in M1; gated from M2, QBX-500). No pump call takes a slot mutex on a
    processor the pump does not own, because every such call sits behind
    the pump's one ownership read (inv. 43). The seam: every blocking take of `twPluginSlotProcessor`'s
    mutex reports a locking `twSlotCall` (`isLock()`: `IsGenerator`,
    `ChannelCount`, `Forget`, `Transport`, or `Lock` for the rest) before it
    locks, tagged with M0's role; the sweep joins the pump-role calls against
    the owner table at the moment of the call (`ownerOfForTest()`) and
    reports P5 per cell (`owners: ... P5 pumpBlock=`), and a cell whose P5
    is not 0 FAILS (M2). The try-lock of the latency poll never blocks and
    is not reported. Main-thread holders of a pump-owned slot's mutex are
    outside it (QBX-496). MEASURED: 0 in every cell (134) at M1 and at M2.
    UNGATED AT M1/M2 (covered since QBX-501, below): a job cancelled at an
    adoption left its tracks the pump's in the table while its worker may still be inside a block
    (`ownerPredicateConflicts()` counts the state; no gate reaches it: 0 in
    every cell and case), so a pump render there would wait for the
    worker's lock - as it did before M2; the adoption's moved-mapping scan
    keeps main's lock-free skip of such a processor (inv. 43). Plan 61 M3
    decides the state. (Correction 2026-12-30, QBX-501, plan 61 M3: covered now. A
    member cancelled at an adoption keeps its tracks masked and the JOB's in
    the table until its worker lets go (`maskCancelled_()`, inv. 29), or a
    new member takes them over and the worker forgets them; the skip is
    gone. Gated: `playback_test` "QBX-501" (7), the pump's wake on another
    thread while the worker is inside the cancelled member's block: never
    blocked, no pump lock of the taken processor; the sweep's P5 in the
    `*.cancelled.*` cells, 0.)
41. EVERY MISSED FRAME IS COUNTED ONCE (plan 61 O9; M0 measures, M1 on). An
    arrival's deadline is `want`, a re-chase's the end of inv. 33's bound, a
    tail's the pump's read position; waiting before the deadline is not a
    miss. A miss is a frame at or after the deadline where the track's
    material tag (QBX-490) is absent at the RT's output (the sweep's
    per-track tap), counted once per (track, frame) at what the RT consumed;
    fade frames are counted apart. Today's counters (the ring's `starved`,
    `chaseMissFrames`, the tail's `starved_`, `joinSilentBlocks_`,
    `joinLate`, `runOutFades`) can each see the same frame: they stay
    diagnostics and are never summed as the oracle. Attributed by the
    track's role in the cell (arriving, re-chased, departing, staying) and
    the class (worker or pump, inv. 42). The sweep prints it per track
    (`O9 miss=`), measured only.
42. THE OVERLOAD ORDER (plan 61 O10, A8, `live-overload-order`, scoped by
    `live-overload-order-scope`). It governs WORKER lateness: an arriving
    member sheds first (it comes in later, faded in), then a re-chased
    generator (it fades out and back in), then a departing tail (it ends
    early with a run-out fade); a worker's miss never costs a staying member
    or the RT. A block the PUMP misses (dropped under overload, convention
    `0cbaae74`; or a seek's or a wrap's re-chase on the pump) is a separate,
    counted pump-class miss (QBX-443's account), allowed where the sweep's
    cell charges the pump. The owner table's criticality class (inv. 38)
    names the class of each party. M1 states it; the sweep's P2 (a staying
    track never goes without outside the pump's class) is its gate today.
43. OWNERSHIP DECIDES: ONE CHECK ON THE PUMP (QBX-500, plan 61 O2, M2). On
    the pump, a render, a reposition (a timeline zeroed, a chase, a forget),
    a pre-roll, a carry (delay lines, frozen offsets), a catch-up or a
    transport application of a track or an insert happens only when the
    owner table says the pump may: `mayRender(track, insert)` (inv. 38), one
    load per track plus the short override list. Ownership is the lock:
    a party that does not own a processor never takes its slot mutex
    (inv. 40). A worker renders only its job's members (fixed for the job)
    and never reads the table. The rule's one exception is the carry at a
    hand-off plan: a departing member's lines and frozen offsets are carried
    while its tail is still Pending, so the worker continues them
    (`carries_()`, inv. 22). (The read beside it - the adoption's
    moved-mapping scan's skip of a processor of a job cancelled AT that
    adoption, `joinCancelled_` and `isJobProcessor_()` - is gone with
    QBX-501: a cancelled member's tracks are masked and the job's in the
    table until its worker lets go, inv. 29, so the one rule decides
    there too.) MEMBERSHIP stays plan data under its own names
    - `twLivePlan::isTailMember()` (the tail's tracks), the pump's
    `isJobMember()` (the join's) - and is read only for what it is: which
    block stands in for a job's tracks (the tail's at `tailParent`, the
    flux, a masked output; the join's), which lines come back at a
    hand-back, how a running job maps onto a newly adopted plan (before the
    table is remapped onto it), the kept-mapping map, the tail worker's own
    choice of what to render, and the shadow check that derives the table
    from it (inv. 38). REMOVED: `rechaseHeld()`, `joinHolds()` and
    `joinPumpOwns()` (the wait at a job's first block asks the table,
    `jobPartOnPump_()`), and every `masked()` / `jm()` test on the pump's
    render, reposition, pre-roll, carry, catch-up and transport paths. NOT
    TOUCHED: the claim holds (`seekHold_`, `wrapHold_`: holds against the
    monitor's claim, not ownership) and the Dekker pair of `pumpTake()`
    (T1: the authority of the Job -> Pump edge at a seek; the table mirrors
    it). Gated by `tools/check_live_ownership.py` (in `ci/gates.sh`): the
    removed predicates may not reappear in the live lane's code, and the
    pump's membership reads are counted against a pin, so a new one is a
    decision (ownership: `mayRender()`; membership: raise the pin). The
    carry's rule is gated directly: `playback_test` "QBX-500 (1b)" (QBX-454's
    fixture, keyed tracks) republishes the same tail plan while the tail
    runs and asserts the departing member's new-plan alignment line is NOT
    carried (history 0) while the hand-off plan's is (17408) and the staying
    member's is. The stepped sweep cannot see that rule: `workerOwnsLine()`
    copies a worker's line, so a wrong carry lands in a line the pump never
    reads; the hazard is a read racing the worker's write. Kept
    bit-identical (inv. 39). SABOTAGED (each arm from its own saved bytes,
    rebuilt, restored, rebuilt, the marker grepped): (a) `mayRender()` true
    for the join's tracks - 89 sweep failures (P1, P5), `playback_test`
    crashes; (b) the seek path skips `pumpTake()` - 7 sweep failures (the
    in-block seek and wrap cells), `live_handback_seek_restart` fails 3 of
    3; (c) the carry ignores ownership (`carries_()` always true) - "QBX-500
    (1b)" fails, the sweep does not; (c) with the copy/swap judgement
    ignored too - 21 sweep cells, QBX-493 (R) and QBX-511 (NC) fail.
44. A RECORD HAS ONE WRITER (QBX-502, plan 61 O3, M4). Rendered output that
    is read later is a `twLiveOutputRecord` (`twliverecord.h`): a planar ring
    of `cap` frames per channel holding the indices [floor, frontier), in one
    of two domains - STREAM (the n-th frame the node produced) or MATERIAL
    (the frame's material position). The alignment line is the TRACK
    OUTPUT's record and the bypass line the INSERT INPUT's
    (`twLivePlan::DelayLine` = a stream record and its tap,
    `twLiveStreamTap`), and the generator history the job keeps of a held
    generator is a MATERIAL record (M5, QBX-504: inv. 36 (b)); the
    rendered-ahead buffers are STREAM records (M6, QBX-505: the join's
    root and re-chase records, inv. 29 and 33, and the tail's, inv. 22),
    read on another thread through the bounds their writer publishes
    (`readAhead()`). A record is written only
    by its node's owner - the party that renders the track: the pump for a
    track `mayRender()` gives it (inv. 43), the tail or join worker for its
    job's members - inside `twlive::renderLiveTrack()`, and read only below
    its `frontier`: every read (`readStream()`, `readBack()`,
    `readMaterial()`) is of an index < frontier by construction, and a
    rendered-ahead record's (`readAhead()`, QBX-505) of an index below the
    frontier its writer PUBLISHED - the reader, on another thread, never
    reads the writer's own `floor` or `frontier`. Its ring has
    one owner (QBX-493): a carry moves it (`CarryMode::Swap`, the pump's own
    lines) or copies the frames (a worker's line), never shares it. A record
    is CARRIED BY IDENTITY: the next plan's record of (key, slot) continues
    the previous plan's (`twLivePlan::carrySource()`), never the line at the
    same index. Gates: `playback_test` "QBX-502 (C)" (a new member put first
    moves every line's index; by identity A continues A's record, its ring
    moved, and B starts empty). SABOTAGED: carry by plan index - "QBX-502
    (C)" fails, and 72 sweep cells. BY DESIGN (not a coverage gap): the one
    writer is the owner's by the ownership rule (inv. 43) and the workers'
    member sets; the record does not check who writes it.
45. A WRITTEN FRAME IS NEVER OVERWRITTEN (QBX-502, plan 61 O4, M4).
    `twLiveOutputRecord::write()` appends at `frontier` and advances it;
    `floor` follows so that at most `cap` frames are held, and a ring
    position is reused only once its index has left [floor, frontier). A
    carry is not a write: the next plan's record takes the frames WITH their
    stream indices (and the `timeline` part of them), so a stream continues
    across an adoption at the same index. A material record never leaves a
    stale frame readable: a skipped range is either written or moves `floor`
    (`restartAt()`; M4b writes the shrink's skipped range into the
    generator history, a material record since M5, QBX-504). Gates:
    "QBX-502 (M)" (a write past `cap` moves `floor`; a skip leaves nothing
    readable); "QBX-504 (W)" (the generator history over a chase, a
    shrink's bring-forward and a grow: nothing written twice).
46. MISSING IS NEVER INVENTED (QBX-502, plan 61 O6, M4). A MATERIAL read
    outside [floor, frontier) reports the frames MISSING (silence, counted)
    and defines nothing else; the caller applies A4 (silence, then a
    fadeFrames fade-in). The generator history reads by material since M5
    (QBX-504: the job's `readHistory_()` is `readMaterial()`, and the
    fade-in after a missing frame is the job's, inv. 36 (b)). A STREAM read
    never plays a frame of another timeline - `readBack()`, the live refill's
    input history (`twLiveInputHistory`, plugins inv. 72), offers only the
    record's `timeline` frames, zeroed at a reposition (inv. 24) - nor a
    frame below `floor` (silence, then the fade-in after `validFrom`), and a
    growing tap holds the old one until the new one has history (the D12
    crossfade, A2, `dec11a35`; QBX-493). The stream read is exactly the
    delay line it replaces (inv. 39). Gates: `playback_test` "QBX-502 (R)"
    (the stream read and the history read equal main's delay line, copied
    into the test as the reference, over a seeded walk of 160 plans: grows,
    shrinks, 0 -> N, past the history, from no line, blocks of 1..256
    frames, timeline cuts; 0 frames off, crossfade and fade-in reached),
    "QBX-502 (T)", "QBX-502 (M)", "QBX-442 (3)", "QBX-504 (F)" (the material
    read of the generator history: below `floor` and at `frontier` missing);
    QBX-493's and M10's delay
    line cases, unchanged. SABOTAGED (each arm from its own saved bytes,
    rebuilt, restored, rebuilt, the marker grepped): (a) read by material
    instead of stream (`readMaterial()` at the tap, no crossfade or fade-in)
    - "QBX-502 (R)", M10's crossfade and fade-in cases and QBX-493's grow
    cases fail, and 23 sweep cells (the `aligngrow`/`alignshrink` cells);
    (b) drop the fade-in below `validFrom` - "QBX-502 (R)" and M10's "a new
    line with no history fades out, is silent, then fades in" fail; the
    sweep and QBX-493's no-hole case do not (that case's grows stay inside
    the history, so no fade-in runs); (d) skip the timeline's zeroing at a
    seek - "QBX-442 (3)"'s QBX-502 check fails, nothing else.


### The NOT COVERED register (invs. 22-46; QBX-507, plan 61 M8)

Every NOT COVERED item of invs. 22-46 carries a tag `[NC-<inv>.<n>]` where it
is stated, and has exactly one row here with exactly one of four labels
(plan 61 §8, M8; the author's decision of 2027-01-01):

- `cell <id>` - a sweep cell (inv. 37) that reaches the item and is pinned
  PASSING in `live_sweep_baseline.inc`;
- `failing <id> QBX-<n>` - a sweep cell pinned FAILING, with the ticket that
  fixes it;
- `qxa live_<name>` - a monitor-side item, gated by that
  `smaragd/tests/cases/live_<name>.qxa`;
- `s7 <anchor>` - an entry of plan 61 §7 ("What this plan will NOT fix"),
  named by its `s7:<anchor>`; an anchor `gate-owed-*` names the ticket that
  owes the gate.

A `playback_test` unit case or a ticket without a cell is not a label: a gap
owed a gate is a §7 "gate owed" entry. A definition or a statement of design
is not a NOT COVERED item (it reads BY DESIGN or BY DEFINITION). Invs. 1-21
are outside the register: their items predate plan 61 and are not
live-transition items. Invs. 31-36 are stated as consequences of O1-O10
(invs. 37-46) and inv. 29's direction table since M8. Gated by
`tools/check_not_covered.py` (in `ci/gates.sh`), which also prints the count
per label, so the growth of §7 is visible.

    NC-22.1   s7 live-input                                   - a departing member's device-stream input ends at the hand-off
    NC-22.2   cell departing.inblock.seek.timeout             - a worker slower than the pump's slack at the tail's first block
    NC-22.3   s7 sweep-fixture-limits                         - the tail's early silence end (no generator-free departing member)
    NC-22.4   cell frozen.steady.disarm                       - a departing member with frozen inputs
    NC-23.1   s7 frozen-page-misses                           - a crossing while the held page is stale
    NC-23.2   s7 frozen-page-misses                           - a cache lock held through a page's last quarter
    NC-23.3   s7 frozen-page-misses                           - no look-ahead after the held page was dropped
    NC-24.1   s7 live-input                                   - an audio-input track's latent effect pre-rolled on silence
    NC-24.2   s7 sweep-fixture-limits                         - a positional source not pulled in a pre-roll
    NC-24.3   s7 sweep-fixture-limits                         - a parent left out of the pre-roll set
    NC-24.4   s7 seeks-wraps                                  - the pre-roll of a seek, wrap, transport edge or first arm on the pump
    NC-28.1   s7 frozen-page-misses                           - a D-only flip with no old page fades from silence
    NC-29.1   s7 triples                                      - chosen triples and a threaded run (QBX-536)
    NC-29.2   cell arriving.posted.aligngrow                  - an arriving root's alignDelay moving during the job
    NC-29.3   s7 sweep-model-limits                           - an arriving root's frozen read offsets moving during the job
    NC-29.4   cell full.steady.arm                            - an arrival when the job holds 16 members (full())
    NC-29.5   s7 capacity-and-combine                         - a half-parted combine source is not combined
    NC-29.6   s7 capacity-and-combine                         - one member at a time attaches to a tail
    NC-29.7   qxa live_join_cancelled_to_master               - a cancelled member's processor on the output track is not masked
    NC-29.8   s7 capacity-and-combine                         - a heavy combined member gives up its bound
    NC-29.9   s7 seeks-wraps                                  - a first arm on a fresh pump chases in its block
    NC-29.10  s7 live-input                                   - an arrival with a device input stays on the pump
    NC-29.11  s7 join-cancelled                               - a cancelled join's tracks start over on the pump
    NC-30.1   s7 frozen-page-misses                           - a jump onto a position with no page misses
    NC-30.2   s7 frozen-page-misses                           - a busy lookup at a seek is a miss
    NC-31.1   s7 caps                                         - a restart chases a note held past the 4 s cap
    NC-32.1   s7 resampling-platforms                         - the resampling pull path keeps one verdict
    NC-32.2   qxa live_flip_staying_folder                    - an arm seam at a page boundary, gated per span, not made hard
    NC-32.3   s7 caps                                         - a hard edge steps where the page and the ring differ (held note)
    NC-33.1   s7 seeks-wraps                                  - a first arm on a fresh pump
    NC-33.2   s7 resampling-platforms                         - Windows and macOS
    NC-34.1   s7 takeback-unit-only                           - a late answer to a take-back ask: no qxa
    NC-34.2   s7 takeback-unit-only                           - the no-show of an anticipated wrap: no qxa
    NC-34.3   s7 takeback-unit-only                           - a take-back while the pump withdraws an ask
    NC-34.4   s7 seeks-wraps                                  - the restart's pre-roll charged to the live thread at a seek
    NC-34.5   s7 unannounced-seek-caller                      - a seek the monitor is not told of first
    NC-34.6   qxa live_takeback_inflight_freeze               - the order inside the take-back
    NC-34.8   s7 takeback-unit-only                           - the two defensive guards at a seek
    NC-34.9   qxa live_handback_seek_restart                  - the arm window and wholeTag, (W) under load
    NC-34.10  s7 resampling-platforms                         - Windows and macOS
    NC-35.1   cell rechased.cancelled.disarm                  - the deferral, reached only after a cancel
    NC-35.2   s7 resampling-platforms                         - Windows and macOS
    NC-36.1   failing departing.posted.disarm QBX-515         - a second disarm inside a running tail
    NC-36.2   s7 join-cancelled                               - a job processor mapped to a pump track ends the job
    NC-36.3   s7 resampling-platforms                         - Windows and macOS
    NC-36.4   s7 caps                                         - a light generator grown before its history reaches back (A4)
    NC-36.5   failing rechased.complete.lagshrink QBX-516     - a shrink's seam is not crossfaded (D5)
    NC-37.1   s7 adoption-wait-unit-only                      - the adoption's wait on the tail's worker
    NC-37.2   failing released.steady.wrap QBX-539            - an unannounced wrap's anticipation window (U1)
    NC-37.3   qxa live_flip_staying_latent                    - PDC's backing delay D and its flips
    NC-37.4   qxa live_handback_seek_restart                  - a real re-freeze time
    NC-37.5   s7 live-input                                   - device inputs
    NC-37.6   s7 sweep-model-limits                           - frozen inputs, pages and spans
    NC-37.7   s7 resampling-platforms                         - Windows and macOS

How to test: manual GUI playback (scripted toggle-playback segfaults under
the runner — pre-existing, see the headless-testing notes); the render path
shares the graph but not this module.

Known debt: fixed buffer sizing (no user latency control); the
scripted-playback crash. (The callback's two per-block vector allocations are
gone since proposal 21 L1a — the ring sum needs the PLANAR buffers anyway, so
they became members sized at device open.) NOT gated: the real-device
behaviour of the two-lane machine (WASAPI), and any latency number for it.

**`twSpeaker`'s one input plug carries NO AUDIO — only the wire format.** It had
two until proposal 36 B5 and neither ever carried a sample: the callback reads
frozen pages through `AudioEngine`, which asks the ROOT COMPONENT directly, so
plug 0 exists to answer `getFormat().sampleRate` when the device is opened (and
for the rate diagnostic) and plug 1 was read by nobody at all. B9 reviewed it
for deletion as dead scaffolding and did NOT delete it: unlike `getDataPtr()`
and `twFormatCaps::channelCounts` it is READ, so removing it is "find the wire
rate somewhere else", not a cleanup. Recorded here so the next reader does not
spend the same half hour concluding it is dead.

### The frozen lane can be WARMED before the transport moves

`startOutput()` mints a NEW `AudioEngine` whose readahead frontier starts at
0, and `AudioEngine::startPlayback()` will not let the frozen lane play until
that frontier covers `AudioEngine::primingFrames()` beyond the playhead. On a
heavy project that is SECONDS of running transport with nothing audible
(~2.3 s measured on a real one).

`twSpeaker::warmFrozenLane(pos)` demands exactly that window at `pos` through
the page scheduler, from the MAIN THREAD, before the transport moves. It works
for one reason and a change that breaks it breaks this: **the readahead
PROBES**. `readaheadLoop` asks `getPageIfExists` and, for a page that exists
and is current, advances its frontier and moves on WITHOUT re-freezing — so a
pre-warmed window turns the wait into a walk. A readahead that unconditionally
re-froze would make the warm-up worthless.

Three properties it must keep:

* **It never renders and never blocks.** It issues a demand and keeps the
  handle only to report on; dropping the handle does not abort the work.
* **Priority 9, the readahead's own.** This IS the readahead's work, done
  early; at a lower priority the background aspect jobs would spend the
  lead time on something nobody is waiting for.
* **The window is derived from `primingFrames()`**, never from a second
  constant. One authority for the number, so a change to the wait cannot
  leave the warm-up covering less than the wait requires.

The caller decides WHEN there is lead time to spend. Today exactly one does:
a record COUNT-IN (`main/shell/CONTRACT.md` inv. 37). A plain Play from
stopped has none and still pays the priming in full.

**The readahead's first pass is immediate.** Its 20 ms wait is skipped on the
first iteration only — the frontier is reset to 0 by `startReadahead()`, so an
unconditional wait there made a fully-warm start still report BUFFERING on the
first poll. Every `continue` in the loop still lands on a wait, so this cannot
become a spin.

### The readahead demands ACROSS a cycle wrap (fix/loop-behaviour, issue h, 2026-08-23)

**Read this before touching the readahead loop or `startPlayback()`'s
buffering check — both were wrong in ways a single-page loop cannot show.**

The readahead window (`readaheadLoop()`) used to be purely linear in the
playhead: `pos = pageStart + i*pageSize` for `i` in `[0, pagesNeeded)`, with no
reference to `loopEnd_`/`loopStart_` at all. Approaching a cycle's end, the
whole ~3 s window was spent on pages PAST `loopEnd_` that could never play, and
no page at `loopStart_` was ever demanded ahead of the wrap. A loop that fits
inside one 65536-frame page never shows this — inv. 5/6 above already cover
that shape — because `updateFrozenPage(loopStart)` finds the SAME page it
already holds regardless of what the readahead's window logic does. A loop
spanning more than one page is what breaks: `playback_test.cc`'s "Cycle wrap
ACROSS MULTIPLE PAGES" case is the first regression test with that shape, and
`qxa.playback_loop_wrap_continuity` gates the same failure end to end through
the capture backend. Measured pre-fix: essentially the ENTIRE recording is
silence when the loop starts within half a second of the wrap (a linear
readahead, seeded there, has never looked at `loopStart_` by the time the wrap
arrives) — the case's own header records the exact numbers.

**The fix is TWO WINDOWS, not one.** While cycling, each tick splits its
`pagesNeeded` budget at `loopEnd_`:

* **Range A** — the rest of THIS pass, up to `loopEnd_`. Uses the SAME state
  as non-cycling playback (`readaheadPrevPage_`, `readaheadComputedUpTo_`,
  `pendingDemand_`), so a pass that never reaches the wrap on a given tick is
  indistinguishable from ordinary linear playback — and the non-cycling code
  path itself is UNTOUCHED (a separate `if (!loopValidNow)` branch, byte-for-
  byte the pre-fix loop), which is what makes non-cycle playback byte-
  identical (H7) a matter of construction, not measurement.
* **Range B** — the LOOP-START pages, pre-fetched AHEAD of the wrap once range
  A's own window for this tick settled cleanly. A SEPARATE chain
  (`readaheadPostWrapPrevPage_`, `readaheadPostWrapComputedUpTo_`,
  `pendingDemand2_`/`pendingDemandStart2_`/`pendingDemandEnd2_`/
  `pendingDemandEpoch2_`) — mirrored, not shared, because the two windows are
  not contiguous with each other and a shared frontier could not describe
  "how far into THIS pass" and "how far pre-fetched into the NEXT one" at the
  same time.

**The jump detector must tell a WRAP from a SEEK**, or the pre-fetch is
pointless: a wrap lands exactly on the loop-start page and moves backward,
which is indistinguishable from a real backward seek by position alone. The
distinguishing signal is `readaheadPostWrapComputedUpTo_ > pageStart` —
something has actually been pre-fetched for a pass that has not started yet.
When true, the frontier is ADOPTED (`readaheadComputedUpTo_ =
readaheadPostWrapComputedUpTo_`, `readaheadPrevPage_ = readaheadPostWrapPrevPage_`)
instead of being collapsed to `pageStart` the way a real jump still is (H5,
unchanged for an actual seek). Either way `readaheadPostWrapComputedUpTo_` and
its chain are CONSUMED (reset to empty) — a fresh pre-fetch is earned for
whichever wrap comes NEXT, never carried over from the one that just happened.

**`AudioEngine::startPlayback()`'s buffering check had to become loop-aware
too, and this was NOT anticipated going in — it was found by a qxa case
seeded away from `loopStart_` reporting ZERO captured frames for the WHOLE
run, not merely a gap at the wrap.** The check is `readaheadComputedUpTo_ >=
playPos + minBufferFrames_` (144000 frames, ~3 s) — a LINEAR difference. Once
range A caps `readaheadComputedUpTo_` near `loopEnd_` (the whole point of not
wasting the window past it), that difference can UNDERSHOOT the threshold
FOREVER whenever the loop is shorter than `minBufferFrames_` and the playhead
is not close to `loopStart_` — the readahead can have frozen everything there
is to freeze for the pass and still never satisfy a check written for
unbounded linear growth, so `startPlayback()` never returns PLAYING and the
device callback never truly starts advancing the playhead. Fixed by making the
"how much is buffered" measure loop-aware exactly where the demand side
already is: `min(readaheadComputedUpTo_, loopEnd_) - playPos` (coverage within
THIS pass) PLUS `readaheadPostWrapComputedUpTo_ - loopStart_` (coverage
pre-fetched for the NEXT one), summed and compared against `minBufferFrames_`
in place of the old linear difference. Non-cycling playback reads the
identical linear difference it always did (the loop-aware branch is gated on
`cycleEnabled_`), so this is a pure addition, not a rewrite of the existing
check.

**Correction, 2026-12-01 (QBX-339): the demand side did not size range B to
that check.** The tick still shared out a window sized LINEARLY from the
playhead's page (`pagesNeeded`, at least 3 pages), A first and B the rest,
while the check counts LOOP frames. Two stretches of that window count for
neither term: range A's last page beyond `loopEnd_`, and the
`loopStart_ - floor(loopStart_, page)` frames range B's first page holds
before the loop. So whenever the loop start is not page-aligned and less than
`minBufferFrames_` of this pass is left, the frontier could stop short of the
check FOREVER and `twSpeaker::monitorReadaheadBuffer()` stopped the transport
after its 10 s timeout — a Play press that never played. Measured: cycle
96000..192000 played from 96000 split 2 + 1 pages and the check read
96000 + 35072 = 131072 < 144000 on every tick; the project's default range
(384000..768000) played from 700000 read 68000 + 9216. A cycle at 0 is
page-aligned, which is why no case saw it. Range B is now never smaller than
the pages that carry its frontier to `loopStart_ + (minBufferFrames_ - (loopEnd_
- playhead))` — the same two terms the check adds. Gate:
`qxa.midi_record_cycle_offset` (both geometries; a MIDI take from the cycle
start is the symptom QBX-339 was filed under).

**`readaheadCv_.notify_one()` was missing from two of `pullBlock()`'s
underrun/miss exits** (the resample path's readahead-gap `break` and the
passthrough path's "serious underrun" branch) — every OTHER miss path already
notifies, and these two silently did not, so recovery from exactly those two
exits waited for the readahead's next unconditional 20 ms tick instead of
being woken immediately. Both now notify, matching every sibling exit.

**The wrapped position is now published to `currentPos_` AT the wrap**, not
only after a successful batch. The readahead thread learns the playhead moved
by polling `currentPos_`; before this fix, a wrap whose first post-wrap page
missed left `currentPos_` at its pre-wrap (`>= loopEnd_`) value, so the
readahead kept demanding pages past `loopEnd_` that could never play and never
learned the wrap had happened at all.

Gates: `playback_test.cc`'s "Cycle wrap ACROSS MULTIPLE PAGES" case (watched
failing pre-fix: 151552 of 163840 frames silent/short, reliably, across
repeated runs; post-fix: 0 of 163840, every run) and the qxa case
`playback_loop_wrap_continuity` (watched failing pre-fix — first with the
locator at 0, which coincidentally warms `loopStart_`'s pages "for free" via
`minBufferFrames_`'s own lookahead and proves NOTHING either way, a trap this
gate's own header records so it is not rediscovered; then, seeded 20000 frames
short of the wrap, essentially the WHOLE recording silent). Measured post-fix:
the FIRST wrap costs 4908 frames (the one pass whose pre-fetch could not have
started early); every wrap after that is gap-free.

**A genuinely separate, PRE-EXISTING gap this fix also closed in passing**:
`SApplication::setPlaybackRunning()` (main/shell/CONTRACT.md's own entry) did
not re-sync the speaker's cycle state from the project before starting
output — only `SMainWindow`'s GUI Play handler did, via
`syncCyclePlayback()`, immediately before its own call to `startOutput()`.
Every PROGRAMMATIC transport start (`toggle-playback`, `record-start`, the
count-in/pre-roll preamble) went through `setPlaybackRunning()` alone, so
`cycle-enable` followed by a testkit `toggle-playback` left the speaker's
cycle atomics at their construction-time `false`/0/0 whenever the property
change fired before the speaker was ever asked about — which a headless
`--test-case` run hits on the very first `cycle-enable` of the process. A
real Play BUTTON click was never affected. Found only because
`playback_loop_wrap_continuity.qxa` could not get `AudioEngine::cycleEnabled_`
to read true AT ALL through `toggle-playback`, by ANY property-setting order —
confirmed by instrumenting `twSpeaker::setCycle()` directly and observing it
was never called.

**NOT fully verified**: the LEGACY synchronous readahead path (no
`CaptureRevalidator` scheduler, `SMARAGD_REVAL_WORKERS=0`) shares the SAME
range-A/range-B code (`tryPage`'s non-scheduler branch) and is what
`playback_test.cc`'s C++ harness exercises directly — that half is gated.
Production and every qxa gate run with the scheduler attached
(`twSpeaker::startOutput()` calls `engine->setScheduler(pageScheduler_)`
unconditionally), which is the path `qxa.playback_loop_wrap_continuity`
exercises end to end. Real device latency, jitter, and a loop shorter than
one page combined with heavy concurrent scheduler load are not covered by
either gate.

## The frozen lane RE-ROOTS below the master chain under a Closure (proposal 45 AC3.1)

`AudioEngine`'s readahead and its RT frozen-page read normally address
`synthOutput_` — the mixer's REWIRE, which is everything, master chain included.
Under a **Closure** plan that is design D4b's two-thread hazard: freezing a root
page runs the master lane's `twPluginSlotProcessor`s on a revalidation worker,
while the PUMP renders those same instances to produce the master's audio at
all. One plugin instance, two threads, and the master has no null-able input
plug for the closure exclusion to work through.

`AudioEngine::setFrozenDemandRoot()` installs the mixer's `twMixer` — the bus
sum, BELOW the master chain — and every frozen-lane use of `synthOutput_` goes
through the published root (property 6). These properties are contractual:

1. **`graphChannels()` still reports `synthOutput_`'s width.** That number is
   the PROJECT's width and feeds twSpeaker's device rule. A re-rooting says
   which component's pages are demanded, never how wide the project is.
2. **`startPlayback()`'s readiness check needs no re-rooting of its own.** It
   reads `readaheadComputedUpTo_`, a frontier the readahead maintains against
   whatever root it demands, so it follows for free. D4b expected a cost here
   and there is none; do not add one.
3. **A root change goes through the pending-SEEK seam.** The held page belongs
   to the pull thread and the frontier to the readahead thread, and neither is
   the caller's to clear. Without it the RT would serve REWIRE pages while the
   readahead filled the MIXER's — the two lanes disagreeing about what a page at
   a position contains.
4. **The root is held on `twSpeaker`, not pushed at the engine.** A transport
   start from stopped MINTS a new `AudioEngine` (D5's handle swap); a root
   pushed at the previous one would be silently lost and the new engine would
   freeze root pages through the master again, with no log line. Every engine
   the speaker attaches inherits it — `warmFrozenLane`'s count-in priming
   included, which demands through a DIFFERENT accessor
   (`context_->rootComponent()`) and therefore needs its own line.
   **A minted engine gets the root BEFORE `startReadahead()`** (QBX-275), never
   after the handle is published: the readahead's first pass runs the instant
   its thread starts, so an engine handed its root afterwards demands page 0 of
   the REWIRE in that window, and a worker freezes it through processors the
   pump already owns. CI caught it as `liveOwnedRefusals` 2 in
   `master_closure_heard_root`, 2 ms after the re-root log line. Installed on an
   engine whose readahead has not started, `setFrozenDemandRoot()` only assigns:
   property 3's seek would target the pre-`seekTo()` position and pull the
   playhead back to 0. Gate: `master_closure_attach_hold`, which widens the
   window with `set-speaker-attach-hold` (old order: 0 failures in 8 runs
   without the hold, 5 in 5 with it) and starts a second time from 192000 so
   the stray seek fails its absolute `wait-playhead`.
5. **It must be cleared on EVERY route out of a Closure.** The speaker's
   `closureLive` is `liveOn && liveMasterClosure()`, so a stale FLAG is harmless
   — `liveOn` is false on a closed lane. The ROOT has no such gate: an engine
   left rooted at the bus sum keeps reading pages that stop short of the master
   chain, so ordinary playback would lose the master's inserts and fader
   entirely, silently, for the rest of the session.
6. **The root is PUBLISHED, never assigned under a reader (QBX-287).** The
   setter runs on the main thread while the RT pull and the readahead are
   running, so a plain `shared_ptr` member read by reference on those threads
   was a data race — a torn control-block read, and a refcount drop on the old
   root that could land under a reader. The pending-seek seam of property 3
   orders the readers' *pages*, not the pointer. There are three handles:
   - **`frozenDemandRoot_`, the owning one**, written with `std::atomic_store`
     and read with `std::atomic_load` by the main thread and the readahead.
     `frozenRoot()` returns an owning COPY with the `synthOutput_` fallback
     applied; it is not for the RT.
   - **`rtFrozenRoot_`, what the RT reads**: an `std::atomic<twComponent*>` with
     the fallback already resolved at publish time (so non-null whenever
     `synthOutput_` is). It is loaded ONCE per `pullBlock()` and handed to
     `updateFrozenPage()`, so one block cannot mix roots. A block whose root
     differs from the one its held page came from drops that page itself, so
     the order in which it observes the pointer and the seek seam cannot
     matter.
   - **`pullSeq_`**, odd while `pullBlock()` is inside a block. After the
     seq_cst store of the new raw pointer the setter reads it seq_cst: even
     means no block is in flight and the next one reads the new pointer; odd
     means it waits — yielding, bounded at 250 ms — for that block to end, and
     only THEN drops the old owning handle. Past the bound the old root is
     parked in `retiredRoots_` (main thread only) and released at the next swap
     that finds the pull quiescent, or with the engine.

   **Why not `std::atomic_load` on the RT, as `twSpeaker::audioEngine_` did
   until QBX-297 (invariant 12).** In
   libstdc++ the free `atomic_load`/`atomic_store` on a `shared_ptr` take one of
   a pool of mutexes (`_Sp_locker`), and C++20's `atomic<shared_ptr>` is a
   lock bit with a futex wait — neither is lock-free. Worse, the RT's copy can
   be the LAST reference once the main thread has swapped, and the RT would then
   destroy a whole component subgraph mid-callback. A raw pointer touches no
   refcount and cannot be the last owner; the cost moves to the main thread,
   which waits at most one block, and only when a swap actually happens.

   The readahead is not the RT, so it takes one owning copy per PASS through
   `frozenRoot()`. If that copy is the last one, the root dies on the readahead
   thread — never on the RT. A pass whose root differs from the previous pass's
   (compared by control block through a `weak_ptr`, so a reused address cannot
   hide a change) restarts its chain: predecessor pages, frontier and both
   in-flight demands were built against the old root, and the setter's seek
   targets the position the playhead is already at, so the jump detector does
   not fire for it. Before QBX-287 a demand for the old root, issued at a
   coincidentally equal content epoch, counted as covering the new root's
   window.

   Gate: `playback_test`'s QBX-287 case. A gated root parks the pull inside
   `getOutputChannels()` mid-block; (a) a swap held under the bound must not
   return and must not release the old root until the block ends; (b) past the
   bound the swap returns, the root is parked alive, and the next quiescent
   swap releases it; (c) 600 swaps of engine-owned fresh roots under a running
   pull: none destroyed on the pull thread, none leaked, no block carrying two
   roots' audio. Measured by sabotage (QBX-287):
   - setter's wait removed: (a) reports the root released under the parked
     pull and stops (deterministic, no sanitizer needed);
   - the rejected design — `std::atomic_load` of the `shared_ptr` on the RT, no
     wait: (a), (b) and (c)'s "destroyed on the pull thread" all FAIL;
   - the RT reading the owning member plainly: every assertion still passes —
     a plain build cannot see the race itself. Only TSan can: a
     `-fsanitize=thread` build of `playback_test` reports three races in the
     QBX-287 section under that sabotage and none with the fix. (It reports
     pre-existing races elsewhere in `playback_test`: `readaheadComputedUpTo_`
     was a plain `uint64_t` shared by the readahead, `pullBlock` and
     `startPlayback`, and a `twLivePlan` copy read the scratch a running
     pump writes. Not this property's; both fixed by QBX-298, and the TSan
     build now reports none — see `docs/contracts/THREADING.md` rule 2.)
   - NOT gated: the pull's held-page drop on a root change and the readahead's
     chain restart. Removing either leaves every assertion green; both cover an
     ordering window (pointer seen before the seek, a demand at an equal epoch)
     that the case does not force.

7. **A re-root BELOW the master is published WARM (QBX-320, remedy 2).** The
   re-root drops the RT's held page (property 6) and restarts the readahead at
   the new root, so the very next callback can serve only a page the new root
   already has CURRENT under the playhead. At the master-insert flip it did not
   (stale in 14 of 15 runs, measured): the readahead's restart stored its
   frontier at the page START, behind the playhead, and demanded the re-freeze,
   and `pullBlock`'s frontier test underran for a whole block - QBX-318's
   mechanism B. So `twSpeaker::setLiveMasterClosure` (entering) demands the new
   root's page under the playhead and the next one, waits on the demand's own
   condition variable (`GraphDemand::waitFor`; bounded at 250 ms, re-reading
   the playhead and re-demanding after a completion that verify-at-publish
   re-staled), and only then publishes. Right before the publication it probes
   the page and counts the re-root `warm` or `cold`, independently of the
   warm-up. And the readahead's restart no longer DIPS: it probes the new
   root's contiguous current pages from the playhead's page and stores the
   frontier once, at their end, so a callback landing between two stores
   cannot underrun a warm root (a playhead JUMP's restart, which still dipped
   to the page start, does the same since QBX-483: inv. 30). LEAVING a Closure is not warmed: the old
   Closure plan is still the pump's until SLiveMonitor publishes the linear
   one, and the root above the master runs exactly the processors that plan
   renders, so a warm-up there would be AC3.1's hazard; a cold re-root back is
   a stall, and inv. 16b repays its latency. Gates:
   `qxa.reroot_warm_stale` (`set-reroot-stale` makes the page stale on every
   run; warm-up removed reads `coldReroots` 1 on every run) and
   `qxa.master_insert_monitor_clock` (the gesture as a user makes it). NOT
   gated on its own: the no-dip restart - it closes a window of microseconds
   between two stores, which no case forces.

8. **A warm re-root reaches its pages WITHOUT A TRY-LOCK (QBX-325).** Property
   7 makes the new root's pages current. It does not make them reachable,
   because three readers at a re-root used `twComponent::getPageIfExists()`, a
   try-lock on the root's cache that answers "no page" whenever another thread
   holds the lock. Under load that thread is a demand worker freezing this very
   root, and it gets descheduled. `reroot_warm_stale` failed about 1 % of runs
   at 36 to 72 spinners on 12 cores with the re-root WARM and one or two blocks
   discarded right after the publication. In the one failure classified by a
   probe, the pull's lookup had SERVED a current page and the block was still
   short, at the frontier test. The three readers, and what each does now:
   - **The readahead's root-change restart probe** (`readaheadLoop`, "Frozen
     root changed") walks the new root's contiguous current pages and stores
     the frontier at their end (property 7's no-dip restart). A missed
     try-lock stored it at the page START, behind the playhead, and
     `pullBlock`'s `readaheadPos > pos` test underran a warm re-root. It now
     reads with `getPagesInRange()`, the blocking reader. It is not the RT,
     so it may wait out the critical section.
   - **twSpeaker's warm-up and its warm/cold probe** (`currentRootPageAt`).
     These run on the main thread. A missed try-lock counted a warm re-root
     cold and handed nothing over, so they also read with `getPagesInRange()`.
   - **The pull's own lookup** must stay non-blocking. Instead, the re-root
     HANDS it the pages: `setFrozenDemandRoot(root, warmPage, warmNextPage)`
     carries the page under the playhead and the next one, as the probe
     found them current. `updateFrozenPage()` takes a handed page in place of
     the lookup if the fast path would accept it (valid, own start position,
     current epoch, usable width). Otherwise it looks up as before.
     `rtHandoffActive_` is set by the root change and by the seek seam, and
     cleared the first time the playhead reaches a page the handoff does not
     hold.

   **The handoff is published like the root (property 6).** The setter stores
   `handoffReady_ = false` seq_cst and waits for `pullSeq_` to go quiescent.
   Only then does it write `handoffPages_` and `handoffRoot_` and store
   `handoffReady_ = true`, and all of that happens BEFORE the root pointer is
   published, so the first block that reads the new root already finds the
   handoff. The pull reads the pages only inside a block that loaded
   `handoffReady_` true (seq_cst), so it never races a write. Taking one is a
   `shared_ptr` copy: a refcount increment, lock-free, with no allocation. The
   handed pages are references themselves, so none of them can die on the RT
   while the handoff is armed. They are released at the next root change,
   after its quiescence. If the pull is stalled past the bound, the handoff is
   skipped and logged, and the re-root behaves as it did before QBX-325.

   **After QBX-325, `getPageIfExists()` is read only by the RT in these
   paths.** The readahead's restart probe and twSpeaker's warm-up and probe
   use the blocking reader (twcomponent.h, QBX-223). The readahead's
   per-window "already current?" checks (`existing = root->getPageIfExists`)
   still use the try-lock. A miss there only fails to ADVANCE the frontier,
   never lowers it, so they are not this property's.

   Gates, all deterministic through `set-reroot-cache-hold`, which holds the
   new root's cache lock (`CacheLockForTests`) for 150 ms on a helper thread:
   - `qxa.reroot_handoff_locked` (`at="publish"`, held from before the
     publication): no short pull and `rerootHandoffs` >= 1;
   - `qxa.reroot_probe_locked` (`at="probe"`, held from before the warm/cold
     probe): warm, handed;
   - `qxa.reroot_warm_stale`: warm, no discarded miss over the whole run,
     handed.
   Sabotage, measured (3 idle runs each, every result identical across runs):
   - the handoff removed: `reroot_handoff_locked` reads
     `discardedMissFrames=7168 rerootHandoffs=0`; the other two fail only on
     their `minRerootHandoffs` witness;
   - the restart probe back on the try-lock, VERBATIM: `reroot_handoff_locked`
     reads `discardedMissFrames=8192` with `rerootHandoffs=2`, meaning the pull
     HAD its pages and the frontier stopped it. A first attempt that kept the
     blocking `getPagesInRange()` and only swapped in a try-lock read inside
     it bit NOTHING, because the blocking call had already waited the hold
     out. A sabotage must revert the reader, not just the read;
   - the warm/cold probe back on the try-lock: `reroot_probe_locked` reads
     `coldReroots=1 rerootHandoffs=0 discardedMissFrames=7168`;
     `reroot_handoff_locked` does not bite, because its hold starts after the
     probe;
   - the warm-up skipped (a COLD re-root): all three fail with `coldReroots=1`.
   NOT gated: a missed try-lock in the readahead's per-window check (it only
   delays the frontier), and the RT-side drop of a handed page that the cache
   has evicted meanwhile. That one is the same last-reference question as any
   held page and is unchanged by this property.

9. **An edit on the master lane does not cool a warm re-root (QBX-333).**
   Property 8 hands the pull pages that were current at the probe. They stay
   current only if nothing bumps the new root's content epoch before the
   pull's first block, and the commonest edit there is the user's own next
   one: SLiveMonitor flips the plan to a Closure on its 40 ms tick, so an
   insert on the master followed at once by a parameter edit on it (exactly
   `reroot_warm_stale`'s gesture) runs the edit between the publication and
   the first block whenever the tick falls between the two. A master lane
   edit reaches its mixer through the D11 delegation, and the mixer staled its
   whole summing chain, the BUS SUM included, although the bus sum is BELOW
   the master lane (proposal 45 D3) and is the very root this section
   re-roots to. The handed page (epoch 16) was then older than the root (17),
   the RT rejected it, and one block was discarded: `reroot_warm_stale`'s
   remaining ~1 % under load after QBX-325, every one `warmReroots=1
   discardedMissFrames=1024 rerootHandoffs=0`. The rule now lives in the
   mixer (`SStdMixer::invalidateRenderPathForOwned`, objects/mixer CONTRACT
   inv. 14): a master lane edit stales the master chain, the rewire and every
   container of the mixer, and NOT the bus sum. An edit BELOW the master in
   the same gap (an unarmed track's fader, say) still stales the sum, and
   rightly: that re-root does go cold, and remedies 1 and 3 bound what it
   costs. NOT gated.

   Gate: `qxa.reroot_master_edit_gap`, deterministic through
   `set-reroot-master-edit`, which runs the master lane's own invalidation
   between the probe and the publication. On main it reads
   `discardedMissFrames=1024 rerootHandoffs=0` on every run; `expect="fired"`
   is the witness that the edit ran.
   Sabotage (3 idle runs each, identical): the mixer's override disabled, the
   bus-sum skip removed, and `SObject`'s delegation put back on the owner's
   plain walk each read `discardedMissFrames=1024 rerootHandoffs=0`; the seam
   made never to fire fails `expect="fired"`. THE SAME RACE made the cases'
   `assert-log "the RT pops the ring only"` miss: the tick logs it after the
   insert as readily as during the wait, so the five cases with that gesture
   read it `since="insert-plugin"`. Natural rate of `reroot_warm_stale` after
   both (heavy.lock, QBX-325's counts): idle 20/20, 36 spinners 120/120, 72
   spinners 100/100, against 119/120 and 99/100 before. At a 1 % rate a clean
   220 has about a 1-in-9 chance, so that alone does not prove the rate is
   zero; the deterministic gate is the proof of the mechanism.

10. **A readahead pass does not demand a root that was superseded after it
   copied it (QBX-336).** Property 6 has the readahead take ONE owning copy of
   the root per pass. A pass that copied the REWIRE and was descheduled before
   its demand issued that demand after the flip into a Closure: after
   `setFrozenDemandRoot()` had published the bus sum, after
   `SLiveMonitor::retireMasterLaneNodes()` had retired the master lane's
   nodes, and after `setMasterLaneOwned(true)`. Its nodes were planned AFTER
   the retirement, so no retirement saw them, and the workers freezing those
   rewire pages ran the master insert, which by then was the pump's: one
   `liveOwnedRefusals` per demanded page (3 or 4, the first at the playhead's
   page), about once in 40 to 340 runs of `reroot_warm_stale` under load. It
   was first suspected to be a node already RUNNING at the flip; it is not —
   `retireComponentNodes()` waits for running nodes, and a diagnostic build
   showed every refused render inside a node EXPANDED after the flip.

   The readahead now hands the scheduler a `stillWanted` predicate —
   "is `rtFrozenRoot_` still the root this pass copied?" — and
   `CaptureRevalidator::requestGraphPages(..., stillWanted)` asks it under
   `expansionMutex_`, the lock `retireComponentNodes()` also holds. The setter
   stores the root before the retirement takes that lock, so there are only
   two outcomes: the demand is planned before the retirement, which then drops
   or waits for its nodes, or it sees the new root and is REFUSED (nothing
   planned, `GraphDemand::superseded()`, counted in
   `AudioEngine::supersededRootDemands`). Asked anywhere outside that lock the
   question has a third outcome, which is the race. The refused pass ends; the
   next one, 20 ms later, copies the published root and restarts its chain
   (property 6). The flip itself waits for nothing new. The comparison reads
   the raw `rtFrozenRoot_`, so no refcount is taken under the scheduler's lock
   and the question can never be a root's last owner.

   Gates:
   - `qxa.reroot_readahead_old_root`: `set-readahead-hold` parks the readahead
     right after its root copy, across the master insert and the flip, and
     then lets the pass go on with the rewire. `liveOwnedRefusals="0"`, and
     `minSupersededRootDemands="1"` is the witness that the refusal, not a
     lucky schedule, kept the master insert clear.
   - `schedule_test`'s QBX-336 section: a refused demand plans and renders
     nothing; a retirement started while `stillWanted()` runs cannot complete
     before the demand is planned.
   Sabotage, measured (3 idle runs each, every result identical across runs):
   - the readahead not passing the predicate: the case reads
     `liveOwnedRefusals 3` and `supersededRootDemands=0` (main's behaviour);
   - the scheduler never refusing: the same, and `schedule_test` fails its
     QBX-336 section;
   - the rejected design, the question asked BEFORE `expansionMutex_`: the
     qxa case still PASSES (its parked pass is released after the flip, so an
     unlocked check catches it too) and only `schedule_test`'s "a retirement
     cannot run while stillWanted() is being asked" fails. That unit check is
     the only gate on WHERE the question is asked;
   - the seam never parking: the case fails on its `minSupersededRootDemands`
     witness alone.
   NOT gated: the cycling branch's refusal (`tryPage`), which is the same call
   with the same predicate; no case parks a pass while a loop is active.

**Ownership order is asymmetric**, because the guard fires on whoever is not the
pump: **entering** a closure re-roots FIRST and then takes ownership; **leaving**
one releases ownership FIRST and then re-roots back.

**What makes AC3.4 a real assertion.** `twPluginSlotProcessor` already counted
`liveOwnedRefusals`, but the master lane's processors were never live-owned — so
every M3 case asserted `liveOwnedRefusals="0"` and would have gone on asserting
it with the hazard fully present. They are owned under a Closure now, and the
sabotage measurement is the pair: re-rooted it reads **0**; ownership on with
the re-rooting REVERTED, `assert-render-policy` FAILS on both
`master_closure_heard_ring` and `master_insert_while_monitoring`.

## The root is read ahead by its path latency (proposal 60 D11, M6 = QBX-411)

The frozen graph aligns every sum (M4), so the root's output carries the
timeline's frame X - path(root) at X. Playback therefore reads it at the
ROOT-READ position P + path(root) for timeline P, and the offset lives at ONE
seam, the engine's API (docs/contracts/POSITION_DOMAINS.md):

1. Inside `AudioEngine` every position is root-read: `currentPos_`, the held
   page and its cursor, the readahead frontier and its jump/wrap detection,
   `loopStart_`/`loopEnd_`, an adopted seek target. None of that code changed.
2. Across the API every position is TIMELINE: `seekTo()`, `requestSeek()` and
   `setLoopBoundaries()` take it, `currentPosition()` answers it (root-read
   minus the read-ahead in force). So the published playhead, the live gate's
   `wantPos`, the live clock stamps and the record anchor are timeline, as
   before PDC. `rootReadPosition()` exposes the root-read position for the one
   kind of caller that needs it: a warm-up or probe of root pages.
3. The read-ahead is adopted ONLY together with a seek: `setReadAhead()`
   records a target, and `seekTo()` or the RT's adoption of a `requestSeek()`
   takes target and position in one step (loop bounds re-derived from their
   timeline copies), so `currentPosition()` never mixes an old position with a
   new offset.
4. twSpeaker publishes `twComponent::publishPathLatency()` of the root the
   engine will play, and sets the target, before every `startOutput()` seek,
   every `requestSeek()`, and both directions of a re-root (the root below the
   master lacks the master lane's inserts, so its path may differ). The
   re-root warm-up and its warm/cold probe, and `warmFrozenLane()`, name pages
   at the root-read position the next seek will read.
5. With no latent plugin the read-ahead is 0 and the engine is the pre-M6 one.

6. **A change while the transport runs FLIPS AT ONCE, under the crossfade**
   (M8 = QBX-413, D12). Every `SProject::publishLatency()` reaches the shell
   (`SAppContext::pathLatencyPublished`), which calls
   `twSpeaker::followPathLatency()`: it re-publishes the root the engine plays
   and hands the engine `setReadAhead(path, flipEpoch)`, the epoch being the
   root's content epoch right after the publication bumped what moved. Pages
   older than it are aligned for the read-ahead in force, pages at or past it
   for the new one, so the RT (`maybeFlipReadAhead_`, once per pull, before
   the first batch):
   - HOLDS: while the flip is pending, `updateFrozenPage()` never adopts a
     page of the new alignment at the old offset; the old offset is served
     from old pages (the held one, the stale fallback of proposal 16, a
     `stalePredecessor`);
   - FLIPS when every page the pull will read at the new root-read position
     is of the new alignment and the readahead frontier is past it: the
     read-ahead and `currentPos_` move by exactly the difference together, so
     `currentPosition()` -- the TIMELINE -- does not move, and nothing is a
     seek (no page dropped, no resampler reset, no short pull);
   - CROSSFADES the first N engine frames from the old stream (the old
     alignment's page at the old position) into the new one:
     `o + (d/N)(n - o)`, the live lane's flip ramp, N = the speaker's live
     crossfade (2.5 ms) in engine frames, shortened only where the old page
     ends. Written so that equal streams blend to exactly the stream, which
     is the usual case: old pages at the old offset and new pages at the new
     one carry the SAME material at the same timeline frame, so what is heard
     does not move at all (D11 holds across the change). A seek cancels a
     pending flip and a running fade; a cycle wrap cancels the fade.
   - While a SHRINK is pending, the readahead's window starts at the new
     position's page when that is behind the playhead's, so the page the flip
     waits for is re-frozen (the jump detector and the frontier keep the
     playhead's page).
   M6's sites (start, locate, re-root) still set the target with
   `kAdoptAtSeek`, which a running flip never takes.

7. **THE LIVE LANE'S BACKING DELAY D (M10 = QBX-414, D3).** The read-ahead is
   SIGNED: twSpeaker sets it to path(root) - D (`setLiveBackingDelay()`, D
   from the live plan, 0 with no lane or with constrain on), and with an armed
   latent chain over a dry mix it is NEGATIVE. A root-read position below 0 is
   a LEAD-IN of silence: `currentPos_` stays at 0, `leadInFrames()` is owed,
   the pull serves it first (counted as produced, so the transport moves
   through it and the clock never stalls), then reads page 0. A seek, a flip
   and a cycle wrap may each land in it (`setRootReadPos_`, `takeLeadIn_`); a
   flip out of a lead-in fades in from silence. `currentPosition()` is
   `currentPos_ - leadIn - readAhead`, timeline as ever. A change of D alone
   flips with epoch 0 (no hold: every page is of the graph as it is, so the
   page in hand is the old stream its crossfade starts from - inv. 28); an arm,
   which re-wires the master, flips on the newer of the walk's epoch and the
   plan's ring gate (shell inv. 97). The live pump's frozen inputs and the
   metronome take D at their own reads (twLiveTrackPlan::frozenOffsets,
   inputOffset; shell inv. 97, 98). Across a change of D a frozen read is
   crossfaded, but a POSITIONAL source is pulled through
   `twLiveInputSource::pullAcrossMove()` (old offset, new offset, the first
   block of the new plan) until a seek, a wrap or a transport edge, and the
   metronome keeps every beat once and whole there (QBX-428, shell inv. 97
   item 5; gates `live_metronome_d_change`, `playback_test` "QBX-428"). With
   D = 0 this is M8 byte for byte.

   AMENDED BY QBX-452 (2026-12-18): A DELAY LINE COUNTS ITS OWN HISTORY. The
   live pump's delay lines (`twLivePlan::DelayLine`, the alignment line of a
   delayed live track and the D13 bypass line of a latent insert) are carried
   from plan to plan at adoption (`carryDelayLine`), and how much of the
   carried ring is real stream is the line's own `history`: what it was
   handed, plus every block written since, saturating at its capacity. It is
   NEVER derived from `run`, the frames run since the line's own adoption:
   the pump adopts at the top of `renderOneBlock()` and may then idle (a full
   ring, the pace), so a plan can be adopted and replaced with no block
   between, and a cap at `run` threw away the history the first carry had
   just put in. Measured on main b3f6a602: a staying track aligned on both
   sides of a latent member's disarm (another latent member keeping it
   aligned) was silent for its delay, 242807+4687, in 1 of 4 runs. The gap a
   line has when it is NEW or GROWS past its history is not this rule's
   (QBX-441; since QBX-493 every live track's alignment line holds 4 s of
   history at any delay, shell inv. 98 item 4 as amended). Gates: `playback_test` "QBX-452" (A -> B -> C with no block on
   B, and with one) and `live_flip_staying_latent` (C).

Gates: `latency_playback_aligned`, `latency_record_over_latent_mix`, and for
M8 `latency_runtime_change_playback` (byte-identical to a dry control across a
shrink, a grow, fifty same-value re-reports and a lone latent track) and
`playback_test` "proposal 60 M8" (every sample old@old, the linear blend, or
new@new, across a shrink of more than a page, a grow inside one and a grow
across one with slow pages); for M10 `live_backing_delay`,
`live_backing_delay_pump`, `live_metronome_backing_delay` and `playback_test`
"proposal 60 M10" (the lead-in exactly, a flip into it and out of it, a cycle
starting in it).

