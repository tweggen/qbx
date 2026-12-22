# tw/plugins — CONTRACT

Purpose: the plugin ABI (twPlugin: prepare/process/reset, params, state
blobs), descriptors, the registry, the SCANNER (search paths, on-disk cache,
out-of-process probe), the format backends, and the hosting components
(twPluginChain, twPluginSlotProcessor, twPluginInsert). twPassThrough is the
built-in test plugin (a bit-crusher); twClapPlugin is the CLAP backend
(proposal 08 M1); the scanner is proposal 08 M2; the processor/tap split is
proposal 08 M3; twNullPlugin (createNullPlugin) is the missing-plugin
placeholder of proposal 08 M4; twVst3Plugin is the VST3 backend (proposal 08
M6), which added four files here and changed nothing above the ABI.

Proposal 37 P2 added the EVENT half of the ABI (twpluginevents.h: twEventList,
twEventOut, twProcessContext, twPluginCapabilities, twPluginBusInfo), the
event-aware process() overload, capabilities()/audioOutBus*/tailFrames(), the
CLAP/VST3/AU translation behind them, scanner version 2, and twNativeInstrument
(the in-repo 303, format "tw", uid tw.native.303, registered like
twPassThrough). It changed NOTHING in twPluginSlotProcessor, twPluginInsert or
twPluginChain — the hosting components were reshaped by proposal 36-B4 (below).

Proposal 37 P3b made a MIDI clip audible: twPluginSlotProcessor grew the
GENERATOR modes (a 0-input plugin is no longer Unsupported — invariant 16), the
PASS-THROUGH SUM (invariant 37), an event feed read through a twEventSource*
with a per-page collect and a per-chunk rebase (invariant 38), the MIDI -> ABI
value domain (invariant 39), the reset + chase + pre-roll continuity protocol of
design D4 (invariant 40), forgetContinuity() for the P3c run barrier, an
instrument bypass that keeps feeding events (invariant 41), and the rule that an
instrument is FREEZE-PATH ONLY (invariant 42). twPluginChain and twPluginInsert
are UNCHANGED: the head insert always had one input port, and what P3b did was
write down that the processor — not the chain — decides whether the plugin sees
it.

Shape of a slot (proposal 08 M3, RESHAPED BY PROPOSAL 36 B4). ONE
twPluginInsert per slot: a twComponent with one port in, one port out and N
CHANNELS, which renders every channel of its page in one process() sweep per
chunk. Behind it one twPluginSlotProcessor (plain C++, not a twComponent) owns
the twPlugin instance(s), the bypass flag, the prepare() state, the block
chunking, the channel-mismatch mapping, the position-continuity protocol and —
for an instrument — the track's event feed; plugin LIFETIME and STATE, not graph
machinery. STrack builds ONE twPluginChain per track, N channels wide, holding
one insert per slot in slot order. SLOT 0 MAY BE AN INSTRUMENT (proposal 37 P3b,
design D3): the model decides that (STrack::instrumentSlot(), the descriptor's
isInstrument), the processor merely sees a plugin with no audio input and an
event source, and every other slot is an effect exactly as before.

  Until B4 the page was one MONO channel, so N channels were N parallel
  component instances and a stereo-linked plugin could not be a component at
  all. The slot was then one processor plus N per-bus TAPS plus a private
  (startPos, len, stamp) -> all-bus page cache: the first tap to ask rendered
  every bus by reaching SIDEWAYS through its siblings. That is what invariant
  13 was written about; both the fan-out and the cache are gone.

Public headers: twplugin.h, twpluginevents.h, twplugindescriptor.h,
twpluginsearchpaths.h, twpluginchain.h, twplugininsert.h, twpluginslotproc.h,
twpluginauxtap.h.

Depends on: tw/core, tw/graph, tw/events. Forbidden: app headers,
devices/sinks, tw/mix (design F15). tw/events is a CORE-ONLY leaf outside the
dataflow DAG, so the edge adds no page dependency; it exists because there is
exactly ONE twEvent in this codebase and the ABI quotes it (design §4.1).

Invariants:
1. Plugin discovery is SYMBOL-referenced (the registry calls
   createPassThroughPlugin() / createClapPlugin() directly) — NOT static-init
   self-registration, so static-library linking is safe here. Keep it that
   way, or move the engine to whole-archive linking first.
   PROPOSAL 56 B2 (QBX-250) EXTENDS IT TO BUILT-INS FROM ABOVE: a linked-in
   instrument that lives in a module DEPENDING on tw_plugins (tw/sampler's
   NassauDigital, `tw.native.nassaudigital`) cannot be named here without a
   cycle, so that module hands the registry its descriptor and a factory by an
   EXPLICIT CALL — `twPluginRegistry::registerBuiltin(desc, factory)`, reached
   through `audio::registerNassauDigital(registry)` from the composition root
   (`SApplication::initPluginRegistry`, before the first scan) and from every
   test that wants the instrument. Never from a static initializer. The pair
   is kept in a list of its own: `appendBuiltins_nolock()` appends its
   descriptors after the in-house two on every seed and every rescan, a
   registration into an ALREADY-seeded list replaces or appends its row at
   once, re-registering the same (format, uid) REPLACES rather than
   duplicates, and `instantiate()` consults the factories before the format
   branches — copying the factory out under the registry's mutex and calling it
   outside it (a factory is plugin code). Never scanned, never cached; the
   probe executable needs nothing. Gated by `sampler_test` part A.
2. process() is realtime: no allocation, no locks, no Qt. Everything a render
   needs is sized in prepare(): twPluginInsert's scratch and pointer arrays,
   twClapPlugin's per-port buffers and its event vector. The ONE exception is
   a per-instance non-concurrency lock that a format's flush needs —
   twClapPlugin::guiMutex_ (invariant 49) and twVst3Plugin::processMutex_
   (invariant 22, QBX-335) — taken once per process() call, uncontended unless
   the main thread is flushing that same instance, and never held across
   anything but the plugin's own process().
3. saveState()/loadState() blobs round-trip through project files — versioned
   and tolerant of unknown trailing data. The CLAP backend wraps the plugin's
   opaque chunk in an 8-byte frame ('TWCP', u16 version, u16 reserved); the
   payload after it is the plugin's, so a plugin that grows its own state
   needs no change here. A blob whose version is newer than we understand is
   REFUSED, never guessed at.
