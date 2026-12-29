#include "tw/playback/twliverender.h"

#include "tw/graph/twcomponent.h"
#include "tw/pages/tw_output_page.h"

#include <algorithm>

void twLiveRenderState::adopt( const twLivePlan *plan )
{
    heldPages.clear();
    pageBase.clear();
    resultBuf.clear();
    std::size_t nPages = 0, widest = 0;
    if( plan ) {
        pageBase.reserve( plan->tracks.size() );
        resultBuf.assign( plan->tracks.size(), 0 );
        for( const twLiveTrackPlan &t : plan->tracks ) {
            pageBase.push_back( nPages );
            nPages += t.frozenInputs.size();
            widest = std::max( widest, (std::size_t)t.channels );
        }
    }
    heldPages.assign( nPages, nullptr );
    inPtrs.assign( widest, nullptr );
    outPtrs.assign( widest, nullptr );
    fadeFromOffset.assign( nPages, 0 );
    fadeDone.assign( nPages, plan ? plan->fadeFrames : 0u );
    fadeScratch.assign( plan ? 2u * widest * (std::size_t)std::max<length_t>( plan->blockFrames, 0 )
                             : 0u, 0.0f );
}

namespace {

// QBX-442 (plugins inv. 72, playback inv. 24): a latent insert's D13 bypass
// line, read back as the insert's INPUT HISTORY. The line is fed the insert's
// input after every render, so before the render of the block at P its newest
// frames are [P - n, P). Only what belongs to the current timeline is offered
// (DelayLine::timeline). Lives on the stack for one render() call.
class BypassLineHistory final : public audio::twLiveInputHistory {
public:
    explicit BypassLineHistory( const twLivePlan::DelayLine &l ) : l_( l ) {}
    length_t frames() const override
    {
        if( !l_.buf || l_.cap == 0 ) return 0;
        return (length_t)std::min<std::uint64_t>( l_.timeline, (std::uint64_t)l_.cap );
    }
    void read( sample_t *const *dst, idx_t channels, length_t back, length_t n ) const override
    {
        const std::size_t cap = l_.cap;
        for( idx_t c = 0; c < channels; ++c ) {
            sample_t *d = dst[c];
            if( !d ) continue;
            if( c >= l_.channels || !l_.buf || cap == 0 || back <= 0 ||
                (std::size_t)back > cap ) {
                std::fill( d, d + n, 0.0f );
                continue;
            }
            const float *ring = l_.buf + (std::size_t)c * cap;
            // QBX-493: a frame older than what the line holds is silence and
            // its ring memory is not read (a pooled ring is not zero-filled).
            const std::uint64_t held = std::min<std::uint64_t>( l_.timeline, (std::uint64_t)cap );
            std::size_t r = ( l_.write + cap - (std::size_t)back ) % cap;
            for( length_t i = 0; i < n; ++i ) {
                const std::uint64_t age = (std::uint64_t)( back - i );
                d[i] = age <= held ? ring[r] : 0.0f;
                if( ++r == cap ) r = 0;
            }
        }
    }
private:
    const twLivePlan::DelayLine &l_;
};

}  // namespace

