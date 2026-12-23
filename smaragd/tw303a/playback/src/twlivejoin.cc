#include "tw/playback/twlivejoin.h"

#include "tw/core/twlog.h"
#include "tw/playback/twliveplan.h"
#include "tw/plugins/twpluginslotproc.h"

#include <algorithm>

twLiveJoin::twLiveJoin( const twLivePlan &plan, const std::vector<char> &mask, std::vector<int> roots,
                        offset_t from, offset_t want, const twLiveRenderState &pumpRs,
                        std::atomic<std::uint64_t> *preRolls,
                        std::atomic<std::uint64_t> *preRollTracks,
                        std::atomic<std::uint64_t> *preRollFrames,
                        std::atomic<std::uint64_t> *preRollReruns,
                        std::vector<Rechase> rechase )
    : mask_( mask ),
      roots_( std::move( roots ) ),
      from_( from < want ? from : want ),
      want_( want ),
      block_( plan.blockFrames > 0 ? plan.blockFrames : 1 ),
      margin_( 3 + (int)( ( (length_t)plan.fadeFrames + ( plan.blockFrames > 0 ? plan.blockFrames : 1 ) - 1 ) /
                          ( plan.blockFrames > 0 ? plan.blockFrames : 1 ) ) ),
      rate_( plan.sampleRate ),
      preRolls_( preRolls ), preRollTracks_( preRollTracks ), preRollFrames_( preRollFrames ),
      preRollReruns_( preRollReruns )
{
    // Allocated HERE, on the pump, in the call that adopts the kept plan
    // (the tail's handOff() allocates the same way): the window the pump
    // reads once the worker has caught up is the margin plus a few blocks.
    cap_ = (length_t)( margin_ + 4 ) * block_;
    mask_.resize( plan.tracks.size(), 0 );
    for( int r : roots_ ) {
        const idx_t ch = ( r >= 0 && (std::size_t)r < plan.tracks.size() )
                             ? std::max<idx_t>( plan.tracks[(std::size_t)r].channels, 1 ) : 1;
        rootCh_.push_back( ch );
        buf_.emplace_back( (std::size_t)ch * (std::size_t)cap_, 0.0f );
    }
    for( std::size_t ti = 0; ti < plan.tracks.size(); ++ti ) {
        if( !mask_[ti] ) continue;
        for( const std::shared_ptr<audio::twPluginSlotProcessor> &sp : plan.tracks[ti].inserts )
            if( sp ) procs_.push_back( sp.get() );
    }
    // QBX-482: the re-chases' buffers and the worker's scratch for them.
    rechase_ = std::move( rechase );
    std::size_t widest = 1;
    for( Rechase &r : rechase_ ) {
        if( r.channels < 1 ) r.channels = 1;
        rbuf_.emplace_back( (std::size_t)r.channels * (std::size_t)cap_, 0.0f );
        widest = std::max<std::size_t>( widest, (std::size_t)r.channels );
        if( r.proc ) widest = std::max<std::size_t>( widest, (std::size_t)std::max<idx_t>( r.proc->channelCount(), 1 ) );
    }
    if( !rechase_.empty() ) {
        rscratch_.assign( widest * (std::size_t)block_, 0.0f );
        rptrs_.assign( widest, nullptr );
    }
    // QBX-488: the per-re-chase lag (retargetRechase()) and the drop flags.
    rlag_.reset( new std::atomic<std::uint32_t>[rechase_.size() > 0 ? rechase_.size() : 1] );
    rdrop_.reset( new std::atomic<char>[rechase_.size() > 0 ? rechase_.size() : 1] );
    rlagDone_.assign( rechase_.size(), 0u );
    for( std::size_t e = 0; e < rechase_.size(); ++e ) {
        rlag_[e].store( rechase_[e].lag, std::memory_order_relaxed );
        rdrop_[e].store( 0, std::memory_order_relaxed );
        rlagDone_[e] = rechase_[e].lag;
    }
    nTracks_ = plan.tracks.size();
    tdrop_.reset( new std::atomic<char>[nTracks_ > 0 ? nTracks_ : 1] );
    for( std::size_t i = 0; i < nTracks_; ++i ) tdrop_[i].store( 0, std::memory_order_relaxed );
    rs_.pump         = false;
    rs_.frozenMisses = &frozenMisses_;
    rs_.shortfalls   = &shortfalls_;
    rs_.adopt( &plan );
    // The masked tracks' frozen-input state goes with them (the slots line
    // up: `pumpRs` was adopted for this same plan), as at a tail's hand-off.
    if( pumpRs.pageBase.size() == rs_.pageBase.size() )
        for( std::size_t ti = 0; ti < plan.tracks.size(); ++ti ) {
            if( !mask_[ti] ) continue;
            for( std::size_t k = 0; k < plan.tracks[ti].frozenInputs.size(); ++k ) {
                const std::size_t slot = rs_.pageBase[ti] + k;
                if( slot >= rs_.heldPages.size() || slot >= pumpRs.heldPages.size() ) continue;
                rs_.heldPages[slot]      = pumpRs.heldPages[slot];
                rs_.fadeFromOffset[slot] = pumpRs.fadeFromOffset[slot];
                rs_.fadeDone[slot]       = pumpRs.fadeDone[slot];
            }
        }
    pos_       = from_;
    restarts0_ = audio::twPluginSlotProcessor::restartsHonoured();
    written_.store( want_, std::memory_order_release );
    pumpAt_.store( want_, std::memory_order_release );
}

