# tw/schedule — CONTRACT

Purpose: async capture revalidation — a worker pool + priority queue that
recomputes stale capture aspects (Preview/Playback/Metadata/Export) for
document objects, through the engine-owned IRevalidatable interface.

Public headers: capture_revalidator.h, revalidatable.h, capture_aspects.h.

Depends on: tw/core, tw/pages, tw/graph. Forbidden: app headers — the app's
SObject IMPLEMENTS IRevalidatable (thin delegations); the revalidator never
sees SObject.

Invariants:
1. Job processing: check revalNeeded under revalMutex → allocate/reuse
   nextPage → RECOMPUTE OUTSIDE all locks (10-100 ms) → swap pages + mark
   aspects under the lock (two-page model, THREADING.md rule 2).
2. Pool exhaustion re-queues at lowest priority — never blocks.
3. Priorities: Playback 10 > Metadata 5 > Export 2 > Preview 1.
4. twCaptureAspect bits (here) are NOT twRenderAspect bits (tw/pages) —
   different layouts, do not mix.
5. Workers are raw std::threads: no Qt anywhere downstream
   (invalidateAspects → scheduleRevalidation is fire-and-forget).
6. **Epoch comparisons are SAME-COUNTER only.** Content epochs are PER
   COMPONENT, so a value is meaningful only against the counter it was read
   from. A page's `contentEpoch` stamp is written by whichever component
   RENDERED it, which is not always the component that returned it — an
   insert-less `twPluginChain` forwards its `twTrackMix`'s page verbatim — so
   `page->contentEpoch < someOtherComponent->contentEpochNow()` is noise:
   whichever counter ran ahead decides it, permanently, in whichever direction.
   Verify-at-publish therefore compares `PageNode::observedEpoch` (that
   component's own epoch, read by `planPage`) against that same component's
   `contentEpochNow()`.
7. Verify-at-publish has TWO halves and they are not symmetric. Stale DEPS ⇒
   ONE bounded retry with re-frozen deps (a dep with no result — retired — is
   not re-requested). An INCOMPLETE bound set (misses) ⇒ NO retry: the content
   is already correct through the legacy pull, a retry re-binds the same deps
   and so cannot bind what the plan left out, and re-rendering a page through a
   component whose state is not carried in pages (a plugin slot processor,
   plugins inv. 40) is a reposition that resets it — measured as a click and a
   ~4 dB dip at every page boundary behind a stateful master insert
   (fix/stateful-insert-retry). A miss is a planner bug: counted in
   `graphStats().missPages`, logged once per process. A retry drops the node's
   own cached page only when there IS one (a forwarding component such as
   `twPluginChain` caches nothing, and its invalidate forwards to the inserts —
   inv. 8's cascade). An outdated own PLAN (`observedEpoch` moved: the dep set / clip resolutions
   are the pre-edit ones) ⇒ NO retry — the same plan would rebuild the same
   wrong structure. Publish the page anyway (proposal 16's RT stale-page
   fallback needs something to serve) and re-stale the position so the
   epoch-scoped readahead supersession re-demands and re-PLANS it.
8. Anything the scheduler invalidates itself bumps that component's epoch, and
   that bump must be re-observed into `observedEpoch` — a scheduler bump read
   back as an edit re-stales the page it just published, which the readahead
   re-demands, which retries and bumps again: a livelock, not a fix. For the
   same reason the self-stale invalidate is skipped unless a CURRENT cached
   page actually exists at that position (most per-track components cache
   nothing, and the epoch is shared by every page of the component).
   **The retry re-observes BEFORE it fetches the fresh deps, never after**
   (QBX-418). The fetch is a legacy recursive render of everything upstream
   and reads the graph as it stands while it runs; an edit landing in it leaves
   the fetched pages PRE-edit, and the edit's root walk bumps this node's
   component too (bottom-up, after the deps). Observed after the fetch, that
   bump is swallowed, the self-stale half compares equal, and a page built from
   pre-edit input is published as CURRENT — nothing re-stales it again, and
   every consumer cache-hits it. Measured: `qxa.rec_union_cycle_inside`'s
   silent master page 65536 (0.111858 in CI run 48300472972, the identical
   value QBX-213 saw locally), the bus `twMixer` retry fetching the lane while the take placement
   had it mid-edit under a still-playing cycle readahead; 3 in 82 loops with
   ctest pinned to one CPU before the reorder, 0 in 99 after (docs/LINUX_GATE.md
   has the table). `schedule_test`'s QBX-418 pair
   holds an edit inside the retry's fetch and asserts the page does not read
   current (and, conversely, that a retry with no edit in its fetch is not
   self-stale).

9. **The RUN BARRIER IS NOT A SCHEDULER FEATURE** (proposal 37 P3c, design D4
   / 4.4). A render start and a play start invalidate the whole path from every
   INSTRUMENT track up to the root, from the run's start position onward, and
   clear the processor's `lastEnd_`. All of that happens in
   `SApplication::beginRun()`, on the MAIN thread, before the consumer issues
   its first demand — never here, and never from the readahead thread. Two
   reasons it cannot live in this module: the invalidation that consumers
   actually observe is the app-side `SObject` path walk (design F13 — a
   component-local `invalidatePagesInRange` cascades nowhere), and invariant 8
   above is exactly why a barrier issued from inside a running node would
   livelock. If a worker is mid-render at the barrier position when it lands,
   verify-at-publish self-staleness re-stales that result, so the wrong page is
   never published as current; the barrier is idempotent under any ordering and
   costs at most one re-render.

10. **retireComponentNodes(set) is NOT pause()** (proposal 21 L0, design 21
   §5). The live lane takes a track's processors out of the frozen graph, so
   the nodes already planned for those components must stop — and pause() is
   the wrong instrument for that: it drains ALL in-flight work, including
   import-time analysis jobs that run for tens of seconds, and it stops the
   graph everywhere, so a change concerning two components would hang the UI.
   The semantics are exactly: queued/waiting nodes of those components are
   DROPPED and never execute (their demands complete as NOT PRODUCED — a count
   on the handle, which a consumer treats like a miss: stale page or silence,
   never a wait); a RUNNING one is WAITED FOR, bounded by one page render,
   because its page already exists; the dedup entries are removed so a later
   demand PLANS FRESH; every other component's nodes are untouched. A dependent
   of a dropped node loses that edge, becomes runnable, and renders with the
   input unbound — i.e. it sees a MISS, which verify-at-publish already counts
   and the legacy fallback already covers for content.
   Two mechanical points that make the promise true rather than likely: a
   worker CLAIMS a node (state = Running) under the same queueLock_ that
   dequeued it — claiming it later, inside processGraphNode, leaves a window in
   which the node is in no queue and in no state a retirement can see, and it
   would then execute after the call returned — and the retirement holds
   expansionMutex_, so no expansion can add a node for a retiring component
   while it walks (design §5 says the exclusion wiring precedes the drain; this
   makes "should not arrive" into "cannot").
   AMENDED BY QBX-451 (2026-12-18): "the legacy fallback already covers for
   content" means a released dependent RENDERS the retired component itself,
   through the legacy pull, on a worker, after the call returned (pinned in
   schedule_test R-4: `src->renders() == 2`). R-5's "nothing of that component
   executes after the call returns" holds for its NODES only. So the retirement
   protects a component from exactly the consumers whose edge is already cut,
   and design §5's order - the exclusion BEFORE the drain - is a precondition
   of the caller, not a nicety: the live arm ran drain -> own -> exclude, and a
   root page in flight at the arm pulled the arriving folder through a slot the
   arm had just taken (live_folder_child_flip under load, `liveOwnedRefusals
   1`, two sightings; shell inv. 104). The same holds for a demand issued
   between the drain and the cut: the drain completes the readahead's demand,
   which invites exactly that re-demand. The scheduler is unchanged; the
   caller cuts first.
   AMENDED BY QBX-477 (2026-12-20): a third consumer the call did not cover -
   a node of ANOTHER component past its first render, whose verify-at-publish
   retry re-renders its deps. Covered now by inv. 17.

11. **shutdown() IS A TEARDOWN, NOT A DRAIN — and the OWNER quiesces before it
   destroys anything the pool can reach.** shutdown() drops all three queues,
   aborts every outstanding demand, and every worker leaves on the next turn of
   its loop WHATEVER STATE THE POOL IS IN; scheduleRevalidation() and
   scheduleAnalysisJob() then refuse, and scheduleRevalidation() refuses
   BEFORE taking its pin (a pin nothing will ever release keeps the app-side
   object alive forever — see revalRemoveRef's deleteLater re-arm). Two ways
   this was wrong at once, both observed as a hung app in ~SProject on
   File -> Open: the worker exit test required all three queues to be empty
   while shutdown() cleared only two of them, so a PAUSED pool with one
   leftover reval job span at 100 % CPU against a wait predicate that was
   already true and join() never returned; and the owner ran the whole
   destruction of its object graph BEFORE the pool's own destructor, handing
   live workers a reval lane full of dangling borrowed pointers. The reval
   lane's entries are borrowed and nothing else's are, which is why this lane
   is the one that must be dropped rather than drained. A dropped job is NOT
   unpinned, for retireObject()'s reason. Note the workers are adopted by Qt
   (the app posts a queued invokeMethod from revalCompleted), so a pointer
   freed under a worker tends to surface as a fault in Qt's per-thread
   teardown, nowhere near the object.

12. **A COMPLETED DEMAND DOES NOT PROMISE A PAGE, and a non-RT consumer reads
    it with the BLOCKING accessor** (QBX-223). Two halves, both of them this
    file's own doing. First, `GraphDemand::wait()` returns when the demand is
    finished, which is not the same as "a current page is in the cache":
    invariant 7's self-stale half publishes a page and re-stales it
    *deliberately before* completing the demand, and invariant 10 completes a
    retired node's demand as `notProduced()`. The engine's own consumer answers
    by RE-DEMANDING the position (AudioEngine's epoch-scoped readahead
    supersession), so a consumer that treats one demand as a guarantee has
    written a race. Second, `twComponent::getPageIfExists()` is the AUDIO
    THREAD's accessor — a try-lock that answers "not right now" whenever
    another thread holds the cache lock, which the audio thread handles by
    outputting silence and trying again next frame. Anything with no next frame
    must use `getPagesInRange()`, as processGraphNode's own self-stale check
    does for exactly this reason. **The two halves fail differently**, which is
    worth knowing before triaging one: the try-lock makes a page that IS there
    look absent, so the symptom is a load-dependent "no frozen page" on a
    correct build — that is what turned CI red on run `40096553722`, with a
    message about channel width — whereas the stale half leaves a page that
    looks present and valid (`invalidatePagesInRange` bumps the epoch and
    marks pages stale IN PLACE; it does NOT clear `validAspects`), so a
    consumer that tests only the aspects MEASURES outdated audio and reports a
    number. `assert-clip-channels` was exposed to both, and run `40096553722`
    was the try-lock half on the evidence of its own counters: that process
    ended `nodesExecuted=72 nodeRetries=0 missPages=0 selfStale=0`, so nothing
    was published from an outdated plan and no bound set missed, while the page
    the reader could not see was there, current and frozen.
    The rule for such a reader — demand, wait, read blocking,
    re-demand bounded, then FAIL NAMING THE WAIT — is implemented once in
    `main/testkit/include/app/testkit/sdemandedpage.h`, with the two fault
    injectors (`contendCacheMs`, `staleAfterDemand`) that make each half
    deterministic; `twComponent::CacheLockForTests` is the test-only seam that
    makes the lock genuinely unavailable instead of merely contended.
13. **THE DEPTH GUARD IS COUNTED, NOT ONLY APPLIED** (proposal 55 M4, T7).
    `expandNode_` refuses a dependency deeper than `kMaxExpandDepth` (64), and
    a refused dependency is a page NOTHING PLANNED: the render still reaches
    it through the legacy pull, so the symptom is not a wrong sample but an
    unplanned, unverified page. Routing (sends, returns, sidechain keys) adds
    whole second paths through other lanes, so `graphStats()` carries
    `depthDrops` (refusals) and `maxDepth` (the deepest expansion; the root is
    depth 0), and `assert-render-policy maxDepthDrops= minPlanDepth=` asserts
    both. Measured in M4: the deepest case in the suite reaches the depth
    recorded in proposal 55 "M4 as built" with no drop.
14. **ONE REVALIDATION IN FLIGHT PER OBJECT** (QBX-470). nextPage is the
    building worker's alone (invariant 1's two-page model), but pins are per
    JOB, so two jobs for one object could run on two workers, take the SAME
    parked nextPage and write it outside every lock -- the first to finish
    published it, the second went on memcpy'ing into the page readers lock,
    and its own swap published a null nextPage. So `processRevalidationJob`
    CLAIMS the object under revalMutex (`IRevalidatable::revalClaim_nolock`)
    before it touches nextPage. A job that finds the object claimed neither
    waits nor computes: it leaves its aspects with the claim and unpins, and
    the holder runs them in further rounds (each on a nextPage of its own,
    each published) before it releases the claim. Deferred aspects are never
    re-queued from inside a job (except on pool exhaustion, invariant 2, whose
    re-queue invariant 16 makes safe against a retirement), because a job
    re-queued there can land after `retireObject()` dropped the object's
    queue. Gate: schedule_test "QBX-470: the second job for a claimed object
    deferred".
16. **A RETIRING OBJECT IS NEVER QUEUED** (QBX-474). `retireObject()` drops
    the object's queued jobs once and then waits for its in-flight job, and
    that job can still re-queue the object on pool exhaustion (invariant 2,
    from CRITICAL SECTION 1 or from a claim holder's deferred round) -- after
    the drop. Such a job outlived the retirement: a borrowed pointer to a
    destroyed object, dequeued later. So `retireObject()` marks the object
    RETIRING under queueLock_ before it drops the queue, and
    `scheduleRevalidation()` refuses a retiring object under the same lock,
    before taking a pin; the mark is cleared, still under the lock, once no
    job is in flight, so a new object at the same address schedules normally.
    The refused aspects are lost on purpose: the object is being destroyed.
    Gate: schedule_test "QBX-474/CS1" and "QBX-474/CS3" (each re-queue site
    held on a gate until `retirementsInProgress()` shows the retirement
    waiting).
17. **A VERIFY-AT-PUBLISH RETRY NEVER RE-RENDERS A RETIRED COMPONENT**
    (QBX-477). The retry (inv. 7) re-renders every dep that has a result
    through the legacy pull, ON THE WORKER, outside any node of the dep's
    component - so neither half of inv. 10 (drop the queued, wait for the
    running) covered it. A node past its first render when a live arm stales
    the member (its exclusion's per-member invalidate) and retires it then
    re-rendered the member's chain into the slot the arm had just taken:
    live_flip_staying_latent under load, `liveOwnedRefusals 1` at Stay's arm
    in 1 run of 20 on main. Every failing run also logged the retry's earlier
    render, `instrument reposition to 196608 (expected 262144)`, between the
    exclusion and the arm. Two halves, both under queueLock_:
    - `retireComponentNodes()` records the retired deps of every OTHER node
      still in flight (`PageNode::retiredDeps`); the retry binds such a dep's
      page AS IT WAS PRODUCED (`graphStats().retiredRefetchSkips`) instead of
      re-requesting it;
    - a retry that already started re-rendering a dep is counted in
      `retryRefetches_`, and the retirement waits for those of its set as it
      waits for the set's running nodes (bounded by one chain render).
    So the retirement either marked the dep before the retry asked, or the
    retry's render is over before the call returns. A node planned AFTER the
    retirement is not marked: after a disarm the frozen path renders the
    component again. Limit: only a dep IN the set is covered; a dep whose
    upstream reaches the set (a folder over an armed child) is covered by the
    caller's exclusion, which cuts that plug first (inv. 10's QBX-451
    amendment). Gates: schedule_test "QBX-477/a" (the retry starts after the
    retirement: the dep is not rendered again) and "QBX-477/b" (the retry is
    re-rendering the dep, held: the retirement does not return until it is
    done); qxa `live_arm_retry_freeze` (`set-arm-interleave mode="retry"`
    holds the root node before its verify across a real arm,
    `CaptureRevalidator::setVerifyHoldForTest`).

How to test: `ctest -R schedule_test` (retireObject and retireComponentNodes lifetime/retirement — including 100
randomized interleavings of a retirement against a running demand — the
dependency-
counting scheduler, and both directions of verify-at-publish self-staleness);
`SMARAGD_LOG_LEVEL=debug` prints the run's `nodesExecuted / nodeRetries /
missPages / selfStale` at shutdown (`assert-render-policy` also prints
`depthDrops / maxDepth`), which is how a scheduler change is shown
not to multiply renders. Also exercised by every project load + edit.

Known debt: revalidationComplete UI signal still TODO (UI re-reads on next
paint); shutdown discards queued jobs (acceptable for background work — and
required, see invariant 11).
