// QBX-498 (plan 61 M0): THE PINNED BASELINE of the live-lane interleaving
// sweep (live_sweep.cc). One line per cell: its id and its measured
// signature, asserted exactly by `playback_test --sweep`. A change to a live
// transition that moves a cell updates the line here, in its own PR, and says
// why (playback inv. 37). Regenerate the lines with
// `playback_test --sweep all --print`.
//
// Signature: P1 = calls by a party that owned the processor neither before
// nor after its step; P2 = staying-track absent frames outside the pump
// class (a block the ring had nothing for; a GATE REFUSAL is never pump
// class) / staying fade frames / staying chain resets; P3 = sample steps
// above 0.01 outside the pump class; P4 = hard material jumps between stable
// runs + frames over the tag's range + frames in a stable run at an offset no
// published shape gives; lock = wakes that blocked on a lock; to = wait
// timeouts or hangs. A pass reads "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0".
//
// The tap is what the RT outputs: the ring through twlive::mixStream, summed
// onto a MODEL frozen lane (live_sweep.cc RootModel: epochs, the page hold,
// the disarm cut, retakes, the engine's seam crossfade and restartFadeIn,
// an ideal page copy served kRefreezeLag frames after its bump), with the
// monitor's protocol modelled (holds, cuts, bumps, flux, finishDisarm).
//
// Measured on main 45d6a6b8 (round 2, RT model): 134 cells, 53 pass, 81
// fail, 0 unreached; P1=0 in every cell. Families (verdicts in the PR):
//  D1 WITHDRAWN - a light arrival's step was the model's: the RT arm seam
//     (flux, the engine's crossfade, restartFadeIn) crossfades it;
//  D2 product: after a seek or a wrap a track with an alignment delay plays
//     alignDelay - 1 block (+ an effect's 1000) frames of misplaced material,
//     then jumps (pump.steady.seek; every seek/wrap cell);
//  D3 WITHDRAWN (QBX-513) - a seek that cancels a join mid-block (and the
//     forced timeout) left the staying latent chain silent 1000 frames,
//     then a step (rechased.cancelled.*; masked by R1 in
//     arriving.cancelled.*): the fixture's plans carried no ownLatency, so
//     the pump's pre-roll left the effect's latency out (below);
//  D4 product: a lag change on a track under a running tail is a hard jump;
//  D5 product: a lag-shrink seam is a hard jump (inv. 36, known);
//  D6 product (by code reading; length = the re-freeze): an arrival or a
//     second disarm while a tail is in flight finishes the hand-back first -
//     the departing member is cut hard from the ring and absent until its
//     re-summed page lands (departing.*.arm, departing.*.disarm,
//     released.steady.arm);
//  D7 product: an alignment change after a take-back or on a reopened
//     re-chase plays misplaced material;
//  D8 product (moved by #596): arriving.complete.disarm - the departing
//     track's tail had a 2401-frame hole at the hand-off. FIXED by QBX-511
//     (the disarm's adoption moved the job worker's alignment ring; it
//     copies it now): the cell passes;
//  R1 product (by code reading; length = the re-freeze): a shape-only
//     republish (refresh()'s fast path, the seek handler) gated on the
//     root's epoch inside an arm's re-freeze window refuses whole entries -
//     the whole live lane, staying members included, is silent until the
//     arm's page lands (arriving.posted/inblock.{lag,align}*,
//     arriving.cancelled.*). FIXED by QBX-521 (confirmed in the product,
//     live_republish_in_arm_window; shell inv. 97 item 3 (g) as amended):
//     such a republish carries the arm window's members as its flux. Re-pinned:
//     the eight posted/inblock.{laggrow,lagshrink,aligngrow,alignshrink} cells
//     pass; arriving.cancelled.* and arriving.inblock.seek now show what R1
//     masked - D3's P2=1000 P3=1 and D2's misplaced material (P4 +120, the
//     ring's fade no longer gated); arriving.inblock.wrap P4 5802 -> 5682.
//     134 cells, 61 pass, 73 fail, 0 unreached;
//  U1 unknown: a tail context's unannounced wrap (the product anticipates a
//     cycle wrap, QBX-487) - released.steady.wrap's departing step;
//  QBX-509 product: pump.steady.seekaligngrow.
//  QBX-501 (plan 61 M3, the take-over, A6 (ii); playback inv. 29 as
//     amended): a kept adoption after a seek that cancelled a join mid-block
//     no longer releases the cancelled member's tracks to the pump (which
//     chased them there, the whole lane silent, and played the stale run's
//     material at the release); the new member takes them over and the
//     worker chases them. Re-pinned, P4 -> 0 (the pump class misses gone,
//     O9 pump=0): arriving.cancelled.{arm,laggrow,lagshrink},
//     rechased.cancelled.{arm,laggrow,lagshrink,shrinkgrow}. D3's P2=1000
//     P3=1 stays, so the counts do not move: 134 cells, 62 pass, 72 fail.
//     New, held and not pinned (P6): in every arriving/rechased .arm cell
//     the arm's track is chased by the join worker, never by the pump.
//  QBX-503 (plan 61 M4b, A5; playback inv. 36 (b) as amended): A SHRINK'S
//     SKIPPED RANGE KEEPS ITS MATERIAL. rechased.complete.shrinkgrow's
//     grow replayed the 2400 frames the shrink had skipped from history
//     ring indices never written (zeros: the job was younger than the 1 s
//     history; older, the material of one ring length earlier): the heavy
//     track's 2400 extra absent frames (miss 12521, against 10121 in
//     rechased.complete.lagshrink) and the two steps into and out of that
//     hole, P3=2. The worker now brings the generator through the range
//     with its output written into the history. Re-pinned, P3 -> 0; its
//     P4=1 is the shrink's own seam (D5), as in .lagshrink. No other cell
//     moved: 134 cells, 62 pass, 72 fail.
//  QBX-538 (plan 61 §3.7; playback inv. 34 (5) as amended): A SEEK BACK BY
//     LESS THAN THE LEAD PLUS A BLOCK. New event `seekback` (pump,
//     departing): back by 437 frames in the product's order (the request
//     with the target and its ticket, then the jump, which adopts the seek
//     run). In these cells a gap in front of queued future entries counts
//     in P2 (it is not the pump's lateness). Measured on main bcd8bb10 (no
//     seek run): departing.{posted,inblock,complete}.seekback left every
//     track 437 frames silent in front of the old run's queue (and the held
//     check fails: the RT met the future); pump.steady.seekback was seen by
//     the distance test (the sweep stamps the target, not target + one
//     callback) and paid the seek's re-chase, P4=5802 (D2). With the seek
//     run all four pass. No other cell moved: 138 cells, 66 pass, 72 fail.
//  QBX-543 (plan 61 §3.7 case 2, §7 sweep-model-limits): A SWEEP-MODEL
//     LIMIT, no cell moved. departing.{posted,inblock,complete}.wrap and
//     takenback.steady.wrap meet the old run's queued future entries for
//     9 pulls at the wrap: the heavy departing member's tail restart (4 s
//     pre-roll at 20x) on the pump, before the run switch - pump class, so
//     P2 does not count it (pump.steady.wrap starves instead, futurePulls 0).
//     In the product a wrap takes no seek ticket and is gapless for every
//     live track with a cheap chase, tail or take-back
//     (live_handback_wrap_staying); a chase longer than the pump's slack is
//     the accepted not-ready-in-time case, with or without a tail.
//  QBX-541 (playback invs. 29 and 22): TWO NEW CONTEXTS, one cell each, no
//     other cell moved. `full.steady.arm`: a join job that has accepted
//     kMaxMembers (16) hand-ins - an anchor slow enough to keep it running
//     and 15 light arrivals, each claimed before the next, then handed back
//     - meets one more arrival (kid's arm), which the pump chases (full()).
//     `frozen.steady.disarm`: heavy plays a frozen input (an unarmed
//     child's pages, no note of its own) and departs; the tail reads it,
//     and its reads past the last frozen page are silence in its record and
//     counted on the tail (frozenMisses()). Both pass; each holds its own
//     check beside the pin. 140 cells, 68 pass, 72 fail.
//  QBX-546 (playback inv. 29, plan 61 O1/O2; NC-29.7): ONE NEW CELL, no
//     other cell moved. `arriving.cancelled.tooutput`: heavy's pass-through
//     EFFECT (a processor of the arriving member) moved onto the output
//     track by a kept republish while the seek-cancelled member's worker is
//     still inside its last block, the pump rendering four blocks meanwhile.
//     Measured on main 7299c476 (the fix reverted): P1=4 (the pump renders
//     the effect on the output track, then the worker at its old position;
//     the pump's ownerPredicateConflicts() 5). Now the plan's adoption WAITS
//     for the worker (joinAdoptWaits()), its kept reposition with it: P1=0,
//     conflicts=0 - pinned at D3's P2=1000 P3=1, as every arriving.cancelled
//     cell (D3 has no ticket, so the cell is not a passing pin). Sabotaged
//     (the wait removed): P1=4, this cell alone. 141 cells, 68 pass, 73
//     fail.
//  QBX-513 (playback inv. 24; plan 61 s7 sweep-fixture-limits): D3
//     WITHDRAWN - a FIXTURE ARTEFACT. Rig::build() sets insertLin and
//     alignDelay by hand and never runs computeLatency(), so lat's
//     ownLatency was 0 and the pump's pre-roll need (own + alignDelay)
//     left LatFx's 1000 frames out: silent at every reposition, then the
//     step in. Where heavy's slow chase is on the pump the hole fell in a
//     pump-class block (excused); in the cancelled and forced-timeout
//     cells heavy is off the pump, the block came in time and counted.
//     The product sets ownLatency (SLivePlanBuilder -> computeLatency())
//     and pre-rolls the staying chain at a cancelling seek: qxa
//     live_join_cancelled_staying_latent, main d86966d8, 3 of 3, no hole.
//     The fixture now sets lat's ownLatency (1000, as computeLatency()
//     gives). Re-pinned, 25 cells, P2 1000 -> 0 and P3 1 -> 0 (3 -> 1 in
//     released.steady.wrap), P4 unchanged: arriving.cancelled.{arm,
//     disarm,laggrow,lagshrink,aligngrow,alignshrink,seek,wrap,tooutput},
//     arriving.inblock.{seek,wrap}, rechased.cancelled.{arm,disarm,
//     laggrow,lagshrink,aligngrow,alignshrink,seek,wrap,shrinkgrow},
//     rechased.inblock.{seek,wrap}, departing.inblock.{seek,wrap}.timeout,
//     released.steady.wrap. Twelve of them now pass (the P4=0 ones). No
//     other cell moved. Sabotaged (decidePreRoll()'s need without
//     ownLatency): the 25 cells measure their old D3 signature, no other
//     cell moves - before this fix the sweep was blind to that term.
//     The term dropped only while a track is not the pump's (a masked
//     member, a tail's): the 14 arriving, timeout and released cells of
//     them (a re-chase's insert override leaves its track the pump's).
//     141 cells, 80 pass, 61 fail.
    { "pump.steady.arm", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "pump.steady.disarm", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "pump.steady.laggrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "pump.steady.lagshrink", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "pump.steady.aligngrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "pump.steady.alignshrink", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "pump.steady.seek", "P1=0 P2=0/0/0 P3=0 P4=3754 lock=0 to=0" },
    { "pump.steady.wrap", "P1=0 P2=0/0/0 P3=0 P4=3754 lock=0 to=0" },
    { "pump.steady.seekaligngrow", "P1=0 P2=0/0/0 P3=0 P4=8555 lock=0 to=0" },
    { "pump.steady.seekback", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.posted.arm", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.inblock.arm", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.complete.arm", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.reopened.arm", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.cancelled.arm", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.posted.disarm", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.inblock.disarm", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.complete.disarm", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },   // D8 fixed (QBX-511)
    { "arriving.reopened.disarm", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.cancelled.disarm", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.posted.laggrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.inblock.laggrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.complete.laggrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.reopened.laggrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.cancelled.laggrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.posted.lagshrink", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.inblock.lagshrink", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.complete.lagshrink", "P1=0 P2=0/0/0 P3=0 P4=1 lock=0 to=0" },
    { "arriving.reopened.lagshrink", "P1=0 P2=0/0/0 P3=0 P4=1 lock=0 to=0" },
    { "arriving.cancelled.lagshrink", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.posted.aligngrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.inblock.aligngrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.complete.aligngrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.reopened.aligngrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.cancelled.aligngrow", "P1=0 P2=0/0/0 P3=0 P4=8434 lock=0 to=0" },
    { "arriving.posted.alignshrink", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.inblock.alignshrink", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.complete.alignshrink", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.reopened.alignshrink", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.cancelled.alignshrink", "P1=0 P2=0/0/0 P3=0 P4=3401 lock=0 to=0" },
    { "arriving.posted.seek", "P1=0 P2=0/0/0 P3=0 P4=5802 lock=0 to=0" },
    { "arriving.inblock.seek", "P1=0 P2=0/0/0 P3=0 P4=5682 lock=0 to=0" },
    { "arriving.complete.seek", "P1=0 P2=0/0/0 P3=0 P4=3754 lock=0 to=0" },
    { "arriving.reopened.seek", "P1=0 P2=0/0/0 P3=0 P4=3754 lock=0 to=0" },
    { "arriving.cancelled.seek", "P1=0 P2=0/0/0 P3=0 P4=5682 lock=0 to=0" },
    { "arriving.posted.wrap", "P1=0 P2=0/0/0 P3=0 P4=5802 lock=0 to=0" },
    { "arriving.inblock.wrap", "P1=0 P2=0/0/0 P3=0 P4=5682 lock=0 to=0" },
    { "arriving.complete.wrap", "P1=0 P2=0/0/0 P3=0 P4=3754 lock=0 to=0" },
    { "arriving.reopened.wrap", "P1=0 P2=0/0/0 P3=0 P4=3754 lock=0 to=0" },
    { "arriving.cancelled.wrap", "P1=0 P2=0/0/0 P3=0 P4=5682 lock=0 to=0" },
    { "arriving.cancelled.tooutput", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },   // QBX-546: P1=4 on main; QBX-513: D3 withdrawn
    { "rechased.posted.arm", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.inblock.arm", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.complete.arm", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.reopened.arm", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.cancelled.arm", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.posted.disarm", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.inblock.disarm", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.complete.disarm", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.reopened.disarm", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.cancelled.disarm", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.posted.laggrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.inblock.laggrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.complete.laggrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.reopened.laggrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.cancelled.laggrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.posted.lagshrink", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.inblock.lagshrink", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.complete.lagshrink", "P1=0 P2=0/0/0 P3=0 P4=1 lock=0 to=0" },
    { "rechased.reopened.lagshrink", "P1=0 P2=0/0/0 P3=0 P4=1 lock=0 to=0" },
    { "rechased.cancelled.lagshrink", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.posted.aligngrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.inblock.aligngrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.complete.aligngrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.reopened.aligngrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.cancelled.aligngrow", "P1=0 P2=0/0/0 P3=0 P4=9458 lock=0 to=0" },
    { "rechased.posted.alignshrink", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.inblock.alignshrink", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.complete.alignshrink", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.reopened.alignshrink", "P1=0 P2=0/0/0 P3=0 P4=1929 lock=0 to=0" },
    { "rechased.cancelled.alignshrink", "P1=0 P2=0/0/0 P3=0 P4=3401 lock=0 to=0" },
    { "rechased.posted.seek", "P1=0 P2=0/0/0 P3=1 P4=5682 lock=0 to=0" },
    { "rechased.inblock.seek", "P1=0 P2=0/0/0 P3=0 P4=5802 lock=0 to=0" },
    { "rechased.complete.seek", "P1=0 P2=0/0/0 P3=0 P4=3634 lock=0 to=0" },
    { "rechased.reopened.seek", "P1=0 P2=0/0/0 P3=0 P4=3634 lock=0 to=0" },
    { "rechased.cancelled.seek", "P1=0 P2=0/0/0 P3=0 P4=5802 lock=0 to=0" },
    { "rechased.posted.wrap", "P1=0 P2=0/0/0 P3=0 P4=5802 lock=0 to=0" },
    { "rechased.inblock.wrap", "P1=0 P2=0/0/0 P3=0 P4=5802 lock=0 to=0" },
    { "rechased.complete.wrap", "P1=0 P2=0/0/0 P3=0 P4=3754 lock=0 to=0" },
    { "rechased.reopened.wrap", "P1=0 P2=0/0/0 P3=0 P4=3754 lock=0 to=0" },
    { "rechased.cancelled.wrap", "P1=0 P2=0/0/0 P3=0 P4=5802 lock=0 to=0" },
    { "rechased.posted.shrinkgrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.inblock.shrinkgrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.complete.shrinkgrow", "P1=0 P2=0/0/0 P3=0 P4=1 lock=0 to=0" },   // QBX-503
    { "rechased.reopened.shrinkgrow", "P1=0 P2=0/0/0 P3=0 P4=1 lock=0 to=0" },
    { "rechased.cancelled.shrinkgrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "departing.posted.arm", "P1=0 P2=0/0/0 P3=1 P4=0 lock=0 to=0" },
    { "departing.inblock.arm", "P1=0 P2=0/0/0 P3=1 P4=0 lock=0 to=0" },
    { "departing.complete.arm", "P1=0 P2=0/0/0 P3=1 P4=0 lock=0 to=0" },
    { "departing.posted.disarm", "P1=0 P2=0/0/0 P3=1 P4=0 lock=0 to=0" },
    { "departing.inblock.disarm", "P1=0 P2=0/0/0 P3=2 P4=0 lock=0 to=0" },
    { "departing.complete.disarm", "P1=0 P2=0/0/0 P3=1 P4=0 lock=0 to=0" },
    { "departing.posted.laggrow", "P1=0 P2=0/0/0 P3=0 P4=1 lock=0 to=0" },
    { "departing.inblock.laggrow", "P1=0 P2=0/0/0 P3=0 P4=1 lock=0 to=0" },
    { "departing.complete.laggrow", "P1=0 P2=0/0/0 P3=0 P4=1 lock=0 to=0" },
    { "departing.posted.lagshrink", "P1=0 P2=0/0/0 P3=0 P4=1 lock=0 to=0" },
    { "departing.inblock.lagshrink", "P1=0 P2=0/0/0 P3=0 P4=1 lock=0 to=0" },
    { "departing.complete.lagshrink", "P1=0 P2=0/0/0 P3=0 P4=1 lock=0 to=0" },
    { "departing.posted.aligngrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "departing.inblock.aligngrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "departing.complete.aligngrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "departing.posted.alignshrink", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "departing.inblock.alignshrink", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "departing.complete.alignshrink", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "departing.posted.seek", "P1=0 P2=0/0/0 P3=0 P4=3401 lock=0 to=0" },
    { "departing.inblock.seek", "P1=0 P2=0/0/0 P3=0 P4=3401 lock=0 to=0" },
    { "departing.inblock.seek.timeout", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "departing.complete.seek", "P1=0 P2=0/0/0 P3=0 P4=3401 lock=0 to=0" },
    { "departing.posted.wrap", "P1=0 P2=0/0/0 P3=0 P4=3401 lock=0 to=0" },   // QBX-543: sweep-model limit (future pulls, pump class)
    { "departing.inblock.wrap", "P1=0 P2=0/0/0 P3=0 P4=3401 lock=0 to=0" },   // QBX-543: sweep-model limit (future pulls, pump class)
    { "departing.inblock.wrap.timeout", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "departing.complete.wrap", "P1=0 P2=0/0/0 P3=0 P4=3401 lock=0 to=0" },   // QBX-543: sweep-model limit (future pulls, pump class)
    { "departing.posted.seekback", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "departing.inblock.seekback", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "departing.complete.seekback", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "released.steady.arm", "P1=0 P2=0/0/0 P3=1 P4=0 lock=0 to=0" },
    { "released.steady.laggrow", "P1=0 P2=0/0/0 P3=0 P4=1 lock=0 to=0" },
    { "released.steady.lagshrink", "P1=0 P2=0/0/0 P3=0 P4=1 lock=0 to=0" },
    { "released.steady.aligngrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "released.steady.alignshrink", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "released.steady.seek", "P1=0 P2=0/0/0 P3=0 P4=3401 lock=0 to=0" },
    { "released.steady.wrap", "P1=0 P2=0/0/0 P3=1 P4=3401 lock=0 to=0" },
    { "takenback.steady.arm", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "takenback.steady.laggrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "takenback.steady.lagshrink", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "takenback.steady.aligngrow", "P1=0 P2=0/0/0 P3=2 P4=7081 lock=0 to=0" },
    { "takenback.steady.alignshrink", "P1=0 P2=0/0/0 P3=0 P4=881 lock=0 to=0" },
    { "takenback.steady.seek", "P1=0 P2=0/0/0 P3=0 P4=3401 lock=0 to=0" },
    { "takenback.steady.wrap", "P1=0 P2=0/0/0 P3=0 P4=3401 lock=0 to=0" },   // QBX-543: sweep-model limit (future pulls, pump class)
    { "full.steady.arm", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "frozen.steady.disarm", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
