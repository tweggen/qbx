# tw/graph — CONTRACT

Purpose: the component contract — the central seam of the whole system.
twComponent (five sub-contracts below), the latch plumbing between
components, twView (the position-translating clip wrapper), the format
negotiator, and tw303aEnvironment (sample rate / buffer size context).

Public headers: twcomponent.h, twlatch.h, twview.h, twnegotiator.h,
tw_freeze_context.h, tw_frozen_inputs.h, tw_page_plan.h, tw303aenv.h.

Depends on: tw/core, tw/pages. Forbidden: everything above (sources, dsp,
mix, ... — the graph defines the interface they implement).

The five sub-contracts of twComponent:
1. POSITION — isSeekable/seekTo/reset. Positions are in the component's OWN
   domain (POSITION_DOMAINS.md). seekTo is state-preserving; reset clears
   DSP state and position.
2. PULL — calcOutputTo(IOVector&, idx): advance the internal cursor,
   realtime path (target: no allocation, no Qt — see Known debt).
3. FREEZE — freezePage/freezePreviewPage + capture/restoreInternalState:
   random-access page rendering per FREEZE_PROTOCOL.md (normative).
4. TOPOLOGY — inputs/outputs/latches; UI thread only.
5. LIFECYCLE — teardown(): ZOMBIE state outputs silence, deregisters from
   parent, cascades to children; audio threads check state_ first.

Invariants:
1. twView::MapPosFn is the ONLY clip-relative→component translator; it runs
   BEFORE getComponent() (the mapping may lazily build the reader).
2. twLatchOutput is deleted through the base pointer — keep its virtual dtor.
3. freezePage never holds the component mutex while rendering.
4. tw303aEnvironment is the one QObject in the engine; nothing else in
   tw/ may inherit QObject (thread-adoption hardening — THREADING.md).
5. A page's `contentEpoch` may ONLY be compared against the counter of the
   component that STAMPED it. It is written by whichever component actually
   rendered the page, which is often NOT the one you got the page from: an
   insert-less twPluginChain forwards its upstream twTrackMix page verbatim,
   and twTrackMix self-bumps on every clip mutation, so its counter runs
   permanently ahead of the chain's. Comparing across the two is not merely
   imprecise — it is dead code that can never fire. A consumer that caches a
   page must therefore remember the epoch IT OBSERVED on the producer it asked
   (twLatchStreamingOutput::previousPageEpoch_) and re-validate on
   `observed != contentEpochNow()`. Getting this wrong meant a clip deleted
   from a track nested in a folder went on being played and metered forever.
6. A page served from twFrozenInputScope (a scheduler binding) is trusted for
   THAT render only and must never be recorded as observed-at-the-current-epoch:
   it carries no validation of its own (verify-at-publish is the scheduler's
   job), so blessing it would let a later, unbound call reuse it with nothing
   left to check. mix_test's "empty set falls back to the legacy pull" is the
   gate.
