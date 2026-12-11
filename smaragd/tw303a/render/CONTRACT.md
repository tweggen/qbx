# tw/render — CONTRACT

Purpose: THE rendering engine — RenderSession renders a time range of a
component graph to an audio file on a worker thread, via sequential
freezePage (no seekTo state corruption) and FileSink.

Public headers: render_session.h.

Depends on: tw/core, tw/pages, tw/graph, tw/sinks, tw/playback (AudioEngine
types). Forbidden: app headers — positions/progress flow OUT through
onPosition/onProgress/onComplete callbacks only.

Invariants:
1. Page positions are ABSOLUTE timeline: currentPos = startOffsetSamples_ +
   samplesWritten (a marked range does not start at 0) —
   POSITION_DOMAINS.md rule 6.
2. Pages are requested page-aligned; each page passes as previousPage of the
   next so DSP state chains (FREEZE_PROTOCOL.md); the first page resets.
3. Callbacks run ON the render thread: handlers must be realtime-safe and
   Qt-free (THREADING.md rule 1).
4. start() rejects overlapping renders; requestCancel() is safe from any
   thread; the file is closed even on cancel/error.
5. An INVERTED range is rejected; an EMPTY one (end == start) is not. A
   zero-length render opens the writer, writes its header and closes with 0
   frames — a valid, well-formed, empty file. That is the honest render of an
   empty arrangement, and it is why the caller cannot mistake "nothing to
   render" for "the render failed". A start() that DOES fail returns false
   with errorMessage() set, and that failure is propagated:
   SAppContext::startRender returns false and hands the text back (QBX-145),
   the <render> action logs it at warn level and rejects, and the GUI shows it
   instead of opening a progress dialog that would wait forever. (It used not
   to be: an MP3 export whose writer failed to open stalled at "0%".)
9. A finished render's outcome is lastSuccess(), stored BEFORE running_ is
   cleared, so a poller that sees isRunning() turn false reads the outcome of
   that render. running_ is set true in start() before the thread is spawned,
   so a poller never sees "finished" before "started". UI dialogs POLL these
   (THREADING.md rule 1) and never reassign onProgress/onComplete, which
   belong to start()'s caller and are read by the render thread (QBX-145).
   The <render> action is such a poller: it reads lastSuccess() through
   SAppContext::renderSession() once the render stops, and rejects a failed
   render with errorMessage() at warn level (QBX-152). A mid-stream write
   failure leaves a partial file, so "the file exists" is not an outcome.
6. The frame count is ROUNDED from the extent, not truncated: the extent is a
   frame count divided by the sample rate, and a ratio that is not exactly
   representable would otherwise land one frame short of the arrangement.

How to test: `ctest -R render_test` (absolute-range content, onPosition,
page-boundary continuity against a scripted component — render/tests/);
every render_*.qxa and grain_*.qxa case end-to-end.

7. The output file's CHANNEL COUNT is the graph's, not a constant
   (proposal 36 B5). `RenderParams::channels` is 0 by default, meaning "ask
   `synthOutput->getOutputChannels()`", and the root's declared width IS
   `SProject::channels()` — so a channels='6' project renders a 6-channel file
   and a channels='1' project a mono one. A caller may pin a number; the
   render then warns if it disagrees with the graph, clamps a channel the page
   does not have to the page's last (the §4.4 read clamp) and drops the rest.
   It used to be `config.channels = 2` with the single mono page written into
   both channels ("Duplicate to stereo (temporary; proper multi-channel TBD)").
8. Frames reach the sink as INTERLEAVED BLOCKS, one call per render block —
   `AudioSink::writeFrames(interleaved, nFrames, channels)`. The old
   frame-at-a-time `writeFrame(AudioFrame&)` is retired along with `AudioFrame`
   itself, whose `MAX_CHANNELS == 2` was the hard stereo cap.

10. A RENDER WHOSE FILE COULD NOT BE WRITTEN FAILS (QBX-145, 2026-10-10).
   The writer gets `RenderParams::quality` through `setQuality()` before
   `open()`. After `flush()` the session asks FileSink for its sticky write
   error and, if there is one, completes with success=false and "Failed to
   write output file: <writer's message>"; a failing `close()` (where MP3's
   LAME flush and Info frame happen) fails it too. The render loop stops at
   the first failed write instead of rendering pages nobody can store.
   `setWriterFactory()` exists only so render_test can inject a writer that
   fails on cue. The GUI sees the outcome through lastSuccess() (inv. 9) and
   the message through errorMessage().

THE ROOT IS READ AHEAD BY ITS PATH LATENCY (proposal 60 D11, M4 = QBX-409).
start(), on the caller's (main) thread and before the render thread exists,
runs twComponent::publishPathLatency(synthOutput) -- the graph's own latency
walk (graph CONTRACT L1): it re-reads every slot's cached latency, publishes
path and align, and stales whatever a moved value changes -- and keeps
path(root). The loop then reads the root at P + path(root) for file frame P,
so every sum being aligned (D1), the file starts aligned at frame 0 and a
latent insert costs the file nothing. onPosition still publishes the TIMELINE
position. With every latency 0 the read-ahead is 0 and the loop is the pre-M4
one (proposal 60 inv. 7). The whole render range reads at most path(root)
frames past its end, which the barrier's range (from the range start)
already covers. Gate: `latency_fixture_render`, `latency_align_folder`,
`latency_automation_follows`. Playback reads the root ahead the same way since
M6 (QBX-411, playback CONTRACT).

Known debt: Extent enum in RenderParams is advisory (start/end seconds are what
counts).
