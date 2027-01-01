#include "tw/playback/twlivering.h"

#include <algorithm>

namespace twlive {

twLiveMixOutcome gateEpoch( const twLiveRingEntry &entry, const twLiveMixGate &gate )
{
    if( entry.startPos < 0 || entry.frames == 0 || entry.channels == 0 || !entry.data )
        return twLiveMixOutcome::NoEntry;

    // Without a root page there is nothing to double-count: that is the
    // STOPPED case, where out = ring (design D2).
    if( !gate.haveRoot ) return twLiveMixOutcome::Summed;

    // THE DISARM CUT (QBX-437): an entry queued before the disarm's tail plan
    // was adopted holds the departing track as surely as a tail entry does,
    // so it is gated exactly like one. Without this it kept its old (arm)
    // gate and was summed onto a re-summed page that landed inside the lead.
    std::uint64_t prime = entry.flipEpochPrime;
    if( prime == 0 && gate.cutEpoch != 0 && entry.planGen < gate.cutBeforeGen )
        prime = gate.cutEpoch;

    // QBX-485 (inv. 34): THE RETAKE WINDOWS. An entry of the departing
    // members (its flux tagged as theirs) after a take-back: the page holds
    // them inside a window, and a retaken disarm lacks them again past its
    // window's end, so the plain `rootEpoch >= prime` below would refuse it
    // there (a drop) and sum it inside an earlier window (a doubling).
    // An entry that IS the flux (wholeTag: a lane whose output is the
    // flipping member) is gated whole by the same windows.
    const std::uint64_t etag = entry.fluxTag != 0 ? entry.fluxTag : entry.wholeTag;
    if( gate.retakeN > 0 && etag != 0 ) {
        bool tagged = false;
        for( int i = 0; i < gate.retakeN && i < 4; ++i )
            if( gate.retakeTag[i] == etag ) tagged = true;
        if( tagged ) {
            if( departingHeld( gate.rootEpoch, prime, etag, gate ) )
                return twLiveMixOutcome::EpochResummed;
            // An arm entry keeps its own gate (a re-armed member's).
            if( entry.flipEpoch != 0 && gate.rootEpoch < entry.flipEpoch )
                return twLiveMixOutcome::EpochNotYetFlipped;
            return twLiveMixOutcome::Summed;
        }
    }

    if( prime != 0 ) {
        // DISARM. The last blocks of the plan carry the epoch the root reaches
        // once the track is back in the frozen sum. Until a page that new
        // arrives, the page in hand still LACKS the track, so the ring must
        // keep filling the hole.
        if( gate.rootEpoch >= prime )
            return twLiveMixOutcome::EpochResummed;
        // QBX-438: an ARM entry under a cut (a disarm before the arm's page
        // landed) still holds a track the page older than its arm epoch HAS:
        // it is right only between the two epochs.
        if( entry.flipEpoch != 0 && gate.rootEpoch < entry.flipEpoch )
            return twLiveMixOutcome::EpochNotYetFlipped;
    } else if( entry.flipEpoch != 0 ) {
        // ARM. Until a page at least as new as the wiring bump arrives, the
        // page in hand still CONTAINS the track; summing would double it.
        if( gate.rootEpoch < entry.flipEpoch )
            return twLiveMixOutcome::EpochNotYetFlipped;
    }
    return twLiveMixOutcome::Summed;
}

bool departingHeld( std::uint64_t epoch, std::uint64_t prime, std::uint64_t tag,
                    const twLiveMixGate &gate )
{
    bool held = prime != 0 && epoch >= prime;
    const int n = gate.retakeN < 4 ? gate.retakeN : 4;
    for( int i = 0; i < n; ++i ) {
        if( tag != 0 && gate.retakeTag[i] != tag ) continue;
        // The disarm this entry is gated on was taken back: from the
        // window's end the pages lack the members again.
        if( prime != 0 && gate.retakeFrom[i] == prime && epoch >= gate.retakeTo[i] ) held = false;
    }
    for( int i = 0; i < n; ++i ) {
        if( tag != 0 && gate.retakeTag[i] != tag ) continue;
        if( epoch >= gate.retakeFrom[i] && epoch < gate.retakeTo[i] ) held = true;
    }
    return held;
}

twLiveMixOutcome gateEntry( const twLiveRingEntry &entry, const twLiveMixGate &gate )
{
    const twLiveMixOutcome epochs = gateEpoch( entry, gate );
    if( epochs == twLiveMixOutcome::NoEntry ) return epochs;

    // POSITION, as an EXACT claim. This is the ONE-ENTRY primitive and the
    // strictest reading there is; the stream consumer deliberately does not use
    // it, because the RT block grid and the pump block grid are different grids
    // by construction (twlivering.h, and the variable WASAPI block of F6).
    if( entry.startPos != gate.wantPos ) return twLiveMixOutcome::PositionMismatch;
    return epochs;
}

namespace {

// Sum `n` frames of `entry`, starting `srcOff` frames into it, into `out` at
// `dstOff`, advancing the crossfade. The ONE place samples are added: both the
// one-entry primitive and the stream consumer go through it, so the fade and
// the channel clamp cannot drift apart.
void sumSpan( float *const *out, std::size_t outChannels, std::size_t dstOff,
              const twLiveRingEntry &entry, std::size_t srcOff, std::size_t n,
              twLiveMixState &st )
{
    if( n == 0 ) return;
    const std::uint32_t N = st.fadeFrames;

    for( std::size_t c = 0; c < outChannels; ++c ) {
        float *dst = out[c];
        if( !dst ) continue;
        const float *src = entry.channel( c );
        if( !src ) continue;
        dst += dstOff;
        src += srcOff;

        if( N == 0 ) {
            for( std::size_t i = 0; i < n; ++i ) dst[i] += src[i];
            continue;
        }
        std::uint32_t d = st.fadeDone;
        for( std::size_t i = 0; i < n; ++i ) {
            const float t = ( d >= N ) ? 1.0f : ( (float)d / (float)N );
            const float g = st.fadingOut ? ( 1.0f - t ) : t;
            dst[i] += src[i] * g;
            if( d < N ) ++d;
        }
    }
    if( N != 0 )
        st.fadeDone = (std::uint32_t)std::min<std::size_t>(
            (std::size_t)N, (std::size_t)st.fadeDone + n );
}

// QBX-438: THE SPLIT SUM. `entry` has a flux layer and the gate's verdict
// applies to the flux alone: the STEADY part (full - flux) is summed at unity,
// the flux at `fluxOn` ? the fade's gain : (fading out ? the fade-out's gain
// for its remaining frames : 0). Advances the crossfade exactly as sumSpan.
void sumSplit( float *const *out, std::size_t outChannels, std::size_t dstOff,
               const twLiveRingEntry &entry, std::size_t srcOff, std::size_t n,
               twLiveMixState &st, bool fluxOn )
{
    if( n == 0 ) return;
    const std::uint32_t N = st.fadeFrames;
    for( std::size_t c = 0; c < outChannels; ++c ) {
        float *dst = out[c];
        if( !dst ) continue;
        const float *src = entry.channel( c );
        const float *fx  = entry.fluxChannel( c );
        if( !src || !fx ) continue;
        dst += dstOff;
        src += srcOff;
        fx  += srcOff;
        std::uint32_t d = st.fadeDone;
        for( std::size_t i = 0; i < n; ++i ) {
            float g;
            if( N == 0 ) g = fluxOn ? 1.0f : 0.0f;
            else if( !fluxOn && !st.fadingOut ) g = 0.0f;
            else {
                const float t = ( d >= N ) ? 1.0f : ( (float)d / (float)N );
                g = st.fadingOut ? ( 1.0f - t ) : t;
                if( d < N ) ++d;
            }
            // (full - flux) + g * flux, written so g == 1 is the full entry.
            dst[i] += src[i] - ( 1.0f - g ) * fx[i];
        }
    }
    // An ARM refusal (flux off, not fading out) leaves the fade where the
    // caller reset it, so the first summed span after it fades the flux IN.
    if( N != 0 && ( fluxOn || st.fadingOut ) )
        st.fadeDone = (std::uint32_t)std::min<std::size_t>(
            (std::size_t)N, (std::size_t)st.fadeDone + n );
}

}  // namespace

twLiveMixOutcome mixRing( float *const *out, std::size_t outChannels,
                          std::size_t frames, const twLiveRingEntry &entry,
                          const twLiveMixGate &gate, twLiveMixState &st )
{
    const twLiveMixOutcome verdict = gateEntry( entry, gate );
    if( verdict != twLiveMixOutcome::Summed ) {
        // THE FADE IS NOT REWOUND on a single refused block. A ring that has
        // been running keeps its ramp position, so one missing block reads as a
        // gap and not as a re-attack of the whole crossfade.
        return verdict;
    }
    if( !out || outChannels == 0 || frames == 0 ) return twLiveMixOutcome::NoEntry;

    sumSpan( out, outChannels, 0, entry, 0,
             std::min<std::size_t>( frames, entry.frames ), st );
    return twLiveMixOutcome::Summed;
}

std::uint64_t pageHoldFor( twLiveMixRing &ring, twLiveMixReader &reader,
                           std::int64_t from, std::int64_t to )
{
    static_assert( twLiveMixRing::kPageHoldRecords == 4,
                   "twLiveMixReader keeps one counter per record" );
    std::uint64_t serial[4] = { 0, 0, 0, 0 }, epoch[4] = { 0, 0, 0, 0 },
                  before[4] = { 0, 0, 0, 0 };
    bool any = false;
    for( int i = 0; i < 4; ++i ) {
        if( !ring.pageHoldRecord( i, serial[i], epoch[i], before[i] ) ) { serial[i] = 0; continue; }
        if( reader.holdSerial[i] != serial[i] ) {
            reader.holdSerial[i] = serial[i];
            reader.holdFrames[i] = 0;
        }
        if( reader.holdFrames[i] >= twLiveMixRing::kPageHoldMaxFrames ) { serial[i] = 0; continue; }
        any = true;
    }
    if( !any || to <= from ) return 0;

    // Every entry the RT will play in [from, to): the head and what follows,
    // of the current run (an abandoned run is dropped, never played).
    bool applies[4] = { false, false, false, false };
    std::uint64_t hold = 0;
    const std::uint64_t run = ring.currentRun();
    twLiveRingEntry e;
    for( std::uint32_t k = 0; ring.peekAt( k, e ); ++k ) {
        if( e.startPos < 0 || e.frames == 0 || e.runId != run ) continue;
        if( e.startPos >= to ) break;
        if( e.startPos + (std::int64_t)e.frames <= from ) continue;
        for( int i = 0; i < 4; ++i ) {
            if( serial[i] == 0 || e.planGen >= before[i] ) continue;
            applies[i] = true;
            if( hold == 0 || epoch[i] < hold ) hold = epoch[i];
        }
    }
    bool timedOut = false;
    for( int i = 0; i < 4; ++i ) {
        if( !applies[i] ) continue;
        reader.holdFrames[i] += (std::uint64_t)( to - from );
        if( reader.holdFrames[i] >= twLiveMixRing::kPageHoldMaxFrames ) timedOut = true;
    }
    if( hold != 0 ) ring.noteHold( false );
    if( timedOut )  ring.noteHold( true );
    return hold;
}

std::uint64_t armSeamFor( const twLiveMixRing &ring, std::int64_t from, std::int64_t to )
{
    std::uint64_t arm = 0;
    if( to <= from ) return 0;
    const std::uint64_t run = ring.currentRun();
    twLiveRingEntry e;
    for( std::uint32_t k = 0; ring.peekAt( k, e ); ++k ) {
        if( e.startPos < 0 || e.frames == 0 || e.runId != run ) continue;
        if( e.startPos >= to ) break;
        if( e.startPos + (std::int64_t)e.frames <= from ) continue;
        // Any entry with an arm epoch, a disarm entry's too: whatever else
        // gates it, it is summed only over pages at least that new, so the
        // page crossing A is where the ring brings its material in.
        if( e.flipEpoch > arm ) arm = e.flipEpoch;
    }
    return arm;
}

void mixStream( float *const *out, std::size_t outChannels, std::size_t frames,
                std::int64_t wantPos, const twLiveMixGate &gateIn,
                twLiveMixRing &ring, twLiveMixReader &reader,
                twLiveMixState &st, twLiveStreamStats &stats )
{
    stats = twLiveStreamStats{};
    if( !out || outChannels == 0 || frames == 0 ) return;

    // The cut is the ring's (the control plane publishes it there); a caller
    // that set one of its own (a unit test) keeps it.
    twLiveMixGate gate = gateIn;
    if( gate.cutEpoch == 0 ) {
        gate.cutEpoch     = ring.disarmCutEpoch();
        gate.cutBeforeGen = ring.disarmCutBeforeGen();
        gate.cutFluxTag   = ring.disarmCutFluxTag();
    }
    if( gate.retakeN == 0 ) ring.loadRetakes( gate );   // QBX-485
    if( gate.haveRoot ) ring.noteServedRoot( gate.rootEpoch );

    std::size_t done = 0;
    // A bound on the loop, not a policy: every iteration either advances `done`
    // or consumes/pops an entry, and the ring is finitely deep, so this can be
    // reached only by a corrupted ring. It exists because this runs on the RT
    // thread, where an unbounded loop is a hang rather than a bug report.
    const int kMaxSteps = 64 + 4 * (int)ring.capacity();

    for( int step = 0; done < frames && step < kMaxSteps; ++step ) {
        twLiveRingEntry e;
        if( !ring.peek( e ) ) {
            // STARVED. The rest of the block stays whatever the caller left
            // there: silence, or the frozen lane alone. Never a wait.
            ++stats.starved;
            stats.framesSilent += (std::uint32_t)( frames - done );
            stats.framesStarved += (std::uint32_t)( frames - done );   // QBX-530
            break;
        }
        if( e.startPos < 0 || e.frames == 0 || !e.data ) {
            ring.pop(); reader.rewind(); continue;
        }
        if( e.runId != ring.currentRun() && e.runId != 0 && e.runId == ring.armedSeekRun() ) {
            // QBX-538 (plan 61 §3.7): A SEEK RUN NOT ADOPTED YET - the old
            // run's queue ran dry before the RT made the jump it is for.
            // Hold it: silence for the rest of the block, the entry kept.
            ++stats.starved;
            stats.framesSilent  += (std::uint32_t)( frames - done );
            stats.framesStarved += (std::uint32_t)( frames - done );
            ++stats.seekHeld;
            break;
        }
        if( e.runId != ring.currentRun() ) {
            // AN ABANDONED RUN. The pump repositioned; this entry describes a
            // timeline that no longer exists and the RT will never ask for it.
            // Dropping it here is what keeps the keep-the-future rule from
            // filling the ring and starving the producer (see the header).
            ring.pop(); reader.rewind(); ++stats.dropped; continue;
        }
        if( reader.cursor >= e.frames ) { ring.pop(); reader.rewind(); continue; }

        const std::int64_t entryPos  = e.startPos + (std::int64_t)reader.cursor;
        const std::size_t  entryLeft = (std::size_t)( e.frames - reader.cursor );
        // NO ROOT (STOPPED): the stream is its own position authority and is
        // consumed SEQUENTIALLY -- the entry in hand IS the want. That is what
        // makes a reposition while stopped cost nothing: the first entry of the
        // new run is played from its frame 0 instead of being measured against
        // the abandoned run's last position (which would skip or gap it).
        // QBX-448: a full frozen miss under a Closure keeps the engine as the
        // authority (`enginePos`) without a root page: by position, as above.
        const std::int64_t want      = ( gate.haveRoot || gate.enginePos )
                                           ? wantPos + (std::int64_t)done
                                           : entryPos;

        if( entryPos + (std::int64_t)entryLeft <= want ) {
            // WHOLLY BEHIND: the RT has moved past it (a seek forward, or a
            // callback that ran late). Drop it and look at the next one.
            // QBX-530: claimed - its time has passed, a restart must not give
            // its input back (a refused claim is an abandoned entry, dropped
            // just the same).
            (void)ring.claimHead( e.runId );
            ring.pop();
            reader.rewind();
            ++stats.dropped;
            continue;
        }
        if( entryPos > want ) {
            // THE FUTURE. Emit silence for the gap and KEEP the entry: popping
            // it would throw away audio the very next callback needs.
            const std::size_t gap = std::min<std::size_t>(
                frames - done, (std::size_t)( entryPos - want ) );
            done += gap;
            ++stats.notYet;
            stats.framesSilent += (std::uint32_t)gap;
            continue;
        }
        if( entryPos < want ) {
            // Partially behind: skip the head of it and re-decide.
            reader.cursor += (std::uint32_t)( want - entryPos );
            continue;
        }

        // QBX-530: THE CLAIM. From here the entry is played: claimed under
        // its run, or - the producer bumped the run since the check above -
        // refused, dropped and counted by the producer's setRunCounting().
        if( !ring.claimHead( e.runId ) ) {
            ring.pop(); reader.rewind(); ++stats.dropped; continue;
        }

        // OVERLAP. The verdict is per ENTRY, so a partially consumed entry
        // keeps the one its epochs gave it.
        const std::size_t      n = std::min<std::size_t>( frames - done, entryLeft );
        const twLiveMixOutcome v = gateEpoch( e, gate );
        // QBX-438: a flux layer takes the verdict alone - unless the entry is
        // gated by a disarm CUT for members its flux does not hold (another
        // flip's flux): then the cut gates it whole, as before.
        bool split = e.flux != nullptr;
        if( split && e.flipEpochPrime == 0 && gate.cutEpoch != 0 &&
            e.planGen < gate.cutBeforeGen && e.fluxTag != gate.cutFluxTag )
            split = false;
        if( split ) {
            if( v == twLiveMixOutcome::Summed ) {
                if( st.fadingOut ) { st.fadingOut = false; st.fadeDone = 0; }
                if( stats.firstSummedAt == twLiveStreamStats::kNone )
                    stats.firstSummedAt = (std::uint32_t)done;   // QBX-522
                sumSplit( out, outChannels, done, e, reader.cursor, n, st, true );
                ++stats.summed;
            } else {
                if( v == twLiveMixOutcome::EpochResummed ) {
                    if( !st.fadingOut ) { st.fadingOut = true; st.fadeDone = 0; }
                } else {
                    st.fadingOut = false;
                    st.fadeDone  = 0;
                }
                // The steady members, and the flux's fade-out if one is left.
                sumSplit( out, outChannels, done, e, reader.cursor, n, st, false );
                ++stats.gated;
                ++stats.split;
            }
            st.fluxScope = true;   // QBX-455: the fade is the flux's now
            stats.framesSummed += (std::uint32_t)n;
            reader.cursor += (std::uint32_t)n;
            done          += n;
            if( reader.cursor >= e.frames ) { ring.pop(); reader.rewind(); }
            continue;
        }
        // QBX-455: A WHOLE ENTRY AFTER A SPLIT ONE. The fade in hand is the
        // flux layer's; the steady members were at unity under it, and a
        // whole entry IS steady members (and whatever its own verdict brings
        // in or takes out, faded below from unity). So it starts fully in.
        // It used to start on the flux's fade: a flux gated by the disarm
        // cut on the old plan's last entry left `fadingOut`, the disarm
        // plan's first entry (no flux - the departing member is gone) was
        // summed, and "summed after a fade-out fades in" faded the STAYING
        // members in from 0 (`live_flip_staying_member`, 1 run in 12).
        // What is lost is only the flux's own unfinished ramp, which a
        // whole entry cannot carry - the departing member's seam (QBX-440).
        if( st.fluxScope ) {
            st.fluxScope = false;
            if( st.fadeFrames != 0 && ( st.fadingOut || st.fadeDone < st.fadeFrames ) )
                ++stats.fluxHandoffs;
            st.fadingOut = false;
            st.fadeDone  = st.fadeFrames;
        }
        // THE CROSSFADE FOLLOWS THE VERDICT (QBX-437). Summed after anything
        // that was not summed fades IN; the first span the DISARM gate refuses
        // fades OUT (the re-summed page has just brought the track back in
        // the frozen sum); an arm refusal is silence, and re-arms the fade-in.
        // It used to be keyed to the head entry CARRYING a disarm epoch, which
        // faded the ring out on the first tail entry - the departing track
        // silent from the disarm until the re-summed page landed.
        if( v == twLiveMixOutcome::Summed ) {
            if( st.fadingOut ) { st.fadingOut = false; st.fadeDone = 0; }
            if( stats.firstSummedAt == twLiveStreamStats::kNone )
                stats.firstSummedAt = (std::uint32_t)done;   // QBX-522
            sumSpan( out, outChannels, done, e, reader.cursor, n, st );
            ++stats.summed;
            stats.framesSummed += (std::uint32_t)n;
        } else {
            if( v == twLiveMixOutcome::EpochResummed ) {
                if( !st.fadingOut ) { st.fadingOut = true; st.fadeDone = 0; }
                // The tail of the fade-out, if any is left; nothing after it.
                if( st.fadeDone < st.fadeFrames ) {
                    const std::size_t m = std::min<std::size_t>(
                        n, (std::size_t)( st.fadeFrames - st.fadeDone ) );
                    sumSpan( out, outChannels, done, e, reader.cursor, m, st );
                }
            } else {
                // Arm side (the page in hand still contains the track): the
                // next sum starts from silence, so it fades in.
                st.fadingOut = false;
                st.fadeDone  = 0;
            }
            ++stats.gated;
            stats.framesSilent += (std::uint32_t)n;
        }
        reader.cursor += (std::uint32_t)n;
        done          += n;
        if( reader.cursor >= e.frames ) { ring.pop(); reader.rewind(); }
    }
    ring.noteStream( stats );
}

std::uint32_t mixStreamSpans( float *const *out, float **scratch, std::size_t outChannels,
                              std::size_t frames, std::int64_t wantPos,
                              const twLiveMixGate &gate,
                              const twLiveServedSpan *spans, int nSpans,
                              twLiveMixRing &ring, twLiveMixReader &reader,
                              twLiveMixState &st, twLiveStreamStats &stats )
{
    stats = twLiveStreamStats{};
    if( !out || !scratch || outChannels == 0 || frames == 0 ) return 0;
    if( nSpans <= 1 || !spans ) {
        mixStream( out, outChannels, frames, wantPos, gate, ring, reader, st, stats );
        return 0;
    }
    const std::uint64_t cut = gate.cutEpoch != 0 ? gate.cutEpoch : ring.disarmCutEpoch();
    // QBX-485: the retake windows move the boundary the same way: a span
    // that crosses into a page holding the departing members (or out of one)
    // is a hard edge whichever epoch marks it.
    twLiveMixGate wg = gate;
    if( wg.retakeN == 0 ) ring.loadRetakes( wg );
    std::uint32_t hard = 0;
    std::size_t   off  = 0;
    for( int i = 0; i < nSpans && off < frames; ++i ) {
        const std::size_t n = ( i == nSpans - 1 )
                                  ? frames - off
                                  : std::min<std::size_t>( frames - off, spans[i].frames );
        if( n == 0 ) continue;
        if( i > 0 && ( cut != 0 || wg.retakeN > 0 ) && gate.haveRoot ) {
            const std::uint64_t was = spans[i - 1].epoch, now = spans[i].epoch;
            const bool heldWas = departingHeld( was, cut, 0, wg );
            const bool heldNow = departingHeld( now, cut, 0, wg );
            if( !heldWas && heldNow ) {
                // The page brings the track back at its first frame: the
                // ring's copy leaves there (the gate refuses it from here).
                st.fadingOut = true;
                st.fadeDone  = st.fadeFrames;
                ++hard;
            } else if( heldWas && !heldNow ) {
                // The page drops it at its first frame: the ring's copy is
                // in at unity there (the gate sums it from here).
                st.fadingOut = false;
                st.fadeDone  = st.fadeFrames;
                ++hard;
            }
        }
        for( std::size_t c = 0; c < outChannels; ++c ) scratch[c] = out[c] ? out[c] + off : nullptr;
        twLiveMixGate g = gate;
        g.wantPos   = wantPos + (std::int64_t)off;
        g.rootEpoch = spans[i].epoch;
        twLiveStreamStats part;
        mixStream( scratch, outChannels, n, g.wantPos, g, ring, reader, st, part );
        stats.dropped      += part.dropped;
        stats.notYet       += part.notYet;
        stats.gated        += part.gated;
        stats.summed       += part.summed;
        stats.starved      += part.starved;
        stats.split        += part.split;
        stats.fluxHandoffs += part.fluxHandoffs;
        stats.framesSummed += part.framesSummed;
        stats.framesSilent += part.framesSilent;
        stats.framesStarved += part.framesStarved;   // QBX-530
        if( stats.firstSummedAt == twLiveStreamStats::kNone &&
            part.firstSummedAt != twLiveStreamStats::kNone )
            stats.firstSummedAt = (std::uint32_t)off + part.firstSummedAt;   // QBX-522
        off += n;
    }
    return hard;
}

}  // namespace twlive

