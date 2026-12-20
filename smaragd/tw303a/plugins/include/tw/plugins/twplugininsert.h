#ifndef _TWPLUGININSERT_H_
#define _TWPLUGININSERT_H_

#include "tw/graph/twcomponent.h"
#include "tw/plugins/twplugin.h"
#include "tw/plugins/twpluginslotproc.h"
#include <atomic>
#include <memory>
#include <mutex>
#include <vector>

namespace audio {

class twPlugin;
class twPluginSlotProcessor;

// ONE plugin slot in the audio path: a WIDE component, 1 port in / 1 port out,
// N CHANNELS (proposal 36 B4).
//
// WHAT THIS REPLACED, and why the old shape existed. Until proposal 36 the
// frozen page was one MONO page per component, so N channels had to be N
// parallel component instances — and a stereo-linked plugin, which must see all
// its channels in ONE process() call, could not be expressed by any single one
// of them. ("A component that wrote interleaved stereo into one page produced
// garbage the engine then read as mono.") The slot was therefore split into N
// per-bus TAPS around one out-of-band twPluginSlotProcessor with a private
// all-bus page cache: the first tap to ask rendered every bus by reaching
// SIDEWAYS through its siblings, and the others hit the cache. That sideways
// gather is what plugins/CONTRACT.md invariant 13's deadlock rule was about.
//
// B4 made the page N channels wide, so all of that is gone: one insert, one
// upstream page, one process() call per chunk over every channel, one output
// page. No sibling gather, so no lock-order hazard between taps; no all-bus
// cache, because the component page cache above is now the only cache there is.
// The processor stays as the plugin LIFETIME and STATE holder — see its header.
class twPluginInsert : public twComponent {
public:
    // Kept as the host's declared block size for source compatibility; the
    // authority is twPluginSlotProcessor::kChunkFrames.
    static constexpr length_t kChunkFrames = twPluginSlotProcessor::kChunkFrames;

    // The slot form: share the processor that owns the plugin instance(s).
    twPluginInsert( tw303aEnvironment &env,
                    std::shared_ptr<twPluginSlotProcessor> processor );

    // Convenience/standalone form (tests, and any caller that just wants one
    // plugin on one wire): wraps the plugin in a private processor whose
    // channel count is the plugin's own input count, so a 2->2 plugin gets a
    // coherent stereo pair.
    twPluginInsert( tw303aEnvironment &env, std::unique_ptr<twPlugin> plugin );

    ~twPluginInsert();

    // twComponent interface. ONE PORT each way — the channel dimension lives in
    // the page, not in the patch bay (§4.2 / §7 trap 8: getNOutputs() is the
    // port count and must never be merged with getOutputChannels()) — plus,
    // since proposal 55 M3, an OPTIONAL second input: port 1, the sidechain
    // KEY (kKeyPort). Unwired, it is a null plug that nothing reads, plans or
    // negotiates, so an unkeyed insert is byte for byte what it was. The
    // chain's series wiring is port 0 only and never touches it.
    static constexpr idx_t kKeyPort = 1;
    idx_t getNInputs() const override  { return 2; }
    idx_t getNOutputs() const override { return 1; }

    // §4.2. The width the slot was configured for. This is what makes
    // twComponent::freezePage allocate a page of that width and freezePage_nolock
    // take the wide fork.
    idx_t getOutputChannels() const override;

    length_t calcOutputTo( IOVector& dest, idx_t port ) override;
    void init() override;
    void createOutputLatches() override;
    const char *getInputName( idx_t ) const override { return nullptr; }
    const char *getOutputName( idx_t ) const override { return nullptr; }
    int seekTo( offset_t offset ) override;

    // The authoritative freeze. Only two things happen here that the base class
    // cannot do: the PREVIEW bypass (CONTRACT invariant 6 — a freeze whose
    // sampleRate differs from env.getSRate() is a waveform-envelope render and
    // must not touch the plugin), and then delegation to twComponent::freezePage
    // so the insert inherits the page cache, the epoch stamping, the RT-thread
    // guard, the stale-predecessor fallback and the readiness gate. The actual
    // render lands in renderPageWide() / renderFrames().
    std::shared_ptr<twOutputPage> freezePage(
        offset_t startPos,
        const sample_t *inputData,
        uint64_t inputOffset,
        length_t inputLength,
        int sampleRate,
        std::shared_ptr<twOutputPage> previousPage = nullptr
    ) override;

    // §4.3: fill every channel in one pass, from one upstream page, with one
    // process() sweep. This is the authoritative render at width > 1.
    length_t renderPageWide( twOutputPage &page, length_t frames,
                             const sample_t *input, length_t inputLength ) override;

