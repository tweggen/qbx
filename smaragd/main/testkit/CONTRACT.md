# app/testkit — CONTRACT

Purpose: the headless test harness — SActionScript (.qxa parsing),
SActionRunner (submit actions, per-action rejection accounting,
assertions), assert-audio-energy/peak/frequency, assert-file-identical,
assert-log, screenshot action, and the roundtrip test main.

Public headers: app/testkit/*.h. Verb reference: docs/ACTIONS.md.

Depends on (engine): tw/analysis, tw/devices, tw/playback, tw/sinks
(+core/graph, and metering/pages/schedule/sidecar for the verbs that need
them; plugins + sampler since proposal 56 Q0 for `sampler-test-install`, which
reaches a NassauDigital instance through `twSamplerHost` by capability from a
`twPlugin &` and installs only through `SPluginSlot::setInstanceInitializer` /
`applyToInstances`). App edges: actions, model, objects/mixer, objects/track,
shell.

Invariants:
1. A rejected action FAILS the test unless its element has
   expectReject="true"; an expectReject action that APPLIES also fails.
   (Rejection detection samples SActionHistory::rejectedCount() around each
   submit — the drain is synchronous today.) WHICH verb was refused last,
   and why, is `SActionHistory::lastRefusal()`, asserted with
   `assert-last-refusal` (QBX-176); that verb reads the main window's REAL
   status bar for `shown`/`announced` and fails whenever a modal is up.
2. setup project="load" is NOT implemented — load real projects with the
   load-project ACTION.
3. Run from tests/cases/ so ../test_sawtooth.wav fixture paths resolve.
   The fixture is a 4 s ramped sawtooth: every source second has a unique
   RMS (sec0 .067 / sec1 .176 / sec2 .291 / sec3 .405) so wrong-offset bugs
   are detectable by region RMS, and it is strongly periodic at ~440 Hz so
   assert-audio-frequency can measure a transposition on it.
   The assert-audio-* verbs, assert-channels-differ and assert-file-identical
   resolve their path attributes through resolveTestFilePath
   (app/testkit/stestfilepath.h): the test output dir first — a render, the
   normal case — then the .qxa's own directory, then the cwd. That is what lets
   an assertion be pointed at a committed FIXTURE (`../test_channels4.wav`),
   which never appears in the output dir. A name that exists nowhere still
   fails with the output-dir spelling, unchanged.
3a. AUDIO INPUT is `null` by default under --test-case (proposal 21 L0;
   main.cpp sets SMARAGD_AUDIO_INPUT_BACKEND next to the audio and MIDI backend
   defaults, unless it is already set). THIS CHANGES NOTHING ABOUT THE SUITE AS
   IT STANDS: no case records audio — there is no record verb yet — so nothing
   opened an input device in the first place. It is set now so that the moment
   one does, it cannot reach the developer's microphone by accident, and so a
   case that WANTS input says so: `SMARAGD_AUDIO_INPUT_BACKEND=file:<wav>` gives
   a device that replays known audio in 1024-frame blocks on the shared steady
   clock (devices inv. 22-23).
   The MIDI-in verbs (`midi-in-event`, `midi-in-replay`) inject into the CAPTURE
   MIDI input, which is already the --test-case default. Nothing CONSUMES a
   MidiInput yet (L1a/L3a attach the live lane and the recorder), so today those
   verbs gate their own behaviour — order, stamps, real-time pacing — and
   nothing sounding.
4. Exit code: 0 iff all actions applied as expected AND <assertions> pass.
4a. **A SEAM ADDRESSES THE ROOT ITS PATH NAMES, NEVER THE MASTER BY DEFAULT**
   (QBX-246). `trackPath="0,1"` is a master lane and `trackPath="Drums:0"` is
   that lane inside the arrangement Drums, exactly as every action verb reads
   it (proposal 09 D21). The shell's describe/grab/click seams resolve
   `splacements::laneBySpec()`, which peels the qualifier, resolves the root BY
   NAME and FAILS CLOSED on a name it does not know.
   `<assert-track-count root="Drums" equals="2"/>` in the `<assertions>` block
   takes the root too (absent = the master), and `verify-undo` compares EVERY
   root's count, the root SET included.
   THIS WAS THE REASON THE WHOLE ROOT-RESOLUTION FAMILY COULD NOT BE GATED:
   `assertTrackCount_` and `verifyUndo_` read the master alone, so a case that
   built an arrangement and broke it still reported the master's unchanged
   count as correct. A gate that cannot see the arrangement cannot fail for the
   arrangement, so QBX-230 … QBX-234 each had to be found by a human clicking.
   **WHEN WRITING SUCH A GATE, KNOW WHICH ARM BITES — AND MEASURE IT.** Since
   proposal 45 D9 `stringToPath` yields `SPATH_INVALID` for an unparsable
   component and `resolveByPath` returns null on it, so a bare parse of a
   QUALIFIED path fails CLOSED: the seam answers nothing. Therefore
   `trackPath="Nope:0"` with `expectReject="true"` looks like the obvious gate
   and **passes on the broken build too** (two defences give the same answer).
   The arm that bites is a qualified path that must REACH its arrangement —
   `trackPath="Drums:1"` at an index the master does not have — plus
   `<assert-track-count root="Drums" equals="2"/>` against a master with a
   different count. Both were watched failing under sabotage;
   `arrangement_seams_see_the_root.qxa`'s header records which, and that the
   first draft had them the wrong way round.
5. drag-clip-edge is the ONLY route to clip-edge gesture code. Every clamp and
   snap of a trim / extend / loop / loop-marker drag lives in
   SMVActualView::mouseMoveEvent; resize-clip writes the window straight to the
   model and sails past all of it, so a resize-clip script can pass while the
   gesture is broken. It goes out through shell (SMainWindow::dragClipEdge) —
   testkit may not include app/timeline. The window is never shown in test mode
   and the runner never opens the project through it, so the first drag builds
   the arranger widget on demand; later drags in the same script share it.
   Modifier gestures ARE drivable (`modifiers="alt"`, `"ctrl"`, `"shift"`, or a
   "+"-joined combination): the handlers read ev->modifiers(), so a synthesized
   event carries its own state. Body gestures (slip, duplicate, move) need
   `edge="body"` — a press inside an edge band arms trim/extend instead, and a
   clip too narrow to have a body clear of both bands is rejected.
   Limit: the drop is quantised to a pixel at the view's zoom, so assert on
   ranges rather than exact frame counts.
6. `channel=` means the channel, ALWAYS. It used to be dropped whenever
   `frameCount` was omitted (the whole-file path hard-coded the all-channels
   pooled figure), which was invisible while every channel of every render was
   equal and would have started mis-passing the day the sink goes wide. A
   channel index the file does not have is now an ERROR, not an empty selection
   reporting RMS 0 — that reads exactly like a silent render. Gates:
   channel_assert_fixture.qxa (every band there is chosen to EXCLUDE the pooled
   value, so the pre-fix code fails it) and channel_assert_dupmono.qxa.
7. assert-channels-differ measures two things in one pass — |rms(A) - rms(B)|
   (`minRmsDelta`, a LEVEL discriminator) and rms(A - B) (`minDiffRms`, a
   CONTENT one, off by default). The level test is what a duplicated bus fails;
   the content test is what catches two channels at the same level holding
   different audio.

   **channel_assert_dupmono.qxa is NOT the sink gate it was designed as, and
   this invariant said it was until proposal 36 B9.** It was written at M0 with
   an `expectReject` that was "SUPPOSED to break when the sink goes wide". The
   sink went wide at B5 and it did not break — because its fixture is
   `test_sawtooth.wav`, a two-channel file whose channels are BYTE-IDENTICAL
   (§7 trap 22), so its render has equal channels whether the engine is wide or
   not. A gate whose fixture cannot distinguish the two states is not a gate for
   that distinction. It still earns its place as the EQUAL-channels half of a
   pair — see `meter_levels`, which asserts equal channels on the sawtooth and
   different ones on `test_stereo.wav`, and which only a real per-channel path
   passes both halves of.

   ../test_channels4.wav is the asymmetric fixture it is proved
   against: 4 channels of a 480 Hz sine on a 6 dB RMS ladder
   (0.5 / 0.25 / 0.125 / 0.0625, pooled 0.28810), written and re-checked by
   tw303a/analysis/tools/gen_channel_fixture.cc (`--verify`).
7b. assert-clip-channels (proposal 36 B3) asserts a CLIP's page width. It was
   written because no rendered file could show one: before B5 the sink
   collapsed the graph to one bus and duplicated it, so `assert-channels-differ`
   on a render measured the sink rather than the clip. B5 widened the sink, so a
   FILE can show channels now — and this verb is still the only place a CLIP's
   OWN width is observable, because everything between the clip and the file
   (track mix, gain stage, rewire, master) can change it. It resolves the clip through `SCut::resolveClip` — the
   same one-snapshot component+position fold `twView::freezePage` uses — and
   reads the page the RESOLVED component published, which is exactly the seam
   AC B3.2 is about. Two things separate it from assert-meter: it declares a
   demand on the project's `CaptureRevalidator` and waits (the SCHEDULER path,
   the one playback and render take) rather than driving the legacy pull, and
   it therefore needs a live revalidator — it REJECTS under
   `SMARAGD_REVAL_WORKERS=0` rather than quietly measuring something else. Same
   two discriminators as assert-channels-differ, same expectReject idiom, and
   an out-of-range channel is an ERROR (channelPtr clamps to 0, so accepting it
   would compare a channel with itself and read as "identical").
   ../test_stereo.wav is its asymmetric fixture: the 2-channel member of the
   same gen_channel_fixture ladder (rms 0.5 / 0.25), 144000 frames so it spans
   three pages and a page-DISPLACED channel cannot pass.
8. assert-file-identical is the byte gate. Render exactness has been `cmp`'d
   between runs since the beginning of this repo and never by the suite, so
   "byte-identical" could be claimed and not enforced. It must be proved to
   FAIL as well as pass, in each of its three shapes — size, content, missing
   reference — which is what file_identical_gate.qxa does; a gate never seen to
   fail is not known to be a gate.
9b. INSTRUMENTS ARE SILENT UNDER SMARAGD_REVAL_WORKERS=0, BY DESIGN (proposal
   37 P3b). `0` disables the revalidator and every consumer falls back to the
   LEGACY PULL, which is positionless — and an instrument cannot place a single
   event without a position, so `twPluginSlotProcessor::render(positional=false)`
   answers silence and logs once (`tw303a/plugins/CONTRACT.md` inv. 42). Two
   consequences for a case author:
     - an instrument case must never be run at worker count 0, and the race
       sweeps for `instrument_*` are over {1,4,8,16};
     - a verb that drives the legacy pull (assert-meter) reads SILENCE on an
       instrument track and is therefore not a way to measure one; use a render
       plus assert-audio-energy / assert-audio-frequency.
   `assert-instrument-slot` itself asks the MODEL and needs no render at all, so
   it works at any worker count including 0.

9. report-page-memory REPORTS; it does not gate. Resident page count is a
   function of the readahead, the worker count and scheduler timing, so a bound
   tight enough to catch a regression would flake. render_duration_and_pages.qxa
   keeps a loose order-of-magnitude ceiling and proves the bound can reject
   (`maxPages="0"` after a render); the exact arithmetic is pinned by
   `ctest -R graph_test`, against a page count a unit test controls exactly.

  assert-meter (proposal 34) needs NO transport, which is the point: levels are
  read from frozen pages BY POSITION, so the verb freezes the page it asks
  about (`requestPage` — legal off the RT thread, deduped, the same call the
  offline render makes) and runs the production twLevelProbe. That keeps it
  deterministic under SMARAGD_REVAL_WORKERS=0 and independent of
  toggle-playback, which segfaults in scripts. It drives the LEGACY PULL path,
  which is what the following used to say, and no longer does:

      CAVEAT (RETIRED by proposal 37 P3a): twStreamingLatch::copyData gates on
      the twPluginChain's content epoch, which STrack::invalidateRenderPath()
      does not reach, so a track's gain had to be set BEFORE the position was
      first probed — meter_postfader.qxa uses two tracks at two gains for
      exactly that reason.

  The fader is now twGainStage, sitting between the chain and the rewire, so the
  epoch the rewire's cached input page is gated on IS the one set-track-volume
  bumps: a gain change after a position was frozen is observed here. Gate:
  meter_gain_after_probe.qxa, which probes, sets the gain, and probes the same
  position again. (Measured honestly: that case also passes on the pre-move
  binary at the 36-B4 integration tip, so the caveat was already inert there —
  P3a is what makes it structurally impossible rather than accidentally absent.)
  meter_postfader.qxa keeps its two-track shape; it is a good case regardless.

  assert-file-identical is the byte-`cmp` determinism gate, inside a case.
  Until it existed that compare could only be run by hand from a shell, so no
  committed case carried it and every "the goldens did not move" claim in a PR
  body was a human's word. Absolute paths are ALLOWED (unlike `render`'s output
  name) precisely so a case can compare against a file another process wrote; a
  bare name still resolves in the test output directory. A frame range parses
  both files as RIFF/WAVE and compares only that slice of the `data` chunk —
  the files are 16-bit PCM, so this is a byte compare, never a float
  reinterpretation.

  assert-log is the ONLY way to gate a recovery. A recovery is exactly the case
  where the audio cannot tell you anything: a repaired project renders like a
  project that never needed repairing, so the WARNING is the evidence. There is
  no log file under `--test-case` (main.cpp skips the file sink deliberately —
  the suite would otherwise append to the one smaragd.log in the user's config
  dir and race over it under `ctest -j`), so the verb reads the in-process TwLog
  ring, which every channel funnels into. Two rules make it dependable: a
  `--test-case` run RAISES the ring capacity (a long render must not be able to
  evict the line under test before the assertion reads it; since QBX-405
  setCapacity keeps the newest resident records, so what SApplication's
  constructor logged survives it), and the
  window is the records logged since the PREVIOUS action started
  (SActionRunner marks each boundary; an assert-log does not move the window, so
  two in a row examine the same action). Counting the whole run instead would
  make "twice" depend on everything that came before.

  assert-meter's LANE assertions (proposal 36 B8) are only meaningful in PAIRS.
  `expectLanes` pins the WIDTH and `laneA`/`laneB`/`minLaneRmsDelta` pin that
  the lanes hold DIFFERENT audio; either alone is passable by the wrong thing —
  a duplicated-mono meter satisfies every per-lane level bound, and a page that
  quietly stayed mono satisfies every bound on lane 0. Never make the delta
  claim over test_sawtooth.wav, whose two channels are byte-identical (proposal
  36 trap 22): meter_levels.qxa uses it as the negative CONTROL (two lanes,
  delta rejected) beside test_stereo.wav's 6 dB ladder. An out-of-range lane is
  an ERROR, never a silent rms 0.

  grabHead paints the REAL track head at a named lane height and column width.
  It pushes the measured level into the head's meter DIRECTLY
  (SSMVMixerControl::tkPushMeterLevel) rather than emitting a tick: a head built
  for a grab is never SHOWN, so onMeterTick's isVisible() gate — the first layer
  of the repaint-storm defence — would make every tick a no-op and the artifact
  would picture the layout with the thing under test sitting at the floor.

  dump-playback-capture is the only verb that asserts on the PLAYBACK path.
  Everything else in this suite reads a RENDER, which is a different consumer
  of the same graph, so nothing about AudioEngine::pullBlock, the readahead
  frontier, the seek on start or the stale-page fallback used to be covered at
  all — NullBackend::startOutput sets a flag and never calls the callback.
  A --test-case run now selects the CAPTURE backend (main.cpp sets
  SMARAGD_AUDIO_BACKEND=capture before SApplication exists, unless it is
  already set), which pumps the callback on a real-time paced clock and keeps
  every frame. Three rules for writing such a case:
   1. Captured frame 0 is the first frame of the CURRENT DEVICE session
      (`CaptureBackend::openDevice` clears the recording; proposal 21 L1a,
      design D5). With NO LIVE LANE — which is every case today — the device is
      still opened at play and closed at stop, so this is exactly the old
      "current playback session" and every existing `dump-playback-capture`
      case reads the same recording it always did. It stops being the same
      thing once a track is armed: the device then outlives the transport, and
      a second Play must NOT erase what the monitored input recorded in
      between. Measured leading silence is zero, but budget for a bounded
      amount explicitly — do not assert content at frame 0 by luck.
   2. Playback is REAL TIME. A case's wall-clock cost is the span it plays;
      keep the spans short (SMARAGD_CAPTURE_SPEED can accelerate a smoke run,
      but the committed case must pass at 1.0x).
   3. Keep every position on the 4096-frame block grid when decoding with
      assert-source-position, and allow a lower minConfidence than the 3.0
      default: an underrun leaves a short zero gap that leaks energy into other
      bins, and the argmax is still the right block.

MIDI-out assertions (proposal 37 P7b):
  A --test-case run also selects the CAPTURE MIDI ports (main.cpp sets
  SMARAGD_MIDI_BACKEND=capture unless it is already set), for the audio
  backend's three reasons plus one: the capture port records
  {hostTimeNs, port, bytes} and NOTHING ELSE — specifically not the due time it
  was asked for, because the difference between the two IS the measurement.
  It reports supportsTimestamps() == false on purpose, so the recorded instant
  is when the message reached the wire rather than when a driver took it.
   1. THE MEASUREMENT IS INDEPENDENT OF THE PUMP. assert-midi-out maps a
      message's host time onto a project frame through the AUDIO capture
      backend's block log (CaptureBackend::frameAtHostTime) — a log written by
      a different thread that knows nothing of the pump. Asking the pump where
      it thought it was would prove nothing.
   2. `at` is SIGNED project frames since playback started, and it already has
      the device output latency subtracted, so it reads "the project frame
      whose audio was being HEARD when this left". An event with a positive
      per-track offset legitimately lands at a NEGATIVE `at`.
   3. SMARAGD_CAPTURE_SPEED must be 1. The audio log stays empirically correct
      at other speeds, but a project frame then means something different in
      wall-clock terms while the MIDI due times do not.
   4. Tolerance 4096 frames (~85 ms at 48 kHz) is the budget the design sets.
      Measured on this box the steady-state error is under 600 frames and the
      first event of a run under 400; a case that needs more than 4096 has
      found a bug, not a slow machine.
   5. An event whose offset-shifted due time falls BEFORE the run start is
      clamped — you cannot send a message before the transport started — so a
      case asserting an offset must place its notes far enough in.
   6. assert-midi-out REJECTS when the MIDI backend is not `capture`, rather
      than reporting "0 messages, all good": a silently passing assertion would
      make every MIDI-out case vacuous the moment someone ran the suite against
      a real device. `midi_out_backend_reject` is that gate.
   7. set-option writes the developer's REAL smaragd.ini. Only one case in the
      suite may own any given key, and it must set it back:
      midi_out_chase_and_stop owns `midi/chaseNoteOns`, midi_options_page owns
      `midi/outOffsetMs`. The pump reads those values at every transport
      start, so on a SHARED INI a concurrent playback case would inherit them;
      midi_out_chase_and_stop is RUN_SERIAL because it plays in real time,
      midi_options_page (which never plays) is parallel since QBX-343.
      A key that is a REAL preference the developer chose (QBX-329:
      `audio/inputDeviceId`, owned by record_input_device_test_mode) is
      written with `restoreAtExit="1"`, which puts back the key's prior value
      or absence when the process exits, PASS or FAIL; a trailing set-option
      would write the case's value, and a failing case never reaches it.
      **Under CTest the file is the CASE'S OWN since QBX-194**, not the
      developer's: every qxa case runs with SMARAGD_CONFIG_DIR pointing at
      build/test-config/<case>/ (smaragd/CMakeLists.txt, end of the test
      section), so a key one case writes is invisible to every other case. The
      one-owner rule above is therefore enforced by the directory now, not by
      discipline; the owners and restores stay, because a case run by hand
      without SMARAGD_CONFIG_DIR still writes the real INI. Owning a key is
      no longer a reason for RUN_SERIAL: QBX-343 measured every case that was
      serial for the INI alone in parallel and released it (the list is in
      smaragd/CMakeLists.txt, "cases that OWN a per-user key"). Two
      consequences a case author must know: the private directory PERSISTS
      between runs of that case (assert a key absent only after a
      settings-remove), and on a fresh directory there may be no smaragd.ini
      at all, which `assert-settings-file absent=` reads as "absent" and
      `contains=` as a failure. The plugin scan cache is the exception, shared
      by every case through SMARAGD_PLUGIN_CACHE_DIR (sapplication.cpp).

Event assertions (proposal 37 P1):
  assert-midi-events has TWO scopes and they are not the same object.
  scope="clip" reads the cut's own frame-domain snapshot - what the edit verbs
  move. scope="feed" runs STrack::eventFeed()->collect(), the merge of the
  track's own clip set with every child track that bubbles events up, which is
  the ONLY place mute, solo and midiRouting are observable and is what an
  instrument will read in P3b.
  A note-off is not in any table - notes are stored WITH their length - so a
  kind="noteoff*" assertion runs a real collect, over the clip's window PLUS
  ONE FRAME: windows are half-open and a release SYNTHESISED at the clip end
  lands on the boundary, i.e. in the window that STARTS there (events/CONTRACT
  inv. 8-9). kind="noteoff-synth" is what gates the non-destructive split.
  assert-clip-window is the geometry assertion the tempo work needed: a clip's
  placement and window in timeline frames, read through SClipWindow so it works
  for any window type. Before it, a script could only see a clip's position by
  rendering it, and a render cannot separate "the clip moved" from "the clip
  moved and its content moved back".
  assert-midi-file is counts and shape; byte identity of an SMF is
  assert-file-identical's job and is only a legitimate gate for a file twSmf
  AUTHORED (it has one canonical spelling, so a foreign file round-trips to an
  equal event TABLE, not to equal bytes).
  A .mid written by export-midi-file goes where the case says, verbatim: the
  path is NOT resolved against the script directory, because nothing may write
  into the shared tests/cases working directory (that is one of the properties
  that make the suite safe under ctest -j). Cases name ../../build/<case>.mid.

Event EDITOR gestures (proposal 37 P4):
  virtual-key, drag-note, assert-event-editor and assert-track-head all go
  through the SHELL (SMainWindow), because testkit may include neither
  app/eventui nor app/timeline (inv. 5) - the same route drag-clip-edge and
  assert-meter take to reach the arranger and the track head.
  They drive the REAL widgets. virtual-key presses the virtual keyboard, which
  submits `add-note` at the LOCATOR; drag-note synthesises press/move/release
  on SPianoRollView, which submits `set-notes` on release. Neither verb is
  undoable itself: the NESTED action is what lands on the stack, so
  `<undo count="1"/>` after the verb reverses the gesture - exactly the shape
  drag-clip-edge and plugin-editor-set-param already have.
  A drag-note drop is PIXEL-QUANTISED and then grid-snapped. At the arranger's
  default 30 px/s one pixel is 64 ticks and the 1/16 grid is 240, so a move of
  a BAR lands on the slot it aimed at with margin either side while a move of
  one division would not. Assert a grid position or a range, never an
  arbitrary tick.
  A note dragged ONTO the clip's window end disappears from the clip's
  snapshot - windows are half-open. That is the window's rule, not the
  gesture's; give the case a clip long enough that the destination is inside.
  assert-event-editor's `contains` matches a CONTIGUOUS substring of
  describe(), so the field ORDER of `kind=…|notes=…|grid=…|linked=…|empty=…`
  is part of the contract. assert-track-head reads describeHead(), whose
  fitW/fitH fields are the "hiding beats clipping" density rule made
  assertable. PNG grabs are coverage of the paint paths, never oracles.

Automation UI gestures (proposal 37 P6):

  1. `drag-automation-point` extends inv. 5, it does not sidestep it. It goes
     out through `SMainWindow::dragAutomationPoint` because testkit may not
     include app/timeline, works out where the addressed breakpoint IS on
     screen from the lane's own value scale, and sends REAL press/move/release
     events into the arranger canvas. What runs is
     `SAutomationLaneUi::press/move/release`, not a re-spelling of them.

  2. It is NOT undoable itself. The gesture submits its own verb —
     `add-automation-point` on a click over empty lane space, one
     `move-automation-point` on a drag, `remove-automation-point` on a
     primary-click, `set-automation-points` on an Alt-drag — and THAT is what
     `<undo count="1"/>` reverses. A click that also submitted the move of the
     drag it arms would be two steps; the release only submits a move when the
     point actually moved, which is what keeps a click at exactly one.

  3. The lane has to be SHOWN first (`set-lane-view showAutomation="1"`), and a
     `cut:Gain` target additionally needs `clipEnvelopes="1"`. Both are VIEW
     state and neither creates anything in the model — a shown-but-empty lane
     draws its default value and the first gesture is what brings the model
     lane into existence. A `cut:` gesture with envelopes disarmed is REJECTED
     rather than silently claimed, because there the CLIP owns the press.

  4. The drop is pixel-quantised and then grid-snapped, exactly as for
     `drag-clip-edge` and `drag-note`. TIME is nevertheless exact when the case
     aims at a grid multiple (24000 frames at the default 120 BPM); VALUE is
     quantised to one pixel of the lane, so a value assertion needs a tolerance
     and the case has to say what a pixel is worth on that lane. Do not fix a
     value assertion by widening it past the point where a wrong SCALE would
     still pass.

  5. `automation-write-tick` is the `slip-clip` shape: it feeds
     `SAutomationRecorder` and pushes no undo step, exactly as a fader moving
     mid-pass does. The pass commits ONE `set-automation-points` when it ends,
     and that single action is the undo step — which is the property
     `automation_write_pass.qxa` exists to pin. It REJECTS on a lane that is
     absent or not in touch/latch/write, so a case cannot pass by ticking into
     the void, and `release="1"` on no open pass is likewise a reject.

  6. Give `automation-write-tick` an explicit `time`. It defaults to the live
     locator, which is what a real fader does, but a case that let it default
     would be measuring this machine's scheduling rather than the recorder:
     `wait-playhead` is what makes the tick land during genuine playback, and
     `time` is what makes the resulting POINT exact.

  7. `assert-lane-alignment` now covers automation sub-lanes for free (they are
     sub-lanes by the same rule take lanes are) plus two things only an
     automation row can get wrong: hanging off a lane group that is not its
     track's, and naming an owner the model cannot resolve. Its `grabPng`, and
     `assert-track-head`'s, are COVERAGE of the paint paths and never oracles —
     the head grab is the only thing that paints the "A" button's per-mode
     colour, and the canvas grab the only thing that paints a lane at all.

  8. NOT reachable from a script: the Delete key over a marquee selection.
     Delete is a QAction SHORTCUT (`actRemoveSample_`), not an event a case can
     synthesise, so the marquee gesture is gated and the deletion it enables is
     not. Recorded rather than papered over. (The EVENT EDITOR's keys are a
     different story since QBX-221: `event-editor-key` runs every press through
     an emulation of the shortcut map, so a window shortcut that would take a
     key from the piano roll fires in a case exactly as it would for a user.)

How to test:
  cd smaragd/tests/cases
  ../../build/bin/smaragd.exe --test-case <case>.qxa --test-output-dir <dir>
  ../../build/bin/smaragd.exe --unit-test action_roundtrip_test
                                    # the C++ unit tests live in smaragd
                                    # itself since QBX-471; --unit-test --list
                                    # names them

Known debt: screenshots need the window (not truly headless on all
platforms). The older "scripted toggle-playback segfaults" note is retired: two
cases now drive real playback through the capture backend
(playback_start_after_edit_position, split_plain_screenshot) and no crash was
observed over the repeat sweep. What still has NO bespoke gate is the capture
backend's own pacing and the latency of the playback path — a wall-clock
assertion tight enough to separate those behaviours would be flaky.

## `assert-automation-value` (proposal 37 P5)

It asks the SNAPSHOT the engine is handed (`SAutomationLane::valueAt`), never a
re-implementation of the interpolation, so a case can pin the midpoint of a ramp
as a closed form without also rendering it. That is deliberately a SECOND,
independent view of one curve: the rendered RMS bands say the curve reached the
audio, this says the curve is the one the script asked for, and a bug that moved
both would have to move them consistently.

A MISSING lane is REJECTED rather than reported as the target's default value —
a typo in a `target` must never read as a passing assertion. Pair it with
`expectReject="true"` to assert that a lane is ABSENT.

## The live-lane assertions (proposal 21 L1b)

10. **The measurement is independent of the thing measured**, the same
    discipline the MIDI-out assertions follow and the only reason any of these
    are worth anything. The INPUT is a committed WAV replayed by
    `FileAudioInput` through a real capture thread and ring
    (`SMARAGD_AUDIO_INPUT_BACKEND=file:…`, set on the CTest entry because the
    runner reads it long after the script is parsed); the OUTPUT is the audio
    capture backend's own recording of what the device was handed. Nothing in
    between is asked what it thinks it did.

11. **`assert-monitor-latency` is a cross-correlation, not a position decode.**
    `decodePositionAt` resolves 4096-frame blocks and the whole monitoring
    budget is 8192, so the decoder could not tell a pass from a fail. The
    correlation is NORMALISED — the peak is a similarity, so `minCorrelation`
    means the same thing whatever the monitored level is — and the input index
    WRAPS, because the file input loops.

12. **`assert-render-policy` bounds are MAXIMA and default to 0.** A non-zero
    bound is legal but must be spelled out in the case and justified there. All
    five L1b cases assert 0/0, and that is a property of the arm/disarm
    ordering (shell inv. 13), not luck: the wrong order measured 8.

13. **A case that arms and disarms is a sequence of DEVICE SESSIONS.**
    `CaptureBackend` clears its recording at device start (rule 1) and
    disarming the last live lane closes the device, so a disarm between phases
    makes frame 0 of the next dump the first frame of that phase — which is
    what lets a monitoring case use absolute frame windows instead of
    wall-clock guesses.

## The recording verbs (proposal 21 L3b)

14. **`record-start` / `record-stop` are ABSOLUTE and go through the production
    entry points** (`SApplication::startRecording` / `stopRecording`), which is
    what the record button calls — a script exercises the real path rather than
    a copy of it. `record-start` is REJECTED when nothing is armed or the input
    will not open; `record-stop` is REJECTED when not recording. Neither is
    undoable: they are transport. The PLACEMENT they cause is one undo step.

15. **A take that PUNCHES OUT ends without `record-stop`**, so a case that sets
    a punch region must not call it afterwards (it would be rejected). The
    dialog, the record button and the punch-out all converge on the same
    `stop()`.

16. **`assert-recorded-clip`'s numeric expectations are opt-in**, so one verb
    serves the mid-take assertions (`growing`, `previewNonEmpty`,
    `minDurationFrames`, `maxDurationFrames`) and the post-take ones. It ALSO
    checks the placement IDENTITY on every call once the take is over — the
    clip's link start must equal `placementFrame(trimmed)` — so a recorder
    that reported the right terms and applied different ones fails even when
    no expectation was given.

16b. **`maxDurationFrames` is the ONLY upper bound in the verb, and it is
    checked at TOLERANCE ZERO** (fix/loop-behaviour, issue g) — unlike
    `durationFrames`/`durationTolerance`, which is a "roughly this long"
    claim about a wall-clock-paced take, and `minDurationFrames`, which is a
    floor. A floor alone cannot assert "the growing clip stayed inside the
    cycle region while recording a loop" — only an upper bound can — so a
    case gating that (`record_loop_overshoot.qxa`,
    `record_loop_overshoot_late_start.qxa`) needs both.

16a. **A CASE THAT ASSERTS `userOffsetFrames` MUST ALSO ASSERT
    `inputDevice`.** The offset comes from
    `SSettings::recordingOffsetMs(<the recorder's resolved input device>)`, and
    a lookup that MISSES returns 0.0 — indistinguishable from a device
    calibrated to zero. So `userOffsetFrames="0"` is not an assertion at all
    without the device name, and a non-zero expectation fails with an error
    about arithmetic when the fault is the key. Name the device with
    `set-track-input` (the first rung of the resolution), key the option under
    that name, and assert it back with `inputDevice=`.

17. **WHAT A RECORDING CASE CAN AND CANNOT CLAIM.** `P0`, the project frame
    capture frame 0 maps to, depends on when the capture thread and the render
    callback actually ran; it is NOT predictable and no case asserts it. What
    IS a closed form in integers is the COMPENSATION — `-inputLatency -
    outputLatency + userOffset` — because a case sets the reported input
    latency (`SMARAGD_AUDIO_INPUT_LATENCY_FRAMES`) and the capture backend's
    output latency is its own buffer (1024). `FileAudioInput` does NOT actually
    delay by the reported latency, which is the point: the gate is on the
    CONVERSION, not on the physics of a device no headless run can see.

18. **`sourceAtStartFrame` is a FAITHFULNESS claim, not a latency one.** It
    decodes the position-encoded fixture at the placed clip's first content
    frame and compares it to the number of capture frames the mapping says were
    trimmed. They agree only if every frame the file produced reached the pages
    in order, none lost or duplicated between the device ring, the bridge
    thread, the growing capture source and the placement. The tolerance is one
    DECODE block (4096) because the decoder resolves 4096-frame blocks by
    construction.

19. **A LOOP-PASS COUNT IS A WALL-CLOCK QUANTITY.** It is captured material
    divided by loop length, and captured material shrinks when the box is
    loaded enough to cost ring overruns — `record_loop_takes` DID fail under a
    concurrent suite with an exact count. Assert a FLOOR (`minTakes` /
    `minPasses`) and let the verb assert the part that is not load-sensitive:
    ONE COLUMN, and exactly as many takes as passes, which it does
    unconditionally whenever more than one pass was committed.

20. **Nothing undoable may come between a take and the `<undo/>` that gates
    it.** A `select-take` probe placed there is undone instead, which is how
    the first draft of `record_loop_takes` mis-read a working undo as a broken
    one.

## Live instruments (proposal 21 L2)

14. **`assert-audio-onset` REPORTS the number it measured, pass or fail.** The
    acceptance criterion asks for the onset lag to be RECORDED, not for a
    boolean, so the verb prints "onset lag N frames (M ms)" on every run. The
    scan is a running RMS window rather than a per-sample threshold: one sample
    above the line is a click or a dither bit, and an onset a case can reason
    about is where ENERGY begins. `afterMidiIn="1"` measures RELATIVE to the
    last injection by mapping its host time through
    `CaptureBackend::frameAtHostTime` - the AUDIO backend's own block log,
    which shares no code with the pump, the ring or the event source. No
    latency term belongs in that comparison: the capture dump IS what the
    device was handed, and `frameAtHostTime` answers in exactly that domain.
    `refChannel="N"` (QBX-271) measures the onset of `channel` MINUS the
    onset of channel N in the same file, by the same scan, and the bounds
    apply to its MAGNITUDE; it is refused beside `afterMidiIn`, because the
    bounds can apply to one difference only. It exists for two instruments
    hard-panned apart and played by ONE live note: the same pump blocks
    render both, so the difference is what one adds over the other, free of
    the scheduling jitter in each absolute lag (`sampler_q5_live_play`).

15. **`assert-render-policy` grew a MINIMUM, and only one case may use it.**
    `minLiveOwnedRefusals` exists for `live_instrument_ownership`, which
    asserts that the ownership guard FIRED. "At most 0" and "at least 1" are
    different claims; the minimum defaults to 0 so every other case means
    exactly what it meant.

16. **`assert-midi-out maxLagMs` is HOST TIME TO HOST TIME**, with no frame
    mapping anywhere in it - unlike `at`, which maps through the audio clock.
    Thru has no position: it is a key being pressed right now, and the only
    question is how long the wire took. Both sides are recorded by things that
    are not the thing under test (`midi-in-event`'s injection instant and the
    capture port's `send()` instant), which is what makes the number worth
    anything.

17. **`virtual-key` has TWO MODES and a case must choose.** `hold`/`release`
    PLAY the computer keyboard's MIDI port; the default WRITES a note at the
    locator. The real mouse handler does both, because a user pressing a key
    means both - but a case measuring what an instrument SOUNDS must not also
    be editing the project under the measurement, so the verb keeps them apart.
    `key="-1"` with `release` lets go of everything.

18. **`assert-midi-recorded` asserts SHAPE, not placement** (proposal 21 L4).
    Where a recorded note landed is `assert-midi-events`' job, over the clip's
    own frame-domain snapshot, per note, with a tolerance — a far better
    instrument than a second one that would have to re-derive the same domain.
    What this verb checks is how many event columns the lane holds, how many
    takes are on the first of them, and — from `SMidiRecorder` itself — how many
    passes, notes and non-note events were committed, in which mode and under
    which quantise grid.

    Reading BOTH sides is the point. A recorder that reports three passes while
    the lane holds one take is exactly the failure "one take per pass" is a
    claim about, and neither number alone can see it — so the verb asserts that
    identity UNCONDITIONALLY whenever more than one pass was committed, as
    `assert-recorded-clip` does for audio.

19. **A MIDI pass COUNT is wall-clock, a NOTE count is not.** How many cycle
    passes a take produces is elapsed time over loop length, so a loop case
    asserts `minPasses` / `minTakes`. How many notes arrived is a property of
    the performance being replayed, so `notes` can be exact. The same split
    `assert-recorded-clip` documents, for the same reason.

20. **`midi-in-replay` WITHOUT `startFrame` exercises the RETROSPECTIVE
    mapping.** It begins the instant the take does — while the readahead is
    still priming and the RT thread has published nothing — so the recorder
    buffers the host times and maps them at the stop, backwards through whatever
    anchor exists by then (design D6). Notes whose mapping lands before the pass
    are CLAMPED into it, so a case in that shape asserts COUNTS.

    WITH `startFrame` the performance is held until the playhead is running and
    the placement becomes a closed form — with a SYSTEMATIC OFFSET that is the
    conversion working rather than an error: `startFrame` waits on the PUBLISHED
    locator while the recorder maps to the frame being HEARD, and the published
    position leads the heard one by one device buffer plus the output latency.
    Measured on the capture backend: **-1025 frames**, inside
    `midi_record_placement`'s 4096 band.

21. **`assert-metronome-clicks` gates a SEQUENCE, not an onset** (proposal 21
    L5). `assert-audio-onset` answers "when did sound start", which is right for
    one note; a metronome is a GRID, and the claim worth gating is four
    properties at once — N clicks, on the beat, with silence between them, one
    in every bar louder.

    Three things about how it measures, each of which is the difference between
    a gate and a coin toss:

    - **The grid is anchored on the SECOND detected onset** (QBX-227; it was
      the first until 2026-10-25, and the two bullets below used to contradict
      each other in place). Capture frame 0 is the DEVICE start, and how many
      blocks the ring took to fill before the first entry was summed is a
      property of the box — which is exactly why onset 0 cannot be the anchor.
      The SPACING is not a property of the box; it comes from the tempo map,
      so that is what `intervalFrames` bounds, measured between onsets that
      the tempo map alone placed. Onset 0 is still COUNTED, and `firstFrame`
      still bounds its position where a case asks; it is simply not a grid
      point. A case that asks for a grid and has fewer than three onsets is
      REFUSED rather than passed, since dropping the anchor would leave
      nothing to compare.
    - **The accent PHASE is searched, and the FIRST onset is excluded from the
      level comparison.** Which beat of the bar the first summed entry carries
      is again the box's business; and the first click of a live-lane session
      sits inside the RT's 2-3 ms fade-in ramp and is attenuated BY CONSTRUCTION
      (measured 0.2109 against a full 0.4720).

      > **The correction QBX-227 made.** This bullet used to end "Its POSITION
      > is still the anchor; only its level is not a claim", one line after the
      > bullet above called that position a property of the box. Both halves
      > were right and the conclusion was wrong: an attenuated onset is one the
      > detector finds wherever the ramp crossed `threshold`, so its position
      > is as much the box's business as its level. Measured on
      > `metronome_click_while_recording`, a failing and a passing run of the
      > same binary at loadavg ~14: onsets 1.. sat at IDENTICAL absolute frames
      > on an exact 24000 grid, while onset 0 moved from 995 to 0 — its own
      > distance from the grid 991 then 1986, against a 1024 tolerance. The old
      > anchoring reported the capture head as a grid error about 2 runs in 3
      > under load. From onset 1 the same data reads a worst error of 1 frame.
    - **`silenceMaxRms` measures the MIDDLE of each gap.** Without a silence
      assertion "eight clicks" is satisfied by a continuous tone with eight
      louder moments in it; measuring the whole gap would fail on the click's
      own decay tail.

    `count` is EXACT and `minCount`/`maxCount` are the bounded form. Only a
    COUNT-IN can claim an exact count, because its click range is closed by
    POSITION; a run bounded by a wall-clock `wait-ms` produces a count that
    depends on the box.

22. **The transport-polish cases own two `smaragd.ini` keys between them.**
    `record_count_in` writes `transport/countInBars`, `record_pre_roll` writes
    `transport/preRollBars`, and each puts its own key back — the same ownership
    convention `midi_record_modes` and `record_offset_zero` follow. Both are
    `RUN_SERIAL`, but for their real-time capture, not for the keys: since
    QBX-194 each case's INI is its own. No other case reads either key.

23. `assert-envelope` (proposal 39 M1) is THE one way a script reads a DRAWN
    envelope, and it reads it through the object's own INLINE RENDERER
    (`SObjectRenderer::collectEnvelope`), never through `SObject::getPreview()`.
    The difference matters: a cut's slip, its stretch and its loop tiling live
    in `SCutRendererInline`, so a verb that went straight to the preview would
    be a second implementation of all of them — free to agree with itself while
    disagreeing with every pixel on screen.

    It goes out through `SMainWindow::collectClipEnvelope`, the same routing
    inv. 5 gives `drag-clip-edge` and `assert-track-head`. Note what it does NOT
    need: no arranger and NO PAINTER. A collect is expressed on a time window
    (`SEnvelopeWindow`), so nothing here constructs a `QPainter` over a scratch
    image in order to ignore it.

    `snapshot` / `compareTo` store a probe array under a name and later assert a
    BYTE-IDENTICAL match. That pair is the point of the verb: it lets a case say
    "this edit did not move one byte of the waveform" without hard-coding a
    single expected probe. The table is process-global and lives for the run —
    one .qxa script per process.

    `mode` has two values and any other is REJECTED rather than silently treated
    as `clip`. `clip` reads ONE clip's own probes over `clip=`. `mode="childSum"`
    (proposal 39 M3) reads the FOLDER-SUM OVERLAY of the lane at `trackPath=`,
    through `SMainWindow::collectTrackChildSumEnvelope` ->
    `STrack::collectChildSumEnvelope` — which is the exact call
    `STrackRendererInline::draw()` makes to paint it, for the same reason clip
    mode goes through the renderer. Everything else on the verb (`start`,
    `length`, `width`, `column`, `min`/`max`, `tolerance`, `expectEmpty`,
    `snapshot`, `compareTo`) means what it means in clip mode, so the
    byte-identity pair is what gates "the folder's own fader moved nothing".

24. `assert-lane-overlay` (proposal 39 M3) is the PIXEL gate on that overlay,
    and it is the first verb in this repo that measures the arranger CANVAS's
    paint at all — the `screenshot` verb grabs a root window that is blank under
    `QT_QPA_PLATFORM=offscreen`, and `assert-lane-alignment grabPng=` writes a
    PNG nobody asserts on.

    It grabs the real canvas off screen (`SMainWindow::describeLaneOverlay`,
    over `grabArrangerLanes`' sizing dance) and classifies every pixel of the
    named lane's own band — inside the two 1 px separator lines the canvas draws
    — against two references it does NOT read off the image: the LANE FILL
    (`STrackRendererInline::laneFillColor()`, i.e. what the renderer itself
    would fill with) and the CLIP BODY (`QColor(160,160,160)`).

    **An overlay pixel is DEFINED as one strictly lighter than the fill and
    strictly darker than the clip body**, which is design D4's relation stated
    as a measurement. Draw the overlay darker than the lane, or as light as a
    clip, and the count falls to zero and the assertion fails; the two wrong
    directions are counted separately (`darkerThanFill`, `lighterThanClip`) so
    a failure says which way it went. `expectOverlay="false"` is the negative
    control and needs a lane that is bare — a lane holding a CLIP is not one,
    because the anti-aliased edges of the file name drawn on that clip land at
    every luminance between the text and the clip body, including inside the
    band.

    Two pieces of chrome are handled by identity rather than by luminance: the
    PLAYHEAD (`QColor(30,200,30)`, whose luminance falls inside the band) is
    counted in its own bucket, and the TIME GRID is not handled at all — run the
    verb after `grid-disable`.

25. `collapse-track` (proposal 39 M3a) folds a folder lane SHUT, or opens it
    again. VIEW state, exactly like `set-lane-view`: not undoable, saved
    nowhere. It exists because the folder-sum overlay is SOLD on the collapsed
    folder — fold it shut and you can still see what is under it — and nothing
    in the testkit reached the fold at all, so inv. 24's pixel gate necessarily
    grabbed an EXPANDED folder.

    It goes out through `SMainWindow::setTrackCollapsed` to
    `SStdMixerView::toggleTrackCollapsed()`, the same call the head's fold
    triangle makes (`ssmvmixercontrol.cpp`), rather than to a second writer of
    the collapsed set: that one call owns the row rebuild and the control
    column, so a second spelling of "collapsed" would be free to skip the half
    of a fold that anyone can see.

    **`collapsed` is ABSOLUTE, never a toggle.** A script that says what it
    wants is idempotent and can be read without counting how many times it ran.

    **There is no row-count probe and this verb does not invent one.** What is
    observable after a fold is that the children's rows cease to exist, so every
    lane BELOW the folder moves up by that many rows — which
    `assert-lane-overlay`'s own report line already carries as `row=N`, and
    `contains="row=N"` reads. The folder's own lane is painted by the same
    renderer either way, so the same verb on the folder still finds the overlay,
    and `assert-envelope mode="childSum" compareTo=` still reports the same
    bytes: collapsing is view state and may not move one probe of what the
    overlay describes. That trio is the user story, and it is what
    `folder_sum_preview.qxa` asserts.

26. **A case that reads an envelope must put its clips and its window somewhere
    other than frame 0**, or it cannot see the commonest way the collect can be
    wrong. `SCutRendererInline::collectEnvelope` clamps a negative clip-relative
    position to 0, so a clip handed a window that begins to its LEFT does not
    decline and does not shift — it stretches its whole content across every
    column. Every case written before 2026-08-18 (`envelope_probe`,
    `preview_volume_independent`, `folder_sum_preview`) starts every clip at 0
    and every window at 0, which is exactly the configuration in which the wrong
    answer and the right one coincide, and all three PASS on a binary with the
    per-clip span removed. `envelope_offset_window.qxa` is the one that does not:
    clips at 96000 and 384000, windows at 96000 and 192000, a two-second GAP
    whose columns must read exactly 0/0, and a column-per-second layout that puts
    every boundary on a whole second of the ramp so each expectation is a closed
    form at tolerance 0. Reverting the span fails 18 of its 26 childSum
    assertions.


## The media-browser verbs (proposal 38 gate 2)

Six verbs — `media-browser-source`, `-path`, `-search`, `-filter`, `-drag` and
`assert-media-browser` — driving the REAL `SMediaBrowserPanel`. They reach it
through `SMainWindow` for the standing reason (inv. 5: testkit may not include
`app/timeline`) plus one that is specific to the drag: it has to reach BOTH the
panel and the arranger, and the shell is the only module that sees both.

27. **The panel is built in the ctor and NEVER shown in a headless run**
    (proposal 38 trap T10), so every verb pushes it its state explicitly and
    `SMediaBrowserPanel::describe()` is the only oracle there is. Nothing in
    these verbs may depend on the widget having been painted or laid out.

28. **NOTHING SLEEPS.** The provider ABI is async by construction (app/media
    inv. 1), so every verb that issues a request waits for the panel to go IDLE
    — no live root request, no pending lazy expand, no search still inside its
    250 ms debounce — up to `waitMs`, and FAILS on the timeout. A case that
    slept for a fixed time would flake under `ctest -j4`, which is exactly the
    load these bounds meet. `waitMs="0"` means "issue and return", and it is
    what lets `media_browser_search` stack three searches to gate supersession.

29. **A SYNTHETIC DROP IS THREE EVENTS, NOT ONE.** Qt discards a bare
    `QEvent::Drop`: `QApplication::notify` tracks the drag TARGET a `DragEnter`
    established, and a Drop with no active target never reaches
    `QWidget::event` — measured, and true whether or not the widget is visible
    (a `Qt::WA_DontShowOnScreen` `show()` does not help). `mediaBrowserDrag`
    therefore sends DragEnter, DragMove and Drop in order. That is also better
    coverage: `dragEnterEvent` and `dragMoveEvent` are the handlers that decide
    whether the arranger accepts this MIME type at all.

30. **The three cases OWN the four `media/*` keys.** The
    panel PERSISTS `media/lastSourceId`, `media/lastPath/<sourceId>`,
    `media/categoryMask` and `media/searchRecursive`, and suppressing that under
    `--test-case` was considered and rejected (design AC 9) — it would make the
    gate test something other than the shipping code. Each case declares the
    ownership in its header and restores all four to their `SOpt` defaults, so
    `smaragd.ini` comes back byte-identical. They were `RUN_SERIAL` while every
    case shared one INI; since QBX-194 each case has its own and QBX-343 runs
    them in parallel. The restores stay for a case run by hand outside CTest,
    which still writes the developer's real file.

## The gate-3 drop verbs (proposal 38)

31. **`media-test-source` configures a provider that only exists under a knob.**
    `SDelayedLocalSource` is registered as `testdelay` only when
    `SMARAGD_MEDIA_TEST_SOURCE=1`; the verb REFUSES when it is not there rather
    than silently doing nothing, because a case that configured no provider and
    carried on would then be measuring the wrong one. Its `clearCache="1"` is
    itself refused unless `SMARAGD_MEDIA_CACHE_DIR` named the cache root — a
    case run without the knob must not be able to wipe a developer's real cache.

32. **`media-drop-wait` waits on a CONDITION, never on a clock.** It pumps the
    event loop until `smediadrop::pendingCount()` reaches zero, up to `waitMs`,
    and a timeout is a real failure. `placed` / `failed` / `abandoned` /
    `fetches` are then asserted EXACTLY, and the three counters are three
    different claims: `abandoned` is "a fetch landed and DELIBERATELY placed
    nothing" (the target track was gone, or the project changed), which is a
    stronger statement than "no clip appeared".

33. **`media_drop_deferred` writes `media/lastSourceId` and
    `media/lastPath/testdelay`** and restores both, so the INI comes back with
    identical CONTENT. Since QBX-194 that INI is the case's own, so no run can
    observe another's value. It is still `RUN_SERIAL`, for a CLOCK (QBX-343):
    it asserts that neither deferred drop has placed anything inside the test
    source's 800 ms fetch delay, and removes a track while a fetch is in
    flight, both claims about wall-clock time a loaded machine can overrun. It deliberately touches
    neither `media/categoryMask` nor `media/searchRecursive` — the defaults are
    what it wants, so there is nothing to restore.

    Note on the phrase this repo has used elsewhere: the INI comes back
    **identical in CONTENT**, which is the claim worth making. `QSettings` does
    not promise to preserve section ORDER across processes, so an md5 can
    legitimately move while nothing a case wrote has changed.

34. **A deferred placement is asserted on the TRACK it names, not on a clip
    index shared with another concurrent drop.** Two concurrent deferred
    placements land in FETCH-COMPLETION order, which is not the order they were
    dropped in and which nothing promises. Asserting `clip 0,0 startTime=48000`
    with both drops on one track failed 4 runs in 10; one clip per track states
    the real claim and is exact on every run.


## The Nextcloud accounts verbs (proposal 38 GATE 5b)

`set-media-account`, `remove-media-account`, `media-test-connection`,
`media-account-redaction-drive`, `assert-media-options` and
`assert-settings-file` — driving `SMediaAccountManager`
(`SApplication::mediaAccounts()`) and `SOptionsDialog`'s Media page directly.

35. **The CRUD verbs bypass the WIDGET, not the CODE PATH.** `set-media-account`
    / `remove-media-account` call `SMediaAccountManager::setAccount()` /
    `removeAccount()` directly — the SAME calls `SOptionsDialog::
    onMediaSaveAccount()` / `onMediaRemoveAccount()` make — rather than
    synthesizing a button click, exactly the `set-option` convention (inv. 30's
    sibling verbs synthesize a real drop for the SAME reason a widget's own
    geometry is part of what is under test there; an account's validation has
    no such geometry, so bypassing the widget loses nothing).

36. **`media-test-connection` and `media-account-redaction-drive` start their
    OWN throwaway `SWebDavStub`**, bound to `127.0.0.1:0` like every other use
    of that stub in this tree (never a fixed port — the whole reason `ctest -j4`
    can run four processes without a port collision). Neither needs the
    `media-webdav-stub` verb gate 5c adds: that one starts a stub for the
    DOCK to browse against across several actions in one script, which needs a
    port a later action can address; these two are each a single self-contained
    action and start, use and stop their stub inside ONE `apply()` call.

37. **`media-account-redaction-drive` is ONE action on purpose**, not a
    sequence of `set-media-account` + two browse verbs, because `assert-log`'s
    window is "since the action immediately before it started" (`sassertlogaction.h`):
    spreading the drive across several actions would put only the LAST one
    inside the window an immediately-following `assert-log` reads.

38. **`assert-settings-file` reads the ON-DISK spelling, which is NOT the
    logical `SSettings` key.** `QSettings::IniFormat` brackets only the FIRST
    `/`-separated component as a `[group]` header; everything below that is one
    key with the remaining `/`s written as `\`s — `"media/nextcloud/qxatest/
    url"` lands under `[media]` as `nextcloud\qxatest\url=...`. A case that
    wants to scope a check to one account writes the disk-spelled prefix itself
    (`nextcloud\qxatest\`) rather than passing a `section=` — a "[section]"
    header scoping scheme was tried and reverted (proposal 38 GATE 5b) because
    it can never match below the top group and would make every scoped
    assertion pass vacuously.

39. **The two OPTIONS-PAGE cases (`media_options_page`, `media_secret_redaction`)
    override `SMARAGD_SECRET_BACKEND=dpapi`** (set in `smaragd/CMakeLists.txt`,
    not in the `.qxa`, because the runner reads it before any script is
    parsed) and are `RUN_SERIAL`, owning and restoring every key under
    `media/nextcloud/qxatest/*` — inv. 30's sibling. They are Windows-only, so
    QBX-343 (measured on Linux) did not release them; `media_options_no_store`,
    which runs everywhere, is parallel since then. `media_options_page` additionally calls `media-browser-source`
    (inv. 27's verb), which persists `media/lastSourceId` as a side effect
    (design AC 9), so it owns and restores that key too. `media_options_no_store`
    forces `SMARAGD_SECRET_BACKEND=none` instead, in ITS OWN CTest entry — the
    backend is read once per process, so seeing AC 10's "Remember disabled"
    behaviour needs a whole separate process, not a mid-script switch.

## The end-to-end WebDAV verb (proposal 38 GATE 5c)

`media-webdav-stub` — the PROCESS-OWNED `SWebDavStub` the two end-to-end cases
(`media_webdav_browse`, `media_webdav_drop`) browse and download from. This is
the coverage gate 4 deliberately does not have: at the end of gate 4 the WebDAV
client was unit-tested and had never been driven from the app (gate 4 AC 9).

40. **THE CASE NEVER LEARNS THE PORT, AND MUST NOT. THE VERB WRITES THE URL
    WHERE THE FLOW READS IT.** The stub binds `127.0.0.1:0` — an OS-assigned
    port, never a fixed one, which is the whole reason four concurrent
    `ctest -j4` cases cannot collide over it — and a `.qxa` is a static document
    that cannot interpolate a run-time value into a later attribute. So given an
    `accountId=`, this verb calls `SMediaAccountManager::setAccount()` ITSELF
    with the stub's own `baseUrl()`, which is the same production path the
    Options dialog's Save button calls; the case then names only the SOURCE ID
    `nextcloud:<accountId>`, which is static. Two alternatives were considered
    and are worse: a fixed port re-introduces exactly the collision the
    OS-assigned one removes, and printing the port into a log line the case
    greps would let a case READ the port and still not be able to USE it.
    Consequence to keep in mind when reading either case: the URL appears in no
    `.qxa` at all, so `nextcloud:qxastub` is the only handle on the server.

41. **ONE STUB PER PROCESS, PARENTED TO `qApp`.** A `QTcpServer` torn down after
    `QCoreApplication` has gone is a teardown crash with a network-shaped delay
    on it — the same instinct that makes `SWebDavMediaSource` abort every reply
    in its destructor (§B.7), applied to the other end of the wire. Held as a
    `QPointer` so the qApp deletion is observable here rather than dangling.
    `action="stop"` is idempotent, which is what makes a defensive stop free.

42. **`fixtureDir=` mirrors REAL BYTES, and that is what makes AC 19 an audio
    assertion rather than a clip-exists assertion.** The walk registers one
    `setDirectory()` per directory (the stub wires up both the PROPFIND listing
    and every non-dir entry's GET body from that one call) with each file's
    actual content, its size, its mtime and an etag derived from both — so a GET
    of `lib/kick.wav` returns the committed sawtooth fixture and the dropped
    clip's RENDERED ENERGY is the same closed form `media_browser_drag_local`
    asserts over the LOCAL provider. A directory's size is the documented `-1`,
    matching `SLocalMediaSource`, so the two providers `describe()` one tree
    identically and the two cases can be read against each other. Bounded at 8
    levels / 32 MB per file / 128 MB total, refused loudly rather than silently
    truncated.

43. **An EMPTY `fault=` CLEARS every injected fault**, so one line restores the
    healthy server after a failure phase, and an unknown fault word is refused
    in `readXml` — at PARSE time, never at the first request, because a case
    that misspelled a fault would otherwise assert a healthy server's answer and
    pass while gating nothing.

44. **THE STUB IS NOT A NEXTCLOUD SERVER, and neither case may be read as
    saying otherwise.** Plain HTTP: no TLS (so no certificate validation and no
    TLS-error surfacing), no redirects, no rate limiting, no
    `WWW-Authenticate` challenge, one canonical PROPFIND dialect, not
    Nextcloud's. What is gated is OUR half of the conversation; a real server is
    the manual runbook's job (`docs/MEDIA_BROWSER_MANUAL_GATE.md`).

44a. **`expectAuth=` IS THE ONE THING IT DOES CHECK, and gate 6 added it because
    gate 5c's own PR body named the hole.** Until then the stub never inspected
    the `Authorization` header it was sent, so the credential chain
    `SSecretStore` -> `smedia::CredentialProvider` -> `SWebDavClient`'s header
    -> the wire was EXERCISED end to end and never VERIFIED — those files would
    have been served just as happily for an empty or malformed header, which
    made "the credential path works" an assumption inside a suite built to
    remove assumptions. `SWebDavStub::setExpectedAuthorization()` takes a FULL
    HEADER VALUE, the same spelling `SWebDavClient::setAuthorizationHeader()`
    takes, and answers **401** to anything that is not byte-for-byte equal —
    **ahead of `fault=`**, because a real server rejects a credential before it
    dispatches a method, and **not sticky**, exactly as `fault=` is not: one
    invocation states the server's whole state.

    Three properties of how it is USED, all load-bearing. The expected value is
    a **base64 LITERAL written in the case** (`Basic cXhhdXNlcjpxeGFwYXNz`),
    never derived here from `user=`/`password=` — deriving it would be a second
    implementation of `SMediaAccountManager::basicHeader()` checking itself,
    whereas a literal makes a green browse a statement about the BYTES on the
    wire. `media_webdav_browse` carries a **NEGATIVE CONTROL** (the server is
    told to demand base64(`qxauser:wrong`) while the account still holds
    `qxapass`; the browse must come back as a banner with zero rows), without
    which a stub that silently ignored the setting would pass every row count in
    that file — measured: neutering the compare fails the case at exactly that
    assertion, and nowhere else. And `media_webdav_drop` deliberately does NOT
    set it: one case carrying the credential proof is enough, and a second copy
    of the literal is only a second place to keep in step.

    It remains an exact string compare against one value. It is not a
    `WWW-Authenticate` challenge, not a realm, not a token lifetime, and not
    Nextcloud's app-password semantics.

45. **Both cases own their keys** (parallel since QBX-343; each case's INI is
    its own since QBX-194) — `media/lastSourceId`,
    `media/lastPath/nextcloud:qxastub`, `media/categoryMask`,
    `media/searchRecursive` and everything under `media/nextcloud/qxastub/*` —
    restoring the first four to their `SOpt` defaults and removing the account,
    so `smaragd.ini` comes back with identical CONTENT run to run. **Content,
    not md5**: `QSettings` rewrites the whole file from its own in-memory map
    and does not promise to preserve section ORDER across processes, so an md5
    can legitimately move while every key is exactly as it was. Both set
    `SMARAGD_SECRET_BACKEND=memory` EXPLICITLY rather than inheriting the
    `--test-case` default (§B.8 rule 5, T15): the account only has to work for
    THIS process, and `memory` writes no INI key and no keychain item at all —
    which is why, unlike the gate-5b options cases, neither of these needs
    `dpapi`. `media_webdav_drop` additionally sets `SMARAGD_MEDIA_CACHE_DIR`
    into its own output directory, for the reason `SMARAGD_SIDECAR_DIR` exists,
    and because its "a repeat drop does not re-fetch" claim would otherwise be
    measuring a hit inherited from a previous run.

## The native plugin editor (proposal 33 M6)

46. **`plugin-native-editor` OPENS A REAL `SPluginNativeEditor` AND NOTHING
    REACHES THE SCREEN.** The verb calls `openFor( …, showWindow = false )`, so
    the container's native handle, the attach, the 30 Hz poll timer and every
    action the window commits are the production ones while our own dialog is
    never mapped. That matters more here than for the other widget verbs: a qxa
    run uses the REAL platform plugin — the suite does not set
    `QT_QPA_PLATFORM=offscreen` — so a shown dialog would land on the
    developer's desktop in the middle of the suite.

47. **THE FIXTURE, NOT THE PLATFORM, IS WHAT MAKES THIS GATEABLE.**
    `tw.test.clap.gui` implements `clap.gui` and CREATES NO WINDOW: `create()`
    allocates nothing and `set_parent()` accepts any handle. So the PARAMETER
    FLOW — the part of proposal 33 that can actually be wrong — is exercised
    with no display, while what a real plugin's GUI does inside our container
    stays hand-verification only. The fixture stands in for a user turning a
    knob twice, deliberately by two different routes: `show()` sets Gain to 2.5
    internally and calls `clap_host_params->request_flush` (the only route out
    while nothing renders), `set_size()` queues an edit and requests NO flush
    (so only a `process()` can carry it). A change that services one route and
    not the other passes half of `plugins_test`'s editor section and fails the
    other half.

48. **A CASE THAT OPENS AN EDITOR MUST CLOSE IT.** An editor alive when its
    plugin is torn down is a contract violation both backends report as an
    error, and in a real session it is a window pointing into an unloaded DSO.
    The verb's `close` drains `QEvent::DeferredDelete` before checking, because
    the dialogs are `WA_DeleteOnClose` and `close()` only POSTS the deletion —
    without that drain `expectOpen="0"` would mean "it has been asked to go"
    rather than "it is gone".

49. **`plugin-native-editor action="restore"` DRIVES THE REAL POST-LOAD WALK,
    and its whole point is that it must do nothing.** Proposal 33 D2 re-opens
    every editor a loaded project says was open, and that walk is suppressed in
    a `--test-case` run for a reason stronger than tidiness: a qxa run uses the
    real platform plugin, so an unguarded restore would put plugin windows on
    the developer's desktop in the middle of a suite. `expectOpen="0"` after a
    `restore` is what asserts the guard held — verified by removing it, which
    fails the case at exactly that line.

50. **The `editorOpen` flag is asserted through `assert-plugin-strip`, never
    through a window.** `describeSlot()` appends `|editorOpen=0|1` AFTER
    `|latency=`, for the same reason `latency=` was itself appended last: the
    proposal-08 M5 cases assert contiguous SPANS of that string and a field
    inserted among them would break assertions about something else entirely.

49. **`assert-view-playhead` reads the OPEN VIEW and opens nothing.** It goes
    through `SMainWindow::viewPlayheadFor()` because testkit may not include
    `app/timeline` (inv. 5), the same route `drag-clip-edge` and
    `assert-envelope` take. Reading the view rather than calling
    `splayhead::derivedPos` directly is the point: it gates the WIRING — the
    walk, the resting position and what `paintEvent` actually chose — rather
    than the arithmetic alone. And it opens no tab, because an assertion that
    creates the thing it measures measures nothing; `open-arrangement-tab`
    first.

51. **`close-options-dialog` closes a REAL `SOptionsDialog` through a `QDialog*`
    ON PURPOSE** (AC-b1, 2026-08-21). There is no verb in this repo that can
    click a `QTreeWidget` item or drive a modal `QDialog`'s own event loop, so
    the verb's `page=` attribute stands in for "the user navigated here" (the
    ctor argument) and closing it is what actually exercises
    `SOptionsDialog::done()` — the one place `accept()` and the default
    `reject()` both funnel through, which is what makes `result="ok"` and
    `result="cancel"` equally valid ways to persist `SOpt::OptionsLastPage`.
    `done()` is a PRIVATE override; the call goes through a `QDialog*` because
    a virtual call's access check is against the STATIC type used to make it,
    so the call compiles against the public base and still dispatches to the
    override at runtime. The committed case (`options_last_page.qxa`) only
    ever passes `result="cancel"`: `accept()` ALSO runs `apply()`, which writes
    every OTHER page's widget values back into `SSettings` and, for Audio,
    calls `twSpeaker::setOutputDevice()` — a real device re-open no case in
    this suite has ever exercised through this dialog, and not a risk worth
    taking for a feature that persists identically either way. `assert-media-
    options`' new `initialPage` attribute is the READ-side twin: omitted, it
    builds `SOptionsDialog(nullptr)` with no explicit page (what every case
    before AC-b1 did, now meaning "open on the remembered page" rather than
    always page 0); given, it is what asserts an EXPLICIT page still wins over
    the remembered one. `describeMediaPage()`'s new first line, `page=<name>`,
    is not really a Media-page fact — it is the cheapest way to make either
    side of the round trip assertable without a new describe method.
51. **`drag-note` grew a `modifiers=` attribute (AC-a2)**, spelled exactly as
    `drag-clip-edge`'s own ("ctrl"/"alt"/"shift", "+"-joined) — a separate,
    file-local `parseModifiers()` copy in `seventuitestactions.cpp`, matching
    the existing convention that each gesture-verb file keeps its own rather
    than sharing one (`click-lane`, `select-track`). Threaded all the way
    through `SMainWindow::dragNote` → `SPianoRollView::tkDragNote`, applied to
    every press/move/release the gesture sends, exactly as a real held
    modifier would be.
52. **`wheel-scroll` (AC-g1) sends a REAL `QWheelEvent`**, not a call into the
    factored-out gesture logic directly, so it exercises `SMVActualView::
    wheelEvent()`'s own entry point (the macOS accessibility early-out, the
    `dy==0` guard) rather than skipping past it — going through
    `SMainWindow::wheelScrollArranger()` → `SStdMixerView::wheelScroll()`,
    reusing the `dragClipEdge`/`dragNote` house pattern of a public test entry
    point on the view rather than a re-spelling of the gesture. Its position
    barely matters (only `ZoomHorizontal`'s zoom-to-cursor reads the anchor
    x), so it lands at a fixed interior point; `QApplication::sendEvent`
    delivers it there regardless of visibility, same as every other
    synthesized gesture in this file.
53. **`select-all` (AC-a3) drives the SAME two-step fork real Qt input takes**:
    a `QEvent::ShortcutOverride` offered to `QApplication::focusWidget()`
    first, then either that widget's own `keyPressEvent` or — nothing
    claimed it — `SMainWindow`'s window-level "Select All" `QAction`, through
    `SMainWindow::sendSelectAllShortcut()`. **The known gap**:
    `QApplication::focusWidget()` is always null in a `--test-case` run (the
    main window is never shown), so this verb can only ever reach the
    ARRANGER default branch from a script — see `select_all_scope.qxa`. A
    widget-specific branch (the piano roll's own Ctrl-A) is real, reviewed
    production code that this verb cannot exercise; it needs a shown window.

54. **`double-click-lane` is `click-lane`'s double-click twin, and it exists
    because `double-click-clip` cannot reach a lane with no clip on it.**
    Both go out through the shell (`SMainWindow::doubleClickLane` /
    `SStdMixerView::doubleClickLane`), the same routing reason inv. 5 gives
    `drag-clip-edge`. It sends the real press/release/`MouseButtonDblClick`/
    release sequence `doubleClickClip` already sends, at a `time` rather
    than at a clip's body, so it lands on a clip if one covers that
    position (same resolve as `double-click-clip`) or on bare lane space
    otherwise — the ONLY way a script reaches
    `SMVActualView::mouseDoubleClickEvent`'s bare-folder-lane branch
    (`main/timeline/CONTRACT.md` inv. 30). `double-click-clip` itself grew a
    second real branch the same fix landed: a CONTAINER clip (a registered
    arrangement, a take stack, a plain folder-track window, anything
    `cutIsContainer()` paints blue) now resolves through
    `SMVActualView::tryOpenContainerClip()` instead of the old
    arrangement-only check, so `assert-tab-set` / `assert-lane-view` /
    `assert-lane-overlay`'s `row=` report are what a case reads afterward,
    not a blanket "any other clip is a no-op" (that description is still
    true, but only for a clip that is not blue at all). Gate:
    `qxa.doubleclick_blue_clip_resolve`.

## `assert-take-lane` — the pixel gate on ONE take lane

50. **It classifies on the BODY colour, never on waveform pixels.** A SILENT
    column still paints exactly one waveform pixel, at the midline —
    `drawObjectWaveform` maps `min == max == 0` to `drawLine(x, y, x, y)` — so
    "this column has wave pixels in it" is true of every column of every clip
    and would report each gap as material. `materialCols` / `gapCols` are
    counted from `QColor(160,160,160)` (composited under the inactive-take dim
    when that is what is on screen) and from nothing else.

51. **ACTIVE vs INACTIVE is read off the IMAGE, and the dim is composited
    THROUGH QT.** The verb tries both the lit and the dimmed body colour and
    uses whichever actually appears, reporting `dimmed=`. The dimmed reference
    is produced by doing what `drawTakeLane` does — `fillRect` with
    `QColor(0,0,0,130)` onto a 1x1 `ARGB32_Premultiplied` — rather than by
    reproducing Qt's rounding in the verb, so the two cannot drift. (It happens
    to be exact: 160 -> 78, 26,38,50 -> 13,19,25, 240 -> 118, 10 -> 5.)

52. **The measured clip span is a BOUND, and the case must pin it.** `spanFirst`
    / `spanLast` are the outermost MATERIAL columns, so a clip that BEGINS or
    ENDS in silence reports a shorter span than it occupies, and every
    percentage is taken over that span. `take_lane_domain.qxa` therefore
    asserts the span itself; without that, anything else painted in the body
    colour silently widens the span and drags the percentages off — which is
    exactly what the time grid did (see 53).

53. **RUN IT WITH THE GRID OFF, AND DISABLE THE GRID AFTER `load-project`.** A
    non-emphasised grid line is `QColor(160,160,160)` — the EXACT clip-body
    colour — and is drawn OVER the lanes, so it is a full-height column of
    "material" to any classifier. Measured with the grid on: `spanLast` 500
    instead of 398 and the gap percentages 20/40 instead of 25/50. And a
    `grid-disable` placed BEFORE or immediately after the load does not hold:
    a loaded project comes back with `gridVisible` TRUE whatever the file says
    (its `timelineZoomSecondWidth`, out of the same properties JSON, loads
    correctly), so the disable finds the key already false, no-ops, and the key
    is true again by paint time. That defect is NOT fixed on this branch.

54. **`waveMeanPct` is the only field on the DRAW terminal and may not be
    dropped.** Every gap metric comes from the body fill, i.e. the COLLECT
    terminal. A case that asserts only gaps goes blind to a draw-side
    regression. In `take_lane_domain.qxa` it is also an independent second
    discriminator for the same defect: the correct window reads **62**, the
    broken one **27**.

55. **`assert-take-lane takeRow="-1"` addresses the track's OWN (composite)
    lane.** Same classifier, one different reference colour — the lane fill
    comes from `STrackRendererInline::laneFillColor( *track )`, the function
    the renderer paints with, rather than the take lanes' constant — and no
    dim, because a composite lane is never dimmed. The point is that a
    composite lane and its take lanes become comparable through ONE
    measurement instead of two that could disagree about what "material"
    means. `asset_clip_preview.qxa` uses exactly that to assert the two lanes
    land in the same columns while reading through two different data paths
    (the wrapper's CAPTURE, and each take's own preview).

56. **A PAN assertion must not name a distance — the distance is a USER
    SETTING.** `applyWheel`'s horizontal pan is
    `step = (visibleSpan / 8) * wheelSensitivity_`, and `wheelSensitivity_`
    comes from `SOpt::WheelSensitivityPct` (Edit -> Options -> Mouse,
    persisted as `[mouse] wheelSensitivityPercent`). An absolute
    `assert-lane-view scrollX="N"` therefore encodes the author's own INI and
    passes only on a box left at the 100 % default.

    `follow_scroll_hold` did exactly that and had been RED on the author's
    machine, where the setting is 160 %: it expected 2580 (canvas 430 px at
    secondWidth=1000 -> span 20640 -> span/8) and measured 2580 * 1.6 = 4128,
    to the unit. Not a flake, not a regression, and nothing to do with the
    behaviour under test. It is the same class as the
    `plugin_editor_persistence` INI dependency: a case reading a key a real
    interactive session is free to write.

    Use `snapshot` / `compareTo` (+ `minScrollX` to keep the first check from
    being vacuous), which say what the AC actually claims — moved, then did
    not move, then moved again. **Reading a user-settable key is as much a
    -j hazard as writing one**, and the INI-ownership convention above only
    ever covered the writers.

## 56-57. Extern-file verbs (2026-08-22)

**56. `assert-extern-files` is the ONLY thing that can gate the missing-sample
placeholder.** An unreachable sample used to be dropped together with every clip
on it; it is now kept as a silent placeholder. A dropped clip and a placeholder
are **both SILENT**, so no audio assertion anywhere can separate them — which is
how the drop shipped under a green suite for as long as it did, and why this
verb reads the project's extern-file dictionary directly (`count`, `missing`,
`external`) rather than measuring a render. `count="2" missing="1"` fails in
both directions: a build that drops the file fails the count, one that somehow
loads it for real fails `missing`.

It goes in `<actions>`, never in `<assertions>` — that block dispatches two
hardcoded kinds (`assert-track-count`, `assert-project-matches`) and knows no
verbs at all.

**57. `collect-external-media` runs the production pass**
(`make-self-contained` since plan 59 V3, QBX-360: `SMakeSelfContainedAction`),
the same one the resources dock's button submits, with the confirmation and the
report replaced by attribute assertions. It returns the pass's inverse, so it is
UNDOABLE as the feature is (the references move back; the copies stay, as no
undo step deletes a file), and a failed expectation puts the references back
before it reports.

A case using it must save the project **into `build/test-output/`** before
collecting. Two reasons, and both matter: it is what makes the fixture's own
sample genuinely outside the project folder (a case whose project and sample
share a directory would pass on a build with no self-containment logic at all),
and it keeps the collect from creating files under `tests/`, which nothing in
the suite may do (see "Why `-j` is safe" — `git status tests/` stays clean
across a full run).

## 58-61. fix/editor-ui-and-shortcuts verbs (2026-08-23)

**58. `plugin-native-editor action="open-via-strip"`** is the headless repro
for a real defect, not a convenience wrapper. It builds a THROWAWAY
`SPluginEffectStrip`, PARENTED TO THE REAL MAIN WINDOW (looked up the same way
`sclicklaneaction.cpp`'s `mainWindow_()` does), and opens the editor through it
as `parentForPosition` — the exact call `SPluginEffectStrip::
openParamEditor()` makes — then destroys ONLY the strip, the way
`STrackDetailPanel::rebuildUI()` destroys the real one on every track switch
(`delete pluginStrip_`). `expectOpen="1"` afterwards is the assertion that the
editor's lifetime no longer depends on the strip — see `main/pluginui/
CONTRACT.md` ("The native editor window is never parented to the FX strip")
for the fix and why the plain `action="open"` mode (which always passes
`nullptr`) could never have caught this: it never exercises the
strip-as-parent path at all.

**Parenting the throwaway strip to `nullptr` instead of the main window would
have silently tested the wrong thing, and this was found by doing exactly
that first.** A parentless `QWidget` IS its own `window()` (a top-level
widget's `window()` returns itself), so `SPluginNativeEditor`'s
`parentForPosition->window()` climb (the fix) would land right back on the
strip — indistinguishable, from inside the constructor, from the PRE-fix
`QDialog(parent)` call it replaced. The verb failed with the strip parented to
`nullptr` even on the FIXED binary, which is what caught it: the real
production ownership chain (strip → `STrackDetailPanel` → … → `SMainWindow`)
has to be reproduced far enough that the climb has somewhere durable to land.

**59. `assert-unsaved-changes`** reads `SMainWindow::unsavedChangesForTest()`
— `!QUndoStack::isClean()`, the same predicate `promptSaveUnsavedChanges()`
reads before putting up the "Unsaved work" dialog, but read directly rather
than through the private `hasUnsavedChanges()`: that one ALSO gates on
`currentProject_`, this window's own notion of "a project is open", which a
`--test-case` run never populates (`SActionRunner` puts the project on
`SApplication` directly and never routes it through this window) — found
while writing this case, which failed with "expected unsaved got clean" on
every assertion until the fix. `expect="1"` = changes pending, `expect="0"` =
clean. Exists because `QUndoStack::setClean()` was never called anywhere in
this repository before `main/shell/CONTRACT.md` inv. 51 — this is what makes
that fix headlessly gateable (`save_marks_clean.qxa`) instead of
hand-verify-only.

**60. `deselect-all`** is `select-all`'s twin, driving `SMainWindow::
sendDeselectAllShortcut()` through the identical two-step fork: a
`QEvent::ShortcutOverride` offered to the current focus widget first, falling
through to the window's "Select None" `QAction` only when nothing claims it.
The SAME known gap applies and for the SAME reason: `QApplication::
focusWidget()` is always null in a `--test-case` run (the main window is never
shown), so this verb can only ever exercise the ARRANGER default branch
(`SMainWindow::deselectAllInActiveArranger()`) — `SPianoRollView`'s own
Ctrl-Shift-A handling (`main/eventui/CONTRACT.md` inv. 16) is real,
reviewed code, unreachable from a script the same way its Ctrl-A sibling is.
Gate: `deselect_all_scope.qxa`, mirroring `select_all_scope.qxa` exactly.

**61. `note_resize_selection.qxa`** needed no new verb — `drag-note`'s existing
`edge="end"` mode and `assert-event-editor`'s existing `selection=N` field in
`describe()` were already enough (main/eventui/CONTRACT.md inv. 17). Recorded
here because it is the clearest illustration in this suite of "read what
already exists before adding a verb": the fix it gates (`previewNotes()`'s
`touchedIds` out-parameter) needed a new PARAMETER on an existing internal
function, not a new testkit action.

**62. `plugin-generic-editor`** is `plugin-native-editor`'s twin for the
GENERIC (slider-list) editor, found necessary the same day 58 was written:
the coordinator reviewing issue (a)'s fix pointed out `SPluginEffectStrip::
ensureParamEditor()` had the IDENTICAL strip-ownership bug, and on a platform
where a plugin's native editor is refused (Linux/X11 VST3), the generic
editor is the window a user actually sees — so 58 alone left a live field bug
uncovered. Same `open-via-strip` shape, same real-main-window caveat, driving
the new `SPluginEffectStrip::ensureGenericEditorForTest()` (a headless seam
mirroring `editorSetParam()`/`editorValueText()`) and reading the new static
`isGenericEditorOpenFor()`/`closeGenericEditorFor()` (`main/pluginui/
CONTRACT.md`). Gate: `qxa.plugin_generic_editor_survives_strip`, over
`tw.test.clap.stereoskew` (no `clap.gui`, so `openParamEditor()` genuinely
falls through rather than merely failing a native attach).

**63. No new verb was needed for `qxa.plugin_native_editor_teardown_safe`** —
the crash it gates (`main/pluginui/CONTRACT.md`'s SIGSEGV-in-`detach()` and
the deferred-delete-at-exit follow-up) needs no assertion at all: a script
that opens a native editor and never closes it either segfaults (pre-fix,
non-zero exit) or does not (post-fix), and CTest already judges a qxa case by
EXIT CODE — the same mechanism `qxa.split_plain_screenshot`'s own teardown
crash relies on (CLAUDE.md, "Two known crash flakes"). Deliberately violates
`qxa.plugin_native_editor`'s own "a case that opens one MUST close it" rule;
that IS the point.

## The metric-lab verbs (proposal 40 M3b)

`set-feel-flow-metric` sets `STrack::setFeelFlowBandMetricId()` — the SAME
plain call the Feel Flow panel's "Band metric" combo makes, a runtime view
preference, never an action's edit and never serialized; it fails only for
a missing track (an unknown metric id is accepted, the band falls back to
compliance at paint time by design). `assert-lane-overlay` gains
`minLutIndexMin` (band mode, lower bound on the LOWEST observed palette
index — the DIRECTIONAL assertion a band-metric switch needs) and
`maxLutSpread` (`minLutSpread`'s ceiling twin), both default-off, both
applied only when `lutPixels > 0` — an empty band has no indices to bound.
`assert-feel-flow-panel`'s describe() grammar grows the
`bandMetric=<id> metrics=<n> metric:<id>=<min>:<max>:<mean>:<sentinelHops>`
tail, computed from the SAME `SFeelFlowUiData::metrics` arrays the strip
and the band paint. Gate: `feel_flow_metric_lab.qxa`, watched failing under
two sabotages biting DIFFERENT layers — a setter that stores nothing fails
the panel's `bandMetric=` check AND the pixel gate, while a renderer that
ignores the selection fails ONLY the pixel gate (which is what proves the
pixel gate measures the paint, not the model). Since M3c
`assert-groove-aspect` also accepts `aspect="groove.dyn"` (decode round
trip + slip/dissip non-negativity; support/tension are legitimately signed
and deliberately unbounded), and the M3c sabotage — an encoder that
produces no dyn payload — was watched failing across SIX actions at once
(the metrics=22 panel checks, the Tier B row checks, the groove.dyn
existence check, and the slip band's directional pixel gate). Since M3d
`set-feel-flow-metric`'s `metric` accepts the comma-separated LIST, and the
two-row gate is a UNION argument: on the lab fixture `sigma` paints the
single LUT index 23 and `lean` the single index 12, so the pair's observed
range 12..23 (spread 11) is separable from EITHER row alone (spread 0, via
`minLutSpread`) AND from a compliance fallback (spread 23, via
`maxLutSpread`) — watched failing under a renderer sabotage that paints
only the first id.

## The puppet verb (proposal 40 M3e AC 6)

`assert-feel-flow-pose` (`ssidecartestactions.cpp`) — `trackPath`, `frame`,
`valid` (-1/0/1), `minAbsSum` / `maxAbsSum` (-1 = don't check), `contains`,
`grabPng` / `grabWidth` / `grabHeight`.

**It computes the pose DIRECTLY** — `sFeelFlowPoseAt` over
`STrack::feelFlowForUi()`, testkit already having the `app/objects/track` edge —
rather than through the shell. The shell is used only for the PNG
(`SMainWindow::grabFeelFlowPuppet`), because that needs `app/timeline`, which
testkit may not include (inv. 5).

**IT MIRRORS THE PAINT PATH'S STALE RULE, AND THAT IS THE POINT OF THE VERB.**
`STrack::feelFlowStale()` ⇒ the INVALID pose, whatever is still cached —
line for line what `SMainWindow::updateFeelFlowPuppet_` does. Staleness is
decided by the PAINTER, never inside the pose function
(`main/objects/track/CONTRACT.md` inv. 31), so putting the same decision in the
verb is what makes the gate a statement about what is on screen rather than
about a library call. A verb that skipped it would report a moving figure while
the dock showed the dim "no fresh analysis" one.

**ONE SUMMED BOUND, not ten per-component ones.** `minAbsSum`/`maxAbsSum` bound
`|bounceY|+|sway|+|armSwing|+|headNod|+|hipShift|`. What a case actually needs to
separate is "the figure is MOVING" from "the figure is STILL", and any single
joint can legitimately sit near zero at a given phase while the body as a whole
is in motion — a per-component floor would be pinning a phase. `contains=`
against the full `sFeelFlowPoseDescribe` line is the DETERMINISM claim: the same
frame twice, every component at 4 decimals.

The describe line is ALWAYS `qDebug()`'d, pass or fail. That is how a case
measures a bound before pinning it, which is this repo's rule and is how
`feel_flow_puppet.qxa`'s `minAbsSum="0.50"` (measured 1.7818) was arrived at.

Gate: `qxa.feel_flow_puppet` plus `action_roundtrip_test`. **Watched failing
under TWO sabotages, one per layer, and the SPLIT is the finding.** A pose
function returning a constant nonzero pose fails THREE of the seven pose
assertions — the past-material `maxAbsSum` and both determinism `contains=`
lines — while the mid-material `minAbsSum` floor passes (a floor cannot catch
a constant that clears it) and **neither `valid="0"` phase fires at all**,
because the verb applies the stale rule BEFORE calling the pose function, so a
sabotaged function is unreachable from them by construction. The mirror
therefore needs its own sabotage: dropping the stale check from this verb
fails the post-`set-track-volume` phase, which then reports the exact pre-edit
pose where the dock would show the dim "no fresh analysis" figure. The
BEFORE-analysis `valid="0"` passes even then, honestly — there is no result
yet, so the snapshot is empty and the pose is invalid by the DATA rather than
by the rule; only the post-edit phase can separate "stale" from "absent".

NOT gated: the WIDGET's own use of the pose. `grabPng` is coverage, never an
oracle — a `paintEvent` that ignored its member entirely would still produce a
file and still pass, and nothing here classifies those pixels the way
`assert-take-lane` classifies a take row. A pixel gate on a stick figure would
be pinning aesthetics, which M3e explicitly does not.

## The detail-pane verbs (fix/detail-pane-layout, 2026-08-31)

`assert-track-detail-layout` and `double-click-control`
(`testkit/src/sdetailpanetestactions.cpp`), both routed through
`SMainWindow` — testkit may not include `app/timeline` (inv. 5), the same
reason `assert-track-head` and `describeFeelFlow` go that way.

**A CRUSHED LAYOUT IS A GEOMETRY DEFECT, WHICH IS THE ONE KIND OF PAINT
PROBLEM A HEADLESS RUN CAN MEASURE DIRECTLY.** `screenshot` grabs the SCREEN's
root window, blank under `QT_QPA_PLATFORM=offscreen`, and the pixel verbs
(`assert-track-head`, `assert-lane-alignment`, `assert-take-lane`) each build
one specific widget and classify its rendered colours. Neither is needed here:
"this widget was given less height than it says it needs" and "these two
rectangles intersect" are questions about `QWidget::geometry()`, and the audit
asks them over the panel's whole layout tree.

Three things the verb does that a naive version would get wrong:

- **It measures the HONEST minimum**, `qMax( minimumHeight(),
  minimumSizeHint().height() )` — deliberately NOT what Qt's `qSmartMinSize()`
  computes, which REPLACES the layout-derived minimum with an explicit one.
  Repeating Qt's rule here would repeat the bug and the audit would report a
  crushed panel as healthy.
- **It flattens sub-layouts.** Every widget in one parent's layout TREE shares
  that parent's coordinate space, so "no two may overlap" is one statement
  about the tree, not one per `QBoxLayout`.
- **It SHOWS the panel, with `WA_DontShowOnScreen`.** A widget that is not
  visible never RECEIVES a resize event — `QWidgetPrivate::setGeometry_sys`
  only sets `WA_PendingResizeEvent` and defers it to the show — and a
  `QScrollArea` lays its viewport out from its own `resizeEvent`. The first
  version of this audit did `resize()` + `layout()->activate()` on a hidden
  panel and reported the SAME counts at 200 px and at 900 px, which is the
  tell. `WA_DontShowOnScreen` is what keeps that safe: Qt treats the widget as
  visible, the window system never maps it, and a qxa run on a real platform
  plugin still puts nothing on the developer's desktop.

`double-click-control` sends a real `MouseButtonDblClick` and NOT a press
first: on a QSlider the style may jump the handle to the click position, which
would move the value the double-click is about to restore and make the
assertion measure two gestures. What is under test is the
`MouseButtonDblClick` filter.

It carries no `expectReject` of its own — it REJECTS (returns failure) when the
control cannot be reached, and the script's own `expectReject="true"` is what
turns that into an assertion. An earlier version answered "could not reach it"
with success plus a private flag, and the framework's marker then fought it.

Both verbs assert the MODEL after the gesture, never the widget: the Clip
Detail pane's whole failure mode is a field that shows the default while the
model keeps the old value.

**`assert-system-lane` (proposal 45 M1)** is the only verb that can see a
system lane at all: such a lane is not among its root's `childLinks()`, so
`assert-track-count` cannot count it and no index path addresses it.

The attribute that BITES is `expectPath`, and the reason is the pattern this
repo has now paid for four times (proposal 39 M2, proposal 41 M5,
`fix/take-lane-domain`, `fix/take-lane-capture-align`): the obvious assertion
sits below the defect. `role`, `hidden`, `name`, `plugins` and `volume` are all
perfectly correct while `strackpath::pathOf()` — the call every track head
derives its commit address from — answers `{}`, the address of the root mixer.
Only the round trip through `pathOf()` can see that.

Two testkit facts learned while writing that case, recorded so they are not
rediscovered: **an XML comment may not contain `--`** (it cost three parse
failures before the first run), and **`assert-log` examines only the window
since the action it FOLLOWS**, so an assertion about what a `load-project`
logged has to sit directly under the load rather than at the end of the case.

## The UI-font and Track Detail section verbs (QBX-102)

`assert-ui-fonts`, `track-detail-section` and `assert-track-detail-sections`
(`testkit/src/suifonttestactions.cpp`), all routed through `SMainWindow` for
inv. 5's reason. Each seam builds the REAL widget (a head, a scratch mixer
pane's strip, a `STrackDetailPanel`, the live Extern file list and media
browser) and reads it; `track-detail-section` clicks the REAL header button.

- **A fresh panel per call is load-bearing.** A section state kept in the
  clicked panel rather than the project cannot pass
  `assert-track-detail-sections`, which always builds a new one.
- **`<mount>Set` (Qt::WA_SetFont) is the field that bites on Windows and
  Linux.** There `treeFont()` is the application font, and on this repo's
  Linux box the application font is already 9 pt, so size and equality alone
  pass with every `setFont()` deleted. Watched: removing each of the four new
  `setFont()` calls fails the case through its `Set` field.
- `track-detail-section` is ABSOLUTE (`collapsed=`) and clicks only when the
  panel shows the other state; an unknown `section` is REJECTED.

## The window-layout and lane-view verbs (proposal 46, 2026-09-06)

**`save-window-layout`** drives `SMainWindow::saveWindowLayout( force )` and
asserts what it did. Two properties, both real:

- forced, the method writes a non-empty blob under BOTH `ui/windowGeometry`
  and `ui/windowState`;
- unforced, in a `--test-case` run, it writes **nothing** — the suppression
  every automatic caller relies on.

**IT RESTORES BOTH KEYS BEFORE IT ASSERTS ANYTHING.** It snapshots them
(including *whether they existed*, because putting an empty `QByteArray` where
there was no key is a different state and `restoreWindowLayout()` tells the two
apart), writes them back — `remove()`ing them again when they were absent — and
only then compares. So a FAILING run leaves the developer's INI byte-for-byte
as it found it, which is why this case needs no key-ownership header the way a
`set-option` case does, and why it is not `RUN_SERIAL`.

**It gates the METHOD, never the wiring that was the actual bug.** `fileExit()`
now routes through `close()`, whose `promptSaveUnsavedChanges()` is a modal
`exec()` and whose success ends the process; `aboutToQuit` is the same. Neither
has a headless route, and the PR says so rather than letting a green case imply
otherwise.

**`assert-lane-view`** gained `laneScale`, `takesExpanded` and `automation`
(proposal 46 M3). All three read the TRACK, so they work with no arranger — the
state a case is in immediately after `load-project`. `automation` is checked
whenever the attribute is PRESENT, the empty string included: "this track shows
no automation lane" is a thing a case needs to say, and a
written-only-when-non-empty rule could not express it.

**A row-count assertion after a `load-project` proved nothing until QBX-316**
(`main/shell/CONTRACT.md` inv. 60): the arranger stayed bound to the previous
load's mixer. Since QBX-316 a load REBINDS it, so an arranger-side read on the
far side of a save/load reads the loaded document. One known gap there:
QBX-317 (a shown automation lane gets no row in an arranger built over a loaded
project), which is why `lane_view_persists` asserts no row count after its
reload.

## `load-project` vs `open-project` (QBX-316)

Two verbs open a saved project, and they differ on purpose:

- **`load-project` loads INTO the live `SProject`.** Same object, so the
  undo history is kept (`verify-undo` across a load counts both sides), and no project switch
  runs. Since QBX-316 the shell REBINDS after it: the master tab is rebuilt
  for the loaded root, the old editors are deleted and arrangement tabs close
  (`SProject::loaded()` -> `SMainWindow::rebindAfterLoad_()`), and since
  QBX-349 the palette re-reads every property on the same signal, so
  `assert-project-surfaces` after a load reads the loaded file (shell inv. 78).
- **`open-project` is File -> Open**: close, new `SProject`, load,
  `setCurrentProject()` again. Use it when the claim is about the switch itself
  (QBX-291 built it for design D9's inert loaded arm, which QBX-382 replaced:
  an armed instrument track now arrives live and an armed audio-input track
  arrives disarmed, on this route and after `load-project` alike).

**Why the rebind and not "route `load-project` through the UI path".** QBX-316
allowed either, and both were measured over the 90 cases that use
`load-project` (89 enabled):

- *rebind* (chosen): 89/89 pass. The rebind FIRES in 6 cases --
  `lane_view_persists`, `tabs_master_only` (the gates), and
  `selection_purge_across_roots`, `send_lane_rows`,
  `track_detail_sections_and_fonts`, `track_list_view_roundtrip`. Of those
  four only `track_list_view_roundtrip` changes meaning, and it gains: its
  post-load `secondWidth`/`scrollX` now read an arranger built from the file
  instead of the one the case had just zoomed. `selection_purge_across_roots`
  was re-sabotaged with the rebind in place (both its wires, the per-name
  `arrangementUnregistered` and `arrangementsCleared`): each still fails it,
  so deleting the old tabs did not take over its gate.
- *UI path* (every `load-project` run as `open-project`): 8 of 89 FAIL --
  five by `verify-undo` (`clip_properties_actions`, `clip_volume_pan`,
  `exact_stretch_roundtrip`, `formant_shift_offset`,
  `warp_anchors_roundtrip`: the switch clears the undo history the case's
  undo pass walks), two through the extern-file list
  (`collect_external_media_missing`, `sample_missing_survives`), and
  `tabs_master_only`. It would also silently change what every
  property-survives-load case means (`record_mode_ini_seed` and the
  conventions about in-memory properties), and make the two verbs one.

*(Correction, QBX-169, 2026-12-02: the PROPERTIES no longer survive
`load-project`. The author decided the verb matches File -> Open there, so
`SLoadProjectAction` resets them to `SProjectProps::defaults()` before the
file's keys are read, and a key the file lacks reads its default whichever verb
loaded it. Before the change a temporary probe measured, over the 114 loads in
the 99 enabled cases that use `load-project`, every key on which the merge and
the reset would answer differently: there were none, so no case relied on the
merge, and none changed meaning except to gain - a save -> load round trip
of a property now gates that the key was SAVED, where before an unsaved key
survived from memory. Measured on `track_detail_sections_and_fonts` with its
`trackDetailSlidersCollapsed` key dropped from the serializer: it PASSED
without the reset and FAILS with it. `record_mode_ini_seed` and `auto_fade_seed` now gate plan 53 §5.2's
hazard directly: a file that LACKS the key, loaded into a project the INI just
seeded, reads the default. Gate for the reset itself:
`load_project_resets_properties`. What still differs from `open-project` is
everything this section lists above: the object, the undo history and the
project switch.)*

---

## The SEND verbs (proposal 47)

`assert-sends` reads a lane's taps back through the model. **In M0 it was the
only thing that could bite**, the missing-sample placeholder's shape: before a
bus existed, a tap that round-tripped wrong and a tap that was silently dropped
were equally inaudible, so no audio assertion could separate them.

`assert-send-inputs` reads a SEND BUS's own inputs off the live `twMixer` — the
send-side twin of `assert-master-inputs`, and **the only thing that can gate
D9**. A live lane does not feed a send; that cannot be measured through a
render, because `startRender()` SUSPENDS every live lane (21 L1b), so by the
time there is audio the condition under test is gone. The decision lives in the
wiring pass, so that is where it is measured.

`assert-send-strip` / `send-strip-set` build the Track Detail dock's Sends
section OFF SCREEN over the real panel and drive its REAL controls.
**`send-strip-set` sets the widget and lets Qt deliver the signal, so a missing
`connect()` fails** — a verb that called the handler directly would pass with
the checkbox wired to nothing. That is the one class of UI defect this repo can
gate; a context menu still cannot be, which is why proposal 41's and 45's menu
items are hand-verified.

**The two verbs resolve a lane by two different routes, and neither is
`laneAt`.** The strip verbs go through the shell (`SMainWindow::describeSendStrip`
/ `driveSendStrip`), which uses `splacements::laneBySpec` — a SEND lane has a
strip of its own (it may feed another send) and `laneAt` cannot resolve a
system-lane sentinel at all. The first version used `laneAt`, so `$send:Reverb`
returned an EMPTY description and every assertion read nothing rather than
failing on the lane. `assert-send-inputs` instead asks the mixer's own send list
(`systemLaneIndexNamed`, falling back to a `$sendN` index), because what it
reads is a BUS and buses are indexed, not addressed — so its `lane=` takes a
bare name or `$send0`, and **not** the `$send:<name>` form.

**Two harness lessons this proposal re-paid**, both already recorded for
proposal 45 and both of which still caught these cases out:

* `assert-log`'s window opens at the preceding NON-`assert-log` action. The
  cycle break happens while the project is ADOPTED, not during the render, so
  an assertion placed after the `<render>` — or after an intervening
  `assert-sends`, which advances the window just as well — reads an empty
  window and reports "OK — 0 records" over a live failure.
* `maxCount` alone still asserts a floor of one. A negative assertion needs
  `minCount="0" maxCount="0"`.

## `assert-return-track` (proposal 55 M2)

Reads a return track's model AND its LIVE wiring: `routed=1` means the tap is
the return chain's input and reads the source insert (`STrack::returnRouted`),
`mask=` is what the pass handed the source slot. 47's assert-master-inputs
lesson again: a wired and a wiped route are both silent on a quiet fixture, so
the wiring is the only place a case can tell them apart.

## `assert-plugin-sidechain` (proposal 55 M4)

Reads a keyed slot's model AND its LIVE wiring: `wired=1` means port 1 of the
slot's insert reads the key lane's tap component (`STrack::pluginSlotKeyWired`),
`mapping=` is a substring of what the processor decided (`describeKey`). The
same lesson as `assert-return-track`: a wired and a wiped key are both silent on
a quiet fixture.

## `assert-render-policy maxDepthDrops= minPlanDepth=` (proposal 55 M4, T7)

MAXIMUM on the dependencies `CaptureRevalidator::expandNode_`'s depth guard
refused (a dependency it refuses is a page nothing planned) and MINIMUM on the
deepest expansion reached -- the witness that a case is as deep as it claims.
Both read the project scheduler's cumulative `graphStats()`.

## `assert-track-pan` (proposal 49 M3)

`trackPath` / `pan` / `tolerance`, reading `STrack::getPan()`.

- **It reads the STORED pan, deliberately, and never what a lane is reading.**
  The thing it exists to catch is `set-track-pan` on a Read-family lane: that
  verb must write a POINT at the locator and leave `pan_` alone, and every
  AUDIO assertion in the suite passes either way, because a point at the
  locator and a stored value at the same number sound identical. Pair it with
  `assert-automation-value` — one says the lane gained the value, the other
  says the knob did not.
- **It is a LANE-addressing verb, so it needs a row in `action_roundtrip_test`'s
  `kLaneRows`** (AC5.6's audit). Missing that row is what failed the test on
  the first M3 build: a verb that addresses a lane and declares no lane row is
  reported as an unaudited address, not as a bad attribute.
- Numbers go through `QString::number` / `QString::toDouble`, never
  `QLocale` — this box's `LC_NUMERIC` is `de_DE`, and a locale-aware parse
  reads `0.5` as `0` (proposal 49 trap T9).

## Anything measured over a playback capture (QBX-222)

`dump-playback-capture` writes what the capture backend recorded. **Captured
frame 0 is the DEVICE START, not the locator position playback began from.**

- **The number of leading silent frames is a wall-clock quantity of the
  machine.** `twSpeaker::monitorReadaheadBuffer` starts the backend once the
  readahead reports ready, but that test is weaker than "the page at the start
  position is frozen and valid": when the first callback beats it,
  `twAudioEngine`'s page lookup takes its graceful-degradation branch and emits
  ONE BLOCK OF SILENCE. It leaves **no trace in the log** — the FOUND and
  UNDERRUN messages share one rate-limited counter (`% 500` and `% 50`) — so
  the only evidence is the recording's length, one block longer than usual.
  CORRECTED 2026-12-08 (QBX-397): the mechanism in this bullet was a
  hypothesis, and measuring refuted it. `stopOutput` now logs a `[START]` line
  per transport start, and a real slip read "start page READY ... 1 block(s)
  zero-filled before it played (first saw state=2 engine=2); first pull
  1024/1024 frames, lookup=found, exit=full" - the page was frozen and found;
  the silent block came from the device calling back before the speaker had
  published PLAYING. That is fixed (playback CONTRACT inv. 3) and gated by
  `transport_start_first_block`, which asserts a capture's FIRST block at full
  level. The bullets below still stand as a budget: the RT's start-page lookup
  is a try-lock and could in principle still miss.
- **So bound the start with `assert-audio-onset` and begin the measurement
  window one device block in.** 1024 frames is the house tolerance, the same
  one `assert-metronome-clicks` uses and for the same reason; that verb's
  contract has said so since proposal 21 L5 ("a wall-clock quantity of the
  box"). That verb now anchors its grid on the SECOND onset for the same
  reason, since the first one's POSITION is that wall-clock quantity and not
  only its level (QBX-227).
- **A window at frame 0 with a tight band is the shape to look for.** It cost
  two unexplained flakes two months apart, both on correct builds and both
  reported as though the DSP had moved: `0.4823` against `[0.5401, 0.5735]` on
  a 4096-frame window (`plan/STATE.md`, 2026-08-22) and `0.272503` against
  `[0.350061, 0.427853]` on a 2048-frame one (CI run 40100984951, 2026-10-24).
  Both are close to `golden * sqrt((N - 1024) / N)` and NEITHER is that
  number: for the 2048-frame case the form gives 0.277150 against a measured
  0.272503. The displaced half is measured WHERE IT LANDS, and a decay
  envelope is still moving there, so the identity is
  `rms(the surviving half, at its own position) * sqrt((N - 1024) / N)` —
  0.385377 * sqrt(1/2) = 0.272503 to six digits. The difference is 0.0046,
  inside the band's lower half, which is why the approximation passed for a
  derivation for two months and got a set of bounds sized by arithmetic
  instead of by measurement (QBX-224). The sweep that found them
  checked all 30 capture cases; the only other one reading inside the first
  block is `automation_write_pass`, where the window is 48000 frames so one
  block costs 1 % of the RMS against a band spanning a factor of 5.9 — annotated
  in place as knowingly exposed.
- **`leadSilenceFrames` is the fault injector, and a case should use it** (but
  read the QBX-168 correction under "Dump ONE capture TWICE" before relying on
  an injected file being deterministic). It
  prepends N frames of silence to the dump and logs a WARNING naming the
  injection, so a doctored recording cannot be read as a real one. It turns
  "we hope the anchor works" into a gate:
  `instrument_locate_continuity` section (c) injects one block, asserts the
  onset moved, asserts the anchored window did NOT, and carries an
  `expectReject` on the OLD unanchored window — which measures 0.272503, the
  CI failure pinned to the digit.
- **AN INJECTED SLIP DOES NOT REPLACE THE REAL ONE'S BUDGET, IT ADDS TO IT**
  (QBX-224, and this is the correction to the bullet above). Section (c) was
  first written with the injection's own magnitude as its bound — onset
  `maxFrame="1024"`, window at 1024 — while the aligned sections already spend
  that same 1024 on the real slip. Its tolerance for real slip was therefore
  zero, and it reddened CI about one run in six: onset 2048 - 63 = 1985
  against a bound of 1024, and the window back to half silence at 0.272503,
  reaching the very number the `expectReject` pins. Size such a section at
  `injected + one block`.
- **Dump ONE capture TWICE to make the stack deterministic.**
  `capturedAudio()` is a read, so two `dump-playback-capture` elements after a
  single pass differ in exactly one thing. A file with `leadSilenceFrames`
  twice the tolerated block is bit-for-bit the shape of the singly-injected
  file WHEN THE CAPTURE ITSELF SLIPPED, so putting the singly-injected
  section's own bounds on it asks "would that section survive a real slip?"
  on every run and on any box. That is section (d), and it is the only thing
  holding (c)'s bounds: on an aligned capture both of (c)'s corrected bounds
  still pass when reverted (onset 961 is under 1024 as well as 2048, and the
  old window moves 0.8 % against a 10 % band), so (c) states the rule and (d)
  is the gate.

  CORRECTION, 2026-12-08 (QBX-168): "on every run and on any box" was false,
  and (d) became the case's flake. Every dump of one pass carries that pass's
  REAL slip, so a file injected onto the raw recording has `injected + real`
  lead, not `injected`. Measured over every CI Linux job log since QBX-224:
  7 failures in 482 jobs, all in (d) and all with one signature — the third
  pass slipped one block, (c)'s file came to onset 1985 and PASSED, (d)'s came
  to onset 3009 against (c)'s 2048 and to 0.272503 in (c)'s window. (d) had
  rebuilt QBX-224's stack one level up. **What makes the stacked file
  deterministic is `stripLeadZeroBlocks`**: before injecting, the dump drops
  the recording's leading blocks (entries of the capture's block log, 1024
  frames headless) whose every sample on every channel compares equal to
  `0.0f`, stopping at the first that does not, and logs how many at WARNING
  (`stripped N leading all-zero block(s)`, N may be 0). Then the lead IS the
  injection. It cannot strip material: a block holding any other value — a
  denormal, a dither bit — ends the strip, and the case proves it from the
  other side by asserting a stripped dump BYTE-IDENTICAL to an offline render
  of the same span (`assert-file-identical` over 4096 frames from timeline
  96000), which a strip that took one block of material would shift. Inject
  onto the raw recording only when the section budgets the real slip on top.
- **Never assert the recording's FRAME COUNT.** A case that stops on
  `wait-playhead` gets "however many blocks were pumped before the stop took
  effect" — 47 blocks locally and 48 on the CI runner for one case. It is a
  first-rate triage signal and a flaky assertion.
- **`assert-audio-onset`'s `maxFrame` can only be shown live by a SLIPPED
  recording.** On an aligned capture the onset is 0 and passes any upper bound,
  so a case that bounds the onset above without also exercising a late one has
  a bound it has never seen refuse.

## Anything that reads a page it DEMANDED (QBX-223)

`assert-clip-channels`, `assert-track-channels` and `assert-master-sums` all
declare a demand on the project's `CaptureRevalidator` and then read the
component's cache. Reading it is a discipline of its own, and all three had it
wrong in the same way until QBX-223. The rule lives once, in
`include/app/testkit/sdemandedpage.h`, and any new verb that reads a demanded
page uses it rather than re-deriving it:

* **Never `getPageIfExists()` off the audio thread.** It is a TRY-LOCK that
  returns `nullptr` whenever another thread holds the cache lock — correct for
  the audio thread, which outputs silence and tries again next frame, and wrong
  for an assertion, which has no next frame. Use `getPagesInRange()`, which
  blocks for the length of a short critical section.
* **One demand is not a guarantee, and test the EPOCH.** `GraphDemand::wait()`
  promises the demand is finished, not that a current page is cached:
  verify-at-publish re-stales a page whose component was edited mid-render
  (deliberately *before* completing the demand) and a retired node completes its
  demand as `notProduced()`. A re-staled page is not an absent one —
  `invalidatePagesInRange()` bumps the component's epoch and marks pages stale
  in place, leaving `validAspects` set — so a verb that checks only the aspects
  measures outdated audio and reports a plausible number. The test is
  `page->contentEpoch < comp->contentEpochNow()`. Spend bounded re-demands —
  never a sleep-poll; each attempt blocks on the demand itself, so a starved box
  spends the same number of demands, just slower.
* **The give-up is loud and names the wait.** `PAGE NOT READY at <pos> after N
  bounded demand(s) - <what the page looked like> - notProduced <k>`. A bounded
  wait that fell back to a quiet pass, or to a message about the thing being
  measured, is how this defect survived: the CI failure read
  `assert-clip-channels: no frozen page at 0 for clip "1,0"` and was triaged as
  a channel-width question on a bit-correct build (run `40096553722`, whose
  `selfStale=0 missPages=0` counters later confirmed the page had been there
  all along). Read a qbx CI log with
  `gh api repos/tweggen/qbx/actions/jobs/<job_id>/logs`; `gh run view` answers
  with nothing on this repository and makes a live log look lost.
* **Both halves are injectable, because neither reproduces by load.**
  `contendCacheMs` holds the cache lock on another thread across the first read
  — through `twComponent::CacheLockForTests`, a test-only seam, because
  contending threads make unavailability LIKELY and a gate needs it CERTAIN —
  and `staleAfterDemand` re-stales the page the moment its demand completes.
  Each logs a line that only its own branch produces, so a case `assert-log`s
  the injector as well as the outcome; `mc_capture_clip_width` section (d) is
  the worked example, and it asserts on the clip CI actually lost.
* **A fallback to the legacy pull must announce itself.** `assert-track-channels`
  keeps one (it is `driver="pull"`'s path and the only one under
  `SMARAGD_REVAL_WORKERS=0`), but taking it silently means the verb sometimes
  measures a different path than the one it claims; it now logs
  `falling back to the legacy pull at <pos>` with the reason.
  `assert-clip-channels` has no fallback on purpose — the pull's content-epoch
  caveat is what that verb was written to avoid.

## `assert-recording-options` / `set-recording-options` (QBX-192)

The Options -> Recording page's pair, built on the house pattern: the REAL
`SOptionsDialog`, off screen, never shown, never closed through `done()` (so
neither writes `ui/optionsLastPage`).

* `assert-recording-options` matches `contains=` / `absent=` against
  `describeRecordingPage()`, honouring `initialPage`. The dump is
  `autoFadeMs=|recordMode=|recordModeShown=|locatorAfterRecord=|expandOnLanding=|page=|treeIndex=|stackIndex=`,
  fields APPENDED, never inserted.
* `set-recording-options` sets the named controls through
  `setRecordingControl()` — which REFUSES a value no control offers, so a case
  cannot reach a state the mouse cannot — and then calls `applyRecordingPage()`
  ALONE. Not the whole `apply()`: that also writes the Audio page's device
  keys and resizes the log ring, in the developer's real INI. The cost is that
  the wiring of `applyRecordingPage()` into `apply()` is gated by nothing
  headless; it is a one-line call, and the PR's hand check covers it.
* **NO CASE CO-OWNS A KEY TO TEST THE PAGE.** When the page was built, all four
  of its keys already had an owning case, and `set-recording-options` writes
  the real INI exactly as `set-option` does. So each owner carries the page's
  round trip for its own key — load, Apply, disk (`assert-settings-file`), the
  product obeying it:

  | key | owning case |
  |---|---|
  | `audio/autoFadeMs` | `auto_fade_seed.qxa` (to a fresh project's render) |
  | `midi/recordMode` | `record_mode_ini_seed.qxa` (and shown word vs stored spelling) |
  | `transport/locatorAfterRecord` | `record_locator_stay.qxa` |
  | `takes/expandOnLanding` | `takes_auto_expand.qxa` |
  | `recording/defaultMonitorMode` | `monitor_default_option.qxa` (QBX-141: the Default lanes following what OK wrote) |

  `options_recording_page.qxa` owns nothing and writes nothing; it gates the
  page's position (appended at 8, `treeIndex == stackIndex`, every page above
  at its old number), that all four controls exist, and the seam's refusals.

## The Project Settings verbs (QBX-326)

`assert-project-settings` / `set-project-settings` are the house pattern over
`SProjectSettingsDialog` (servicesui inv. 13): the REAL dialog built off
screen on the current project, never shown. `set-project-settings` sets the
named controls through `setControl()` (which REFUSES what no control offers;
nothing is pressed then) and CLICKS the named button (`apply`, `ok`,
`cancel`) through the real `QDialogButtonBox`, so the button wiring is
exercised. What Apply submits reaches the real undo stack, so the plain
`undo` / `redo` verbs take it back as Ctrl+Z does.

`assert-project-surfaces` / `project-surface-trigger` are the OTHER controls
of the same values, through `SMainWindow` (shell inv. 75): the first read
BINDS the palette, after which a value seen arrived by signal.

None of them writes an INI key; the values live in the project, so the case
(`project_settings_dialog.qxa`) is not RUN_SERIAL.