// ---------------------------------------------------------------- the ring

void twLiveMixRing::reset( std::uint32_t channels, std::uint32_t framesPerEntry,
                           std::uint32_t depth )
{
    if( channels == 0 ) channels = 1;
    if( depth < 2 ) depth = 2;
    if( depth > 8 ) depth = 8;

    channels_ = channels;
    frames_   = framesPerEntry;
    depth_    = ( framesPerEntry == 0 ) ? 0 : depth;

    cap_      = depth_ * kCapacityFactor;   // QBX-530

    buf_.assign( (std::size_t)channels_ * frames_ * cap_, 0.0f );
    fluxBuf_.assign( (std::size_t)channels_ * frames_ * cap_, 0.0f );
    slots_.assign( cap_, Slot{} );
    head_.store( 0, std::memory_order_relaxed );
    tail_.store( 0, std::memory_order_relaxed );
    run_.store( 0, std::memory_order_relaxed );
    stampRun_ = 0;                                       // QBX-538
    seekState_.store( 0, std::memory_order_relaxed );
    seekRun_.store( 0, std::memory_order_relaxed );
    claim_.store( 0, std::memory_order_relaxed );       // QBX-530
    runStart_.store( 0, std::memory_order_relaxed );
    counted_ = 0;
    starvedFrames_.store( 0, std::memory_order_relaxed );
    cutEpoch_.store( 0, std::memory_order_relaxed );
    cutBeforeGen_.store( 0, std::memory_order_relaxed );
    cutFluxTag_.store( 0, std::memory_order_relaxed );
    servedRoot_.store( 0, std::memory_order_relaxed );
    clearPageHolds();
    clearRetakes();   // QBX-485
    resetStats();
}