    // THE NARROW DEGRADATION (§7 trap 18). The base renderFrames() calls
    // calcOutputTo() and the base calcOutputTo() calls renderFrames(), so a
    // component that overrides NEITHER recurses until the stack ends — and a
    // wide component is handed a width-1 page by the mono-scratch and preview
    // paths, which no width fork can widen. At a project width of 1 this IS the
    // authoritative path, and it is the same core as renderPageWide with one
    // channel.
    length_t renderFrames( sample_t *output, length_t length,
                           const sample_t *input, length_t inputLength,
                           idx_t idx ) override;

    // The width-1 PAGE render (proposal 55 M1). The same core as
    // renderFrames(), with the page in hand so a routed slot's side page can
    // be hung on it; with nothing routed it renders exactly what renderFrames()
    // renders.
    length_t renderPageNarrow( twOutputPage &page, length_t frames,
                               const sample_t *input, length_t inputLength ) override;

    // The legacy streaming-pull equivalent: read len frames from the input plug.
    // The plug is snapshotted under a brief lock and the lock RELEASED before
    // the pull — a component's own mutex must never be held across a call into
    // a producer.
    length_t pullInputStreaming( sample_t *dst, length_t len );

    // THE SIDECHAIN KEY (proposal 55 D5, M3). Wires `source`'s output 0 into
    // port 1 and tells the processor the key's width (the source's
    // getOutputChannels()), from which it decides the D4 key mapping once;
    // null unwires it. This is the ONE way to key an insert -- a bare
    // setInput(kKeyPort, ...) wires a plug the processor was never told about
    // and is ignored. Both halves stale the insert's pages (setInput bumps the
    // epoch, and so does the processor). The caller owns the downstream path
    // and re-asserting the key after anything that rebuilds the slot's wiring
    // (proposal 55 M4: the mixer pass).
    void setKeySource( const std::shared_ptr<twComponent> &source );
    bool keyWired() const;

    // Plugin control. Both forward to the shared processor.
    void setBypass( bool bypass );
    bool getBypass() const;
    twPlugin *getPlugin() const;

    const std::shared_ptr<twPluginSlotProcessor> &getProcessor() const { return proc_; }

    // The insert carries no plugin state of its own: the processor owns it and
    // resets it on a position discontinuity. Deliberately NOT plugin_->reset():
    // twComponent::freezePage_nolock calls reset() on every discontinuity, and
    // the processor's own lastEnd_ bookkeeping is what decides whether the DSP
    // may continue.
    virtual void reset() override;

    // THE PLAN NAMES THE EFFECT PRE-ROLL'S INPUT (QBX-400, plugins inv. 14).
    // The base plan -- one dep per input plug at pageStart -- and, for a
    // LATENT effect, the upstream pages covering [P - K, P) in ascending order
    // and AHEAD of the page's own, K from twPluginSlotProcessor::
    // effectPreRollLength(), the formula the render uses. Declared on every
    // page, not only on the ones that will turn out to be discontinuities: the
    // plan cannot know which will, and a contiguous page's predecessor input
    // is a page the previous node already demanded. A zero-latency slot plans
    // exactly the base plan.
    twPagePlan planPage( offset_t pageStart ) override;

    // Proposal 60 §3.1 (M1, QBX-406): own(insert) is the slot's CACHED
    // reported latency -- twPluginSlotProcessor::latencyFrames(), never the
    // plugin. Since M3 (QBX-407) that cache is the SLOT's latency, an
    // instrument's included (a transparent slot reads 0), and it follows real
    // changes on the main thread (D7); a bypass already keeps it (D13), and M4
    // delays the bypass copy by it.
    std::uint32_t ownLatencyFrames() const override;

