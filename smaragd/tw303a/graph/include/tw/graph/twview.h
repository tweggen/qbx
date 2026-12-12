#ifndef _TW_VIEW_H
#define _TW_VIEW_H

#include "tw/graph/twcomponent.h"
#include <functional>
#include <memory>

class tw303aEnvironment;

/**
 * twView: Stable wrapper component that forwards to a dynamically-obtained component.
 *
 * Purpose: Bridge between twTrackMix (which needs stable component pointers for clips)
 * and SObject hierarchy (where component identity can change, e.g., SCut::getRootComponent).
 *
 * Design: twView holds a callback that returns the current component. This way:
 * - twTrackMix stores stable twView* pointers (no stale pointers)
 * - The callback dynamically gets the current component each time it's needed
 * - Decoupling preserved: tw303a doesn't depend on SObject/SLink
 *
 * Lifecycle: Created by STrack when a clip is added, destroyed when clip is removed.
 * The caller is responsible for keeping the underlying object alive as long as the
 * twView exists.
 */
class twView : public twComponent
{
public:
    // Callback signature: returns the current component to forward to. Used for
    // the position-INDEPENDENT queries (structure, teardown, live pull) that
    // must NOT trigger the clip's lazy reader build.
    using GetComponentFn = std::function<std::shared_ptr<twComponent>()>;
    // Proposal 19 Inv-1: the position-DEPENDENT freeze/seek path resolves the
    // component AND the mapped position together, atomically, from ONE clip
    // snapshot. A plain sample clip's component is a reader over the SOURCE
    // material, so the clip's slip offset (SCut::startOffset, grain-stretched as
    // needed) must be folded in — and it must be folded against the SAME reader
    // the resolver returns, or a concurrent lazy reader build can make the
    // mapping and the component disagree. Only the clip object knows this
    // mapping; the track and this wrapper stay domain-agnostic. Null = identity
    // mapping over getComponentFn's component.
    using ResolveFn = std::function<twResolvedClip(offset_t)>;

    twView(tw303aEnvironment &env, GetComponentFn getComponentFn,
           ResolveFn resolveFn = nullptr);
    virtual ~twView();

    // Forward all rendering/seeking calls to the underlying component
    virtual int seekTo(offset_t offset) override;

    // Phase 3: IOVector-based interface (type-safe, page-backed)
    virtual length_t calcOutputTo(IOVector& dest, idx_t outChannel) override;

    virtual std::shared_ptr<twOutputPage> freezePage(
        offset_t startPos,
        const sample_t *inputData,
        uint64_t inputOffset,
        length_t inputLength,
        int sampleRate,
        std::shared_ptr<twOutputPage> previousPage = nullptr
    ) override;

    virtual std::shared_ptr<twOutputPage> freezePreviewPage(
        offset_t startPos,
        length_t length,
        int previewSampleRate,
        int fullSampleRate,
        std::shared_ptr<twOutputPage> previousPage = nullptr
    ) override;

    virtual idx_t getNInputs() const override;
    virtual idx_t getNOutputs() const override;
    // A view is a forwarder: its page width is the width of whatever it resolves
    // to (proposal 36 §4.2). It allocates no page of its own on the freeze path
    // — freezePage() hands the resolved component's page straight back — so this
    // exists so that a CONSUMER asking "how wide is my producer" through a view
    // gets the truth rather than the default 1.
    virtual idx_t getOutputChannels() const override;
    virtual const char *getInputName(idx_t idx) const override;
    virtual const char *getOutputName(idx_t idx) const override;

    virtual void reset() override;
    virtual void createOutputLatches() override;

    // Teardown protocol
    virtual void teardown() override;

public:
    // Helper: safely get the underlying component with null check
    std::shared_ptr<twComponent> getComponent() const;

    // Proposal 19 Inv-1: resolve {component, mappedPos} together for the
    // freeze/seek path. When no resolver was supplied, fall back to the identity
    // mapping over getComponentFn's component (matches the old null-MapPosFn
    // default). This is the ONE place the component and mapping are read; they
    // can no longer straddle a concurrent lazy reader build. Public since
    // stage 2: the planner (twTrackMix::planPage) captures the SAME resolution
    // the render will use, so plan and render cannot disagree.
    twResolvedClip resolve(offset_t pos) const;

    // Proposal 60 M4: a view is a forwarder, so its path is the path of what
    // it resolves to (the position-independent getComponent(), which builds
    // no reader).
    void latencyInputs(std::vector<std::shared_ptr<twComponent>> &out) const override;

    // Proposal 60 M7 (QBX-412), D8: a view whose clip plays a READER -- a
    // sample, a grain source, or the CAPTURE of a container, which stores
    // aligned pages -- is a latency SOURCE: path 0, no latency inputs. Set by
    // the owner at insertion (twTrackMix::insertClip). Without it the walk
    // asks getComponentFn_, and an SCut whose reader is not built yet answers
    // its CONTENT's root there (the arrangement), so the outer root would align
    // for an inner latency the capture has already removed: compensated twice.
    void setLatencySource(bool source) { latencySource_.store(source, std::memory_order_release); }
    bool isLatencySource() const { return latencySource_.load(std::memory_order_acquire); }

private:
    GetComponentFn getComponentFn_;
    ResolveFn resolveFn_;
    std::atomic<bool> latencySource_{false};
};

#endif