7. A component's play cursor has exactly ONE writer at a time, and a freeze is
   that writer for the duration of its render. freezePage_nolock does
   reset()/restore → seekTo(page->startPosition) → renderFrames(), serialized on
   cursorMutex_ — but seekTo() itself takes only mutex(), a DIFFERENT lock. So a
   seek arriving from outside that freeze rewrites the cursor the render is
   about to read, and the whole 65536-frame page comes out as the audio of the
   SEEK TARGET while being cached under, and served for, its original startPos —
   valid, current-epoch and indistinguishable from correct. Therefore: code
   OUTSIDE the freeze machinery calls twComponent::seek(), which asserts the
   window is clear before dispatching; code INSIDE a freeze (freezePage_nolock,
   twTrackMix's clip walk, twView::seekTo, a plugin chain seeking its own taps)
   calls the virtual seekTo() directly. Every component that renders must mark
   its window with twComponent::FreezeInFlight — the base freezePage_nolock does
   it, and so must any subclass that overrides the whole freeze (twTrackMix).
   There are deliberately NO external seek cascades left: play start, record
   start, the SCut capture rebuild and the plugin chain's producer seek were all
   deleted rather than locked, because position is carried BY THE PAGE.

8. Page retention is stated in FRAMES. releaseOldPages(keepAfterPos) drops a
   page whose [startPos, startPos + FRAME_CAPACITY) ends before keepAfterPos.
   It compared against PAGE_SIZE — the page's size in BYTES — until proposal 36
   B1a, which made the window four times wider than the comment claimed. Note
   the second half of the finding: NOTHING CALLED releaseOldPages, so page
   caches were pruned only by component teardown and by a re-freeze replacing
   the same key. An epoch bump marks pages stale IN PLACE and does not prune,
   so a long session's outputPages_ maps grew without bound. Pinned
   frame-exactly by graph_test.
8b. B9 WIRED IT, through the static releaseOldPagesGlobally(keepAfterPos): one
   registry walk, a TRY-lock per component (a component busy freezing is
   skipped, never waited for), driven by RenderSession once per page boundary
   with a four-page margin behind the render position. Measured: a 60-second
   render went from 681 resident pages to 108 — 1.42 GB to 219 MB at width 8 —
   and both committed goldens stayed byte-identical. Two things make it safe,
   and a change that breaks either breaks this: erasing a map entry drops ONE
   shared_ptr, so a page bound into a scheduler node, chained as a
   stalePredecessor or held by an audio callback survives on its own references
   and a lookup can only MISS (which the engine answers by re-freezing); and
   the margin exists for the SAME-COMPONENT PREDECESSOR EDGE, which chains DSP
   state from page N-1 — pruning to the current page would break the chain and
   could change audio.
8c. PLAYBACK IS STILL NOT PRUNED, deliberately. The readahead has a frontier
   but it also has proposal 16's stale-page fallback and a user who can seek
   backwards, so "what may be dropped" there is a design question and not a
   call site. What bounds a playing session's caches today is component
   teardown and nothing else. Recorded as known debt rather than guessed at.
9. Every live twComponent is in a process-wide registry (proposal 36 B1a), for
   the per-component half of the page accounting. The registry holds RAW
   pointers and owns nothing; it is a leaked singleton so that a component
   destroyed after static destruction still has somewhere to deregister.
   componentPageStats()/describePageMemory() hold the registry lock for the
   WHOLE walk, and that is what makes the raw pointers safe: ~twComponent takes
   the same lock as its first act, so no component can get past the top of its
   base destructor while a walk is running, and the deleter frees the storage
   only after that destructor returns. Snapshotting the pointers and releasing
   the lock — the obvious alternative — would leave exactly the window in which
   a worker dropping the last reference to a reader turns a diagnostic into a
   use-after-free. The deadlock that arrangement would otherwise invite is
   closed by pageStatsTry()'s TRY-lock: the walk never waits for a component
   mutex while holding the registry lock, and reports how many it skipped.

10. PAGE WIDTH IS DECLARED BY getOutputChannels(), and by nothing else
    (proposal 36 §4.2, milestone B2). Default 1. Every page a component
    allocates for itself — freezePage's placeholder, getOrAllocatePage, the
    defused RT-guard page — is built at that width, so a component's declared
    width and its pages' width cannot disagree. It is NOT getNOutputs(), which
    is the patch-bay port count and already means three different things in
    three classes (twRewire's plugs are buses, twSampleReader's outputs are
    channels, twWavInput reports a hardcoded 4 with one latch built); the two
    must never be merged. twView forwards it to whatever it resolves to.
    twFormatCaps::channelCounts is GONE (B9 deleted it): it was written in two
    places, read in none, and the negotiator has no channel logic at all, so
    leaving it would have told the next reader that width is negotiated between
    components when getOutputChannels() is the sole authority.
11. A page WIDER THAN ONE CHANNEL is filled by renderPageWide(), never by a
    per-channel loop over renderFrames() (§4.3). freezePage_nolock forks on the
    width of the PAGE IN HAND — a declared width is a promise about future
    pages; the page you hold is a fact — and at width 1 takes byte-for-byte the
    pre-B2 call, which is what keeps the byte-exactness gate meaningful. The
    loop is forbidden because a cursor-bearing component (twSampleReader:
    `pos_ += dest.length()`) would advance a whole page per channel and fill
    channel 1 with the NEXT page's audio, and because internalState is captured
    once, so a state chain would be meaningful for channel 0 only. A component
    declaring width > 1 that does not override renderPageWide() gets the base
    implementation, which REFUSES — reports once, fills silence, returns 0
    frames, and counts the refusal (twComponent::wideRenderRefusals()). It is
    deliberately not a Q_ASSERT: those are compiled out of the build everyone
    runs. A wide component should still implement renderFrames() as its narrow
    degradation, for the legacy mono-scratch paths no fork can widen.
    **At width 1 the call is `renderPageNarrow( page, ... )` since proposal 55
    M1**, whose DEFAULT is exactly `renderFrames( page.channelPtr( 0 ), ...,
    idx 0 )` -- the pre-M1 call, one frame down -- so no component that does
    not override it renders a different byte. It exists for the one component
    that must touch the PAGE at width 1: a plugin insert hanging its routed aux
    buses on it as a side page (`twOutputPage::aux`), which a bare channel
    pointer cannot reach.
12. A PLUG PULL YIELDS CHANNEL min(latchIndex, page->channels - 1) of the page
    the producer actually froze (§4.4 rule 1), in twStreamingLatch::copyData —
    for the bound-page branch and the legacy-pull branch alike. The latch has
    carried that index since it was written and never consulted it; giving it
    its channel meaning is what makes twSampleReader's per-channel latches real
    instead of dead. The width acted on is always page->channels(), never the
    producer's declared width (pages are laundered between components — an
    insert-less twPluginChain forwards its twTrackMix page verbatim and its
    silence pages are width 1). A wide consumer may instead read its bound
    input PAGES directly and pick channels itself (rule 2), which is why no
    channel argument is threaded through readStreamingData/copyData.
