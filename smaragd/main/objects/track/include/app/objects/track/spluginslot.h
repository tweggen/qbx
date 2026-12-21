#ifndef _SPLUGINSLOT_H_
#define _SPLUGINSLOT_H_

#include "app/model/sobject.h"
#include "tw/events/tweventsource.h"
#include "tw/events/twtempomap.h"
#include "tw/plugins/twplugindescriptor.h"

#include <functional>
#include <memory>
#include "tw/plugins/twpluginslotproc.h"
#include <QPointer>
#include <QString>
#include <QVector>
#include <cstdint>
#include <memory>
#include <vector>

namespace audio {
class twPlugin;
class twPluginInsert;
class twPluginSlotProcessor;
}  // namespace audio

class QTimer;
class SApplication;
class SProjectLoader;
class SPluginChain;
class STrack;

/**
 * A model object wrapping one plugin insert in a track's effect chain.
 * Each slot stores the plugin descriptor, opaque state chunk, and bypass flag.
 *
 * The DSP side of a slot is ONE audio::twPluginInsert component, N channels
 * wide, in front of ONE audio::twPluginSlotProcessor that owns the twPlugin
 * instance(s), the block chunking and the channel-mismatch mapping. See the
 * `pluginInsert`/`processor` members below, and proposal 36 B4.
 *
 * It used to be "one processor plus one twPluginInsert TAP PER BUS, because the
 * engine's one-mono-page-per-component model requires 1-in/1-out components".
 * That was true and load-bearing until proposal 36 B4 gave the frozen page a
 * channel dimension; a plugin now sees all its channels in one process() call
 * from one component, and the tap fan-out, the sideways sibling gather and the
 * processor's all-bus cache retired together. The processor stayed, as the
 * plugin's LIFETIME and STATE holder only (proposal 08 inv. 18 depends on a
 * slot's graph identity being its processor).
 *
 * Since proposal 08 M4 a slot round-trips through the project file: see
 * serializeSelfAttributes() for the schema and instantiateFromDomElement() for
 * the load side. A slot whose plugin is not installed keeps its descriptor and
 * its state chunk VERBATIM and re-serializes them unchanged.
 */
class SPluginSlot : public SObject {
    Q_OBJECT
public:
    SPluginSlot( SProject *project, const audio::twPluginDescriptor &desc );
    virtual ~SPluginSlot();

    // SObject interface
    virtual std::shared_ptr<twComponent> getRootComponent();
    virtual QWidget *getDetailEditWidget( QWidget *parent = nullptr );
    virtual QWidget *getInlineEditWidget( QWidget *parent = nullptr );
    virtual SObjectRenderer *getInlineRenderer();

    virtual int readPreChildrenAttributes( QDomElement &element );
    virtual int serializeSelfAttributes( QTextStream &o );
    // Overridden to emit the <state encoding='base64'> child element (the base
    // class only writes attributes and SLink children).
    virtual int serialize( QTextStream &o );

    static SLink *instantiateFromDomElement( SProjectLoader &projectLoader,
                                             QDomElement &element,
                                             SObject *parent );

    // Resolve a module path the way both the load path and insert-plugin do:
    // absolute as given, relative against the project's sample base dir (the
    // .qxa/.qxp directory) and then the application directory. An unresolvable
    // path is returned unchanged so the registry logs the real failure.
    static QString resolveModulePath( SProject *project, const QString &path );

    // The slot's ONE insert (proposal 36 B4 retired the per-bus taps: a slot is
    // a single component N channels wide). Materializes it on demand.
    std::shared_ptr<audio::twPluginInsert> getInsert() const;

    // Like getInsert(), but NEVER materializes: null if the insert does not
    // already exist. For teardown paths (STrack::onPluginSlotRemoved), which
    // need the identity of what is in the chain and must not instantiate a
    // plugin on the way out.
    std::shared_ptr<audio::twPluginInsert> peekInsert() const;

    // Declare how many CHANNELS this slot processes — the width of the pages
    // its insert is handed. Called by STrack before the insert is wired,
    // because the count is what selects the channel-mismatch mapping. Shrinks
    // as readily as it grows (B4 retired the per-bus instantiation that made a
    // shrink a rewiring problem).
    void setChannelCount( int nChannels );

    const audio::twPluginDescriptor &getDescriptor() const { return descriptor_; }

