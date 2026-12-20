# tw/devices — CONTRACT

Purpose: platform I/O. AudioBackend (callback-pull output) and AudioInput
(capture) plus the WASAPI/ALSA/CoreAudio/Null/Capture implementations; and,
since proposal 37 P7a, the MIDI half — MidiOutput/MidiInput plus the
WinMM/CoreMIDI/ALSA-sequencer/Capture/Null implementations and MidiOutScheduler,
the one thread that puts MIDI bytes on the wire at their due time.

Public headers: audio_backend.h, audio_input.h, audio_ring.h, null_backend.h,
capture_backend.h, midi_output.h, midi_input.h, midi_out_scheduler.h,
capture_midi.h, null_midi.h, precise_waiter.h (since QBX-214) and the
per-platform AUDIO backend headers.
Platform *_input.h, file_input.h and every platform MIDI
header (winmm_midi.h, coremidi_midi.h, alsa_seq_midi.h) are PRIVATE (src/).
audio_ring.h is public because the ring's contract IS the input contract and
because a gate has to be able to test the class directly.

Depends on: tw/core. Platform SDKs (ole32/avrt/winmm/ALSA/CoreAudio/CoreMIDI)
are PRIVATE link deps; QBX_* backend defines are PRIVATE compile definitions.
Forbidden: tw/graph and above — a backend moves buffers, it does not know
components. MIDI knows nothing of tw/events either: the wire carries BYTES, and
the model-to-bytes conversion belongs to the app's pump (proposal 37 P7b).

Invariants:
1. The render callback runs on the BACKEND'S thread: THREADING.md rule 1
   applies to everything reachable from it.
2. openDevice/startOutput/stopOutput/closeDevice are blocking control-plane
   calls (UI/worker thread), never called from the callback.
3. stopOutput() guarantees NO CALLBACK IS IN FLIGHT OR FORTHCOMING when it
   returns — callers rely on this for teardown ordering. On WASAPI/ALSA/
   CoreAudio that is a thread JOIN, because the callback thread is ours. On
   ASIO IT CANNOT BE: the callback thread belongs to the DRIVER and there is
   nothing to join, so the guarantee is met by an atomic callback-depth FENCE
   spun after ASIOStop() returns (`AsioDevice::fenceCallbacks_`). The fence is
   CAPPED at 2 s and logs rather than hanging, because a misbehaving driver
   must not take the UI thread with it.
   THE FENCE ALONE IS NOT ENOUGH, and this is the part to keep: waiting cannot
   deliver the "forthcoming" half of the promise, because nothing stops a
   driver-owned thread entering the trampoline once more after ASIOStop()
   returns. So a GATE (`acceptCallbacks_`) is cleared BEFORE ASIOStop and a
   late callback is turned away at the top of `render_()` having touched
   nothing. Measured on a US-16x08 through `audio_backend_probe`: the gate
   turns away a callback in **2 runs out of 5** — real, and intermittent.
4. Device ids are backend-native strings; "default"/empty = system default.
   ON WINDOWS THEY ARE ALSO NAMESPACED (proposal 35 Phase 2, `asio_id.h`):
   `asio:<clsid-or-name>` selects an ASIO driver and everything else — a
   `wasapi:` prefix, a bare endpoint id, an unrecognised string — routes to
   WASAPI. THE BARE FALLBACK IS LOAD-BEARING: every `audio/deviceId` written
   before the dispatcher existed is a bare endpoint id, and it must keep
   working. The `wasapi:` prefix is ACCEPTED but NEVER EMITTED — enumeration
   returns WASAPI ids exactly as it always did, because the device picker
   matches its menu entries against the current device string VERBATIM, so
   prefixing would leave a returning user's selection matching nothing and the
   UI check-marking the wrong device.
5. createAudioBackend()/createAudioInput() choose the platform impl via the
   QBX_* defines; adding a backend touches this module + CMake only. On
   Windows `createAudioBackend()` returns a DISPATCHER (`WinMultiBackend`)
   that merges both device lists and routes by id, so twSpeaker still builds
   one backend in its constructor and switching worlds is a device-id change.
   The dispatcher NEVER falls back silently: an `asio:` id that fails to open
   is an error, because a user who chose ASIO and was quietly given shared-mode
   WASAPI would be listening to the thing they picked ASIO to avoid.
6. SMARAGD_AUDIO_BACKEND (capture|null|default) outranks the platform choice
   in createAudioBackend(). It is read ONCE, inside twSpeaker's constructor —
   which is why the selection is an environment variable and not an argument:
   there is no call site between SApplication's constructor and the backend.
   A --test-case run sets it to `capture` before SApplication exists, unless it
   is already set (an explicit setting always wins, in both directions).
