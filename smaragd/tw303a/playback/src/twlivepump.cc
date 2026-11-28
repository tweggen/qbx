#include "tw/playback/twlivepump.h"

#include "tw/core/twlog.h"
#include "tw/devices/midi_out_scheduler.h"
#include "tw/graph/tw_freeze_context.h"
#include "tw/graph/twcomponent.h"
#include "tw/pages/tw_output_page.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>

#if defined( _WIN32 )
#  include <windows.h>
#  include <avrt.h>
#endif

namespace {
// The idle wait between "nothing to do" (the ring is full, or the pace says the
// pump is a whole lead ahead) and the next attempt. The RT's DRAIN is the pacer,
// so this is a granularity rather than a schedule — but the granularity must be
// well inside `leadFrames - blockFrames`, or the pump wakes up BEHIND the clock.
//
// QBX-214. This used to be sleep_for(2 ms), budgeted for a 1024-frame block
// ("a ring 4 blocks deep … is ~85 ms of slack"). ASIO runs at 256 frames, where
// the plan's default lead is 2 blocks = 10.7 ms, and Windows returns a 2 ms
// sleep after its 15.6 ms tick (devices inv. 13 measured the same rounding for a
// condition_variable). Every nap therefore ended with the clock past the pump:
// one reposition per wake-up, and for an instrument a reset + chase + pre-roll
// per block — heard as "parts of the buffer intermixed". The PreciseWaiter's
// high-resolution timer waits what it is asked to; 1 ms rather than a deadline
// because a STOPPED pump has no clock to derive a deadline from.
constexpr std::int64_t kIdleWaitNs = 1000000;
}  // namespace

LiveGraphPump::LiveGraphPump( twLiveMixRing &ring, const twEngineClock &clock )
    : ring_( ring ), clock_( clock )
{
}

LiveGraphPump::~LiveGraphPump()
{
    stop();
}

void LiveGraphPump::setPlan( std::shared_ptr<const twLivePlan> plan )
{
    {
        std::lock_guard<std::mutex> lock( planMutex_ );
        plan_ = std::move( plan );
    }
    planGen_.fetch_add( 1, std::memory_order_release );
}

std::shared_ptr<const twLivePlan> LiveGraphPump::plan() const
{
    std::lock_guard<std::mutex> lock( planMutex_ );
    return plan_;
}

void LiveGraphPump::resetStats()
{
    blocks_.store( 0, std::memory_order_relaxed );
    repositions_.store( 0, std::memory_order_relaxed );
    catchUps_.store( 0, std::memory_order_relaxed );
    frozenMisses_.store( 0, std::memory_order_relaxed );
    shortfalls_.store( 0, std::memory_order_relaxed );
    ringFull_.store( 0, std::memory_order_relaxed );
    resyncFrames_.store( 0, std::memory_order_relaxed );
    resyncs_.store( 0, std::memory_order_relaxed );
    catchUpResyncFrames_.store( 0, std::memory_order_relaxed );
    forcedLateCatchUpFrames_.store( 0, std::memory_order_relaxed );
}

// --------------------------------------------------------------- the thread

void LiveGraphPump::start()
{
    if( running_.load( std::memory_order_acquire ) ) return;
    stopFlag_.store( false, std::memory_order_relaxed );
    stallSynced_ = false;   // QBX-320: no debt carried in from another run
    resyncDebt_  = 0;
    catchUpDebt_ = 0;       // QBX-323: likewise for skipped positions
    lateUntil_   = -1;
    lateReleased_ = false;
    waiter_.open();
    running_.store( true, std::memory_order_release );
    thread_ = std::thread( [this] { loop(); } );
}

// A pump that was never started returns at once; its waiter's handles (if any)
// are closed by ~PreciseWaiter.
void LiveGraphPump::stop()
{
    if( !running_.load( std::memory_order_acquire ) && !thread_.joinable() ) return;
    stopFlag_.store( true, std::memory_order_release );
    waiter_.wake();
    if( thread_.joinable() ) thread_.join();
    running_.store( false, std::memory_order_release );
    waiter_.close();
}