void twLiveMixRing::setPageHold( std::uint64_t epoch, std::uint64_t beforeGen )
{
    if( epoch == 0 ) return;
    const std::uint64_t serial = ++holdSerialNext_;
    HoldRecord &r = holds_r_[serial % kPageHoldRecords];
    r.serial.store( 0, std::memory_order_seq_cst );
    r.epoch.store( epoch, std::memory_order_seq_cst );
    r.beforeGen.store( beforeGen, std::memory_order_seq_cst );
    r.serial.store( serial, std::memory_order_seq_cst );
}

void twLiveMixRing::clearPageHolds()
{
    for( HoldRecord &r : holds_r_ ) r.serial.store( 0, std::memory_order_seq_cst );
}

void twLiveMixRing::setRetake( std::uint64_t from, std::uint64_t to, std::uint64_t fluxTag )
{
    if( from == 0 || to <= from ) return;
    const std::uint64_t serial = ++retakeSerialNext_;
    RetakeRecord &r = retakes_r_[serial % kRetakeRecords];
    r.serial.store( 0, std::memory_order_seq_cst );
    r.from.store( from, std::memory_order_seq_cst );
    r.to.store( to, std::memory_order_seq_cst );
    r.tag.store( fluxTag, std::memory_order_seq_cst );
    r.serial.store( serial, std::memory_order_seq_cst );
}