4. Format backends stay behind PRIVATE compilation. The clap include
   directory and TW_HAVE_CLAP are PRIVATE to tw_plugins, and the backend's
   header lives in plugins/src/, not plugins/include/. A public
   tw/plugins/*.h whose declarations changed with TW_HAVE_CLAP would give
   tw_plugins and its consumers different views of the same types (ODR/ABI
   skew). Whole translation units are added conditionally in CMake instead —
   the same shape as the ALSA/WASAPI/CoreAudio source lists.
5. The host declares the block size, and honours it. Pages are
   twOutputPage::FRAME_CAPACITY (65536) frames PER CHANNEL, which no real
   plugin accepts in one call. twPluginSlotProcessor::kChunkFrames (4096,
   re-exported as twPluginInsert::kChunkFrames) is what prepare() promises and
   what the processor's render actually hands to process(), advancing through
   the same planar buffers so plugin DSP state carries across chunks exactly as
   it would across callbacks in a live host. Since proposal 36 B4 those buffers
   are the CALLER's — the insert's zero-padded gather of its upstream page, and
   its own output page's channels — so the whole page's worth of per-bus
   scratch the processor used to own is gone.
   AMENDED BY PROPOSAL 37 P3b: a GENERATOR gets ONE SORTED EVENT LIST PER CHUNK
   along with the audio. The processor collects the whole page from its
   twEventSource once (times page-relative), then per chunk takes the slice with
   times in [off, off+n), rebases them to 0..n-1 and clamps anything past the end
   into the last frame — never drops it. The UI's setParam ring is NOT merged
   here: each backend already drains its own ring at offset 0 AHEAD of the host
   events (twClapPlugin::drainEditsIntoEvents then appendHostEvents), so the
   plugin still sees exactly one non-decreasing stream and there is only ever one
   ring. A chase set (invariant 40) is the only thing this host inserts itself,
   at offset 0 of the first chunk of a PRE-ROLL.
6. Preview freezes do not touch the plugin. freezePreviewPage() renders the
   graph at a REDUCED rate (1 kHz) for a waveform envelope; honouring that in
   twPluginInsert would re-prepare() — for CLAP, re-activate and reallocate —
   on every redraw, from a revalidator worker, possibly while playback renders
   the same instance. A freeze whose sampleRate differs from env.getSRate() is
   therefore treated as a preview: the tap forwards its upstream page and never
   reaches the processor. The authoritative path always passes env.getSRate()
   (twComponent::freezePageWithInputs), which is what makes that comparison
   exact rather than a heuristic. The preview page is deliberately NOT entered
   into the component's outputPages_ either -- it is at the wrong rate for any
   other consumer.
   CONSEQUENCE FOR INSTRUMENTS (proposal 37 P3b): an instrument track's AUDIO
   WAVEFORM PREVIEW IS EMPTY, because the tap forwards its upstream page and an
   instrument's upstream is the track mix, which holds no audio clips. That is
   deliberate: the alternative is rendering a synth at 1 kHz from a redraw. The
   MIDI clip's own thumbnail is app-side (design 6.1), and a level envelope can
   later be read from cached PLAYBACK pages by position, which is proposal 34's
   pattern.
7. CLAP parameter edits never call the plugin from the editing thread.
   twClapPlugin::setParam() updates a host-side mirror (what getParam() reads)
   and pushes into a lock-free single-producer ring that process() drains into
   clap_process::in_events as CLAP_EVENT_PARAM_VALUE. When the plugin is not
   active — checked under hostMutex_, which prepare()/deactivate also take —
   setParam() flushes through params->flush() on its own thread instead, which
   CLAP permits only in that state. Ring overflow raises a resync flag and the
   next drain re-sends every parameter from the mirror; parameters are
   last-value-wins, so that is always a correct substitute for a backlog.
   While the plugin IS active the queue waits for the next process(), and with
   the transport stopped none comes — so saveState() FLUSHES IT FIRST
   (QBX-332, twClapPlugin::flushQueuedEdits()): params->flush() under
   hostMutex_ then guiMutex_, the lock taken blocking because a chunk read
   without the flush is the pre-edit value, which save-project wrote to the
   file and remove-plugin's inverse restored. Invariant 49 is what makes that
   flush legal on an active plugin. Gate: qxa.plugin_param_unrendered_state.
   The VST3 backend has the same flush, as a zero-sample process() under its
   own processMutex_ (invariant 22, QBX-335).
8. The registry is thread-safe and its results are handed out BY VALUE.
   plugins() and scanStats() return copies under a mutex because a scan runs on
   a worker thread and REPLACES the descriptor list wholesale; a const& into
   plugins_ was a data race the moment M2 landed. rescan() itself never holds
   that mutex while probing — it snapshots the configuration, works on locals,
   and swaps the result in at the end — so the UI stays answerable during a scan.
9. The scan cache remembers FAILURES, and only rescan( force ) clears them.
   A module is re-probed only when path + sizeBytes + mtimeMs + scannerVersion
   differ; a status of failed or timeout is a cache HIT that yields no plugin.
   Otherwise one crashing or hanging plugin costs a probe (or a timeout) on
   every launch, forever. kScannerVersion is part of the key, so any change to
   what the scanner derives invalidates every record including the failures.
   The cache is <configDir>/plugincache.v<kScannerVersion>.json (the app asks
   twPluginRegistry::cacheFileName() for that spelling), NOT twSidecarStore:
   that store keys on a content hash of audio PCM and caps itself with an LRU,
   which would silently evict the plugin table. The version is in the FILE NAME
   as well as in every record because the config dir is shared by every build
   this user runs: one file meant a build at version N and a build at version
   N+1 rejected each other's records on every launch, leaving both permanently
   cold and re-probing every installed plugin in every process.
10. Crash isolation is the probe EXECUTABLE, and the app supplies its path.
   setProbeExecutable() is what turns "load foreign code in our address space"
   into "load it in a child process we can bury". The registry does not go
   looking for it — the app knows where it is, and a registry that cannot find
   its own probe would be untestable headlessly. When no probe is configured,
   or it cannot be STARTED (as opposed to failing on a plugin), the scan falls
   back in-process and logs a warning: still correct for a corrupt file, but
   with no protection against a plugin that crashes while being instantiated.
   (The app's own "no plugin probe executable" warning is logged inside
   SApplication's constructor; since QBX-405 it reaches the console and the
   log file like any other line, see tw/core CONTRACT.)
   The app looks for it beside its own executable (applicationDirPath()) on
   every platform, and every INSTALLED build ships it there (QBX-404, convention
   ship-plugin-probe-on-every-platform): inside the .app, in lib/smaragd/ beside
   the binary for qbx's Linux ci/install.sh, beside smaragd.exe for the Windows
   install and nassau-suite's installer. Which path judged each module is
   reported, not inferred: the per-module `[scan] '<path>': N plugin(s)
   (out-of-process|in-process)` line, and twPluginScanStats::modulesOutOfProcess
   / modulesInProcess (they sum to modulesProbed), which the app logs with
   probeExecutable() once a scan is over (`[app] plugin scan finished: ...`).
   ctest `install.ships_plugin_probe` (Linux) reads that summary line from an
   app installed by ci/install.sh.
   The probe reads its module path as UTF-8 on every platform (QBX-403). On
   Windows the narrow argv of main() is the ANSI code page, so a module under
   C:\Users\Jörg\ or a CJK folder failed its probe -- and, since a failed record
   is sticky, never appeared in a scan -- although the in-process loaders open
   it. `plugin_probe.cc` therefore takes its arguments from twUtf8Args()
   (tw/core/twutf8args.h: GetCommandLineW + CommandLineToArgvW, each argument
   converted to UTF-8), never from argv, and echoes the path with
   QString::fromUtf8, never fromLocal8Bit. The registry side needs nothing:
   QProcess hands its QString arguments to CreateProcessW as UTF-16. Gated by
   `plugins_scan_test` "the probe under a non-ASCII directory": a CLAP and a
   flat VST3 under qbx403_ä_日本 through the registry's out-of-process scan, and
   the probe run directly, echoing its path. A real check of the Windows branch
   only where it runs on Windows; on Linux and macOS it holds the rest of the
   channel.
11. twClapModule::open() must not destroy a failed module under the intern
   mutex. ~twClapModule takes that same non-recursive mutex to un-intern
   itself, so releasing the half-built module inside the critical section
   self-deadlocks. Only the failure path reaches it, which is why it survived
   M1 untouched — the M2 scanner is the first code that deliberately hands the
   loader files which are not plugins.
12. A scan NEVER puts a dialog on screen. Windows answers a truncated or
   wrong-architecture DLL with a MODAL "Bad Image" box (0xc000012f) from inside
   LoadLibrary, and a crash inside clap_entry->init with the Windows Error
   Reporting box — both from a process nobody is looking at, and both blocking
   until someone clicks OK (in the probe, until the registry's timeout kills
   it). twClapModule::load() therefore wraps LoadLibraryExW in
   SetThreadErrorMode( SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX ) —
   per-thread, so a background scan cannot disturb the host app's error mode —
   and both probe executables call SetErrorMode( … | SEM_NOGPFAULTERRORBOX )
   process-wide in main(), since a probe process exists only to load one module
   and is EXPECTED to die on bad input. Observed, not theoretical: the M2
   verification pass raised three of these boxes on the user's desktop.

13. AN INSERT NEVER HOLDS ITS OWN COMPONENT MUTEX ACROSS A CALL INTO A
   PRODUCER. The rule survives proposal 36 B4; the deadlock it was written for
   does not. Before B4 the first TAP to ask rendered every bus while holding
   the PROCESSOR mutex and gathered the other buses SIDEWAYS through its
   sibling taps, so a tap holding its own mutex() across pageFor() -- or
   keeping it while calling into a producer -- made bus 0 (processor mutex
   held, wanting bus 1's mutex) deadlock against bus 1 (own mutex held, wanting
   the processor mutex). One wide insert has no siblings to gather from, so
   that cycle cannot form. What remains, and is why the rule stays: a
   component's own mutex held across an upstream freeze is a lock-order
   inversion against any concurrent edit, and twComponent::fetchInputPage
   (§4.4 rule 2, the seam the insert reads its upstream page through) is
   written to snapshot the plug under a brief lock and RELEASE it before
   pulling. Lock order is always downstream slot -> upstream slot, which is
   acyclic because the chain is.
   The concurrency gate in plugins_test moved with the hazard: it now freezes
   ONE slot at TWO DIFFERENT POSITIONS from two threads -- 120 rounds, forced
   re-render each round, 60-second watchdog that aborts loudly rather than
   hanging the suite -- which is the race that still exists (two drivers
   demanding different pages of the same component, the "coherent page
   displaced by a whole page" class).
14. AN INSERT INHERITS THE BASE planPage(), AND ITS PLAN IS NOW COMPLETE.
   The base gives it exactly one grid-aligned dep -- its single input plug's
   producer -- which is what the scheduler binds, and since proposal 36 B4 that
   is ALL the render consumes: one upstream page, every channel. Before B4 the
   plan was deliberately incomplete (each tap planned its own bus and the
   OTHER buses were gathered inside the render, recorded as plan misses that
   fell back to the legacy pull -- correct, just not pre-scheduled). An insert
   overrides planPage() for ONE thing only (QBX-400): a LATENT effect's
   pre-roll (inv. 40) reads its upstream's [P - K, P), so the insert plans
   those upstream pages too, ascending and AHEAD of the page's own dep, with
   K from twPluginSlotProcessor::effectPreRollLength() -- the formula the
   render uses, so plan and render cannot disagree. They are planned on every
   page, not only on the discontinuous ones, because the plan cannot know
   which those will be; a zero-latency slot plans exactly the base plan. Left
   out, every pre-roll is a plan miss (`qxa.effect_latency_preroll` asserts
   `maxMissPages="0"`). Reads go through the §4.4 seams --
   fetchInputPage() in the render, requestPage() where a whole page is wanted
   -- never raw freezePage(), so two drivers demanding the same producer page
   still collapse to one render (proposal 19 Phase 2a).
   THE CHAIN, BY CONTRAST, OVERRIDES planPage() (fix/stateful-insert-retry):
   its plan names what its freezePage() consumes — the LAST insert's page when
   it holds inserts, its input producer's when it holds none. On the inherited
   base plan it named its input in both cases, so with inserts every chain
   node recorded misses, was retried, and the retry re-rendered page P through
   processors already at P+65536: a plugin reset on every page. Each insert is
   now a scheduler node of its own, which is why the app's live-ownership
   retirement (SLiveMonitor) must name the chain's inserts too.
15. Anything that changes what process() would produce must stale the insert's
   pages. twPluginSlotProcessor::bumpParamEpoch() does it (bypass, state-chunk
   changes and -- since proposal 37 P5 -- AUTOMATION CURVES route through it).
   THE EPOCH IS THE HASH (design D5): setParamCurves() bumps automationEpoch_
   AND calls bumpParamEpoch_nolock(), so the curve enters the insert's page
   STAMP by way of its content epoch. Post-B4 that is the whole of it -- the
   processor caches nothing, so the component page cache above the insert is the
   only cache there is, and automationEpoch_ is the monotonic counter that says
   which generation of curves a page was frozen against. Before proposal 36 B4 there were TWO
   caches to move -- the processor's all-bus page cache and the taps'
   twComponent page caches -- and the processor's key had to be paramEpoch_
   plus the SUM of every tap's contentEpochNow() so that an UPSTREAM edit missed
   it too. With one insert there are no siblings to dedup for, the processor
   caches nothing, and the component page cache above it is the only cache
   there is. The app still owns the
   downstream path — and proposal 08 M5 found that it was NOT actually doing it:
   SObject::invalidateRenderPath() called from an SPluginSlot is a no-op, because
   it walks DOWN from the project root through childLinks() looking for `this`
   and an SPluginChain is deliberately not an SLink child of its track. So a
   bypass or parameter edit staled both caches here and still rendered
   byte-identical audio, because the twPluginChain / twTrackMix / mixer pages
   above the taps were untouched. The app side now routes it through
   SPluginSlot::audioInvalidated() -> STrack::onPluginSlotAudioInvalidated() ->
   invalidateRenderPath() on the TRACK (main/pluginui/CONTRACT.md invariant 6,
   gated by qxa.plugin_bypass_and_param).
15a. THE LOCKED MUTATION (proposal 56 B3, QBX-250).
   `twPluginSlotProcessor::applyToInstances(fn)` calls `fn` on EVERY live
   instance (dual-mono has N) while holding `mutex_` — the mutex `render()`
   holds for its whole call — and then calls `bumpParamEpoch_nolock()`, all
   under that one lock. So whatever `fn` installs lands BETWEEN two `process()`
   calls, never inside one, on the frozen path and on the live pump alike; a
   plugin may read what was installed from `process()` with no lock of its own;
   and a render that starts after the call sees both the new state and a moved
   content epoch, so it can neither serve a page frozen before the install nor
   freeze one against half of it. It is the ONLY legal way to mutate a plugin's
   non-parameter state from outside — `plugin()`/`plugins()` hand out bare
   pointers that are NOT under the lock — and its first user is NassauDigital's
   `twSamplerHost` (tw/sampler/CONTRACT.md). `fn` runs on the calling thread
   under the processor's mutex: it must not call back into the processor and
   should only INSTALL what was built beforehand. A Missing slot's placeholder
   is an instance too; `fn` decides by capability. The caller still owns the
   path above the slot (`SPluginSlot::applyToInstances()` does both halves,
   main/objects/track/CONTRACT.md). Gated by `sampler_test` part D (the
   insert's content epoch moves; the install is read by `process()`) and part F
   (300 renders of one page while another thread swaps the sample through it:
   every page is exactly the A golden or exactly the B golden, measured 126 A /
   174 B / 0 torn on the dev box).
16. The channel-mismatch mapping is derived ONCE, from the plugin's OWN
   reported layout, and never guessed per page. setChannelCount() instantiates
   one plugin first and reads ioLayout() from it, because a descriptor from a
   stale project file or an out-of-date scan cache may disagree. N->N is Direct
   (one instance); 1->1 on N channels is DualMono (N instances -- which is why
   the processor takes an instantiation FACTORY, not one instance); 2->2 on one
   channel is MonoFold (feed both inputs, average the outputs); anything else is
   Unsupported -- the slot loads TRANSPARENT and logs ONCE per slot, never once
   per page.
   PROPOSAL 37 P3b ADDED THE GENERATOR ROWS. A 0-input plugin used to fall
   straight through to Unsupported, which is why an instrument was inaudible
   rather than merely unsupported. On a C-channel page:

     0 -> C            DirectGen    one instance, channel for channel
     0 -> 1  (C > 1)   MonoSpread   the one voice on every channel (centre-panned
                                    until clips carry a pan and the sink is wide)
     0 -> 2  (C == 1)  GenFold      average the pair down
     0 -> M  (M > C)   WideGen      outs 0..C-1 to the page; the surplus into the
                                    slot's own buffer, which is where design 5.4's
                                    aux taps will read it (P9)
     0 -> M  (1 < M < C)            no defined spread: Unsupported, as before

   The row is chosen from the INSTANCE's ioLayout() like every other row, so a
   descriptor that lies about being an instrument changes nothing about the DSP.
   GATED PER CHANNEL, FROM A RENDERED FILE, SINCE 2026-08-17
   (qxa.instrument_stereo_render): DirectGen (tw.test.clap.sine on channels=2,
   with its new default-OFF `Stereo Skew` param on, so channel 1 is at half
   channel 0 and the two are provably not a duplicate), GenFold (the same
   instrument on channels=1 -- 0.75x, which is what says the PAIR was averaged
   rather than output 0 taken), the REFUSED row (the same on channels=6 ->
   Transparent + Unsupported, silent, in a genuinely six-channel file) and
   MonoSpread (tw.native.303, one output, both channels EQUAL -- the case
   asserts that with an expectReject, because equal channels are the right
   answer for a centre-panned mono voice). WideGen is NOT reachable from a
   script: it needs an instrument with at least three MAIN outputs and no
   in-repo fixture has one (GenFold is tested first, so a 2-out instrument on a
   mono page can never take it), so it stays gated only by
   test_plugin_insert.cc's synthetic 0-in/4-out plugin.
   PROPOSAL 36 B4 CHANGED THE NUMBER, NOT THE POLICY: it is the PAGE WIDTH the
   insert is handed (the project's channels=), not the count of parallel mono
   components a track was built from. One consequence is audible and is the only
   one in the milestone: a channels='1' project running a 2-in/2-out plugin now
   folds it, where before B4 the project's width reached no track at all and
   every track ran two buses of which the master discarded one. setChannelCount()
   also SHRINKS now -- nothing is created or destroyed by a width change -- so
   re-deriving on a 6 -> 2 undo is ordinary. twPluginSlotState { Active, Missing, Unsupported } is declared with
   all three values from M3 so that M4 adds persistence to an existing type; M3
   itself produces Active, Unsupported, and Missing when instantiation fails.
17. A SLOT WITH NO PLUGIN STILL HAS ITS DESCRIPTOR'S GRAPH SHAPE (M4). When the
   factory produces nothing, rebuild_nolock() substitutes
   createNullPlugin( declaredIo_ ) instead of leaving instances_ empty, so the
   channel mapping, the instance count and the prepare() bookkeeping are the ones
   the real plugin will get once it is installed — installing it later changes
   only what process() computes, never the wiring. The slot reports Missing, and
   Missing WINS over Unsupported (a substituted placeholder's layout is whatever
   a possibly-stale project file claimed, so "the plugin is not here" is both the
   cause and the actionable report). Two consequences: a PARTIAL dual-mono chain
   is no longer reachable (the old path cleared every instance and silenced whole
   buses), and the placeholder's own state chunk is EMPTY — so nothing may read
   state from a non-Active slot. SPluginSlot::saveState() enforces that; reading
   it would overwrite the absent plugin's settings with nothing, i.e. a user
   would lose their patch by opening the project on a machine without the plugin
   and saving it.
18. RE-RESOLUTION IS setFactory(), NOT A NEW PROCESSOR (M4). A slot's identity in
   the graph IS its twPluginSlotProcessor: the insert holds it by shared_ptr and
   the twPluginChain holds the insert. So a rescan that finally found the plugin
   hands the SAME processor a new factory, which re-runs exactly what
   setChannelCount() derives and stales the insert's pages through
   bumpParamEpoch_nolock(). Swapping the processor instead would mean re-wiring
   the chain, from the UI, for what is not a structural change. This invariant
   is also the reason proposal 36 B4 did NOT fold the processor into the insert
   when it retired the tap split: a plugin's lifetime has to outlive any
   particular component. The caller re-applies its
   stored state chunk afterwards (SPluginSlot::reloadPlugin).

19b. AN INSERT IS N CHANNELS WIDE AND MUST KEEP A NARROW renderFrames()
   (proposal 36 B4, §7 trap 18). twComponent's base renderFrames() calls
   calcOutputTo() and its base calcOutputTo() calls renderFrames(), so a
   component that overrides NEITHER recurses until the stack ends -- and a wide
   component IS handed a width-1 page, by the mono-scratch path and by the
   preview path, which no width fork can widen. renderPageWide() and
   renderFrames() therefore share one core with nCh = page.channels() and
   nCh = 1 respectively. The insert also allocates its own pages in freezePage()
   (the ZOMBIE and preview branches), which BYPASSES the width wiring in
   twComponent::freezePage -- both must pass getOutputChannels() explicitly,
   because the render fork is on the width of the PAGE and a declared-N
   component handing itself a width-1 page renders channel 0 and publishes it
   with no refusal at all.

19. EVERY CONSUMER OWNS ITS OWN twLatchOutput; PLUGS ARE NEVER SHARED. A
   twLatchOutput lives in its producing latch's outputList, and
   twComponent::setInput() disconnects by calling twLatch::deleteOutput() on the
   plug it is replacing. So two components pointed at ONE plug are a trap: the
   first to disconnect unregisters it for both, and because a consumer's
   shared_ptr keeps the object alive the pointer still looks valid — but
   sharedOutput() can no longer vend it, so the next setInput() leaves the input
   NULL and that branch of the graph goes SILENT with nothing logged.
   twPluginChain::rebuildWiring therefore gives the head tap its own
   addOutput() from the producing latch rather than handing over the chain's own
   pInputPlugs_ entry. Removing the head insert used to take the whole chain's
   input with it — a full-silence track, not a wrong level. Gated by
   plugin_order_divergence.qxa, part 3.

20. MODEL SLOT ORDER AND plugins_ ORDER ARE TWO VECTORS, AND EVERY STRUCTURAL
   CHANGE MUST REACH BOTH. A model index is not a plugins_ position; they agree
   only because each of insert / remove / reorder maintains it. Removal is by
   IDENTITY (removePlugin(shared_ptr), never the index overload from the model
   layer), reorder makes the same move in plugins_ (reorderPlugin, not a bare
   rebuildWiring, which re-wires the order it already has), and any path that
   moves a link must go through SPluginChain::reorderSlot so the DSP is told —
   SInsertPluginAction's landing-index move included. When they drifted,
   remove-plugin erased a DIFFERENT insert than the model dropped, silently.
   Gated by plugin_order_divergence.qxa, parts 1 and 2.

21. ON macOS A `.clap` IS EITHER A BUNDLE DIRECTORY OR A FLAT DYLIB, AND THE
   LOADER AND SCANNER MUST AGREE (M7). twClapModule::load() stats the path: a
   regular file is dlopened as-is; a directory resolves the inner binary from
   Contents/MacOS, PREFERRING the bundle base name but falling back to the sole
   regular file there — i.e. CFBundleExecutable without linking CoreFoundation,
   so a bundle whose inner name differs from the bundle base still loads.
   twPluginSearchPaths::bundleBinary() carries the SAME fallback, so the scanner
   discovers exactly what the loader can open; when they disagreed the fixture
   (a flat MODULE dylib named *.clap) loaded in the scanner but not the loader,
   and every macOS plugin test failed. entry_->init() still receives the
   ORIGINAL bundle path, per the CLAP contract, not the resolved inner binary.
   The app also needs com.apple.security.cs.disable-library-validation in its
   entitlements to dlopen an unsigned third-party plug-in under the ad-hoc
   signature — and that plist must stay comment-free (codesign's AMFI parser
   rejects XML comments).

22. THE ONLY ROUTE FROM A VST3 PARAMETER EDIT TO THE DSP IS
   ProcessData::inputParameterChanges (M6). IEditController::setParamNormalized
   updates the CONTROLLER and nothing else — it never reaches IAudioProcessor.
   A host that stops there has a parameter UI that moves and audio that does
   not, which is the single most common VST3 host bug. twVst3Plugin::setParam()
   therefore mirrors the value (what getParam() reads), pushes into the same
   lock-free single-producer ring the CLAP backend uses, and lets process()
   drain it into a pre-sized twVst3ParamChanges; the setParamNormalized call it
   ALSO makes is decoration so a native editor agrees, not the path. Ring
   overflow raises the same resync flag. tests/twtestvst3.cpp deliberately
   IGNORES setParamNormalized, so a regression here fails a level assertion in
   plugins_test rather than going unnoticed.

   Because the ring is the only route, a value set with the transport stopped
   lives ONLY in the ring until the next process(), and IComponent::getState
   reads the processor — so saveState() FLUSHES THE RING FIRST (QBX-335, the
   VST3 half of invariant 7's QBX-332 note): twVst3Plugin::flushQueuedEdits()
   calls process() with numSamples = 0, numInputs = numOutputs = 0, no buffers
   and the queued points in inputParameterChanges — VST3's documented
   parameter-only call. Without it save-project wrote the pre-edit value and
   remove-plugin's inverse restored it (measured: gain 0.5 set, removed,
   undone -> back at 1.0). The rules it keeps:
   - NON-CONCURRENCY. VST3 forbids two process() calls at once, and the flush
     runs on the main thread while a freeze worker may be rendering. Every
     process() entry (both overloads and processBuses(), which all funnel into
     processImpl_) takes twVst3Plugin::processMutex_ for its whole duration,
     unconditionally, after the pass-through early returns; the flush takes it
     BLOCKING (a read that skipped the flush would store the stale value, and
     the wait is bounded by one process() call). Uncontended it costs one
     std::mutex lock+unlock per process() call: 5.2-5.8 ns measured (QBX-335,
     Linux dev box, g++ 15 -O2, 7 x 20M pairs), once per chunk of up to 4096
     frames.
   - LOCK ORDER hostMutex_ -> processMutex_, and only flushQueuedEdits() holds
     both. hostMutex_ is taken first so the flush cannot overlap an activation
     transition, and under it the flush runs only while active_, processing_
     and not processFailed_ — process() is illegal otherwise, and the edits
     then wait in the ring for the first real process() as before (every slot
     is prepared when it is wired, so that is the window between instantiation
     and the first prepare() only). prepare(), reset(), setRouted*() take
     hostMutex_ alone; process() takes processMutex_ alone. Nothing the plugin
     can call back into from process() takes either: twVst3ComponentHandler's
     callbacks record into atomics or its own leaf editMutex_.
   - NOTHING QUEUED, NO LOCK. The ring is checked first; only the main thread
     produces edits and a concurrent process() can only EMPTY the ring, so an
     empty ring seen there cannot be wrong in the direction that matters.
   - A DECLINED FLUSH LOSES NOTHING. A plugin that returns an error from the
     bufferless call is logged, not disabled, and resyncAll_ is raised so the
     next real process() re-sends every parameter from the mirror.
   Gates: qxa.plugin_param_unrendered_state_vst3 (remove+undo and save+reload
   with no render after the edit) and plugins_test's "VST3 parameter flush":
   the chunk carries an unrendered edit, and 2000 flushes against a thread
   rendering the same instance never overlap a process() — TestGain counts
   itself in and out of process(), holds its flush open 20 us, and latches into
   failing every later block when it finds two calls at once.
23. HOST OBJECTS HANDED TO A VST3 PLUGIN ARE EITHER BORROWED OR OWNED, AND THE
   TWO MUST NOT BE CONFLATED (M6). twVst3Borrowed (host context, parameter
   queues, memory streams) belongs to the plugin INSTANCE, lives as long as it,
   and never self-deletes on release() — its refcount is clamped at zero so an
   over-releasing plugin is survivable. twVst3Owned (IMessage, IAttributeList) is
   manufactured on demand through IHostApplication::createInstance, handed over,
   and destroyed when the last release() lands. Those two must be real
   implementations and not stubs: a SPLIT component/controller pair talks to
   itself THROUGH the host, so answering kNotImplemented loads the plugin and
   then silently breaks its internal channel.
24. VST3 STATE IS TWO CHUNKS, AND ONLY A SEPARATE CONTROLLER CONTRIBUTES ONE
   (M6). The frame is 'TWV3' + u16 version + u16 reserved, then two
   length-prefixed chunks (component, controller) — length-prefixed rather than
   "everything after the header" precisely because there are two. The magic
   differs from CLAP's 'TWCP' so a mis-routed blob is REFUSED, not misread, and a
   truncated blob is refused WHOLE rather than half-applied. In a
   single-component plugin IComponent::getState and IEditController::getState are
   the same virtual — identical signatures, so one override serves both and the
   plugin cannot make them differ — hence the controller chunk is written only
   when the controller is a separate object. On load the component chunk must
   ALSO be pushed at the controller via setComponentState, or the editor shows
   defaults over restored audio.
25. A `.vst3` IS A FLAT MODULE OR A PER-ARCHITECTURE BUNDLE, ON EVERY PLATFORM
   (M6). Windows still allows a plain DLL renamed .vst3 (Melodyne ships exactly
   that) as well as Contents/x86_64-win/Foo.vst3; macOS uses Contents/MacOS/Foo
   and Linux Contents/x86_64-linux/Foo.so. twVst3Module::resolveBinary() tries
   the conventional names in the arch dirs and falls back to the sole regular
   file there, and twPluginSearchPaths::bundleBinary() carries the SAME per-format
   arch list — invariant 21's rule generalised, because a loader and a scanner
   that disagree is precisely what broke every macOS plugin test in M7.
   twVst3Module also inherits invariants 11 and 12 verbatim: release a failed
   module OUTSIDE the intern mutex, and wrap LoadLibraryExW in a per-THREAD
   SetThreadErrorMode.
   The path is UTF-8, so on Windows every lookup in resolveBinary() is the W
   call on twUtf8ToWide() (GetFileAttributesW, FindFirstFileW), never the A
   one, which reads the ANSI code page; a name FindFirstFileW returns is
   converted back to UTF-8 before it is compared (QBX-402). Gated by
   `vst3_bundle_path_test` (both bundle shapes under a non-ASCII directory; a
   real check only on Windows, not built on macOS).
26. VST3 PARAMETERS ARE EXPOSED IN THE NORMALIZED [0,1] DOMAIN (M6).
   twPluginParamInfo carries min 0, max 1, default = defaultNormalizedValue,
   isStepped = stepCount > 0. That IS the VST3 interface domain; converting to
   plain units (dB, Hz) would put an IEditController call on every UI-thread read
   and needs a non-monotonic inverse for stepped parameters, for a slider that
   looks identical either way. Automation is normalized at every other layer too.
   Note the asymmetry with CLAP, whose parameters keep their plugin-declared
   min/max — twPluginParamInfo is expressive enough for both, so nothing above
   the ABI has to care.

27. PARAMETER DISPLAY TEXT COMES FROM THE PLUGIN, NOT THE HOST.
   `twPlugin::paramValueText(id, v)` returns the plugin's own formatting of a
   value (units like dB/Hz/%, enum/choice names, log scaling); empty means "no
   formatter — the host may render numerically". It is DISPLAY-ONLY, UI-thread
   callable, and NEVER on the audio path. `v` is in the same domain getParam()
   returns per format (native for CLAP/AU, normalized [0,1] for VST3) — which is
   why this, not a `unit` field on twPluginParamInfo, is the seam: it consumes
   VST3's normalized value directly rather than denormalizing it (invariant 26),
   and a suffix could not express enum labels or log curves anyway. Backends map
   it to CLAP `params.value_to_text` (a [main-thread] call — no host lock, like
   getParam), VST3 `IEditController::getParamStringByValue` (UI thread; the value
   already normalized), and AU `kAudioUnitProperty_ParameterStringFromValue`. The
   AU backend adds an internal fallback: when the AU implements no
   ParameterStringFromValue it synthesizes "<number><unit>" from the
   `AudioUnitParameterUnit` it stores per parameter (empty for indexed/boolean,
   so the host still formats those numerically). The null/placeholder plugin has
   no parameters, so the default empty override is correct.

28. EVENTS ARE CHUNK-RELATIVE, SORTED, AND ARRIVE AS ONE LIST PER CALL
   (proposal 37 P2). Inside a `twEventList` handed to `process()`,
   `twEvent::time` is 0..nframes-1 of THAT call and never a project position —
   the position of frame 0 is `twProcessContext::position` instead, and the
   context's `validFlags` says which of its fields are real (a host that does
   not know the tempo must SAY so; a plugin cannot tell a real 120 bpm from a
   default one). The list is sorted by time, non-decreasing: CLAP and VST3 both
   require it, so an unsorted list is a host bug that surfaces as a plugin
   refusing to process. Metadata kinds (Tempo, TimeSig, Marker, Lyric, ...) are
   sequence-only and never appear; a backend may assume it never sees one.
   ONE list per call, containing everything — a UI parameter edit, an
   automation slice and the clip's notes are merged by the caller, not
   concatenated by the backend.
29. THE HOST ISSUES NOTE IDS, AND A NoteOff CARRIES THE SAME ID OR -1
   (proposal 37 P2). A note's identity is the id, not (port, channel, key):
   that is what lets two overlapping notes on one key be released
   independently, and it is the only thing per-note expression can target.
   A backend matches an off by id when one was issued and falls back to key
   otherwise; a host that sends a DIFFERENT id on the off leaves the note
   hanging, which is why both sine fixtures match that way and the silence
   assertion in `plugins_test` catches it.
30. THE SAME NOTE IS NEVER SENT IN TWO DIALECTS (proposal 37 P2). CLAP
   negotiates per note port: `clap_note_port_info.supported_dialects` /
   `preferred_dialect`, and we speak CLAP (structured, note ids, note
   expressions) or MIDI 1, exactly one per port, chosen once at instantiation.
   Sending a note as BOTH a `clap_event_note` and a raw MIDI note-on would make
   a plugin that understands both play it twice. A port offering only MPE or
   MIDI 2 receives nothing and says so once in the log, rather than being sent a
   dialect it never asked for. The host now vends `clap.host-note-ports`,
   `clap.host-params` and `clap.host-tail`; all three only RECORD (the audio and
   worker sides must never reach into component wiring, and twComponent is not
   a QObject to signal from).
31. THE VST3 kEvent BUS MUST BE ACTIVATED AT prepare(), AND UNTIL PROPOSAL 36
   P2 IT WAS NOT. `twVst3Plugin::prepare` switched on the AUDIO buses only, so
   a plugin that gates its note handling on `activateBus` — which the spec
   entitles it to do — received a perfectly well-formed `IEventList` and ignored
   every note in it. The symptom is total silence from an instrument with NO
   error anywhere. `tests/twtestvst3.cpp`'s `TestSine` reproduces it
   deliberately (it ignores an unactivated bus), and `SMARAGD_VST3_NO_EVENT_BUS=1`
   suppresses the activation so `plugins_test` can drive the SAME fixture down
   the broken path and watch it go silent — an assertion that a bug is fixed is
   worthless unless it can still fail. Never set that variable in production.
   Two more VST3 facts of the same kind: a CONTROL CHANGE has no VST3 event type
   at all, so `IMidiMapping::getMidiControllerAssignment` (queried once at
   prepare, on the CONTROLLER) is the ONLY route a CC has to the DSP and an
   unmapped CC is DROPPED rather than assigned a parameter we invented; and
   parameter points are added at their own `sampleOffset`, which is what makes a
   mid-block automation step land on the right frame.
32. EVENT STORAGE IS SIZED IN prepare() AND OVERFLOW IS COUNTED, NOT GROWN
   (proposal 37 P2, an instance of invariant 2). `twEventLimits::kMaxEventsPerBlock`
   is what a host may send and what a backend reserves — the CLAP event vector,
   the VST3 `twVst3EventList` pair and the parameter queues' per-parameter point
   capacity. A plugin that pushes more into `twEventOut` than the host sized for
   loses the surplus and the host can read `dropped()`; growing would allocate
   on the render path and returning an error would make a chatty arpeggiator
   fail a render.
33. THE LEGACY process() IS THE SAME CODE, NOT AN EQUIVALENT ONE (proposal 37
   P2). Every backend's three-argument `process()` forwards to the event-aware
   overload with an EMPTY list, an unreachable sink and an all-invalid context —
   so no host events are translated, `clap_process::transport` and
   `ProcessData::processContext` stay nullptr, and output events are still
   discarded. That identity is what lets the effect goldens be compared byte for
   byte across this phase, and it is why a backend must never override BOTH
   overloads with independent implementations. `acceptsNotes()` likewise stays
   as a forwarder to `capabilities().acceptsNotes` for one release; a backend
   overrides `capabilities()` and gets it for free.
34. AUX OUTPUT BUSES ARE DISCOVERED (proposal 37 P2) AND, SINCE PROPOSAL 55
   M1, A ROUTED ONE REACHES THE HOST. `audioOutBusCount()` / `audioOutBus(i)`
   report every audio output bus — CLAP ports, VST3 buses, AU output ELEMENTS —
   and the scanner records them (`nOutBuses`, `outBusChannels`), and since
   scanner version 3 the inputs too (`audioInBusCount()` / `audioInBus(i)`,
   `nInBuses`, `inBusChannels`). The index is a BUS, not a port: bus 0 is the
   main bus wherever the format declared it and the rest follow in the
   format's order with the main one taken out (CLAP and VST3 were port-indexed
   before M1, which agreed only while the main port was port 0). The routing
   is invariants 58-62; the INPUT half (a sidechain key on input bus 1) is
   invariants 63-68, since proposal 55 M3. AU stays unrouted in both
   directions (proposal 55 §7).
35. AU IS macOS-ONLY AND ITS EVENT PATH IS UNVERIFIED (proposal 37 P2). The
   `aumu`/`aumi` enumeration, `MusicDeviceMIDIEvent` posted BEFORE
   `AudioUnitRender` with its own `inOffsetSampleFrame`,
   `AudioUnitScheduleParameters` for sample-accurate parameter steps, and the
   output-element walk are all written to the documented API — and were written
   on Windows, where the whole backend is compiled out. Nothing in it has ever
   been compiled, let alone run against an AudioUnit. `plugins_test` says so
   out loud on a non-Apple build rather than leaving a silent gap. AU MIDI-OUT
   is reported as a capability but NOT wired: `kAudioUnitProperty_MIDIOutputCallback`
   must be installed BEFORE `AudioUnitInitialize`, which is a lifecycle change
   this phase did not make.

37. THE HEAD INSERT ALWAYS HAS ONE AUDIO INPUT; THE PROCESSOR DECIDES WHETHER
   THE PLUGIN SEES IT (proposal 37 P3b, design D3). twPluginChain's head-input
   wiring is unconditional — it does not ask what slot 0 is — and for a
   GENERATOR the processor does not hand that input to the plugin at all: it
   ADDS it to the plugin's output ("the pass-through sum"). That is what keeps
   an audio clip on an instrument track audible with no track kind, no second
   graph shape and no change to any invalidation walk.
   `x + 0.0f == x`, so an instrument with NO NOTES leaves the render BYTE-
   IDENTICAL to the render with no instrument at all — which is the sharp gate
   (qxa.instrument_mixed_track) and the reason the sum is stated as an
   invariant rather than left as an implementation detail. The sum is centre-
   panned mono into a stereo instrument's outputs until clips carry channels
   (design D3, accepted and stated). What an instrument's OWN outputs do across
   the channels has been gated since 2026-08-17 by qxa.instrument_stereo_render;
   the pass-through sum's centre-mono spread is what is still not, because a
   clip carries no pan to spread it with.

38. AN INSTRUMENT READS A twEventSource*, AND NEVER THE MODEL (proposal 37 P3b).
   The processor holds a shared_ptr<const twEventSource> swapped under mutex_,
   so a render already holding one keeps a live source for its whole duration.
   The APP sets it (SPluginSlot::setEventSource <- STrack::syncInstrumentSlot)
   and the APP refreshes what the merge CONTAINS on the main thread
   (STrack::eventFeed(), driven from bumpRenderChainEpoch/Range — every model
   change that reaches the track passes through there). Nothing in tw/plugins
   walks childLinks(), resolves solo, or touches Qt. The source is a track's
   FEED (its own clip set merged with the feeds of the children that bubble up,
   design 3.2.1) and the processor cannot tell a merge from a plain clip set.

39. THE FEED SPEAKS MIDI, THE ABI SPEAKS [0,1], AND twNormalizeForAbi() IS THE
   ONLY PLACE THEY MEET (proposal 37 P3b). tw/events is MODEL data: SMidiSequence
   stores `add-note velocity='100'` verbatim, SMidiOutPump sends clamp7(e.value)
   onto the wire, and the piano roll draws value/127. The plugin ABI is
   normalized, because CLAP and VST3 both are (and twNativeInstrument's accent
   threshold is 100/127). So the processor divides note velocity, CC,
   poly/channel pressure by 127 and pitch bend by 8192 on the way into a chunk
   list — and leaves ProgramChange (an index) and ParamValue (already the
   plugin's own domain, invariant 26) alone. Normalizing in tw/events instead
   would force the pump to multiply back up and would round-trip a project
   through a lossy scale.

40. A GENERATOR PAGE THAT IS NOT CONTIGUOUS IS A REPOSITION: reset + chase +
   PRE-ROLL, NOT A BARE RESET (proposal 37 P3b, design D4). A zero-latency
   effect resets and carries on; an instrument cannot, because the note that is
   sounding at P had its note-on pages ago. NOR CAN A LATENT EFFECT (QBX-400):
   a reset empties its delay line, so it played `latency` frames of exact
   silence at every page frozen out of order (measured for QBX-369 with a
   1000-frame fixture: a 1000-frame hole). So on a page that does not continue
   the last one -- including a page with no continuity at all, a fresh slot
   or a forgotten run, whose line is just as empty -- a latent effect is
   reset and run over its UPSTREAM's [P - K, P) with the output discarded:

       K = min( latency, 4 s, P )     (convention effect-preroll-equals-latency-max-4s)

   Not max(latency, tail): a reverb's tail from before P - K is lost at a
   reposition, as a zero-latency effect's state always was; the ruling is
   about the hole. The latency is CACHED where the instances are prepared
   (effectLatencyFrames()), never queried on a render. The insert gathers the
   input (twPluginInsert::renderCore_, before the page's own read) and plans it
   (inv. 14); the processor decides again under its lock and ignores an input
   of the wrong length, so a racing render can only cost the pre-roll, never
   misplace it. The pre-roll runs with a SILENT key and no side page, as a
   generator's does. The live pump hands no input and so never pre-rolls an
   effect; a zero-latency effect gets K = 0 and takes exactly the old path.
   Gates: plugins_test "QBX-400" (exact frames, the cap, zero latency) and
   `qxa.effect_latency_preroll` (playback, TW_TESTCLAP_LATENCY=1000). So a page whose startPos is not lastEnd_ runs:
   reset() (all notes off) -> chase stateAt(P-K) as events at offset 0 (held
   notes with their velocities, plus every controller value that got them there)
   -> K frames rendered with the events at their real offsets and the OUTPUT
   DISCARDED -> then the page.

       K = min( max(4096, tailFrames(), P - start(earliest note held at P)), 4 s )

   K reaches back to the HELD NOTES because that is the only way an envelope
   arrives at P in the state a continuous run would have given it; the 4 s cap
   bounds the cost, and a note held longer than that has converged. K is also
   clamped to P — there is nothing before frame 0 to pre-roll.
   TWO CONSEQUENCES WORTH KNOWING. (a) The page render NEVER re-issues the
   page's own chase set: it has just been rebuilt into the DSP, and re-attacking
   it would double every held note. The chase is consumed by the PRE-ROLL only.
   (b) Every generator page is therefore a PURE FUNCTION of its position and the
   feed, which is why an instrument re-render is byte-identical and why
   qxa.instrument_edit_reaches_render can byte-compare the untouched region.
   An epoch bump does NOT clear lastEnd_ — only rebuild_nolock(), a rate change
   and forgetContinuity() do. That is exactly why the P3c run barrier has to
   call forgetContinuity() explicitly: a render whose first page starts where the
   previous run stopped would otherwise CONTINUE that run's voices.
   AMENDED BY QBX-439 (2026-12-16): (b) holds only up to the cap. A note
   held longer than 4 s is chased at P - 4 s, so on an oscillator that starts
   at note-on (the test sine; and a free-running one is reset there) its
   PHASE depends on where the run began - harmless while one run plays on,
   a step when a run is cut mid-note and restarted. The live pump's disarm
   TAIL does exactly that: ownership is already released, and its blocks
   render the instrument between the freeze path's re-frozen pages, each of
   which used to be a fresh reposition (shell inv. 97 item 3 (j)). So the
   processor keeps the FREEZE PATH'S OWN RUN beside lastEnd_ (which every
   renderer moves): its origin (the pre-roll's P - K, or its first page when
   nothing was pre-rolled), its first page and the end of its last page,
   moved only by renders that are not on the live thread. A frozen page that
   starts at that end while lastEnd_ says otherwise CONTINUES the run, and is
   rendered after a REPLAY of it (`resumeFrozenRun_nolock`): reset, the chase
   at the origin, [origin, first page) exactly as the run's pre-roll ran,
   then [first page, P) on the pages' 4096-frame chunk grid, all discarded -
   the state the uninterrupted run had, past the 4 s cap (the author's
   `freeze-run-replay-past-preroll-cap-accepted`: 214144 - 303680 frames
   where the capped pre-roll was 192000, on 1 - 2 pages per hand-back). A
   pump block never starts, moves or ends the run. EVERY place that forgets
   continuity forgets the run with it (11 sites: forgetContinuity, ownership,
   resetInstances, a new feed, a legacy pull, a rate change, rebuild, the
   aux mask, the key width, the latency restart, the effect legacy pull), so
   a NEW run is still a pure function of its position. Gated by plugins_test
   "QBX-439 the freeze path's run across a pump tail" (the chase lands at
   the run's origin, the replay is exactly origin..P, a page that skips its
   run repositions as before, and six of the forget sites end the run) and
   qxa.live_handback_phase (the phase at later pages).

41. AN INSTRUMENT BYPASS IS SILENCE, NOT A SHORT CIRCUIT (proposal 37 P3b). An
   effect's bypass copies the input and skips process(). A generator's must NOT:
   the events would never arrive, the note-offs inside the bypassed span would
   be lost, and un-bypassing would resurrect voices that should long since have
   ended. So process() is still called with every event and the AUDIO is
   discarded; the pass-through sum still runs, so the track's own clips stay
   audible through a bypassed instrument.
   Gated in plugins_test (testGeneratorSlot), NOT in a qxa case, and that is
   structural rather than laziness: the difference is only observable when the
   flag moves between two CONTIGUOUS page renders of one run, and a script
   cannot express that — a render always starts at the range start and every
   non-contiguous page is a reposition (invariant 40), which rebuilds the voices
   from the feed whatever the bypass history was. There is no in-app automation
   of a bypass until proposal 37 P5.

42. AN INSTRUMENT IS FREEZE-PATH ONLY (proposal 37 P3b, design 4.3).
   twPluginSlotProcessor::render( positional = false ) — the legacy streaming
   pull, twPluginInsert::calcOutputTo — has no page identity and therefore no
   position, so it cannot place a single event. A generator answers SILENCE
   there and logs once per slot. The consequence is deliberate and is written
   down in main/testkit/CONTRACT.md as well: SMARAGD_REVAL_WORKERS=0 (legacy
   pull everywhere) makes instrument tracks silent BY DESIGN, so an instrument
   race sweep runs over workers {1,4,8,16} and never 0. The legacy pull is on
   proposal 20's retirement list.

36. THE SCAN IS STOPPED FROM THE APP'S ORDERLY TEARDOWN, NOT FROM A
   DESTRUCTOR. twPluginRegistry::stopScan() sets a flag the scan loop reads
   BETWEEN two modules and then joins the thread; SApplication's destructor and
   main.cpp's smaragdOrderlyShutdown both call it, so the scan thread is gone
   before static destruction begins. It has to be explicit because a
   --test-case run leaves through std::exit(), where no stack object is
   destroyed at all: the registry is a namespace-scope static, ~twPluginRegistry
   then joined a scan thread that was still LOGGING, and with a mortal log sink
   (destroyed earlier, because it was constructed later) that thread abort()ed
   and deadlocked the process after PASS had been printed — reproduced 6 hangs
   and 3 crashes in 10 cold-cache runs, plan/STATE.md 2026-08-16. The abort
   point is deliberately between modules, never inside a probe, so the join is
   bounded by one probeTimeoutMs_ at worst. An aborted scan still SAVES the
   cache — the records it probed plus, carried over, the records for modules it
   never reached — so successive short runs converge instead of restarting cold
   forever (invariant 9's stickiness is preserved either way). It does NOT
   replace plugins_: a partial result is not the plugin table.

43. NO SHUTDOWN PATH MAY WAIT ON THE SCAN UNBOUNDED, AND NOTHING MAY ESCAPE THE
   SCAN THREAD. Invariant 36 says WHO stops the scan; this says what the stop is
   allowed to cost and what it must survive. `requestStopScan()` sets the flag;
   the scan reads it in THREE places, not one -- between modules, once per 100 ms
   slice of the out-of-process probe wait (the child is KILLED, not orphaned),
   and immediately before the in-process fallback, which cannot be interrupted
   once it has entered a plugin's DSO. Between-modules alone bounds a stop by one
   `probeTimeoutMs_` PER installed module, which is not a teardown budget.
   `stopScan( ms )` then joins with a TIMEOUT: an expired join LEAKS the worker
   rather than deleting it (undefined) or terminating it (worse -- it may be
   inside a plugin), KEEPS the pointer so a later join retries the same thread,
   does NOT clear the stop request (the worker must keep seeing it), and LOGS
   loudly. Unbounded is not an option for the same reason invariant 36 exists:
   the worker may be unable to return at all, having already died on an exception
   and wedged in `abort()`. Which is the last part -- the thread body carries a
   CATCH-ALL. An exception out of a QThread reaches `std::terminate`, whose
   `abort()` blocks on the CRT lock an exiting thread already holds while it
   waits for this one, and that deadlock has no timeout in it. Invariant 36
   removed the KNOWN exception (a destroyed log sink); this removes the class.
   Reporting the caught exception is itself wrapped, because the reason we got
   there may be that reporting is what fails. An aborted scan is asserted usable
   in `plugins_scan_test`: the cache still parses, and the next `rescanAsync()`
   probes everything and completes.

How to test: `ctest -R plugins_scan_test` — the scanner gate: cache miss/hit,
invalidate-on-mtime, the stickiness of a failed record (and that force clears
it), cache reload in a fresh registry instance, refusal of a cache from another
scannerVersion, findByUid, rescanAsync + waitForScan, and the same verdicts
through the out-of-process probe. Its "real module" is the twtestclap.clap
fixture and its "bad module" is a file of garbage named *.clap, so nothing has
to be installed. A module that HANGS (the Timeout record) has no cheap fixture;
it shares the probe's kill path and is covered by the manual pass.

Also `ctest -R plugins_test` — the built-in plugin's descriptor /
param / state surface; the M3 channel-mismatch table (Direct / DualMono with
its instance count / MonoFold's average / Unsupported staying transparent); the
M4 missing-placeholder and reload path (a null factory keeping the DECLARED
mapping and staying bit-transparent, setFactory() turning the slot Active in
place with the taps untouched, a parameter applied after the reload being
audible, losing the plugin again falling back, and Missing winning over
Unsupported);
real audio through a two-bus slot (each bus carrying ITS OWN upstream, the two
buses genuinely different, bypass and parameter edits audible on the next
freeze, a preview freeze not re-preparing the plugin); the concurrent two-tap
deadlock gate of invariant 13; plus the real CLAP path (module load, factory,
activate, process, the parameter-event round trip, the state frame's version
tolerance, and 65536-frame pages arriving at the plugin as 4096-frame blocks).
That last one runs against `tests/twtestclap.c`, an in-repo 2-in/2-out CLAP
module built as `twtestclap.clap`: it returns CLAP_PROCESS_ERROR if it is ever
handed more frames than the host declared, and in "report block size" mode
writes the frame count it saw into its output — so a host chunking regression
fails loudly instead of silently. `tools/clap_probe.cc` (target `clap_probe`,
not a gate) loads a real third-party .clap with the production loader and
prints the factory contents.

And the VST3 half (M6): module load through InitDll/GetPluginFactory, the
IComponent / IAudioProcessor / IEditController lifecycle, the normalized
parameter surface, a parameter point reaching the processor through
inputParameterChanges, the two-chunk state frame's version tolerance and its
mutual refusal with a CLAP-framed blob, module interning across two instances,
and descriptor resolution by the 32-hex-digit class id. It runs against
`tests/twtestvst3.cpp`, an in-repo 2-in/2-out VST3 built as `twtestvst3.vst3`,
which deliberately ignores setParamNormalized so invariant 22 has teeth.
`plugins_scan_test` additionally proves `.vst3` is discovered, probed, cached
and resolvable by findByUid, in its own tree so the CLAP counts stay exact, and
(proposal 37 P2) that a scanner-VERSION-1 cache is discarded and every module
re-probed exactly ONCE, that the probe's JSON carries the new descriptor fields
for all three test modules, and that those fields survive the plugincache.json
round trip.

And the EVENT half (proposal 37 P2), driven DIRECTLY on `twPlugin::process` by a
small block pump in `plugins_test` — 4096-frame calls with a chunk-relative
event list, no processor and no tap anywhere near it, because P2 changes the ABI
and the backends and nothing about the hosting components. Per format (the
native 303, `tw.test.clap.sine`, the SPLIT VST3 `TestSine`): a NoteOn(60, vel
100) at offset 1000 gives EXACT silence before it (peak < 1e-6), a fundamental
of 261.6 +/- 1 Hz by autocorrelation with parabolic interpolation over 4096
frames (integer lags alone resolve only to ~0.8 Hz at this pitch, which would
sit on the band), an RMS of vel/sqrt(2) +/- 2 % for the sines, and EXACT silence
after the NoteOff at 30000 — for the 303, 512 frames later, once its 6 ms VCA
release has run out. Plus: a `ParamValue` at block offset 1234 stepping the
level at EXACTLY frame 1234 (CLAP and VST3 — and the VST3 fixture ignores
`setParamNormalized`, so only a correctly-offset `inputParameterChanges` point
passes); the unactivated-event-bus teeth of invariant 31; `tw.test.clap.arp`'s
note-out count against its closed form (ceil(N/4096) ons, each paired with one
off, over 65536 frames); and reset determinism — reset, NoteOn at 0, 8192
frames, twice, byte-identical, for all three. AU is SKIPPED on a non-Apple build
and says so (invariant 35).

The in-repo fixtures grew to match: `twtestclap.c` exports four plugins now
(`gain` with a third parameter, id 2 `Clip Threshold`, which hard-clips AFTER
the gain and is the order-sensitive fixture proposal 37 P3a's fader-move case
needs; `stereoskew`; the `sine` instrument with a stereo main out AND a mono aux
out, carrying since 2026-08-17 a `Stereo Skew` at param id 3 -- stepped,
DEFAULT OFF, so every render made before it is byte-identical; ON, channels 1..
of the main bus are at half amplitude, which is the closed form
qxa.instrument_stereo_render needs to tell a wide sink from a duplicating one;
and the `arp`), and `twtestvst3.cpp` exports the `TestSine` SPLIT
component/controller pair, which closes the "split VST3 pair untested" debt this
file carried since M6. `tw.test.clap.gain`'s state blob still writes 16 bytes
when the clipper is off, so `plugin_slot_roundtrip.qxa`'s exact-base64
assertion is untouched; the third double is appended only when it is set.
`tools/vst3_probe.cc` (target `vst3_probe`, not a gate) was the M6 ABI spike and
is kept: it walks a real third-party .vst3 through the whole lifecycle and is
the fastest way to triage "this one plugin will not load" without the app. Also qxa.plugin_stereo_chain (a 2-in/2-out CLAP in a
stereo track's signal path, gated on the cross-channel level relation),
qxa.plugin_remove_and_undo (removing a slot really does take the plugin OUT of
the audio, and undo puts it back), qxa.plugin_slot_roundtrip (M4: a SAVED slot
comes back into the signal path with its state chunk applied — 1.5x gain 2.0 =
3x, which discriminates "not in the path" 1.0x from "state ignored" 1.5x),
qxa.plugin_missing_placeholder (M4: an unknown uid loads, sounds transparent, and
re-saves its descriptor and state chunk verbatim) and
qxa.render_sawtooth_with_effects (chain in the signal path); the plugin browser
lists exactly the registry contents.

THE SINK IS NO LONGER MONO (proposal 36 B5), and the entry that stood here for
five milestones is retired. It said: the graph carries N channels but both
output stages collapse to one page and duplicate it, so channel 1's audio cannot
reach a file or a device, and therefore a rendered WAV's two channels are equal
BY CONSTRUCTION and `L != R` must never be asserted on a file. All of that is
now false. RenderSession interleaves from one wide root page into a file of the
project's width, and AudioEngine::pullBlock fills N planar buffers.

  Proposal 37's instrument and automation phases (P3b/P5) were written in the
  same mono-sink era and carried the same caveat -- "channel 0 only, never
  L != R". RETIRED 2026-08-17 by qxa.instrument_stereo_render (the generator
  mapping rows above, per channel) and qxa.automation_stereo (a self:Volume
  ramp and a per-chunk param: step, both channels).

  plugin_stereo_chain.qxa consequently bounds CHANNEL 1 OF THE FILE at
  [0.030, 0.037] -- 0.5x, the skew fixture's own second output -- against
  channel 0's 1.5x, which is the assertion that case documented as its future
  from M3 onward. It also keeps B4's assert-track-channels assertion at the
  track's root component: ch0/ch1 = exactly 3, the same ratio one stage
  earlier. Both are worth having; a file assertion and a page assertion fail
  for different reasons.

Known debt:
- twPluginInsert::calcOutputTo() -- the streaming pull -- can feed the plugin
  only CHANNEL 0 of its input, because a plug pull is mono by construction
  (§4.4 rule 1) and an insert has one plug. Before B4 it had one plug per bus
  and could gather them all. Nothing in the app reaches that path (every
  consumer of a chain goes through freezePage), and a channel-coherent plugin
  driven from a mono seam has no better answer available, but it is a real
  narrowing rather than a tidy-up.
- CLAP and VST3 are directory-scanned; AU is not, and `.component` is
  deliberately absent from `formatForFile()` in twpluginsearchpaths.cc (AU is
  discovered differently — below). That table stays conservative on purpose: a
  module format we cannot load would be probed, fail, and be cached as a
  PERMANENT failure that a later milestone would have to force-clear. That is
  exactly why `.vst3` stayed unreported until M6 landed the backend, and why the
  entry is gated on TW_HAVE_VST3 so a build without the submodule still cannot
  poison its cache.
- The VST3 SPLIT component/controller path is covered since proposal 37 P2:
  `TestSine` in tests/twtestvst3.cpp is a real split pair (IConnectionPoint
  pairing, getControllerClassId, setComponentState, a separate controller
  lifecycle and its own state chunk), and `plugins_test` drives it. What is
  still uncovered is a split plugin that USES the message channel between the
  two halves for something functional — ours connects and answers, but never
  sends.
- VST3 on macOS and Linux is written but unrun. bundleEntry/ModuleEntry, the
  MacOS and <arch>-linux bundle dirs and dlopen are all in place, but M7's
  lesson was that the flat-vs-bundle split only reveals itself on the platform.
  Expect the .vst3 equivalent of M7's fixture-inside-the-bundle problem:
  twtestvst3.vst3 lands in build/bin, and main/CMakeLists.txt copies
  twtestclap.clap into Contents/MacOS — it will need the same treatment.
- No qxa case inserts a VST3; they all name twtestclap.clap. The model, action
  and serialization layers are format-agnostic and were not touched by M6, so
  this is a coverage gap rather than a risk.
- The VST3 backend offers no host extensions beyond IHostApplication,
  IPlugInterfaceSupport and IComponentHandler, ignores output parameter changes,
  and passes no ProcessContext — so a plugin gets no tempo, no transport state
  and no sample position. Notes (inputEvents) are a documented deferral.
- AudioUnit (macOS, M8) is discovered from the OS component registry, NOT by
  walking directories: `enumerateAuModules()` (twaumodule.cc) lists components
  with `AudioComponentFindNext` and `twPluginRegistry::rescan()` merges them into
  the scan loop as synthetic module keys `au:<type>-<subtype>-<manufacturer>`
  (hex). So an AU "module" is ONE component; a descriptor's `uid` is that triple
  and its `path` is EMPTY — AU instantiates from the component description, never
  a path, which is also why an AU project re-resolves by `uid` and is portable
  without a valid path. `createNullPlugin` still backs a missing AU exactly as
  for CLAP. `SMARAGD_SCAN_AU=0` suppresses AU enumeration for the count-exact
  headless scan gate; it never affects insert/instantiate (those bypass the scan).
- AU state uses the `'TWAU'` frame — the same 8-byte shape as CLAP's `'TWCP'`
  but a DISTINCT magic, so a blob from one backend is rejected by the other
  rather than misread. The payload is the unit's `kAudioUnitProperty_ClassInfo`
  serialized as a binary plist.
- AU test gates are stock-system-AU based (no in-repo `.component` fixture, which
  would need a real `Info.plist`/bundle): `au_test` (unit) skips when no AU is
  registered, and the `au_*.qxa` cases are registered macOS-only. Never assert a
  byte-`cmp` or a tight RMS on a stock AU — its DSP varies by OS version; use a
  QUALITATIVE RMS discriminator (au_effect_audible drives AULowpass to near-total
  attenuation) or a serialization round-trip. (`L != R` on a file is legitimate
  since proposal 36 B5, but it says nothing about a stock AU's DSP, which is what
  this bullet is about.)
- The scan is all-or-nothing per run: there is no incremental "this directory
  changed" trigger and no filesystem watcher, so picking up a plugin installed
  while the app is running needs the Options page's Rescan (or a restart).
- Probing is serial. One module at a time, each a process launch; a machine
  with hundreds of plugins pays for that once (the cache absorbs it afterwards),
  but the first launch is slower than it has to be.
- The Timeout record is written by a code path no automated test reaches: it
  needs a module that hangs inside clap_entry.init(), which no in-repo fixture
  provides.
- The processor keeps no rendered-page cache of its own (the kCacheEntries
  cache went with proposal 36 B4's one-insert-per-slot shape): pages are cached
  by the insert component. Two demands for DIFFERENT pages alternating through
  one slot still reset the plugin on every position discontinuity (inv. 40),
  and a latent one pre-rolls up to 4 s of its upstream each time.
  Correct, just slow. The dataflow scheduler orders an insert's pages through
  its predecessor edges, and renders each page once.
- twPluginChain::calcOutputTo() holds pluginsMutex_ across the whole pull. Safe
  ONLY because the realtime audio callback never renders (twRtThreadGuard); if
  that ever changes it becomes a priority inversion on the audio thread. The
  comment at the lock says so.
- twPluginInsert::renderFrames() learns its page position from seekTo(), which
  twComponent::freezePage_nolock calls immediately before it, inside the
  component's cursorMutex_. Exact, but a side channel: renderFrames' signature
  carries no position.
- A tap always reports a full page of valid frames, exactly as the pre-M3
  insert did. The chain is not the length authority (the render session and the
  project duration are), and a plugin may legitimately produce tail past its
  input -- but it does mean a chain never signals "ran dry".
- CLAP's [main-thread] annotation on activate() is honoured for the common
  case (twPluginInsert prepares in its constructor, which runs on the UI
  thread) but not for a later project sample-rate change, which re-prepares
  from whichever thread renders next.
- Plugin output events (the plugin reporting a moved parameter, gestures) are
  accepted and dropped; no host extensions are offered (get_extension returns
  nullptr for everything). Insert latency is reported, and since proposal 60
  M4 (QBX-409) COMPENSATED IN THE FROZEN GRAPH: every sum aligns its inputs
  and the render reads the root ahead by its path (graph CONTRACT L1-L3,
  render CONTRACT, D1/D2/D11), so a latent insert's output still leaves the
  insert `latency` late and is lined up where it meets the rest; since M6
  (QBX-411) playback reads the root ahead too, so it starts on time. The send
  bus, the return and the key are compensated since M5 (QBX-410), below; since
  M8 (QBX-413) a runtime change re-aligns at once, under a running transport
  too (below). Since M7 (QBX-412) an asset capture and a sampler bounce read
  their content ahead and store aligned pages (cut CONTRACT), and since M10
  (QBX-414) the live lane aligns its live paths with real delay lines and
  delays the BACKING by the latest live path, unless constrain is on (shell
  inv. 97, 98). What is NOT compensated is listed in the D10 item below
  (nothing of its own since QBX-425 and QBX-426: an instrument's note feed
  and the transport context's position follow the material since QBX-425,
  the live pump's automation since QBX-426) and, for the formats, under M3
  (an AU's latency is read at prepare and after a state only). (Until M12, QBX-416, this said "Not yet:
  captures and bounces (M7), the live lane (M10)".)
  (The effect pre-roll of inv. 40 is not compensation: it fills a latent
  effect's delay line at an out-of-order page.) What the INSERT does for M4:
  - its path is own + Lin, where Lin = max(path(port 0), path(key)) (the key
    only while it is wired and the processor reads it, M5);
  - M5 (QBX-410, D5): A KEYED INSERT IS A SUM OF ITS TWO PORTS. The walk
    publishes mainAlign = Lin - path(main) and keyAlign = Lin - path(key)
    (`mainAlignFrames()`, `keyAlignFrames()`), and the render reads each
    aligned port as an OFFSET READ, as a twMixer input: the main input from
    P - mainAlign (the effect pre-roll's window and a bypass copy move with
    it), the key from P - keyAlign, two pages at most each, all declared by
    planPage() in the base's order (port 0's pages ascending, then the key's).
    So a ducker ducks the beat it is keyed by, whichever port is late. A moved
    align stales the insert and everything downstream. Both 0 (every unkeyed
    insert, every insert of a project with no latent plugin) is M4's insert
    and M4's plan, byte for byte. A bypassed keyed slot keeps its alignment
    (D13: a toggle moves nothing in time). Gate: `qxa.latency_key_duck`;
  - D10: the latency walk publishes that input path as Lin
    (`inputLatencyFrames()`), the render hands it to the processor as
    `render(..., automationLag)`, and `buildAutomationForChunk_nolock`
    evaluates the parameter lanes at P - Lin (the hold is untouched). Since
    QBX-426 the LIVE PUMP does the same with the live lane's latency: it hands
    each slot `twLiveTrackPlan::insertLin[k]` (the latest live child at the
    track's sum plus the inserts before k, a bypassed one included, D13), so a
    monitored plugin's lanes act on the material it is processing; constrain
    leaves the lags alone (shell inv. 98 item 5). Gates: `playback_test`
    "QBX-426" (the live chain equals the frozen chain sample for sample),
    `qxa.live_automation_follows`. (Until QBX-426 the pump passed 0.) Since
    QBX-425 the transport context's position is P - Lin
    too, and an INSTRUMENT runs entirely at P - Lin: render() moves the
    generator onto the material's timeline (its note feed, context, lanes,
    continuity, chase and pre-roll; `autoLag_` is consumed there so the
    lanes are not shifted twice), so a folder instrument over latent lanes
    plays with them instead of Lin early (an instrument has Lin 0 unless its
    input, the folder's clip sum, is latent). The live pump's lag reaches
    that branch too, so a live folder instrument over latent live lanes runs
    at P - insertLin[0] (QBX-430; gates: `qxa.live_folder_instrument_lag` --
    the hits on the frozen render's frames against a backing child with
    constrain off, on the live material with constrain on, the lag moving
    0 -> Lin -> 0 under held notes with one voice each, and a live track's
    own instrument at lag 0 by `assert-live-plan autoLag=`; `playback_test`
    "QBX-430" -- the live folder chain equal to the frozen chain sample for
    sample, and across both flips every frame the cold render at its lag:
    one reset and one note-on at the arm, a catch-up at the disarm, never
    two voices. At a flip the instrument's material repeats or skips Lin
    frames with a hard cut, no crossfade). In the first Lin frames that
    position is negative: no events, and a context the plugin sees as a
    count-in. Lin 0 is the old render, byte for byte (inv. 7). Gates:
    `qxa.latency_note_feed_follows` (the hits on the dry frames, a
    round-robin pair hashed at the material's position, the file equal to
    the dry one) and plugins_test's D10 block (the feed, the context, the
    lanes read once, P - Lin < 0, a held note, Lin moving, a wrap);
  - D13: a BYPASSED slot keeps its latency. `bypassDelayFrames()` is the
    cached latency while bypassed with instances (0 for a transparent slot or
    an instrument), and the insert then gathers its upstream from
    P - latency (two pages at most, both in planPage) for the bypass copy, so
    a toggle changes no path and re-aligns nothing (proposal 60 inv. 8). The
    walk remembers the delay it saw and stales the insert when it moves.
  Since proposal 60 M1 (QBX-406) the graph NAMES it:
  twPluginInsert::ownLatencyFrames() is the slot's cached effectLatencyFrames(),
  twPluginChain's the sum over its inserts, read by `assert-path-latency`. The
  fixture for every PDC gate is `tw.test.clap.latency` (runtime `Latency`,
  param id 1, default 1000, a real delay line, a restart request on EVERY
  reset and every Latency value) and its VST3 twin `TestLatency`
  (restartComponent(kLatencyChanged) on every activation and value);
  `latency_fixture_test` gates both through a raw host, and
  `qxa.latency_fixture_render` measured the uncompensated lag exactly (M1)
  and, since M4, lag 0 and equal channels.
  Since M3 (QBX-407, D7) the cache FOLLOWS the plugin, on the main thread
  and only on a real change: `twPluginSlotProcessor::latencyFrames()` is the
  slot's latency (an instrument's included; `effectLatencyFrames()`, the
  pre-roll's copy, stays 0 for one), answered by `pollLatency()` (try-lock,
  never waits for a render) when an instance's `twPlugin::takeRestartRequest()`
  says the plugin asked, and by `rereadLatency()` after a state load. The
  request has TWO KINDS with two answers (the author's ruling of 2026-12-10,
  convention `clap-request-restart-honoured-echoes-ignored`):
  - a LOOK (`kRestartRequestLook`: CLAP `clap_host_latency::changed()`, VST3
    `kLatencyChanged`, an editor's report) is compared with the cache FIRST,
    and only a different value runs the restart;
  - an EXTERNAL CLAP `request_restart()` (`kRestartRequestRestart`) is
    HONOURED every time: the restart runs first, then the read is compared.
    A spec-following plugin applies a new latency only across a restart, so
    comparing first would never see it. The accepted cost is one restart per
    reset-triggered re-report (an iPlug2 plugin asks on every reset).

  The restart is `twPlugin::restart()` (deactivate + activate at the
  prepared rate) on every instance, a reset, forgotten continuity, and a read
  the cache takes, all under the processor's lock; then every request the
  instances raised DURING it is drained unanswered. Those are ECHOES of our
  own restart (`changed()` and an iPlug2 `request_restart()` from the
  activation, another from the reset), and answering them would loop. During
  playback a latent plugin of that habit is restarted about once per RENDERED
  PAGE: the restart breaks continuity, the next page is pre-rolled (inv. 40),
  the pre-roll's reset asks again, and that request is external. This is
  bounded by the page rate, not a loop: nothing is invalidated, and the
  playhead moves (measured: 3 restarts over about 3 s, `qxa.
  latency_cache_follows`). M3 itself stales no page and moves no epoch.
  SINCE M8 (QBX-413) A REAL CHANGE RE-ALIGNS AT ONCE: `SPluginSlot`
  re-publishes the project's path latency (the walk counts the insert's own
  latency moving as a move of its output, graph CONTRACT L1, so exactly this
  insert, what follows it and the sums whose align moved go stale), the
  publication reaches a running engine, which flips its root read-ahead under
  the crossfade (playback CONTRACT, read-ahead item 6), and the live plan is
  republished. A re-report of the cached value does none of it (trap T1).
  AND A HOST EDIT IS SETTLED BEFORE IT RENDERS: `SPluginSlot::
  notifyPluginEdited()` first runs `twPluginSlotProcessor::
  settleAfterHostEdit()`, which hands the instances their QUEUED edits
  (`twPlugin::flushParamEdits()`, QBX-332's flush, CLAP only) and answers any
  request that raised exactly as the poll does -- try-locking the processor,
  and waiting for an in-flight render (one page) only when an instance
  actually asked (`twPlugin::restartRequestPending()`). Only then are the
  param epoch bumped and the path above staled, so no page is frozen with the
  new value under the old alignment, and the next RENDER after an edit made
  while stopped is aligned (M3/M4's "first render 520 frames early" is gone).
  VST3 has no flush: its edit reaches the plugin inside the next process(),
  and a `kLatencyChanged` raised there is found by the poll, so for VST3 the
  first render after a host edit is still aligned for the old value. The host now vends `clap.latency`
  (`changed()` records `latencyLook_`; `request_restart()` records
  `restartWatch_` beside the editor's `restartRequested_`, so neither drain
  steals the other's), and `twVst3ComponentHandler` records `kLatencyChanged`
  on a flag of its own beside the editor's restart bits, under inv. 53's
  host-call rule. VST3 stays compare-first: its re-report on reset never
  leaves the host call (inv. 53), and a spec-following VST3 plugin already
  reports its new latency with `kLatencyChanged`. AU answers neither (no fixture, no
  notification): its latency is read at prepare and after a state only.
  Gated by `plugins_test` "proposal 60 M3" (a mock with iPlug2's habit and a
  spec-following mode, and both real fixtures) and `qxa.latency_cache_follows`
  (fifty CLAP resets: exactly 50 restarts, 0 changes, 0 invalidations).
- A GENERATOR PRE-ROLLS ON EVERY REPOSITION, and the scheduler currently renders
  each instrument page twice under a render (once per demand path), so a page at
  P with a note held since 0 pays 2 x P frames of discarded DSP. Correct and
  deterministic — every page is a pure function of its position (invariant 40) —
  but it is O(P) per page rather than O(1), and it is the first thing to look at
  if an instrument render is slow. QBX-439 adds a bounded case past the cap: a
  frozen page that continues its run after a pump tail block replays the run
  from its origin (inv. 40's amendment). The obvious fix (keep the pre-rolled state
  when the NEXT page turns out to be contiguous) is what lastEnd_ already does;
  what is missing is de-duplicating the double demand.
- twProcessContext::playing is always true on the freeze path. A freeze
  represents a moving timeline whether it came from playback or an offline
  render, and there is no third state to report; a plugin that wanted "stopped"
  has nothing to distinguish it from a readahead page.
- The WideGen surplus channels are rendered and DROPPED (invariant 16). They
  are surplus channels of the MAIN bus, not an aux bus, and proposal 55 keeps
  them dropped (§1.1, §7); the cost is one chunk buffer per surplus channel.

## Parameter automation (proposal 37 P5, design D5 / §4.5)

41. **A `param:` LANE BECOMES PER-CHUNK, SAMPLE-OFFSET `ParamValue` EVENTS, NOT
    A setParam() CALL.** `setParamCurves(map<paramId, curve>)` swaps the whole
    map under `mutex_`; `buildAutomationChunk_nolock(chunkStart, n)` produces
    ONE sorted list per 4096-frame chunk:

      * the value AT the chunk start, at offset 0 — the **chase**. Pages freeze
        out of order and on any worker, so what the plugin instance currently
        holds is unknown BY CONSTRUCTION and is stated rather than assumed;
      * one event per breakpoint strictly inside the chunk, at its own offset;
      * a `kAutoRampFrames` (64) grid along CONTINUOUS segments, for the many
        plugins that do not interpolate between parameter points.

    A value equal to the last one emitted is skipped, so a STEP lane costs two
    events per chunk rather than sixty-four, and the whole list is capped at
    `twEventLimits::kMaxEventsPerBlock`.

42. **THE CURVE-ABSENT PATH IS THE LEGACY CALL, byte for byte.** With no curves
    (and on the positionless legacy pull, which cannot place an event at all)
    `runChunked_nolock` makes the same three-argument `process()` call it always
    made — the same code, not an equivalent one. That is what keeps every render
    without a lane byte-identical (P5 AC6). Only when a curve exists does it
    switch to the event-aware overload.

43. **ONE LANE AUTOMATES THE SLOT, NOT A CHANNEL.** Under `DualMono` every
    instance is handed the SAME event list, exactly as `set-plugin-param` writes
    every instance. The generator path merges the automation events into the
    same per-chunk list as the notes and `stable_sort`s the result: the chase,
    the automation grid and the window's events are three ordered streams and
    only a final sort makes the non-decreasing sequence every backend requires.

44. **THE VALUE DOMAIN IS THE PLUGIN'S HOST-FACING ONE** — native for CLAP/AU,
    normalized [0,1] for VST3 (invariant 26), i.e. exactly what
    `set-plugin-param` writes and `getParam()` returns. `twNormalizeForAbi()`
    deliberately leaves `ParamValue` alone for the same reason.

45. **LIVE OWNERSHIP IS A PROTOCOL, AND EVERY PART OF IT IS FLAG-GATED**
    (proposal 21 L1a, design D2/D4). While `setLiveOwned(true)`, the processor
    belongs to ONE thread — the `LiveGraphPump`, identified by the per-thread
    render-policy marker `twRtThreadGuard::onLiveThread()`, not by a thread id
    of its own. A `render()` arriving from any other thread answers SILENCE and
    bumps the process-wide `liveOwnedRefusals()` counter, with one log line per
    slot. Deliberately not an assert: the design says such an arrival is
    RECOVERABLE (a preview or an asset capture on the revalidation lane is not
    a graph node and cannot be retired), so it must be a number
    `assert-render-policy` can bound, never a process the user loses.

    A refusal does NOT touch `lastEnd_`/`haveLastEnd_`. The refused caller is
    the foreign one; clearing continuity would make the PUMP's next block a
    spurious reposition.

    `setLiveOwned()` itself DOES clear continuity in both directions: the two
    owners render different position streams, so the first block of the new
    owner is one reposition by construction. Handing ownership back also drops
    the live event source and resets the transport.

    AMENDED BY QBX-454 (2026-12-19): "the pump" is any LIVE thread, and since
    design S there are two per lane - the `LiveGraphPump` and its TAIL WORKER
    (playback inv. 22), which renders a hand-back's departing members ahead of
    the clock while they are STILL live-owned, so the freeze path cannot touch
    them. The guard needs no change (both threads are `markLiveThread()`ed);
    what keeps one position stream per processor is the pump's partition, not
    this guard: the pump hands the worker a member at a block boundary and
    renders nothing of it from there, and the monitor releases it only once
    the worker has let go. The converse - a live thread rendering a processor
    it does NOT own - is invariant 71.

45a. **A LIVE-OWNED SLOT A LITTLE LATE CATCHES UP; IT DOES NOT REPOSITION**
    (QBX-214). While `liveOwned_`, a block that starts `0 < startPos - lastEnd_
    <= kLiveCatchUpMaxFrames` (= `kMinPreRollFrames`, 4096) after the last one
    ended was not MOVED — the pump was late (playback inv. 17). Then:
      * a GENERATOR renders the gap `[lastEnd_, startPos)` through
        `runGenerator_nolock( nullptr, nullptr, … )` — output discarded, the
        feed's events at their real offsets (collected only when
        `liveTx_.feedEnabled`), no chase injected — and then the block. That is
        exactly the DSP state a continuous run reaches, so no voice is reset, no
        note-off inside the gap is lost and nothing is re-attacked, which is why
        no `requestChase()` is needed. The LIVE source is not collected for the
        gap: it drains a ring, and what arrived since the last block belongs to
        the block's own collect, at offset 0 as always;
      * an EFFECT carries on without `resetInstances_nolock()` — what it did
        before this rule existed, when the pump forgot continuity on every late
        wake-up and the reset branch was never reached.
    A CHAIN is not a continuous run over the gap, only the generator is: an
    effect after an instrument is not run over the gap (its input for it — the
    generator's discarded output — never exists), so it sees a dropout, as any
    host's effect does across an xrun.
    Beyond the bound the gap would cost more than reset + chase + the minimum
    pre-roll, so it is a reposition. NOT live-owned, nothing changes: a frozen
    page stays a pure function of its position (invariant 40) and every golden
    is byte-identical. Why it exists: with the pump late on EVERY wake-up (the
    Windows oversleep of playback inv. 16a), each 256-frame block of an armed
    VST3 instrument cost a deactivate/activate cycle on the live thread plus a
    ≥ 4096-frame pre-roll, which is dearer than the block and so made the next
    wake-up late too. Gated in plugins_test (`testLiveCatchUp`, on a thread of
    its own because `markLiveThread()` is sticky) and playback_test QBX-214 T5.
    AMENDED BY QBX-443 (2026-12-18): `chaseLive(startPos, rate, lag)` is the
    generator's reposition made AHEAD of its block, by the pump that adopts a
    kept plan reposition (playback inv. 17 as amended). Under the lock, for a
    live-owned generator on the live thread at the prepared rate only: reset,
    pre-roll (inv. 40, at `mat = startPos - lag`, through the same
    `repositionGenerator_nolock()` render()'s discontinuous page uses, so the
    two cannot drift), the live source's `requestChase()`, then `lastEnd_ =
    mat` - the block at `startPos` then continues the run and renders only its
    frames, bit-identically to the chase render() would have made there.
    Anything else returns false untouched (the caller forgets continuity). A
    block that arrives LATER than `mat` because the chase itself made the pump
    late is within this rule's bound a catch-up, not a second chase. Test
    seams at the chase's end (live thread, live-owned only):
    `setLiveChaseHookForTest()` (per processor; a harness stamps the clock
    there) and `delayLiveChasesForTest(ms, count)` (process-wide sleep).
    AMENDED BY QBX-453 (2026-12-18): the catch-up's bound is the SLOT'S
    default, not the last word. `catchUpLive(startPos, rate, lag, maxGap)`
    is this rule's catch-up made AHEAD of the block, for a gap past
    `kLiveCatchUpMaxFrames` that the PUMP has excused because its own chase
    or catch-up made it that late (playback inv. 17 as amended by QBX-453):
    under the lock, for a live-owned slot on the live thread at the prepared
    rate with continuity, and a gap `0 < at - lastEnd_ <= maxGap` (`at` is
    the generator's material `startPos - lag`, an effect's `startPos`), a
    generator renders the gap through the same `catchUpGenerator_nolock()`
    render()'s own catch-up uses (output discarded, the feed's events at
    their real offsets, no reset, no chase), an effect carries on, and
    `lastEnd_ = at` - so the block continues the run and renders only its
    frames. Anything else returns false untouched and render()'s own rule
    decides at the block, as before. Without it the pump's excuse would not
    reach the slot: render() would take the larger gap for a reposition and
    reset + chase + pre-roll by itself - QBX-453's loop one layer down
    (sabotage arm S2: the heavy generator reset on every block, playback_test
    QBX-453 (1)-(3)).
    AMENDED BY QBX-482 (2026-12-22): a STAYING generator whose lag moved is
    no longer chased by `chaseLive()` on the pump; the pump renders its old
    run on for the fade-out (`renderLiveFadeOut()`, inv. 76) and its join
    worker repositions it (playback inv. 33). `chaseLive()` remains the
    path when no worker is running (a synchronous harness, or a join
    already in flight).

46. **THE PROCESSOR HOLDS TWO EVENT SOURCES.** `events_` is THE FEED
    (`setEventSource`, owned by `STrack::syncInstrumentSlot()`, also read by
    `SMidiOutPump` and `assert-midi-events`); `liveEvents_` is the LIVE source
    (`setLiveEventSource`), collected ONLY while live-owned and merged into the
    same block with its note ids namespaced to `kLiveNoteIdSource` (15). It is
    not a `setEventSource` swap — that would be overwritten by the next
    `syncInstrumentSlot()` and would clear continuity and bump the param epoch
    per call — and it is not a member of `eventFeed()`, because a ring-draining
    `collect` has exactly one legal reader.

    KNOWN DEBT: a feed built from SIXTEEN merged children would reuse index 15
    and could collide. Ids only have to be distinct within one collect and the
    failure mode is one truncated note, so this is recorded rather than papered
    over with a wider id.

47. **`twLiveTransport` IS CONSULTED PER CHUNK, AND ONLY WHILE LIVE-OWNED.**
    Three fields, all inert otherwise, so the frozen path — and the golden
    corpus — is byte-identical:
      * `playing` becomes `twProcessContext.playing`. Every freeze path still
        reports `true` (a render IS a moving timeline to a plugin's transport);
        a live-owned slot under a stopped transport is the first caller for
        which that would be a lie.
      * `feedEnabled == false` skips collecting `events_` **and skips the
        pre-roll**, which chases and replays the same feed — running it with the
        feed masked would put the sequenced material into the DSP by the back
        door. `liveEvents_` is always collected.
      * `holdAutomationAt >= 0` makes the per-chunk build
        `buildAutomationChunk_nolock(holdAt, 1)`: the chase alone, one constant
        value for the whole chunk. No `setParamCurves` change is needed to
        express "held", and a one-frame window cannot contain a breakpoint or a
        ramp point, so the constancy is by construction.

## Native editors (proposal 33)

`twPluginEditor` (`tw/plugins/twplugineditor.h`) is the format-neutral ABI a
plugin's OWN interface crosses. `twVst3Editor` (M3) and `twClapEditor` (M6)
implement it; both live in `plugins/src/` for the reason invariant 4 gives — a
public header naming `IPlugView` or `clap_plugin_gui_t` would change shape with
`TW_HAVE_VST3` / `TW_HAVE_CLAP` and give this library and its consumers
different views of the same type.

48. **A GUI EDIT'S PRE-EDIT VALUE IS PART OF THE EDIT.**
    `twEditorParamEdit::previousValue` is filled by the backend one instruction
    before it overwrites the mirror, because that is the last moment the old
    value exists anywhere. `poll()` applies each Change to the mirror and the
    DSP on its way through — the whole point, so a knob is audible whatever the
    host does — which means a host that asks `getParam()` afterwards gets the
    NEW value and builds an inverse that restores what it just set. Undo becomes
    a silent no-op. That shipped in M5 and `qxa.plugin_native_editor` caught it.

49. **CLAP EDITS ARRIVE THROUGH `out_events`, ON WHATEVER THREAD CALLED
    `process()`, AND `guiMutex_` IS WHAT MAKES THE OTHER ROUTE LEGAL.** Unlike
    VST3's `performEdit` (a UI-thread callback), a CLAP plugin reports a GUI
    edit as `CLAP_EVENT_PARAM_VALUE` / `PARAM_GESTURE_BEGIN` / `_END` in
    `clap_process::out_events`, i.e. from a revalidation worker — or, when
    nothing is rendering, only when the host calls `params->flush()`: on the
    plugin's `clap_host_params->request_flush`, and since QBX-226 on every
    editor poll of a processing instance (invariant 70).

    CLAP forbids `flush()` concurrent with `process()` and annotates it
    `[active ? audio-thread : main-thread]`. This engine freezes pages on demand
    on worker threads and keeps an instance ACTIVE from the first `prepare()`
    until teardown, so "call it from the audio thread" is not a schedule the
    host can keep — and without the flush, a knob turned with the transport
    stopped (the commonest case there is) never reaches the model at all.
    `twClapPlugin::guiMutex_` supplies the property the spec actually asks for,
    non-concurrency, instead of the thread it suggests as the usual way to get
    it: `process()` takes it unconditionally, `guiDrain()` takes it with
    `try_lock` and comes back on the next 30 Hz tick. A worker therefore waits
    at most one `flush()` call and the GUI never waits at all. It is taken
    unconditionally rather than only while a window is open because "is a window
    open" cannot be tested without racing a `process()` already in flight.

    Consequences a change must preserve: `outEventsTryPush()` appends to
    `guiEdits_` with NO lock of its own (its callers already hold `guiMutex_`),
    and the five `clap_host_gui` callbacks touch ONLY atomics — they are
    `[thread-safe]` by annotation and the main thread holds `guiMutex_` while
    inside calls that can answer with one of them, so taking it there would
    deadlock on a non-recursive mutex.

50. **THE OUT-EVENT CAPTURE IS GATED ON `liveEditors_`.** With no window open,
    not one instruction of it runs on the render path — which is what keeps
    every golden and every pre-M6 measurement exactly as it was. The same
    counter is what lets the destructor report the contract violation of an
    editor outliving its plugin, and what refuses a second editor on one
    instance (`clap_plugin_gui` has no notion of two views: `create()` and
    `destroy()` take no handle).

51. **A CLAP EDITOR NEEDS NO MIRROR-TO-DSP PUSH, AND MUST NOT MAKE ONE.** The
    GUI and the DSP are ONE instance, so the audio has already followed; all the
    host owes is the mirror, so `getParam()` does not disagree with what is
    playing. VST3 is the opposite case — controller and processor are separate
    and `inputParameterChanges` is the only route — which is why
    `twVst3Plugin::applyGuiEdit` pushes the ring and the CLAP path does not.

52. **A PERSISTED VST3 UID IS IN COM (WINDOWS GUID) BYTE ORDER, ON EVERY
    PLATFORM** (found 2026-08-21: a Windows-saved `.qxp` silently lost its VST3
    plugins on Linux/macOS, and vice versa). The VST3 SDK's `COM_COMPATIBLE`
    switch (`pluginterfaces/base/fplatform.h`) is 1 only on Windows, and
    `INLINE_UID(l1,l2,l3,l4)` lays the SAME four 32-bit values out DIFFERENTLY
    depending on it — a Win32 GUID (Data1/Data2/Data3 little-endian) on
    Windows, straight big-endian everywhere else — so the identical source
    literal produces two different 16-byte class ids depending on which
    platform compiled the plugin. `vst3UidFromTuid()` (`twvst3module.cc`) is
    what fills `<SPluginSlot uid=...>`, and until this invariant existed it was
    a byte-for-byte hex dump of whichever layout the CURRENT build's TUID
    happened to be in — right on Windows, wrong everywhere else, with no error
    a user could act on: the slot just fell back to the transparent
    placeholder. The fix decodes a TUID's four longs the PLATFORM-AWARE way
    (`FUID::to4Int()`, which is exactly the COM_COMPATIBLE-conditional half
    that must not be hand-rolled) and re-packs them into COM/GUID byte order
    UNCONDITIONALLY — the ENCODE half the SDK has no "always emit COM order"
    function for, so it is reproduced from `INLINE_UID`'s own
    `COM_COMPATIBLE` branch with the `#if` lifted off. On a Windows build this
    is a no-op round trip (the TUID is already in that order), so an existing
    Windows-authored `.qxp` keeps resolving with NO change on that platform —
    the invariant does not pick a NEW spelling, it makes every OTHER platform
    converge on the one Windows (and every committed fixture) already uses.
    `vst3TuidFromUid()` is the mirror (unpack COM order, then `FUID::from4Int()`
    — again platform-aware — to reconstruct THIS platform's native TUID); it
    currently has no caller, but must stay the exact inverse of
    `vst3UidFromTuid()` or a future round-trip use silently breaks. Test
    literals in `instrument_sine_render.qxa` / `automation_plugin_param.qxa`
    keep the Windows spelling on purpose — see the note above this rule.

53. **A RESTART THE HOST PROVOKED IS NOT REPORTED AS A RESTART** (found
    2026-08-21: playback stopped starting on a project holding an iPlug2-built
    VST3 with its own window open). `twVst3Plugin::prepare()`, `deactivate()`,
    `reset()` and `loadState()` each hold a `twVst3HostCallScope`, and
    `twVst3ComponentHandler::restartComponent()` records nothing when it is
    called from inside one of those, on that same thread.

    THE REASON IS A LIVELOCK, not tidiness. VST3 has no `reset()`, so ours is
    the documented deactivate/activate cycle — which an iPlug2 plugin answers
    from `OnReset()` by re-reporting its latency, and `IPlugVST3::SetLatency()`
    calls `restartComponent(kLatencyChanged)` UNCONDITIONALLY, without comparing
    the new number with the old one. `twPluginSlotProcessor` resets an instance
    whenever a page arrives out of order (invariant 5's continuity rule), so the
    reported restart made `SPluginNativeEditor` invalidate the render path,
    which re-froze the pages out of order, which reset the instance again. The
    readahead can never reach the buffer the transport waits for; the log prints
    "Waiting for readahead to build buffer..." for as long as you leave it.

    The scope is per THREAD, not a bare flag, so a genuine restart raised on the
    plugin's UI thread while a freeze worker happens to be inside `reset()` is
    still reported. It is deliberately NOT the whole answer: iPlug2's CLAP half
    defers its `request_restart()` to the main thread, where it arrives long
    after the call that provoked it and no scope at the source can recognise it.
    The format-neutral half is in `main/pluginui/CONTRACT.md` and is what
    `qxa.plugin_restart_no_livelock` gates; this half has NO fixture, because
    `twtestvst3.cpp`'s `createView` returns nullptr and there is no headless
    route to a VST3 editor poll at all.

    Since proposal 60 M3 (QBX-407) the format-neutral half is `SPluginSlot`'s
    latency guard (`main/objects/track/CONTRACT.md` inv. 21), which compares
    with the slot's CACHED latency before acting and watches every slot, with
    or without a window. A `kLatencyChanged` reported from outside a host call
    is ALSO recorded on its own flag (`takeLatencyChanged()`, drained by the
    slot's poll through `twVst3Plugin::takeRestartRequest()`); the editor's
    restart bits are untouched by it. The suppression here still matters: it
    is why the `TestLatency` twin's re-report on every reset never reaches the
    slot at all (`qxa.latency_cache_follows` counts 0 looks over fifty resets),
    and why `twVst3Plugin::restart()`, which re-activates inside the same
    window, is not answered by a request of its own making.

54. **ON macOS A `.vst3` BUNDLE IS OPENED AS A BUNDLE, AND `bundleEntry` GETS A
    REAL `CFBundleRef`** (found 2026-08-25 from a user report, fix/mac-vst3-loading).
    The macOS entry point is `bundleEntry( CFBundleRef )`, and the argument is
    NOT optional in practice however much the spec's wording suggests a host may
    skip it: every plugin built on the stock VST3 SDK or on iPlug2 `CFRetain`s
    the reference the moment it is handed one. This loader used to pass `nullptr`
    unconditionally, under a comment claiming plugins "use it only for resource
    lookup" — measured, that SEGFAULTS inside the plugin, with no diagnostic a
    user could act on:

        frame #0: CoreFoundation`CFRetain + 24     EXC_BAD_ACCESS
        frame #1: NassauEQ`bundleEntry + 52
        frame #2: twVst3Module::load()

    `twVst3Module::load` therefore `CFBundleCreate`s the `.vst3` when the path is
    a DIRECTORY, holds the ref for the module's lifetime and releases it in
    `unload()` **after** `bundleExit` (the plugin holds its own retain until
    then). The executable is still brought in by `dlopen` — that half always
    worked, and keeping it makes symbol resolution identical on every platform;
    the CFBundle exists so `bundleEntry` has something real to retain.

    A **FLAT** module — a dylib renamed `.vst3`, which is exactly what the
    in-repo `twtestvst3` fixture is — has no bundle, so `cfBundle_` stays null
    and the call is byte-for-byte the old one. That asymmetry is why the defect
    survived: **the only VST3 fixture in the tree was the one shape for which
    passing null is correct.** `twtestvst3bundle` (macOS only,
    `TWTEST_REQUIRE_BUNDLE`) is the bundle twin whose `bundleEntry` REFUSES a
    null or non-`CFBundle` argument — cleanly, so a test can assert on it rather
    than crash — and `plugins_scan_test`'s ".vst3 macOS BUNDLE load" section is
    the gate.

55. **THE OUT-OF-PROCESS PROBE'S RESULT IS FRAMED, BECAUSE ITS stdout IS SHARED
    WITH A THIRD-PARTY PLUGIN** (same branch). `plugin_probe` carries its JSON on
    stdout and the host parsed the whole buffer. But that process has a plugin
    loaded into it, and plugins write to stdout: measured, an iPlug2 VST3
    (Mangrove) prints a ten-line `BEGIN IPLUG CHANNEL IO PARSER` banner from its
    module initialiser, so `QJsonDocument::fromJson()` saw banner + JSON, failed,
    and the registry recorded a **perfectly good plugin as a FAILED module** —
    sticky in `plugincache.json`, so it stayed missing until someone force-
    rescanned. The probe exited 0 and its JSON was valid; only the channel was
    dirty.

    The result is now wrapped in `TW_PROBE_JSON_BEGIN` / `TW_PROBE_JSON_END`
    (`twpluginscancache.h` — the one header both sides include, so they cannot
    drift) and `parseProbeJson` takes what is between them. Anything the plugin
    prints, before or after, is noise by construction. A buffer with no markers
    falls back to the whole thing, i.e. exactly the old behaviour, so this can
    only ever parse MORE than it used to. Redirecting the plugin's stdout is not
    an option — it writes to the same fd, and a plugin may legitimately want a
    console. Gate: the same "BUNDLE load" section, which probes OUT OF PROCESS
    against a deliberately CHATTY fixture.

56. **A BACKEND NEVER CONVERTS A SIZE; `twEditorSize` IS WHATEVER THE PLUGIN
    SAID** (found 2026-09-21). VST3 states (`iplugview.h:98-100`) that
    `IPlugView` geometry is LOGICAL on macOS and PHYSICAL pixels on Windows and
    X11; CLAP's `gui.h` says the same. `size()`, `constrain()`, `setSize()` and
    `poll()`'s `newSize` pass those numbers through untouched in both backends,
    and the ONE conversion to the host's logical geometry lives on the other
    side of the ABI — `SPluginNativeEditor::hostSizeFor()`, which divides by the
    device pixel ratio on Windows/X11 and does nothing on macOS.

    The ABI used to say the opposite: PHYSICAL PIXELS ALWAYS, backends normalize
    macOS up, so the host would have one convention. Nothing implemented it.
    Both backends passed the cocoa size through — each deferring to "the caller
    that knows the scale" — while the host divided by the dpr on the strength of
    the rule, and every native editor on a 2x Retina Mac came up at half size
    with the plugin's view painting full size inside it and the right and bottom
    of the GUI cropped away (measured against NassauAnalogue: a 944x712 editor
    in a 472x356 window). It never showed on Windows, where the declared
    convention happened to be true.

    A backend that wants to convert here again needs a scale, and the only
    correct one is Qt's `devicePixelRatioF()` for that specific window, which is
    on the far side of this ABI. A second source for it — `NSScreen`, the
    attached view's `backingScaleFactor` — is a second chance to disagree with
    the host about the same number, and the host's copy is the one the window is
    actually sized with. Gate: `plugin_editor_geometry_test`.

57. **A NON-POSITIVE SIZE OR SCALE NEVER REACHES A PLUGIN, AND THIS ABI IS WHERE
    THAT HOLDS** (QBX-119). `twEditorSize::valid()` is this header's own word for
    "a size a plugin may be told", so `setSize()` must check it and `setScale()`
    must reject a non-finite or non-positive factor. The host checks too
    (`main/pluginui/CONTRACT.md`), and the duplication is the point: a second
    host, a test, or a later caller does not get to reopen the hole.

    THIS WAS ASYMMETRIC, AND THE ASYMMETRY WAS THE BUG.
    `twClapEditor::setSize()` always had the check; `twVst3Editor::setSize()` did
    not, and forwarded a `0x0` straight to `IPlugView::onSize()`. That is the
    whole of why the reported crash was VST3-only — the host was handing both
    backends the size of a container that had collapsed to nothing (see
    `main/pluginui/CONTRACT.md` for how it collapsed), CLAP dropped it on the
    floor and VST3 passed it on. An iPlug2/Skia editor told it has no area sets a
    `CAMetalLayer` drawable of `0x0`, gets nil back from `nextDrawable`, and
    dereferences the null `SkCanvas` that follows — `EXC_BAD_ACCESS` inside
    `SkCanvas::restoreToCount`, in the plugin, where no host guard can catch it.

    `std::isfinite` rather than a bare comparison: every comparison against NaN
    is false, so a guard written as the negation of a rejection lets NaN through.

    NOT GATED at this level. Every `plugin_*` qxa case loads an in-repo fixture,
    and reaching these two refusals needs a host that offers a bad value — which
    the host no longer does. The gate that bites is the host-side one,
    `minContainerAtLeast` on `qxa.plugin_native_editor`.

## Aux output buses reach the host (proposal 55 M1)

58. **AN AUX BUS IS RENDERED IN THE SAME `process()` CALL AS THE MAIN BUS AND
    CACHED IN THE SAME PAGE ENTRY** (55 inv. 1). `twPluginSlotProcessor::render(
    ..., &aux )` allocates a SIDE page of the routed width under its own lock,
    fills it from the same calls that fill the main page, stamps it with its bus
    layout (`twOutputPage::auxSlices`) and hands it back; `twPluginInsert` hangs
    it on its own page (`twOutputPage::aux`) before the page is published. Main
    and aux go stale together and are evicted together; there is no second
    cache (inv. 13/15's hazard is not re-created). No component other than the
    insert calls the plugin.

59. **AN UNROUTED SLOT IS UNCHANGED** (55 inv. 2, T8). With the mask empty the
    processor allocates no side page, never calls `setRoutedOutBuses()`, and
    makes exactly the `process()` calls it made before -- the legacy overload on
    the non-automated Direct path. Gated by `plugins_test` (a counting double)
    and the committed goldens.

60. **THE ROUTED MASK IS STATE, AND WHAT IS APPLIED IS WHAT IS RENDERED.**
    `setRoutedOutBuses( mask )` keeps the mask (it outlives a rebuild, a
    missing plugin, a DualMono mapping), but the plugin is told only the buses
    the slot actually renders -- none on DualMono (55 D9: "the plugin's bus b"
    has N candidates), Transparent, Unsupported or Missing. A change of the
    applied mask re-prepares every instance (VST3 may activate a bus only
    there) and RESETS it, and bumps the insert's epoch, so the next render
    hears it from its first frame. The reset is inv. 66's, for the same
    reason: a `prepare()` at an unchanged rate is a no-op in CLAP, and the
    `haveLastEnd_ = false` the change also sets makes the next effect page
    NOT a discontinuity, so without it the DSP state of the last render runs
    into the first frames of the next (QBX-264; gated by `plugins_test` over
    `tw.test.clap.splittail`, a split whose main out is a decaying envelope:
    routed and then unrouted, its silent head is exact zeros and the whole
    main page is byte-identical to a fresh instance's; and by a counting
    double that sees the `reset()`). A change of the ROUTED mask that leaves
    the applied one alone (a DualMono slot) re-prepares and resets nothing.
    A rebuilt slot tells its new instances BEFORE their first `prepare()`.

61. **A BACKEND READS `outBuses[b]` FOR A ROUTED BUS ONLY, AND EVERY CALLER
    PASSES A FULL-LENGTH ARRAY ONCE ONE IS ROUTED.** The ABI always said the
    array has `audioOutBusCount()` entries, but before M1 every caller in the
    tree passed ONE (the legacy overloads, the processor's automation and
    generator paths), which was harmless only because nothing read past entry
    0. Now: a backend reads an aux entry only when its bus is in the mask it
    was given, and while the applied mask is non-zero the processor passes
    `busArrayForChunk_nolock()` (full length, unrouted and side-page-less
    entries null) on every event-aware call, and the CLAP and VST3 legacy
    overloads pass a member array as long as the bus list. A null entry gets
    the backend's own scratch, as every non-main bus always did. VST3
    ACTIVATES exactly the routed aux outputs at `prepare()` (main buses on as
    before); CLAP needs no activation. Gated by `TestSplit`, which writes its
    aux only when activated and reports activation as one frame of tail.

62. **`twPluginAuxTap` READS ONE BUS, THROUGH AN ORDINARY INPUT PLUG, BY THE
    LAYOUT THE SIDE PAGE CARRIES.** One input plug wired to the insert's
    output, so the scheduler plans it like any dependency and the lock order
    stays downstream -> upstream. The width mapping is proposal 55 D4's aux
    table, decided at construction: copy (A == C, a byte copy), spread
    (A == 1), fold (A == 2, C == 1), else REFUSED (silent, logged once,
    `describe()` says `mapping=refused`). A side page that lacks this bus at
    this width, or whose slice would run past it, renders SILENCE and is
    counted (`silentRenders()`); it never reads past the side page (55 T10,
    gated by a race of renders against mask flips: every page is the exact
    aux or silence). The tap caches its own pages against its OWN epoch, like
    every component: a mask change stales the insert, not the tap -- whoever
    re-points a tap (55 M2's mixer pass) must re-wire it, which re-stamps.
    Memory: 256 kB per routed aux channel per cached page of the insert,
    counted in its page statistics (`accountedBytesWithAux`), so
    `describePageMemory` shows it (55 T11).

## Sidechain inputs (proposal 55 M3)

63. **AN INSERT HAS AN OPTIONAL SECOND INPUT, PORT 1, THE KEY, AND UNWIRED IT
    IS NOTHING.** `twPluginInsert::getNInputs()` is 2 (`kKeyPort` = 1). An
    unwired port 1 is a null plug: the base `planPage()` plans no dependency
    for it, the negotiator wires nothing, and the render gathers nothing. The
    chain's series wiring is port 0 only and never touches port 1 (gated: a
    `reorderPlugin()` leaves a keyed insert's plug in place). Re-asserting a
    key after anything that rebuilds a SLOT's wiring is the model's job
    (proposal 55 M4, T4).

64. **AN INSERT IS KEYED THROUGH `setKeySource()` AND NOTHING ELSE.** It wires
    the source's output 0 into port 1 and tells the processor the key's width
    (`setKeyChannels( source->getOutputChannels() )`); null unwires both. A
    bare `setInput( kKeyPort, ... )` wires a plug the processor was never told
    about, and the render ignores it (the gather runs only while
    `keyChannels() > 0`). `setKeySource()` preserves the main input's teardown
    bookkeeping (`parentComponent_` / `myInputIndex_`), which `setInput()`
    otherwise overwrites with the KEY's producer -- after which teardown would
    call `removeInput(1)` on the key's source.

65. **THE KEY MAPPING IS PROPOSAL 55 D4'S KEY ROWS, DECIDED ONCE PER WIRING.**
    For a key of C channels into the plugin's input bus 1 of S channels:
    COPY (S == C, no arithmetic), MEAN (S == 1, C > 1, the sum of the C
    channels divided by C), DUPLICATE (S == 2, C == 1), else REFUSED (silent,
    logged once). A plugin with no non-main input bus refuses too. Like
    routing (inv. 60), a key is defined only on a single-instance mapping of a
    present plugin -- Direct, MonoFold and the generator rows; on DualMono,
    Transparent, Unsupported or Missing the key is UNROUTABLE (55 D9). The key
    width is KEPT through a rebuild, a missing plugin and a DualMono mapping,
    and applied again when it can be. `describeKey()` reports
    `keyChannels=C|busChannels=S|mapping=<copy|mean|duplicate|refused|unroutable|none>`.

66. **AN UNKEYED SLOT IS UNCHANGED, AND A KEYED ONE IS TOLD BEFORE IT IS
    FED** (55 inv. 2). While no key is APPLIED (no wiring, or a refused or
    unroutable mapping) the processor never calls `setRoutedInBuses()` or
    `processBuses()` and makes exactly the pre-M3 calls -- the legacy overload
    on the non-automated Direct path. Applied, every instance learns
    `setRoutedInBuses( 1 << 1 )` and is RE-PREPARED (VST3 activates the bus
    there) and RESET -- the DSP does not continue across a change of key, and
    that needs the explicit `reset()`: a `prepare()` at an unchanged rate is a
    no-op in CLAP, and `haveLastEnd_ = false` resets nothing on the effect
    path (gated: a CLAP duck keyed by a loud key, then unkeyed, is an identity
    from its first frame). The insert's epoch is bumped,
    and every call of a page render goes through `processBuses()` with
    `inBuses[1]` the mapped key for that chunk. The output side of that call is
    exactly what the pre-M3 call would have handed (inv. 61's full bus array
    once an aux bus is routed). A generator's `inBuses[0]` is null. Gated by
    `plugins_test` (a counting double, before and after a key) and the
    committed goldens.

67. **THE KEY IS READ FOR THE PAGE IT BELONGS TO, AT THE WIDTH IT WAS DECIDED
    FOR, OR IT IS SILENCE.** The insert gathers port 1's page at the page's
    own position (`fetchInputPage( 1, startPos )`, zero-padded past its valid
    frames, the main gather's pattern) and hands `render()` the gather and its
    width. The processor feeds it only to that page's run, and only when the
    width matches `keyChannels()`; a key gathered under another width (a
    rewire racing the render), the legacy pull, a generator's pre-roll and a
    live catch-up all feed the sidechain SILENCE, never stale or mis-mapped
    samples. Lock order stays downstream -> upstream: the key page is fetched
    with no lock held, before the processor's mutex is taken.

68. **`processBuses()` IS THE INPUT HALF OF THE ABI, AND ITS DEFAULT IS THE
    EVENT-AWARE CALL.** `twPlugin::processBuses( inBuses, outBuses, ... )`
    forwards `inBuses[0]` to the event-aware `process()` by default (inv. 33's
    identity trick), so a backend that does not override it changes by not one
    instruction. A distinct NAME, not a third `process` overload: the
    generator path passes a literal `nullptr` for `in`, which two pointer
    overloads would make ambiguous. `setRoutedInBuses( mask )` is the input
    twin of `setRoutedOutBuses`. CLAP and VST3 override both and share one
    render body (`processImpl_`): a FED input bus gets the caller's key, every
    other non-main input gets its zeroed scratch back on every call -- the
    pointer `prepare()` left there, so an unkeyed call is unchanged. CLAP
    needs no activation; VST3 ACTIVATES exactly the fed input bus at
    `prepare()`, and `SMARAGD_VST3_NO_SIDECHAIN_BUS=1` suppresses that
    activation while still handing the key -- the deliberately broken host
    path, inv. 31's pattern: `TestDuck` reads its sidechain only when
    activated and reports activation as one frame of tail, and `plugins_test`
    runs it down the broken path and watches it NOT duck. AU keeps the
    default (55 §7). Fixtures: `tw.test.clap.duck` and VST3 `TestDuck`, the
    keyed hard gate of proposal 55 §5.

69. **"STATE CHANGED, NOT A PARAMETER" IS REPORTED THROUGH EACH FORMAT'S OWN
    STANDARD CALLBACK, AND DRAINED BY THE EDITOR POLL (QBX-313).** A plugin
    whose saved per-instance state changes without a parameter moving
    (NassauEQ's analyzer mode) says so the standard way, and the host hears it
    for every plugin that does: VST3 `IComponentHandler2::setDirty(true)` --
    `twVst3ComponentHandler` is ALSO the plugin's `IComponentHandler2`, one
    object and one reference count, listed in `IPlugInterfaceSupport` -- and
    CLAP `clap_host_state::mark_dirty()`, the host now vending
    `clap.host-state`. Both only RECORD an atomic, like every other host
    callback here, and `twEditorFeedback::stateDirty` carries it out of the
    next `poll()`. A VST3 `setDirty` raised from inside a call the host made
    (`setState` above all: a plugin answering a project load) is not reported,
    by the same window as inv. 53's restarts; `setDirty(false)` reports
    nothing, because only the host's own save decides "clean". A mark made
    while no window is open is kept until one opens -- late, not lost -- since
    the poll is the only drain. AU has no such callback at all, and this
    engine has no AU editor. The VST3 handler is gated by `vst3_host_test`;
    the CLAP route end to end, through `tw.test.clap.dirty`, by
    `qxa.plugin_state_dirty_marks_modified`. `twVst3Editor::poll()`'s one line
    copying the flag had no headless gate until QBX-435 (no VST3 fixture has a
    view); `vst3_host_test` now polls a view-less `twVst3Editor`, which reads
    the handler exactly as one over a view does.

    **SINCE QBX-435 A MARK MAY RE-FREEZE THE INSERT AND EVERYTHING ABOVE IT --
    DEBOUNCED, AND ONLY IF THE STATE MOVED** (the author's review of #552,
    convention `plugin-state-mark-debounced-and-compared`). A state change that
    is not a parameter can be AUDIBLE -- a preset picked in the plugin's own
    browser, a mode it does not expose, a sample it loads -- and the plugin's
    DSP follows it at once, so the pages frozen before it kept the old sound:
    measured on main 902da469 with `tw.test.clap.statelevel` (a saved Level
    that is not a parameter, 1 -> 2.5, then `mark_dirty()`), a Play pass and a
    render after the mark both read unity, and the slot was never invalidated.
    `SPluginNativeEditor::onPoll()` now hands every drained mark to
    `SPluginSlot::notePluginStateMark( ms )`, beside QBX-313's modified mark,
    which stays IMMEDIATE:
    - **The window.** A mark opens, or EXTENDS, the slot's single-shot window
      of `plugins/stateMarkDebounceMs` (a per-user ROAMING preference, shell
      inv. 81's look-and-feel group, on the Options dialog's Plugins page;
      default 250 ms, 0..5000, 0 = compare on the next event-loop turn). It is
      read at every mark, so a change applies to the next one. The window is
      the SLOT's, so it runs on after the editor closes.
    - **The compare.** When the window closes the slot fetches the plugin's
      state through the project save's own read (`twPlugin::saveState()` of
      bus 0's instance), hashes it once (FNV-1a 64 and the size), and calls
      `notifyPluginEdited()` -- the latency look, the processor's epoch,
      `invalidateAbove()` -- only if it differs from the BASELINE.
    - **The baseline** is the state at the slot's last freeze or re-freeze,
      whatever caused it: taken when a native editor opens (before the
      plugin's GUI exists -- a mark can only come from that GUI -- and not
      while a window is pending, whose change it might already hold), on
      every `invalidateAbove()` (a knob, a reload, a bypass, a mark's own
      re-freeze) and after `restoreState()`. An invalidation with no editor
      open and no window pending DROPS the baseline instead of fetching (no
      mark can follow it before an editor opens again), so a slot whose
      plugin never marks never pays for a fetch; a compare with no valid
      baseline re-freezes. So a UI-only mark (NassauEQ's analyzer strip), a
      burst of marks, and a change undone inside the window re-freeze
      nothing, and a mark after a knob compares against the knob's state.
    THE COST, measured (`assert-plugin-latency`'s appended `rendered=`,
    `marks=`, `compares=`, `stateRefreezes=`): the fetch and hash of the
    fixtures' 24- and 40-byte CLAP blobs take 2-3 us; NassauDigital's state is
    an 8-byte header by construction (the program and its samples live in the
    model, proposal 56 A3), so the heaviest state reachable through this path
    is no heavier. A third-party plugin that keeps megabytes in its chunk pays
    one fetch per window, plus one per re-freeze while its editor is open (a
    knob dragged in its window: up to the poll's ~30 per second) -- measure
    such a plugin before calling that cheap. A REAL change re-freezes as one
    knob edit does: one invalidation; stopped it renders nothing by itself
    (the next 5 s render re-rendered 262144 frames on the marking insert and
    the one above it, none on another track); playing, the readahead re-makes
    its window at once. The worst plugin there could be, one that marks on
    every poll and changes nothing (`tw.test.clap.dirtyloop`): re-freezing on
    every mark cost 31 invalidations and about 6.5 M re-rendered frames per
    second on one insert; debounced and compared it cost 127 marks over 4 s of
    open window and playback, NO invalidation, no extra rendered frame, and
    ONE compare after the window closed. The price of the debounce: a plugin
    that marks at least once per window for as long as its editor is open
    defers the compare -- and an audible change it made -- until it stops.
    VST3 `setDirty` takes the same route: `twVst3Editor::poll()` copies it
    into the same `stateDirty` field, which `vst3_host_test` gates over a
    view-less editor. VST3 `restartComponent( kParamValuesChanged )` alone
    and CLAP `params.rescan( CLAP_PARAM_RESCAN_VALUES )` are not marks; since
    QBX-450 they take the same window and compare by a field of their own
    (inv. 75).
    Gated end to end by `qxa.plugin_state_edit_frozen_pages` (three
    `tw.test.clap.statelevel` inserts, a mark each -- stopped then Play, while
    playing, stopped then render -- all over pages frozen before the mark, the
    change heard after the window, one mark, one compare, one re-freeze each)
    and `qxa.plugin_state_mark_debounce` (a UI-only mark, a change undone, a
    burst, a knob inside the window, window 0, a 3 s window not heard before it
    closes and heard after, the option as the Options page shows it).

70. **AN OPEN EDITOR'S POLL FLUSHES A PROCESSING INSTANCE ON EVERY TICK, ASKED
    OR NOT (QBX-226).** A CLAP plugin asks for a flush only while it is NOT
    processing: `clap/ext/params.h` says a processing plugin's edits ride out on
    `process()`, and iPlug2 (`IPlugCLAP::FlushParamsIfNeeded`) -- every Nassau
    plugin -- skips `request_flush` between `start_processing()` and
    `stop_processing()`. This engine starts processing at `prepare()` and stops
    at teardown, and calls `process()` only to freeze a page it has not frozen.
    So a knob turned in such a plugin's window moved its DSP at once while the
    edit stayed inside it for as long as no new page was rendered: with the
    transport stopped, or over a region already played or rendered, the frozen
    pages were served with the old sound, the model never heard of the edit,
    and nothing staled them. Measured on main a24ab518 with
    `tw.test.clap.guiproc`: unity gain through a render, a playback pass and a
    second render after its knob set 2.5; the edit came out only when a render
    reached a page that had never been frozen, and the pages then disagreed
    with each other. `twClapPlugin::guiDrain()` therefore calls
    `params->flush()` on every poll while `processing_` is set, under the same
    `try_lock` of `guiMutex_` as invariant 49's flush, and on the plugin's
    request as before. A flush that finds nothing queued costs the plugin one
    call per 33 ms per open window and changes nothing; with no window open
    there is no poll and no flush, so every render stays as it was. Gated by
    `plugins_test` (a poll of `tw.test.clap.guiproc` carries the gesture out
    with no render, and so does one of `tw.test.clap.gui`'s `set_size` route)
    and end to end by `qxa.plugin_gui_edit_frozen_pages` (three such inserts,
    a knob each: stopped then Play, while playing, and stopped then render, all
    over pages frozen before the knob).

71. **A LIVE THREAD RENDERING A PROCESSOR IT DOES NOT OWN IS COUNTED (QBX-454).**
    `render()` reached on a live thread (`twRtThreadGuard::onLiveThread()`:
    the pump or its tail worker) while the slot is NOT live-owned bumps the
    process-wide `liveReleasedRenders()` (one log line per slot) and renders as
    before - refusing would be a hole where the old tail used to play. It is
    the READER of the author's `handback-tail-is-pre-rendered-no-second-
    renderer`: before design S the disarm released the departing members and
    the pump went on rendering them as the tail on every block between the
    freeze path's pages (each a reposition there: QBX-445's ring-side step,
    QBX-440's late blocks). Now the tail worker renders them while they are
    still owned and nothing live touches them after the release, so a
    top-level hand-back while playing counts 0. The monitor sums it over the
    hand-backs alone (from each tail's pre-render to its end: describe()'s
    `tailReleasedRenders=`), and the hand-back cases assert that 0 (shell inv.
    97 item 3 (k)); the sabotage that makes the pump render the tail as before
    counts it. `assert-render-policy liveReleasedRenders=` bounds the raw
    process-wide count. NOT a product-wide zero, and not asserted as one: a disarm
    that hands back AT ONCE (a folder's child while the folder stays live, a
    pass that also arms, a stopped transport) still releases before the pump
    has adopted the plan without the member, so the pump may render it for up
    to one block - the window the pre-rendered tail closes for the top-level
    hand-back only. Counted with `liveOwnedRefusals()` by
    `resetLiveOwnedCounters()`.

72. **A LIVE-OWNED EFFECT STARTING A FRESH RUN IS RESET, AND A LATENT ONE IS
    REFILLED FROM ITS OWN INPUT (QBX-442).** In `render()`'s positional effect
    branch, a live-owned slot with no continuity (`setLiveOwned()`, a restart
    honoured by the latency poll - deactivate + activate + reset -, a
    re-prepare, the pump's `forgetContinuity()`) resets its instances - it
    never carries on from whatever its buffer held; after a restart, whose
    own reset stands, not a second time (inv. 73 (a)) - and, when the caller
    hands a `twLiveInputHistory`, pre-rolls the effect over min(K, frames())
    frames of it, K = `effectPreRollLength()` (inv. 40's formula), the output
    discarded, chunk by chunk (`refillEffect_nolock()`). The history is read
    under the slot's own lock, only when the slot itself decides the refill,
    so a restart between the pump's decision and the render cannot slip
    through. The pump hands the insert's D13 BYPASS LINE (proposal 60 M10:
    fed the insert's input on every block), and only the frames of the
    current timeline (`DelayLine::timeline`, zeroed at a seek: playback inv.
    24); never in its chain pre-roll, whose positions are not the line's
    newest. A frozen caller hands none, and its render is unchanged: the
    branch is gated on `liveOwned_`. A zero-latency live effect is reset
    there too (it used to continue the last frozen page's state).
    Measured before: a same-value Latency re-report while Flip was LIVE made
    the poll restart the live-owned processor and Flip was silent exactly
    4800 frames each time. Counted: `liveRefills()` (process-wide, reset by
    `resetLiveOwnedCounters()`). Gates: `playback_test` "QBX-442" (2),
    `live_latent_rearm_siblings` (A).

73. **A RESTART NEVER LEAVES A LATENT EFFECT EMPTY MID-RUN, AND NEVER LOOPS
    (QBX-476).** Two halves of one rule, both about the restart the latency
    poll honours (proposal 60 D7, `rereadLatency_nolock()`: deactivate + activate
    + reset, continuity forgotten), which may land between any two renders.
    (a) **A RESET OF CLEAN INSTANCES IS NOT REPEATED.** `instancesClean_` is
    true from `resetInstances_nolock()` until the next process() through the
    instances (`runChunked_nolock()` / `runGenerator_nolock()`), false after
    a rebuild or a re-prepare. The resets a FRESH RUN makes - the effect
    pre-roll's (inv. 40), the live refill's (inv. 72), the generator's
    reposition - go through `resetInstancesIfUsed_nolock()`, so the run
    after a restart is not reset a second time. That second reset was
    outside the restart's echo drain, and an iPlug2-style plugin (and
    `tw.test.clap.latency`) asks for a restart on every reset: restart ->
    fresh run -> reset -> request -> restart, at every poll, for as long as
    an effect was live (every ~100 ms; the pump refilled it each time). The
    reset a DISCONTINUITY makes (a page that does not start where the last
    one ended) is unchanged, and so is the convention
    `clap-request-restart-honoured-echoes-ignored`: that reset's re-report
    is still answered by one restart.
    (b) **A PRE-ROLL DECIDED BEFORE A RESTART IS ASKED FOR AGAIN.** The
    insert asks `effectPreRollFrames()` before it gathers its input, then
    renders the upstream page (an instrument's whole page) and only then
    calls `render()`; a restart in that window empties the effect and makes
    the page a fresh run with no pre-roll input - rendered without one, the
    page began with `latency` frames of silence. `render()`'s
    `preRollWanted` (passed by `twPluginInsert`) hands such a page back
    unrendered and unchanged (no reset, no continuity, `renderedFrames()`
    not counted, `out` zeroed) with the length it needs; the insert gathers
    it (the window's pages are in the plan, inv. 40) and renders again,
    passing null, so a second race renders without, as before. Counted:
    `preRollRetries()` (process-wide, a delta). Measured before, on main
    2b5c952f: `live_flip_staying_latent` (C) failed 1 in 12 quiet runs with
    Flip's channel silent 9600 frames at 257344 - the page at 262144 read
    4800 ahead, rendered after a restart with "no pre-roll input (9600
    frames wanted, 0 handed)". Gates: `test_plugin_insert` "QBX-400"
    (QBX-476 block, a restart landing inside the upstream render) and
    `playback_test` "QBX-442" (the QBX-476 step after (2)).
    (c) **THE LIVE PUMP'S CHAIN PRE-ROLL IS RUN AGAIN ACROSS A RESTART**
    (playback inv. 25): `restartsHonoured()` counts every restart honoured,
    process-wide, and the pump compares it across its pre-roll.

75. **A VALUES REPORT IS A PRESET THE PLUGIN LOADED ITSELF: DEBOUNCED,
    COMPARED, AND NEVER AN ECHO OF THE HOST'S OWN CALL (QBX-450).** The other
    standard way a plugin says its sound changed under the host is "re-read
    my parameter values": VST3 `restartComponent( kParamValuesChanged )`
    (alone or beside other flags), CLAP `clap_host_params::rescan(
    CLAP_PARAM_RESCAN_VALUES )` (or `_ALL`). Before QBX-450 the first was
    dropped by `twVst3Editor::poll()` and the second recorded and never
    consumed, so a preset reported only that way left the frozen pages on the
    old sound (measured with `tw.test.clap.rescanlevel`, Gain 1 -> 2.5 inside
    the plugin and then `rescan(VALUES)`: a render after it read unity).
    The author's decision (2026-12-19) is #552's route, not a re-freeze on
    every report:
    - **The backends report it on `twEditorFeedback::paramValuesChanged`**,
      drained by the editor poll like `stateDirty` (kept until a window
      opens). The CLAP backend RE-READS its parameter mirror when it drains
      one (after the poll's flush, so a host edit still queued reaches the
      plugin first), as the spec asks: `getParam()`, the slider list and a
      later full resync (`resyncAll_`) would otherwise carry the pre-preset
      values. The VST3 backend's mirror is NOT re-read on this report (not
      in QBX-450's scope; `twVst3Editor` has no route to it): its
      `getParam()` may show a pre-preset value until the next edit, while
      the state compare and the re-freeze are format-neutral.
    - **Never from the host's own call.** A report raised on the thread that
      is inside a call the host made is not recorded: VST3 through inv. 53's
      `twVst3HostCallScope` (prepare, deactivate, reset, restart, state load);
      CLAP through `twClapPlugin`'s own per-thread window over `prepare()`,
      `deactivate()`, `restart()`, `reset()`, `loadState()` and `saveState()`
      (the last so the slot's own compare, which reads the state, cannot feed
      itself). The CLAP drop is logged (`params.rescan(0x..) inside a
      host-initiated call; not reported`, debug). This is inv. 53's livelock
      shape again: `reset()` runs at every out-of-order page, and a plugin
      answering it with a report that re-froze the slot would re-provoke it.
      INFO- or TEXT-only rescans change no sound and are not reported.
    - **The app takes the state mark's window and compare**
      (`SPluginNativeEditor::onPoll()` -> `SPluginSlot::
      notePluginValuesChanged()`): the same `plugins/stateMarkDebounceMs`
      window, opened or extended by a report or a mark, and one compare of
      the plugin's state against the same baseline when it closes; only a
      real difference re-freezes the insert and everything above it. So
      routine traffic re-freezes nothing -- JUCE's default
      `updateHostDisplay()` (its change details default to "program changed",
      which its VST3 wrapper sends as `kParamValuesChanged`), Dexed's setup
      report, a plugin that reports on every flush -- and a report the plugin
      DEFERS past the host's call (iPlug2-style), which no window can
      recognise, costs one compare. Counted on `describeLatency()`'s appended
      `valueReports=`. It writes no automation, and it does not mark the
      project modified AT THE REPORT (unlike a state mark, QBX-313).
    - **A real change marks the project modified (QBX-479; the author,
      convention `plugin-values-report-marks-modified-on-real-change`).**
      When a window that held a values report closes and its compare finds a
      REAL difference -- the state fetched, a valid baseline, and hash or
      size differ -- the SLOT marks the project modified through
      `SAppContext::markProjectModified()`, which `SApplication` answers with
      QBX-313's own call (`SActionHistory::markModified()`,
      `QUndoStack::resetClean()`): NO undo step, the plugin owns the state,
      exactly as a state mark. It is raised at the compare and from the slot,
      so an editor closed inside the window does not lose it. A compare that
      finds nothing never marks, however many reports the window held, and
      neither does one with no baseline (it re-freezes only because it
      cannot tell; a report arrives only through an open editor, which takes
      the baseline, so in practice only a slot with no live instance compares
      without one). A report answering the
      host's own call never reaches the slot (above), so it cannot mark.
      The difference in TIMING from a state mark's immediate mark is
      deliberate: a state mark is the plugin saying "my saved state changed",
      a values report is routine traffic for JUCE. Counted on
      `describeLatency()`'s appended `valueMarks=`.
    - **Measured senders** (source, not binaries; no JUCE or Dexed plugin is
      installed on the measuring machine): iPlug2, so every Nassau plugin,
      sends neither -- its VST3 half raises only `kParamTitlesChanged` and
      `kLatencyChanged`, its CLAP half never calls `params.rescan`. The
      Steinberg SDK samples (mda DX10/JX10/Piano/EPiano, programchange) send
      `kParamValuesChanged` from `setParamNormalized()` of their program
      parameter -- also when the HOST sets it, outside any host-call window:
      the host edit has already re-frozen and re-taken the baseline, so the
      compare finds nothing new, except on a VST3 plugin whose processor state
      catches up only at its next `process()` (one extra re-freeze per such
      edit, bounded: nothing re-raises the report).
    Gates: `vst3_host_test` (the VST3 poll reports it, once; not from inside a
    host-call scope; beside another flag it is both), `plugins_test`
    "QBX-450" (CLAP: reported with the mirror re-read; not from activate,
    reset, restart or state load; once per poll from a flush),
    `qxa.plugin_param_values_rescan` (heard after the window, one compare, one
    re-freeze, the project modified with no undo step; a report on every poll
    re-freezes nothing and leaves a saved project clean) and
    `qxa.plugin_param_values_rescan_no_livelock` (a report answering every
    reset during playback never reaches the slot; one invalidation; a reset
    qbx provokes after a save leaves the project clean).

76. **A RE-CHASED GENERATOR'S OLD RUN IS RENDERED ON FOR ITS FADE-OUT, AT ITS
    OLD LAG (QBX-482; playback inv. 33).** When the pump hands a staying
    live-owned generator whose lag moved to its join worker, the worker's
    first render is a reposition (reset, chase, pre-roll at the NEW lag), so
    the sound the track had must fade out on the pump before that.
    `renderLiveFadeOut( out, len, startPos, rate, lag )` renders the
    continuation of the slot's current run: under the lock, for a live-owned
    generator on a live thread at the prepared rate with continuity, and only
    when `startPos - lag` is exactly `lastEnd_` (the OLD lag; anything else
    returns false untouched), it runs the generator over `len` frames with no
    input, the feed's events at their real offsets (`liveTx_.feedEnabled`)
    and NO live source (it drains a ring whose events belong to the worker's
    run), and advances `lastEnd_`. The pump then forgets the processor's
    continuity, so the worker's render repositions it - one renderer at a
    time, the worker's from the post on. Counted in `renderedFrames()`.
    Gates: playback_test "QBX-482" (the fade-out's largest step < 0.01,
    the heavy generator reset once; a light re-chase bit-identical, which
    the fade-out's render does not disturb because the worker's reposition
    starts the run over).