void LiveGraphPump::loop()
{
    // The two markers, in this order and once: markLiveThread() sets the
    // per-thread render policy to Never (a freezePage from here is silence plus
    // a counter, never a block on a mutex and a disk read) AND marks the log
    // sink non-blocking, exactly as the RT callback does.
    twRtThreadGuard::markLiveThread();

#if defined( _WIN32 )
    // Best-effort, exactly like WASAPIBackend's render thread. A pump that gets
    // preempted by a browser tab produces the same audio, late; MMCSS is what
    // stops "late" from being the common case.
    DWORD  mmcssIndex = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW( L"Pro Audio", &mmcssIndex );
#endif

    while( !stopFlag_.load( std::memory_order_acquire ) ) {
        // Fill the ring while there is room; the RT's drain paces us.
        bool produced = false;
        while( renderOneBlock() ) {
            produced = true;
            if( stopFlag_.load( std::memory_order_acquire ) ) break;
        }
        if( stopFlag_.load( std::memory_order_acquire ) ) break;
        (void)produced;
        waiter_.waitUntil( audio::MidiOutScheduler::hostNowNs() + kIdleWaitNs );
    }

#if defined( _WIN32 )
    if( mmcss ) AvRevertMmThreadCharacteristics( mmcss );
#endif
}

// ONE EXPLICIT REPOSITION, THROUGH THE PLAN (design D2/D4) -- never through the
// app, which is not on this thread and does not know when a block boundary is.
// A generator then resets, chases and pre-rolls on its next render; an effect
// starts a fresh contiguous run.
//
// It also opens a NEW RUN on the ring. Everything already queued describes the
// timeline we are abandoning, and the consumer's keep-the-future rule would
// hold it forever -- so the run id is bumped here and the consumer drops the
// stale entries on its next call, which is what unblocks the producer.
void LiveGraphPump::applyReposition( const twLivePlan &plan, offset_t want )
{
    nextPos_    = want;
    blockIndex_ = 0;
    repositionReq_.store( false, std::memory_order_release );
    repositions_.fetch_add( 1, std::memory_order_relaxed );
    ring_.setRun( ++runId_ );
    for( const twLiveTrackPlan &t : plan.tracks )
        for( const std::shared_ptr<audio::twPluginSlotProcessor> &sp : t.inserts )
            if( sp ) sp->forgetContinuity();
}

// ---------------------------------------------------------------- one block