7. CaptureBackend pumps the render callback on a REAL-TIME PACED clock
   (sleep-until-deadline, SMARAGD_CAPTURE_SPEED multiplies it) and never waits
   for audio to become available. A virtual clock would remove exactly the
   pressure the playback tests hunt — the callback arriving before the page is
   ready. Falling behind re-anchors the deadline and logs once; it never
   sprints to catch up.
8. CaptureBackend keeps EVERY frame of a block, including the tail after a
   short pull, because the device would have consumed the whole block. Dropping
   it would compress the recorded timeline and silently move every later frame,
   which is precisely what a position decode exists to catch. The recording is
   cleared by startOutput() (so captured frame 0 is the current playback
   session's first frame) and SURVIVES closeDevice() (a case dumps it after
   stopping). It is capped at kMaxCaptureSeconds, and frames past the cap are
   counted in droppedFrames rather than silently discarded.
9. CaptureBackend ALSO logs {hostTimeNs, firstFrame} per block it keeps
   (capturedBlockLog / frameAtHostTime, piecewise linear). That log is the
   INDEPENDENT clock a MIDI-out assertion is measured against (proposal 37 D6,
   review #12): the MIDI capture port records host times only, so the map from
   host time to project frame comes from the audio pump, which knows nothing of
   the pump under test. It is stamped with MidiOutScheduler::hostNowNs() — the
   SAME steady clock — and cleared with the recording. A block past the cap is
   not stamped: a log entry for a frame the recording does not hold would map
   host times onto an index no decoder can reach. SMARAGD_CAPTURE_SPEED != 1
   still works (the log is empirical), but it changes what a project frame means
   in wall-clock terms, so MIDI-out cases run at 1.0.
10. CaptureBackend LISTS TWO ENDPOINTS, `capture` and `capture-b`, identical
   but for the id, and records the id each openDevice() NAMED
   (lastDeviceName(); any id opens, a test starts on `default`). It is the seam
   for "which output device is the device session on" (QBX-387): a case
   switches the device as Options does (`set-output-device`) and asserts the
   name (`assert-output-device device=`). Because an open clears the
   recording, the capture after a switch is the new device's audio.

--- MIDI (proposal 37 P7a) ---

10. MIDI out is emitted at PLAY time by MidiOutScheduler's thread, never at
    freeze time. This is the metering lesson (proposal 34) verbatim: pages are
    frozen ~1.4 s ahead of the playhead and by renders that have no playhead at
    all, so anything derived at freeze time describes the future. The app's pump
    (P7b) reads the playhead and enqueues; a render emits nothing.
11. enqueue() is SINGLE-PRODUCER through a lock-free ring; that producer is the
    app's main-thread pump. flush()/panic()/start()/stop() are control-plane
    calls from the same thread. A second producer corrupts the ring silently.
12. The scheduler thread and every device thread are Qt-FREE and joined
    directly (THREADING.md rule 1). Nothing in this module may emit a signal,
    touch a QObject, or own a thread_local with a non-trivial destructor.
13. Timing granularity is ~1 ms, and EVERY PLATFORM NEEDS SOMETHING SPECIFIC TO
    GET IT. When a backend supportsTimestamps() (CoreMIDI, ALSA-seq queues) the
    scheduler hands off early and the driver does the pacing instead; otherwise:

    - **Windows** needs a HIGH-RESOLUTION waitable timer, not timeBeginPeriod(1)
      alone. Measured on this repo's box, a condition_variable wait rounded up
      to the 15.6 ms system tick with the period request in force.
    - **macOS** needs the sender thread to hold a THREAD_TIME_CONSTRAINT_POLICY
      (`devices/src/mac_thread_deadline.h`), because macOS coalesces timers by a
      PROPORTION of the requested sleep. Measured worst overshoot of a plain
      `condition_variable::wait_until`, 20 repetitions each:

      | requested | 1 ms | 5 ms | 10 ms |
      |---|---|---|---|
      | default | 0.272 | 1.337 | 2.544 |
      | QOS_USER_INTERACTIVE | 0.280 | 1.289 | 3.896 |
      | TIME_CONSTRAINT | 0.041 | 0.061 | 0.028 |

      So a 12.5 ms MIDI period landed 1-3 ms late and `devices_midi_test`
      measured a worst |sent - due| of ~5 ms against its 5 ms bound — failing
      most runs but not all, which is what a bound sitting inside a
      distribution looks like. With the policy: **0.032-0.075 ms, and late() ==
      0 of 16**. `devices_input_test` went from 5.02-9.85 ms to 0.031-0.042 ms
      against its 2 ms bound.

    **THE BOUNDS THEMSELVES ARE NOT PLATFORM-CONDITIONAL, AND MUST NOT BECOME
    SO.** QBX-118 assumed the 5 ms and 2 ms figures were Windows numbers to
    widen for macOS; they were honest, and the code was slow. Two things that do
    NOT fix it, measured so they are not tried again: raising the QoS class (the
    table above), and swapping the primitive for `mach_wait_until()`
    (0.273 / 1.287 / 2.555 ms — the coalescing is applied to the THREAD, not to
    the call). A failed policy request is logged and ignored: the pacing is then
    as coarse as it was before, never wrong.
14. flush() DISCARDS the queue rather than pushing it out — at a stop or a
    locate the queued future belongs to a playhead that no longer exists, and a
    note-on that escaped afterwards would be a stuck note. stop() discards for
    the same reason. panic() flushes first, then sends CC64=0 + CC123=0 per
    selected channel.
15. Overload is BOUNDED and COUNTED at two places, never queued without limit:
    the ring refuses when full, and the sender caps its pending list at
    kRingSlots by dropping the furthest-future messages. Both count in
    dropped(); a message longer than kMaxMessageBytes is refused, never
    truncated.
16. The CAPTURE MIDI port records {hostTimeNs, port, bytes} and nothing else —
    specifically NOT the due time it was asked for, because the difference
    between the two IS the measurement. It reports supportsTimestamps() ==
    false on purpose: reporting true would make the scheduler hand off early
    and the recorded instant would become the handoff instant.
17. createMidiOutput()/createMidiInput() select by SMARAGD_MIDI_BACKEND
    (winmm|coremidi|alsaseq|capture|null|default) ahead of the platform, exactly
    like SMARAGD_AUDIO_BACKEND; an unknown value warns and falls back to the
    platform, never to a null pointer. A --test-case run is intended to default
    to `capture` (set in main.cpp before SApplication exists, unless it is
    already set — the app half is P7b). Unlike the audio variable it is read per
    call, because a MidiOutput is minted where a caller CAN pass a name, hence
    the explicit createMidiOutput(backend) overload.
18. Virtual ports exist on CoreMIDI (MIDISourceCreate/MIDIDestinationCreate) and
    ALSA-seq (every application port is one); WinMM has no such concept and
    createVirtualPort() returns FALSE there — a UI must gate on that return, not
    on the platform. loopMIDI-style loopback drivers appear as ordinary devices.

--- INPUT (proposal 21 L0) ---

19. EVERY capture device has a THREAD and a RING, and read() is a POP.
    The thread waits on the device's own event (WASAPI: a client initialised
    with AUDCLNT_STREAMFLAGS_EVENTCALLBACK + SetEventHandle; ALSA:
    snd_pcm_wait; the file backend: a paced high-resolution timer; CoreAudio:
    the AVAudioEngine tap, which is already such a thread and is not ours to
    create) and pushes the WHOLE packet into an SPSC AudioRing. It takes no
    lock — stopCapture() joins it while holding the object's mutex, so a
    capture thread that wanted that mutex would deadlock the stop — and the
    handles it uses are created before it starts and released after it is
    joined.
    What this replaced: read() WAS the device poll, and WASAPIInput::read()
    copied min(packet, caller's buffer) and then released the WHOLE packet, so
    every frame past the caller's buffer was DROPPED and the recorded timeline
    silently compressed (design 21 §1 F7). Separating "what the device gave us"
    from "what the caller asked for" is the only shape in which that cannot
    happen; the tail now costs latency, never audio.
20. The ring never overwrites unread frames. A push that does not fit takes
    what fits and COUNTS the rest in overrunFrames(): in SPSC the consumer may
    be mid-copy out of exactly the oldest frames, so "drop the oldest" is a
    data race, not a policy. A dropped frame is a number a test can assert on;
    a corrupted one is not. A SHORT pop counts an underrun, an EMPTY one does
    not — an idle device with nothing to give is the normal case, not a hole.
21. ONE producer, ONE consumer, and reset()/clear() are CONTROL PLANE. The
    consumer is whichever thread calls read() — RecordingSession's worker
    today, proposal 21 L1a's pump later, never both at once. openDevice /
    startCapture / stopCapture / closeDevice come from one thread, as they
    always have.
22. SMARAGD_AUDIO_INPUT_BACKEND (file:<wav> | null | default) outranks the
    platform choice in createAudioInput(), exactly as SMARAGD_AUDIO_BACKEND
    does for output — but it is read PER CALL, because unlike the speaker's
    backend an AudioInput is minted at several call sites. An unknown value
    warns and falls back to the platform, never to a null pointer. A
    --test-case run defaults it to `null` (main.cpp, unless already set): a
    headless suite must not open the developer's microphone, and what a real
    input delivers is whatever is in the room and therefore not assertable.
    The <wav> of `file:<wav>` is a UTF-8 path, opened through tw/core's
    twFopenUtf8 (QBX-399): a bare fopen reads it in the ANSI code page on
    Windows.
23. FileAudioInput is a REAL device, paced in REAL TIME, at MMCSS priority.
    Blocks of 1024
    frames, due at t0 + (i+1) * period on MidiOutScheduler::hostNowNs() — the
    same steady clock CaptureBackend stamps its blocks with, so a case can map
    what it sent onto what it heard — through the same kind of high-resolution
    waitable timer inv. 13 exists for. The reason is inv. 7's verbatim: a clock
    that handed the whole file over at once would remove exactly the pressure
    (the consumer arriving before the frames do) that a live-input case is
    looking for. Block i is delivered one period AFTER its start, because a
    device cannot hand over audio it has not recorded yet. Its WAV reader is
    hand-rolled ON PURPOSE: libsndfile lives behind tw_sources/tw_sinks, and
    reaching for it here would make the platform I/O layer depend on the codec
    stack for the sake of a fixture. Its capture thread takes MMCSS "Pro Audio"
    exactly as the WASAPI RENDER thread does, and on macOS the time-constraint
    policy of inv. 13 for the same reason — it is standing in for a device,
    and without the promotion an ordinary desktop scheduling hiccup shows up as
    delivery jitter the real thing would not have had (measured: roughly double,
    with outliers past 3 ms). It also keeps a per-block PUSH-TIME log, the file
    backend's analogue of inv. 9's block log and for the same reason: pacing is
    a wall-clock property, so the only way to hold it to a number is to record
    when delivery actually happened. The capture loop runs on a PacerClock
    (QBX-473): the thread's is the host clock and the PreciseWaiter, and
    runPacerForTest() runs the same loop on a caller's fake one, so the
    schedule's arithmetic is gated without a scheduler in the number. Before
    it is opened, listDevices() reports
    the WAV header's channel count, not the config's placeholder 2 (QBX-457: a
    picker is sized from the list), and SMARAGD_AUDIO_INPUT_DEVICE_ID renames
    the id it lists (default `file`): `capture` pairs it with the capture
    output as ONE duplex device, which is what lets the Options page's loopback
    measurement -- it refuses two devices -- run headless through the real
    dialog. openDevice() accepts any id either way.
24. PreciseWaiter (tw/devices/precise_waiter.h) is MidiOutScheduler's wait,
    extracted for the second paced thread. The scheduler still owns its copy: it
    is on the MIDI timing gate, and re-pointing a green measured path at a new
    class buys nothing. This is the form a future consolidation takes, not that
    consolidation. PUBLIC since QBX-214, for the third waiter: tw/playback's
    LiveGraphPump, whose idle nap was a sleep_for(2 ms) that Windows returned
    after the 15.6 ms tick — longer than the pump's whole lead at a 256-frame
    ASIO block (playback inv. 16a).

--- ASIO (proposal 35 Phase 2; the input half is Phase 3) ---

25. AT MOST ONE ASIO DRIVER IS LIVE PER PROCESS, and that is forced by the ABI
    rather than chosen: ASIO's callbacks carry NO context pointer, so a
    process-global "active device" is the only expressible shape and a second
    driver would silently steal the first one's callbacks. `AsioDeviceRegistry`
    makes it explicit — the same driver is SHARED (which is what will let a
    Phase 3 recording start without restarting playback), a different one is
    REFUSED with a message the UI can show. Driver start/stop is REFCOUNTED
    across the facades for the same reason.
26. THE OUTPUT HALF OPENS TWO CHANNELS AND REPORTS TWO, never the driver's
    output count. It is the shipped device rule — monitoring is stereo
    (`twSpeaker`, proposal 36 B5) — and it is what keeps a monitor mix off an
    8-out interface's headphone amps and outboard sends, which is where
    `twmonitor::interleave`'s `c % 2` fan-out would otherwise put it. A wider
    project still RENDERS its full width to a file; reaching physical outputs
    3.. needs an output-routing model and is a later proposal.
27. BOTH CALLBACK ENTRY POINTS LAND IN ONE BODY. We answer
    `kAsioSupportsTimeInfo` with 1, and a driver that honours it never calls
    plain `bufferSwitch` again — measured on a US-16x08 via `asio_probe
    --no-timeinfo`: 0/322 with the offer, 357/0 without it. Implementing only
    the one the design's prose names would be a silent dead stream on every
    modern driver.
28. LATENCIES ARE READ AFTER setSampleRate AND createBuffers, and again after
    any rate change — never cached from open. Measured on a US-16x08: output
    latency 702 frames at 44100 and 735 at 48000. The number feeds
    `AudioConfig::outputLatencyFrames`, hence the app's heard conversion
    (`SApplication::heardLatency()`, the device term beside the live lane's
    backing delay; `meterLatencyFrames()` until proposal 60 M11), hence every
    position the meters, the drawn playhead, the MIDI-out pump and both
    recorders compensate with.
29. THE CALLBACK OBEYS THREADING.md rule 1 like any other: no locks, no
    allocation, no logging. Scratch is sized at createBuffers time; a rate
    change and a reset request LATCH into atomics and are reported from the
    control plane; the device reopens on the next Play (declared debt — there
    is no live renegotiation). An unsupported sample type (MSB, DSD) is
    refused AT OPEN, so the callback never meets one.
30. THERE IS NO SECOND SPSC RING. Proposal 35's file table lists an
    `spsc_ring.h` for the input half; it was written and DELETED, because
    `audio_ring.h` is already a lock-free SPSC ring with no mutex in it and is
    already driven by the WASAPI, ALSA and file capture threads — the same
    shape an ASIO `bufferSwitch` has. Phase 3 uses `AudioRing`. Note that the
    deleted one had reintroduced exactly the bug inv. 20 forbids: it dropped
    the OLDEST frames on overflow, which needs the producer to move the
    consumer's index, and the threaded test caught it reordering.

--- ASIO INPUT / full duplex (proposal 35 Phase 3) ---

31. FULL DUPLEX IS ONE DEVICE, NOT TWO. `AsioBackend` and `AsioInput` acquire
    the SAME `AsioDevice` from the registry, so there is one `IASIO`, one
    `createBuffers`, one callback and ONE CLOCK. That last one is the whole
    reason ASIO matters for recording: capture and render cannot drift, which
    is exactly the failure the Windows endpoint sample-rate trap produces (see
    CLAUDE.md). Start/stop is REFCOUNTED — a recording started while playback
    runs does not restart the driver, a recording alone runs it with the
    output half emitting silence, and closing one facade leaves the other's
    stream untouched.
    AMENDED BY QBX-456 (2026-12-18): **WHOSE RENDER CALLBACK THE SHARED DEVICE
    RUNS is decided by the facades registered on it, never "whatever was
    installed last".** The device has one callback; each output facade
    registers its own under an owner token, and the device installs the one
    `SharedRenderSlot` (`devices/src/shared_output.h`) selects: (1) the most
    recently STARTED facade's — a started facade with no callback runs
    silence, never another's; (2) with none started, the most recent non-null
    setter's, which keeps a full-duplex loopback run's callback live from the
    device's first block when its input starts the driver; (3) a facade that
    clears its callback or closes takes it with it. A facade is marked started
    BEFORE its start reference and unmarked AFTER its stop, so a start from
    refcount 0 swaps the callback with the stream stopped; a swap while
    another facade holds the device goes through `AsioDevice`'s gated install
    (callbackValid_ closed, in-flight callback fenced, swapped, reopened —
    seq_cst on both sides). Before this, `AsioBackend` re-applied its callback
    only at `openDevice()`, so the Options dialog's fresh backend left "Measure
    round trip"'s stack lambda on the device the speaker held open, and the
    next Play ran it: SIGSEGV on the driver thread (the author, US-16x08).
    `AsioBackend`'s open/close/start/stop/setRenderCallback ARE
    `SharedDeviceOutput<AsioDevice>`'s attach/detach/start/stop/setCallback, so
    the rule is gated headlessly by `shared_output_test` over a fake device;
    `AsioDevice`'s three forwarding calls and its gated install are not
    compiled by CI and are a Windows hand check. WASAPI, ALSA and CoreAudio
    own one device and one callback per facade and are not affected.
    Pre-existing and unchanged: with no output facade started, rule (2) means
    a stopped facade's callback may still run while an INPUT alone holds the
    driver, so inv. 3's "nothing forthcoming after stopOutput" holds on ASIO
    only once the input lets go too.
32. **THE INPUT CHANNEL SET IS DEMAND-DRIVEN AND GROW-ONLY.** ASIO fixes the
    set at `createBuffers` time and changing it needs the driver STOPPED, so
    `requestChannels(mask)` (new on `AudioInput`, a no-op everywhere else)
    tells the device what to open BEFORE it opens. The set never shrinks — so
    arming a channel a second time is free and disarming disturbs nothing —
    and a request that arrives while the stream is RUNNING is recorded and
    applied at the next start, never by stopping the driver under whoever is
    listening. That is the same "takes effect on next Play" model a device
    change already uses. Nobody having asked means INPUT 0 ALONE, matching
    `SObject::DEFAULT_RECORDING_CHANNELS`, so a pro interface's sixteen inputs
    are not opened merely because it has sixteen.
    AMENDED BY QBX-465 (2026-12-19): "applied at the next start" is NEVER for
    a monitored input - the live lane's output runs the same driver (inv. 31)
    for as long as it monitors - so a consumer must ask for every channel it
    will read BEFORE the first open, and must not take an open device as an
    answer. `requestChannels()` returning 1 is the only place the deferral is
    said, so `CaptureBridge` asks again after the open and keeps that answer
    (`inputChannelsDeferred()`); the shell re-opens both ends for it (shell
    CONTRACT inv. 107). THE RULE HAS A HEADLESS TWIN:
    `SMARAGD_AUDIO_INPUT_DEMAND_CHANNELS=1` makes `FileAudioInput` and
    `CaptureBackend` share one process-wide emulated driver
    (`src/shared_driver_emulation.h`) - input 0 alone when nobody asked, a set
    changed only while neither runs it (a request otherwise returns 1 and
    lands at the next driver start), released when both let go, and every
    channel outside the open set delivered SILENT, as inv. 33's unconverted
    channels are. Off by default, where `FileAudioInput::requestChannels()`
    stays the no-op it was. Before it, no backend in the suite deferred
    anything, so a defect of the form "asked for the channel too late" was
    green on Linux and silent on Windows (`live_input_after_arm`).
33. **THE CAPTURE STREAM IS NOT COMPACTED: bit n is input n, everywhere.**
    Opening inputs {0, 5} yields a SIX-channel stream whose channels 1-4 are
    silent, not a two-channel one. Compacting would be the memory-efficient
    thing and would silently redefine every mask in the project —
    `SObject::recordingChannels_` and `CaptureWavSink::channelMask` both mean
    "input n" — so bit 5 would come to mean "the second channel I happened to
    open" and a take would land on the wrong input with nothing to show for
    it. The conversion cost still scales with what is open, because the
    callback converts opened channels only. Gated in `multi_backend_test`
    ("THE STREAM IS NOT COMPACTED") and measured on hardware: mask 0x21 gives
    a 6-wide stream with signal on ch0 and ch5 and EXACTLY 0.0000 on ch1-ch4.
34. The capture ring is `AudioRing` — see inv. 30. The callback pushes whole
    blocks and never blocks; an overrun is a counter, as inv. 20 requires.

35. **`openControlPanel()` IS THE ONE CALL ON `AudioBackend` THAT BLOCKS.**
    Every other method here is a control-plane call that returns promptly; this
    one shows the DRIVER's own modal window and does not return until the user
    closes it, so it belongs on the UI thread and nowhere else — it also needs
    a message pump, because the driver parks a real window on the HWND it was
    given at `init`. The default implementation returns -1 ("no panel"), which
    is what WASAPI keeps: a shared-mode endpoint's settings live in the Windows
    sound control panel and are not ours to open. It requires an OPEN device —
    a panel belongs to an instantiated driver, not to a CLSID. Afterwards the
    driver's buffer size and rate are RE-READ, and what the user changed
    applies on the NEXT open: `getAvailableBufferSizes()` moves at once while
    `getConfig().bufferFrames` does not, which is the visible shape of the
    no-live-renegotiation debt.

36. **CoreAudio OPENS THE DEVICE AT THE PROJECT RATE** (QBX-293, the author's
    decision of 2026-11-09). `openDevice(id, preferredRate)` sets the device's
    `kAudioDevicePropertyNominalSampleRate` to `preferredRate` when the device
    OFFERS it (`kAudioDevicePropertyAvailableNominalSampleRates`) and the
    property is settable. It then waits, bounded at about 1 s, for the HAL to
    report the new rate, because the set is asynchronous. The decision is
    `planCoreAudioRate()` in the SDK-free `devices/src/coreaudio_rate.h`, gated
    by `multi_backend_test`; the CoreAudio calls around it have no headless
    gate and are checked by hand on a Mac. When the rate is not offered, not
    settable, or the switch does not take, one log line says why, and the
    backend runs at the device's real rate as before: playback resamples, and
    the live lane refuses (playback CONTRACT inv. 18). The change is
    SYSTEM-WIDE (other apps on the device follow it).
    GIVING IT BACK (QBX-296). The backend remembers the rate the device had
    before its FIRST switch (`CoreAudioRateMemory`) and sets it back when qbx
    lets go of the device for good: in the destructor (qbx quits), before
    opening ANOTHER device, and before an open that asks for no rate (a
    project with `deviceAtProjectRate` off). Not at every close: twSpeaker
    closes the device at every Stop, and a switch costs up to a second at the
    next Play. A second switch keeps the first original; a device whose rate
    was changed outside qbx since qbx set it is left alone. The decisions are
    `coreAudioRememberSwitch` / `coreAudioMustRestoreBeforeOpen` /
    `coreAudioRestoreRate` in `coreaudio_rate.h`, gated by
    `multi_backend_test`; the CoreAudio calls are a Mac hand check, and a
    crash leaves the device at the switched rate.
    Pre-existing and unchanged: the unit is the `DefaultOutput` AudioUnit, so
    a NON-default device id has its rate read and switched while the default
    device plays.

How to test: WASAPI is the only regularly exercised backend (manual GUI
playback); Null backend keeps headless/CI paths honest. devices/tools/
asio_probe (Windows, needs the drop-in ASIO SDK — proposal 35) triages an
installed ASIO driver end to end without starting the app; `--no-timeinfo`
makes it take the legacy `bufferSwitch` path, which is the ONLY way to cover
that path without installing a second driver. devices/tools/
audio_backend_probe drives the PRODUCTION path instead (createAudioBackend ->
the dispatcher -> WASAPI or ASIO) with `list` / `open <id>` / `tone <id>`, and
is the only way Phase 2's backend can be exercised at all — run it on BOTH an
`asio:` id and a bare WASAPI one, the second being the dispatcher regression
that matters most. `multi_backend_test` (ctest, ALL platforms) covers the
parts that were deliberately written SDK-free so they could be covered: id
routing incl. the bare fallback, the buffer-size granularity walk, and the
de-interleaved converters incl. packed Int24. `shared_output_test` (ctest,
ALL platforms, QBX-456) covers whose callback a shared ASIO device runs
(inv. 31 as amended) over a fake device. The CAPTURE backend is
what makes the playback path assertable at all — it is the headless default, so
every qxa case with a <toggle-playback> runs through it, and
playback_start_after_edit_position decodes its recording position by position.

devices_input_test (ctest, RUN_SERIAL) is the INPUT gate (proposal 21 L0 AC1):
the ring under a producer three times the consumer's pop size (the tail-drop
regression, at the level the fix lives), FileAudioInput replaying a 2 s
position-coded WAV it generates itself — every frame exactly once, in order,
sample-exact against the file, every block DELIVERED within 2 ms of its paced
due time, and observed by a polling consumer within 15 ms (measured 1.1-1.9 ms)
— the capture MIDI input's injection order and stamps, the backend selection
including `null`, and (QBX-399) a `file:` input whose WAV sits under a
non-ASCII directory ("qbx399_ä_日本/in_é.wav") opening and decoding block by
block -- which on Linux passes with a bare fopen too; its failing arm is
Windows-only.
THE 2 ms CLAIM IS HELD TWICE (QBX-473). Exactly, on a FAKE clock: section (a1)
runs the capture loop itself (FileAudioInput::runPacerForTest, the loop the
thread runs, inv. 23) on a clock whose waits wake at their deadline plus a
scripted lateness, and requires every wait at exactly t0 + (i+1) * period (an
absolute grid no late wake moves), every stamp equal to the delivery instant,
and every block the clock wakes on time within 2 ms — the pacer adds nothing of
its own. As a distribution, on the REAL clock: 95% of the blocks within 2 ms
and every block within one period (no block later than the next one's due
time). The real-clock MAXIMUM is the scheduler's number, not the code's: on
Linux the capture thread has no real-time promotion, CI measured 2.593 ms once
(main, 2026-12-19), and on a 12-core box under ten CPU spinners 28 of 200 runs
had one block past 2 ms (worst 8.07 ms) while every run's 95th percentile stayed
at or under 0.77 ms (median 0.067). What only the real clock can show — that the
wait actually waits — is the threaded run's: a wait that returns at once, or
overshoots by 6 ms, fails it, while the fake-clock section passes (sabotaged,
QBX-473). The 15 ms consumer number is separate ON PURPOSE: what a polling
reader SEES additionally contains the ring hop and the reader thread's own
scheduling, and a desktop deschedules an ordinary thread for a few milliseconds
now and then — measured at 3.4 ms once in five runs taken straight after a full
ctest sweep, while the device-side number stayed inside 2 ms. (The capture
thread runs at MMCSS "Pro Audio" on Windows, like the WASAPI render thread, and
under the time-constraint policy on macOS; without it the device-side jitter is
roughly double.) Like devices_midi_test the threaded half measures the MACHINE
as much as the code.

