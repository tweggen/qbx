# POSITION_DOMAINS — who speaks which time domain

Every position bug in this codebase (including the 2026-07-12
split-clip-renders-from-file-start bug) has been a confusion between these
domains. Learn the table, then the rules.

## The domains

| Domain | Unit | Zero point | Who speaks it |
|---|---|---|---|
| **Timeline (project)** | frames @ project rate | project start | transport, locator, `SLink::startTime`, `twTrackMix::playOffset_`, RenderSession ranges |
| **Clip-relative** | frames @ project rate | clip's `startTime` | what `twTrackMix` hands a clip: `pos - clip.startTime` |
| **Component/source** | frames @ project rate | source material start (or stretched/loop-window equivalents) | `twSampleReader::pos_`, `twWavInput::playOffset_`, page-cache keys |
| **Native file** | frames @ file rate | file start | `twSampleSource` internals only |
| **Root-read** | frames @ project rate | project start + path(root) | INSIDE `AudioEngine` only (`currentPos_`, page cursor, readahead frontier, loop bounds, adopted seek), `RenderSession`'s page fetch, `twLevelProbe`'s page fetch (+ path(tap)). Proposal 60 D11 |
| **Ticks** (musical) | ticks @ PPQ 960, exact rational | the sequence's start | `SMidiSequence` events, `SMidiCut`'s window (`srcStart`/`lengthTicks`/`loopTicks`), the ruler's bars.beats. **Only `twTempoMap` converts.** |

## The rules

1. **Tracks speak clip-relative.** `twTrackMix::seekTo_nolock` and
   `freezePage_nolock` compute `pos - clip.startTime` and hand it to the
   clip's `twView`. They know nothing about slip offsets.

2. **`twView::MapPosFn` is the only translator.** The view maps
   clip-relative → component domain before `seekTo`, `freezePage`, and
   `freezePreviewPage`. `STrack` supplies the mapper per clip:
   `child.getSObject().mapTimelineToComponentPos(off)`.

3. **`SObject::mapTimelineToComponentPos` defaults to identity.**
   `SCut` overrides it (and `SCut::seekTo` uses the SAME shared map,
   `SCut::clipToReaderMap` — proposal 18 Phase 4):
   - looping reader (`twLoopReader`): identity — the loop reader is
     cut-relative, it owns its loop base internally (a `twLoopMap`);
   - plain reader (grained or not): `off + startOffset` — the reader is
     addressed in the grain OUTPUT (warped) domain, so no stretch
     conversion is applied.
   The override calls `ensureReader()` first, so the component the track
   talks to is the cut's OWN reader, never the shared `twWavInput` cursor.

   **Storage is source-authoritative (proposal 18 Phase 3):** `SCut`
   persists the slip anchor as the EXACT rational SOURCE position
   `srcStart` (plus the exact rational `stretch`); the warped-domain
   `startOffset` is DERIVED as `floor(srcStart * stretch)`. A stretch edit
   does not move the anchor, so re-stretching can never drift the window.
   Positions are domain-typed (`tw/core/twdomains.h`): mixing domains or
   transforming a length like a point is a compile error, and every
   conversion is a named function with one implementation. The waveform
   preview consumes the same maps (`SCut::clipToSourceMap`) as playback.

4. **Page caches are keyed in the component's OWN domain.** A frozen page on
   a sample reader is keyed by SOURCE position. Consequence: slipping a clip
   (changing `startOffset`) does NOT invalidate its pages — a slipped clip
   simply requests different source pages. Changing stretch/loop mints a new
   reader (fresh cache) via `SCut::rebuildReader`'s chain-descriptor check.

5. **Rate conversion happens at exactly one seam.**
   `twWavInput::getSource()` and `calcOutputTo` go through
   `twSampleSource::viewAtRate(env.getSRate())`. Everything above that seam
   (readers, cuts, tracks, mixer, render) speaks project-rate frames. Never
   convert rates anywhere else; never hand out the native-rate source.

6. **RenderSession positions are absolute timeline.** The render loop's page
   positions are `startOffsetSamples_ + samplesWritten` (a marked range does
   NOT start at 0). The app's locator is also absolute timeline; sessions
   publish it via `onPosition` callbacks.