bool LiveGraphPump::renderOneBlock()
{
    // The harness calls this on ITS thread, so the marker belongs here and not
    // only in loop(): the ownership guard identifies "the pump" by exactly this
    // per-thread flag, and a synchronous harness must be the pump for the
    // duration of the call or every render would be refused.
    twRtThreadGuard::markLiveThread();

    // --- adopt a new plan --------------------------------------------------
    const std::uint64_t gen = planGen_.load( std::memory_order_acquire );
    if( gen != heldGen_ ) {
        std::shared_ptr<const twLivePlan> next;
        {
            std::lock_guard<std::mutex> lock( planMutex_ );
            next = plan_;
        }
        // The OLD plan dies HERE, at the top of a block, with nothing of it in
        // flight — which is what "released after the pump's next block" means.
        held_    = std::move( next );
        heldGen_ = gen;

        // Per-plan state. Allocated ON ADOPTION, never inside a block.
        heldPages_.clear();
        pageBase_.clear();
        resultBuf_.clear();
        std::size_t nPages = 0, widest = 0;
        if( held_ ) {
            pageBase_.reserve( held_->tracks.size() );
            resultBuf_.assign( held_->tracks.size(), 0 );
            for( const twLiveTrackPlan &t : held_->tracks ) {
                pageBase_.push_back( nPages );
                nPages += t.frozenInputs.size();
                widest = std::max( widest, (std::size_t)t.channels );
            }
        }
        heldPages_.assign( nPages, nullptr );
        inPtrs_.assign( widest, nullptr );
        outPtrs_.assign( widest, nullptr );

        // THE RING MUST BE DEEP ENOUGH FOR THE PLAN's LEAD. Warned rather than
        // clamped: the ring is sized by openLive() and the lead by the plan
        // builder, and the symptom of a mismatch is a pump that idles with the
        // ring full while the RT starves, which reads as "the live lane does
        // not work" and nothing else.
        if( held_ && ring_.configured() &&
            ring_.depth() < held_->requiredRingDepth() && !loggedShallowRing_ ) {
            loggedShallowRing_ = true;
            TW_LOGW( "playback", "[live] ring is %u deep but the plan's lead of %lld "
                     "frames needs %u; the pump will idle short of its lead",
                     (unsigned)ring_.depth(), (long long)held_->leadFrames,
                     (unsigned)held_->requiredRingDepth() );
        }

        // THE TRANSPORT IS APPLIED FROM THE PLAN, once per adoption. The plan
        // builder decides it (design D2); pushing it through here is what makes
        // it impossible for the plan and the processors to disagree about
        // whether the transport is running, which they otherwise could for one
        // block after every rebuild. One bounded lock per processor, on a plan
        // swap, never inside a block.
        if( held_ )
            for( const twLiveTrackPlan &t : held_->tracks ) {
                audio::twLiveTransport tx = held_->transport;
                if( !t.sequenced ) {   // QBX-286: an arrangement's track
                    tx.feedEnabled      = false;
                    tx.holdAutomationAt = 0;
                }
                for( const std::shared_ptr<audio::twPluginSlotProcessor> &s : t.inserts )
                    if( s ) s->setLiveTransport( tx );
            }
        // POSITION STATE SURVIVES A SWAP. A plan is rebuilt for a fader move or
        // a device change as readily as for an arm, and forcing a reposition on
        // every rebuild would click for no reason. The FIRST adoption still
        // repositions, because havePos_ is false.
    }

    // --- clock stalls (QBX-320) ----------------------------------------------
    // Folded on every call, before anything can return, so a stall is counted
    // once however many calls idle after it. The debt is PAID below, right
    // before the inputs are pulled for a block that is actually rendered.
    {
        const std::uint64_t stalled = clock_.stalledFrames();
        if( !stallSynced_ ) {
            stallSeen_   = stalled;
            stallSynced_ = true;
        } else if( stalled > stallSeen_ ) {
            resyncDebt_ += stalled - stallSeen_;
            stallSeen_   = stalled;
            resyncs_.fetch_add( 1, std::memory_order_relaxed );
        }
    }

    const twLivePlan *plan = held_.get();
    if( !plan || plan->empty() ) return false;

    const length_t block = plan->blockFrames;
    if( block <= 0 ) return false;

    // --- the live clock and the pacing (design D2; review fix 2) -----------
    const bool playing = plan->transport.playing;
    // READ, do not consume: a request must survive a block we decide not to
    // render (a full ring, or a pace that says idle), or the app's explicit
    // "reposition now" is silently lost exactly when the ring is congested.
    const bool forced = repositionReq_.load( std::memory_order_acquire );

    bool     reposition = forced || !havePos_ || ( havePos_ && playing != wasPlaying_ );
    bool     catchUp    = false;
    offset_t want       = havePos_ ? nextPos_ : plan->stoppedAnchor;

    if( playing ) {
        const twEnginePosition p = clock_.read();
        if( p.valid() ) {
            lastSeq_ = p.seq;
            offset_t nf = (offset_t)p.nextFrame;
            if( nf < 0 ) nf = 0;
            const offset_t lead = plan->leadFrames;

            // TEST SEAM (QBX-323): be late on purpose. Idle -- render
            // nothing, so the RT drains the ring and the clock overtakes us --
            // until the clock has passed our own position by the frames asked
            // for; then fall through into the same decision a descheduled pump
            // meets when it wakes up.
            if( havePos_ ) {
                if( lateReqForTest_.load( std::memory_order_relaxed ) != 0 ) {
                    const std::int64_t late =
                        lateReqForTest_.exchange( 0, std::memory_order_acq_rel );
                    if( late > 0 ) lateUntil_ = nextPos_ + (offset_t)late;
                }
                if( lateUntil_ >= 0 ) {
                    if( nf < lateUntil_ ) return false;
                    lateUntil_    = -1;
                    lateReleased_ = true;
                }
            }

            if( !havePos_ ) {
                want = nf;
            } else if( nextPos_ < nf ) {
                const bool fromSeam = lateReleased_;
                // FELL BEHIND, or a seek forward past everything we covered.
                //
                // A LITTLE behind is a CATCH-UP (QBX-214): the same timeline,
                // reached late. Nothing is forgotten — a live-owned instrument
                // renders the skipped frames with the output discarded and keeps
                // every voice, an effect carries on — so lateness costs what it
                // costs any host after an xrun: the frames that were missed. A
                // reposition here used to cost an instrument reset + chase +
                // pre-roll, which is dearer than the block it was late for and
                // so invited the next late wake-up. Beyond the bound (a real
                // seek) re-rendering the gap would cost more than that, so it
                // stays a reposition.
                if( !reposition &&
                    nf - nextPos_ <= (offset_t)audio::twPluginSlotProcessor::kLiveCatchUpMaxFrames ) {
                    catchUp = true;
                    if( fromSeam )
                        forcedLateCatchUpFrames_.fetch_add( (std::uint64_t)( nf - nextPos_ ),
                                                            std::memory_order_relaxed );
                } else
                    reposition = true;
                want = nf;
            } else if( nextPos_ > nf + lead + (offset_t)block ) {
                // THE CLOCK MOVED BACK: a seek back or a loop wrap. What we
                // have rendered describes a future that no longer exists.
                reposition = true;
                want       = nf;
            } else if( forced ) {
                want = nf;
            }

            lateReleased_ = false;

            // THE PACE. Everything inside [nf, nf + lead) is covered; anything
            // beyond it is latency the user pays for nothing. Idle instead.
            const offset_t after = reposition ? want : nextPos_;
            if( after >= nf + lead ) {
                // Adopt the reposition decision even though we are not
                // rendering this block: the RT is ahead of us and the next
                // call must not count the same jump twice.
                if( reposition ) {
                    applyReposition( *plan, want );
                    havePos_    = true;
                    wasPlaying_ = playing;
                }
                return false;
            }
        } else if( !havePos_ ) {
            // The device has not published yet (twSpeaker defers the start
            // until the readahead is primed). Start from the locator; the first
            // real publication that disagrees is one reposition.
            want = plan->stoppedAnchor;
        }
    } else if( reposition ) {
        want = plan->stoppedAnchor;
    }

    // THE REPOSITION IS APPLIED BEFORE THE RING SLOT IS CLAIMED, so a full ring
    // cannot lose it. That matters most in exactly the case a reposition
    // creates: the ring is full of the run we are abandoning, and the run bump
    // inside applyReposition() is what tells the consumer to throw it away and
    // let the producer back in.
    if( reposition ) applyReposition( *plan, want );
    else if( catchUp ) {
        // No new RUN: everything still queued is behind `want`, and the
        // consumer drops wholly-behind entries itself (twlivering.cc). No
        // forgetContinuity(): the processors' own catch-up rule sees the jump.
        //
        // THE SKIPPED POSITIONS ARE OWED TO THE INPUT (QBX-323). The pump
        // pulls input only for the blocks it renders, and a catch-up renders
        // none for [nextPos_, want) -- while a streaming input kept arriving at
        // the device rate the whole time the pump was late. Without this the
        // input stays exactly that much deeper, and everything monitored from
        // it that much later, until disarm: inv. 16b's latency class, reached
        // without any clock stall. Paid below with the stall debt.
        catchUpDebt_ += (std::uint64_t)( want - nextPos_ );
        nextPos_ = want;
        catchUps_.fetch_add( 1, std::memory_order_relaxed );
    }

    float *dest = ring_.beginWrite();
    if( !dest ) {
        ringFull_.fetch_add( 1, std::memory_order_relaxed );
        return false;   // the RT is not draining: DROP, never block or grow
    }

    const offset_t pos = nextPos_;

    // --- resync the live input after a clock stall (QBX-320) ----------------
    // THE CLASS, not the trigger. While the clock stood still the pump, which
    // paces on it (inv. 16), idled -- and the device input did not: it kept
    // arriving at the device rate, so every input stream is now exactly the
    // stalled frames DEEPER than before, and everything monitored from it
    // would be that much late for the rest of the arm (QBX-318 mechanism B:
    // one 1024-frame block per stall, measured). Dropping exactly the stall
    // restores the depth, and therefore the latency, the input had before it.
    // A source that has not received the whole backlog yet pays what it has;
    // the rest stays owed to the next block. A plan with no streaming input
    // owes nothing.
    //
    // A CATCH-UP owes the same (QBX-323): the positions it skipped were never
    // pulled. Both debts are paid by one discard, the stall's first, and
    // counted apart.
    const std::uint64_t owed = resyncDebt_ + catchUpDebt_;
    if( owed > 0 ) {
        std::uint64_t paid = 0;
        bool          any  = false;
        for( const twLiveTrackPlan &t : plan->tracks ) {
            if( !t.input || !t.input->isStream() ) continue;
            const std::uint64_t got = (std::uint64_t)t.input->discard( (std::size_t)owed );
            paid = any ? std::min( paid, got ) : got;
            any  = true;
        }
        if( !any ) {
            resyncDebt_  = 0;
            catchUpDebt_ = 0;
        } else {
            paid = std::min( paid, owed );
            const std::uint64_t toStall = std::min( paid, resyncDebt_ );
            const std::uint64_t toCatch = paid - toStall;
            resyncDebt_  -= toStall;
            catchUpDebt_ -= toCatch;
            if( toStall ) resyncFrames_.fetch_add( toStall, std::memory_order_relaxed );
            if( toCatch ) catchUpResyncFrames_.fetch_add( toCatch, std::memory_order_relaxed );
        }
    }

    // --- the closure, children first ---------------------------------------
    for( std::size_t i = 0; i < plan->tracks.size(); ++i )
        renderTrack( *plan, (int)i, block, pos );

    // --- publish ------------------------------------------------------------
    const twLiveTrackPlan &top = plan->tracks[(std::size_t)plan->outputTrack];
    const float *src = plan->scratch( plan->outputTrack, resultBuf_[(std::size_t)plan->outputTrack] );
    const std::size_t stride = plan->scratchStride();
    const std::uint32_t ringCh    = ring_.channels();
    const std::size_t   ringFrames = (std::size_t)ring_.framesPerEntry();
    // The ring was sized for the DEVICE block and the plan for the same number,
    // but they are set by two different callers; clamping here is what makes a
    // disagreement a short block rather than a write past the slot.
    const std::size_t   n = std::min<std::size_t>( (std::size_t)block, ringFrames );
    for( std::uint32_t c = 0; c < ringCh; ++c ) {
        const idx_t sc = ( (idx_t)c < top.channels ) ? (idx_t)c : (idx_t)( top.channels - 1 );
        const float *s = src + (std::size_t)sc * stride;
        float       *d = dest + (std::size_t)c * ringFrames;
        std::copy( s, s + n, d );
    }
    ring_.commit( (std::int64_t)pos, (std::uint32_t)n, plan->flipEpoch,
                  plan->flipEpochPrime, playing );

    nextPos_ = pos + (offset_t)block;
    ++blockIndex_;
    havePos_    = true;
    wasPlaying_ = playing;
    lastPos_.store( pos, std::memory_order_relaxed );
    blocks_.fetch_add( 1, std::memory_order_relaxed );
    return true;
}