void twLiveMixRing::clearRetakes()
{
    for( RetakeRecord &r : retakes_r_ ) r.serial.store( 0, std::memory_order_seq_cst );
}

bool twLiveMixRing::retakeRecord( int i, std::uint64_t &serial, std::uint64_t &from,
                                  std::uint64_t &to, std::uint64_t &fluxTag ) const
{
    if( i < 0 || i >= kRetakeRecords ) return false;
    const RetakeRecord &r = retakes_r_[i];
    const std::uint64_t s0 = r.serial.load( std::memory_order_seq_cst );
    if( s0 == 0 ) return false;
    from    = r.from.load( std::memory_order_seq_cst );
    to      = r.to.load( std::memory_order_seq_cst );
    fluxTag = r.tag.load( std::memory_order_seq_cst );
    if( r.serial.load( std::memory_order_seq_cst ) != s0 ) return false;
    serial = s0;
    return from != 0 && to > from;
}

void twLiveMixRing::newestRetake( std::uint64_t &from, std::uint64_t &to ) const
{
    from = to = 0;
    std::uint64_t best = 0;
    for( int i = 0; i < kRetakeRecords; ++i ) {
        std::uint64_t s = 0, f = 0, t = 0, g = 0;
        if( !retakeRecord( i, s, f, t, g ) || s <= best ) continue;
        best = s; from = f; to = t;
    }
}