devices_midi_test (ctest, RUN_SERIAL) is the MIDI gate: a capture round trip
through the scheduler that reports the measured max |sent − due| and asserts
5 ms, shutdown under a full queue, the frameAtHostTime map over a synthetic
log, the backend selection, and the null port's never-fails contract. It
measures the MACHINE as much as the code, like twlog_test — confirm the box is
idle before reading a failure as a regression.

20. **The MIDI input device thread writes ONE RING PER CONSUMER, and the
    fan-out OWNS them for its whole life** (proposal 21 L2, design D8).
    `MidiInFanout` holds a FIXED array of `Sink`s; acquiring one flips an
    atomic flag, releasing it flips it back, and the device thread only ever
    touches memory the fan-out still owns. A consumer that registered its own
    ring would have to unregister it and then prove the device thread was not
    inside a `push()` on it, and that has no lock-free answer. A released sink
    is inert and reusable, and `acquire()` CLEARS it before raising the flag —
    the producer does not push into an inactive sink, so nothing can arrive
    between the clear and the store.

21. **MIDI-THRU has its own IMMEDIATE ring on `MidiOutScheduler`, and it is not
    `enqueue()`** (design D8). `sendImmediate()` is a second SPSC ring whose
    producer is a MIDI INPUT DEVICE THREAD and whose consumer is the sender;
    pushing thru bytes into `enqueue()`'s ring would corrupt its head silently,
    because that ring's single producer is the app's main-thread pump
    (inv. 11). It is drained FIRST in the sender loop, sends with due time 0
    (never handed to a driver queue, even on a backend that supports
    timestamps — thru has no future time to be scheduled at) and wakes the
    sender at once. It is deliberately OUTSIDE `flush()`'s discard: a flush
    drops a queued FUTURE, and a thru byte is a key being pressed now. ONE
    producer per scheduler is the caller's guarantee — `MidiInFanout::setThru`
    refuses a second target for a port and the app routes at most one input
    port to a given scheduler. Measured thru lag on an idle box: 0.011 –
    0.125 ms against design D8's 2 ms budget and AC5's 5 ms bound.