13. RULE 2 IS twComponent::fetchInputPage(), AND IT SHARES ITS ACQUISITION WITH
    THE MONO SEAM (proposal 36 B4). A wide component (twMixer, twRewire,
    twPluginInsert) takes its producer's whole PAGE through
    twLatchStreamingOutput::fetchPage, which calls the same
    twStreamingLatch::acquirePage() copyData does — the bound-page branch, the
    cycle guard, the chain-hint rule and the deliberate heldEpoch = 0 for a
    bound page, all one implementation. Two copies of that staleness rule is
    precisely how the "held page stamped 9, chain epoch 7" bug got written.
    fetchInputPage() snapshots the plug under mutex() and RELEASES it before
    pulling: a component's own mutex held across a call into a producer is the
    lock-order inversion tw/plugins CONTRACT invariant 13 is about. It does NOT
    advance the reader's stream offset — a wide consumer is inside
    freezePage_nolock, which has already seekInputStreams()ed, and a page is the
    unit there.
14. AN INPUT SLOT IS WRITTEN UNDER mutex(), AND ONLY THE SLOT (QBX-470).
    Topology is a main-thread job (sub-contract 4), but pInputPlugs_ is READ
    by workers, every one of which copies the plug under mutex() and releases
    it before calling the producer (fetchInputPage, seekInputStreams, planPage,
    latencyInputs, twRewire/twMixer::seekTo_nolock, the inserts' and the gain
    stage's pulls). setInput() is the writer and publishes the slot under the
    same mutex(): it resolves the new plug (sharedOutput) before the lock,
    swaps the slot inside it, and detaches the old plug from its latch
    (deleteOutput) and drops it after, so no consumer mutex is ever held
    across a call into a producer (plugins CONTRACT invariant 13), and a plug
    a worker has already copied lives until that worker lets go. It was
    unlocked until QBX-470, while STrack::wireAsReturnTrack re-points a
    return's whole chain on every routing pass: ThreadSanitizer saw a torn
    shared_ptr and a plug freed under twRewire::seekTo_nolock and
    seekInputStreams. A caller of setInput() must not hold that component's
    mutex() (it is not recursive); none does. A new reader of pInputPlugs_
    off the main thread copies under mutex(), as the rest do. Gate:
    graph_test "QBX-470: setInput() waits for the consumer's mutex()".

Threading: THREADING.md rules 2-3; one mutex per component, _nolock suffix
convention.

The per-thread RENDER POLICY lives here (`tw_freeze_context.h`,
`twRtThreadGuard`) and there is exactly ONE check on it, at the top of
`twComponent::freezePage`. Two markers, two consequences (proposal 19 stage 6,
generalised by proposal 21 L0 / design 21 §4):

  markRtThread()   the audio callback. One-shot report + a debug ASSERT, and a
                   defused empty page in release. A freeze there would block
                   the callback on a mutex and a disk read; it is a bug to fix,
                   not a condition to tolerate.
  markLiveThread() proposal 21 L1a's live pump. Silence, a process-wide
                   `liveThreadRefusals` counter (which `assert-render-policy`
                   bounds at exit) and exactly ONE log line — never an assert,
                   because a preview or an asset capture arriving at a
                   live-owned component is recoverable BY DESIGN.

Both markers are POD thread_locals (a thread_local with a non-trivial
destructor corrupts the heap under MinGW at 3+ threads), the counters are plain
process-wide atomics, and marking one thread never changes another's policy.

Latency vocabulary (proposal 60 §3.1, D1; M1 = QBX-406, M4 = QBX-409; its
rules are numbered L1-L3 so they never collide with the numbered invariants). A
component reports its OWN latency through twComponent::ownLatencyFrames(): the
frames between an input sample and the output sample it becomes, in project
frames, 0 unless overridden (an insert: its slot's cached latency; a chain: the
series sum). Read on the main thread; an override reads a cached value and
never calls into a plugin.

L1. PATH AND ALIGN ARE PUBLISHED VALUES, COMPUTED ON THE MAIN THREAD (M4).
   twComponent::publishPathLatency(root) walks the graph below a root once
   (LatencyWalk memoises, so a shared reader is visited once; a cycle answers
   0): path(c) = own(c) + max over c's LATENCY INPUTS of path(i). The latency
   inputs are the input plugs' producers by default; a twView forwards to its
   component, a twTrackMix's are its clips, a twPluginChain's is its last
   insert (its own is the inserts' sum, which the last insert's path already
   carries), and an insert's are port 0 and, while it is keyed, its key
   (M5, QBX-410). Each SUM (twMixer, twTrackMix, and a keyed insert's two
   ports) publishes align(s, i) = max_j path(j) - path(i) per input, an
   insert and a twGainStage publish their input latency Lin (M5: the fader's
   lanes at P - Lin), every component its path
   (pathLatencyFrames()). Then every component whose OUTPUT a moved value
   changes -- a sum whose align moved, an insert whose Lin, bypass delay or
   port align moved, a gain stage whose Lin moved, an insert whose OWN
   latency moved (since M8, QBX-413), and everything downstream of any of
   them on the walk -- has its content epoch bumped, AFTER the stores, so a
   page stamped with the new epoch was rendered with the new values. A
   sibling whose output did not move keeps its pages. Nothing in a render
   walks the graph. Who publishes: RenderSession::start() over its root
   (D11), twSpeaker before every playback start, locate and re-root (M6),
   SProject::publishLatency() over every root (coalesced after every
   render-path invalidation, at once on a plugin's REAL latency change since
   M8, and run by assert-path-latency before it reads); since M8 every
   SProject publication also reaches a running engine
   (SAppContext::pathLatencyPublished -> twSpeaker::followPathLatency, playback
   CONTRACT).
L2. A SUM'S ALIGNMENT IS AN OFFSET READ. twMixer reads an aligned input's
   producer over [P - align, P - align + N), two grid pages at most, both
   fetched through fetchInputPage() in ascending order and both declared by
   planPage() (trap T2); twTrackMix freezes an aligned clip's component at
   P - align (a clip freeze already takes any position) and moves the clip's
   window and its gain/fade evaluation with its material. Positions before 0
   read silence. No state, no pre-roll. With every align 0 the reads are
   byte for byte the pre-M4 ones, the width-1 mixer's streaming read included
   (proposal 60 inv. 7).
L3. A range invalidation is widened by path(this): an edit over [s, e) leaves
   a component up to path(this) frames later, so its pages are staled over
   [s, e + path). Conservative; exact at path 0.

A view marked as a LATENCY SOURCE (twView::setLatencySource, proposal 60 M7,
QBX-412, D8) has no latency inputs: its path is 0. A clip whose material is a
reader or a capture is one, because a capture stores ALIGNED pages: whoever
reads a root on a capture's behalf reads it at P + path(root), exactly as the
render session and playback do (D11; SCut::buildCapture_, the NassauDigital
asset bounce). Without the mark the walk followed getComponentFn into whatever
it answered, and an SCut answers its CONTENT's root until its reader is built,
so the outer root aligned for an inner latency the capture had already
removed: compensated twice.

How to test: the full qxa suite exercises every sub-contract;
render_split_slip_offset.qxa is the MapPosFn regression; `ctest -R graph_test`
pins invariants 8-9 (links only tw_graph) and, since proposal 21 L0, the render
policy: a markLiveThread() thread gets an empty page from every freezePage, the
component never renders for it, every refusal is counted and exactly one line is
logged, while the calling thread's own policy is untouched. Invariant 7 has a
dedicated stress case in playback_test ("seek storm"): four threads freezing
position-coded pages while a fifth hammers AudioEngine::seekTo, then every
produced page is decoded and must carry the audio of its own startPosition.

tw303aEnvironment::bufferSize is DEFAULT-INITIALISED (4096, the value
sapplication.cpp sets). It must never be left indeterminate: twMixer's ctor
chain reads it through setBufferSize( env.getBufferSize() ) before anything
has configured the environment, so an indeterminate value reaches calloc and
a null return throws out of a constructor. The app masked this by setting the
size during startup; a minimal fixture (fragment_test, proposal 41 M1) does
not, which is how it surfaced as a ~1-in-30 crash.

Known debt: calcOutputTo default impl allocates per block; deprecated
raw-pointer calcOutputTo overload awaits removal. *(tw303a.cc, the dead
standalone demo parked in ../src/, was deleted 2026-12-08 with twWav, QBX-151.)*