void twLiveMixRing::loadRetakes( twLiveMixGate &gate ) const
{
    gate.retakeN = 0;
    for( int i = 0; i < kRetakeRecords && gate.retakeN < 4; ++i ) {
        std::uint64_t s = 0, f = 0, t = 0, g = 0;
        if( !retakeRecord( i, s, f, t, g ) ) continue;
        gate.retakeFrom[gate.retakeN] = f;
        gate.retakeTo[gate.retakeN]   = t;
        gate.retakeTag[gate.retakeN]  = g;
        ++gate.retakeN;
    }
}

bool twLiveMixRing::pageHoldRecord( int i, std::uint64_t &serial, std::uint64_t &epoch,
                                    std::uint64_t &beforeGen ) const
{
    if( i < 0 || i >= kPageHoldRecords ) return false;
    const HoldRecord &r = holds_r_[i];
    const std::uint64_t s0 = r.serial.load( std::memory_order_seq_cst );
    if( s0 == 0 ) return false;
    epoch     = r.epoch.load( std::memory_order_seq_cst );
    beforeGen = r.beforeGen.load( std::memory_order_seq_cst );
    if( r.serial.load( std::memory_order_seq_cst ) != s0 ) return false;
    serial = s0;
    return epoch != 0;
}

void twLiveMixRing::noteServedRoot( std::uint64_t epoch )
{
    // Single writer (the RT), so a load-compare-store is enough.
    if( epoch > servedRoot_.load( std::memory_order_relaxed ) )
        servedRoot_.store( epoch, std::memory_order_release );
}