    // One row per parameter the LIVE plugin declares, in the plugin's own
    // order, in APP types. It exists so a caller that may not include
    // tw/plugins (app/timeline: the automation lane picker and the lane's value
    // scale, tools/check_layering.py) can still ask what this slot's knobs are
    // called and what range they span. Empty for a Missing/Unsupported slot.
    struct ParamRow {
        std::uint32_t id = 0;
        QString       name;
        double        minValue = 0.0;
        double        maxValue = 1.0;
        double        defaultValue = 0.0;
        bool          isStepped = false;
    };
    QVector<ParamRow> paramRows() const;

    /**
     * The plugin's processing latency in frames, as the slot has CACHED it
     * (proposal 21 L5; proposal 60 D7, M3): twPluginSlotProcessor::
     * latencyFrames(), the number the graph reads, never a fresh query of the
     * plugin. It follows the plugin on the main thread -- at every prepare,
     * after a saved state is replayed, and on a REAL change the latency poll
     * finds -- and a re-report of the same value moves nothing. 0 for a
     * Missing / Unsupported slot, and 0 for the many plugins that report
     * nothing.
     *
     * It is here for the same reason `paramRows()` is: the FX strip
     * (app/pluginui) and the transport readout have to show it, and the number
     * belongs to the plugin the slot owns. Since proposal 60 M4 the frozen
     * graph aligns on it (a render and, since M6, playback are compensated),
     * and since M10 the live lane compensates it too, by delaying the backing
     * by the latest live path -- unless constrain is on, when the monitored
     * track is heard late by it. Every mount that shows it says which.
     */
    std::uint32_t reportedLatencyFrames() const;

    // --- runtime latency changes (proposal 60 D7, §3.6, M3) -----------------
    //
    // THE RESTART GUARD LIVES HERE (it was SPluginNativeEditor::handleRestart's
    // until M3). A plugin's request to be looked at again -- CLAP
    // request_restart / clap.latency changed(), VST3 kLatencyChanged, or an
    // open editor's restart report -- buys ONE look at its latency and
    // parameter count, compared with the slot's cache and baseline BEFORE
    // anything happens. Identical means the request carried nothing: logged at
    // debug ("restart with no observable change") and dropped, no
    // invalidation, no rebuild. That is what keeps iPlug2's re-report on every
    // reset from becoming the livelock of plugins inv. 53 / qxa
    // plugin_restart_no_livelock.
    //
    // A REAL LATENCY CHANGE updates the processor's cache (through the format's
    // restart), emits latencyChanged() for the badge, and -- since proposal 60
    // M8 -- RE-ALIGNS at once (realignForLatency_()): the project's path
    // latency is re-published (which stales exactly what moved: this insert
    // and everything after it on the walk, plus every sum whose align moved),
    // a running transport's read-ahead follows under the flip crossfade, and
    // the live plan is republished. A re-report of the same value still does
    // none of it (trap T1). A parameter-COUNT change is the one the editor
    // always acted on and still does: notifyPluginEdited().
    //
    // pollLatency() is the slot's own drain, run by a low-rate main-thread
    // timer for EVERY slot, so a slot with no editor open -- a preset load,
    // automation, a parameter edit -- is seen too. It never blocks: a render
    // holding the processor answers "contended" and the next tick retries.
    // `force` looks even when no plugin asked (the editor's report, which
    // drained its own flag). UI thread.
    void pollLatency( bool force = false );
    // The poll's period. Low-rate on purpose: a latency change is rare, and
    // every tick try-locks each slot's processor.
    static constexpr int kLatencyPollMs = 100;

    // The D7 COUNTERS, cumulative for this slot, for `assert-plugin-latency`:
    //   cached=   the cache now (reportedLatencyFrames())
    //   requests= looks a plugin's request (or an editor's report) bought
    //   rereads=  looks taken (requests plus the post-state re-reads)
    //   changes=  real changes: the cache moved
    //   invalidations= render-path invalidations of this slot, from ANY
    //             cause (invalidateAbove()), so a rebuild added anywhere shows
    //   restarts= format restarts performed (an external CLAP restart request,
    //             honoured; or a real change a look found); echoes raised during
    //             one are never answered, so this is bounded by the requests
    //   realigns= real changes that re-published the path latency (M8); equal
    //             to changes= except for a change found while the slot had no
    //             project
    // Every field ends in "|" and fields are appended, never inserted
    // (assert-* verbs match substrings, so "|changes=1|" is exact).
    QString describeLatency() const;
    quint64 latencyRequests() const { return latRequests_; }
    quint64 latencyChanges() const { return latChanges_; }
    quint64 latencyRestarts() const { return latRestarts_; }
    quint64 invalidationCount() const { return invalidations_; }

