
#ifndef _TW_TRACKMIX_H
#define _TW_TRACKMIX_H

#include <qobject.h>
#include <atomic>
#include <vector>
#include <functional>

#include "tw/graph/twcomponent.h"
#include "tw/events/twautomationcurve.h"
#include "tw/events/twfade.h"

class tw303aEnvironment;

class twView;

// Timeline extent affected by a clip edit ([start, end) in track/absolute
// frames): the union of the clip's pre- and post-edit windows. Returned by
// the clip mutators so the app's invalidation walk (proposal 18 Phase 5)
// can stale only this range on the downstream chain. empty() means the
// edit touched nothing audible.
struct twEditRange {
    // Signed since proposal 23: a range may start before zero (a clip anchored
    // ahead of its data). The "reaches the end of time" sentinel is INT64_MAX,
    // NOT UINT64_MAX — as unsigned that wrapped to -1 and compared BELOW every
    // real position, so an unbounded range degenerated to empty().
    offset_t start = 0;
    offset_t end = 0;
    bool empty() const { return end <= start; }
    void unite(offset_t s, offset_t e) {
        if (e <= s) return;
        if (empty()) { start = s; end = e; return; }
        if (s < start) start = s;
        if (e > end) end = e;
    }
};

// Clip entry: timeline position, stable view wrapper, and state snapshot
struct ClipEntry {
    offset_t     startTime;
    length_t     duration;      // 0 = unbounded
    const void  *key;           // Caller-supplied identity (e.g. the SLink); two
                                // clips of one sample share a component, so the
                                // component pointer can NOT identify a clip
    std::shared_ptr<twView> view;  // Stable wrapper; shared so it outlives any
                                // async preview/freeze job that still references
                                // it after the clip is removed (see teardown)
    std::shared_ptr<twOutputPage> previousPage;  // State snapshot for resumption
    // THE CLIP'S FADE (proposal 43 N5). Default-constructed = no fade, and
    // APPENDED rather than inserted: the entry is aggregate-initialised at
    // addClip, so a field in the middle would silently shift every positional
    // member past it.
    twClipFade   fade;
    bool         muted{ false };   // This entry is not summed into the track.
                                // Mute is a property of the CHANNEL, i.e. of the
                                // parent that sums a child — never of the child's
                                // own output (see setClipMuted).
    // THE PER-CLIP GAIN ENVELOPE (proposal 37 P5, design §4.5 — and the
    // "per-clip gain not modeled" debt mix/CONTRACT.md has carried since
    // proposal 15). A LINEAR amplitude factor in CLIP-RELATIVE frames, applied
    // to the child's page BEFORE it is summed, so it trims, slips and loops
    // with the clip and travels with the WINDOW across placements and takes.
    // Null is the untouched path: no arithmetic, no copy.
    std::shared_ptr<const twAutomationCurve> gainCurve;

    // THE PER-CLIP STATIC VOLUME (per-clip volume/pan proposal). A LINEAR
    // amplitude factor — the clip's own dB trim (SObject::volume_) converted
    // once by STrack::refreshClipGainCurves(), the same funnel that pushes
    // gainCurve. Composed with it as a per-frame PRODUCT, which is exactly
    // what "the two sum in dB" means in linear terms (mix/CONTRACT.md inv. 21
    // makes the identical argument for twGainStage's static scalar against a
    // `self:Volume` curve). 1.0 (0 dB) is the untouched value: together with a
    // null gainCurve it keeps the pre-existing null-curve fast path exact, so
    // an unedited project's render is unchanged byte-for-byte.
    double gainScalar{ 1.0 };

    // THE CLIP'S PAN (proposal 49 D2, M1), in [-1, 1]; 0 is centre and the
    // untouched value. A FOURTH factor in the same per-frame product, but a
    // PER-OUTPUT-CHANNEL one: channel 0 x twPanLaw(pan).l, channel 1 x .r. It
    // applies at a page width of exactly 2 and nowhere else (D1): at any other
    // width the entry is mixed as if pan were 0. Pushed by
    // STrack::refreshClipGainCurves() from the same window as gainScalar.
    // APPENDED, for the aggregate-initialisation reason `fade` gives.
    double pan{ 0.0 };

    // PROPOSAL 60 M4 (QBX-409): the clip sum ALIGNS its clips. `pathFrames` is
    // path(the clip's component) -- a folder lane's chain latency, 0 for every
    // plain clip -- and `alignFrames` the delay this sum adds on it,
    // max over clips of path - pathFrames. Both are published by the latency
    // walk under mutex() and read by the freeze under the same lock. The clip
    // is then read as an OFFSET READ: its component at P - alignFrames, its
    // window [start, end) moved to [start + pathFrames + alignFrames, end +
    // pathFrames + alignFrames) so the window follows the MATERIAL, and its
    // gain envelope and fade evaluated at the material's own clip frame. Both
    // 0 is the pre-M4 read, byte for byte (inv. 7). APPENDED, as `fade` says.
    std::uint32_t pathFrames{ 0 };
    std::uint32_t alignFrames{ 0 };
};