float *twLiveMixRing::beginWrite()
{
    if( depth_ == 0 ) return nullptr;
    const std::uint64_t h = head_.load( std::memory_order_relaxed );
    const std::uint64_t t = tail_.load( std::memory_order_acquire );
    // QBX-530: the CURRENT run is bounded by the depth (the pacing), the
    // ring by its capacity. An abandoned run waiting for the consumer to drop
    // it no longer keeps the new run out: a restart on a full ring wrote
    // nothing until the RT's next callback had dropped the old entries, and
    // that callback found nothing - a block of the whole lane at 0.
    const std::uint64_t rs  = runStart_.load( std::memory_order_relaxed );
    const std::uint64_t cur = h - std::max( t, rs );
    if( cur >= (std::uint64_t)depth_ || h - t >= (std::uint64_t)cap_ ) {
        overruns_.fetch_add( 1, std::memory_order_relaxed );
        return nullptr;   // the RT is not draining: DROP, never block or grow
    }
    const std::size_t idx = (std::size_t)( h % cap_ );
    return buf_.data() + idx * (std::size_t)channels_ * frames_;
}

float *twLiveMixRing::fluxWrite()
{
    if( depth_ == 0 ) return nullptr;
    const std::uint64_t h = head_.load( std::memory_order_relaxed );
    const std::size_t idx = (std::size_t)( h % cap_ );
    return fluxBuf_.data() + idx * (std::size_t)channels_ * frames_;
}

void twLiveMixRing::commit( std::int64_t startPos, std::uint32_t frames,
                            std::uint64_t flipEpoch, std::uint64_t flipEpochPrime,
                            bool playing, std::uint64_t planGen,
                            std::uint64_t fluxTag, std::uint64_t wholeTag )
{
    if( depth_ == 0 ) return;
    const std::uint64_t h = head_.load( std::memory_order_relaxed );
    const std::size_t idx = (std::size_t)( h % cap_ );
    Slot &s          = slots_[idx];
    s.runId          = stampRun_;   // QBX-538: the current run, or an armed seek run
    s.startPos       = startPos;
    s.frames         = std::min( frames, frames_ );
    s.flipEpoch      = flipEpoch;
    s.flipEpochPrime = flipEpochPrime;
    s.planGen        = planGen;
    s.fluxTag        = fluxTag;
    s.wholeTag       = fluxTag != 0 ? 0 : wholeTag;
    s.playing        = playing;
    // The release store is what publishes the SAMPLES written above, not just
    // the slot header.
    head_.store( h + 1, std::memory_order_release );
    committed_.fetch_add( 1, std::memory_order_relaxed );
}