twLiveJoin::~twLiveJoin() = default;

void twLiveJoin::cancel()
{
    int s = state_.load( std::memory_order_acquire );
    while( s == (int)State::Running &&
           !state_.compare_exchange_weak( s, (int)State::Cancelled, std::memory_order_seq_cst ) ) {}
}

void twLiveJoin::dropRechase( std::size_t e )
{
    if( e < rechase_.size() ) rdrop_[e].store( 1, std::memory_order_seq_cst );
}

void twLiveJoin::dropTrack( std::size_t ti )
{
    if( ti < nTracks_ ) tdrop_[ti].store( 1, std::memory_order_seq_cst );
}

void twLiveJoin::retargetRechase( std::size_t e, std::uint32_t lag )
{
    if( e >= rechase_.size() ) return;
    if( rlag_[e].exchange( lag, std::memory_order_acq_rel ) != lag )
        retargets_.fetch_add( 1, std::memory_order_relaxed );
}

bool twLiveJoin::copyRoot( std::size_t r, offset_t pos, length_t n, float *dst,
                           std::size_t stride, bool running ) const
{
    const State st = state();
    if( r >= buf_.size() || !dst || n <= 0 ||
        !( st == State::Complete || ( running && st == State::Running ) ) )
        return false;
    const offset_t w = written();
    if( pos < want_ || pos + (offset_t)n > w || pos < w - (offset_t)cap_ ) return false;
    const idx_t       ch  = rootCh_[r];
    const std::size_t cap = (std::size_t)cap_;
    for( idx_t c = 0; c < ch; ++c ) {
        const float *ring = buf_[r].data() + (std::size_t)c * cap;
        float       *d    = dst + (std::size_t)c * stride;
        std::size_t  at   = (std::size_t)( pos % (offset_t)cap );
        const std::size_t first = std::min<std::size_t>( (std::size_t)n, cap - at );
        std::copy( ring + at, ring + at + first, d );
        if( first < (std::size_t)n ) std::copy( ring, ring + ( (std::size_t)n - first ), d + first );
    }
    return true;
}

bool twLiveJoin::copyRechase( std::size_t e, offset_t pos, length_t n, float *dst,
                              std::size_t stride, bool running ) const
{
    const State st = state();
    if( e >= rbuf_.size() || !dst || n <= 0 ||
        !( st == State::Complete || ( running && st == State::Running ) ) )
        return false;
    const offset_t w = written();
    if( pos < want_ || pos + (offset_t)n > w || pos < w - (offset_t)cap_ ) return false;
    const idx_t       ch  = rechase_[e].channels;
    const std::size_t cap = (std::size_t)cap_;
    for( idx_t c = 0; c < ch; ++c ) {
        const float *ring = rbuf_[e].data() + (std::size_t)c * cap;
        float       *d    = dst + (std::size_t)c * stride;
        std::size_t  at   = (std::size_t)( pos % (offset_t)cap );
        const std::size_t first = std::min<std::size_t>( (std::size_t)n, cap - at );
        std::copy( ring + at, ring + at + first, d );
        if( first < (std::size_t)n ) std::copy( ring, ring + ( (std::size_t)n - first ), d + first );
    }
    return true;
}

