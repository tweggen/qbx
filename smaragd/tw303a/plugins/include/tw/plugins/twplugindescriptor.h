#ifndef _TWPLUGINDESCRIPTOR_H_
#define _TWPLUGINDESCRIPTOR_H_

#include "tw/plugins/twplugin.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

class QThread;

namespace audio {

struct twPluginDescriptor {
    std::string   format;             // "tw" (in-house) | "clap" | "vst3" | "au" | "lv2"
    std::string   uid;                // format-stable unique id
    std::string   path;               // module file (empty for linked-in plugins)
    std::string   name, vendor;
    twPluginIoLayout io;
    bool          isInstrument = false;

    // --- proposal 37 P2: what the scanner learned about EVENTS ---------------
    //
    // Derived from a live instance's capabilities() at scan time, exactly like
    // `io` is derived from its ioLayout(): none of it is a descriptor field in
    // any format. They exist so the browser can offer a Kind filter and
    // "Add Instrument" without instantiating every plugin in the list, and so a
    // project that references a plugin this machine does not have still knows
    // the SHAPE it will get (plugins/CONTRACT.md invariant 17).
    bool          acceptsNotes  = false;
    bool          emitsNotes    = false;
    std::uint16_t eventPortsIn  = 0;
    std::uint16_t eventPortsOut = 0;

    // Audio OUTPUT buses. nOutBuses is >= 1 for anything that makes sound; bus
    // 0 is the main bus and its channel count equals io.audioOutputs. The rest
    // are aux outs (proposal 37 §5.4, built in P9).
    std::uint16_t              nOutBuses = 0;
    std::vector<std::uint16_t> outBusChannels;

    // Audio INPUT buses (proposal 55 §3.1, scanner version 3). nInBuses is >= 1
    // for anything with an audio input; bus 0 is the main input and its channel
    // count equals io.audioInputs. The rest are the format's non-main inputs --
    // a sidechain -- which proposal 55 M3 feeds.
    std::uint16_t              nInBuses = 0;
    std::vector<std::uint16_t> inBusChannels;
};

// The in-house format: every plugin LINKED INTO the build rather than found by
// the scanner -- the pass-through, the native 303 and whatever a module above
// hands in through twPluginRegistry::registerBuiltin() (NassauDigital). A
// Nassau plugin shipped as a .clap or .vst3 is NOT built in: it is installed,
// scanned and can be missing, like any other vendor's.
inline constexpr const char *kBuiltinPluginFormat = "tw";

inline bool isBuiltinPluginFormat( const std::string &format )
{
    return format == kBuiltinPluginFormat;
}

// What the scanner learned about ONE module file (proposal 08 M2).
//
// Failed and Timeout are REMEMBERED, not retried: a plugin that crashes or
// hangs the probe would otherwise cost a probe on every launch, and a user with
// one bad module would pay for it forever. rescan( force = true ) is the only
// thing that clears them.
enum class twPluginModuleStatus { Ok = 0, Failed, Timeout };

// One cache record. The identity is path + sizeBytes + mtimeMs +
// scannerVersion: any difference re-probes, an exact match is served from the
// cache without loading the module at all.
struct twPluginModuleRecord {
    std::string          path;
    std::uint64_t        sizeBytes      = 0;
    std::int64_t         mtimeMs        = 0;
    int                  scannerVersion = 0;
    twPluginModuleStatus status         = twPluginModuleStatus::Ok;
    std::vector<twPluginDescriptor> plugins;   // empty unless status == Ok
};

// Progress/summary of a scan. Reported through the twPluginScanProgressFn AND
// readable at any time via twPluginRegistry::scanStats().
struct twPluginScanStats {
    int  modulesFound   = 0;   // module files the search paths yielded
    int  modulesProbed  = 0;   // actually loaded/probed this run
    int  modulesCached  = 0;   // served from the cache (status Ok)
    int  modulesSkipped = 0;   // remembered failed/timeout, not re-probed
    int  modulesFailed  = 0;   // probed this run and failed/timed out
    int  pluginsFound   = 0;   // descriptors now in the registry (incl. built-ins)
    // Of modulesProbed, how many the out-of-process probe judged and how many
    // fell back to probing IN-PROCESS, without crash isolation (QBX-404).
    int  modulesOutOfProcess = 0;
    int  modulesInProcess    = 0;
    bool running        = false;
    std::string currentPath;   // module being probed (empty when idle)
};

// Called during a scan. IMPORTANT: it runs on the SCAN THREAD, not the UI
// thread. An app-side implementation must only touch atomics — surfacing this
// to Qt widgets is done by polling from a main-thread timer, because a Qt
// signal emitted from a worker thread makes Qt adopt it and its TLS cleanup
// deadlocks the teardown join (a recorded, hard-won invariant of this repo).
using twPluginScanProgressFn = std::function<void( const twPluginScanStats & )>;

class twPluginRegistry {
public:
    // Bumped whenever the scanner's output for an unchanged file could differ
    // (new descriptor field, changed I/O derivation, ...). It is part of the
    // cache key, so bumping it invalidates every record — including the
    // remembered failures.
    // 1 -> 2 (proposal 37 P2): the descriptor gained acceptsNotes, emitsNotes,
    // eventPortsIn/Out, nOutBuses and outBusChannels. A v1 record cannot supply
    // them, so every record — including the remembered failures — is
    // invalidated once and re-probed.
    // 2 -> 3 (proposal 55 M1): the descriptor gained nInBuses and
    // inBusChannels, and audioOutBus()/audioInBus() became BUS-indexed (bus 0
    // the main bus wherever the format declared it) rather than port-indexed.
    static constexpr int kScannerVersion = 3;