bool twLiveMixRing::peek( twLiveRingEntry &out ) const
{
    return peekAt( 0, out );
}

bool twLiveMixRing::peekAt( std::uint32_t i, twLiveRingEntry &out ) const
{
    if( depth_ == 0 ) return false;
    const std::uint64_t t = tail_.load( std::memory_order_relaxed ) + i;
    const std::uint64_t h = head_.load( std::memory_order_acquire );
    if( t >= h ) return false;

    const std::size_t idx = (std::size_t)( t % cap_ );
    const Slot &s         = slots_[idx];
    out.startPos       = s.startPos;
    out.runId          = s.runId;
    out.flipEpoch      = s.flipEpoch;
    out.flipEpochPrime = s.flipEpochPrime;
    out.planGen        = s.planGen;
    out.fluxTag        = s.fluxTag;
    out.wholeTag       = s.wholeTag;
    out.frames         = s.frames;
    out.playing        = s.playing;
    out.channels       = channels_;
    out.stride         = frames_;
    out.data           = buf_.data() + idx * (std::size_t)channels_ * frames_;
    out.flux           = s.fluxTag != 0
                             ? fluxBuf_.data() + idx * (std::size_t)channels_ * frames_
                             : nullptr;
    return true;
}

void twLiveMixRing::pop()
{
    if( depth_ == 0 ) return;
    const std::uint64_t t = tail_.load( std::memory_order_relaxed );
    if( t >= head_.load( std::memory_order_acquire ) ) return;
    tail_.store( t + 1, std::memory_order_release );
}

std::uint32_t twLiveMixRing::pending() const
{
    const std::uint64_t t  = tail_.load( std::memory_order_relaxed );
    const std::uint64_t h  = head_.load( std::memory_order_acquire );
    const std::uint64_t rs = runStart_.load( std::memory_order_acquire );
    const std::uint64_t from = std::max( t, rs );
    return h > from ? (std::uint32_t)( h - from ) : 0u;
}

// QBX-530: the run and the claim count in one word (see setRunCounting()).
namespace {
inline std::uint64_t claimWord( std::uint64_t run, std::uint32_t claimed )
{
    return ( ( run & 0xffffffffull ) << 32 ) | (std::uint64_t)claimed;
}
}  // namespace

std::uint64_t twLiveMixRing::setRunCounting( std::uint64_t runId, std::uint64_t &firstUnplayed )
{
    disarmSeekRun_();   // QBX-538: an armed seek run is abandoned with the old run
    stampRun_ = runId;
    run_.store( runId, std::memory_order_seq_cst );
    // One read-modify-write: from here the consumer's claims are refused for
    // every older entry, and `claimed` is exactly what it claimed before.
    std::uint64_t c = claim_.load( std::memory_order_seq_cst );
    while( !claim_.compare_exchange_weak( c, claimWord( runId, (std::uint32_t)c ),
                                          std::memory_order_seq_cst ) ) {}
    const std::uint64_t h = head_.load( std::memory_order_relaxed );
    runStart_.store( h, std::memory_order_release );
    // The claim count is the low 32 bits of an entry index: lift it back
    // next to the write index (an entry index never runs 2^32 ahead of it).
    const std::uint32_t lo = (std::uint32_t)c;
    std::uint64_t claimed = ( h & ~0xffffffffull ) | lo;
    if( claimed > h ) claimed -= 0x100000000ull;
    std::uint64_t from = std::max( claimed, counted_ );
    const std::uint64_t floorIdx = h > cap_ ? h - cap_ : 0;   // never a slot reused
    if( from < floorIdx ) from = floorIdx;
    std::uint64_t frames = 0;
    if( depth_ != 0 )
        for( std::uint64_t i = from; i < h; ++i )
            frames += slots_[(std::size_t)( i % cap_ )].frames;
    counted_      = h;
    firstUnplayed = from;
    return frames;
}

// ---- QBX-538 (plan 61 §3.7): the seek run ---------------------------------

void twLiveMixRing::disarmSeekRun_()
{
    int st = 1;
    if( seekState_.compare_exchange_strong( st, 0, std::memory_order_seq_cst ) ) {
        stampRun_ = run_.load( std::memory_order_relaxed );
        return;
    }
    // Being adopted by the consumer right now: a few stores on the RT thread.
    while( st == 2 ) st = seekState_.load( std::memory_order_seq_cst );
    if( st == 3 ) (void)settleSeekRun();
}

void twLiveMixRing::beginSeekRun( std::uint64_t runId, std::uint64_t ticket )
{
    disarmSeekRun_();
    const std::uint64_t h = head_.load( std::memory_order_relaxed );
    seekRun_.store( runId, std::memory_order_relaxed );
    seekTicket_.store( ticket, std::memory_order_relaxed );
    seekStartIdx_ = h;
    stampRun_     = runId;
    runStart_.store( h, std::memory_order_release );   // the depth counts the seek run
    seekState_.store( 1, std::memory_order_seq_cst );
}

void twLiveMixRing::adoptSeek( std::uint64_t ticket, std::uint64_t clockSeq )
{
    int st = 1;
    if( seekTicket_.load( std::memory_order_relaxed ) == ticket &&
        seekState_.load( std::memory_order_seq_cst ) == 1 &&
        seekState_.compare_exchange_strong( st, 2, std::memory_order_seq_cst ) ) {
        // Re-read under state 2: the producer writes the fields only in 0 or 3.
        if( seekTicket_.load( std::memory_order_relaxed ) == ticket ) {
            const std::uint64_t r = seekRun_.load( std::memory_order_relaxed );
            run_.store( r, std::memory_order_seq_cst );
            std::uint64_t c = claim_.load( std::memory_order_seq_cst );
            while( !claim_.compare_exchange_weak( c, ( ( r & 0xffffffffull ) << 32 ) | ( c & 0xffffffffull ),
                                                  std::memory_order_seq_cst ) ) {}
            seekClaimedAtAdopt_.store( c, std::memory_order_relaxed );
            seekClockSeq_.store( clockSeq, std::memory_order_relaxed );
            seekState_.store( 3, std::memory_order_seq_cst );
        } else {
            seekState_.store( 1, std::memory_order_seq_cst );
        }
    }
    lastAdoptedTicket_.store( ticket, std::memory_order_release );
}