void LiveGraphPump::renderTrack( const twLivePlan &plan, int index, length_t frames,
                                 offset_t pos )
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
    for( idx_t c = 0; c < nch; ++c ) outPtrs_[(std::size_t)c] = sig + (std::size_t)c * stride;

    if( t.input ) {
        const std::size_t got =
            t.input->pull( outPtrs_.data(), (std::size_t)nch, (std::size_t)frames, pos );
        if( got < (std::size_t)frames )
            shortfalls_.fetch_add( 1, std::memory_order_relaxed );
    }

    // A folder's LIVE children, already rendered (the plan is topologically
    // ordered and finalize() proved it).
    for( int child : t.liveChildren ) {
        const twLiveTrackPlan &c0 = plan.tracks[(std::size_t)child];
        const float *csrc = plan.scratch( child, resultBuf_[(std::size_t)child] );
        if( !csrc ) continue;
        for( idx_t c = 0; c < nch; ++c ) {
            const idx_t sc = ( c < c0.channels ) ? c : (idx_t)( c0.channels - 1 );
            const float *s = csrc + (std::size_t)sc * stride;
            float       *d = sig + (std::size_t)c * stride;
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
    if( plan.transport.playing ) {
        for( std::size_t k = 0; k < t.frozenInputs.size(); ++k ) {
            if( !sumFrozenInput( index, k, t.frozenInputs[k], sig, stride, nch, frames, pos ) )
                frozenMisses_.fetch_add( 1, std::memory_order_relaxed );
        }
    }

    // 2. THE INSERTS, block-wise, in slot order. Every call is `positional`, so
    //    the processor's own continuity check is the reposition mechanism.
    for( const std::shared_ptr<audio::twPluginSlotProcessor> &s : t.inserts ) {
        if( !s ) continue;
        const float *const *in = nullptr;
        float *dst = plan.scratch( index, 1 - cur );
        if( !dst ) break;
        for( idx_t c = 0; c < nch; ++c ) {
            inPtrs_[(std::size_t)c]  = sig + (std::size_t)c * stride;
            outPtrs_[(std::size_t)c] = dst + (std::size_t)c * stride;
        }
        in = inPtrs_.data();
        s->render( in, outPtrs_.data(), frames, pos, /*positional=*/true, plan.sampleRate );
        cur = 1 - cur;
        sig = dst;
    }

    // 3. THE FADER — the same twGainStage arithmetic a frozen page gets, over
    //    the Envelope the plan snapshotted. In place: applyGain allows it.
    for( idx_t c = 0; c < nch; ++c ) {
        float *ch = sig + (std::size_t)c * stride;
        // Channel and width are REQUIRED (proposal 49 T5): the plan's pan is
        // per channel, and this is the call that would otherwise have panned
        // both channels with channel 0's gain.
        twGainStage::applyGain( ch, ch, frames, pos, t.gain, c, nch );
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

    resultBuf_[(std::size_t)index] = cur;
}

bool LiveGraphPump::sumFrozenInput( int trackIndex, std::size_t inputIndex,
                                    const std::shared_ptr<twComponent> &comp,
                                    float *dst, std::size_t stride, idx_t channels,
                                    length_t frames, offset_t pos )
{
    if( !comp || !dst ) return false;

    const std::size_t slot    = pageBase_[(std::size_t)trackIndex] + inputIndex;
    bool              complete = true;
    length_t          done     = 0;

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
        std::shared_ptr<twOutputPage> &kept = heldPages_[slot];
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