    // Reset the plugin's instances as an out-of-order page does (the D7 gate's
    // seam, `plugin-reset-storm`): twPluginSlotProcessor::resetInstances().
    // No-op without a processor. UI thread.
    void resetPluginInstances();

    // The descriptor actually used to instantiate: the registry's own record for
    // (format, uid) when the scan knows it, otherwise the stored one.
    const audio::twPluginDescriptor &getEffectiveDescriptor() const { return effective_; }

    audio::twPluginSlotState getSlotState() const;
    audio::twPluginSlotMode  getSlotMode() const;

    const std::shared_ptr<audio::twPluginSlotProcessor> &getProcessor() const { return proc_; }

    // Re-resolve (format, uid) against the registry and re-instantiate, then
    // re-apply the stored state chunk (proposal 08 M4). This is what a rescan
    // that finally found the plugin needs: the DSP graph is untouched (the taps
    // keep the same processor), only what process() computes changes. Returns
    // true when the slot is Active afterwards. Safe to call on an Active slot —
    // it then just rebuilds from the same descriptor. UI thread only (it
    // reaches twPlugin::prepare()); M5 owns the per-slot "Reload" affordance.
    bool reloadPlugin();

    // QBX-302: reloadPlugin() for a slot that NEEDS it -- one loaded as a
    // Missing placeholder whose (format, uid) the registry now resolves,
    // because a scan finished after the project loaded. Anything else (an
    // Active slot, an Unsupported one, a plugin still not found) is left alone,
    // so a finished scan re-instantiates and re-renders nothing it need not.
    // The saved state chunk is re-applied by reloadPlugin(). Returns true when
    // the slot was re-attached and is Active now. UI thread only.
    bool reattachIfAvailable();

    // THE CHAIN THAT HOLDS THIS SLOT NOW, and its track (QBX-225). Kept by
    // SPluginChain::childEvent (set on link, cleared on unlink), so it follows
    // a move-plugin to another track. The editor windows derive their address
    // from it instead of remembering the track they were opened on: a window
    // that kept the OLD track would aim its next edit at whatever plugin moved
    // into the old index. Null while the slot is in no chain (removed, alive
    // on the undo stack) or in a chain no track owns yet (a load in progress).
    SPluginChain *ownerChain() const;
    void          setOwnerChain( SPluginChain *chain );
    STrack       *ownerTrack() const;
    // The slot's index in ownerChain(), or -1.
    int           indexInChain() const;

    // Bypass control
    void setBypass( bool bypass );
    bool getBypass() const { return bypass_; }

    // Whether this slot's NATIVE EDITOR was open when the project was saved
    // (proposal 33 D2). It travels in the .qxp because "this project opens with
    // the synth's editor up" is a property of the arrangement and means the
    // same thing on any machine; the window's POSITION AND SIZE deliberately do
    // NOT — they live in SSettings, per user, keyed by plugin uid, because a
    // window at x=2400 is off screen on a laptop. Same split, and the same
    // reason, as proposal 37 P7's portable `midiOutPort` name against the
    // machine-local `midi/portId/<name>`.
    //
    // Written by SPluginNativeEditor and by nothing else. It is NOT an action:
    // opening a window is not an edit to the arrangement, and an undo stack
    // that has to be walked past a window-open entry to reach a real edit is
    // worse than a project flag that is not undoable.
    void setEditorOpen( bool open ) { editorOpen_ = open; }
    bool getEditorOpen() const { return editorOpen_; }

    // State persistence. saveState() reads the LIVE plugin only when the slot is
    // Active; for a Missing/Unsupported slot it hands back the stored blob
    // verbatim, which is what keeps a user's settings across opening the project
    // on a machine where the plugin is not installed.
    void saveState( std::vector<std::uint8_t> &state );