std::uint64_t twLiveMixRing::armedSeekRun() const
{
    const int st = seekState_.load( std::memory_order_seq_cst );
    return ( st == 1 || st == 2 ) ? seekRun_.load( std::memory_order_relaxed ) : 0;
}

bool twLiveMixRing::seekArmed() const
{
    return seekState_.load( std::memory_order_seq_cst ) != 0;
}

bool twLiveMixRing::seekAdopted( std::uint64_t &clockSeq ) const
{
    if( seekState_.load( std::memory_order_seq_cst ) != 3 ) return false;
    clockSeq = seekClockSeq_.load( std::memory_order_relaxed );
    return true;
}

std::uint64_t twLiveMixRing::settleSeekRun()
{
    if( seekState_.load( std::memory_order_seq_cst ) != 3 ) return 0;
    // QBX-530's count, over the OLD run's entries [claimed, seek run start).
    const std::uint64_t h  = seekStartIdx_;
    const std::uint32_t lo = (std::uint32_t)seekClaimedAtAdopt_.load( std::memory_order_relaxed );
    std::uint64_t claimed = ( h & ~0xffffffffull ) | lo;
    if( claimed > h ) claimed -= 0x100000000ull;
    std::uint64_t from = std::max( claimed, counted_ );
    const std::uint64_t now = head_.load( std::memory_order_relaxed );
    const std::uint64_t floorIdx = now > cap_ ? now - cap_ : 0;
    if( from < floorIdx ) from = floorIdx;
    std::uint64_t frames = 0;
    if( depth_ != 0 )
        for( std::uint64_t i = from; i < h; ++i )
            frames += slots_[(std::size_t)( i % cap_ )].frames;
    if( counted_ < h ) counted_ = h;
    seekState_.store( 0, std::memory_order_seq_cst );
    return frames;
}

bool twLiveMixRing::claimHead( std::uint64_t entryRun )
{
    const std::uint64_t t    = tail_.load( std::memory_order_relaxed );
    const std::uint32_t want = (std::uint32_t)( t + 1 );
    std::uint64_t c = claim_.load( std::memory_order_seq_cst );
    for( ;; ) {
        if( ( c >> 32 ) != ( entryRun & 0xffffffffull ) ) return false;
        if( (std::int32_t)( (std::uint32_t)c - want ) >= 0 ) return true;   // already claimed
        if( claim_.compare_exchange_weak( c, claimWord( entryRun, want ),
                                          std::memory_order_seq_cst ) )
            return true;
    }
}

void twLiveMixRing::noteStream( const twLiveStreamStats &s )
{
    if( s.summed )  summed_.fetch_add( s.summed, std::memory_order_relaxed );
    if( s.dropped ) dropped_.fetch_add( s.dropped, std::memory_order_relaxed );
    if( s.notYet )  notYet_.fetch_add( s.notYet, std::memory_order_relaxed );
    if( s.gated )   gated_.fetch_add( s.gated, std::memory_order_relaxed );
    if( s.starved ) misses_.fetch_add( s.starved, std::memory_order_relaxed );
    if( s.split )   split_.fetch_add( s.split, std::memory_order_relaxed );
    if( s.fluxHandoffs ) fluxHandoffs_.fetch_add( s.fluxHandoffs, std::memory_order_relaxed );
    if( s.framesSummed )
        delivered_.fetch_add( s.framesSummed, std::memory_order_relaxed );
    if( s.framesStarved )   // QBX-530
        starvedFrames_.fetch_add( s.framesStarved, std::memory_order_release );
}

void twLiveMixRing::noteOutcome( twLiveMixOutcome o )
{
    switch( o ) {
    case twLiveMixOutcome::Summed:            summed_.fetch_add( 1, std::memory_order_relaxed ); break;
    case twLiveMixOutcome::NoEntry:           misses_.fetch_add( 1, std::memory_order_relaxed ); break;
    case twLiveMixOutcome::PositionMismatch:  mismatches_.fetch_add( 1, std::memory_order_relaxed ); break;
    case twLiveMixOutcome::EpochNotYetFlipped:
    case twLiveMixOutcome::EpochResummed:     gated_.fetch_add( 1, std::memory_order_relaxed ); break;
    }
}

void twLiveMixRing::resetStats()
{
    committed_.store( 0, std::memory_order_relaxed );
    summed_.store( 0, std::memory_order_relaxed );
    mismatches_.store( 0, std::memory_order_relaxed );
    misses_.store( 0, std::memory_order_relaxed );
    gated_.store( 0, std::memory_order_relaxed );
    overruns_.store( 0, std::memory_order_relaxed );
    dropped_.store( 0, std::memory_order_relaxed );
    notYet_.store( 0, std::memory_order_relaxed );
    delivered_.store( 0, std::memory_order_relaxed );
    split_.store( 0, std::memory_order_relaxed );
    fluxHandoffs_.store( 0, std::memory_order_relaxed );
    holds_.store( 0, std::memory_order_relaxed );
    holdTimeouts_.store( 0, std::memory_order_relaxed );
}
