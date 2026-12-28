// QBX-498 (plan 61 M0): THE PINNED BASELINE of the live-lane interleaving
// sweep (live_sweep.cc). One line per cell: its id and its measured
// signature, asserted exactly by `playback_test --sweep`. A change to a live
// transition that moves a cell updates the line here, in its own PR, and says
// why (playback inv. 37). Regenerate the lines with
// `playback_test --sweep all --print`.
//
// Signature: P1 = calls by a party that owned the processor neither before
// nor after its step; P2 = staying-track absent frames outside the pump
// class / staying fade frames / staying chain resets; P3 = sample steps
// above 0.01 outside the pump class; P4 = hard material jumps + frames over
// the tag's range + frames in a stable run at an offset no published shape
// gives; lock = wakes that blocked on a lock; to = wait timeouts or hangs.
// A cell that passes reads "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0".
//
// Measured at QBX-498 on main 103ff4d6 and re-pinned on 45d6a6b8 (one cell
// moved, D8): 134 cells, 51 pass, 83 fail, 0
// unreached, P1=0 in every cell. The failing families (the PR lists them):
//  D1 an arriving light track (kid) comes in with a hard step, unfaded (13);
//  D2 after a seek or a wrap a track with an alignment delay plays
//     alignDelay - 1 block (+ an effect's own 1000) frames of misplaced
//     material, then jumps to the right offset uncrossfaded (all seek/wrap);
//  D3 a seek that cancels a join mid-block (and the forced-timeout path)
//     leaves a staying latent chain (lat) silent 1000 frames, then a step;
//  D4 a lag change on a track under a running tail (lat) is a hard jump;
//  D5 a lag shrink on a re-chased/arriving generator is a hard jump (inv.
//     36's "a shrink's seam is not crossfaded");
//  D6 a second departure under a running tail (lat disarmed) steps;
//  D7 an alignment change after a take-back (takenback.*.align*) and after a
//     reopened re-chase plays misplaced material;
//  D8 (moved by QBX-497 / #596, main 45d6a6b8; passed on 103ff4d6): the
//     disarm of a track whose arrival job is Complete cut it hard to
//     silence at the hand-off for 2401 frames (its alignDelay + 1), then
//     its tail faded in: arriving.complete.disarm. FIXED by QBX-511 (the
//     adoption moved the job worker's line; it copies it now) - passes;
//  QBX-509: pump.steady.seekaligngrow (a seek, then an alignDelay grow of G
//     within G frames).
    { "pump.steady.arm", "P1=0 P2=0/0/0 P3=1 P4=0 lock=0 to=0" },
    { "pump.steady.disarm", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "pump.steady.laggrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "pump.steady.lagshrink", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "pump.steady.aligngrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "pump.steady.alignshrink", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "pump.steady.seek", "P1=0 P2=0/0/0 P3=0 P4=3754 lock=0 to=0" },
    { "pump.steady.wrap", "P1=0 P2=0/0/0 P3=0 P4=3754 lock=0 to=0" },
    { "pump.steady.seekaligngrow", "P1=0 P2=0/0/0 P3=0 P4=8555 lock=0 to=0" },
    { "arriving.posted.arm", "P1=0 P2=0/0/0 P3=1 P4=0 lock=0 to=0" },
    { "arriving.inblock.arm", "P1=0 P2=0/0/0 P3=1 P4=0 lock=0 to=0" },
    { "arriving.complete.arm", "P1=0 P2=0/0/0 P3=1 P4=0 lock=0 to=0" },
    { "arriving.reopened.arm", "P1=0 P2=0/0/0 P3=1 P4=0 lock=0 to=0" },
    { "arriving.cancelled.arm", "P1=0 P2=1000/0/0 P3=2 P4=5802 lock=0 to=0" },
    { "arriving.posted.disarm", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.inblock.disarm", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.complete.disarm", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },   // D8 fixed (QBX-511)
    { "arriving.reopened.disarm", "P1=0 P2=0/0/0 P3=0 P4=1 lock=0 to=0" },
    { "arriving.cancelled.disarm", "P1=0 P2=1000/0/0 P3=1 P4=0 lock=0 to=0" },
    { "arriving.posted.laggrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.inblock.laggrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.complete.laggrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.reopened.laggrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.cancelled.laggrow", "P1=0 P2=1000/0/0 P3=1 P4=5802 lock=0 to=0" },
    { "arriving.posted.lagshrink", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.inblock.lagshrink", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.complete.lagshrink", "P1=0 P2=0/0/0 P3=0 P4=1 lock=0 to=0" },
    { "arriving.reopened.lagshrink", "P1=0 P2=0/0/0 P3=0 P4=1 lock=0 to=0" },
    { "arriving.cancelled.lagshrink", "P1=0 P2=1000/0/0 P3=1 P4=5802 lock=0 to=0" },
    { "arriving.posted.aligngrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.inblock.aligngrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.complete.aligngrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.reopened.aligngrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.cancelled.aligngrow", "P1=0 P2=1000/0/0 P3=1 P4=8554 lock=0 to=0" },
    { "arriving.posted.alignshrink", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.inblock.alignshrink", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.complete.alignshrink", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.reopened.alignshrink", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "arriving.cancelled.alignshrink", "P1=0 P2=1000/0/0 P3=1 P4=3401 lock=0 to=0" },
    { "arriving.posted.seek", "P1=0 P2=0/0/0 P3=0 P4=5802 lock=0 to=0" },
    { "arriving.inblock.seek", "P1=0 P2=1000/0/0 P3=1 P4=5802 lock=0 to=0" },
    { "arriving.complete.seek", "P1=0 P2=0/0/0 P3=0 P4=3754 lock=0 to=0" },
    { "arriving.reopened.seek", "P1=0 P2=0/0/0 P3=0 P4=3754 lock=0 to=0" },
    { "arriving.cancelled.seek", "P1=0 P2=1000/0/0 P3=1 P4=5802 lock=0 to=0" },
    { "arriving.posted.wrap", "P1=0 P2=0/0/0 P3=0 P4=5802 lock=0 to=0" },
    { "arriving.inblock.wrap", "P1=0 P2=1000/0/0 P3=1 P4=5802 lock=0 to=0" },
    { "arriving.complete.wrap", "P1=0 P2=0/0/0 P3=0 P4=3754 lock=0 to=0" },
    { "arriving.reopened.wrap", "P1=0 P2=0/0/0 P3=0 P4=3754 lock=0 to=0" },
    { "arriving.cancelled.wrap", "P1=0 P2=1000/0/0 P3=1 P4=5802 lock=0 to=0" },
    { "rechased.posted.arm", "P1=0 P2=0/0/0 P3=1 P4=0 lock=0 to=0" },
    { "rechased.inblock.arm", "P1=0 P2=0/0/0 P3=1 P4=0 lock=0 to=0" },
    { "rechased.complete.arm", "P1=0 P2=0/0/0 P3=1 P4=0 lock=0 to=0" },
    { "rechased.reopened.arm", "P1=0 P2=0/0/0 P3=1 P4=0 lock=0 to=0" },
    { "rechased.cancelled.arm", "P1=0 P2=1000/0/0 P3=2 P4=5802 lock=0 to=0" },
    { "rechased.posted.disarm", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.inblock.disarm", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.complete.disarm", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.reopened.disarm", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.cancelled.disarm", "P1=0 P2=1000/0/0 P3=1 P4=0 lock=0 to=0" },
    { "rechased.posted.laggrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.inblock.laggrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.complete.laggrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.reopened.laggrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.cancelled.laggrow", "P1=0 P2=1000/0/0 P3=1 P4=5802 lock=0 to=0" },
    { "rechased.posted.lagshrink", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.inblock.lagshrink", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.complete.lagshrink", "P1=0 P2=0/0/0 P3=0 P4=1 lock=0 to=0" },
    { "rechased.reopened.lagshrink", "P1=0 P2=0/0/0 P3=0 P4=1 lock=0 to=0" },
    { "rechased.cancelled.lagshrink", "P1=0 P2=1000/0/0 P3=1 P4=5802 lock=0 to=0" },
    { "rechased.posted.aligngrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.inblock.aligngrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.complete.aligngrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.reopened.aligngrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.cancelled.aligngrow", "P1=0 P2=1000/0/0 P3=1 P4=9458 lock=0 to=0" },
    { "rechased.posted.alignshrink", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.inblock.alignshrink", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.complete.alignshrink", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.reopened.alignshrink", "P1=0 P2=0/0/0 P3=0 P4=1929 lock=0 to=0" },
    { "rechased.cancelled.alignshrink", "P1=0 P2=1000/0/0 P3=1 P4=3401 lock=0 to=0" },
    { "rechased.posted.seek", "P1=0 P2=0/0/0 P3=1 P4=5682 lock=0 to=0" },
    { "rechased.inblock.seek", "P1=0 P2=1000/0/0 P3=1 P4=5802 lock=0 to=0" },
    { "rechased.complete.seek", "P1=0 P2=0/0/0 P3=0 P4=3634 lock=0 to=0" },
    { "rechased.reopened.seek", "P1=0 P2=0/0/0 P3=0 P4=3635 lock=0 to=0" },
    { "rechased.cancelled.seek", "P1=0 P2=1000/0/0 P3=1 P4=5802 lock=0 to=0" },
    { "rechased.posted.wrap", "P1=0 P2=0/0/0 P3=1 P4=5682 lock=0 to=0" },
    { "rechased.inblock.wrap", "P1=0 P2=1000/0/0 P3=1 P4=5802 lock=0 to=0" },
    { "rechased.complete.wrap", "P1=0 P2=0/0/0 P3=0 P4=3634 lock=0 to=0" },
    { "rechased.reopened.wrap", "P1=0 P2=0/0/0 P3=0 P4=3634 lock=0 to=0" },
    { "rechased.cancelled.wrap", "P1=0 P2=1000/0/0 P3=1 P4=5802 lock=0 to=0" },
    { "rechased.posted.shrinkgrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.inblock.shrinkgrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "rechased.complete.shrinkgrow", "P1=0 P2=0/0/0 P3=2 P4=1 lock=0 to=0" },
    { "rechased.reopened.shrinkgrow", "P1=0 P2=0/0/0 P3=0 P4=1 lock=0 to=0" },
    { "rechased.cancelled.shrinkgrow", "P1=0 P2=1000/0/0 P3=1 P4=5802 lock=0 to=0" },
    { "departing.posted.arm", "P1=0 P2=0/0/0 P3=1 P4=0 lock=0 to=0" },
    { "departing.inblock.arm", "P1=0 P2=0/0/0 P3=1 P4=0 lock=0 to=0" },
    { "departing.complete.arm", "P1=0 P2=0/0/0 P3=1 P4=0 lock=0 to=0" },
    { "departing.posted.disarm", "P1=0 P2=0/0/0 P3=1 P4=0 lock=0 to=0" },
    { "departing.inblock.disarm", "P1=0 P2=0/0/0 P3=1 P4=0 lock=0 to=0" },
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
    { "departing.inblock.seek.timeout", "P1=0 P2=1000/0/0 P3=1 P4=0 lock=0 to=0" },
    { "departing.complete.seek", "P1=0 P2=0/0/0 P3=0 P4=3401 lock=0 to=0" },
    { "departing.posted.wrap", "P1=0 P2=0/0/0 P3=0 P4=3401 lock=0 to=0" },
    { "departing.inblock.wrap", "P1=0 P2=0/0/0 P3=0 P4=3401 lock=0 to=0" },
    { "departing.inblock.wrap.timeout", "P1=0 P2=1000/0/0 P3=1 P4=1 lock=0 to=0" },
    { "departing.complete.wrap", "P1=0 P2=0/0/0 P3=0 P4=3401 lock=0 to=0" },
    { "released.steady.arm", "P1=0 P2=0/0/0 P3=1 P4=0 lock=0 to=0" },
    { "released.steady.laggrow", "P1=0 P2=0/0/0 P3=0 P4=1 lock=0 to=0" },
    { "released.steady.lagshrink", "P1=0 P2=0/0/0 P3=0 P4=1 lock=0 to=0" },
    { "released.steady.aligngrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "released.steady.alignshrink", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "released.steady.seek", "P1=0 P2=0/0/0 P3=0 P4=3401 lock=0 to=0" },
    { "released.steady.wrap", "P1=0 P2=1000/0/0 P3=3 P4=3401 lock=0 to=0" },
    { "takenback.steady.arm", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "takenback.steady.laggrow", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "takenback.steady.lagshrink", "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0" },
    { "takenback.steady.aligngrow", "P1=0 P2=0/0/0 P3=2 P4=7081 lock=0 to=0" },
    { "takenback.steady.alignshrink", "P1=0 P2=0/0/0 P3=0 P4=881 lock=0 to=0" },
    { "takenback.steady.seek", "P1=0 P2=0/0/0 P3=0 P4=3401 lock=0 to=0" },
    { "takenback.steady.wrap", "P1=0 P2=0/0/0 P3=0 P4=3401 lock=0 to=0" },