    // THE LIVE PARAMETER VALUES OF `src`, written into this slot's instances
    // wherever they differ (QBX-225's copy-plugin, after restoreState()). The
    // state chunk alone is not the plugin's whole present state: a CLAP
    // plugin that is ACTIVE takes a set-plugin-param only at its next
    // process(), so with the transport stopped its state chunk still holds the
    // value from before the edit while getParam() (the host's mirror) already
    // reads the new one -- measured: a gain set to 2.0 and copied before any
    // render came out at 1.0. Since QBX-332 (CLAP) and QBX-335 (VST3, a
    // zero-sample process()) both backends flush their queue inside
    // saveState(), so this is belt and braces wherever the flush can run. It
    // is kept for where it cannot: a VST3 instance not yet prepared (process()
    // is illegal before activation, so its edits wait in the ring) and a VST3
    // plugin that declines the bufferless call. Both slots must be Active
    // and have instances.
    // Returns how many parameters were written; notifyPluginEdited() follows
    // when any were. UI thread.
    std::size_t adoptParamValuesFrom( const SPluginSlot &src );
    void restoreState( const std::vector<std::uint8_t> &state );
    const std::vector<std::uint8_t> &getSavedState() const { return savedState_; }

    // A parameter (or anything else that changes what process() produces) was
    // edited from outside. Stales every cached page of this slot AND the render
    // path above it, without which the edit is inaudible.
    void notifyPluginEdited();

    // The plugin says state it saves changed and no parameter did (CLAP
    // clap_host_state::mark_dirty, VST3 IComponentHandler2::setDirty), drained
    // by an open editor's poll (plugins CONTRACT inv. 69). DEBOUNCED AND
    // COMPARED (QBX-435, convention plugin-state-mark-debounced-and-compared):
    // the mark opens or EXTENDS this slot's window of `debounceMs`
    // (SOpt::PluginStateMarkDebounceMs; 0 = the next event-loop turn); when it
    // closes the plugin's state is fetched (the project save's own path) and
    // hashed ONCE, and notifyPluginEdited() re-freezes this insert and
    // everything above it only if the hash differs from the BASELINE: the
    // state at the slot's last freeze or re-freeze, whatever caused it. So an
    // inaudible mark (the NassauEQ analyzer strip), a burst of marks, or a
    // change undone inside the window re-freezes nothing. Marking the project
    // modified stays the editor's job, immediate (QBX-313). UI thread.
    void notePluginStateMark( int debounceMs );
    // The plugin says its parameter VALUES changed under the host (VST3
    // restartComponent(kParamValuesChanged), CLAP params.rescan(VALUES)),
    // drained by an open editor's poll and never raised by a report answering
    // the host's own activation, reset, restart or state load (QBX-450,
    // plugins CONTRACT inv. 75; the author, 2026-12-19). It takes EXACTLY the
    // route of a state mark - the same window, extended by either, and the
    // same compare against the same baseline - so a no-op report (JUCE's
    // default updateHostDisplay(), Dexed's setup traffic) re-freezes nothing
    // and a preset the plugin loaded is heard. Counted on its own
    // (valueReports=). SINCE QBX-479 a window that held a report and whose
    // compare finds a REAL difference from a valid baseline marks the project
    // modified, with no undo step (SAppContext::markProjectModified(), the
    // state mark's own route), counted as valueMarks=; a compare that finds
    // nothing, or has no baseline to compare with, never does (the author,
    // convention plugin-values-report-marks-modified-on-real-change). The mark
    // comes from the SLOT, at the compare, so it is not lost when the editor
    // closes inside the window. UI thread.
    void notePluginValuesChanged( int debounceMs );
    // The baseline taken when a native editor opens, BEFORE the plugin's GUI
    // exists (the only way a mark can arrive is through an open window, so the
    // state now is the state the pages were frozen from). Skipped while a
    // window of marks is pending: the state then may hold the change that
    // window has yet to compare. UI thread.
    void captureStateBaselineAtOpen();
    // QBX-435's counters, appended to describeLatency(): marks drained,
    // comparisons run (one per closed window), re-freezes they caused.
    quint64 stateMarkCount() const    { return stateMarks_; }
    quint64 stateCompareCount() const { return stateCompares_; }
    quint64 stateRefreezeCount() const { return stateRefreezes_; }
    quint64 valueReportCount() const   { return valueReports_; }
    quint64 valueMarkCount() const     { return valueMarks_; }