namespace twlive {

void renderLiveTrack( twLiveRenderState &rs, const twLivePlan &plan, int index,
                      length_t frames, offset_t pos,
                      const float *const *tailBlock, idx_t tailCh,
                      const std::vector<char> *preRoll )
{
    const twLiveTrackPlan &t = plan.tracks[(std::size_t)index];
    const idx_t       nch    = t.channels;
    const std::size_t stride = plan.scratchStride();

    int    cur = 0;
    float *sig = plan.scratch( index, cur );
    if( !sig ) return;

    // 1. THE SOURCE. Zeroed first so every path below is a SUM and a missing
    //    input is silence rather than the previous block's audio.
    std::fill( sig, sig + (std::size_t)nch * stride, 0.0f );
    for( idx_t c = 0; c < nch; ++c ) rs.outPtrs[(std::size_t)c] = sig + (std::size_t)c * stride;

    // QBX-454: the tail worker never pulls an input (twLiveRenderState::pump).
    // QBX-442: nor does a chain pre-roll (the stream is the RT's blocks').
    if( t.input && rs.pump && !preRoll ) {
        // PROPOSAL 60 M10: a POSITIONAL source (the metronome) is pulled where
        // its sound leaves the plan D late (twLiveTrackPlan::inputOffset); a
        // stream ignores the position. QBX-428: across a MOVED offset (a
        // change of D) the source is told where the read was and where the
        // move began, so it can keep each beat once and whole.
        twLivePositionalMove *mv = nullptr;
        if( t.positional && t.key != 0 )
            for( twLivePositionalMove &m : rs.posMoves )
                if( m.key == t.key ) { mv = &m; break; }
        std::size_t got;
        if( mv ) {
            if( !mv->begun ) { mv->at = pos; mv->begun = true; }
            got = t.input->pullAcrossMove( rs.outPtrs.data(), (std::size_t)nch,
                                           (std::size_t)frames, pos, mv->to, mv->from, mv->at );
        } else {
            const offset_t at = t.positional ? pos + (offset_t)t.inputOffset : pos;
            got = t.input->pull( rs.outPtrs.data(), (std::size_t)nch, (std::size_t)frames, at );
        }
        if( got < (std::size_t)frames && rs.shortfalls )
            rs.shortfalls->fetch_add( 1, std::memory_order_relaxed );
    }

    // A folder's LIVE children, already rendered (the plan is topologically
    // ordered and finalize() proved it), each already through its own
    // alignment line (proposal 60 M10, step 5 below).
    //
    // QBX-454: the PUMP skips a child the tail worker renders (plan.tailMask)
    // and sums the worker's pre-rendered block in its place, at the one track
    // that sums the departing members (plan.tailParent) - the same unity sum,
    // the same channel clamp, so the output is what it would have been.
    for( int child : t.liveChildren ) {
        if( rs.pump && plan.isTailMember( child ) ) continue;
        // QBX-460: a child the join worker renders is not the pump's; while it
        // waits it is silence, once the worker caught up its buffered block.
        // QBX-488: on the TAIL WORKER too, for a departing arrival whose
        // job still runs (its tail's own joinMask; empty on the join worker).
        if( (std::size_t)child < rs.joinMask.size() && rs.joinMask[(std::size_t)child] ) {
            const float *jb = ( !preRoll && (std::size_t)child < rs.joinBlk.size() )
                                  ? rs.joinBlk[(std::size_t)child] : nullptr;
            if( jb ) {
                const idx_t jch = plan.tracks[(std::size_t)child].channels;
                for( idx_t c = 0; c < nch; ++c ) {
                    const idx_t sc = ( c < jch ) ? c : (idx_t)( jch - 1 );
                    const float *s = jb + (std::size_t)sc * rs.joinStride;
                    float       *d = sig + (std::size_t)c * stride;
                    for( length_t i = 0; i < frames; ++i ) d[i] += s[i];
                }
            }
            continue;
        }
        if( preRoll && ( (std::size_t)child >= preRoll->size() || !(*preRoll)[(std::size_t)child] ) )
            continue;
        const twLiveTrackPlan &c0 = plan.tracks[(std::size_t)child];
        const float *csrc = plan.scratch( child, rs.resultBuf[(std::size_t)child] );
        if( !csrc ) continue;
        for( idx_t c = 0; c < nch; ++c ) {
            const idx_t sc = ( c < c0.channels ) ? c : (idx_t)( c0.channels - 1 );
            const float *s = csrc + (std::size_t)sc * stride;
            float       *d = sig + (std::size_t)c * stride;
            for( length_t i = 0; i < frames; ++i ) d[i] += s[i];
        }
    }
    if( rs.pump && !preRoll && tailBlock && tailCh > 0 && index == plan.tailParent ) {
        for( idx_t c = 0; c < nch; ++c ) {
            const idx_t sc = ( c < tailCh ) ? c : (idx_t)( tailCh - 1 );
            const float *s = tailBlock[(std::size_t)sc];
            if( !s ) continue;
            float *d = sig + (std::size_t)c * stride;
            for( length_t i = 0; i < frames; ++i ) d[i] += s[i];
        }
    }

    // A folder's UNARMED children, out of their FROZEN ROOT PAGES, by position.
    //
    // ONLY WHILE PLAYING (design D2: stopped => no root page, nothing sequenced
    // sounds). Stopped, `pos` is the virtual counter from plan.stoppedAnchor and
    // the RT outputs `out = ring`, so summing these here is the ARRANGEMENT
    // PLAYING ON AFTER STOP - the folder's unarmed children, and under Closure
    // every unarmed top-level track. The plan keeps the list either way: it is
    // what SLiveMonitor::pumpDemands warms at the locator, so the start of play
    // finds the pages already there.
    //
    // PROPOSAL 60 M10: each is read at pos + frozenOffsets[k], so its material
    // leaves the plan D late, aligned with the live children (D3); a read
    // offset the adopted plan moved is crossfaded from the old one (D12).
    if( plan.transport.playing && preRoll ) {
        // QBX-442: the chain pre-roll reads its frozen inputs plainly - no
        // retained page (the block's own is kept), no crossfade state
        // advanced, no miss counted (a page not there yet is silence here).
        for( std::size_t k = 0; k < t.frozenInputs.size(); ++k ) {
            if( !rs.frozenMute.empty() ) {   // QBX-492
                const std::size_t ms = rs.pageBase[(std::size_t)index] + k;
                if( ms < rs.frozenMute.size() && rs.frozenMute[ms] ) continue;
            }
            const offset_t x = k < t.frozenOffsets.size() ? (offset_t)t.frozenOffsets[k] : 0;
            (void)sumFrozenInput( rs, index, k, t.frozenInputs[k], sig, stride, nch, frames,
                                  pos + x, false );
        }
    } else if( plan.transport.playing ) {
        const std::uint32_t N = plan.fadeFrames;
        for( std::size_t k = 0; k < t.frozenInputs.size(); ++k ) {
            const offset_t x = k < t.frozenOffsets.size() ? (offset_t)t.frozenOffsets[k] : 0;
            const std::size_t slot = rs.pageBase[(std::size_t)index] + k;
            if( slot < rs.frozenMute.size() && rs.frozenMute[slot] ) continue;   // QBX-492
            bool ok = true;
            if( slot < rs.fadeDone.size() && rs.fadeDone[slot] < N &&
                rs.fadeScratch.size() >= 2u * (std::size_t)nch * stride ) {
                float *nb = rs.fadeScratch.data();
                float *ob = nb + (std::size_t)nch * stride;
                std::fill( nb, nb + 2u * (std::size_t)nch * stride, 0.0f );
                ok = sumFrozenInput( rs, index, k, t.frozenInputs[k], nb, stride, nch, frames, pos + x );
                (void)sumFrozenInput( rs, index, k, t.frozenInputs[k], ob, stride, nch, frames,
                                      pos + (offset_t)rs.fadeFromOffset[slot], false );
                const std::uint32_t d0 = rs.fadeDone[slot];
                for( idx_t c = 0; c < nch; ++c ) {
                    const float *ns = nb + (std::size_t)c * stride;
                    const float *os = ob + (std::size_t)c * stride;
                    float       *d  = sig + (std::size_t)c * stride;
                    for( length_t i = 0; i < frames; ++i ) {
                        float v = ns[i];
                        if( d0 + (std::uint32_t)i < N ) {
                            // o + t(n - o): equal reads blend to exactly the read.
                            const float tt = (float)( d0 + (std::uint32_t)i ) / (float)N;
                            v = os[i] + tt * ( ns[i] - os[i] );
                        }
                        d[i] += v;
                    }
                }
                rs.fadeDone[slot] = (std::uint32_t)std::min<std::uint64_t>(
                    N, (std::uint64_t)d0 + (std::uint64_t)frames );
            } else {
                ok = sumFrozenInput( rs, index, k, t.frozenInputs[k], sig, stride, nch, frames, pos + x );
            }
            if( !ok && rs.frozenMisses ) rs.frozenMisses->fetch_add( 1, std::memory_order_relaxed );
        }
    }

    // 2. THE INSERTS, block-wise, in slot order. Every call is `positional`, so
    //    the processor's own continuity check is the reposition mechanism.
    //
    //    PROPOSAL 60 M10 / D13: A BYPASSED LATENT INSERT KEEPS ITS LATENCY here
    //    too. The processor's bypass is an UNDELAYED copy, so a latent insert's
    //    line is fed its input on every block and, while the slot is bypassed,
    //    its output is that input `latency` frames back: a bypass toggle moves
    //    no live path and re-aligns nothing (proposal 60 inv. 8).
    for( std::size_t si = 0; si < t.inserts.size(); ++si ) {
        const std::shared_ptr<audio::twPluginSlotProcessor> &s = t.inserts[si];
        if( !s ) continue;
        const float *const *in = nullptr;
        float *dst = plan.scratch( index, 1 - cur );
        if( !dst ) break;
        for( idx_t c = 0; c < nch; ++c ) {
            rs.inPtrs[(std::size_t)c]  = sig + (std::size_t)c * stride;
            rs.outPtrs[(std::size_t)c] = dst + (std::size_t)c * stride;
        }
        in = rs.inPtrs.data();
        // QBX-426 (proposal 60 D10): the slot's Lin, so its parameter lanes
        // are built at pos - Lin, on the material it is processing -- the
        // frozen insert's render(..., automationLag) (M4). 0 for a plan that
        // never ran computeLatency(), and for every slot with no latent
        // insert in front of it: the pre-QBX-426 call.
        const std::uint32_t lag = si < t.insertLin.size() ? t.insertLin[si] : 0u;
        // QBX-442 (plugins inv. 72): a latent insert's bypass line holds its
        // input history, which the slot reads back if this block starts a
        // fresh run of it. Not in a chain pre-roll: the line's newest frames
        // there are the block's, not the ones before the pre-roll position.
        twLivePlan::DelayLine *bl = plan.findDelayLine( index, (int)si );
        // QBX-482 (playback inv. 33): an insert the join worker holds for a
        // re-chase is not rendered here - its output is the pass-through
        // plus the worker's buffered block (or nothing while it waits).
        // QBX-488: on the TAIL WORKER too - a departing generator whose
        // re-chase still runs on the join worker (the tail's own subst).
        twLiveRenderState::InsertSubst *sub = nullptr;
        if( !rs.subst.empty() )
            for( twLiveRenderState::InsertSubst &e : rs.subst )
                if( e.track == index && e.slot == (int)si ) { sub = &e; break; }
        if( sub && !sub->render ) {
            for( idx_t c = 0; c < nch; ++c ) {
                const float *s = sig + (std::size_t)c * stride;
                float       *d = dst + (std::size_t)c * stride;
                std::copy( s, s + (std::size_t)frames, d );
                if( sub->blk && !preRoll ) {
                    const float *b = sub->blk + (std::size_t)c * sub->stride;
                    for( length_t i = 0; i < frames; ++i ) d[i] += b[i];
                }
            }
        } else if( bl && !preRoll ) {
            const BypassLineHistory hist( *bl );
            s->render( in, rs.outPtrs.data(), frames, pos, /*positional=*/true, plan.sampleRate,
                       nullptr, nullptr, 0, nullptr, 0, lag, &hist );
        } else {
            s->render( in, rs.outPtrs.data(), frames, pos, /*positional=*/true, plan.sampleRate,
                       nullptr, nullptr, 0, nullptr, 0, lag );
        }
        // QBX-492: the join worker keeps an arriving generator's own output
        // (output minus the pass-through) for its history.
        if( !rs.taps.empty() && !preRoll && !( sub && !sub->render ) )
            for( twLiveRenderState::InsertTap &tp : rs.taps ) {
                if( tp.track != index || tp.slot != (int)si || !tp.dst ) continue;
                for( idx_t c = 0; c < nch; ++c ) {
                    const float *o = dst + (std::size_t)c * stride;
                    const float *s0 = sig + (std::size_t)c * stride;
                    float       *d = tp.dst + (std::size_t)c * tp.stride;
                    for( length_t i = 0; i < frames; ++i ) d[i] = o[i] - s0[i];
                }
                tp.hit = true;
                break;
            }
        // QBX-482: a generator handed back before its fade-in was done
        // finishes it here, on its own contribution only (the pass-through,
        // the track's other material, is never faded).
        if( sub && sub->render && !preRoll && sub->rampDone < sub->rampN ) {
            const std::uint32_t d0 = sub->rampDone, N = sub->rampN;
            for( idx_t c = 0; c < nch; ++c ) {
                const float *s0 = sig + (std::size_t)c * stride;
                float       *d  = dst + (std::size_t)c * stride;
                for( length_t i = 0; i < frames && d0 + (std::uint32_t)i < N; ++i )
                    d[i] = s0[i] + ( d[i] - s0[i] ) * ( (float)( d0 + (std::uint32_t)i ) / (float)N );
            }
            sub->rampDone = (std::uint32_t)std::min<std::uint64_t>( N, (std::uint64_t)d0 + (std::uint64_t)frames );
        }
        if( bl ) {
            if( s->bypassDelayFrames() > 0 ) {
                // The copy the bypass made IS the input: delay it in place.
                twLivePlan::runDelayLine( *bl, rs.outPtrs.data(), nch, frames );
            } else if( rs.fadeScratch.size() >= (std::size_t)nch * stride ) {
                // Keep the line's history: feed it the input, drop its output.
                float *tmp = rs.fadeScratch.data();
                for( idx_t c = 0; c < nch; ++c ) {
                    std::copy( sig + (std::size_t)c * stride,
                               sig + (std::size_t)c * stride + (std::size_t)frames,
                               tmp + (std::size_t)c * stride );
                    rs.outPtrs[(std::size_t)c] = tmp + (std::size_t)c * stride;
                }
                twLivePlan::runDelayLine( *bl, rs.outPtrs.data(), nch, frames );
            }
        }
        cur = 1 - cur;
        sig = dst;
    }

    // 3. THE FADER — the same twGainStage arithmetic a frozen page gets, over
    //    the Envelope the plan snapshotted. In place: applyGain allows it.
    //
    //    QBX-426 (proposal 60 D10, M5's rule): evaluated at the MATERIAL's
    //    position, pos - faderLin (the track's live path), as the frozen gain
    //    stage evaluates at P - Lin: a volume, mute or pan step lands on the
    //    frame of material it was written for, behind a latent chain too.
    const offset_t curvePos = pos - (offset_t)t.faderLin;
    for( idx_t c = 0; c < nch; ++c ) {
        float *ch = sig + (std::size_t)c * stride;
        // Channel and width are REQUIRED (proposal 49 T5): the plan's pan is
        // per channel, and this is the call that would otherwise have panned
        // both channels with channel 0's gain.
        twGainStage::applyGain( ch, ch, frames, curvePos, t.gain, c, nch );
    }

    // 4. THE CHANNEL MAP. Empty is the identity, which is every track today, so
    //    the common case copies nothing.
    if( !t.channelMap.empty() ) {
        float *dst = plan.scratch( index, 1 - cur );
        if( dst ) {
            for( idx_t c = 0; c < nch; ++c ) {
                idx_t sc = ( c < (idx_t)t.channelMap.size() ) ? t.channelMap[(std::size_t)c] : c;
                if( sc < 0 ) sc = 0;
                if( sc > nch - 1 ) sc = (idx_t)( nch - 1 );
                const float *s = sig + (std::size_t)sc * stride;
                std::copy( s, s + (std::size_t)frames, dst + (std::size_t)c * stride );
            }
            cur = 1 - cur;
        }
    }

    // 5. PROPOSAL 60 M10: THE ALIGNMENT LINE (D3, D14). A track whose live
    //    path is shorter than its parent's latest live child is delayed by the
    //    difference before the parent sums it, with constrain on or off.
    if( twLivePlan::DelayLine *al = plan.findDelayLine( index, -1 ) ) {
        float *res = plan.scratch( index, cur );
        if( res ) {
            for( idx_t c = 0; c < nch; ++c ) rs.outPtrs[(std::size_t)c] = res + (std::size_t)c * stride;
            twLivePlan::runDelayLine( *al, rs.outPtrs.data(), nch, frames );
        }
    }

    rs.resultBuf[(std::size_t)index] = cur;
}

bool sumFrozenInput( twLiveRenderState &rs, int trackIndex, std::size_t inputIndex,
                     const std::shared_ptr<twComponent> &comp, float *dst,
                     std::size_t stride, idx_t channels, length_t frames, offset_t pos,
                     bool keep )
{
    if( !comp || !dst ) return false;

    const std::size_t slot    = rs.pageBase[(std::size_t)trackIndex] + inputIndex;
    bool              complete = true;
    length_t          done     = 0;

    // PROPOSAL 60 M10: a read position below 0 is silence (the backing read
    // D late, before the timeline's start), and complete: nothing is missing.
    if( pos < 0 ) {
        done = (length_t)std::min<offset_t>( (offset_t)frames, -pos );
        if( done >= frames ) return true;
    }
    std::shared_ptr<twOutputPage> scratchKept;

    while( done < frames ) {
        const offset_t p    = pos + done;
        const offset_t page = ( p < 0 ) ? 0
                                        : ( p / (offset_t)twOutputPage::FRAME_CAPACITY )
                                              * (offset_t)twOutputPage::FRAME_CAPACITY;
        const length_t take = std::min<length_t>(
            frames - done,
            (length_t)( twOutputPage::FRAME_CAPACITY - (std::size_t)( p - page ) ) );

        // TRY-LOCK ONLY. A blocking read here would put the pump behind a
        // readahead worker holding the cache; a miss is silence for this input
        // this block, which reads as a dropout and is counted.
        std::shared_ptr<twOutputPage> pg = comp->getPageIfExists( page );
        if( pg && pg->getValidAspects() == 0 ) pg.reset();   // allocated, not frozen
        std::shared_ptr<twOutputPage> &kept = keep ? rs.heldPages[slot] : scratchKept;
        if( !pg && kept && kept->startPosition == page ) {
            // Keep the previous page, exactly as twLevelProbe does: a page that
            // is momentarily locked has not stopped existing.
            pg = kept;
        }
        if( pg ) kept = pg;

        if( !pg ) {
            complete = false;
            done += take;
            continue;
        }

        const std::size_t off   = (std::size_t)( p - pg->startPosition );
        const std::size_t avail = ( pg->validFrames > off ) ? ( pg->validFrames - off ) : 0;
        const length_t    n     = std::min<length_t>( take, (length_t)avail );
        if( n < take ) complete = false;

        for( idx_t c = 0; c < channels; ++c ) {
            const float *s = pg->channelPtr( twPageClampChannel( *pg, c ) ) + off;
            float       *d = dst + (std::size_t)c * stride + (std::size_t)done;
            for( length_t i = 0; i < n; ++i ) d[i] += s[i];
        }
        done += take;
    }
    return complete;
}

}  // namespace twlive