7. **An `SMidiCut` speaks FRAMES on every side the track sees, and the
   tick→frame conversion happens exactly ONCE per value, inside the cut**
   (proposal 37 D2). The window is stored in musical ticks — that is what makes
   a tempo change keep the same notes inside the clip — but `getDuration()`,
   `loopLength()`, `startOffset()`, `SLink::startTime` and the event sequence
   the engine reads are all frames, derived in one place
   (`SMidiCut::rebuild_nolock`) by multiplying an exact tick value by the tempo
   map's exact frames-per-tick and flooring once. `twTempoMap` (tw/events) is
   the ONLY converter and the single tempo authority; `SProject::getBPMTempo()`
   is a derived view of it. Nobody outside may compute a tick from a frame by
   multiplying.

   The same rule governs a PLACEMENT: an `SLink` with `timebase = beats` (the
   default for event content) carries an exact `startTicks` as the authority
   and derives `startTime`; `set-tempo` re-derives the frames and never touches
   the ticks, so repeated tempo edits cannot drift.

## Historical failures these rules encode

- Tail of a split clip played the source from 0: the freeze path seeked the
  reader with a clip-relative position and nobody added `startOffset`
  (fixed by rules 2–3).
- Marked range starting at t>0 rendered the region starting at 0: rule 6.
- Clip audio bleeding ~0.19 s past its end: a frozen page always carries a
  full page of source; the TRACK must clamp mixing to the clip window (see
  CLIP_MODEL.md).

## The root is read ahead (proposal 60 D11; M4 = QBX-409, M6 = QBX-411)

Every sum of the frozen graph aligns its inputs, so a root's output at
position X carries the timeline's frame X - path(root). A consumer that wants
timeline frame P therefore reads the root at the ROOT-READ position
P + path(root), and that offset is applied at exactly one seam per consumer:

- `RenderSession`: the page loop fetches at `startOffset + written +
  path(root)`; `onPosition` publishes timeline.
- `AudioEngine`: everything it owns is root-read; everything crossing its API
  (`seekTo`, `requestSeek`, `setLoopBoundaries`, `currentPosition`) is
  timeline. A read-ahead change is adopted together with a seek, or (M8,
  QBX-413) while the transport runs by a FLIP that moves the root-read
  position and the read-ahead by the same amount, so the timeline does not
  move (playback CONTRACT, the read-ahead section, item 6).
- `twLevelProbe`: measures its tap at `pos + path(tap)` (a track's rewire
  carries its material path(track) late in its own output).

Nothing else may add or remove the offset. The transport, the locator, the
published playhead, loop bounds, the live lane's gate and the record anchor
stay timeline. Since M10 (QBX-414) the live lane's backing delay D enters at
the same seams, signed: the RT reads the root at `P + path(root) - D` (a
negative root-read position is a lead-in of silence, playback CONTRACT,
read-ahead item 7), and the live pump reads each frozen input at
`pos + path(input) + S - D` and the metronome at `pos + S - D`
(`twLiveTrackPlan::frozenOffsets`, `inputOffset`; shell inv. 97). Since M11
(QBX-415) the drawn playhead and the meters show the HEARD position, the
locator less out + D (shell inv. 6): still a timeline position, read off the
raw locator by one conversion, and never an offset any engine read applies.
(Until M12, QBX-416, this paragraph ended "The live pump (M10) does not read
ahead yet.") Since QBX-426 the pump evaluates automation where the frozen
graph does, at the material's position: each slot's lanes at
`pos - insertLin[k]` and the fader at `pos - faderLin` (the live twin of
P - Lin, plugins CONTRACT D10 item, mix CONTRACT A4; shell inv. 98 item 5).
An evaluation position, not a read offset.

Since proposal 60 M7 (QBX-412) two more consumers read a root ahead, each at
its one seam, and both store the result ALIGNED (D8):

- `SCut::buildCapture_`: the capture freezes its content's component from
  `readBase + path(component)`; capture index i is content position i.
- The NassauDigital asset bounce (`SSamplerProgram`): it freezes from
  `base + readAhead`, the readAhead being part of the bounce key.

What they produce is a SOURCE in timeline terms: a placement of a capture,
and a sampler voice, add no offset of their own.