    // --- non-parameter state of a live instance (proposal 56 B3, §4.3) -------
    //
    // Both are GENERIC — neither names the sampler — and both exist because a
    // plugin whose state is not a parameter list (NassauDigital's program and
    // samples, handed over through tw/sampler's twSamplerHost) has two ways to
    // be lost: a push through the bare plugin() pointer races the render, and a
    // REBUILD (setChannelCount(), reloadPlugin(), a rescan's setFactory())
    // re-instantiates every instance from the factory and drops whatever was
    // pushed into the old ones.
    //
    // THE INSTANCE INITIALIZER: every instance makeFactory() produces from now
    // on is passed through `init` BEFORE the processor sees it (inside the
    // rebuild, under the processor's mutex), so a fresh instance is BORN
    // CURRENT (proposal 56 invariant 4). Held by the factory through a shared
    // holder, so setting it after the processor exists still reaches the next
    // rebuild. It does NOT touch the instances that already exist: that is
    // applyToInstances(). An empty function clears it. UI thread.
    using InstanceInitializer = std::function<void( audio::twPlugin & )>;
    void setInstanceInitializer( InstanceInitializer init );
    bool hasInstanceInitializer() const { return initHolder_ && *initHolder_; }

    // THE LOCKED MUTATION of the instances that exist now:
    // twPluginSlotProcessor::applyToInstances() — under the processor's mutex,
    // with a param-epoch bump — followed by notifyPluginEdited(), which stales
    // the path above the slot that the processor cannot reach. Materializes
    // nothing: a slot with no processor yet has no instances, returns 0, and
    // gets its state from the initializer when it is built. UI thread.
    std::size_t applyToInstances( const std::function<void( audio::twPlugin & )> &fn );

    // --- the slot's MODEL CHILDREN (proposal 56 B4, Q1) -----------------------
    //
    // A plugin whose state is model data rather than a blob (NassauDigital's
    // program, objects/sampler's SSamplerProgram) keeps that data in an SObject
    // CHILD of its slot, serialized through the slot's SLink-children loop
    // (serialize() below) and attached again on load (instantiateFromDomElement).
    // GENERIC, like the two seams above: the slot never learns what the child is.
    //
    // adoptChild() links `child` under this slot. Every child that arrives --
    // adopted at run time or read back from a file -- is then handed to the
    // CHILD-ADOPTED HOOK, which the SHELL installs (the one module that sees
    // both this slice and the child's): that is where the child is bound to
    // the slot, e.g. given as its instance initializer, without objects/track
    // naming objects/sampler or the reverse (proposal 56 Q-6, answered
    // 2026-10-27). No hook installed = nothing is bound. UI thread.
    SLink *adoptChild( SObject &child );
    using ChildAdoptedHook = std::function<void( SPluginSlot &slot, SObject &child )>;
    static void setChildAdoptedHook( ChildAdoptedHook hook );

    // --- aux routing (proposal 55 D8/D9, M2) ---------------------------------
    //
    // THE SLOT ID: a stable number a return track's <auxSource slot=> names.
    // A slot INDEX would move under reorder-plugin, and the slot OBJECT does
    // not survive remove-plugin + undo (the inverse inserts a NEW slot), so a
    // return names the slot by this number and remove-plugin's inverse carries
    // it back (T5). 0 = never referenced; it is minted by ensureSlotId() when a
    // return first names the slot and written only when non-zero, so a project
    // that never routed an aux bus re-serializes byte-identically (T8).
    //
    // Minted RANDOM (63 bits), not max+1: a counter would hand a new slot the
    // number of a removed one that a return -- alive on the undo stack --
    // still names, and the return would silently re-attach to it (T6).
    quint64 slotId() const { return slotId_; }
    void    setSlotId( quint64 id ) { slotId_ = id; }
    quint64 ensureSlotId();

    // THE ROUTED MASK (55 D7 "the routed mask is state"): bit b = aux bus b
    // reaches a return track. DERIVED, never stored: SStdMixer's pass computes
    // it from the returns that name this slot and hands it down through
    // STrack::applyRoutedAuxMasks(). Kept here so a processor built LATER (a
    // slot still waiting for its width) is born with it. Returns whether the
    // mask changed.
    bool          setRoutedOutBuses( std::uint32_t mask );
    std::uint32_t routedOutBuses() const { return routedMask_; }

    // The plugin's audio OUTPUT buses as the LIVE instance reports them (bus 0
    // the main bus), falling back to the effective descriptor when the slot is
    // not Active. The live answer is preferred because an in-repo fixture
    // inserted by path was never scanned, so its descriptor knows no buses.
    // 0 = unknown. UI thread.
    int auxOutBusCount() const;
    int auxOutBusChannels( int bus ) const;

