#ifndef _REVALIDATABLE_H_
#define _REVALIDATABLE_H_

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>

class twComponent;
struct CapturePageData;

/**
 * What the CaptureRevalidator's worker threads need from a revalidatable
 * document object, expressed as an engine-owned interface so the engine
 * never includes app headers (modularization proposal 14, Phase 0 /
 * Open Question 2). SObject implements this by thin delegation to its
 * existing members, preserving the historical dispatch exactly.
 *
 * Locking contract (unchanged from the SObject-based implementation):
 * the *_nolock methods require revalMutex() to be held by the caller;
 * revalRecompute*() are called with NO object lock held (they may run for
 * tens of milliseconds) and NO page lock either: the destination page is
 * exclusive to the one worker holding the object's claim (revalClaim_nolock,
 * QBX-470), so nobody else reads or writes it until it is swapped in.
 */
class IRevalidatable {
public:
    virtual ~IRevalidatable() = default;

    // The object's one mutex; guards the page pointers below.
    virtual std::mutex &revalMutex() const = 0;

    // Keep references for objects in queues
    virtual void revalAddRef() = 0;
    virtual void revalRemoveRef() = 0;

    // True if the given aspects are stale on the current page.
    virtual bool revalNeeded_nolock(uint32_t aspects) const = 0;

    // Two-page buffer: the page being built (not yet visible to readers).
    virtual std::shared_ptr<CapturePageData> revalGetNextPage_nolock() const = 0;
    virtual void revalSetNextPage_nolock(std::shared_ptr<CapturePageData> page) = 0;

    // Atomically publish nextPage as currentPage.
    virtual void revalSwapPages_nolock() = 0;

    // The object's DSP root, for freezePreviewPage()-based preview rendering.
    virtual std::shared_ptr<twComponent> revalRootComponent() = 0;

    // Aspect recomputation hooks (virtual dispatch to the concrete object).
    virtual void revalRecomputeMetadata(CapturePageData &page) = 0;
    virtual void revalRecomputeExport(CapturePageData &page) = 0;

    // Called on the worker BEFORE the generic preview render, with no object
    // lock held. Lets the object materialize whatever its preview reads from
    // (e.g. a container cut's offline capture). Return false if the source
    // could not be materialized: the Preview aspect is then NOT marked valid,
    // so the next getCapture() re-schedules and the preview retries instead
    // of staying blank forever.
    virtual bool revalPrepPreview() { return true; }

    // Called on the worker after aspects were recomputed and published, with
    // no locks held. `aspects` holds only the aspects that actually succeeded.
    // Implementations use this to notify the UI thread to repaint (queued).
    virtual void revalCompleted(uint32_t aspects) { (void)aspects; }

    // --- PREVIEW-PREP RETRY BOOKKEEPING (QBX-259) ---------------------------
    //
    // A false from revalPrepPreview() is a DESIGNED outcome and not a failure
    // -- the contract above says so -- so the caller must not report it as
    // one. It was logged at ERROR, which cost twice over:
    //
    //   * the ORDINARY TRANSIENT reported as an error. Measured: it fires on
    //     the FIRST touch of an asset placement of a sub-arrangement, whose
    //     capture is not built yet ("content still loading", SCut's own
    //     comment), and on NONE of twelve warm repeat runs. An ERR line in an
    //     otherwise clean run trains a reader to ignore ERR lines here -- and
    //     the subsystem next door has one that must never be ignored
    //     (SCut::ensureReader's "capture did not converge ... serving it
    //     as-is", QBX-258).
    //   * the case that IS a defect produced THE SAME LINE. An object whose
    //     preview source can never be materialized means a clip permanently
    //     drawn as a grey box, which is the very thing revalPrepPreview()
    //     exists to prevent, and it was indistinguishable from the noise.
    //
    // The two are told apart by COUNTING, which is the idiom SCut already
    // uses for its own capture (captureRebuildAttempts_ / captureStaleReported_
    // in scut.h): silent while it is a retry, once and loudly when it is not.
    // Kept HERE rather than in a map keyed by object pointer in the
    // revalidator, because the lifetime is then the object's own and a retired
    // object cannot leave a stale entry behind to be charged to its successor
    // at the same address.
    static const int kMaxPrepAttempts = 8;

    /** One prep attempt came back false. Returns true EXACTLY ONCE -- on the
     *  attempt that reaches kMaxPrepAttempts -- so a caller logs a stuck
     *  object once and says nothing at all about the ordinary transient. */
    bool notePrepRetry()
    {
        const int n = ++prepAttempts_;
        if (n < kMaxPrepAttempts) return false;
        return !prepStuckReported_.exchange(true);
    }

    /** Prep succeeded: forget the streak, so a later transient is treated as
     *  a transient instead of inheriting the tail of an older streak. The
     *  reset is what makes the counter a STREAK rather than a lifetime total.
     */
    void notePrepConverged()
    {
        prepAttempts_.store(0);
        prepStuckReported_.store(false);
    }

    /** Attempts in the current streak. For tests and triage only. */
    int prepAttempts() const { return prepAttempts_.load(); }

    // --- ONE REVALIDATION IN FLIGHT PER OBJECT (QBX-470) --------------------
    //
    // The two-page model promises that nextPage is EXCLUSIVE to the worker
    // building it ("not yet visible to readers"). The revalidator holds a pin
    // per JOB, though, and nothing stopped two workers dequeuing two jobs for
    // one object: both passed revalNeeded_nolock, both took the SAME parked
    // nextPage, and both wrote it outside every lock. The first to finish
    // published it as currentPage, so the second was then memcpy'ing into the
    // page readers were locking and reading, and its own swap published a
    // NULL nextPage. ThreadSanitizer, qxa.sampler_routing_cycle_link.
    //
    // So a worker CLAIMS the object before it touches nextPage. A job that
    // finds the object claimed does not wait and does not compute: it leaves
    // its aspects here and the claim holder runs them after its own, before it
    // releases the claim (never by re-queueing, which would land a job for an
    // object retireObject() has already drained; the one re-queue left, on
    // page-pool exhaustion, is refused for a retiring object -- invariant 16).
    // Schedule CONTRACT invariant 14. All three are revalMutex()-guarded and
    // only the revalidator calls them.

    /** Claim the object for one worker. False if another worker holds it;
     *  `aspects` are then deferred to that worker. Caller holds revalMutex(). */
    bool revalClaim_nolock(uint32_t aspects)
    {
        if (revalInFlight_) { revalDeferred_ |= aspects; return false; }
        revalInFlight_ = true;
        return true;
    }

    /** The claim holder takes what other jobs left for it (and keeps the
     *  claim). Caller holds revalMutex() and the claim. */
    uint32_t revalTakeDeferred_nolock()
    {
        const uint32_t d = revalDeferred_;
        revalDeferred_ = 0;
        return d;
    }

    /** Release the claim. Caller holds revalMutex(). */
    void revalRelease_nolock() { revalInFlight_ = false; }

    /** For tests: is a worker building this object's nextPage now? */
    bool revalInFlight_nolock() const { return revalInFlight_; }

private:
    bool     revalInFlight_ = false;   // guarded by revalMutex()
    uint32_t revalDeferred_ = 0;       // guarded by revalMutex()

    // Atomic: a preview prep runs outside CS1. (Since QBX-470 only the claim
    // holder dispatches for an object, but these stay atomic so a reader on
    // another thread, a test included, never races the count.)
    std::atomic<int>  prepAttempts_{0};
    std::atomic<bool> prepStuckReported_{false};
};

#endif