    twPluginRegistry() = default;
    ~twPluginRegistry();

    twPluginRegistry( const twPluginRegistry & )            = delete;
    twPluginRegistry &operator=( const twPluginRegistry & ) = delete;

    // --- configuration (app-supplied; the registry itself stays dumb) -------

    // Directories searched for module files, recursively. Defaults come from
    // twPluginSearchPaths::defaults(); the app persists the user's edited list.
    void setSearchPaths( std::vector<std::string> dirs );
    std::vector<std::string> searchPaths() const;

    // <configDir>/<cacheFileName()>. Empty disables persistence (the scan then
    // still works, it is just cold on every start).
    void setCachePath( std::string path );

    // The file name the app must give setCachePath(): SCOPED BY SCANNER
    // VERSION, "plugincache.v<kScannerVersion>.json".
    //
    // kScannerVersion is a source constant while the cache is one file per
    // USER, so two builds at different versions used to share it and reject
    // each other's records on EVERY launch -- a permanently cold cache and a
    // full re-probe of every installed plugin in every process, which is what
    // left a scan running long enough to still be in flight at exit. Records
    // from a foreign version were already discarded wholesale on load, so a
    // per-version file loses exactly nothing: each build just keeps its own
    // warm table instead of trampling the other's.
    static std::string cacheFileName();

    // The out-of-process probe executable (smaragd_pluginprobe). Empty, or a
    // path that cannot be started, falls back to probing IN-PROCESS — which is
    // fine for a corrupt file (the loader refuses it) but offers no isolation
    // against a plugin that crashes while being instantiated.
    void setProbeExecutable( std::string path );
    std::string probeExecutable() const;
    void setProbeTimeoutMs( int ms );

    void setScanProgress( twPluginScanProgressFn fn );

    // --- scanning ----------------------------------------------------------

    // Synchronous scan on the CALLING thread. Never call it from the UI thread
    // in the app (it loads code and spawns processes) — that is what
    // rescanAsync() is for. Direct calls are how the headless tests drive it.
    void rescan( bool force = false );

    // Start a scan on a worker QThread. Returns false if one is already
    // running. A QThread (not a raw std::thread) deliberately: the scan uses
    // QProcess and QJson, and a std::thread adopted by Qt deadlocks teardown.
    //
    // It CLEARS any pending stop request before starting: a stop belongs to the
    // scan that was running when it was asked for, never to the next one.
    bool rescanAsync( bool force = false );

    // REQUEST a stop, without joining. Sets the flag the scan reads between
    // modules AND once per 100 ms slice of the probe wait — a stop that lands
    // mid-probe kills the probe child rather than waiting out probeTimeoutMs_,
    // which is the difference between a teardown that costs 100 ms and one that
    // costs 15 s per installed module.
    //
    // Cheap, idempotent and safe from ANY thread, INCLUDING the scan thread
    // itself — which is why it is separate from stopScan(): a scan-progress
    // callback runs on the worker, and calling stopScan() there would self-join
    // and deadlock. Shutdown wants stopScan(); this is the primitive under it.
    void requestStopScan();
    bool stopRequested() const { return stopRequested_.load( std::memory_order_acquire ); }

    bool isScanning() const { return scanning_.load( std::memory_order_acquire ); }