    // --- the SIDECHAIN (proposal 55 D5/D8, M4) -------------------------------
    //
    // A keyed slot names a KEY LANE and a tap point: `pre` = the lane's chain
    // output (after its inserts, before its fader), `post` = its fader output
    // (47 D3's two points, STrack::sendTapComponent). The default is pre, so
    // pulling the key lane's fader down does not stop the ducking.
    //
    // THE SOURCE IS NAMED BY IDENTITY (D8): a QPointer, so a deleted lane can
    // never be inherited by a later object at the same address (T6), written
    // to the file as `<sidechain source='<objectId>' tap='pre'/>` inside this
    // slot's element, and ONLY WHEN SET, so a project that never keyed a slot
    // re-serializes byte-identically (T8). A source that did not resolve on
    // load keeps the sidechain SET with a null source: the slot stays keyed,
    // fails closed (a silent key) and re-saves as source='0'.
    //
    // The model half only: setting it WIRES NOTHING. The mixer's one pass
    // (SStdMixer::rewireKeys, inside reconnectTracksToMixer) wires port 1 of
    // the insert through STrack::wireSlotKey() -- 47 D4 / 45 T3. Callers that
    // want the pass to run go through STrack::setPluginSlotSidechain().
    bool     hasSidechain() const { return scSet_; }
    SObject *sidechainSource() const { return scSource_.data(); }
    bool     sidechainPreFader() const { return scPre_; }
    void     setSidechain( SObject *source, bool preFader );
    void     clearSidechain();

    // The plugin's SIDECHAIN input bus (its bus 1) as the LIVE instance
    // reports it, falling back to the effective descriptor -- auxOutBusCount's
    // rule. 0 = the plugin has none.
    int sidechainBusChannels() const;

    // THE KEY WIRING, called by STrack::wireSlotKey (the pass) and nowhere
    // else. `component` is the key lane's tap component, or null to unwire.
    // Holds a reference to it while it is wired, so a key lane deleted from
    // the undo stack cannot leave port 1 reading a destroyed producer (47's
    // unwireSendLane lesson, paid for the key). Returns whether the live
    // wiring changed -- and with it this insert's pages (setKeySource stales
    // them), so the caller invalidates the path above the slot.
    bool applyKey( const std::shared_ptr<twComponent> &component );
    /// LIVE: port 1 is wired AND reads `component`.
    bool keyWiredTo( const twComponent *component ) const;
    bool keyWired() const;
    /// "keyChannels=C|busChannels=S|mapping=<name>" from the processor, or "".
    QString describeKey() const;
    /// The last announced key state (STrack::wireSlotKey's once-per-state rule).
    QString &keyAnnounceState() { return scState_; }

    // --- the instrument slot (proposal 37 P3b) ------------------------------
    //
    // A slot is an instrument because its DESCRIPTOR says so, which is what
    // keeps a track looking like an instrument track on a machine where the
    // plugin is not installed (the placeholder reports the declared event shape
    // for the same reason it reports the declared I/O).
    bool isInstrument() const { return descriptor_.isInstrument; }

    // THE FEED. The track hands its twEventSource (its own event clip set
    // merged with the feeds of the children that bubble up, design 3.2.1) to
    // slot 0 when slot 0 is an instrument, and takes it away from every other
    // slot. The processor cannot tell a merge from a plain clip set.
    void setEventSource( std::shared_ptr<const twEventSource> source );
    // The transport half of twProcessContext, from the project's tempo map.
    void setTempoMap( const twTempoMap &map );

    // How long the plugin keeps producing after its last event. 0 when the slot
    // has no processor yet - this NEVER materializes one, because it is read
    // from STrack::getDuration(), which a render thread may call and which must
    // not be able to instantiate a plugin.
    std::uint32_t tailFrames() const;

    // Forget the processor's page continuity (design D4). The P3c run barrier
    // calls this on every instrument slot before a render or a play start: an
    // epoch bump does NOT clear lastEnd_, so a run whose first page starts
    // exactly where the previous one stopped would continue its voices instead
    // of chasing them.
    void forgetContinuity();