// State snapshot for page boundary continuity
struct TrackInternalState {
    offset_t playOffset;  // Track timeline cursor position at page freeze
};

class twTrackMix
    : public twComponent
{
public:
    twTrackMix( tw303aEnvironment &env );
    ~twTrackMix();

    // Clip management (called by STrack on the UI thread)
    // These are protected by the inherited mutex() from twComponent
    // Clips are identified by an opaque caller-supplied key (STrack passes the
    // SLink) — component pointers are ambiguous because two clips of the same
    // sample resolve to the same shared component until their readers exist.
    // getComponentFn returns the current component for position-independent
    // queries (structure/teardown/live pull); resolveFn (proposal 19 Inv-1)
    // resolves {component, mappedPos} together for the freeze/seek path so the
    // slip mapping and the component can never straddle a lazy reader build
    // (see twView). resolveFn null = identity mapping over getComponentFn.
    // Each mutator range-scopes its own page invalidation (only pages
    // intersecting the affected extent go stale) and RETURNS that extent
    // so the caller can stale the downstream chain the same way.
    // latencySource (proposal 60 M7, D8): the clip plays a reader or a capture,
    // so its view is a latency source (twView::setLatencySource) whatever
    // getComponentFn answers before the reader exists. A folder's child TRACK
    // is not one: its path is real graph latency the clip sum aligns.
    twEditRange insertClip(const void *key, offset_t startTime, length_t duration,
                    std::function<std::shared_ptr<twComponent>()> getComponentFn,
                    std::function<twResolvedClip(offset_t)> resolveFn = nullptr,
                    bool latencySource = false);
    twEditRange removeClip(const void *key);
    twEditRange updateClip(const void *key, offset_t newStartTime, length_t newDuration);

    // Range-scoped invalidation reaches our CLIP ENTRIES, not just our own
    // (always empty) page map. Without this override an external invalidation —
    // STrack::bumpRenderChainEpochRange, i.e. every clip edit, mute, solo or
    // gain change — left each entry's `previousPage` pointing at the page it
    // rendered BEFORE the edit, and that page is handed back to the child as its
    // DSP-state predecessor on the next freeze. twPluginChain has always
    // forwarded invalidation to its inserts; this is the same duty for clips.
    void invalidatePagesInRange(offset_t start, offset_t end) override;

    // Proposal 19 dataflow stage 2 — planner override: the trackmix consumes
    // its clips by DIRECT view->freezePage calls, so its deps are not input
    // plugs but, per clip overlapping the page, the resolveClip()-resolved
    // {component, mappedPos} — captured under mutex() through the SAME
    // single-resolution path (twView::resolve) the render uses, so plan and
    // render cannot disagree (Inv-1 extended to the plan).
    twPagePlan planPage(offset_t pageStart) override;

    // Proposal 60 M4: the clip sum is a SUM (§3.1). Its latency inputs are its
    // clips' components (a folder's lanes, a plain clip's reader); the walk
    // publishes every entry's path and align (see ClipEntry::alignFrames).
    void latencyInputs(std::vector<std::shared_ptr<twComponent>> &out) const override;
    LatencyVisit walkLatency(LatencyWalk &walk) override;
    bool alignLatencyFor(const twComponent *producer, std::uint32_t &align) const override;

    // Mute one summed entry. Mute belongs to the mixer CHANNEL, not to the
    // track: it is enforced where a parent sums a child and never baked into
    // the child's own rendered output. That is what lets an asset window a
    // muted track and still capture its material (SCut::buildCapture_ freezes
    // the track's component directly — nobody is summing it there), and it
    // makes mute agree with solo, which SStdMixer has always enforced
    // parent-side by nulling the muted input plug.
    //
    // A muted entry is skipped in planPage() too, so the scheduler never
    // demands pages that nothing will consume.
    //
    // The top-level mixer nulls its input plug instead (twMixer::calcOutputTo
    // skips null plugs), so this path exists for FOLDER tracks, which sum their
    // lanes here as ordinary clip entries.
    twEditRange setClipMuted(const void *key, bool muted);

    // ONE CLIP'S FADE (proposal 43 N5). Same protocol as setClipGainCurve:
    // swapped under mutex(), read once per page into a local, applied per
    // frame in the clip's OWN domain -- so it trims, slips and loops with the
    // clip, and composes with the gain curve and the static volume as a
    // product of linear factors. Returns the timeline extent the change
    // affects, like the other mutators, so the caller can stale downstream.
    twEditRange setClipFade(const void *key, const twClipFade &fade);

    // Set (or clear) one clip entry's gain envelope, in CLIP-RELATIVE frames.
    // Returns the timeline extent the change affects, exactly like the other
    // mutators, so the caller can stale the downstream chain over it. Passing a
    // null curve restores the untouched path.
    void setClipGainCurve( const void *key,
                           std::shared_ptr<const twAutomationCurve> curve );

    // Set one clip entry's STATIC linear gain scalar (see ClipEntry::
    // gainScalar). 1.0 is the untouched/no-op value. Swapped under mutex()
    // exactly like setClipGainCurve — no invalidation here, the caller
    // (STrack::refreshClipGainCurves(), reached through the same
    // invalidateRenderPathRange walk a volume edit already triggers) owns that.
    void setClipGainScalar( const void *key, double linear );

    // Set one clip entry's PAN (see ClipEntry::pan). 0 is the untouched value.
    // Same protocol as setClipGainScalar: swapped under mutex(), no
    // invalidation here -- the caller owns it.
    void setClipPan( const void *key, double pan );

    // THE PRE-FX FADER IS GONE (proposal 37 P5, design D5). setTrackGain() and
    // trackGainDb_ were forced to 0 dB by P3a and are DELETED here: the fader is
    // twGainStage, between the plugin chain and the rewire. Nothing in this
    // class scales its own output any more, which is what makes the frozen page
    // a track's material rather than its mix level.

    // --- Page width (proposal 36 §4.2 / B4) -------------------------------
    //
    // ONE twTrackMix of width N replaces the N parallel width-1 mixers STrack
    // used to build. The clips are unchanged: a clip resolves to ONE component
    // whose page has ITS OWN width (a mono file freezes width 1, a stereo file
    // width 2), and freezePage_nolock mixes channel twPageClampChannel(child, c)
    // into channel c — §4.4's "mono plays on every channel", which is what the
    // N-mixer arrangement achieved by rendering the same channel-0 page N times.
    //
    // Settable at RUNTIME (a project width change). The width itself is atomic
    // because getOutputChannels() is read from freeze threads; the invalidation
    // that makes old-width pages unreachable is the CALLER's (STrack bumps the
    // whole render chain), for the same reason every other edit's is.
    void setChannels( idx_t n );
    idx_t getOutputChannels() const override
    {
        return (idx_t) channels_.load( std::memory_order_acquire );
    }

public:
    virtual void setBufferSize( length_t ) override;

public:
    virtual bool isSeekable() const override;
    virtual int seekTo( offset_t ) override;
    virtual void createOutputLatches() override;

    virtual idx_t getNInputs() const override;
    virtual idx_t getNOutputs() const override;
    virtual const char *getInputName( idx_t ) const override;
    virtual const char *getOutputName( idx_t ) const override;

    // Phase 3: IOVector-based interface (type-safe, page-backed)
    virtual length_t calcOutputTo( IOVector& dest, idx_t idx ) override;

    // Phase 3: Page-based rendering — freeze track output to pages
    // Enables renderObjectInto replacement and unified page-based pipeline
    virtual std::shared_ptr<twOutputPage> freezePage(
        offset_t startPos,
        const sample_t *inputData,
        uint64_t inputOffset,
        length_t inputLength,
        int sampleRate,
        std::shared_ptr<twOutputPage> previousPage = nullptr
    ) override;

    // Phase 3: Preview rendering using freezePage at lower resolution
    virtual std::shared_ptr<twOutputPage> freezePreviewPage(
        offset_t startPos,
        length_t length,
        int previewSampleRate,
        int fullSampleRate,
        std::shared_ptr<twOutputPage> previousPage = nullptr
    ) override;

protected:

    virtual void reset() override;

    // State snapshot for page boundary continuity
    // Captures/restores playOffset_ to ensure consistent clip positions across pages
    std::any captureInternalState() const override;
    void restoreInternalState(const std::any& state) override;

    // Helpers: capture/restore state without acquiring mutex (caller must hold mutex)
    std::any captureInternalState_nolock() const;
    void restoreInternalState_nolock(const std::any& state);

    // Teardown protocol
    virtual void teardown() override;

private:
    // Helpers: protect clips_ iteration against concurrent modification.
    // These use the inherited mutex() from twComponent base class to avoid
    // introducing a second mutex which could cause deadlock.
    int seekTo_nolock(offset_t newOffset);
    length_t freezePage_nolock(std::shared_ptr<twOutputPage> page, offset_t startPos,
                               length_t length, int sampleRate,
                               std::shared_ptr<twOutputPage> previousPage);

    std::vector<ClipEntry> clips_;            // Timeline entries (sorted by startTime)
    std::atomic<offset_t> playOffset_{ 0 };   // Atomic: protects race between UI seek and audio render
    std::atomic<int> channels_{ 1 };           // see setChannels()
    // Scratch for the per-clip gain envelope. A MEMBER so the mix path
    // allocates nothing once it is warm; guarded by mutex(), which
    // freezePage_nolock's caller already holds.
    std::vector<sample_t> clipGainScratch_;

};

#endif
