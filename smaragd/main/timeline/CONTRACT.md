# app/timeline — CONTRACT

Purpose: the arrangement UI — SStdMixerView (the timeline canvas: lanes,
clips, drag gestures, playhead), tree view, zoom scrollbar, grid toolbar,
track header/detail widgets, mixer control strip, and SClipPropertiesPanel
(the numeric/textual face of the clip window; the dock lives in the shell).

Public headers: app/timeline/*.h

Depends on (engine): tw/core, tw/graph, tw/devices, tw/playback, tw/sources.
App edges: per tools/check_layering.py (widest view module).

Invariants:

> **Numbering.** Invariants live in ONE number space shared by both spellings
> used below — the plain `N.` list items and the `### inv. N` headings. A number,
> once issued, is NEVER reused and never re-sorted: other CONTRACTs, `CLAUDE.md`,
> `.qxa` case headers and code comments all cite these by bare number, so a
> renumber silently redirects every one of them. **Document order is therefore
> not number order, and that is deliberate — allocate the next free number
> (currently 69), append, and do not tidy.**
>
> Numbers 23-37 were each issued TWICE between 2026-08-20 and 2026-09-06: the
> `### inv. N` heading block restarted at 24 while the plain list already ran to
> 26, and two later sections then appended over the top of it. The duplicates
> were re-issued as 48-62 on 2026-09-06 — the plain items moved and the heading
> block kept its numbers, because the headings carried nearly every external
> citation. `plan/STATE.md` predates that and still calls the `media:` drop
> branch "invariant 23"; it is now inv. 56.

1. Paint paths never block: previews come from page caches with stale
   fallback; locator repaints are driven by the main-thread pump, never by
   audio threads (THREADING.md rule 1).
2. Clip content drawing goes through SObjectRenderer
   (getInlineRenderer()) — do not dynamic_cast concrete object types in the
   canvas (existing casts are debt, not precedent). Where the canvas must
   branch on WHAT a clip is, it asks `SObject::contentKind()`, not what the
   content happens to support: `SCutRendererInline`'s container heuristic
   (`!getRandomSource()`) would classify an event object as a container capture
   and draw a waveform of silence, and `drawTakeLane`'s `dynamic_cast<SCut*>`
   drew an event take as nothing at all. Both are fixed; a new one is a bug.
   The Clip Properties dock follows the same rule with a per-kind PAGE rather
   than a widened struct — the audio page reads SCut-only getters (slip,
   stretch, pitch, formants, warp anchors) that are deliberately not on the
   window interface, so an event clip gets its own page instead of blanks.
3. Gestures COMMIT through actions (e.g. resize-clip on release); live drag
   feedback may use the Raw setters but must leave the model consistent if
   cancelled.
4. All timeline math is frames at project rate; pixel↔frame conversion is
   owned by the view's zoom state.
5. **Lane geometry is per-row, and there is exactly one mapping.** A lane's
   height is `STrackRow::height` — tracks carry individual height scales
   (`setTrackHeightScale`) and one track may own several lanes (take lanes
   and, since proposal 37 P6, automation lanes). NOTHING may compute `row * trackHeight`:
   row→pixel is `SStdMixerView::rowTop()/rowHeight()`, pixel→row is
   `rowAtLaneY()`, and the view-space face of both is
   `SMVActualView::laneTop()/laneHeight()/rowAtViewY()`. The control column
   uses the SAME functions (`controlYOfRow`/`rowAtControlY`) — that identity
   is what keeps the track heads glued to their lanes, and it is asserted by
   lane_alignment.qxa. `getTrackHeight()` is the BASE height (what vertical
   zoom scales), never a given lane's height.
6. **qTrackControlBox_ is a fixed viewport.** Its geometry belongs to the
   holder's layout; the heads inside it carry the vertical scroll and are
   clipped by it. Never move/resize the box — the next layout activation
   silently undoes it, which is exactly how the heads used to come unstuck.
   Qt's own clipping only handles a head whose top is negative; a head
   straddling `[0, SMV_TIME_RULER_HEIGHT)` needs the explicit clamp inv. 53
   describes.
7. A QWidget subclass here must draw its own style-sheet background
   (`WA_StyledBackground` + a `PE_Widget` paintEvent, or a plain paintEvent).
   Declaring a background in a sheet suppresses the palette fill, so a
   subclass without one leaves stale pixels. Scope sheet selectors to the
   class: a bare `QWidget {…}` rule cascades onto every child.
8. Widgets that follow the SELECTION never cache an SLink*: they re-resolve
   SApplication::getCurrentSelectionPaths() on every refresh, because any
   action can destroy a selected link. They refresh off
   SProject::arrangementChanged (selection changes are actions, so they
   already emit it) — there is deliberately no selectionChanged signal.
9. A selection-following widget that also EDITS must survive being refreshed
   by its own commit: re-entrancy flag, blocked signals on every programmatic
   write, commits on editingFinished/clicked only (never valueChanged), and
   no setFocus() from the refresh path. See SClipPropertiesPanel.
10. Level meters (proposal 34) read FROZEN PAGES through
   twComponent::getPageIfExists and never block, wait or demand: a miss decays
   the meter, it does not stall it. The tap is the track's ROOT component (its
   twRewire) — post-fader, post-FX, and the only per-track component that
   caches pages (twTrackMix allocates a fresh page per call; twPluginChain
   forwards). Meters follow mute/solo by an EXPLICIT model check as well as the
   emergent nulled-plug behaviour, so the result is order-independent. That
   check is `ssolo::isLaneAudible` (app/model/ssolorules.h) and MUST NOT be
   re-spelled here: the rule is whole-tree (a soloed lane keeps its ancestor
   folders audible, a soloed folder keeps its subtree audible), and the two
   meter call sites' local copies of the old direct-children-only rule are how
   the meter and the ear could disagree about a nested lane.
11. A meter must not repaint unless what it would DRAW changed: pixel-quantized
   comparison against what was last PAINTED (not last computed), sub-rect
   update(), and zero work at all when hidden. 30 heads x 30 Hz is otherwise a
   repaint storm, and a 20 dB/s decay moves a 48 px bar by well under a pixel
   per tick. The sub-rect path is kept for the ONE-LANE case specifically —
   which since proposal 36 B8 means a MONO project only, because a head shows
   `min(width, MONITOR_LANES)` lanes and a stereo project therefore draws two
   (inv. 11a). The clause read "every head on a mono or stereo project" until
   B9. A multi-lane meter still tests before
   repainting, but repaints the widget, because the lanes move on both axes and
   a union of per-lane rects would buy nothing on the handful that exist.

11b. **Every meter carries a dB TICK SCALE, drawn by `SLevelMeter` itself**
   (QBX-101), so the track head, the Track Detail dock, the transport master
   meter and every mixer strip get it without a mount knowing.
   - Ticks are placed with `dbToPx()`, the bars' own mapping, so a tick sits
     exactly where its dB value lights up. Gated: a 0 dBFS peak lights to the
     0 dB tick's pixel.
   - Minor ticks are GRAY notches from each LANE's leading edge, half the
     lane wide (at least 1 px), so every lane's reading stays visible on a
     tick row. A stereo track head's 3 px lanes are the case that forced
     "per lane" and "half".
   - The 0 dB tick is WHITE, `ZERO_TICK_PX` (2) thick, and spans the whole
     short axis, frame included.
   - The scale is drawn LAST, over a lit bar.
   - The step is the smallest of 3/6/12/24 dB that keeps ticks
     `MIN_TICK_SPACING_PX` (4) apart on the bar's length: 3 dB on a 240 px
     strip, 12 dB on a 40 px head.
   - The scale is static, so the sub-rect repaint of inv. 11 needs no change:
     `paintEvent` redraws the ticks inside whatever band it was asked for.
   - `describe()` appends `tickStep`, `ticks` and `zeroPx`.
   Gate: `levelmeter_ticks_test`, a PIXEL test over real meters (1 lane at 240
   and 48 px, 2 lanes Split and Grow, 6 lanes Grow, horizontal 72 px). Watched
   failing under eight sabotages:
   - no scale;
   - a thin, a short and a gray 0 dB tick;
   - a one-row offset;
   - one notch across the whole widget;
   - no thinning;
   - ticks hidden where the bar is lit.

11a. **How many lanes a meter shows is the MOUNT's decision** (proposal 36 B8),
   and `SLevelMeter` implements both answers rather than choosing:
   - The **track head** and the **transport master meter** show
     `min(width, SLevelMeter::MONITOR_LANES)` = at most TWO, dividing a fixed
     8 px `BAR_THICKNESS` among them. This follows the device rule twSpeaker
     states (`L = ch0; R = (width >= 2) ? ch1 : ch0`, the rest computed in full
     and dropped at the device): a 120 px control column has ~13 px of slack
     (proposal 34's measurement), six lanes in it would be 1 px each, and
     capping at the pair you can actually HEAR is the one reduction the product
     already commits to.
   - The **Track Detail dock** shows EVERY channel and grows its short axis to
     do it (`setGrowWithLanes`). It is the answer to "where do I see channel 4".
   The cap is ANNOUNCED, never silent: `describe()` reports `lanes` and `width`
   as separate fields, and the tooltip names the project's width and points at
   the dock. A user seeing two bars on a six-channel project can find out why.
   The width comes from the TAP's `getOutputChannels()`, not from `SProject`, so
   the meter and the audio read one number — the same number §4.5's
   width-mismatch rule compares a cached page against.

11c. **A mount that wants a FIXED-LENGTH bar pins it with
   `SLevelMeter::setPinnedLength()`, never with its own
   `setMinimumWidth`/`setMaximumWidth`.** `applySizeConstraints_()` sets BOTH
   axes every time it runs — it has to, or flipping the orientation would leave
   the previous axis pinned — and it runs on every lane-count change, so a pin
   applied from outside is DISCARDED by the next `setLanes()`. Silently, and
   once, which is the hardest shape to report. Measured: the transport
   toolbar's master meter went from a pinned 96 px to `min 24 / max
   QWIDGETSIZE_MAX` on the first metering tick after Play, collapsing the bar
   to 24 px, moving the latency readout 72 px left and sliding every toolbar
   sharing that row with the transport toolbar's own width; the Track Detail
   dock's 72 px went the same way whenever the project's channel count changed.
   The SHORT axis stays `thickness()`' business — that is what Grow mode is.
   Gated by `levelmeter_ticks_test`'s `testPinnedLength()`, which reads the
   size CONSTRAINTS (what a layout reads, and readable on a widget that was
   never shown) rather than pixels.
12. **A track-level gesture acts on the SELECTION when it is aimed into it,
   and on the clicked track alone otherwise.** That is the single rule behind
   multi-track mute/solo/arm, the structural operations (remove / indent /
   outdent / group / ungroup / lane height / take lanes) and the head drag;
   `SStdMixerView::selectionTargets()` is its ONE implementation and nothing
   may re-spell it. Aiming outside the selection must never reach a lane the
   pointer is not on. Consequences that are easy to get wrong:
   - The set lives on the MODEL (`SStdMixer`, QPointers so a removed track
     cannot dangle) with one distinguished PRIMARY — the lane the Track Detail
     dock follows. The GESTURES (which modifier does what, the Shift range
     anchor) live here, in the view.
   - Structural operations run over `pruneNestedTargets()` (outermost tracks
     only: a folder carries its subtree) and re-resolve every path BETWEEN
     steps, because each applied action shifts the indices the next one would
     have used. Order matters and is opposite per operation: remove and outdent
     go bottom-up, indent and drag-insert go top-down.
   - A broadcast is ONE undo step (a QUndoStack macro) — the user made one
     gesture. Each target gets the ABSOLUTE value the pressed button now shows,
     so a mixed selection ends up uniform rather than inverted lane by lane.
   - A press on a head's GRIP does not collapse a selection it is part of;
     that is what makes dragging several tracks possible. A press anywhere
     else on the head applies the click semantics.
13. There is ONE fader curve, app/timeline/sfadercurve.h. Both faders onto a
   track's volume (the arranger head and the Track Detail dock) use it; the
   dock previously did a naive value = dB*10 and disagreed with the arranger
   about where a given dB sits.

13a. **There is ONE pan-control spelling, app/timeline/spanscale.h** (proposal
   49 D4, landed in M0 with no mount yet). Every pan control — the arranger
   head, the Track Detail dock, the mixer strip onto a track's pan, Clip
   Properties onto a clip's — maps through it: an integer tick over -100..100
   that round-trips EXACTLY (`sPanToTick(sTickToPan(t)) == t`), the text `C` /
   `L37` / `R100` spelled from the tick (in the control, the tooltip and every
   `describe()`), and `SPAN_DEFAULT = 0.0` committed DIRECTLY on a
   double-click reset, never through a tick. A widget that formats its own pan
   text or scales by its own factor is the fader disagreement of inv. 13 again.
   Gate: `ctest -R panscale_test`.

14. **The track head's second button pair is density-gated, and the gate is
   a FIT test, not a constant** (proposal 37 P4, design 6.1). "A" (automation
   mode) is Full-density only AND only while a six-button column still fits
   the lane; "I" (instrument) additionally requires slot 0 to BE an instrument
   (`SPluginSlot::getDescriptor().isInstrument` — the DESCRIPTOR, so a slot
   whose plugin is missing on this machine keeps its identity). Five 20 px
   buttons need 108 px, six need 130, and Full starts at 132 — so an
   unconditional sixth button clips exactly the shortest Full lanes. The seam
   is `SSMVMixerControl::describeHead()`, a `describeMeter()` sibling that
   re-applies the density rules for the current size first (Qt delivers no
   resizeEvent to a widget that was never shown) and reports `fitW`/`fitH`,
   which is "hiding beats clipping" made assertable. Since QBX-292 it ends
   with `|armTip=`, the arm button's tooltip from the same function the button
   uses (`armTooltipText_()`); the tooltip names why an armed track is not
   live (`SLiveMonitor::skipReason`), refreshed on `SLiveMonitor::skipsChanged`.
   **Since QBX-170 the arm button also carries the RECORD-MODE MARK** (plan 53
   §5.2): a dot (7 px; 5 px on the 16 px Compact button) in R's top-right
   corner, coloured for the lane's resolved mode (`srecmode::resolveMode`, the recorders' resolver), shown ONLY when that
   differs from the project's mode, and a `Record mode:` line in R's tooltip,
   where the monitor mode is shown. Measured before designing it: R is in the
   head at Full (>= 132 px) and Compact (46..131 px) and hidden at Tiny (< 46),
   and a Compact column already needs 92 of a 100 px lane's 96, so a NEW
   control would have cost a button at the common lane height. The mark rides
   on R instead and costs no room; on a Tiny lane it goes with R.
   `describeHead()` appends `|recMode=<resolved>|recModeMark=<0|1>`, the mark
   read off the widgets (it and R visible), not recomputed. The head refreshes
   it on the project's `arrangementChanged` (every applied action, undo and
   redo included: the project's mode and every lane's are set by actions),
   because a FOLDER's mode changes a child lane without the child hearing of
   it; the connection is an outliving one (QBX-300), cut when the track dies.
15. **The snap spec's grid DIVISION reads the tempo map** (proposal 37 P4).
   `SSnapSpec::setGridDivision("1/16")` is parsed by
   `SQuantizeNotesAction::gridTicks()` — the ONE parser, shared with
   `quantize-notes` and the event editor — and converted through
   `twTempoMap`, the single tempo authority (D2), never by multiplying
   60/bpm. An EMPTY division is the pre-36 beat snap byte for byte, which is
   what keeps every committed case's snapped positions unchanged.
16. `SMVActualView::secondWidthChanged` is now EMITTED (it was declared and
   never fired — a FIXME in `setSecondWidth`) and carries a `double`. The
   event editor's time axis mirrors this widget's px↔frame mapping, so an
   `int` would quantise every zoom below 1 px/s. `contentView()` and
   `snapSpec()` are exposed for the SHELL, which is the only module that sees
   both app/timeline and app/eventui; the editor must not depend on the
   arranger.

17. **Automation lanes are STrackRow SUB-LANES, and the whole feature lives in
   `timeline/src/sautomationlane.{h,cpp}`** (proposal 37 P6, design 6.1).
   `STrackRow::subKind` is `{None, Take, Automation}` and `isSubLane()` reads
   it — so an automation row gets inv. 5's geometry, the track's single head
   spanning its whole lane group, and `assert-lane-alignment` for free. It also
   carries the lane's identity: `autoTarget` (the ParamRef spelling) plus
   `autoSlotIndex` for a `param:` lane, which is exactly the address every
   automation verb takes.
   - The painting, the hit test, the gesture state machine, the picker menu,
     the clip-envelope hit test and the testkit driver are ALL in that new
     file, and so are the definitions of the five `SStdMixerView` members that
     are automation code. `sstdmixerview.cpp` keeps only the call sites — it
     grew by 36 lines for the whole feature, against a budget of 100, and it is
     already the largest file in the app (see Known debt).
   - The curve is sampled PER PIXEL through `SAutomationLane::valueAt`, the
     same call `assert-automation-value` makes. Step / Linear / Exp therefore
     come out right by construction; a per-segment painter would be a second
     implementation of the interpolation and could disagree with the ear.
   - Each target draws its OWN domain (`sAutoScaleFor`): dB through THE fader
     curve for `self:Volume` (inv. 13 — anything else would put a given dB at
     different heights on the lane and on the fader), 0/1 stepped for
     `self:Muted`, the plugin's DECLARED range for `param:<id>` (asked of
     `SPluginSlot::paramRows()`, because timeline may not include tw/plugins),
     a linear factor over [0,1] for `cut:Gain`. A shared 0..1 scale would draw
     a −60 dB fade as a flat line on the floor.
   - Gestures obey inv. 3 with an explicit REVERT-THEN-ACT: the live drag
     mutates the point table directly for feedback (no engine push, no undo
     entry), and the release puts the pre-drag table back BEFORE submitting the
     verb — otherwise the action would find nothing to change, its undo step
     would be a no-op and a redo would double-apply. Click on empty space =
     `add-automation-point`, drag = one `move-automation-point`, primary-click
     on a point = `remove-automation-point`, Alt-drag = tension through
     `set-automation-points` over that one frame, Shift-drag = marquee, Delete
     = one `set-automation-points` over the marquee's span. A press this file
     claims swallows the WHOLE press/move/release triple (`consumed_`), or the
     move would fall through to the clip gestures on a lane that has no clips.
   - `cut:Gain` is drawn as an OVERLAY on the clip by the cut renderer (after
     `drawWarpMarkers`), never as a sub-lane, because the curve lives on the
     WINDOW and travels with it across placements and takes. Its gestures are
     ARMED (`setClipEnvelopeEdit`, OFF by default) — that is what keeps every
     clip-body gesture (move, slip, duplicate, stretch) exactly as it was.

18. **There is ONE pruning walk for EVERY per-track UI-state set**
   (`SStdMixerView::pruneUiState`, proposal 30 §E.5, proposal 37 P6). The
   take-lane set, the per-track height scales and the shown-automation set are
   all keyed by `STrack*`, and a removed track otherwise leaves a dangling key
   for a later track allocated at the same address to inherit — a new lane
   that mysteriously remembers a deleted one's state. The walk is over the
   MODEL, not over `rows_`: a collapsed folder's children are alive and have
   no row, and pruning against the rows would forget their state on every
   fold. It runs from `rebuildRows()`, which is the one funnel every
   structural change already passes through.

   The FOLD set used to be pruned here too, and isn't any more
   (fix/track-list-polish m): fold state moved onto `STrack` itself
   (`STrack::isCollapsed()`/`setCollapsed()`, a plain serialized attribute,
   written only when true) so it can be saved with the project. Being an
   ordinary object attribute it dies with the object automatically — no
   dangling key is possible — and it gets a save/load round trip for free
   through the path every other track attribute already takes.

19. **The head's "A" button governs EVERY automation lane the track owns** —
   its own `self:` lanes and its plugin slots' `param:` lanes alike, in one
   undo macro of `set-automation-mode` actions (proposal 37 P6). That is the
   only reading under which a single button on the head is not ambiguous the
   moment a track owns two lanes, and it matches what a per-track automation
   mode means in a reference DAW. A left click cycles Off → Trim → Read →
   Touch → Latch → Write; a right click picks. A track that owns NO lane gets a
   `self:Volume` lane created in the mode being cycled to, so the button is
   never a silent no-op. The button KEEPS the letter A at every density (three
   of the six modes start with a letter another 20 px square in the same column
   already uses); the mode is carried by colour and tooltip on screen and by
   `Amode=` in `describeHead()`, which is reported at EVERY density because the
   button hides on a short lane while the mode does not stop existing.

20. **Touch/Latch/Write are UI RECORDERS and commit ONE action per gesture**
   (`SAutomationRecorder`, app/shell, proposal 37 P6 / design D5). The engine
   cannot tell them from Read; what differs is entirely on this side. The
   arranger's fader and the plugin parameter editor's slider both feed the ONE
   app-wide recorder — which is why it lives in the shell and not in a view,
   since app/timeline and app/pluginui cannot see each other. A control write
   during a pass must NOT submit its ordinary verb: `applyVolume_` and
   `onParamSliderChanged` hand the value to the recorder and return, and the
   pass lands as a single `set-automation-points` when it ends. An action per
   block would put thirty entries a second on the undo stack.
   - While a Read-FAMILY lane exists, the control DISPLAYS the curve's value at
     the position being heard, pumped from `SApplication::meterTick` — the one
     main-thread tick that keeps running at a static position and for a tail
     after the transport stops (proposal 34). A control being RECORDED is
     exempt: it must show the hand, not the curve, or the fader fights the
     finger dragging it.
   - Plugin GESTURE punch-in (`ParamGestureBegin/End` out of the plugin) is NOT
     wired: those events reach the host only inside `process()`, on a worker
     thread, at freeze time, and there is no native plugin editor to raise one
     (proposal 33 M3). The app's own slider press/release is the punch-in.

How to test: lane_alignment.qxa (lane geometry + head placement under zoom,
scroll, per-track heights and take lanes — including inv. 53's ruler-band
clamp on whichever row a `set-lane-view topRow=` lands the scroll offset
inside, now that a requested row can be pixel-clamped short of its own top),
track_list_scroll_padding.qxa (originally fix/track-list-polish l's
row-granular padding hack; since fix/arranger-ui-fixes C the SAME numeric
gate — `assert-scroll-range`, scrolling to the scrollbar's own `maximum()`
— passes for a different reason: pixel granularity reaches the true content
bottom directly, so `maxScroll=` is now PIXELS and no longer needs the old
"+1 row" correction; the case's own numbers did not need retuning, only its
header prose describing the mechanism),
track_list_view_roundtrip.qxa (fix/track-list-polish m — fold state and
zoom/pan survive a save/load round trip, via assert-lane-view),
test_track_column_expansion.qxa,
test_track_width_dragging.qxa, clip_properties_actions.qxa (the property
verbs the panel submits), screenshot actions in the render cases;
meter_levels.qxa + meter_postfader.qxa (the meter's levels, its miss path and
its density rules, via the real head built off screen);
track_head_density.qxa (the head's density rules and the instrument /
automation buttons, through the real head built off screen);
multitrack_selection.qxa (the click semantics, the mute broadcast and its
single undo step, the multi-track head drag and Group over a selection — all
through the real widgets via select-track / track-head-toggle / drag-track);
automation_lane_gestures.qxa (add / move / delete / tension / marquee and the
clip-envelope overlay, all through the REAL mouse handlers via
drag-automation-point, each gesture one undo step, plus head/lane identity
with two automation lanes AND a take lane on one track and a PNG of the
canvas), automation_write_pass.qxa (a Touch pass over a real transport: three
ticks, ONE undo step, and the curve heard through the capture backend) and
automation_head_mode.qxa (the mode glyph at three densities and a PNG of the
head).

Known debt: sstdmixerview is the largest file in the app and knows every
object type; per-object renderer extraction (proposal 14 slices) is the
long-term shape.

21. **The ARM button is a VERB and its right-click menu is the INPUT SELECTOR**
    (proposal 21 L1b, design D9). Arm used to be a direct model write on the
    grounds that it is transport state; it is `arm-track` now because it decides
    whether a track is MONITORED — which re-wires the mixer and hands a plugin
    chain to another thread — so it must pass through the one place that owns
    that ordering, and because a user who armed the wrong lane of a
    multi-selection has the same right to undo it as one who muted it. The menu
    carries Monitor (auto/on/off), Input device and the channel mask, all over
    the SELECTION like every other head toggle, all through their verbs. The
    device and the mask are two halves of ONE portable string, and the legacy
    `recordingChannels` mask is kept in step with it so the recording path and
    the monitoring path cannot disagree about which channels this track hears.
    The tooltip ANNOUNCES the live state, including the one failure a user
    cannot otherwise see: `openLive()` refuses a device whose rate is not the
    project rate.

22. **A FOLDER LANE'S BACKGROUND IS A SUM OF ENVELOPES — never a freeze, never
    blocking, and never scaled by the lane's own fader** (proposal 39 M3).
    `STrackRendererInline::draw()` paints
    `STrack::collectChildSumEnvelope()`'s probes on the lane background, after
    the fill and before the clip loop, so the overlay sits above the background
    and behind the folder's own clips. Three things about it are load-bearing:

    - **The exact answer exists and must not be used here.**
      `folderTrack->getPreview()` already returns the folder's real summed
      output, through `SObject::straightCalcPreviewData()`'s container branch —
      and that branch reaches its pages via `requestPage()`, which DEMANDS A
      FREEZE. Calling it from `paintEvent` renders the folder on the UI thread,
      which inv. 1 forbids. The overlay is therefore built from previews that
      already exist: it over-states where children are out of phase, and it
      cannot see child plugins, instruments or automation, which live only in
      frozen pages. It is a hint about where material is, not a meter.
    - **The lane's own fader, mute and inserts are nowhere in it.** That is
      M2's rule ("a drawn waveform describes the audio its object PRODUCES; the
      lane it is drawn on never scales it"), and this overlay IS the lane. A
      child one level down is not the lane being drawn on, so a child's own
      fader does scale its contribution.
    - **The colour is DERIVED from the lane's final colour**
      (`STrackRendererInline::laneFillColor()` lightened, at partial alpha),
      never a fourth hardcoded constant, so it follows selection and every
      `STrackColorModifier` state. What is contractual is the RELATION, and it
      is measured: strictly lighter in luminance than the lane fill, strictly
      darker than the clip body `QColor(160,160,160)`. Gate:
      `assert-lane-overlay` in `folder_sum_preview.qxa` — the first thing in
      this repo that gates the arranger CANVAS's pixels at all.

    Cost: (visible clips in the subtree) x (lane width in pixels) probe
    lookups per repaint, each an index into an array a child's preview already
    built — about what the same clips cost on their own lanes when the folder
    is expanded. No cache, no snapshot, no invalidation, no thread.

    The collapsed folder is the whole point of it, and it is gated since
    proposal 39 M3a: `collapse-track` drives `toggleTrackCollapsed()` — the
    fold triangle's own call — so a case can shut the folder, watch every lane
    below it move up two rows, and find the same overlay, at the same pixel
    count, on the folder's row. The paint is identical either way by
    construction (the folder's row is drawn by this renderer whether or not its
    children have rows); what the gate closes is the CLAIM, not a suspected bug.

23. **A take-lane click SELECTS THE STACK, and Alt on the body slips the TAKE
    UNDER THE POINTER, not the active one.** A plain click still submits
    `SSelectTakeAction` (the comping gesture, proposal 17 phase 3) — but it
    ALSO calls the same `submitSetSelectionAction`/`submitToggleSelectionAction`
    the composite lane's own click does, on `lastClickSLink_` (the take
    STACK's own outer link — a stack is one clip on the timeline; only WHICH
    take sounds is per-lane, so there is no such thing as "select take row 2"
    in the general selection). Skipping this left whatever was selected
    before the click (or nothing) as the selection, so a keyboard command
    aimed at "the clip I just clicked" — split (`s`) being the one that
    surfaced it — silently acted on a stale, unrelated target instead.
    `SSplitClipAction` was ALREADY stack-aware (it splits every take when
    handed the stack's own path); only the click was failing to point at it.
    Alt-drag on a take-lane clip body arms a slip exactly like the composite
    lane's, with one difference: `clipDragTakeIndex_` (-1 outside a take
    lane) records WHICH take was under the pointer, so the live drag and the
    release's `SResizeClipAction` (its `take` parameter existed since phase 4
    for edit-group broadcast, and needed no change) edit that take's `SCut`
    while `lastClickSLink_` stays the stack's link throughout — for position,
    path and repaint-rect purposes only. `lastClickSLink_` must NEVER be
    fed to `ensureSCut()` while `clipDragTakeIndex_ >= 0`: it wraps an
    `STakeStack`, not (yet) an `SCut`, and `ensureSCut` treats "not an SCut"
    as "wrap it in a new one" — which would silently replace the stack's own
    link with a bogus `SCut(project, *stack)` and orphan every take in it.
    Move/stretch/loop gestures are still unclaimed on a take-lane row.

    **Every place this invariant's gestures ask "does this link carry take
    lanes" goes through `takeStackOfLink( SLink* )`, never a bare
    `dynamic_cast<STakeStack*>( &lk->getSObject() )`.** Found alongside inv.
    30: proposal 17's modern shape places a take column directly (`SLink ->
    STakeStack`), but a real saved project can also carry an OLDER shape,
    `SLink -> SCut` whose CONTENT is the `STakeStack` (loadable, not
    buildable through any verb in this suite — `add-take` always produces
    the direct shape). The bare cast matches only the modern shape, so on
    the legacy one `maxTakesOf()` counted zero takes (no row was ever
    built), `drawTakeLane()` had nothing to paint even if a row existed, and
    the take-lane press/drag handlers (the ones this invariant describes)
    could not resolve a `stack` either — showing take lanes for such a clip
    (inv. 54's rule 2) did nothing OBSERVABLE, which is exactly the
    "double-click does nothing" symptom one layer deeper. `takeStackOfLink()`
    resolves both shapes; it is deliberately scoped to take-lane
    RENDERING/INTERACTION only — the many other `dynamic_cast<STakeStack*>`
    sites in `objects/cut`'s actions (add-take, remove-take, resize-clip,
    select-take, set-clip-name/pan/volume, set-formant-*, set-pitch,
    split-clip) and in `ctPitchNudge`/`SClipPropertiesPanel` ask a different,
    per-action question (what does EDITING this clip mean on the legacy
    shape) that this resolve does not answer for them and that stays open.
    **The drawn/dragged EXTENT comes from the LINK's own object's duration
    (`lk->getSObject().getDuration()`), never the inner stack's
    (`stack->getDuration()`)**: on the legacy shape `lk->getSObject()` is
    the WRAPPING cut, whose own window governs the clip's displayed extent
    independent of the stack's raw material (it may be slipped/trimmed);
    on the modern shape `lk->getSObject()` IS the stack, so this is
    identical to what was there before and no golden or existing case moved.
    Gate: `qxa.takestack_legacy_wrap_lanes` (a hand-written `.qxp` fixture,
    `tests/legacy_takestack_wrap.qxp`, since no verb builds the shape),
    proven failing on the pre-fix binary before being fixed.

48. **A double-click on an EVENT clip opens the event editor for it**
    (`SMVActualView::mouseDoubleClickEvent`), through `SMainWindow::
    showEventEditor()` — never through `app/eventui` directly, which this
    module may not depend on (same reason `SEventTimeAxis` linking lives in
    the shell). It relies on Qt's OWN double-click delivery order: press /
    release / `MouseButtonDblClick` / release — there is no SECOND
    `QMouseEvent::MouseButtonPress` for the second click, so the leading
    press (which already ran the ordinary single-click selection handler)
    is what `lastClickSLink_`/`lastClickTrack_` hold by the time
    `mouseDoubleClickEvent` checks `contentKind()`. `tryAddMarkerAt()`
    re-resolves both at the exact double-click position as its own first
    step, which is why this check does not call `updateLastClickVars()`
    again — doing so a second time would just repeat what that call
    already did. A CONTAINER clip (anything `scutrndrinline.cpp`'s
    `cutIsContainer()` paints blue) is resolved by inv. 54 below, checked
    BEFORE this branch; any other clip is a genuine no-op (matches design:
    a plain audio clip has no editor to open). Test entry point:
    `double-click-clip` (`SStdMixerView::doubleClickClip`, `drag-clip-edge`'s
    twin).

49. **The Feel Flow compliance heatmap is a bottom band, drawn AFTER the clip
    loop, read-only and never a demand** (proposal 40 M2,
    `STrackRendererInline::drawFeelFlowBand`). It is deliberately NOT in the
    slot proposal 39's folder-sum overlay uses (right after the lane fill,
    before the clips): that slot is BEHIND every clip body and would paint
    the band invisible on exactly the clip-covered lanes this feature
    targets. A missing OR stale track analysis (`STrack::feelFlowStale()`)
    paints NOTHING — checked with two cheap reads per repaint (`feelFlowStale()`,
    the atomically-cached `STrack::feelFlowForUi()`), never a block, never a
    demand (inv. 1), mirroring `SPlainWave::onsetsForUi()`'s discipline: the
    one bounded sidecar read a cache MISS may do happens on the FIRST paint
    after a fresh result only. Timeline frame -> "groove.res" hop index is
    PLACEMENT ARITHMETIC ONLY (one integer divide by `hopFrames`) because the
    M1b bounce is a whole-project render anchored at project frame 0 — no
    warp map, no clip-relative offset, anywhere in the paint path.

    **The colour law changed 2026-08-21** (requester follow-up: "rainbow, in
    case I miss shades of grey" — the original partial-alpha tint mixed from
    the lane fill was too subtle). The band now paints fully OPAQUE from ONE
    authoritative LUT, `STrackRendererInline::feelFlowPalette()`: a quantized
    24-step hue ramp, red (low compliance) through yellow to green (high
    compliance) — traffic-light semantics, red is the spot to edit/listen/
    overdub. The pixel gate got STRONGER, not weaker, to match: exact-RGB LUT
    membership (`SMainWindow::describeLaneOverlay`'s band-mode classification,
    `assert-lane-overlay`'s `minLutPixels=`/`maxLutPixels=`/`minLutSpread=`)
    replaces the old luminance-relation floor as the load-bearing check, and
    the negative ("nothing painted") cases now assert an EXACT zero LUT
    pixels rather than a measured noise floor with margin — opaque paint
    makes an exact match sound, where the old partial-alpha tint could not
    honestly reach a literal zero over a clip's own waveform paint. See
    `main/objects/track/CONTRACT.md`'s Feel Flow section for the LUT itself.

50. **The Feel Flow Track Detail panel section is read-only and pumped from
    `SApplication::meterTick`, never a second implementation of the overlay's
    own read path** (proposal 40 M3, `main/timeline/include/app/timeline/
    sfeelflowpanel.h`). Its readouts (compliance at the playhead, per-
    pendulum energy bars, the §3.5 lean/drive pair) go through the SAME
    `STrack::feelFlowForUi()` cached read inv. 49 already gates, indexed by
    `locator / hopFrames` exactly as the overlay indexes it — never a
    separate store read, never a demand, never a block. No control on the
    panel bumps a content epoch: the Analyze button calls the SAME
    `STrack::startFeelFlowBounce()` the `feel-flow-analyze` verb calls
    (background, non-undoable — scheduling analysis is not an edit to the
    arrangement), and the mode combo / Learn button submit ordinary
    undoable actions (`set-feel-flow-mode`, `learn-feel-flow`,
    `main/objects/track/CONTRACT.md` inv. 26-28) that touch model state
    only. `describe()` is the SAME function the on-screen labels are built
    from, callable synchronously with no running tick (`SMainWindow::
    describeFeelFlow`/`grabFeelFlow`, the `assert-track-head` shape — a
    single throwaway widget, never a whole dialog page) — so a testkit
    assertion and what a user actually sees can never independently drift.

51. **Vertical scroll is PIXEL-granular, and `SMVActualView::upperLeftY_` is
    the AUTHORITY** (fix/arranger-ui-fixes C, replacing the row-granular
    scroll invariant 5 predates). `setTopPixel(int y)` is the only writer,
    clamped to `[0, max(0, totalRowsHeight() - (height() -
    SMV_TIME_RULER_HEIGHT))]` — the same bound `SStdMixerView::
    verticalScrollMaximum()` computes for the real scrollbar, so neither can
    show blank space below the content. `topRow_` (`getTopRow()`) is a
    DERIVED convenience — `rowAtLaneY(upperLeftY_)` — kept because some
    callers only need "which row is on top", never written directly.
    `setTopOffset(idx_t row)` is a thin wrapper, `setTopPixel(rowTop(row))`,
    kept for the testkit (`tkSetTopRow`) and for the re-anchor call sites
    (`setTrackHeightScale`, `onArrangementChangedRows`, `refreshTrackTree`,
    `SMVActualView::setTrackHeight`) — every one of which re-anchors by
    FRACTION of the (just-changed) `totalRowsHeight()`
    (`SStdMixerView::reanchorScrollByFraction()`), snapped to a row
    boundary, not by the old row INDEX: a row's own height can change size
    while it holds the anchor, and a structural change can renumber every
    row. `qScrollVert_`'s value/pageStep/maximum are pixels too
    (`SStdMixerView::recalcPageStep()`/`verticalScrollMaximum()`); the old
    "+1 row of scroll headroom" hack (track_list_scroll_padding.qxa) is
    GONE — it existed only because row granularity could not reach a
    partially visible last row, and a pixel offset reaches the true content
    bottom directly. A wheel notch (`SMVActualView::applyWheel()`,
    `SOpt::ScrollVertical`) moves a fraction of the CURRENT base lane height
    (`SMV_WHEEL_VSCROLL_FRACTION`), scaled by `SOpt::WheelSensitivityPct`,
    with no accumulator — unlike the old lane-quantised step, any sub-notch
    delta already maps to a valid pixel amount.

52. **The horizontal scrollbar's domain is project FRAMES, not a fixed
    `HSliderRange`-step index** (fix/arranger-ui-fixes B — `HSliderRange`
    is gone). `qScrollHoriz_->value()` IS `SMVActualView::getLeftOffset()`;
    `SStdMixerView::timeSliderMoved()`/`avLeftOffsetChanged()` no longer
    rescale through `dur`, so a drag or a wheel notch lands EXACTLY where
    requested, at any zoom or duration — this closed the sub-step dead zone
    a wheel notch used to fall into when zoomed in, and the out-of-range
    `double`→`int` conversion `dur <= 1` (an empty/near-empty arrangement)
    used to trigger. The bar's range comes from
    `SStdMixerView::horizontalExtent()`: at least the content duration, at
    least far enough to cover the current pan plus one visible span (so an
    UNBOUNDED wheel-pan past the last clip — `applyWheel()`'s
    `SOpt::ScrollHorizontal` case never clamps the pan itself — always has
    a scrollbar that can already reach it, since `avLeftOffsetChanged()`
    recomputes the extent before syncing the bar's value), and never below
    a ten-second floor. `avLeftOffsetChanged()` wraps its `setValue()` in a
    `QSignalBlocker`, so the wheel's exact frame offset is never
    round-tripped back through `timeSliderMoved()`. `SMainWindow::
    arrangerSetZoomPan()` is unaffected — it already spoke frames.

    **That identity is MAINTAINED, not automatic (QBX-255).** The one writer
    that moves the canvas WITHOUT `setLeftOffset()` is
    `SMVActualView::loadViewStateFromProject()`: it assigns
    `upperLeftOffset_` directly, and it runs inside the content view's
    constructor, before this class has wired `leftOffsetChanged` to
    `avLeftOffsetChanged()` at all — so a restored pan reached the canvas and
    never the bar. Measured at the end of the constructor: `hbar.value=0
    hbar.max=321759 canvas.leftOffset=123456`, i.e. not a clamp (the maximum
    had room) but a value never set, and every project open therefore left
    the thumb at the far left while the arranger showed the middle of the
    timeline. `recalcPageStep()` now mirrors `getLeftOffset()` into the bar
    as the last thing it does, and `avLeftOffsetChanged()` is a call to it,
    so the mirror has ONE definition. `recalcPageStep()` is the right home
    because it runs again on every resize and every zoom, so a bar built
    before the geometry was known gets the value as soon as it is; and the
    maximum always has room, since `horizontalExtent()` is `max(dur, cur +
    visSpan)` while the maximum is `extent - pageStep` with `pageStep ==
    visSpan`, giving `maximum >= cur` identically. Gate:
    `arranger_scrollbar_follows_restored_pan.qxa`, which loads a COMMITTED
    fixture before anything builds the arranger — `track_list_view_
    roundtrip.qxa` cannot see this, because `load-project` loads into the
    live project and does not rebuild the view.

    **The bar never writes back into the canvas from a RANGE change
    (QBX-423).** `maximum >= cur` holds for the NEW pan, but `setMaximum()`
    clamps the bar's OLD value, and a clamp emits `valueChanged()` like any
    other. A jump LEFT from beyond the content end (the extent shrinks from
    `cur + visSpan` to `max(dur, floor)`) to a frame left of `extent -
    pageStep` therefore went `setLeftOffset(target)` → `leftOffsetChanged`
    → `recalcPageStep()` → `setMaximum()` clamps → `timeSliderMoved()` →
    `setLeftOffset(extent - pageStep)`, nested inside the first call, and
    the canvas ended on the bar's new maximum, not on the target. Measured
    with gdb on `SMVActualView::setLeftOffset`: `set-lane-view scrollX="0"`
    from 14392800 read 408000, the second call under
    `QAbstractSlider::setValue` ← `setMaximum` ← `recalcPageStep`. Not the
    verb, and not a late follow tick: the same clamp hit follow's own
    page-flip back to an earlier cursor (a loop wrap), which left the cursor
    out of view until the next tick. `recalcPageStep()` now holds ONE
    `QSignalBlocker` on `qScrollHoriz_` across the page step, the maximum and
    the value sync — the canvas is the authority (above), so nothing a range
    update does to the bar may move it. Only a user's own scroll-bar gesture
    reaches `timeSliderMoved()`. Gate: `arranger_hscroll_jump_left_past_
    content.qxa` (the verb to 0, the verb to a non-zero frame, and a
    backwards follow advance, each reading `scrollX=` and `hScroll=`, and
    `hScrollAgrees` after every far-right page, which is what tells this from
    syncing the value BEFORE the maximum: that order survives a jump left
    and leaves the bar on its old maximum after a jump right), and
    `follow_playhead_gesture_catchup.qxa`, whose note-drag section now runs
    LAST after `set-lane-view scrollX="0"` instead of first as a workaround.

53. **The lane paint is CLIPPED below the ruler band, and the head column
    has a matching clamp** (fix/arranger-ui-fixes C, a consequence of inv.
    27's pixel granularity). `SMVActualView::paintEvent()` wraps the lane
    loop and the record overlay in `p.setClipRect(0, SMV_TIME_RULER_HEIGHT,
    w, h - SMV_TIME_RULER_HEIGHT)`: with a partially scrolled top row,
    `laneTop(firstVisibleRow)` can be less than `SMV_TIME_RULER_HEIGHT`
    (even negative), and nothing previously stopped a lane drawing OVER the
    ruler. `SStdMixerView::layoutControlColumn()` applies the mirror fix to
    the track-head column, but ONLY to the ONE row whose lane GROUP
    contains the scroll offset (`rulerStraddleHeadRow()`) — every row
    strictly before it already ends at or before the ruler line by
    construction (adjacent prefix-sum geometry), and clamping it too would
    be wrong, not merely redundant. `tkCheckLaneAlignment()` applies the
    SAME clamp (the shared static `clampHeadToRulerBand()`) when computing
    its expected geometry, so the checker and the real head cannot silently
    diverge — the two must stay ONE definition, as inv. 5 already requires
    of row→pixel geometry generally.

54. **A double-click on a CONTAINER clip never falls through to nothing**
    (fix/arranger-ui-fixes, the "blueish clip does nothing" bug). Every
    content object `scutrndrinline.cpp`'s `cutIsContainer()` paints BLUE —
    a registered arrangement, a take stack, a plain folder-track window, a
    nested `SCut`, or anything else with no random source — is resolved by
    `SMVActualView::tryOpenContainerClip()`, checked in
    `mouseDoubleClickEvent` right after inv. 48's marker-strip branch and
    BEFORE the event-clip check (inv. 48): a registered arrangement opens
    or fronts its tab (`arrangementNameOf()`, unchanged from before this
    invariant existed); a take stack shows THAT CLIP'S TRACK's take lanes
    (`SStdMixerView::toggleTrackTakesExpanded`) — SHOWN, never merely
    toggled, so a second double-click cannot close lanes the first one just
    opened; a plain track with children reveals that track's own lanes,
    expanding every collapsed ancestor between the model root and it; and
    anything else that is still blue tries the tab route and, failing
    that, REPORTS the dead end (status bar + `TW_LOGW("ui.timeline", …)`
    naming the content's class and kind) rather than doing nothing.
    A take column is unwrapped FIRST — `SObject::windowTakeAt(-1)` on the
    clicked link's object, before the `dynamic_cast<SCut*>` — so a
    container cut sitting inside a take column (`SLink -> STakeStack`
    directly, what `add-take` builds at runtime) resolves exactly as the
    same cut would on its own; skipping the unwrap is how this dead-ended
    silently before (the cast on the STACK itself always failed). A BARE
    folder lane — no clip of the track's own under the pointer, a real row
    whose track has child tracks — toggles that folder's fold the same way
    the head's fold triangle does; `double-click-clip` cannot reach this
    (it needs an existing clip to address), so `double-click-lane` is the
    test entry point for it (`SStdMixerView::doubleClickLane`,
    `click-lane`'s double-click twin). None of this is undoable itself:
    opening a tab, expanding a fold or showing take lanes is view/UI state,
    same as inv. 48's editor-opening. Gate: `qxa.doubleclick_blue_clip_resolve`
    plus the pre-existing `qxa.tabs_doubleclick_drillin` for the unchanged
    arrangement-tab half.


55. **The Feel Flow metric-lab strip is a pure paint over the panel's cached
    snapshot, and the band-metric combo is a VIEW preference** (proposal 40
    M3b, `SFeelFlowMetricStrip` in `sfeelflowpanel.cpp`). The strip paints
    one row per derived series (`SFeelFlowUiData::metrics`) through the SAME
    24-step LUT the arranger band uses
    (`STrackRendererInline::feelFlowPalette()` — one authority, never a
    second ramp), each row spanning the whole analyzed material so the
    candidates line up column for column; a no-data sentinel (< 0) paints
    NEUTRAL grey, never red. It reads ONLY the atomically-cached snapshot —
    no demand, no store access, no model walk (inv. 1) — and `setData()`
    with the SAME shared_ptr is a no-op, so the meterTick pump costs no
    repaint churn. A STALE analysis shows an EMPTY strip (the same
    visibility rule as the band, inv. 49). The selector — a compact
    CHECK-LIST since M3d, one checkable row per series, so a couple of
    metrics can ride the arranger band as stacked sub-rows — submits NO
    action: it calls `STrack::setFeelFlowBandMetricId()` directly with the
    checked ids comma-joined in series order (runtime-only, never
    serialized — `main/objects/track/CONTRACT.md` inv. 30; an all-unchecked
    list normalizes back to compliance in the ONE setter), and
    `describe()` reports `bandMetric=`/`metrics=`/`metric:<id>=` stats from
    the SAME arrays the strip paints, never a second computation.

## The `media:` drop branch (proposal 38 gate 3)

56. **`SMVActualView::dropEvent` has ONE new branch and it is five lines:**
parse the `media:` payload into an `SMediaRef` and call
`smediadrop::placeWhenLocal`. Everything under it belongs to `app/media`. Two
things are contractual:

- **The `file:` and `asset:` branches are byte-unchanged.** That is what keeps
  every existing placement path — Insert sample, an OS file drop, the resources
  dock, and gate 2's LOCAL browser rows, which still emit `file:` — exactly as
  it was.
- **The branch hands over the `STrack`, not `trackPath`.** A pending placement
  must hold the target's IDENTITY, because an index-path is a position in a tree
  the user is free to edit during a 40 MB download, and a clip landing silently
  on the wrong lane is worse than not landing at all (proposal 38 §B.5, trap
  T18). The arranger still derives `trackPath` above, for the two branches that
  place synchronously and for which it cannot go stale.

The arranger never learns what a source, a fetch or a cache is. The payload is
the whole interface, exactly as it already was for `file:` and `asset:`.

**A ZIP IS REFUSED BEFORE ANY BRANCH (QBX-376; the author's decision of
2026-12-06).** *Amends "byte-unchanged" above:* ahead of the branches,
`dropEvent` takes every `.zip` out of the drop (`smediaarchive::isZipPath`,
the one decompressor's own test): an OS drop's local file URL, and a browser
row's `file:`, `vaultitem:` or `media:` payload (by its path). A zip is never
placed: the user is told WHERE A ZIP GOES -- *"“<name>” is a zip archive and
is not placed on a lane. A zip goes into the project's file list (drop it
there: it is extracted into the project) or into your vault (Import into
vault… on its row in the media browser)."* -- on the status bar, logged as a
warning (`arranger: zip refused: …`), and, outside `--test-case`, in a warning
box shown AFTER the drop returns (a modal inside a drop handler holds the
source application's drag loop). A drop holding only zips is not accepted;
no clip, no undo step, and a `media:` zip starts no fetch. The rest of a mixed
OS drop proceeds as before: its first non-zip local file is placed (one clip
per drop), so the `file:` and `asset:` branches themselves are unchanged.
The asset store's import of a dropped zip is shell inv. 89; the sampler
editor's drum kit is objects/sampler inv. 43. Gate: `zip_drops` (an OS zip
refused with the reason and no clip; a zip and a wav: the wav placed, the zip
refused; a local, a vault and a remote-shaped zip row refused, no fetch).
**Not gated**: the status bar's text on screen and the warning box (hand
checks), a drag from a real file manager.

**A FILE FROM DISK COMES INTO THE PROJECT BEFORE IT IS PLACED (QBX-380; the
author's rules: "a file dropped from disk is copied into the project", a path
outside the project is never newly written).** *Amends "byte-unchanged" above
for the `file:` branch:* an AUDIO file (`smedia::kAudio`) -- an OS drop's,
normalised into `file:`, and a LOCAL media-browser row's, which emits the
same payload -- is handed to `smediadrop::bringIntoProject` (shell CONTRACT
inv. 92) once the lane is resolved, so a drop refused above copies nothing,
and the `SAddSampleAction` places what it returns: a file inside the project
folder IN PLACE; anywhere else a COPY in `<project>/media/` (plan 38's copy
rules, the same bytes reused); on an untitled project the file where it lies.
The status bar says which ("Copied “<name>” into the project as
media/<name>." / "… is in the project folder already: the clip uses it in
place as <path>." / "The project is unsaved, so “<name>” was not copied into
it: …"), the log `arranger: drop <copied|in-place|untitled> <from> -> <to>`.
A copy that fails places nothing and says why. Undo removes the clip and
leaves the copy, which Unused files and the file list then list (shell inv.
90, 91). A `.mid` is materialised inline and names no file, so it is not
copied. Gate: `arranger_drops_copy` (both gestures: untitled, copied, the
saved project naming `media/<name>`, undo listed, redo used, the same bytes
reused, in place). `media_browser_drag_local`, `media_browser_drag_belowlast`
and `arrangement_arranger_gestures` run untitled and are unchanged.
**Not gated**: a drag from a real file manager; a copy that fails; the
Insert-sample DIALOG, which is not a drop and still places the chosen file
where it lies.

### inv. 24 — the playhead a view draws is ITS OWN root's (proposal 09 §15)

`SMVActualView` draws `localPlayhead()`, never
`SApplication::getGlobalLocatorPos()`. The transport's position is a **master
frame**; in an arrangement tab it names nothing, and drawing it there was a
green line borrowed from another coordinate system.

Since proposal 60 M11 (QBX-415, shell inv. 6) the master frame it derives from
is `SApplication::drawnPlayheadPos()`: the HEARD position, the locator less
the device latency and the live lane's backing delay D while the transport
runs (the locator itself while it is stopped), the position the meters read.
`localLocatorPos()`, the position an EDIT acts at, derives from the raw locator
instead (`localPlayheadAt()`), so an edit made from the arranger lands where
the mixer strip's and every verb's do.

The master view returns the locator unchanged and pays for nothing else, which
is what makes the rest of the suite the gate for "the master did not move".

Three consequences a change here must keep:

- **`localPlayhead()` is called from `paintEvent` and must never block or
  render.** It walks the object tree and asks `SObject::windowStep()`, which
  is contractually try-lock (inv. 1). An implementation that reached
  `SCut::ensureReader()` would build a capture — a full render — on the UI
  thread.
- **`sounding == false` is drawn DIMMED, not hidden and not moved.** The
  cursor rests where the root was last heard. A resting cursor drawn in the
  playing colour is indistinguishable from a stalled transport.
- **Every locator-consuming edit driven from a view reads
  `localLocatorPos()`** (the raw locator derived into the view's root, not
  the drawn cursor), not the transport: `ctSplitSample` and
  `SSMVMixerControl`'s automation write tick do. `followLocator` follows the
  DRAWN cursor and does not scroll while the root is resting. The recording
  overlay is gated to the master, where both of its inputs live.

### inv. 27 — Escape closes the Clip Properties panel only while FLOATING (AC-f1)

`SClipPropertiesPanel`'s ctor installs a `QShortcut(Qt::Key_Escape)` on
ITSELF with `Qt::WidgetWithChildrenShortcut` context — not a `keyPressEvent`
override, because several of the panel's own child widgets (combo boxes,
spin boxes) consume Escape themselves before it would ever bubble up to a
widget-level override, and a shortcut with this context fires regardless of
which descendant currently holds focus. The activation handler asks its
PARENT (`qobject_cast<QDockWidget*>(parentWidget())`) whether it
`isFloating()` and calls `close()` only then — a DOCKED panel ignores Escape
entirely, exactly as it did before this existed, so a user mid-edit who taps
Escape to abandon a typed value loses nothing but the field's own revert (see
below), never the whole dock. `close()` hides the dock and leaves its stored
geometry and objectName alone, so reopening it from the View menu brings it
back floating in the same place.

This was found ALREADY IMPLEMENTED while wiring AC-f1 (commit a214c4ff,
proposal 09 M8c, landed for an unrelated reason) — nothing needed changing,
only documenting. **NOT gated**: there is no floating-window or
context-menu verb anywhere in this repo's testkit, so the floating/docked
split and "a text field's own Escape keeps its normal meaning first" (Qt's
own `QEvent::ShortcutOverride` mechanism, which a widget with something to
revert — e.g. a line edit's uncommitted text, an open combo popup — sends
before a `QShortcut` in its ancestor chain ever fires) are both hand-verified
only, by running the app on this box.
### inv. 25 — a Ctrl-drag duplicate never touches the SELECTION until release
(AC-a1)

The arm-time code (`mousePressEvent`'s primary-modifier body branch) may
mutate `clipDupItems_`/`lastClickSLink_` for its own bookkeeping, but must
NEVER call anything that changes `SApplication`'s selection list — no
`submitSetSelectionAction`, no `setSelectedSLink`, nothing. The ORIGINAL
clip(s) stay selected/highlighted for the whole drag.

Why: the live preview link `mouseReleaseEvent` drags is `delete`d before the
finalize submits anything, and `SLink`'s destroyed()→unselectSLink auto-removal
means selecting the preview at arm time silently erases whatever the user had
selected BEFORE the gesture — by the time the release snapshots "the
selection before this action" (inside `SSetSelectionAction::apply()`'s own
undo bookkeeping), it is already gone. One undo then restores an EMPTY
selection instead of the true prior one. Leaving the real selection alone
until release is what keeps that snapshot honest.

The release itself submits the new-copy `SDuplicateClipAction`(s) and exactly
ONE `SSetSelectionAction` naming the created copies, **inside the same
`beginMacro`/`endMacro` pair**, unconditionally — a single-clip copy grows the
macro too, so the step count is 1 whether one clip or a group was dragged.
Gate: `copy_drag_selects_copy.qxa`.

### inv. 26 — a manual horizontal scroll suspends follow-the-playhead for
`SMVActualView::FOLLOW_HOLD_MS` (AC-g1)

`armFollowHold()` may be called ONLY from a user-initiated pan: the wheel's
`ScrollHorizontal` case, the horizontal scrollbar's `actionTriggered` (never
`valueChanged`, which also fires when `followLocator` mirrors its own
auto-repage onto the scrollbar — arming from that signal would let the very
re-page the hold exists to delay immediately disarm it), and the
drag-past-the-canvas-edge branch of `mouseMoveEvent`. It must NEVER be called
from `setLeftOffset()` itself, `followLocator()`, or any other path that is
not directly a hand gesture, for the identical self-defeat reason.

The hold is one of the conditions of `sfollow::decide` (inv. 26a below):
while `followHoldArmed_` is true and less than `FOLLOW_HOLD_MS` (5000, which
is `sfollow::HOLD_MS` by a `static_assert`) has elapsed since the last arm,
the view does not move; once expired the decision says so and the view clears
the flag. Since QBX-237 the clock is `followNowMs_()` — a monotonic
`QElapsedTimer` PLUS a test skew that `advance-follow-clock` moves — so the
hold is gated without a wall-clock wait. Gates: `follow_scroll_hold.qxa`
(`RUN_SERIAL`, real playback, the original wall-clock case) and
`follow_playhead_conditions.qxa` (no playback, the skewed clock).

### inv. 26a — FOLLOW-THE-PLAYHEAD IS `sfollow::decide`; THE VIEW ONLY GATHERS AND APPLIES (QBX-237)

`SMVActualView::followLocator` (wired to `SApplication::locatorAdvanced`, so
a SEEK never reaches it) fills an `sfollow::State` and applies the
`sfollow::Decision` (`app/timeline/sfollowplayhead.h`). Nothing else decides
whether or where the arranger follows. The conditions, each overriding the
next:

1. `SOpt::FollowPlayhead` unchecked (Edit -> Options, default on) -> stay.
2. The view's root is not being heard (`localPlayhead().sounding`, inv. above
   on proposal 09 §15) -> stay; the cursor is resting.
3. A gesture is under way -> stay. Since QBX-142 (inv. 71) a MOUSE gesture is
   `SGestureWatch`'s: a LEFT press or double click anywhere in the arranger OR
   the event editor begins it and the release that lets go of the left button
   ends it — so every gesture those views have (clip move, resize, slip,
   copy-drag, range drag, marker drag, automation drag and marquee, a note
   drag in the MIDI editor) counts, including any added later, without a list
   of them to keep current. A hover move (no button) also ends it, as a
   backstop for a release a popup swallowed. (Before QBX-142 this was the
   canvas's own `pointerGesture_`, which a note drag never reached.)
   `dndOver_` is a drag-and-drop held over the canvas (`dragEnterEvent` ..
   `dragLeaveEvent`/`dropEvent`). On release a flip the gesture held back is
   caught up ONCE if the cursor has left the view (inv. 71).
4. The hold (inv. 26) -> stay.

Past those it PAGE-FLIPS: when the drawn cursor is OUTSIDE the visible span
(either side) or, advancing, has crossed 80 % of it, the left edge moves so
the cursor sits at 10 % of the span. Before QBX-237 a cursor LEFT of the view
while advancing was never followed (only a backward step was), so a view the
user had scrolled ahead stayed ahead after the hold ran out until the
playhead happened to walk into it; and the re-page solved for `newPos`, the
MASTER frame, so in an arrangement tab it landed the view at the master
position — past the derived cursor, which then fell out of the view for good.
The state's playhead is `localPlayhead().pos`, never `newPos`; `newPos` and
`oldPos` give only the direction.

Gates: `followplayhead_test` (each condition flipped alone inside the region
every other condition allows, plus the edges), `follow_playhead_conditions.qxa`
(the master view: seek vs. advance, a range drag held open, the hold across
4000 / 5100 ms of skewed clock) and `follow_playhead_arrangement_tab.qxa` (the
derived playhead, and a resting arrangement does not move). The option
(condition 1) and `dndOver_` are gated by the unit test only: no verb toggles
an SOpt without writing the user's smaragd.ini, and no verb holds a drag over
the canvas.

### inv. 28 — Z-ORDER IS DETERMINISTIC: LATEST START ON TOP, TIEBREAK CHILD
INDEX AND NOTHING ELSE (proposal 41 D11, M5)

`STrackRendererInline::draw()` sorts a lane's visible clips by
`(startTime, childIndex)` ASCENDING before painting, instead of walking
`childLinks()` in arbitrary insertion order. **The tiebreak is CONTRACTUAL,
not incidental**: `childIndex` is a POSITION in the lane's child list, so it
is unique across the entries being sorted and `(startTime, childIndex)` is
already a TOTAL order — nothing may be appended after it. An earlier edition
of this rule read "child index, then object id" and that was wrong twice
(`bb6b924f`, corrected the same day it landed): the third key was
unreachable, since childIndex alone already totally orders the set; and an
`SObject`'s "id" in this tree is its ADDRESS (`slink.cpp` serializes it that
way), so a comparison on it would order by whatever the allocator returned —
differing run to run, which a tiebreak this contract calls CONTRACTUAL may
never rest on.

The payoff is inv. 30's guaranteed-visible tag: a clip's left edge can only
be covered by a clip painting ABOVE it, which by this rule starts STRICTLY
LATER, i.e. strictly to the right, and so can never reach that pixel. The
single exception is an exact start-time tie, which is exactly why the
tiebreak has to be spelled out here rather than left to insertion order.

Gate: `preview_envelope_test` section 6 (a REAL `STrack` with REAL `SLink`
children painted off screen through the actual `draw()`, colours recovered
from the rendered `QImage` by RGB search — a script-level check through
`collectEnvelope` sits BELOW the paint and cannot see a paint-ORDER bug,
proposal 39 M2's finding confirmed again here, trap 6) and the qxa case
`fragment_paint_disjoint`.

### inv. 29 — A CLIP BODY PAINTS ITS MATERIAL, NOT ITS WINDOW (proposal 41
D10, M5)

A clip's body used to be one opaque `fillRect` spanning the whole placed
window. Once a fragment can place DISJOINT material on a lane (a summed
`SLaneFragment` whose children don't fill the window, or a container-backed
cut with a genuine internal silent stretch), an opaque rect over the gaps
paints a later clip's EMPTY regions over an earlier clip's MATERIAL, and the
reader sees a hole where audio is sounding.

The fix is CLIPPING, never transparency (this design uses no alpha anywhere):
per column, `STrackRendererInline::draw()` asks the clip's renderer for
`collectEnvelope()` over that column and paints only where `min != 0 ||
max != 0` — the identical "silence draws nothing" proxy proposal 39 M3's
folder-sum overlay already uses — leaving a gap column UNPAINTED so whatever
was drawn beneath it (an earlier clip, the lane background, the folder-sum
overlay) shows through. **An object whose renderer does not support
`collectEnvelope()` at all** (the base class's default `false` — an event
clip has no waveform) **keeps the ORIGINAL solid fill**: "unknown material"
must never read as "no material".

Gate: `preview_envelope_test` section 6 (the AC5.2/AC5.3 survival assertion —
verified FAILING on the pre-fix code: a later clip's gap fully erased an
earlier clip's material) and the qxa case `fragment_paint_disjoint` (the
audio-level shape only — see its header for why the paint claim itself is
not reachable from that script).

**Repaint cost, measured, not bounded** (AC5.4): a 1200×800 grab over a lane
with 6 overlapping 4 s clips (proposal 39's own corpus shape),
baseline-subtracted over 200 repeated `assert-lane-overlay` grabs, median of
3 runs: **~2.4 ms/grab before this milestone, ~3.3 ms/grab after** (+~0.9 ms,
~38%) — the added cost of per-column `collectEnvelope` + per-column
`drawLine` replacing one flat `fillRect`. M6's tag chip (inv. 30-31) adds to
the SAME paint pass; its own cost was not separately re-measured.

### inv. 30 — THE TAG CHIP: ONE OPAQUE CHIP AT BOTTOM-LEFT, GUARANTEED
VISIBLE BY inv. 28 (proposal 41 D12-D14, M6)

Every clip paints exactly ONE solid opaque chip, bottom-left corner of its
inset content rect — the corner inv. 28's z-order rule guarantees is never
covered except at an exact start-time tie (which the childIndex tiebreak
then makes deterministic). Bottom because warp markers own the top edge
(`scutrndrinline.cpp`); left because the RIGHT edge of an earlier clip is
the first thing a later one covers, which is why the OLD bottom-right
container-asset label (`SCutRendererInline`, `Qt::AlignBottom |
Qt::AlignRight`) forfeited the invariant and is now GONE — replaced, not
duplicated: `tagFullText()` is the one mechanism, reading the fragment/asset
name (`cut.getSName()`) for a container-backed clip and the file's basename
for a sample-backed one, resolved through the type-agnostic
`SClipWindow`/`SExternFile` interfaces because `objects/track` may not
depend on `objects/cut`, `objects/midi` or `objects/fragment`.

A chip rather than bare text, for the load-bearing reason proposal 39 already
recorded: anti-aliased text drawn straight on a clip body lands at every
luminance between the text and the body, which defeats a pixel gate. A chip
of known fill colour is separable; loose glyphs are not.

**Geometry is computed by ONE function, `STrackRendererInline::tagChipRect()`
— never re-derived.** `draw()` and inv. 32's hit test both call it, so paint
and hit-test cannot independently drift (the exact failure inv. 32 records
happening BEFORE this function existed). Its three collaborators are public
static functions for the same "shared decision" reason `laneFillColor()`
already is:

- `tagChipColor(laneFill)` — DERIVED from `laneFillColor()`
  (post-selection/post-`STrackColorModifier`), `.darker(160)`. The
  RELATION is contractual, never the exact hue: strictly darker (lower
  `qGray()` luminance) than the lane fill it derives from, and — because
  the fixed clip-body grey `QColor(160,160,160)` sits well above every
  reachable fill luminance (measured: base fill ~64-117, chip ~40-73) —
  comfortably darker than the clip body too, which is what keeps white
  chip text readable against it. Asserted as LUMINANCE across selection
  and every `STrackColorModifier` state, never a palette.
- `tagDensityText(fullName, fm, availTextWidthPx, cut)` — the DENSITY
  LADDER (D14): capped at `kTagMaxChars` (12) BEFORE any pixel fitting;
  full text if the capped form fits; `Qt::ElideRight` if a shorter form
  still fits; empty string if not even one character plus an ellipsis
  fits (the caller's own decision then reduces further, to "chip only" or
  "nothing"). `*cut` is set whenever the returned text is not the TRUE
  full name — the 12-char cap counts as a cut on its own, because "the cap
  is announced" (D14) means the true full name belongs on a tooltip
  whenever what is drawn is not it, not merely when pixels ran out.
- `tagFullText(clipObject)` — the text SOURCE (D12), described above.

`tagChipRect()` composes these into the actual rect `draw()` fills: chip
height is `max(fm.height() + 2*padY, kTagMinHeightPx)` clamped to the row;
chip width is the fitted text's advance plus padding, or — when no text fits
at all but the rect is still wide enough — `kTagMinChipW` (6 px, "still
reads as a mark": the CHIP-ONLY rung of D14's ladder); an empty (`isEmpty()`)
`QRect` means NOTHING fits (the row is too short, or not even the minimum
chip width). Full → elided → chip-only → nothing is therefore the ladder
`tagChipRect()`'s own three checks walk, not a separate density state
machine.

Gate: `preview_envelope_test` section 7 (colour luminance relations across
selection/`STrackColorModifier` states, the density ladder at multiple
widths, the text-source pair) and the qxa case `fragment_tag_drag` (a
canvas PNG proving both clips' chips are painted where `tagChipRect()` says
they are).

### inv. 31 — THE TAG REPLACES THE OLD LABEL; IT IS NOT A SECOND ONE
(proposal 41 D12)

`SCutRendererInline::draw()`'s old bottom-right `cut.getSName()` label is
DELETED, not left drawing alongside the new chip (`e6ae33af`,
`scutrndrinline.cpp`). Two labels naming the same clip would read as a
possible disagreement between them and would double the pixel budget a
future gate has to reason about. `tagFullText()`'s container-backed branch
reads exactly the same `cut.getSName()` the old label did, so nothing that
could be shown is lost — only WHERE it is drawn, and WHETHER it survives
`STrackColorModifier`/density pressure, changed.

### inv. 32 — HIT-TESTING FOLLOWS TAGS FIRST, THEN Z-ORDERED BODIES — NEVER
PAINT ORDER ALONE (proposal 41 D15, M7)

If the tag is the drag handle and hit-testing used paint order the way the
canvas always had, an OCCLUDED fragment's handle would be swallowed by
whatever clip painted above it — removing the entire reason the handle
exists. `SMVActualView::updateLastClickVars()` therefore tries
`tagHitTestAt()` FIRST, across EVERY clip on the lane (not just the topmost
body), and falls back to the z-ordered body test
(`STrack::getTopMostSLinkAt()`) only when no tag rect contains the point.

**This exposed a real, silent bug that had shipped since M5 and gone
undetected through a green suite for two milestones**: `STrack::
getTopMostSLinkAt()` used to return the FIRST child-order match whose
interval contained the query time — the exact insertion-order rule inv. 28
replaced for PAINTING — so paint order (inv. 28, start-time ascending) and
hit order (child-list order) silently DISAGREED the moment an
earlier-inserted clip enclosed a later-inserted, later-starting one. It now
returns the entry with the greatest `(startTime, childIndex)` among those
containing the query time — the SAME total order the paint loop sorts by —
and this fix reaches all three of its callers (press, hover cursor,
tooltip), not just the tag-priority path.

**Tag-vs-tag resolution, when more than one clip's tag rect contains the
point, is NOT the same order as body hit-testing**: ascending by start
time — the EARLIER (occludable) clip wins, protecting its WHOLE declared
chip footprint as a handle even where a later clip's body painted over part
of it, which is the actual asymmetry this milestone exists to fix. At an
EXACT start-time tie (inv. 28's own tiebreak case) the two tag rects are
pixel-identical, so there is no "partly free" clip to protect, and the
decision falls back to paint order — the higher `childIndex`, i.e. whichever
one is actually drawn on top.

**Geometry is never re-derived**: `tagHitTestAt()` calls the SAME
`STrackRendererInline::tagChipRect()` inv. 30 names, computing `vr` (the
clip's inset content rect) the identical way `draw()` does — `getXPosOfOffset()`
in the hit test, `ctx.getTimeOf()`/`visibRect` in the paint path, the same
affine map at `visibRect.x()==0`, which every lane row paints at.

**Correction 2026-12-07 (QBX-394).** One exception to tags-first: where the
matched chip is covered by a later clip (`STrack::getTopMostSLinkAt` at the
pointer's time is another clip) AND that clip's drawn fade handle is under the
pointer, the press goes to that clip's handle (`SMVActualView::pressClipAt`;
inv. 69 has the rule and the measurement). Everywhere else this invariant
stands as written. Gate: `fade_handle_over_hidden_tag`.

Gate: the qxa case `fragment_tag_drag`, driving the REAL mouse handlers
(`click-lane`/`drag-clip-edge`'s new `edge="tag"` grab kind, computed from
the targeted clip's REAL `tagChipRect()` rather than approximated in the
script) — two same-lane clips one pixel apart: a body click deep in their
shared overlap resolves to the LATER (topmost) clip (AC7.3, the z-order
regression check), while dragging the EARLIER clip by its tag moves THAT
clip even though the later one's body painted over most of its chip
footprint (AC7.1/AC7.2). Verified as a real gate: with the tag-first wiring
reverted, the same case fails on exactly the three assertions this milestone
is about.

### inv. 33 — PACK ACTS ON THE SELECTION, UNPACK ON THE CLICKED CLIP, AND NEITHER ITEM APPEARS WHERE IT WOULD ONLY FAIL

The arranger's clip context menu (`SMVActualView::ctGlobalShow`) is the UI
surface for proposal 41's fragment verbs; before this it had none, and the
verbs were reachable only from a `.qxa` script.

**Pack reads the SELECTION, with no last-clicked fallback.** Every other clip
item in this menu — split, pitch — falls back to `lastClickSLink_` when the
selection is empty, because a one-clip target is their normal case. Packing is
a GROUP operation: one clip has nothing to group with, so a fallback here
could only produce a one-child fragment nobody asked for. The item is
DISABLED, with the reason in its own text ("select two or more clips on one
lane"), following the precedent "Create asset from range  (select a range
first)" already set two items below.

**A selection that crossed lanes is normal, not an error.** The item submits
`pack-selection`, which mints one fragment per lane holding two or more
selected clips and leaves singleton lanes alone (see objects/mixer inv. 7).
The item's LABEL says how many fragments that is, because an item that
silently touches four lanes when the pointer is on one is the whole risk of a
multi-selection — the same reasoning as the `" (%1 tracks)"` suffix the track
items carry.

**The names are generated; there is no prompt.** One dialog cannot name N
lanes' fragments. Unlike "Create asset from range", whose name becomes a TAB
LABEL and is therefore asked for, a fragment's name shows only on its tag chip
(inv. 30) and is renameable afterwards.

**The handler CLEARS the selection before submitting.** The packed clips are
REPARENTED into the fragments, not deleted, so the selection would otherwise
survive as a set of links now living INSIDE them — and Delete over that
selection cascades through every placement of the asset
(`objects/fragment/CONTRACT.md` inv. 6), which is not what a user who just
packed and pressed Delete means. It is plain UI state, cleared like
`resetLastClickSLink()`; undo restores the clips, not the selection. Unpack
needs no such clearing: `SApplication` watches each selected link's
`destroyed()` and drops it.

**Unpack is offered ONLY over a fragment placement, and only over an
UNSHARED one.** Both conditions are the action's own refusals, surfaced as the
item's enabled state rather than as a log line after the fact: `unpack-clips`
moves every child out, which would leave any other placement windowing an
emptied fragment (D2's sharing invariant), and `refCount()` — the registry pin
plus one per placement — reading 2 is the same number the action checks. The
disabled text names the placement count.

**The fragment test is `SObject::isLaneFragment()`, not a `dynamic_cast`.**
`app/timeline` has no edge to `app/objects/fragment` and must not grow one —
the tag chip already reads a fragment's NAME through the type-agnostic
`SClipWindow` interface for exactly this reason (inv. 30). It is also not
spelled `isPathContainer() && !isLane()`: that conjunction is true of a
fragment today only because there is exactly one non-lane container so far,
and relying on an accidental agreement between two predicates is what
proposal 41 M0 split them up to stop doing.

**NOT GATED — there is no testkit verb for a context menu anywhere in this
repo.** Nothing headless exercises either item: not its enabled state, not its
label, not the selection-clearing, not the fragment-only / unshared
conditions. What IS gated is the verb the pack item submits
(`fragment_pack_selection.qxa`, verified failing under two sabotages: packing
only the first lane, and packing singletons too) and the verb the unpack item
submits (`fragment_pack_roundtrip.qxa`). The menu wiring itself is
hand-verified only.

### inv. 34 — A TAKE LANE IS PAINTED BY THE CLIP'S OWN RENDERER, ASKED FOR ONE
### TAKE — NEVER BY REACHING PAST IT TO THE TAKE OBJECT

`SMVActualView::drawTakeLane` paints through
`lk->getSObject().getInlineRenderer()->drawTake( *lk, ctx, row.takeRow )` and
fills its body through the matching `collectTakeEnvelope`. It may not fetch the
take object and draw that instead.

**The reason is a defect this cost.** It used to build a bare view context and
hand the TAKE OBJECT's renderer the outer link. For the direct shape
(`SLink -> STakeStack`) that is accidentally right — the composite lane's
`STakeStackRendererInline::draw` passes the same link and the same context down
to the active take, so both lanes agree. For the WRAPPED shape
(`SLink -> SCut -> STakeStack`, which is what a SHARED or PLACED take column is:
the stack carries `nRefs > 1` and each placement is its own `SCut` window into
it) it is wrong, because the composite lane goes through the wrapper's
`InlineRenderContext` — its slip, its stretch/warp, its loop tiling — and the
take lane went through none of them. The take was laid out 1:1 from the clip's
left edge while the audio played it through the wrapper's window.

Measured on a real user project: the take lane's material sat **one whole bar**
(96004 frames at 48 kHz, 2.0001 s at 120 BPM) to the right of where it sounds.
A take lane is the COMPING surface — you click it to choose a take
(`SSelectTakeAction`) — so a waveform that does not line up with what plays is
not a cosmetic defect.

Two consequences that are part of the contract, not incidental:

* **The canvas gets MORE polymorphic, not less** (inv. 2). `drawTakeLane` no
  longer needs the take object to paint; the take INDEX is the only thing it
  says. It still asks `takeStackOfLink` whether this clip is a column at all,
  and whether the column HAS a row `k` — those are questions about the lane's
  own layout, not about what a clip is.
* **The domain composition is what makes this correct, and it already held.**
  Every `SCutRendererInline::InlineRenderContext::getTimeOf` returns
  `clipStart + position-in-its-own-domain`, and every terminal subtracts
  `lk.getStartTime()` again. Nesting wrapper-context inside take-context with
  the SAME link therefore composes exactly
  `takeCut.clipToSource( wrapper.clipToSource( rel ) )` — what plays. It relies
  on take links having `startTime == 0` and on all takes sharing the column's
  duration (`stakestack.h` invariant 1). Under a WARPED or nonlinearly
  stretched wrapper the nested tiling and marker geometry are linearised
  between the two probes the parent supplies — the same approximation
  `forEachLoopTile` and `drawWarpMarkers` already make, not a new one.

**NOT fixed here, and named so nobody reads the silence as a claim:** the
take-lane Alt-slip DRAG still works in the old domain. It snapshots
`takeCut->getStartOffset()` and moves it by a raw timeline-pixel delta,
composing none of the wrapper's stretch — so under a wrapper with
`stretch != 1` the drag and the (now correct) paint disagree. That is a
PRE-EXISTING audible bug: `startOffset` is in the take's own warped OUTPUT
domain and playback composes the wrapper's map, so a drag of `d` frames has
always moved the content by `wrapperStretch * d`. Today's broken paint moved
1:1 with the hand and HID it; a correct paint reveals it. Inert at
`stretch == 1`, which is every fixture and every project seen so far.

### inv. 35 — THE COMPOSITE LANE AND THE TAKE LANES SHARE ONE BODY-FILL RULE

Both go through `fillBodyByMaterial()` (`app/model/sobjectrenderer.h`): fill a
column only where the envelope reports material (`min != 0 || max != 0`), leave
a gap column untouched, and fall back to the ORIGINAL solid `fillRect` when the
renderer has no envelope to give ("unknown material" must never read as "no
material" — an event clip has no waveform and its window is still a window).

`drawTakeLane` filled its whole window with one opaque `fillRect` from proposal
17 until this landed, while the composite lane had painted by material since
proposal 41 M5/D10 — so the same grey meant "material" on one lane and "window"
on the lane directly below it. Measured on the user's screenshot: the active
take lane carried material in **274 of 1289** columns and painted a solid block
across all 1289.

A second copy of the per-column rule is exactly how the two lanes came to mean
different things by the same colour, which is why it is one shared function and
not two loops.

### inv. 36 — A TAKE-LANE ALT-SLIP COMMITS EXACTLY ONE FACT: THE TAKE'S ANCHOR

The gesture changes the take's source anchor and nothing else. So in
`mouseReleaseEvent`'s edge-edit branch, for `clipDragTakeIndex_ >= 0`:

* the action's PLACEMENT GEOMETRY (`duration` / `loopLength` / `stretch`) is
  the pre-drag value of the LINK's own window (`lastClickDuration_`,
  `clipLoopLen0_`, `clipStretch0_`), **never the take's** — it must be read
  from the object `SResizeClipAction` will write it to;
* the pre-submit revert undoes ONLY what the live drag mutated —
  `cut->setSrcStart( clipSrcStart0_ )`, the EXACT pre-drag `Fraction` — never
  the whole-window `setWindow()` the other edge gestures revert with;
* `changed` therefore turns on the anchor.

**Both halves were wrong and together they CORRUPTED a wrapped column.** The
release read `newDur`/`newLoop` from the TAKE while `lastClickDuration_` had
been snapshotted from the LINK's object at press time, and on the wrapped shape
(`SLink -> SCut -> STakeStack`) those are legitimately different numbers. So
`changed` was true even for a zero-pixel drag; the revert wrote the WRAPPER's
duration onto the take; and the action carried the TAKE's duration as the
placement's. Measured, one Alt-drag of 4800 frames on a 2 s wrapper over 4 s
takes: the wrapper's source window jumped 1.4 s and its length became 4 s,
while the take's own length was cut to 2 s — and the two durations then SWAPPED
on every further drag, which is what made dragging back and forth look like a
time-stretch. On the DIRECT shape the two numbers are equal by `stakestack.h`
invariant 1, which is why this was invisible for as long as it was.

The live drag's negative-slip clamp (`minOff`) is in the same family and now
bounds against the TAKE's own duration on the take path; `maxOff` was already
in the take's domain. Gate: `take_lane_slip_wrapped.qxa`.

### inv. 37 — `takeStackOfLink` IS `stakes::columnOfLink`

The canvas's "does this link carry take lanes" and the ACTIONS' "which column
does this placement carry" are the same question and now have one spelling
(`app/objects/cut/stakehelpers.h`). This file's own comment used to argue the
opposite — that the resolve was "deliberately scoped to take-lane
RENDERING/INTERACTION only" — and for most of objects/cut's casts that is still
right. It was not right for the two verbs that exist to serve this UI:
`select-take` and the take-addressed half of `resize-clip` resolved DIRECT-only
while this unwrapped, so a gesture the canvas could express was one the action
refused (`objects/cut/CONTRACT.md`).

### inv. 38 — A GESTURE RESOLVES AN EDIT TARGET; IT NEVER REWRITES THE TREE

`clipEditTargetOf()` (`sstdmixerview.cpp`) answers, once per gesture, what a
clip drag edits:

| the placement's object | what the gesture edits |
|---|---|
| an `SCut` | itself (the common case; every branch's fast path) |
| another `SClipWindow` — an `SMidiCut`, or an `SCut` WRAPPING a column | itself |
| a take COLUMN (`SLink -> STakeStack`) | its ACTIVE take |

Order matters: a wrapper IS a window, so a wrapped column's border drag edits
the WRAPPER — exactly what `resize-clip` with `take < 0` already does.

**`ensureSCut()` is DELETED** (proposal 42 M1). It tested
`metaObject()->className()` against the literal `"SCut"` and wrapped anything
else in a new `SCut`, **deleting the old link, from inside a mouse-move**, at
all seven gesture call sites. It cost, every time, for every class:

* it was the principal FACTORY of the wrapped take-column shape that 31 of the
  43 take-resolving sites in `main/` do not handle;
* on an `SMidiCut` it produced an AUDIO window over EVENT content. Measured:
  `startTicks='0'` present before one border drag and **absent after**, the
  clip an `SCut`. `SLink::timebase` is serialized only when it differs from
  `defaultTimebaseFor( content )`, and that default flips Beats → Time with the
  class, so the clip silently stopped following the tempo;
* `setParent` APPENDS, so the rewritten clip moved to the END of the lane's
  child list. Measured: `[SMidiCut@0, SCut@192000]` became
  `[SCut@192000, SCut@0]`. Clip paths are `(track, childIndex)`, so **every
  path already recorded in the undo stack then addressed a different clip**;
* it never disconnected the old object's `durationChanged` from the lane — the
  one thing its two sibling link-swappers (`stakes::wrapCutLinkIntoStack`,
  `collapseSingleTakeStack`) each call out as load-bearing, along with the
  `moveChildToIndex` this one also lacked.

Raw content on a lane — its original purpose — is produced by no verb. Such a
placement now resolves to no window and its gestures are no-ops.

### inv. 39 — TRIM IS WINDOW-GENERIC; THE COMMIT IS TOO

The left- and right-edge trims, and `mouseReleaseEvent`'s edge commit, work
through `SClipWindow`, so an EVENT clip resizes in its own units (converted
exactly once, inside `SMidiCut`) and lands as one undoable `resize-clip`.
Measured: a right-border drag to 1.5 s at 120 BPM takes `lengthTicks` from
3840 to **2880** — three beats — with the clip still an `SMidiCut`, still at
child index 0, still carrying `startTicks`.

`SCut` keeps its raw-setter fast path unchanged; `cut` is consulted only for
the two things that are audio-specific (draining queued window-param events,
and the take-slip revert's exact-`Fraction` anchor setter).

**Stretch, loop and grain-slip on an EVENT clip are still no-ops** — those
branches return when the window is not an `SCut`. `SMidiCut` has `rate` and
`loopTicks` and could express them; no gesture reaches them yet.

### inv. 40 — A FADE HANDLE IS A CONTROL; THE RAMP BESIDE IT IS THE TRUTH

Proposal 43 N5's UI half. Every audio clip carries two fade handles, at the
fade's END — and the handle's DRAWN position is clamped clear of the clip's own
edge bands by `scutFadeHandleX`, while the ramp keeps describing the fade's
real length.

**That clamp is not cosmetic.** This arranger puts LOOP on the upper half of
each edge band — where most DAWs put the fade handle — so a handle drawn at a
zero-length fade would sit exactly on it and either be unreachable or swallow a
gesture that was there first. Parking it costs a few pixels of honesty in the
handle's position and keeps both gestures reachable; the ramp, drawn per pixel
from the fade's actual gain, is what a reader measures.

**PARKING MOVES THE GRAB, NOT THE RESULT.** The press lands on the parked
handle and the RELEASE decides the fade, so a drag to a given time produces
exactly that fade — measured: 48000 frames, not 48000 minus the parking offset.
An implementation that measured the drag as a DELTA from the press would
inherit the offset and land short; that is the plausible wrong version, which
is why the gate asserts the exact number.

**ONE GEOMETRY FUNCTION** — `scutFadeHandleX` / `scutFadeHandleRect` — serves
the renderer, `SMVActualView::fadeHandleAt` AND `dragClipEdge`'s
`edge="fadein"/"fadeout"` driver. (Since QBX-147/148 all three reach them
through `scutFadeHandleBoxes`, placed against the clip's TRUE rect — inv. 69;
before that the renderer used the VISIBLE rect and the claim was false
whenever a clip edge was off screen.) That is inv. 32's rule (proposal 41 M7),
which this codebase arrived at only after paint and hit-test drifted apart for
two milestones and shipped green: a handle you can see and cannot grab is worse
than no handle, and a synthesized gesture aiming at an approximation of the box
tests something a hand never touches.

A fade handle OUTRANKS every edge band it could overlap, exactly as a loop
marker does (`updateLastClickVars` clears the edge flags for it) — though the
parking rule means it never actually overlaps one. And a fade drag is a GAIN
edit, never a window edit: the clip's position and length are untouched, which
the gate asserts directly.

The drag REVERTS its live shape before submitting one `set-clip-fade`, the same
rule every other gesture here follows. Skip the revert and the action finds
nothing to change: its undo step is a no-op and a redo double-applies. The gate
watches that failing.

### inv. 41 — A SWIPE ALONG A TAKE LANE COMPS THAT REGION; A CLICK COMPS THE COLUMN

Proposal 43 N4. A plain horizontal DRAG along a take lane was the one gesture
that surface still had free, and it is exactly Reaper's and Logic's quick-swipe
comping. A plain CLICK keeps its old meaning — the whole column, through
`select-take` — so nothing that worked before changes, which is what
`takes_comping.qxa` and `take_lane_click_split.qxa` keep proving.

The press ARMS and the RELEASE decides, because deciding at the press would
mean knowing whether the pointer is about to move. A swipe writes TWO segments
— this take from the swipe's start, and whatever sounded at the END restored
just after it — inside ONE undo macro, so the comp changes only over the region
the pointer covered and one undo takes the whole gesture back.

**A COMP SWIPE OWNS THE GESTURE and mutates nothing live.** `mouseMoveEvent`
returns immediately while one is armed. Without that guard the drag falls
through to the final `else if( delta != 0 )` branch, which MOVES THE CLIP —
and computes the new position from `getLastClickStartOffset()`, which a
take-lane press never sets. Measured before the guard: the column's
`startTime_` went from 0 to 4467570023102409344 between press and release, a
different value on every run. `comp_swipe_ui.qxa` therefore asserts that the
clip did NOT move, and that assertion is not decoration.

**A take lane draws WHERE it is comped, not WHETHER it is active.** The paint
walks the map's runs and frames or dims each one. With no map that reduces to
the old two-branch paint on the whole clip, because `takeIndexAt()` folds the
degenerate case in — so a project with no comp looks exactly as it did.

NOT in N4: dragging a BOUNDARY or a crossfade handle with the mouse. Both verbs
exist (`move-comp-boundary`, `set-comp-xfade`) and a swipe over the adjacent
region moves a boundary in practice, but neither has a grab handle yet.

## THE FIELD IS TONE, NOT LINES (2026-08-23)

The arranger separates things by colour tone rather than by drawn rules. Three
changes, one direction:

**The grid's two roles are SWAPPED and both are half as bright.** The
emphasized (bar/downbeat) line is the LIGHT one, `#505050`; every subdivision
is `#303030` and recedes. The lane separator is the SUBDIVISION's colour — the
two are the same kind of ruling and must read as the same weight; it used to be
`#606060`, twice as loud as the thing it separates. The lane fill halved with
them (`#284664` -> `#142332`, selected `#3C5A82` -> `#1E2D41`, the take lane
`#1A2632` -> `#0D1319`).

**THIS ENDED A COLLISION WORTH KNOWING ABOUT.** The subdivision line used to be
drawn in EXACTLY the old clip-body grey `#A0A0A0`, so a grid line was a
full-height column of "material" to every pixel classifier — which is why the
paint gates have to `grid-disable` first and why `describeTakeLane` settles a
pending repaint before grabbing (a stale grid line moved the measured clip span
and every percentage derived from it). Nothing in the grid is a clip colour any
more. The `grid-disable` calls are kept: they still remove chrome from a
histogram, and removing them is a separate, gateable change.

**A CLIP HAS NO BORDER, and selection is a TONE.** The white rect plus the
black rect inside it are gone; a selected clip is drawn in the brighter variant
of its track's anchor (`app/model/sclipcolors.h`) and nothing else changes. The
clip is still inset one row top and bottom, so what separates two stacked lanes
is the lane background showing through as a margin — not a line on the clip.

**The state tint is applied to the lane with its OFFSETS HALVED**
(`STrackColorModifier::withScaledOffsets`). An offset is an absolute number of
levels tuned against the old, twice-as-bright lane: applied unscaled to the
halved one it made a MUTED lane come out LIGHTER than an unmuted one (measured
`#27313C` against `#142332`). The track HEAD did not halve — its controls have
to stay legible — so it still takes the full offsets, which is why the scaling
is at the call site rather than in the constants.

### inv. 42 — LOOP DRAGS AND THE LOOP-MARKER HIT TEST SPEAK `SClipWindow`,
### NEVER `SCut` (fix/loop-behaviour, issue b, 2026-08-23)

`SMidiCut` fully supports looping in the model, the action layer
(`resize-clip` / `SResizeClipAction::apply` already calls
`win->setWindowExact(...)`, window-generic since proposal 42 M1) and the
renderer (`SMidiCutRendererInline::draw()`'s `looping` predicate). What was
missing was the ARRANGER: `loopMarkerAt()` and the three live-drag branches
(right-edge-upper "extend by repeating", left-edge-upper "loop back whole
cycles", and dragging a loop-marker handle) all resolved `tgt.cut` — an
`SCut*` — and bailed with `if (!cut) return` for any other window kind, while
`updateHoverCursor()` had no such guard and showed the loop cursor and
"Loop"/"Loop back" status text over EVERY clip regardless. So a MIDI clip
whose edge or handle a user grabbed for looping felt the cursor promise a
gesture that then silently refused — "I tried to loop it and it looked like
it already was" is the exact shape of that failure, and a MIDI clip arriving
already looped (from a project file, a scripted `resize-clip`, or
`cloneWindowOverContent` propagating an already-set `loopTicks_` on
duplicate) could not be changed OR cleared through any drag at all.

The fix is `SClipWindow`, not a wider `SCut` cast: `loopMarkerAt()` resolves
`SClipWindow::parametersOf(clip->getSObject())` (the same resolution
`clipEditTargetOf()` already uses for every other gesture, so a wrapped take
column's loop handle grabs the ACTIVE TAKE's window, matching every other
edit on that shape), and each live-drag branch keeps its existing `SCut`
fast path (raw setters, queued param events, the preview-capture kick — audio
is BYTE-IDENTICAL, inv. unchanged) inside an `if (SCut *cut = tgt.cut)`
branch, with an `else` that commits through the ONE window-generic setter
(`win->setWindowFromTimeline(...)`) for anything else. `SMidiCut` has no
raw/no-rebuild setter the way `SCut` does; its own rebuild
(`rebuild_nolock()`) is a cheap tick→frame recompute, never an audio-chain
rebuild, so the window-generic setter already IS the cheap live-feedback
path for an event window — no second "raw" tier was needed on that side.

`SClipWindow::isLooping()` (`app/model/sclipwindow.h`) is the ONE predicate
— `loopLength() > 0 && loopLength() < duration()` — used by the hit test,
both renderers and `updateHoverCursor()`'s "Loop length" branch, so a loop
that stores fine but is never drawn or played (a loop length ≥ the window's
own duration, which `setWindowFromTimeline` clamps only against 0, never
against the duration) reads the same "not looping" answer everywhere rather
than disagreeing renderer-to-renderer.

**The loop-handle GEOMETRY is shared the same way tag chips are (inv. 32's
lesson, applied a second time here on purpose).** `scutLoopHandleRect()` /
`SCUT_LOOP_HANDLE_W` (objects/cut) are now thin forwards to
`sClipWindowLoopHandleRect()` / `SCLIPWIN_LOOP_HANDLE_W`
(`app/model/sclipwindowgeometry.h`) — moved to `app/model` because
`objects/midi` may not include `objects/cut` (docs/ARCHITECTURE.md's module
DAG: "objects/midi sits at the RANK of objects/cut"), so the MIDI renderer's
own loop-divider handles (new: `SMidiCutRendererInline::draw()`'s looping
branch now draws a divider line + grab handle at every boundary a next
repetition follows, using the SAME model-layer function the hit test and the
audio renderer use) could not otherwise share geometry with the audio
renderer's. One function, three call sites (audio draw, MIDI draw, arranger
hit test) — an audio clip's grip and a MIDI clip's are the same size and the
same box by construction, not by two implementations happening to agree.

**The Clip Properties panel (F2) gets its OWN loop field on the MIDI page**
(`midiLoopSpin_` / `midiClearLoopButton_`, `commitMidiLoopLength()` /
`onClearMidiLoop()`), not a null-checked reuse of the audio page's
(`loopSpin_`/`clearLoopButton_`, wired to `collectClips()`/`SCut` getters).
Same per-kind-page design as every other MIDI field on that panel
(main/model/CONTRACT.md's `contentKind()`/`resolveEventClip()` rule, restated
for the UI): the audio page is deliberately not widened with a window-generic
getter that would work but blur which page a field belongs to. Both loop
fields commit through the SAME verb, `resize-clip` via `SResizeClipAction`.

**NOT fixed, deliberately, and named rather than left silent**: the
Ctrl-drag border "Time-stretch" gesture has the identical cursor-lies shape
for a MIDI clip (`updateHoverCursor()` shows "Time-stretch" over any border
regardless of clip kind; `clipDragIsStretch_`'s live-drag branch is still
`SCut`-only and bails silently) — out of scope here because it needs a rate
edit path for `SMidiCut`, not a resolver change, and the diagnosis this fix
was built from named only the loop cursor as the reported symptom.

Gates: the qxa case `midi_clip_loop_drag` (a real drag through
`drag-clip-edge` extending, loop-backing and re-tiling a MIDI clip's loop,
plus a Clear-loop commit through the Properties panel path, each asserted
with `assert-clip-window loopLength=` AND a rendered/collected change —
`assert-clip-window` alone sits below the paint/hit-test layer this fix is
about, main/testkit/CONTRACT.md's own warning, twice repeated elsewhere in
this codebase, about a script-level check being blind to a paint or
hit-test bug) plus `action_roundtrip_test`. `loop_asset_extend.qxa`,
`loop_start_edge_drag.qxa` and `fragment_midi_loop.qxa` stay green with
their exact pre-existing numbers (audio and MIDI-fragment looping
unchanged).

## THE PUPPET WIDGET IS PAINT ONLY (proposal 40 M3e AC 5)

### inv. 43 — `SFeelFlowPuppetWidget` READS NOTHING; IT DRAWS THE POSE IT WAS HANDED

`app/timeline/sfeelflowpuppet.h` includes `app/objects/track/sfeelflowpose.h`
and nothing else from the model. It holds one `SFeelFlowPose`, `setPose()` is
the only way one gets in, and `paintEvent` reads that member and the widget's
own geometry. There is no track pointer, no project, no locator, no store
access — so there is no path from a repaint to a demand, a freeze or a blocking
read, and no future edit can add one without first adding an include. This is
inv. 1's rule stated as a TYPE rather than as a discipline.

WHICH track, WHEN to read it, and whether the analysis is STALE are all the
DOCK's decisions (`main/shell/CONTRACT.md`). A stale analysis arrives here as
an INVALID pose, exactly as "no analysis" does — one rule for both, which is
what lets `assert-feel-flow-pose` mirror it exactly.

### inv. 44 — A REPAINT IS THROTTLED BY MATERIAL CHANGE, NOT BY THE TICK

`setPose()` stores unconditionally and calls `update()` only when validity or
some component moved by more than `kEpsilon` (0.001 of a normalized joint
excursion — well under a pixel at any plausible dock size). The pump is
`meterTick`, which keeps running at a standing playhead and for a tail after a
stop; without this, a stick figure that is not moving would repaint ~30 times a
second forever.

An invalid pose needs no separate "neutral figure" code path: every component
of a default-constructed pose is 0, and 0 IS the rest position, so the invalid
case is the same drawing in the dim palette plus a one-line note. Aesthetics —
the joint excursion constants, the palette, the figure's proportions — are
explicitly NOT gated; only that it paints (a PNG grab) is.

### inv. 45 — THE TRACK DETAIL PANEL SCROLLS; IT NEVER COMPRESSES

`STrackDetailPanel` holds its content (the FX strip, the Feel Flow section) in
a `QScrollArea`, with the volume row and its meter OUTSIDE that area, and
neither the panel nor anything it owns sets an explicit `minimumHeight` on a
widget that carries a layout.

**The explicit minimum is the defect, not the safeguard.** Qt's
`qSmartMinSize()` REPLACES a widget's layout-derived minimum with its
`minimumSize()` when one is set — it does not take the larger of the two. The
panel set a 100 px floor on its content widget and `SPluginEffectStrip` set
another on itself, so a section that needs ~450 px reported that it fitted in
100; a `QBoxLayout` handed less than its minimum does not refuse, it
distributes the shortfall, and the children are then drawn on top of each
other. Reported from a screenshot: the Feel Flow header on the Analyze
buttons, "compliance:" on "counter-tension:", the FX strip's "+ Add Effect"
button over the plugin list.

Consequences a change here must preserve:

- **One scroll surface, not two.** The FX strip lost its own inner
  `QScrollArea` in the same fix. Nested scroll areas give a short dock two
  scrollbars and pin the strip at its own inner minimum while the outer
  viewport has room to spare.
- **The volume row stays out of the scroll.** The fader and the meter are what
  a user watches while the transport runs; scrolling the chain must not carry
  them off the bottom.
- **A dead spacer is not free.** The panel carried an unused `pluginContainer`
  — added with stretch 1 and a 100 px minimum, never populated, never removed —
  competing for height with the strip that superseded it.

Gate: `qxa.track_detail_layout` (`assert-track-detail-layout`), which counts
crushed widgets and overlapping pairs at several panel sizes. Watched failing
on the pre-fix binary: 13 crushed / 7 overlapping at 200 px and at 260 px,
`worst=QWidget(200<447)`.


### inv. 45a — THE TRACK DETAIL SECTIONS COLLAPSE PROJECT-WIDE (QBX-102)

The FX strip, the Feel Flow section and the volume ("Sliders") row each sit in
an `SCollapsibleSection`: a disclosure-triangle header over a content area with
ZERO margins, so nothing that moved into a section was indented. The Sliders
section wraps the volume row and stays OUTSIDE the scroll area with it (inv.
45).

| Thing to know | Why |
|---|---|
| ONE flag per section, in `SProject` properties (`sprojectprops.h`: `trackDetail{Plugins,FeelFlow,Sliders}Collapsed`) | The request: the state is the same for every track and saved with the project. The keys are NOT seeded by `defaults()`; an unset key reads `trackDetailSectionCollapsedDefault()` (Feel Flow collapsed, the other two expanded), so a project nobody collapsed anything in serializes exactly as before |
| A header click WRITES THE PROPERTY and nothing else; every panel applies it from `SProject::propertyChanged` | One route to the widgets, so a second open panel (or a fresh one built by a test seam) cannot disagree with the one that was clicked |
| View state: not an action, not undoable, and it does NOT dirty the project | The `timelineZoomSecondWidth` precedent in the same file; a session that only folded sections and quit loses them, exactly as proposal 46 records for lane view state |
| A COLLAPSED section's vertical size policy is `Maximum` | That, and not a stretch-factor reset, is what stops a collapsed plugin chain taking the dock's leftover height. The stretch reset was written, ablated and REMOVED: `headerOnly=1` held without it and failed without the policy |
| The panel follows its project through a `QPointer` and reconnects when the current project changes | The dock panel can outlive a project |

Gates: `qxa.track_detail_sections_and_fonts` (defaults, project-wide state,
absolute toggle, refusal of an unknown section, save/load, `headerOnly=1`) and
`qxa.track_detail_layout`, which now EXPANDS Feel Flow first so it still
measures the configuration it was watched failing against, and adds an
all-collapsed pass.

### inv. 46 — A VALUE CONTROL RESETS TO ITS DEFAULT ON DOUBLE-CLICK

The Track Detail fader and the Clip Detail pane's value fields (volume, pan,
pitch, stretch, formant shift, transpose, velocity scale) restore their
default on a left double-click, through the one helper
`sdefaultreset::onDoubleClick` (`app/model/sdefaultreset.h` — that layer
because `app/timeline` and `app/pluginui` both need it and are peers). The
arranger track head's own fader has had this gesture since long before, in its
own `eventFilter`, and is deliberately left there: it is one branch of a filter
this widget already owns.

Two rules that are not obvious:

- **The reset COMMITS; it does not only move the widget.** The Clip Detail
  pane commits on `editingFinished` alone — its standing rule, so that a
  refresh can never turn into an edit — which a programmatic `setValue()` does
  not raise. Each field's reset therefore calls `markEdited()` and then the
  field's own commit slot. A helper that "just set the value" leaves the field
  showing the default and the model holding the old value.
- **The fader resets to EXACTLY 0.0 dB, not to the fader tick nearest it.**
  `sDbToFader( 0.0 )` is tick -191 and `sFaderToDb` of that is +0.0625 dB, so a
  reset routed through the slider's `valueChanged` misses unity. It writes the
  widget with signals blocked and calls `applyVolumeDb( 0.0 )` — which is why
  that method is split out of `onVolumeSliderMoved`, mirroring
  `SSMVMixerControl::applyVolume_`.

The window GEOMETRY fields (start, duration, slip, loop length) are
deliberately NOT wired: a clip's start time has no default to revert to.

Gate: `qxa.detail_pane_reset_defaults`, watched failing with each pane's
wiring removed independently.

### inv. 47 — THE ARRANGER OWNS NO PER-TRACK UI STATE, AND THERE IS NO PRUNE WALK (proposal 46 M3)

`SStdMixerView::trackScale_`, `SStdMixerView::takesExpanded_` and
`SAutomationLaneUi::shown_` are gone. `trackHeightScale()`,
`isTrackTakesExpanded()` and `SAutomationLaneUi::shownLanes()` delegate to
`STrack` (`objects/track` CONTRACT, "The FOUR pieces of per-track VIEW state"),
and the setters write there.

`pruneUiState()` and `pruneTo()` are retired with them, along with the
`collectTracks()` walk that fed them. **Do not reintroduce a `STrack*`-keyed
container here.** Every one this class has ever had became a dangling-pointer
hazard that a walk on every row rebuild had to contain, and proposal 45 AC4.6
is the record of that walk silently missing SYSTEM lanes and forgetting the
master lane's state on every rebuild.

`onArrangementChangedRows()`'s guard is now `anyTakesExpandedInRows()` rather
than `takesExpanded_.isEmpty()`, and the ROWS are the better question: a track
expanded inside a COLLAPSED folder has no rows at all, so no take-row count can
have changed for it and the rebuild the old set forced was pure waste.

## System-lane ROWS (proposal 45 M4 / M6 / M7)

A SYSTEM LANE is a track the PROJECT owns rather than the user — the master,
its conductor lane, and the send lanes. It is deliberately NOT among its root's
`childLinks()` (D2), so `appendRowsFor()`, which walks exactly that list, finds
nothing to append and every one of these rows is APPENDED instead.

57. **The system rows are PINNED BELOW every user lane, and the ordering needs
    no rule to enforce it.** `appendSystemRows()` runs once at the end of
    `rebuildRows()`. A user lane cannot be dragged below the master because
    there is no row after it to drop onto. The order within the block is signal
    order — the master and its own sub-lanes, then the sends — so it reads as
    "everything that sums, then what it sums into".

58. **The master lane's row carries a NULL `link`, and every reader of a row's
    link is guarded.** The alternative — minting a synthetic `SLink` so the view
    has something to hold — would put a model object into existence for the
    view's convenience and then have to be kept out of every walk that
    enumerates children. A CONDUCTOR row is the opposite case and carries a REAL
    link, because a conductor lane genuinely IS a child link of the master.

59. **HIDING IS ONE MECHANISM, and it is `SObject::laneHidden()`, asked in the
    row walk itself.** It defaults to `laneHiddenByDefault()` — false for every
    ordinary track and (since QBX-104) every SEND lane, true for the master and
    the conductor — so the test is a NO-OP for user lanes (`set-lane-hidden`
    refuses them outright) and is what keeps a master or conductor lane hidden
    until somebody asks for it. A send lane walks with `SystemLanes::All`, above
    the master, and `systemRowsOutOfDate()` asks about it, so hiding one
    reaches the rows with no track-structure signal. A hidden lane
    takes its SUBTREE with it, which is the same thing a collapsed one does and
    the only reading under which "hidden" means hidden.

    `appendRowsFor()` did NOT consult it until M6, which is why a conductor lane
    could not be hidden at all. And `SObject::isHidden()` is a DIFFERENT flag —
    a plain field the master lane's constructor sets and that nothing else in
    the app reads (every other `isHidden()` in the tree is `QWidget`'s). Ask
    what the row walk asks.

60. **HIDDEN IS A VIEW STATE AND NEVER AN AUDIO ONE.** A hidden master lane is
    fully in the signal path: its inserts run, its fader applies, its mute is
    heard. Gate: `master_lane_hidden_still_audible`.

61. **`systemRowsOutOfDate()` compares the WANTED system lanes against `rows_`
    intersected with the whole master SUBTREE**, and both halves of that
    sentence were got wrong once each.

    It knew only about the MASTER LANE until M6 — so a `set-lane-hidden` on a
    conductor changed the model, this answered false, the rows were never
    rebuilt, and the lane appeared only after some unrelated edit forced one
    (measured: **2 rows where 3 was due**). And the obvious repair, intersecting
    `rows_` with the WANTED set, is wrong in the other direction: with nothing
    wanted the intersection is empty whether a stale row is there or not, so
    hiding the master again left its row on screen (measured: **4 where 3 was
    due**, on `master_lane_rows`' own undo step). The membership set is needed
    because `rows_` also holds every user lane.

62. **A gesture on a system row derives its commit address the ORDINARY way,
    through `strackpath::pathOf()`** — which descends into system lanes (D9).
    Nothing in the row code special-cases the address, and that is the point:
    without the descent `pathOf` answers `{}`, which is also the address of the
    root mixer, and a master fader would commit to the mixer or to nothing.

    **The assertion that catches it is not the obvious one.** A head control
    writes the value into the track it was BUILT for whatever address it then
    commits to, so the addressed lane's own value check keeps PASSING over the
    defect. What bites is reading back the lanes it must NOT have touched:
    measured, with the descent deleted, `$master` read −5.93336 dB where 0 was
    due while the conductor's own −6 dB check was still green. Gates:
    `master_head_fader_heard`, `conductor_lane_addressing`.

### inv. 63 — THE SENDS SECTION IS A ROW PER SEND LANE, AND UNTICKING DISABLES (proposal 47 M5)

`SSendStrip` mounts in `STrackDetailPanel` below the FX chain and the Feel Flow
section, at stretch 0: a send list is a handful of fixed-height rows, so giving
it stretch would take space from the plugin list, which is the section that
actually grows. It shows nothing at all when the arrangement has no send lanes,
so a project that uses none pays no height for it.

**A row exists per send LANE, not per tap.** Ticking one CREATES the tap, so a
user does not first have to discover a separate "add" gesture, and a lane with
no tap still shows — "there is a Reverb bus and this track does not feed it" is
visible rather than inferred from an absence.

**Unticking DISABLES; it does not remove.** That is the whole reason
`SSendTap::enabled` exists: a level and a pre/post choice must survive being
switched off, or a user toggling a send off and on again finds it back at 0 dB
post.

A lane's own strip offers every OTHER lane and no row for itself. The verb
refuses a self-send anyway, and a control that exists only to be rejected is
worse than one that is not offered.

Every control commits through the ORDINARY verbs, so every gesture is one undo
step and the UI cannot reach a state a script could not — the cycle refusal
included. The strip is torn down and rebuilt wholesale on every track switch,
exactly as the FX strip is: it owns nothing long-lived, and the state it shows
lives on the track.

**It rebuilds on a TRACK switch, not on a send-lane change.** Adding or
removing a send lane while the dock is open does not re-row the strip; that is
a known gap, not a design decision.

### inv. 64 — THE LANE WALK IS `slaneorder::flattenTrackLanes`, AND THE ARRANGER IS ONE OF ITS CALLERS (proposal 48 M0)

`SStdMixerView::rebuildRows()` no longer walks the tree itself. The ONE
flattened lane walk lives in `app/objects/mixer/slaneorder.h`, parameterised by
fold, hidden and how much of the system tail to include, and the arranger
passes the options that reproduce exactly what it did before. The MIXER PANE
passes different ones (`SMixerPane::walkOptions()` — fold IGNORED, the master
always shown), and that difference is a decision recorded in
`main/mixerui/CONTRACT.md` inv. 1-2 rather than an accident of two walks
drifting.

**The reason it had to be extracted BEFORE a second mount existed** is this
repository's own history: the meter and the ear disagreed about a nested lane,
paint and hit-test disagreed about z-order for two whole milestones, the
loop-marker geometry and the take-lane body fill each shipped as two spellings
of one rule. Proposal 45 M0 split `isPathContainer()` from `isLane()` the same
way and for the same reason.

**D3a's "a track with no visible lane sorts LAST" is PRESERVED, not inherited.**
Before M0 the order came from `rowIndexOfTrack()`, which answers −1 for a track
with no row — so the behaviour was an artifact of the view's row list. It is
reproduced deliberately in `strackbroadcast::orderByLane`, and `laneorder_test`
asserts it over a multi-selection spanning a COLLAPSED folder, the one shape
that can tell the two orders apart and the one shape nothing in the qxa suite
covers.

### inv. 65 — WHICH TRACKS A GESTURE ACTS ON IS `strackbroadcast::targetsFor` (proposal 48 M0 / D3)

*Only a gesture aimed INTO the selection broadcasts; a gesture aimed at a lane
outside it acts on that lane alone.* The head's mute, solo, arm, edit-group,
track input, monitor mode and automation mode all commit over that list, and so
does every mixer strip. A second mount that toggled only the strip clicked
would be a SECOND rule, and the user would find out which one they had touched
by undoing.

**What deliberately does NOT extract is the SUBMIT.** `objects/mixer` can reach
neither `stimeline::submitActive` nor the app's undo stack, and widening
`SAppContext` for one convenience was rejected; the three-line macro wrapper is
duplicated on purpose at each mount. What may never be duplicated is the target
computation.

### inv. 66 — REMOVE / GROUP / UNGROUP ARE `strackgestures`, AND A FADER'S WHEEL STEP IS `sfadercurve.h` (proposal 48 M4)

Two more shared spellings, both of them for the same reason as 64 and 65.

`app/timeline/strackgestures.h` holds the three track-STRUCTURE gestures with
the submitter injected, so the arranger's own `ctRemoveTrack` / `ctGroupTrack` /
`ctUngroupTrack` and the mixer strip's context menu run one body and stamp
different roots (D12). **The rest of the head menu is not shareable and the
header says why, measured rather than asserted**: indent and outdent resolve the
preceding sibling through `rowIndexOfTrack()` / `rowAt()` — the arranger's
visible ROW list, which a mixer does not have — take lanes / lane height / the
automation picker are row concepts outright, "create asset from range" needs the
ruler RANGE and "insert sample" a click POSITION.

`sFaderWheelValue()` makes ONE WHEEL NOTCH ONE dB, and both faders filter
`QEvent::Wheel` to use it. `QAbstractSlider`'s own handling is
`wheelScrollLines() * singleStep` in SLIDER units, and the curve is `x^0.5`, so
a slider unit is a tenth of a dB only nominally: a notch was ~1.9 dB at unity
and ~5 dB at −60. **`SSMVMixerControl::wheelEvent`'s comment claimed 1.0 dB per
notch and had been wrong since it was written** — the fix makes the comment
true rather than deleting it. The stall guard in that function is load-bearing:
−96 dB and −95 dB round to the same slider value, so a pure dB round trip would
leave a notch at the bottom of the range moving nothing at all.

### inv. 67 — THE FADE GROUP EDITS THE SELECTION, AND IT SHOWS WHAT THE AUTO-FADE WILL ACTUALLY DO (plan 53 §8 P5, §6.2, QBX-183)

Plan 53 §6.2 asks for a "Set fade for selection…" DIALOG that submits one
`set-clip-fade` per selected clip inside one macro. It is the Clip Properties
panel's new **Fade** group instead, and the deviation is deliberate: proposal
31 moved the per-clip properties out of the clip context menu into this panel
precisely so there would be ONE place that edits the selection, with the
absolute-set multi-select semantics, the mixed-value blanking and the
one-composite-per-edit undo already worked out. A dialog would be a second copy
of all of it, and a modal `exec()` reachable from a scripted run must be made
to return immediately under `--test-case` (inv. 1's neighbourhood) — a hazard
this panel does not have. The plan's §6.2 has been edited to point here.

**TWO COMMIT SLOTS, NOT ONE**, although `set-clip-fade` is absolute over the
whole fade. `commitFade` owns the two lengths and the shape;
`onAutoFadeClicked` owns the two `auto` flags. Each reads its own half from the
widgets and the OTHER half from the model, so editing a length can never
disturb a veto and clearing a veto can never disturb a length. One slot would
have to decide what the widgets mean when the user touched only one of them,
and the honest answer — "leave the rest as the clip has it" — is what these two
already do. `commitFade` consumes EVERY length/shape mark rather than only the
one that fired, or a mark left behind would make the next unrelated commit look
like an edit of this field.

**THE STATUS LINE IS NOT DECORATION.** With the two checkboxes alone the panel
lies by omission: an edge whose box is CHECKED still does not fade when the
join is SEAMLESS (decision D3b) or when an explicit fade already covers it, and
a user who cannot see why will conclude the feature is broken. So
`refreshAutoFadeStatus` names the project's length and then which of the
selection's edges are exempt and why — reading `sautofade::laneSeams`, THE SAME
computation `STrack::refreshClipGainCurves` hands to the mix, one `laneSeams`
per lane rather than per clip. Never a second implementation of that question: a
status line that disagreed with the audio looks exactly like one that is right.

**A FADE IS AUDIO-ONLY** (cut/CONTRACT inv. 4), so the group is hidden with the
other audio groups when the selection is event material, exactly as the Mix
group is. `set-clip-fade` REFUSES an event clip rather than ignoring it.

**WHAT IS NOT GATED.** Nothing in the testkit can type into a panel field, so
the two spin boxes are reached through `double-click-control`'s reset gesture
instead (`clip-fade-in` / `clip-fade-out`, `auto_fade_panel_reset.qxa`), which
proves the widgets exist under the names the seam addresses, are enabled for an
audio selection, and that the restore reaches the model. The shape combo and
the two checkboxes have no bespoke gate; the checkboxes' effect on the model is
covered end-to-end through the VERB in `auto_fade_override.qxa`, which is the
same code path `onAutoFadeClicked` submits into. The status line's TEXT is not
gated at all, and `laneSeams` being shared is what makes that acceptable.

## `cleanupTakesGesture` — the selection becomes `clips=` here (plan 53 §6.3, QBX-195)

`cleanup-takes` cannot see a selection: `objects/cut` may depend only on
`{actions, model, objects/recplan, objects/wave, persistence}`. So it takes a
`clips=` path list and the CALLER translates — the same split
`split-selection` makes against `split-clip`, and this is that caller.

One worker, two scopes. `SelectionOrProject` is the Edit menu's and the dock
button's: `SApplication::getCurrentSelectionPaths()`, filtered to the
placements that actually ARE take columns. `Tracks` is the lane context menu's:
every take column on `selectionTargets( lastClickTrack_ )`.

**AN EMPTY `clips=` IS THE PROJECT-WIDE SWEEP**, which is `cleanup-takes`'s own
default scope — so "the whole project" is the ABSENCE of a list rather than a
third branch here. Which makes two emptinesses different answers, and they are
kept apart deliberately: an empty SELECTION means the whole project, while a
selection of plain clips that holds no take column means **nothing to do** and
must never become a project-wide sweep by accident.

**"NOTHING TO REMOVE" IS NOT THE SAME QUESTION AS "NOTHING TO ASK".** The
dialog's two boxes reach things the default plan does not — an original take,
and orphan FILES, which no take count can see at all — so the no-op exit tests
all three counts. The first version tested `removedTakes` alone, and a column
whose only sweepable take was the user's own clip reported "nothing to clean
up" and closed, with the one checkbox that could have removed it never shown.
Measured on the first run of `cleanup_takes_gesture.qxa`.

**THE PREVIEW IS COMPUTED WITH `includeOriginals = false`** because that is the
state the dialog OPENS in: the numbers on screen have to be the numbers for the
boxes as they are. The sweep recomputes its own plan when it runs, so the
preview is the question and not the contract — and the status line afterwards
reports `SCleanupTakesAction::removedTakes()`, which is what the sweep actually
did, not what the preview predicted.

**THE LANE MENU'S ITEM CARRIES THE `(N tracks)` SUFFIX** the other track items
there carry, for the reason that convention exists: an item that silently hits
four lanes when the pointer is on one is the whole risk of a multi-selection,
and this one REMOVES things. It is disabled **with the reason in its own text**
("(no take columns)") when the targets hold none, which is the precedent
`"Create &asset from range"` set.

## "Play *take* alone" — the take-lane context menu item (QBX-186)

Built in `SMVActualView::ctGlobalShow()` beside the take-lane toggle, and
offered **only when the menu was opened over a take SUB-LANE** — so it exists
only where there is a take to name, and it names it: the take's own name when
P4 gave it one, otherwise `take <n>` with the same index `describeTakeLane` and
the `take=` attribute use. Never a third numbering of the same thing.

It submits `select-take whole="1"`, which clears the comp map; see
`objects/cut/CONTRACT.md` for why that spelling and not a one-segment map.

**DISABLED WITH THE REASON IN ITS OWN TEXT** — "(covers the whole column)" —
when the take is full-extent, because there the plain click already does
exactly this and the item would be a second spelling of it. Same precedent as
"Clean up takes" and `"Create &asset from range"`: a greyed item that says why
beats a greyed item.

The handler captures the track and the placement **by `QPointer`** and resolves
the index-path at trigger time, like "New track" above it: a menu can outlive
what it was aimed at, and a path resolved at build time would address whatever
now sits at that index.

**THE LABEL, THE ENABLED STATE AND THE REFUSAL ARE ONE ANSWER.** All three
read `SStdMixerView::takeIsolateOffered`, so they cannot drift — and of the
three, the menu's two are the ones no case can reach, which is exactly why the
third must be the same function rather than a copy of its test.

`isolateTakeGesture` is the whole of the item's handler, so `take_isolate`
phase E drives the GESTURE through `isolate-take-gesture` and not only the verb
beneath it. That matters more than it looks: before the seam existed, a
sabotage making the item submit a PLAIN `select-take` passed the entire suite —
the feature wholly broken for every user with the suite green.

**THE QAction ITSELF IS NOW ASSERTED (QBX-211).** This paragraph has said three
different things, and the history is the point. It first read "STILL NOT GATED:
the QAction itself — that its text carries the reason and that `setEnabled` is
actually called with the answer. Nothing builds the arranger's lane popup off
screen, the same gap that leaves `"Create &asset from range"` and QBX-195's
"Clean up takes" item ungated." QBX-207 closed that as a SEAM and the paragraph
became "reachable, though this item is still not asserted": the seam was built
because QBX-207 needed it for its own item and works for all of them, so these
three went from unreachable to assertable without becoming asserted.

`arranger_menu_item_reasons.qxa` asserts them. For each: the item is OFFERED,
its enabled flag matches the condition IN BOTH DIRECTIONS, and the reason is
present in the label when greyed **and absent when it is not** — the second
half being what stops a gate passing over an item that carries its suffix
always. For this item it also triggers by key and watches the comp map clear,
so the `objectName` is known to address the real gesture and not merely some
action with the right name.

**AND IT NEEDED THE SEAM TO AIM A ROW.** `tkAimMenu` set the clicked track,
clip and offset but never `lastClickTrackIdx_`, which a real press sets from
`rowAtViewY()` — so it held whatever the previous interaction left there, and
this item is built only inside `rowAt( lastClickTrackIdx_ )` with
`takeRow >= 0`. Measured: 17 items on the menu, this one not among them. The
seam was not merely missing a convenience for one item; a stale row is a seam
that lies, and `tkAimMenu` now sets the row whether or not a take row is asked
for.

Two things narrowed the gap even before the case, and both still hold: the
DECISION behind the enabled flag is gated (phase E's `expectRefused`), and the
BEHAVIOUR the dimming communicates is gated (phase C asserts that on a
full-extent take `whole="1"` and the plain click render byte-identically, so
the item is dimmed over an operation known to be a no-op).

## The arranger context menu, and its three seams (QBX-207)

The menu is `qGlobalPopup_`, built per right-click by
`SMVActualView::ctGlobalShow()` from `lastClickTrack_`, `lastClickSLink_` and
`lastClickOffset_` — and shown with **`popup()`, not `exec()`**, which is what
makes it testable at all: a modal `exec()` in a headless run is a hang, not a
failure.

Three seams over that ONE builder, the pattern QBX-201 set for the mixer insert
row: `tkAimMenu()` puts the click state where a right-click would leave it and
runs the builder, `describeMenu()` reads what the user would see, and
`tkTriggerMenu()` performs one item by name. The builder is never copied — a
menu assertion that read a re-spelling of the builder would pass on a menu
nobody could use.

**AN ITEM'S KEY IS ITS `objectName()` WHEN IT HAS ONE, AND ITS LABEL
OTHERWISE.** Only items a gate needs to address stably carry an objectName
(`new-midi-clip`, `insert-sample` since QBX-209, `add-link` since QBX-217, and
`play-take-alone`, `clean-up-takes` and `create-asset-from-range` since
QBX-211), because a label is user-visible text that moves and several in this
menu carry a parenthetical reason that varies with the project — "Clean up
takes (3 tracks)". Naming all twenty at once would be a wide change in a menu
that otherwise needed none; a later ticket names the one it needs.

**...WHICH IS WHY `describeMenu()` ALSO HAS A LABELS HALF (QBX-211).** Naming
an item TAKES ITS LABEL OUT of the state half, because the objectName displaces
it — and for these three the label is exactly where the REASON lives: "(no take
columns)", "(select a range first)", "(covers the whole column)". A greyed item
that says why is the behaviour, so naming the items would have made that
behaviour unassertable, which is the opposite of what naming them is for. The
string therefore ends `|labels|<objectName>:<label>|...`, for objectName items
only — for every other item `sMenuKeyOf` already IS the label and a second copy
would double the string and say nothing. The two halves use DIFFERENT
separators, `=` and `:`, so no substring match can cross between them, and the
half is APPENDED last so that no assertion written before it moves.

**THE MENU OFFERS NO ITEM THAT DOES NOTHING (QBX-210)**, and that is now a
gate rather than a hope. It offered one: `"Delete sample"` was enabled and
clickable with `ctDeleteSample()` an empty function body — no edit, no message,
not even a log line. Both are gone. Of the fifteen `ct*` slots this builder
wires plus its lambda-connected items, that was the ONLY empty one; the three
one-statement slots (`ctCleanupTakes`, `ctCleanupTakesTracks`, `ctAddTrack`)
each delegate to a real worker.

It was RETIRED RATHER THAN REPOINTED, which is the opposite of QBX-197's
conclusion for "Cleanup..." and turns on the reason that rule rests on. There
the entry point was the only discoverable answer to the user's question, so it
was kept and renamed; here the answer is `actRemoveSample_`, one line above in
the same menu, bound to Delete and widened to MIDI clips by QBX-202. "Remove"
versus "Delete" is not a distinction this model makes — there is one removal
verb. `arranger_menu_no_dead_items.qxa` asserts the absence in BOTH shapes of
the menu (a bare lane and a clicked clip build different menus from the same
function) AND that the surviving item still removes a clip, because an absence
assertion alone cannot tell "the duplicate was retired" from "the whole gesture
was". Its sabotage S2 is the rejected alternative itself — the item back,
wired to the WORKING slot — so the case pins the DECISION and not merely the
absence of an empty handler.

**AND THE CASE GATES MORE THAN ITS NAME SAYS.** Sabotage S3, which stops
`ctRemoveSample()` from removing anything, failed exactly ONE of the six cases
run — this one. Every other removal case reaches the edit through the
`remove-sample` **verb**, which submits `SRemoveSampleAction` directly and never
enters the slot. So `ctRemoveSample()` — the slot behind both the menu item and
the Delete/Backspace shortcut, i.e. the user's real clip-deletion gesture — had
**no gate at all**, and the slot is where the interesting code lives: the
flat-index bug that made Delete do nothing on a grouped track, QBX-202's MIDI
widening, and the `autoUi_->deleteSelection()` precedence rule are all here and
nowhere else. A verb-level case cannot see any of them.

**STILL NOT GATED: that precedence rule.** A marquee of automation points is
deleted BEFORE the clip, because a shortcut outranks a `keyPressEvent` — and
only the SHORTCUT path can carry a marquee, so no menu click reaches the branch
and `arranger_menu_no_dead_items.qxa` structurally cannot gate it.

Note what it took to see any of this: **nothing could build this popup off
screen before QBX-207**, so no gate could have said "this menu offers an item
that does nothing" about any of its twenty items. The seam did not just enable
new assertions; it made a years-old dead item visible.

**"NEW MIDI CLIP (2 BARS)" GOES THROUGH THE VERB.** `ctNewMidiClip()` submits
`insert-midi-clip`, so a new clip is undoable. Two bars comes from
`twTempoMap::barTicks()` in TICKS, never a frame count, so the clip keeps its
two bars across a tempo edit; the position is the click snapped with
`alignTime()`. The item's enabled state asks `SObject::acceptsClips()` — the
SAME predicate `splacements::placementLaneAt` refuses on — so the greyed item
and the action can never disagree about which lanes take a clip.

**"INSERT SAMPLE" NOW GOES THROUGH ONE TOO (QBX-209).** It used to be the
counter-example this section named: it built its `SCut` and `SLink` by hand and
called `setParent()`, with no action anywhere in the function. Both
consequences were MEASURED on the unfixed build before the change, and the
second was worse than the first:

* **No history entry at all.** Not "the insert cannot be undone" — the first
  Ctrl+Z *after* an insert took back whatever the user did BEFORE it and left
  the clip standing. Measured with a rename in front of the insert: one undo,
  and the rename was gone while the clip stayed at its offset.
* **No D6 refusal.** `setParent()` does not consult `acceptsClips()`, and
  neither does anything else in the model: `SObject::childEvent()` asks
  `qobject_cast<SLink*>` and stops there. The whole policy lives in
  `splacements::placementLaneAt()`, so this path parked a clip on the MASTER —
  measured at `$master,1`, the index after the master's own child tracks —
  while `add-sample` on that same lane was refused.

`ctInsertSample()` now submits `add-sample`, which carries the inverse
(`SRemoveSampleAction`) and resolves its destination through `placementLaneAt`.
Three further things about it are deliberate:

* **The lane is asked BEFORE the chooser.** `add-sample` would refuse a system
  lane anyway, but refusing there means the user picks a file out of a dialog
  and then watches nothing happen. The item is greyed through the same
  predicate, and the slot's own check is the keyboard path's half of that —
  Ctrl+Return has no menu to grey.
* **The item is BUILT PER SHOW**, not added as the persistent
  `actInsertSample_`. Greying the persistent action would leave its
  Ctrl+Return shortcut dead everywhere after one right-click on the master.
  Same shape as the per-show "New track" item: the text and the shortcut are
  read from the persistent action so there is one spelling of each, and the
  shortcut is `WidgetShortcut`, i.e. display only.
* **THE CLICK IS SNAPPED (QBX-218).** QBX-209 left it raw on purpose — the
  file DROP (`dropEvent`) and "New MIDI clip" above it both call
  `alignTime()`, so this item was the odd one out — and pinned the raw offset
  so that changing it would be a decision. The author decided on 2026-11-28
  that it snaps: `insertSampleFile_()` takes the offset through `alignTime()`,
  as `ctNewMidiClip()` does, so it honours the grid division and the
  snap-to-grid toggle the same way. `insert_sample_menu.qxa` gates it at an
  OFF-GRID click (96137 lands on 96000; an on-grid click passes either way),
  and with snap-to-grid disabled at 200137, which stays raw — the second half
  is what tells "the grid's snap" from a rounding of its own.

**WHAT "INSERT SAMPLE" READS ON THE KEYBOARD PATH (QBX-218 AC4).** Ctrl+Return
is the persistent `actInsertSample_` (window shortcut on the arranger), which
runs the same slot, `ctInsertSample()`, as the menu item, with no click of its
own. Both read `getLastClickTrack()` and `getLastClickOffset()`, and the offset
has exactly two writers: `SMVActualView::updateLastClickVars()` — called by
`mousePressEvent` and `contextMenuEvent`, so any press on the LANE area — and
the `tkAimMenu` test seam, which writes it as that press would. So the shortcut
inserts at the time of the PIXEL under the pointer when the lane area was LAST
PRESSED (`getTimeOf(x)`, unsnapped): not where the pointer is now, not the
locator. By reading, not measured: a right-click on a track HEAD
(`popupTrackMenu`) moves `lastClickTrack_` but not the offset, which stays
where the last lane press left it. Since the snap is in `insertSampleFile_()`,
the one function both paths reach, that offset is snapped too. MEASURED with a
throwaway probe (a real `click-lane`, then `actInsertSample_->trigger()`, which
is what a shortcut activation does): a click asked at 250000 left
`getLastClickOffset()` at 249600 — pixel-quantised and off the grid — and the
clip landed on 240000. Before ANY press both members are UNINITIALISED (the
probe read `0xbebebebebebebebe` under `glibc.malloc.perturb`), so Ctrl+Return
in a fresh arranger read garbage — a separate defect, filed on its own.

*Correction, QBX-324:* every `lastClick*` member of `SMVActualView` that a
reader can reach before a press now has a default member initialiser
(`nullptr`, `-1`, `0`, `false`), which every reader already treats as "no
press yet"; Ctrl+Return in a fresh arranger does nothing. And the keyboard half
IS gated now: `press-arranger-key` (`SStdMixerView::tkPressKey`) delivers
Ctrl+Return / Ctrl+Enter through the shortcut map — a `ShortcutOverride` to the
lane area first, then the enabled window `QAction` bound to the key — and
`insert_sample_key.qxa` drives it. Block 1 (no press, nothing placed, no crash)
runs under the poisoned heap as `qxa.poisoned_heap.insert_sample_key`; block 2
gates QBX-218's snap on the KEY path (a press at 250000, pixel time 249600,
lands on 240000). The slot's own `acceptsClips()` check stays ungated from the
key too: the master lane has no row, so no lane press leaves a system lane as
the last-clicked track (`click-lane trackPath="$master"` is refused, measured).


**"ADD LINK" GOES THROUGH ONE AS WELL (QBX-217), AND IT COST THREE THINGS, NOT
ONE.** `ctAddLink()` built `new SLink( *shared, NULL )` and called
`setParent()`, and skipping the verb skipped everything the verb does:

- **no undo entry.** Measured with a rename in front of the command: one undo
  took back the rename (`assert-track-name FAILED: expected "Marker" but got
  "GrumpyNarwhal"`) and left the link standing. The QBX-209 framing again — not
  "cannot be undone" but "destroys the edit before it";
- **no lane check.** `duplicate-clip` refuses a source that `isLane()` in one
  line; this did not. Handed a LANE link it appended a second placement of a
  whole lane: measured on `59ca0dfa`, aimed at `$master` child 0 — the
  **Conductor** lane, not a clip — `$master,1` became a second placement of
  Conductor where nothing had resolved before, with no undo entry to take it
  back;
- **a leak.** The `SLink` was constructed before `getLastClickTrack()` was
  consulted, so the null-track `return` dropped the only pointer to it. Gone by
  construction: nothing is built until the verb runs.

The verb is `link-clip`, a sibling of `duplicate-clip` in the same file pair
and differing in one bit — one more PLACEMENT of the same object rather than a
copy of its window. `add_link_menu.qxa` proves the sharing the way a user would
see it, by trimming one placement and reading the length off the other.

**A REDO RE-SHARES BECAUSE OF THE FORWARD ACTION, NOT BECAUSE OF THE INVERSE'S
INVERSE**, and the difference matters to anyone reading `SRemoveClipAction`'s
`share` bit. `SActionUndoCommand::redo()` re-applies the stored FORWARD action;
the inverse a class returns on the undo path is applied with
`skipHistory=true`, which `delete`s it immediately. So `remove-clip`'s own
inverse is discarded on the only path that builds it, and the `share` bit is
correctness in depth rather than the thing that makes redo work — which a
sabotage establishing it is NOT GATED is what revealed. The case asserts the
share AFTER the redo (section 1 redoes, section 2 trims), so the behaviour is
covered; the bit is not, and the header says so.

**THE LANE STATE IS REACHABLE BY A SCRIPT AND NOT BY A MOUSE, which is a fact
about the seam above and worth knowing before gating anything through it.**
`STrack::getTopMostSLinkAt()` — the real right-click's hit test — skips child
tracks explicitly ("they have their own lanes; this query is for the track's
own clips"), so `lastClickSLink_` is never a lane link from a click.
`tkAimMenu( track, at, clip )` takes the child index a script names and applies
no such filter. A seam that can put a menu in a state the gesture cannot is a
seam that can gate fiction; here the corruption it exposed was real and worth
fixing, but the severity claim is "reachable through the testkit", not
"reachable by a user".

**NOT GATED: the slot's own `isLane()` check.** The item is greyed through the
same predicate, and `tkTriggerMenu` refuses a disabled action BEFORE the
handler runs — QBX-209's sabotage S4 established exactly this — so from a
script the handler's branch is unreachable once the greying exists. It stays
because this is a production handler whose sibling verb guards the same thing,
and because the greying is a decision about what the user sees rather than a
model guarantee.

**NOT GATED EITHER: proposal 45 D6 on this menu path**, and this one is a
property of the command rather than of the test. "Add link" always places onto
the clicked clip's OWN lane, which carries a clip by construction, so no click
can aim it at a system lane. The VERB can be aimed anywhere, and that refusal
is gated where its siblings are — `master_refuses_clips`, whose header
enumerates the family.

**NOT GATED: the slot's own `acceptsClips()` check, and WHERE the refusal
happens.** With the menu greying in place, `arranger-menu` refuses the trigger
before the slot runs, and with the greying removed `add-sample` refuses the
placement — so a sabotage of the slot check alone changes no observable
outcome. Measured: a sabotage clearing the queued chooser answer inside that
refusal branch left the whole case passing, because the branch is never reached
from a script. It exists for Ctrl+Return, which has no gesture seam; the clip
is safe either way, only the dialog is not. The same measurement is why
`insert_sample_menu.qxa` block 5 claims the answer is ONE-SHOT — one queue, two
triggers, the second places nothing — and does not claim to pin which of the
two refusals fired.

**THE MODAL CHOOSER IS WHY `queue-sample-file` EXISTS.** "Insert sample" is the
one item on this menu whose handler opens a `QFileDialog`, so unlike every
other item it cannot simply be triggered: `exec()` headless is a hang. The verb
queues the path the chooser would have returned, one-shot, and with nothing
queued `isTestCaseMode()` takes the "nothing selected" branch instead of
showing the dialog — the same rule a modal confirmation follows when it cannot
be shown. Before QBX-209 a script that reached this item hung the runner, which
is a second reason the item had no gate.

## `rangeChanged` and the `dragRange` seam (QBX-215)

`SMVActualView::rangeChanged()` fires on every change to the time-range
selection: a create, every step of a drag (so a listener follows it live), the
release and a clear. The transport readout (`main/shell/CONTRACT.md` inv. 68)
is its listener. `SStdMixerView::dragRange(from, to, phase)` drives the real
ruler-band press / move / release; a press inside an existing range moves or
resizes that one, as a hand's would, and grid snapping applies.

**The range keeps its BARS when the tempo changes (QBX-212)**, as a beats clip
does under `set-tempo`. The view keeps the two ends in exact content ticks
(`rangeStartTicks_` / `rangeEndTicks_`), captured where a gesture LEAVES the
range (the release) and where it is loaded, and on `SProject::bpmTempoChanged`
re-derives the frames from THOSE ticks to the nearest frame - never from the
frames the last tempo produced. So an undone tempo edit lands on the original
frames exactly, and a round trip does not drift (at 297 BPM a re-capture from
frames comes back one frame late; `range_keeps_bars.qxa` pins it). The
recorders, the cycle and the MIDI out pump read the range PROPERTIES, so a
stored range is saved to them as well; a range the view made up or the user
cleared is not stored, and a tempo change does not store it. Not converted
mid-drag: a tempo change cannot arrive during one from the UI.

### inv. 68 — A RUBBER BAND ON EMPTY LANE SPACE SELECTS THE CLIPS IT INTERSECTS, AS ONE ROOTED `set-selection` (QBX-229)

**The gesture.** A LEFT press on EMPTY space below the ruler — a composite
lane with no clip under the pointer, a take lane with nothing of its own there,
or the space below the last lane — ARMS a band (`SMVActualView::armBand`). It
becomes a band only once the pointer has travelled more than the release's own
click threshold (`SMV_CLICK_THRESHOLD_PX`, 4 px Manhattan), so a press that does
not travel is still a CLICK and positions the cursor exactly as before; the two
can never both claim one press. A press on a clip, in the ruler (the range
drag) or claimed by an automation lane (its own Shift-marquee) arms nothing.
The press's other effects are untouched: on a lane it still applies the track
click semantics (`applyTrackSelectionClick`) at once, because it cannot know
yet which gesture it is, and the band edits the CLIP list, a separate one. A
double-click below the last lane still adds a track: its leading press arms a
band that never travels.

**The modifiers (author's decision, 2026-11-28).** A plain band REPLACES the
selection with what it banded — nothing banded is an empty selection, so a band
over nothing CLEARS it. A Shift-band TOGGLES each banded clip against the
selection, the Shift-click rule. Ctrl/Cmd is NOT a selection modifier on the
arranger (it stays duplicate-drag on a clip), so a Ctrl-band is a plain band;
only the Shift bit of the PRESS's modifiers is read.

**What is banded — INTERSECTING, not contained**, the piano roll's marquee rule
(`noteRect().intersects()`), and across every row the band's vertical span
touches: a clip is banded when its extent [start, end) intersects the band's
frames [a, b] (`start <= b && end > a`; a clip without a duration extends
forever, as `STrack::getTopMostSLinkAt` treats it) on a row that offers it.
A row offers what a CLICK on it could select, and nothing else
(`SMVActualView::linksInBand`):
- a composite lane, the track's OWN clips — child tracks are lanes and are
  skipped, so a folder's lane bands the folder's own clips and a COLLAPSED
  folder's children, having no rows, are not banded;
- a take lane, the take STACKS that have that take, as their own link (a click
  on a take lane selects the stack, inv. 23);
- an automation lane, or a row naming no link (the master lane), nothing.
A clip on several touched rows is banded once.

**The band never snaps.** Both corners are the UNSNAPPED frame under the pixel
(clamped at 0). The anchor is held in frames and lane-space y, not pixels, so a
drag past the canvas edge that pans the view keeps the far corner where it was.

**The commit is ONE undoable `set-selection`, rooted at the view's own
arrangement (`stimeline::submitFor`), for both flavours** — the Shift toggle is
computed here and submitted as the resulting set. It is not a
`toggle-selection`, deliberately: `SToggleSelectionAction::apply` validates and
toggles against the MASTER whatever its root, so a Shift-band in an arrangement
tab would have toggled the master's clips at the same indices. A band that
would leave the selection as it is submits NOTHING and costs no undo step.

Gate: `arranger_rubber_band.qxa`, through `band-select` —
`SStdMixerView::bandSelect`, which sends the real press / move / release with
the modifiers held and refuses when the press armed no band. Sections: a plain
multi-lane replace; a Shift-band that adds and removes in one, and one that
only removes; one undo per band; an empty band clearing (one step) and an
empty Shift-band pushing none; a click that stays a click; a press on a clip
arming nothing; a corner the beat snap would have moved off a clip; a band
lying wholly on a take lane selecting the stack; and a band and a Shift-band in
an arrangement tab, with the master's selection unchanged. NOT gated: the
drawn rectangle (paint only), the edge pan under a held band (the seam grows
the canvas so the move never reaches the edge), and a band whose vertical span
crosses a collapsed folder (the rule above, stated rather than witnessed).

### inv. 69 — A FADE HANDLE SITS AT THE CLIP'S TRUE EDGE, AND ONE FUNCTION PLACES IT FOR PAINT AND HIT TEST (QBX-147/148)

A clip's fade-in handle belongs at the clip's TRUE start and its fade-out
handle at its TRUE end (each parked clear of the edge band by
`scutFadeHandleX`, inv. 40). When that position is off screen there is NO
handle: it is never pinned to the edge of the view.

**What main did.** `drawFadeHandles` placed both handles against the clip's
VISIBLE rect — the part the track renderer had clamped to the lane — so with
the clip's start scrolled off, the fade-in handle was drawn 8 px inside the
view's left edge (and the fade-out handle inside its right edge when the end
was off), while `fadeHandleAt` placed them against the true edge, off screen.
A handle the user could see and could neither hover nor grab (QBX-148), at a
place that said nothing about the clip (QBX-147). Worse, the hit test read the
fade-in's NEGATIVE x as `scutFadeHandleX`'s `-1` "no room" sentinel and
returned before testing the fade-out, so a clip whose start was scrolled off
had NO grabbable handle at all — its correctly drawn fade-out included. The
sentinel is now `SCUT_FADE_NO_ROOM` (`INT_MIN`). And even fully on screen the
two disagreed by a pixel for a parked handle: the painter's rect starts at the
track renderer's `(int)startX + 1`, the hit test's at `getXPosOfOffset(start)`.

**The rule.** `scutFadeHandleBoxes` is THE position function. It takes the
clip's content rect UNCLIPPED (`SRenderContext::clipRect`, set by the lane
renderer) and the visible rect, finds each fade's end by walking the context's
own pixel→time map over the WHOLE clip (a binary search, so a clip reaching
far off screen costs a few dozen calls), parks it, and keeps a box only if it
reaches the visible rect. The unclipped rect itself comes from ONE mapping,
`STrackRendererInline::clipContentRect`, which `draw()` places every clip with
and `SMVActualView::fadeHandleBoxes` calls for the hit test, `fadeHandleAt`,
the hover cursor and `grabPointFor`'s `fadein`/`fadeout` grab. Nothing in the
arranger derives a fade handle's x from `getXPosOfOffset`.

The outline is stroked INSIDE the box (`drawRect(box.adjusted(0,0,-1,-1))`):
QPainter strokes a QRect one pixel past its right and bottom edges, a column
and row `box.contains()` never answered for.

**Gate.** `assert-fade-handles` paints with the paint probe armed (the boxes
`drawFadeHandles` actually FILLED) and sweeps every lane pixel through the
real hover and the real press hit test, reporting where each handle is drawn,
hovered and pressed, where the drawn box sits against the clip's true edges,
and the pixels on which the three disagree. Cases: `fade_handles_scrolled_start`,
`fade_handles_scrolled_end`, `fade_handles_agree`.

**Open (QBX-148, needs a decision).** Two overlapping clips on a SHORT lane:
the later clip's fade-in handle is drawn over the earlier clip's tag chip and
hovers as "Fade in", but D15's tag-first PRESS lands on the earlier clip
(measured at trackHeight 24: 90 lane pixels where hover and press disagree;
at 18 the press never reaches the handle). Ranking a visible fade handle above
an occluded chip is a change to D15, so it is not made here.

**Correction 2026-12-07 (QBX-394): decided and closed.** The author's
decision (convention `visible-fade-handle-beats-hidden-tag-chip`): what is
drawn is what is grabbed. `SMVActualView::pressClipAt` — the one place a
press picks its clip — still asks `tagHitTestAt` first, but when the chip it
matched is COVERED at that pixel and the clip covering it shows a fade handle
there (`fadeHandleAt`, i.e. these same `fadeHandleBoxes`), the press goes to
that clip and arms its handle. "Covered" is the paint order's own answer, not
a new rule: the clip that paints last at the pointer's time is
`STrack::getTopMostSLinkAt`, the maximum of `STrack::paintsBefore` — the one
comparator the paint loop now sorts by, factored out of it for this (the
painter has no per-pixel "who is on top" function; this is its draw order
asked at the pointer's time). It is also the clip the hover asks, which is why
hover and press now agree. A chip that is itself visible keeps D15's priority,
and a covered chip still grabs wherever the clip above it shows no handle.
Measured after: `in.mismatch=0` at trackHeight 24 and 18, with the handle's
`in.press=28..36` at both. Gate: `fade_handle_over_hidden_tag` (inv. 32 has
the D15 side).

**NOT gated:** the outline inside the box (the probe reads the FILLED box, not
the stroke), the warp-marker strip a press tests first, and take lanes (a
take column's `drawTake` draws no fade handles).

### inv. 70 — THE MONITOR SPEAKER SHOWS THE MODE AND IS LIT BY THE LIVE LANE'S OWN ANSWER (QBX-143)

**What it is.** A small speaker after the track-name field of every arranger
track head (`SMonitorSpeaker`, REAPER style), in ONE box with the name
(`qNameBox_`), so wherever `placeLabel()` puts the name the speaker rides with
it and hides with it, never clipped (`monShown=`). It shows two things and
keeps them apart:

- the **MODE** is the glyph: a speaker with an "A" (Auto), with sound waves
  (On), struck through (Off) — every mode visible at rest;
- **LIT** is the face: the `Kind::Monitor` engaged colour of the head's ONE
  colour table (`sstatebutton.h`, QBX-354) while the track's input is
  audible right now, the released face otherwise. It is the button's CHECKED
  state, so `ink=` and `assert-button-contrast` read it like any head button;
  the glyph is painted in the letter colour read back off the button's own
  sheet (`SStateButton::painted`), so it is held to the same 4.5:1.

**LIT IS ASKED, NEVER WORKED OUT.** The head reads
`SLiveMonitor::isInputMonitored()` — the pump is running and the PUBLISHED
closure monitors the track's input (`SLiveClosure::monitorsInput`: its audio
input is one the plan attaches, the very test `SLivePlanBuilder::build` makes,
or it is the armed end of a MIDI feed). That closure is where
`{armed && monitorEffective}`, the `mixer/monitorArming` option and every skip
(no input, no instrument) were already applied; a head that re-derived the
rule from `isArmedForRecording()` and `monitorEffective()` would light an
armed lane with no input, and stay dark on an unarmed On lane under `any`.
The head re-reads on `SLiveMonitor::monitoredInputsChanged()`, which the
monitor raises at the END of any public step that moved the set (a
`HeardScope` at each entry point: refresh, the transport edges, a project
switch, a render's suspension, the disarm tail, the demand tick) and only when
it moved. That sender outlives the project, so the connection is an outliving
one, cut with the track (QBX-300). The glyph follows `trackInputChanged`,
which `setMonitorMode` emits, undo included.

**AUTO ON PLAY, AMENDED BY QBX-431** (2026-12-14, shell inv. 100). The
QBX-143 decision "Auto on an armed track lights while stopped or recording and
goes dark on plain Play" is the AUDIO-input rule: a MIDI-input lane on Auto is
live in every state, so its speaker stays lit on Play. Nothing here changed to
say so -- the face reads the closure, and `monitorEffective()` is what moved.
The Auto row's tooltip states both rules. Gates: `track_head_monitor_lit` B
(the MIDI lane, lit on Play), `live_midi_on_top` C (an audio-input lane,
dark on Play).

**DEFAULT (QBX-141, the author's decisions of 2026-12-12).** A lane nobody
set by hand has the mode Default, which follows the user's default monitoring
option (track inv. 50, shell inv. 99). The glyph shows it DISTINCTLY and shows
what it RESOLVES to: the mark of the resolved mode (the "A", the waves or the
cross) with a bar under it. The head resolves with `SLiveMonitor::
defaultMonitorMode()`, the shell's one reader of the option, and hands the
speaker both modes (`setMode( set, resolved )`); `describeHead()` APPENDS
`|monRes=` after `monShown=`, the resolved mode read off the widget, and
`monitor=` says `default`. The option changes no track, so `trackInputChanged`
does not fire for it: the head also listens to `SApplication::
liveLanesMayHaveChanged()` (an outliving sender, cut with the track like the
monitor's), which SApplication raises for the key. The tooltip and the arm
tooltip say "Default" and what Options sets it to. The Monitor menu LEADS with
a "Default (Options: X)" row, X the option's word now (Auto, On, Off), from
the same one builder; choosing it hands the lane back to the option.

**The gestures.** A LEFT click asks for the NEXT mode, Default → On → Off →
Auto → Default since QBX-141 (Auto → On → Off → Auto before it: a new lane's
first click still asks for On),
through `setMonitorMode_` — `set-monitor-mode` over the head's toggle targets
(the selection when the lane is in it), one undo step. A click never flips
LIT (`nextCheckState()` is a no-op): whether the new mode makes the input
audible is the live lane's to say. A RIGHT click opens the Monitor menu, built
by `fillMonitorMenu_` — the ONE builder the arm button's right-click menu uses
for its "Monitor" submenu. Never a second copy of the rows: a label, tooltip or
check that drifted between the two would show the user two different menus for
one setting.

**No speaker and no R on a system lane** (master, sends, conductor) —
amended by QBX-396, the author's convention
`no-refuse-only-controls-on-system-lanes`: the head draws no control that can
only be refused. `set-monitor-mode` is refused there for every mode and
`arm-track` likewise (proposal 45 D6), so the lane has no mode to show and
nothing to arm. `qMon_` is null (`monitor=none`), and R is built but hidden at
every density, so `btns=` never lists it — its colours stay in `ink=`, as
every hidden button's do. Before QBX-396 R was drawn there and its press put
"Can't arm the master lane." on the status bar (QBX-176).

**ONE PREDICATE decides both, and it is the verbs' own.** The head asks
`splacements::refusesSystemLaneVerbs()` — the very test
`refuseSystemLane()` makes before refusing `arm-track` and
`set-monitor-mode` — once, into `liveInputRefused_`, and reads that one member
for the speaker AND for R; never a list of lane kinds of its own, which would
agree today and drift the day a system role is added. The mixer strip asks
the same function for its R (mixerui inv. 63). Hiding R only closes its slot:
the column-fit counts in `applyDensity()` still count it, so a system lane
changes density, name spot and the I/A pair at exactly the heights an
ordinary lane does. `track-head-toggle control="arm"` is refused on a system
lane — there is no button to press.

**No S on the master or the conductor — and S STAYS on a send** (QBX-398,
amending this invariant; the author's convention
`solo-on-sends-hidden-on-master-conductor`). Solo has no meaning on the master
(the sum every solo is heard through) or the conductor (no audio), and
`set-track-solo` refuses both; soloing an FX return is a normal mixing move,
so a send keeps S. S therefore asks a NARROWER predicate than R:
`splacements::refusesSolo()`, the solo verb's own test, asked once into
`soloRefused_` and read at every density (Full, Compact and Tiny) and by
`track-head-toggle control="solo"`, which is refused where S is hidden. Never
`refusesSystemLaneVerbs()` — that is true on a send — and never a list of
roles. As with R, S is built but hidden, so `ink=` keeps it, and the
column-fit counts still count it, so nothing else in the head moves. Gate:
`track_head_solo_system_lanes.qxa` (S on an audio track and a send, none on
the master and the conductor, at three densities, fresh and in the arranger;
the press refused without reaching the verb; the same in the mixer strips).

Gates (QBX-141: `monitor_default_option.qxa` -- `monRes=` following the
option for a Default lane and not for explicit ones, through the arranger's
own head; the four-step cycle; the Default row's label following the option;
`monitor_default_live.qxa` -- lit following the option while armed and
playing): `track_head_monitor_speaker.qxa` (the three modes at every density, the
click cycle one undo step per click, the right-click menu `sameAs` the arm
menu's, a pick as one undo step, the selection broadcast, no speaker on the
master, conductor and a send, contrast), `track_head_arm_system_lanes.qxa`
(QBX-396: no R on the master, conductor and a send at Full and Compact, fresh
and in the arranger, R on an audio and an instrument track, the press refused;
the same in the mixer strips; sabotaged with a private role list that misses
one kind, it fails) and `track_head_monitor_lit.qxa`
(Auto/On/Off armed and unarmed across stop, play and record, an armed lane
with no input, an unarmed On lane under `mixer/monitorArming=any` — each read
off the ARRANGER's own head, `live="1"`, and held against `assert-input-meter`
`live=`); `statebutton_ink_test` covers the Monitor colours. NOT gated: the
glyph's pixels (hand check; `assert-track-head grabPng=` paints it), and a
private menu copy that is VERBATIM — it is behaviourally identical and only
review can see it; `sameAs` catches it from the first drift.

### inv. 71 — NO FOLLOW FLIP WHILE A MOUSE GESTURE IS HELD IN THE ARRANGER OR AN EDITOR; ONE CATCH-UP FLIP ON RELEASE (QBX-142)

The author's rule (2026-12-12, convention `no-autoscroll-during-drag`):
while ANY mouse drag is active in the arranger or an editor, follow-the-
playhead does not page-flip; on release, if the playhead has left the visible
span, the page flips ONCE to catch up, by the ordinary flip rule (inv. 26a:
cursor to 10 % of the span). A cursor still inside the view at release stays
where it is, even past the 80 % edge — the next advance pages it by the
ordinary rule.

**ONE SEAM: `SGestureWatch` (`app/shell/sgesturewatch.h`).** An event filter
on the application. A LEFT press or double click on a widget inside a SCOPE
begins a gesture; the release that lets go of the left button ends it,
wherever it lands; a hover move with the left button up also ends it (the
backstop for a release a popup swallowed, which QBX-237 kept on the canvas).
A scope is a widget tree a view registered with `SGestureWatch::markScope()`:
`SStdMixerView` (canvas, ruler band, track heads, automation lanes, its scroll
bars) and `SEventEditorDock` (piano roll, velocity and CC lanes, its ruler).
`sfollow::State::interacting` is `SGestureWatch::active() || dndOver_` and
nothing else. **Why one seam and not a flag per gesture:** a flag set in each
press handler has to be remembered by every gesture written later, and a
gesture in the event editor happens in a widget the arranger's canvas never
sees — yet a LINKED editor scrolls with the arranger (`linkEventEditorAxis`),
so an arranger flip moves the notes under the pointer. Before QBX-142 the
canvas had its own `pointerGesture_` for exactly that reason, and a note drag
did not hold the arranger back. That member is gone: one flag answering for
both would be two seams again.

**The catch-up is owed, not inferred.** `sfollow::decide` still reports, while
a gesture refuses (`Why::Interacting`), whether the flip it refused WOULD have
happened (`Decision::deferred`); the view keeps that in `followDeferred_`. Any
tick decided with no gesture under way clears it (the ordinary rule has
applied itself), so a flip is never owed twice. When the gesture ends the view
asks `sfollow::catchUp()` — `decide()` with the gesture gone, but a forward
page (`PagedForward`) becomes `Visible`, and an off-screen cursor pages as
`CaughtUp`. Only a gesture that deferred a flip triggers one: a click on a
clip with the transport STOPPED and the playhead scrolled out of view does
not drag the view to the resting cursor. Option off, a resting root, a hold
(a drag past the canvas edge arms one, inv. 26) and an unsized view refuse a
catch-up exactly as they refuse a flip.

**The end is QUEUED.** `SGestureWatch::gestureEnded` is emitted through the
event queue, and the end of a drag-and-drop queues `catchUpAfterGesture` the
same way: an event filter runs BEFORE the releasing widget's handler, and a
catch-up that ran there would scroll the view under a release that is still
being turned into a time — the note, the range end, the clip would land where
the pointer points after the flip. A catch-up that finds a new gesture already
under way keeps the flip owed. The connection is an outliving one, cut with
the model (QBX-301): the catch-up reads `localPlayhead()`.

`describeFollow()` (`assert-follow`) reports `gesture=|began=|ended=` (the
watch), `dnd=`, `deferred=`, `flips=` (times following moved the view) and
`last=` (`sfollow::whyName`).

Gates: `followplayhead_test` (deferred under a gesture and not under a
refusal that outranks it; `catchUp` off screen either side, in view at 90 %
against the control that `decide` pages it, and each other refusal) and
`follow_playhead_gesture_catchup.qxa` — TWO gesture kinds through the one
seam: a ruler RANGE DRAG in the arranger (held past the 80 % edge: no flip,
released in view: no flip, next tick pages; held while the cursor leaves the
view over several ticks: no flip, released: exactly one flip, `caught-up`) and
a NOTE DRAG in the linked MIDI editor (held while the cursor leaves: the
arranger stays at scrollX 0; released: one catch-up flip AND the note lands at
the tick it was released on). Section A is the no-gesture control (mid-span
stays, 80 % pages forward, off screen pages into view).
`follow_playhead_conditions.qxa` B still holds a range drag through the seam.
NOT gated: the other press-drags (clip move/resize/slip, fade handles, the
rubber band, automation, track-head controls, the editor's marquee, velocity
and CC lanes) — they reach the watch the same way, a left press in a scope,
and are named here, not driven; the hover-move backstop; the drag-and-drop
catch-up (no verb holds a drop over the canvas, inv. 26a). Hand check: in a
playing project, hold a clip drag past the page edge, then let go.