22. **The computer keyboard is a REAL `MidiInput` port and is NOT selected by
    `SMARAGD_MIDI_BACKEND`** (design D9). `createMidiInput("keyboard")` names
    `KeyboardMidiInput` explicitly; the environment variable chooses the SYSTEM
    MIDI implementation and the computer keyboard exists whatever it chooses,
    so it must neither replace the hardware backend nor be replaced by it. Its
    callback runs on the CALLING thread, exactly as `CaptureMidiInput::inject`
    does, which is what makes it a device thread as far as the fan-out is
    concerned. `createVirtualPort()` returns FALSE: there is nothing to create,
    and saying true would claim the capability inv. 18 means something else by.

23. **`twLiveEventSource::collect()` runs ON THE PUMP and CLAMPS A LATE EVENT
    TO OFFSET 0 — it never drops one** (design D4). Being late is the NORMAL
    case, not the exception: the pump renders ahead of the RT, so a byte that
    arrives while a block is being built is by construction older than that
    block, and clamping is what makes the latency the ring depth plus the lead
    rather than a whole extra block. An event mapped PAST the block is kept in
    `pending_` and emitted by the next collect, in order. The host-time
    mapping arrives as one virtual call (`twLiveFrameClock`) because
    tw/devices may not include tw/playback; the held-note table is what the ONE
    chase at live start re-attacks and what the all-notes-off flush empties.
    Every vector is sized on the MAIN thread, so the drain is allocation-free
    in the steady state. Two paths CAN allocate and both are named rather than
    hidden: deferring an event past the block grows a vector that is empty (and
    therefore free) whenever nothing is deferred, which is every ordinary
    block; and the chase set copies the controller maps, which allocates map
    nodes only once a CC / bend / program has actually been received - the same
    shape the sequenced feed'''s collect already has, and zero for the notes-only
    performance the gates measure.

**MIDI input presence (QBX-386, shell inv. 95).** `MidiInput::isConnected()`
says whether the DEVICE behind an open port is still there; the default is
`isOpen()`. ALSA overrides it with the subscription check (a subscription dies
with its sender, even when the device returns at the same `client:port`), and
`AlsaSeqMidiInput::listPorts()` keeps one enumeration client while the port is
not open. `CaptureMidiInput` carries a SIMULATED device per port id
(`setPortState`: Present | Failing | Gone; Gone bumps a replug count, and an
instance opened before it never delivers again until re-opened), which the
`midi-in-port-state` verb drives. CoreMIDI and WinMM are unchanged.

Known debt (proposal 21 L2): `twLiveEventSource`'s deferred queue is UNBOUNDED.
An event whose mapped frame lands PAST the block is kept for the next collect,
which is right - but if the engine clock were to report `valid()` while the RT
had stopped stamping (a stalled device with the transport still flagged
playing), every arriving event would map far into the future and be re-deferred
forever. The queue is 24 bytes an entry and the trigger needs a stalled device,
so it is recorded rather than defended; the fix is a cap plus a drop counter,
next to the ring's own.

Known debt: the L0 capture threads are UNVERIFIED against hardware — the WASAPI
one is written and reviewed but was never run against a real microphone in the
L0 gate (nothing headless opens an input device), and the ALSA and CoreAudio
ones were written on Windows and compiled and run nowhere. The CoreAudio tap's
planar-to-interleaved conversion is new code fixing an old out-of-bounds read
(it copied frameCount * channels samples out of PLANE 0), and it too is
unverified. Everything that IS gated runs through FileAudioInput and the ring.
WASAPI shared-mode only; ALSA untested since the refactor;
PipeWire/Pulse/JACK placeholders; input enumeration shows only defaults.
CaptureBackend has no unit test of its own (its pacing is a wall-clock
property); it is covered end to end by the qxa cases that play.
MIDI: the CoreMIDI and ALSA-sequencer backends are UNVERIFIED — written and
reviewed on Windows, compiled and run nowhere in the P7a gate. WinMM sysex OUT
blocks the sender thread until the driver releases the header (rare, bounded,
and the alternative was a completion queue for a path nothing uses yet); sysex
IN (MIM_LONGDATA) is not implemented at all. Since proposal 21 L2 `MidiInput` HAS consumers - the live lane through
`MidiInFanout`, and MIDI-thru - but the recorder sink is declared and
unused until L4. Send jitter against real
hardware, driver timestamps, and virtual-port creation on Windows (which needs a
loopback driver) are not gated by anything.