bool twLiveJoin::workerStep( const twLivePlan &plan )
{
    // The protocol of twLiveTail::renderBlock(): busy first, THEN the state,
    // both seq_cst, so a canceller that reads busy_ false after its store
    // knows this block will not start (idle()).
    busy_.store( true, std::memory_order_seq_cst );
    struct Idle { std::atomic<bool> &b; ~Idle() { b.store( false, std::memory_order_seq_cst ); } } idle{ busy_ };
    if( state() != State::Running ) return false;

    const length_t B   = block_;
    const bool     pre = pos_ < want_;
    length_t       n   = pre ? (length_t)std::min<offset_t>( (offset_t)B, want_ - pos_ ) : B;
    // ON THE PUMP'S GRID. The frontier is where the pump's own render takes
    // over, so it must be a position the pump renders a block at: the pump
    // steps by whole blocks from the block it last named, and a catch-up of
    // its own moves that grid - a shorter block here puts the frontier back
    // on it.
    if( !pre ) {
        const offset_t d = ( ( pumpAt_.load( std::memory_order_acquire ) - pos_ ) % (offset_t)B +
                             (offset_t)B ) % (offset_t)B;
        if( d != 0 ) n = (length_t)d;
    }
    // QBX-488: a hand-back tail playing part of this job renders on the
    // pump's grid (it was handed off at a pump block), so the same frontier
    // is a block boundary of both.

    // The arriving tracks, children first (the plan's order), exactly as the
    // pump would have rendered them: in the pre-roll, its chain pre-roll's
    // mode (inv. 24); from `want` on, its block. The first render of each
    // processor is its reposition (the pump forgot their continuity when it
    // posted the job): a generator resets, chases and pre-rolls HERE.
    // QBX-488: not a track dropped from the job (an arrival that left the
    // plan: the freeze path's again).
    for( std::size_t i = 0; i < plan.tracks.size() && i < mask_.size(); ++i )
        if( mask_[i] && !trackDropped( i ) )
            twlive::renderLiveTrack( rs_, plan, (int)i, n, pos_, nullptr, 0, pre ? &mask_ : nullptr );

    // QBX-482 (playback inv. 33): the re-chased staying generators, each
    // ALONE at its new lag (no pass-through: the pump adds the track's own
    // input where it would have rendered it). Their first render here is
    // their reposition - the pump forgot their continuity when it posted the
    // job - so the reset, the chase and the pre-roll are made HERE.
    if( !pre && !rechase_.empty() ) {
        const std::size_t cap = (std::size_t)cap_;
        for( std::size_t e = 0; e < rechase_.size(); ++e ) {
            const Rechase &r = rechase_[e];
            if( !r.proc || rechaseDropped( e ) ) continue;
            // QBX-488: A RETARGET. The pump adopted a plan that shrank this
            // generator's lag while the job ran (D moved back: the latent
            // member that moved it left). Its material moves FORWARD by the
            // difference: rendered through here (the live catch-up, output
            // discarded - plugins inv. 45a's mechanism, past its bound, as
            // the pump's excused catch-up), not reset and chased again. A
            // generator not chased yet (its first render here is its
            // reposition) simply chases at the new lag.
            const std::uint32_t lag = rlag_[e].load( std::memory_order_acquire );
            if( lag != rlagDone_[e] ) {
                if( lag < rlagDone_[e] )
                    (void)r.proc->catchUpLive( pos_, plan.sampleRate, lag,
                                               (length_t)( rlagDone_[e] - lag ) );
                rlagDone_[e] = lag;
            }
            const std::size_t ch = rptrs_.size();
            for( std::size_t c = 0; c < ch; ++c ) rptrs_[c] = rscratch_.data() + c * (std::size_t)B;
            std::fill( rscratch_.begin(), rscratch_.end(), 0.0f );
            r.proc->render( nullptr, rptrs_.data(), n, pos_, /*positional=*/true, plan.sampleRate,
                            nullptr, nullptr, 0, nullptr, 0, lag );
            for( idx_t c = 0; c < r.channels; ++c ) {
                const float *s = rscratch_.data() + (std::size_t)c * (std::size_t)B;
                float *ring = rbuf_[e].data() + (std::size_t)c * cap;
                const std::size_t at    = (std::size_t)( pos_ % (offset_t)cap );
                const std::size_t first = std::min<std::size_t>( (std::size_t)n, cap - at );
                std::copy( s, s + first, ring + at );
                if( first < (std::size_t)n ) std::copy( s + first, s + n, ring );
            }
        }
    }

    if( !pre ) {
        const std::size_t stride = plan.scratchStride();
        const std::size_t cap    = (std::size_t)cap_;
        for( std::size_t r = 0; r < roots_.size(); ++r ) {
            const int          ti  = roots_[r];
            const float       *src = plan.scratch( ti, rs_.resultBuf[(std::size_t)ti] );
            const idx_t        ch  = rootCh_[r];
            for( idx_t c = 0; c < ch; ++c ) {
                float *ring = buf_[r].data() + (std::size_t)c * cap;
                const std::size_t at    = (std::size_t)( pos_ % (offset_t)cap );
                const std::size_t first = std::min<std::size_t>( (std::size_t)n, cap - at );
                if( !src ) {
                    std::fill( ring + at, ring + at + first, 0.0f );
                    if( first < (std::size_t)n ) std::fill( ring, ring + ( (std::size_t)n - first ), 0.0f );
                    continue;
                }
                const float *s = src + (std::size_t)c * stride;
                std::copy( s, s + first, ring + at );
                if( first < (std::size_t)n ) std::copy( s + first, s + n, ring );
            }
        }
    }
    pos_ += (offset_t)n;
    frames_.fetch_add( (std::uint64_t)n, std::memory_order_relaxed );
    blocks_.fetch_add( 1, std::memory_order_relaxed );

    if( pre && pos_ >= want_ ) {
        // QBX-476 (inv. 25), on the worker: a restart honoured inside the
        // pre-roll emptied a latent effect the earlier blocks had filled, so
        // the set forgets continuity, its insert bypass lines forget the
        // timeline they were just fed, and the pre-roll runs again - twice
        // at most, then it stands, counted in the pump's preRollReruns().
        if( audio::twPluginSlotProcessor::restartsHonoured() != restarts0_ && pass_ < 2 ) {
            ++pass_;
            if( preRollReruns_ ) preRollReruns_->fetch_add( 1, std::memory_order_relaxed );
            TW_LOGD( "playback", "[live] join: a restart landed inside the pre-roll over "
                     "[%lld, %lld); running it again", (long long)from_, (long long)want_ );
            for( std::size_t ti = 0; ti < plan.tracks.size() && ti < mask_.size(); ++ti ) {
                if( !mask_[ti] ) continue;
                for( const std::shared_ptr<audio::twPluginSlotProcessor> &sp : plan.tracks[ti].inserts )
                    if( sp ) sp->forgetContinuity();
            }
            for( std::size_t i = 0; i < plan.delayLineCount(); ++i ) {
                twLivePlan::DelayLine *l = plan.delayLine( i );
                if( l && l->slot >= 0 && l->track >= 0 && (std::size_t)l->track < mask_.size() &&
                    mask_[(std::size_t)l->track] )
                    l->timeline = 0;
            }
            pos_       = from_;
            restarts0_ = audio::twPluginSlotProcessor::restartsHonoured();
            return true;
        }
        std::uint64_t tracks = 0;
        for( char m : mask_ ) if( m ) ++tracks;
        if( preRolls_ )      preRolls_->fetch_add( 1, std::memory_order_relaxed );
        if( preRollTracks_ ) preRollTracks_->fetch_add( tracks, std::memory_order_relaxed );
        if( preRollFrames_ ) preRollFrames_->fetch_add( (std::uint64_t)( want_ - from_ ),
                                                        std::memory_order_relaxed );
    }
    if( pos_ <= want_ ) return true;

    written_.store( pos_, std::memory_order_release );
    // CAUGHT UP: `marginBlocks` past the block the pump renders now, so the
    // pump - which renders about one block per device block while this
    // renders many - finds every block it still needs from the buffer, and
    // the block at the frontier is its own render, continuing each run.
    // QBX-488: a hand-back tail playing part of the job renders at most
    // twLiveTail::kJoinAheadBlocks (3) past the pump, inside the margin, so
    // the frontier is ahead of both consumers.
    const offset_t at = pumpAt_.load( std::memory_order_acquire );
    bool done = pos_ >= at + (offset_t)margin_ * (offset_t)B;
    // GIVING UP: more than the 4 s cap behind the pump (slower than
    // realtime, it would never catch up); the pump takes the tracks back
    // late and their own continuity rule (a reposition) decides.
    if( !done && rate_ > 0 &&
        at - pos_ > (offset_t)rate_ * (offset_t)audio::twPluginSlotProcessor::kMaxPreRollSeconds ) {
        gaveUp_.store( true, std::memory_order_release );
        done = true;
    }
    if( done ) {
        int expect = (int)State::Running;
        state_.compare_exchange_strong( expect, (int)State::Complete, std::memory_order_seq_cst );
        return false;
    }
    return true;
}