    // --- automation (proposal 37 P5, design D5 / §4.5) ----------------------
    //
    // A slot owns its `param:<id>` lanes. Their VALUE domain is the plugin's
    // HOST-FACING one — native for CLAP/AU, normalized [0,1] for VST3 (plugins
    // inv. 26) — i.e. exactly what set-plugin-param writes and getParam()
    // returns, so a lane and a static edit are in the same units by
    // construction.
    virtual void onAutomationChanged( SAutomationLane &lane,
                                      offset_t start, offset_t end ) override;
    virtual void applyAutomationToEngine() override;

signals:
    void bypassChanged( bool );
    // Emitted FIRST in ~SPluginSlot() -- before proc_ (and therefore the live
    // audio::twPlugin instance) or any other member is torn down. Found
    // 2026-08-23 chasing a crash: SPluginNativeEditor / SPluginEffectStrip's
    // generic editor used to connect to the QObject base's own destroyed()
    // signal to close their window when the slot dies, but destroyed() fires
    // from ~QObject(), which -- being the BASE class -- runs strictly AFTER
    // ~SPluginSlot()'s body and every member destructor. By then proc_'s
    // plugin is already gone, and closeEvent() -> twPluginEditor::detach()
    // touches a dangling extension pointer -- SIGSEGV, reproduced with a
    // three-line script (open a native editor, never close it, let the
    // project tear down). This signal is emitted from a place where the slot
    // -- and the plugin behind it -- are still fully alive, so a listener's
    // detach() is operating on a live instance.
    void slotDestroying();
    // The slot was re-instantiated (reloadPlugin()): its state/mode may have
    // changed and any editor showing its parameters is stale. M5 listens.
    void pluginReloaded();
    // A parameter (or a whole state chunk) changed underneath an open editor —
    // emitted by notifyPluginEdited() and restoreState(). SPluginParamEditor
    // re-reads its sliders from the plugin on this, which is what makes UNDO of
    // a set-plugin-param visible in an editor that is already on screen (the
    // action mutates the plugin, not the widget).
    void paramsChanged();
    // "What I produce changed; stale the pages ABOVE me." The owning STrack
    // listens (STrack::onPluginSlotAudioInvalidated).
    //
    // A slot cannot do this itself, and proposal 08 M3 assumed it could.
    // SObject::invalidateRenderPath() walks DOWN from the project root through
    // childLinks() looking for `this` and bumps the render-chain epoch of every
    // container that contains it — but a track's SPluginChain is deliberately
    // NOT an SLink child of the track (STrack's constructor: "we do NOT call
    // setParent(this)"), so the walk never reaches a slot, nothing is found,
    // and NOTHING is invalidated. That is why a bypass toggle and a parameter
    // edit were still inaudible after M3: the slot's own tap pages were staled,
    // the twPluginChain / twTrackMix / mixer pages above them were not, and the
    // render served the audio it had already produced.
    void audioInvalidated();
    // The RANGE-SCOPED twin (proposal 37 P5): an automation edit at `start`
    // stales [start, end) rather than the whole chain. `end` is INT64_MAX for a
    // parameter lane, because a plugin is CLASS 1 — its state at any position
    // depends on everything before it, so an edit at `a` can change every page
    // after it (design F9). The signal exists for the same reason
    // audioInvalidated() does: SPluginChain is deliberately not an SLink child
    // of its track, so SObject::invalidateRenderPathRange() from here is a
    // NO-OP and the slot must ask its track to do the walk.
    void audioInvalidatedRange( qint64 start, qint64 end );

    // The cached latency moved (proposal 60 D7): a REAL change, never a
    // re-report. The FX strip redraws its badge. Nothing else listens in M3.
    void latencyChanged( quint32 frames );

private:
    // Materialize the processor (once) and grow the tap vector to nBuses.
    void ensureChannels( int nChannels ) const;
    // bumpContentEpoch-style invalidation for everything above this slot: emits
    // audioInvalidated() AND calls SObject::invalidateRenderPath(), which is a
    // no-op today but stays correct if the chain is ever linked into the tree.
    void invalidateAbove();
    // (Re-)resolve effective_ from the registry; falls back to descriptor_ with
    // its module path resolved.
    void resolveEffective();
    audio::twPluginSlotProcessor::Factory makeFactory() const;
    // Collect every `param:` lane into the processor's curve map.
    void pushParamCurves();
    // D7: the processor's blocking re-read after a saved state was replayed
    // into the instances, so the cache follows the state (QBX-406's finding:
    // ensureChannels() prepares BEFORE it loads). `why` names the path.
    void rereadLatencyAfterState( const char *why );
    // Account for one look (counters, logs, the signal, the param branch).
    void applyLatencyRead( const audio::twPluginSlotProcessor::LatencyRead &r,
                           bool fromRequest, const char *why );
    // M8: a real change re-aligns (see the class comment above pollLatency()).
    void realignForLatency_();
    // M8: after a host parameter edit, hand the plugin its queued edits and
    // answer what that made it ask, before anything renders with them.
    void settleAfterHostEdit_();
    bool settling_ = false;
    // Hand a newly attached model child to the child-adopted hook.
    void notifyChildAdopted_( SObject &child );