    // Join the scan worker. timeoutMs < 0 waits forever (what the headless
    // tests want, where a scan that never ends IS the failure); a shutdown path
    // must pass a bound, and must pair it with requestStopScan() first — or the
    // bound is just a slower way to wait out a full re-probe.
    //
    // Returns true when the thread was joined and disposed of. False means the
    // wait expired and the worker is STILL RUNNING: the QThread is deliberately
    // neither deleted nor forgotten (deleting a running QThread is undefined,
    // and dropping the pointer would let a later join silently succeed against
    // nothing), so a subsequent join gets another chance at the same thread.
    bool waitForScan( int timeoutMs = -1 );

    // Ask a running scan to stop, then join it — BOUNDED. This is what the
    // app's ORDERLY TEARDOWN calls (SApplication's destructor and main.cpp's
    // smaragdOrderlyShutdown) so the scan thread is gone BEFORE static
    // destruction begins: a --test-case run leaves through std::exit(), where
    // no stack object is destroyed, and a scan thread still alive at that point
    // used to log into an already-destroyed sink (see plan/STATE.md
    // 2026-08-16). Whatever the aborted scan had already probed is still
    // written to the cache, so successive runs converge instead of restarting
    // cold every time. Safe to call when no scan is running, and safe to call
    // twice.
    //
    // The bound is what makes it a guarantee rather than a hope: an unbounded
    // join here is a hang whenever the worker cannot return at all (it is
    // inside a plugin DSO that never comes back, or it has already died on an
    // exception and is wedged in abort()). Returns false, and LOGS loudly, if
    // the bound expires — the sink is immortal (twlog.cc), so this is safe even
    // from the last-resort call in ~twPluginRegistry.
    bool stopScan( int timeoutMs = 5000 );

    twPluginScanStats scanStats() const;

    // --- results -----------------------------------------------------------

    // BY VALUE, deliberately: a worker thread may replace the list at any
    // moment, so handing out a reference into it is a data race.
    std::vector<twPluginDescriptor> plugins() const;

    // Resolve a (format, uid) pair — how a saved project re-finds its plugin.
    bool findByUid( const std::string &format, const std::string &uid,
                    twPluginDescriptor &out ) const;

    // Instantiate a plugin from its descriptor.
    std::unique_ptr<twPlugin> instantiate( const twPluginDescriptor & );

    // --- built-ins from OTHER modules (proposal 56 B2) ----------------------
    //
    // A linked-in instrument that lives in a module which DEPENDS on tw_plugins
    // (tw/sampler's NassauDigital) cannot be named here: the registry would have
    // to include the module that includes it. So such a module hands the
    // registry its descriptor and a factory, by an EXPLICIT CALL from the
    // composition root (SApplication::initPluginRegistry) and from tests —
    // never from a static initializer, which static-library linking may drop
    // and which invariant 1 forbids for discovery.
    //
    // The descriptor is appended after the in-house built-ins on every seed and
    // every rescan, and instantiate() consults these factories BEFORE the format
    // branches, keyed by (format, uid). Registering the same (format, uid) again
    // REPLACES the earlier pair, so a test and the app may both call it. Safe
    // from any thread; never scanned, never cached.
    using BuiltinFactory = std::function<std::unique_ptr<twPlugin>()>;
    void registerBuiltin( const twPluginDescriptor &desc, BuiltinFactory factory );

    // TEST SEAM (QBX-302): make `desc` appear in the list exactly as a finished
    // scan's publish would make it appear -- replace the (format, uid) row in
    // place, else append -- without walking any directory. It is how a .qxa
    // states "the background scan has now found this plugin" for an in-repo
    // fixture that no search path holds. Not a built-in: the next real scan
    // replaces the list and drops it, as it would drop anything uninstalled.
    void publishScannedForTest( const twPluginDescriptor &desc );

private:
    void appendBuiltins_nolock();

    struct ExtraBuiltin {
        twPluginDescriptor desc;
        BuiltinFactory     factory;
    };
    std::vector<ExtraBuiltin>       extraBuiltins_;   // guarded by mutex_

    mutable std::mutex              mutex_;         // guards everything below
    std::vector<twPluginDescriptor> plugins_;
    std::vector<std::string>        searchPaths_;
    std::string                     cachePath_;
    std::string                     probeExe_;
    int                             probeTimeoutMs_ = 15000;
    std::map<std::string, twPluginModuleRecord> cache_;
    bool                            cacheLoaded_ = false;
    twPluginScanStats               stats_;
    twPluginScanProgressFn          progress_;

    std::atomic<bool>               scanning_{ false };
    std::atomic<bool>               stopRequested_{ false };  // set by requestStopScan()
    mutable std::mutex              threadMutex_;   // guards scanThread_ only
    QThread                        *scanThread_ = nullptr;
};

// Factory to get or create the singleton registry.
twPluginRegistry &pluginRegistry();

}  // namespace audio

#endif