    // Proposal 60 M4 (QBX-409), M5 (QBX-410). A keyed insert is a SUM of two
    // ports (§3.1): its main input (port 0) and its sidechain key (port 1).
    // The walk aligns them to each other before the plugin sees them (D5):
    //
    //   Lin            = max( path(main), path(key) )   (the key only while
    //                    it is wired and the processor reads it)
    //   mainAlign      = Lin - path(main)
    //   keyAlign       = Lin - path(key)
    //   path(insert)   = own + Lin
    //
    // Each aligned port is an OFFSET READ, as a twMixer input is: the main
    // input from P - mainAlign (and, while bypassed, a further `latency`
    // earlier, D13; the effect pre-roll's window moves with it), the key from
    // P - keyAlign, both over two pages at most, both declared by planPage()
    // (T2). So a ducker ducks the beat it is keyed by, whichever side is late.
    // An unkeyed insert has keyAlign 0 and mainAlign 0 and is M4's insert byte
    // for byte; so is every insert of a project with no latent plugin (inv. 7).
    //
    // Lin (inputLatencyFrames()) is also what the render hands the processor
    // so the parameter lanes are evaluated at P - Lin (D10). The walk remembers
    // the bypass delay it last saw, so a bypassed slot whose cached latency
    // moved is staled with everything downstream of it; a moved Lin or align
    // stales it the same way.
    void latencyInputs( std::vector<std::shared_ptr<twComponent>> &out ) const override;
    LatencyVisit walkLatency( LatencyWalk &walk ) override;
    std::uint32_t inputLatencyFrames() const
    { return inputLatency_.load( std::memory_order_acquire ); }
    std::uint32_t mainAlignFrames() const
    { return mainAlign_.load( std::memory_order_acquire ); }
    std::uint32_t keyAlignFrames() const
    { return keyAlign_.load( std::memory_order_acquire ); }

    virtual void teardown() override;

private:
    // The shared render core, used by both renderPageWide (nCh = page width)
    // and renderFrames (nCh = 1). `outCh` are nCh writable planar buffers of
    // `frames` frames.
    // `aux` (proposal 55 M1): where the processor hands back the side page
    // of a routed slot; null asks for none.
    length_t renderCore_( sample_t **outCh, idx_t nCh, offset_t startPos,
                          length_t frames, bool positional,
                          std::shared_ptr<twOutputPage> *aux = nullptr );

    std::shared_ptr<twPluginSlotProcessor> proc_;

    // The page position renderPageWide()/renderFrames() must render. Their
    // signatures do not carry one for the narrow case, but freezePage_nolock()
    // calls seekTo(page->startPosition) immediately before, INSIDE the
    // component's cursorMutex_ — which is what makes capturing it there safe
    // against a concurrent freeze. Atomic because seekTo() is also reachable
    // from the chain's own seek.
    std::atomic<offset_t> renderPos_{ 0 };

    // Proposal 60 M4: Lin, published by the latency walk; and the bypass delay
    // the walk last saw (see walkLatency()).
    std::atomic<std::uint32_t> inputLatency_{ 0 };
    std::atomic<std::uint32_t> walkedBypassDelay_{ 0 };
    // Proposal 60 M8: the OWN latency the walk last saw. A real change moves
    // this insert's output in time, so its pages and everything after it on
    // the walk are stale -- even when no parameter edit staled them (a
    // plugin's own restart, a preset).
    std::atomic<std::uint32_t> walkedOwn_{ 0 };
    // Proposal 60 M5: the main/key alignment, published by the walk.
    std::atomic<std::uint32_t> mainAlign_{ 0 };
    std::atomic<std::uint32_t> keyAlign_{ 0 };

    // An offset read of one port: `frames` frames of `nCh` channels of the
    // producer on `port` from `from` on (two pages at most), zero where
    // nothing is, written planar into `dst` at `stride`. The D13 bypass copy
    // and an aligned main input (port 0, into gather_), and an aligned key
    // (port 1, into keyGather_).
    void gatherDelayed_( idx_t port, offset_t from, length_t frames, idx_t nCh,
                         sample_t *dst, std::size_t stride );

    // The effect pre-roll's input (QBX-400): port 0's [inPos - preLen,
    // inPos), nCh channels, into preGather_; returns prePtrs_. Called before
    // the page's own read, and again after it when the processor asks for a
    // pre-roll a restart made necessary in between (QBX-476).
    const sample_t *const *gatherPreRoll_( offset_t inPos, length_t preLen, idx_t nCh );

    // The per-channel input gather, zero-padded past the upstream page's valid
    // frames. Sized on demand; touched only from the render, which
    // freezePage_nolock has already serialized on cursorMutex_ (this component
    // has a streaming input, so usesSerialCursor()'s sibling rule applies).
    std::vector<sample_t>         gather_;
    std::size_t                   gatherStride_ = 0;
    std::vector<const sample_t *> inPtrs_;
    // The KEY gather (proposal 55 M3), the same pattern on port 1: one
    // render-sized buffer per key channel, zero-padded past the key page's
    // valid frames. Untouched while the slot is not keyed.
    std::vector<sample_t>         keyGather_;
    std::size_t                   keyGatherStride_ = 0;
    std::vector<const sample_t *> keyPtrs_;
    // The effect pre-roll's input (QBX-400): K frames of every channel of the
    // upstream BEFORE the page, gathered only when the processor asks for it.
    std::vector<sample_t>         preGather_;
    std::vector<const sample_t *> prePtrs_;
};

}  // namespace audio

#endif