    audio::twPluginDescriptor descriptor_;   // as stored / as given (VERBATIM)
    audio::twPluginDescriptor effective_;    // as resolved against the registry

    std::shared_ptr<audio::twPluginSlotProcessor>  proc_;
    std::shared_ptr<audio::twPluginInsert>        insert_;   // ONE, N channels wide
    int  channels_ = 0;
    bool bypass_ = false;
    bool editorOpen_ = false;
    std::vector<std::uint8_t> savedState_;  // opaque plugin state chunk
    quint64       slotId_     = 0;   // see slotId()
    std::uint32_t routedMask_ = 0;   // see setRoutedOutBuses()
    // The sidechain (proposal 55 M4), see hasSidechain().
    QPointer<SObject>             scSource_;
    bool                          scSet_ = false;
    bool                          scPre_ = true;
    QString                       scState_;   // last announced key state
    QPointer<SObject>             ownerChain_;   // see ownerChain()
    std::shared_ptr<twComponent>  keyHold_;   // see applyKey()
    // The instance initializer, shared with every factory makeFactory() hands
    // out, so a later setInstanceInitializer() reaches the next rebuild.
    std::shared_ptr<InstanceInitializer> initHolder_ =
        std::make_shared<InstanceInitializer>();

    // --- D7 (proposal 60 M3), see pollLatency() ----------------------------
    QTimer      *latencyTimer_   = nullptr;
    // An editor's report that met a busy processor: looked at next tick.
    bool         latencyForce_   = false;
    // The parameter count the guard compares with; -1 until the instances
    // exist (the first look takes it as the baseline and acts on nothing).
    long long    paramCountSeen_ = -1;
    quint64      latRequests_    = 0;
    quint64      latRereads_     = 0;
    quint64      latChanges_     = 0;
    quint64      latRestarts_    = 0;
    quint64      invalidations_  = 0;
    // --- QBX-435: the debounced, compared state mark ------------------------
    // The window (single-shot, restarted by every mark); created on the first.
    QTimer      *markTimer_      = nullptr;
    // The state the frozen pages were made from, as a hash and a size. Valid
    // only while it is known to be: an invalidation with no editor open and no
    // window pending (nothing could mark then) drops it rather than fetching,
    // so a slot whose plugin never marks never pays for a fetch; the next
    // editor open takes it again. A compare with no valid baseline re-freezes.
    bool         baselineValid_  = false;
    quint64      baselineHash_   = 0;
    std::size_t  baselineSize_   = 0;
    quint64      stateMarks_     = 0;
    quint64      stateCompares_  = 0;
    quint64      stateRefreezes_ = 0;
    quint64      valueReports_   = 0;   // QBX-450
    // QBX-479: the open window holds a values report (cleared by its compare),
    // and the project-modified marks such compares raised.
    bool         valueReportPending_ = false;
    quint64      valueMarks_     = 0;
    // Opens or extends the window (both routes).
    void         armStateCompare_( int debounceMs );
    // Fetch the plugin's state (saveState(), as a project save does) and hash
    // it. False when there is no live Active instance. `us` is the wall time
    // of the fetch plus the hash, for the cost log.
    bool         fetchStateHash_( quint64 &hash, std::size_t &size, qint64 &us ) const;
    void         takeStateBaseline_( const char *why );
    // A freeze-changing event (invalidateAbove(), restoreState()): the pages
    // are being made from the state NOW, so the baseline follows it.
    void         baselineAfterRefreeze_( const char *why );
    void         compareStateAfterMark_();
    quint64      latRealigns_    = 0;   // M8, see describeLatency()
};

#endif
