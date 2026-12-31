#include "tw/playback/twlivejoin.h"

#include "tw/core/twlog.h"
#include "tw/playback/twliveplan.h"
#include "tw/plugins/twpluginslotproc.h"

#include <algorithm>
#include <chrono>
#include <limits>
#include <thread>

namespace {
constexpr offset_t kNoRamp = std::numeric_limits<offset_t>::min();
std::atomic<long> g_joins{ 0 };      // QBX-501: live members (the leak gate)
std::atomic<long> g_jobs{ 0 };       // QBX-501: live jobs

const twLiveJoin::Known *findKnown( const std::vector<twLiveJoin::Known> *k,
                                    const audio::twPluginSlotProcessor *p )
{
    if( !k ) return nullptr;
    for( const twLiveJoin::Known &e : *k ) if( e.proc == p ) return &e;
    return nullptr;
}
}

twLiveJoin::twLiveJoin( const twLivePlan &plan, const std::vector<char> &mask, std::vector<int> roots,
                        offset_t from, offset_t want, const twLiveRenderState &pumpRs,
                        std::atomic<std::uint64_t> *preRolls,
                        std::atomic<std::uint64_t> *preRollTracks,
                        std::atomic<std::uint64_t> *preRollFrames,
                        std::atomic<std::uint64_t> *preRollReruns,
                        std::vector<Rechase> rechase, bool pending,
                        const std::vector<Known> *known,
                        std::vector<audio::twPluginSlotProcessor *> forget )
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
    g_joins.fetch_add( 1, std::memory_order_relaxed );
    if( pending ) state_.store( (int)State::Pending, std::memory_order_relaxed );
    forget_ = std::move( forget );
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
    // QBX-505 (plan 61 M6): each root's buffer is its OUTPUT RECORD - a
    // STREAM record (a sum: no material offset), indexed by the block
    // position the pump plays, whose run starts at `want` (below: once the
    // rechases are known too). Written only by the join worker, read through
    // the frontier it publishes (written()).
    rrec_.resize( roots_.size() );
    {
        idx_t widestRoot = 1;
        for( std::size_t r = 0; r < roots_.size(); ++r ) {
            twLiveOutputRecord &o = rrec_[r];
            o.key      = ( roots_[r] >= 0 && (std::size_t)roots_[r] < plan.tracks.size() )
                             ? plan.tracks[(std::size_t)roots_[r]].key : 0u;
            o.domain   = twLiveOutputRecord::Domain::Stream;
            o.channels = rootCh_[r];
            o.cap      = (std::size_t)cap_;
            o.buf      = buf_[r].data();
            o.restartAt( want_ );
            widestRoot = std::max<idx_t>( widestRoot, rootCh_[r] );
        }
        rootPtrs_.assign( (std::size_t)widestRoot, nullptr );
    }
    for( std::size_t ti = 0; ti < plan.tracks.size(); ++ti ) {
        if( !mask_[ti] ) continue;
        for( const std::shared_ptr<audio::twPluginSlotProcessor> &sp : plan.tracks[ti].inserts )
            if( sp ) procs_.push_back( sp.get() );
    }
    // QBX-482: the re-chases' buffers and the worker's scratch for them.
    rechase_ = std::move( rechase );
    // QBX-492: the ARRIVING generators - every live-owned generator on a
    // track the worker renders - whose lag a later plan may move.
    for( std::size_t ti = 0; ti < plan.tracks.size(); ++ti ) {
        if( !mask_[ti] ) continue;
        const twLiveTrackPlan &t = plan.tracks[ti];
        for( std::size_t k = 0; k < t.inserts.size(); ++k ) {
            const std::shared_ptr<audio::twPluginSlotProcessor> &sp = t.inserts[k];
            if( !sp ) continue;
            // QBX-501: a processor the pump knows (a take-over) is not asked.
            const Known *kn = findKnown( known, sp.get() );
            if( kn ? !kn->gen : ( !sp->isGenerator() || !sp->liveOwned() ) ) continue;
            Arrival a;
            a.proc     = sp.get();
            a.mproc    = sp.get();
            a.track    = (int)ti;
            a.slot     = (int)k;
            a.channels = std::max<idx_t>( t.channels, 1 );
            a.pch      = kn && kn->ch > 0 ? kn->ch : std::max<idx_t>( sp->channelCount(), 1 );
            arr_.push_back( a );
        }
    }
    std::size_t widest = 1;
    for( Rechase &r : rechase_ ) {
        if( r.channels < 1 ) r.channels = 1;
        rbuf_.emplace_back( (std::size_t)r.channels * (std::size_t)cap_, 0.0f );
        // QBX-505 (plan 61 M6, N3): the re-chase's OWN record of the block
        // the consumer plays - the history replay, the seam crossfade and
        // the fade-in assembled by the job - a STREAM record like a root's,
        // apart from the generator's material history (hrec_).
        twLiveOutputRecord o;
        o.key      = (std::uint64_t)(std::uintptr_t)r.proc.get();
        o.domain   = twLiveOutputRecord::Domain::Stream;
        o.channels = r.channels;
        o.cap      = (std::size_t)cap_;
        o.buf      = rbuf_.back().data();
        o.restartAt( want_ );
        crec_.push_back( std::move( o ) );
        widest = std::max<std::size_t>( widest, (std::size_t)r.channels );
        if( r.proc && r.procCh <= 0 ) r.procCh = std::max<idx_t>( r.proc->channelCount(), 1 );
        if( r.proc ) widest = std::max<std::size_t>( widest, (std::size_t)std::max<idx_t>( r.procCh, 1 ) );
    }
    for( const Arrival &a : arr_ ) {
        widest = std::max<std::size_t>( widest, (std::size_t)a.channels );
        widest = std::max<std::size_t>( widest, (std::size_t)std::max<idx_t>( a.pch, 1 ) );
    }
    const std::size_t G = rechase_.size() + arr_.size();
    if( G > 0 ) {
        // QBX-503: wide enough for a shrink's skipped range in the slot's own
        // chunks (bringForward_()'s `piece`), and for a block.
        rstride_ = std::max<length_t>( block_, audio::twPluginSlotProcessor::kChunkFrames );
        rscratch_.assign( widest * (std::size_t)rstride_, 0.0f );
        rptrs_.assign( widest, nullptr );
        // QBX-490: each generator's HISTORY (its output by material
        // position) and the seam's scratch - here, with the rest of the job.
        fade_    = plan.fadeFrames;
        histCap_ = std::max<length_t>( cap_, (length_t)std::max( plan.sampleRate, 1 ) * kHistorySeconds );
        xscratch_.assign( widest * (std::size_t)block_, 0.0f );
        oscratch_.assign( widest * (std::size_t)block_, 0.0f );
        hptrs_.assign( widest, nullptr );
        wptrs_.assign( widest, nullptr );
        // QBX-504 (plan 61 M5): each generator's history is its OWN-OUTPUT
        // RECORD, in the MATERIAL domain, over storage allocated here.
        for( std::size_t g = 0; g < G; ++g )
            hist_.emplace_back( (std::size_t)genCh_( g ) * (std::size_t)histCap_, 0.0f );
        hrec_.resize( G );
        for( std::size_t g = 0; g < G; ++g ) {
            twLiveOutputRecord &h = hrec_[g];
            h.key      = (std::uint64_t)(std::uintptr_t)genProc_( g );
            h.domain   = twLiveOutputRecord::Domain::Material;
            h.channels = genCh_( g );
            h.cap      = (std::size_t)histCap_;
            h.buf      = hist_[g].data();
        }
    }
    chased_.assign( G, 0 );
    hwritten_.assign( G, 0 );
    rampFrom_.assign( G, kNoRamp );
    xOld_.assign( G, -1 );
    xDone_.assign( G, 0u );
    glagDone_.assign( G, 0u );
    // QBX-488: the per-re-chase lag (retargetRechase()) and the drop flags.
    rlag_.reset( new std::atomic<std::uint32_t>[rechase_.size() > 0 ? rechase_.size() : 1] );
    rdrop_.reset( new std::atomic<char>[rechase_.size() > 0 ? rechase_.size() : 1] );
    for( std::size_t e = 0; e < rechase_.size(); ++e ) {
        rlag_[e].store( rechase_[e].lag, std::memory_order_relaxed );
        rdrop_[e].store( 0, std::memory_order_relaxed );
        glagDone_[e] = rechase_[e].lag;
    }
    // QBX-492: the arriving generators' lags, their blocks, and the worker's
    // subst / tap entries for them (off until used).
    alag_.reset( new std::atomic<std::uint32_t>[arr_.size() > 0 ? arr_.size() : 1] );
    held_.assign( arr_.size(), 0 );
    for( std::size_t a = 0; a < arr_.size(); ++a ) {
        const twLiveTrackPlan &t = plan.tracks[(std::size_t)arr_[a].track];
        const std::uint32_t lag = (std::size_t)arr_[a].slot < t.insertLin.size()
                                      ? t.insertLin[(std::size_t)arr_[a].slot] : 0u;
        alag_[a].store( lag, std::memory_order_relaxed );
        glagDone_[rechase_.size() + a] = lag;
        abuf_.emplace_back( (std::size_t)arr_[a].channels * (std::size_t)block_, 0.0f );
    }
    nTracks_ = plan.tracks.size();
    tdrop_.reset( new std::atomic<char>[nTracks_ > 0 ? nTracks_ : 1] );
    for( std::size_t i = 0; i < nTracks_; ++i ) tdrop_[i].store( 0, std::memory_order_relaxed );
    rs_.pump         = false;
    rs_.frozenMisses = &frozenMisses_;
    rs_.shortfalls   = &shortfalls_;
    rs_.adopt( &plan );
    rs_.subst.assign( arr_.size(), twLiveRenderState::InsertSubst{} );
    rs_.taps.assign( arr_.size(), twLiveRenderState::InsertTap{} );
    nSlots_ = rs_.heldPages.size();
    fmute_.reset( new std::atomic<char>[nSlots_ > 0 ? nSlots_ : 1] );
    for( std::size_t i = 0; i < nSlots_; ++i ) fmute_[i].store( 0, std::memory_order_relaxed );
    rs_.frozenMute.assign( nSlots_, 0 );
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

twLiveJoin::~twLiveJoin() { g_joins.fetch_sub( 1, std::memory_order_relaxed ); }

long twLiveJoin::instancesForTest() { return g_joins.load( std::memory_order_relaxed ); }

void twLiveJoin::cancel()
{
    int s = state_.load( std::memory_order_acquire );
    while( ( s == (int)State::Running || s == (int)State::Pending ) &&
           !state_.compare_exchange_weak( s, (int)State::Cancelled, std::memory_order_seq_cst ) ) {}
}

bool twLiveJoin::claim()
{
    int expect = (int)State::Pending;
    if( state_.compare_exchange_strong( expect, (int)State::Running, std::memory_order_seq_cst ) )
        return true;
    return expect == (int)State::Running;
}

void twLiveJoin::knownProcs( std::vector<Known> &out ) const
{
    out.clear();
    for( const audio::twPluginSlotProcessor *p : procs_ ) {
        Known k;
        k.proc = p;
        const int a = arrivalIndex( p );
        k.gen = a >= 0;
        k.ch  = a >= 0 ? arr_[(std::size_t)a].pch : 0;
        out.push_back( k );
    }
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

void twLiveJoin::muteFrozen( std::size_t ti, std::size_t k )
{
    if( ti >= rs_.pageBase.size() ) return;
    const std::size_t slot = rs_.pageBase[ti] + k;
    if( slot < nSlots_ ) fmute_[slot].store( 1, std::memory_order_release );
}

void twLiveJoin::retargetArrival( std::size_t a, std::uint32_t lag )
{
    if( a >= arr_.size() ) return;
    if( alag_[a].exchange( lag, std::memory_order_acq_rel ) != lag )
        retargets_.fetch_add( 1, std::memory_order_relaxed );
}

audio::twPluginSlotProcessor *twLiveJoin::genProc_( std::size_t g ) const
{
    if( g < rechase_.size() ) return rechase_[g].proc.get();
    g -= rechase_.size();
    return g < arr_.size() ? arr_[g].mproc : nullptr;
}

idx_t twLiveJoin::genCh_( std::size_t g ) const
{
    if( g < rechase_.size() ) return rechase_[g].channels;
    g -= rechase_.size();
    return g < arr_.size() ? arr_[g].channels : 1;
}

std::atomic<std::uint32_t> &twLiveJoin::genLag_( std::size_t g )
{
    return g < rechase_.size() ? rlag_[g] : alag_[g - rechase_.size()];
}

bool twLiveJoin::reopen()
{
    if( gaveUp() ) return false;
    inStep_.store( false, std::memory_order_release );
    reopened_.store( true, std::memory_order_release );
    int expect = (int)State::Complete;
    if( state_.compare_exchange_strong( expect, (int)State::Running, std::memory_order_seq_cst ) )
        return true;
    return expect == (int)State::Running;
}

// QBX-490: render re-chase `e`'s generator forward, from where its run is,
// to material `to` (exclusive), into its history. Each call continues the
// slot's run (startPos - lag is exactly where it ended), so the slot never
// sees a reposition here - but at the first one, its chase. At most `piece`
// frames per render (0: a block). QBX-503: a shrink's skipped range is
// rendered in the slot's own chunks (kChunkFrames), the calls the live
// catch-up it replaces made.
void twLiveJoin::bringForward_( std::size_t e, const twLivePlan &plan, offset_t to, std::uint32_t lag,
                                length_t piece )
{
    audio::twPluginSlotProcessor *proc = genProc_( e );
    twLiveOutputRecord &h = hrec_[e];
    const std::size_t B   = (std::size_t)rstride_;
    const offset_t    P   = (offset_t)std::min<length_t>( piece > 0 ? piece : block_, rstride_ );
    // The run is at the record's frontier: each render continues it and
    // appends at the frontier, the material it rendered (O4).
    while( h.frontier < to ) {
        const length_t k = (length_t)std::min<offset_t>( P, to - h.frontier );
        const std::size_t ch = rptrs_.size();
        for( std::size_t c = 0; c < ch; ++c ) {
            rptrs_[c] = rscratch_.data() + c * B;
            wptrs_[c] = rptrs_[c];
        }
        std::fill( rscratch_.begin(), rscratch_.end(), 0.0f );
        proc->render( nullptr, rptrs_.data(), k, h.frontier + (offset_t)lag, /*positional=*/true,
                      plan.sampleRate, nullptr, nullptr, 0, nullptr, 0, lag );
        writeHistory_( e, wptrs_.data(), k );
    }
}

// QBX-504: THE HISTORY'S ONE WRITE - `n` frames of generator e's own output,
// the material at its record's frontier (worker thread, the job's member).
void twLiveJoin::writeHistory_( std::size_t e, const float *const *src, length_t n )
{
    hrec_[e].write( src, genCh_( e ), n );
    hwritten_[e] += (std::uint64_t)n;
}

// QBX-490: material [m0, m0 + n) of re-chase `e` from its history. Material
// it never rendered (before its chase, or older than the history) is
// silence; with `ramp`, the frames after such a hole fade in over the
// plan's crossfade (rampFrom_).
void twLiveJoin::readHistory_( std::size_t e, offset_t m0, length_t n, float *dst, std::size_t stride,
                               bool ramp )
{
    const idx_t gch = genCh_( e );
    for( idx_t c = 0; c < gch; ++c ) hptrs_[(std::size_t)c] = dst + (std::size_t)c * stride;
    // The record's material read (O6): a frame outside [floor, frontier) is
    // MISSING - silence, counted. The fade-in after such a hole is the
    // job's seam assembly (rampFrom_), not the record's (plan 61 N3).
    const std::uint64_t missing = (std::uint64_t)hrec_[e].readMaterial( m0, n, hptrs_.data(), gch );
    if( ramp && rampFrom_[e] != kNoRamp && fade_ > 0 ) {
        const offset_t r0 = rampFrom_[e];
        for( idx_t c = 0; c < gch; ++c ) {
            float *d = hptrs_[(std::size_t)c];
            for( length_t i = 0; i < n; ++i ) {
                const offset_t m = m0 + (offset_t)i;
                if( m >= r0 && m - r0 < (offset_t)fade_ ) d[i] *= (float)( m - r0 ) / (float)fade_;
            }
        }
    }
    if( ramp && missing ) missingFrames_.fetch_add( missing, std::memory_order_relaxed );
}

// QBX-490 / QBX-492: generator g's block [pos_, pos_ + n) at the lag the job
// holds for it now, from its history (inv. 36 (b)); `out` planar, block_
// apart. Its first render here is its reposition (re-chases: the pump forgot
// their continuity when it posted the job). True when it is in step after
// the block (its run where the next block reads, no seam in progress).
bool twLiveJoin::heldBlock_( std::size_t e, const twLivePlan &plan, length_t n, float *out )
{
    audio::twPluginSlotProcessor *proc = genProc_( e );
    const idx_t gch = genCh_( e );
    const length_t B = block_;
    const std::uint32_t lag   = genLag_( e ).load( std::memory_order_acquire );
    const offset_t      need0 = pos_ - (offset_t)lag;
    if( !chased_[e] ) {
        // Its first render here is its reposition (the pump forgot
        // its continuity when it posted the job): the reset, the
        // chase and the pre-roll are made HERE, at the lag the job
        // holds now - a retarget before the chase costs nothing.
        chased_[e]   = 1;
        hrec_[e].restartAt( need0 );
        glagDone_[e] = lag;
    } else if( lag != glagDone_[e] ) {
        // QBX-488: A RETARGET that SHRANK the lag (D moved back): the
        // material moves FORWARD by the difference, rendered through
        // below, not reset and chased again. QBX-503 (plan 61 A5): with
        // its output KEPT in the history, so a later grow replays it.
        // QBX-490: one that GREW it (another member's latent arm):
        // the material moves BACK by the difference. No reset, no
        // second chase: the generator holds its run while the block
        // plays the difference again from its history, and the seam
        // crossfades from the old run's continuation (as a growing
        // alignment delay repeats its difference once, dec11a35).
        if( lag > glagDone_[e] ) {
            xOld_[e]  = pos_ - (offset_t)glagDone_[e];
            xDone_[e] = 0;
            const offset_t floor = hrec_[e].floor;
            rampFrom_[e] = need0 < floor ? floor : kNoRamp;
            regrows_.fetch_add( 1, std::memory_order_relaxed );
            TW_LOGD( "playback", "[live] join: a held generator's lag grew %u -> %u at %lld; it "
                     "holds its run and plays %lld frames again from its history",
                     (unsigned)glagDone_[e], (unsigned)lag, (long long)pos_,
                     (long long)( hrec_[e].frontier - need0 ) );
        }
        glagDone_[e] = lag;
    }
    if( need0 > hrec_[e].frontier ) {
        // QBX-503 (plan 61 A5, `rechase-shrink-skipped-material-kept`): A
        // SHRINK'S SKIPPED RANGE KEEPS ITS MATERIAL. Within the live
        // catch-up's bound (catchUpLive()'s own test: the slot's run ends
        // where the job says, and the gap is forward and no longer than
        // it) the generator is BROUGHT FORWARD through the range, its output
        // written into the history at its material position - in the
        // slot's own chunks, the calls the catch-up made, so its run after
        // the range is the catch-up's. Until QBX-503 the catch-up DISCARDED
        // it and the history kept, at those ring indices, the frames of one
        // ring length earlier (or zeros): a later grow played them as
        // history. Beyond the bound (the slot declines), as before: the
        // history starts again at need0 (below it is MISSING: silence and a
        // fade-in) and the slot's own rule repositions it at the block.
        // QBX-535: with the LIVE SOURCE HELD BACK through the range, as the
        // catch-up never collected it: a live event mapped before this block
        // lands at the block's first frame (the live source clamps it there),
        // not in the skipped range nobody hears.
        if( proc->catchUpLiveAccepts( pos_, plan.sampleRate, lag,
                                      (length_t)( need0 - hrec_[e].frontier ) ) ) {
            proc->holdLiveEvents( true );
            bringForward_( e, plan, need0, lag, audio::twPluginSlotProcessor::kChunkFrames );
            proc->holdLiveEvents( false );
        } else {
            hrec_[e].restartAt( need0 );
        }
    }
    const offset_t matBefore = hrec_[e].frontier;
    // The seam's old run reads ahead of the new one.
    const bool     seam = xOld_[e] >= 0 && xDone_[e] < fade_;
    const length_t xk   = seam ? (length_t)std::min<std::uint64_t>( (std::uint64_t)n,
                                                                    (std::uint64_t)( fade_ - xDone_[e] ) )
                               : 0;
    offset_t to = need0 + (offset_t)n;
    if( seam ) to = std::max<offset_t>( to, xOld_[e] + (offset_t)xk );
    bringForward_( e, plan, to, lag );
    readHistory_( e, need0, n, out, (std::size_t)B, /*ramp=*/true );
    if( need0 < matBefore )
        heldFrames_.fetch_add( (std::uint64_t)std::min<offset_t>( (offset_t)n, matBefore - need0 ),
                               std::memory_order_relaxed );
    if( seam ) {
        readHistory_( e, xOld_[e], xk, xscratch_.data(), (std::size_t)B, /*ramp=*/false );
        for( idx_t c = 0; c < gch; ++c ) {
            float       *o = out + (std::size_t)c * (std::size_t)B;
            const float *x = xscratch_.data() + (std::size_t)c * (std::size_t)B;
            for( length_t i = 0; i < xk; ++i ) {
                const float gg = (float)( xDone_[e] + (std::uint32_t)i ) / (float)fade_;
                o[i] = x[i] * ( 1.0f - gg ) + o[i] * gg;
            }
        }
        xDone_[e] += (std::uint32_t)xk;
        xOld_[e]  += (offset_t)xk;
        if( xDone_[e] >= fade_ ) xOld_[e] = -1;
    }
    // In step once its run is where the next block reads.
    return !( hrec_[e].frontier != pos_ + (offset_t)n - (offset_t)lag || xOld_[e] >= 0 );
}

// QBX-505 (plan 61 M6): the consumers read a root's or a re-chase's record
// through the frontier the worker published (written()), from the job's run
// start `want` - never at or after it, never a block the ring has lapped.
bool twLiveJoin::copyRoot( std::size_t r, offset_t pos, length_t n, float *dst,
                           std::size_t stride, bool running ) const
{
    const State st = state();
    if( r >= rrec_.size() || !dst || n <= 0 ||
        !( st == State::Complete || ( running && st == State::Running ) ) )
        return false;
    return rrec_[r].readAhead( pos, n, dst, stride, rootCh_[r], want_, written(), true ) == n;
}

bool twLiveJoin::copyRechase( std::size_t e, offset_t pos, length_t n, float *dst,
                              std::size_t stride, bool running ) const
{
    const State st = state();
    if( e >= crec_.size() || !dst || n <= 0 ||
        !( st == State::Complete || ( running && st == State::Running ) ) )
        return false;
    return crec_[e].readAhead( pos, n, dst, stride, rechase_[e].channels, want_, written(),
                               true ) == n;
}

bool twLiveJoin::workerStep( const twLivePlan &plan )
{
    bool nap = false;
    const bool more = renderStep_( plan, nap );
    // QBX-490: ahead of the pump while a held generator plays its history
    // (it cannot complete out of step): a short nap, outside the busy
    // window, instead of a spin - as the tail's wait for the job.
    if( nap ) std::this_thread::sleep_for( std::chrono::microseconds( 200 ) );
    return more;
}

bool twLiveJoin::renderStep_( const twLivePlan &plan, bool &nap )
{
    // The protocol of twLiveTail::renderBlock(): busy first, THEN the state,
    // both seq_cst, so a canceller that reads busy_ false after its store
    // knows this block will not start (idle()).
    busy_.store( true, std::memory_order_seq_cst );
    struct Idle { std::atomic<bool> &b; ~Idle() { b.store( false, std::memory_order_seq_cst ); } } idle{ busy_ };
    if( state() != State::Running ) return false;
    // QBX-501 (plan 61 §3.5, A6 (ii)): A TAKE-OVER's forget, here on the
    // worker - the member it took the tracks from may have been inside a
    // block of them when the pump built this one, and that block ran on this
    // same thread, so it is over now. Their next render is their reposition.
    if( !started_ ) {
        started_ = true;
        for( audio::twPluginSlotProcessor *p : forget_ )
            if( p ) {
                p->forgetContinuity();
                startForgets_.fetch_add( 1, std::memory_order_relaxed );
            }
    }

    const length_t B   = block_;
    const bool     pre = pos_ < want_;
    // QBX-490: OUT OF STEP (a grown lag: a held generator plays its history)
    // the job cannot complete; it renders on ahead of the pump only as far
    // as its buffer holds what the consumers have not read: the pump reads
    // at its block, the tail at most 3 past it - inside the margin.
    if( !pre && !inStep_.load( std::memory_order_acquire ) &&
        pos_ >= pumpAt_.load( std::memory_order_acquire ) + (offset_t)( margin_ + 2 ) * (offset_t)B ) {
        nap = true;
        return true;
    }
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

    // QBX-492 (playback inv. 29 as amended): THE ARRIVING GENERATORS, before
    // their tracks render. One whose lag a plan moved is HELD from here on:
    // rendered alone, continuing its run, its chain given the history's
    // block in its place (inv. 36 (b)'s mechanism); the others are rendered
    // in their chain and TAPPED - their own output kept by material position
    // for the history a later move plays from.
    bool step = true;
    const std::size_t R = rechase_.size();
    for( std::size_t i = 0; i < nSlots_; ++i )
        rs_.frozenMute[i] = fmute_[i].load( std::memory_order_acquire );
    if( !pre ) {
        for( std::size_t a = 0; a < arr_.size(); ++a ) {
            const std::size_t g = R + a;
            twLiveRenderState::InsertSubst &sub = rs_.subst[a];
            twLiveRenderState::InsertTap   &tap = rs_.taps[a];
            sub.track = -1;
            tap.track = -1;
            tap.hit   = false;
            if( trackDropped( (std::size_t)arr_[a].track ) ) continue;
            const std::uint32_t lag = alag_[a].load( std::memory_order_acquire );
            if( !held_[a] && lag != glagDone_[g] ) {
                held_[a] = 1;
                if( !chased_[g] ) {
                    // Not rendered from `want` yet. Rendered in the chain
                    // pre-roll (at the old lag): its run stands at the old
                    // lag's material, whose history is empty (missing); not
                    // rendered at all: its first render below is its chase.
                    chased_[g] = 1;
                    hrec_[g].restartAt( from_ < want_ ? pos_ - (offset_t)glagDone_[g] : pos_ - (offset_t)lag );
                    if( from_ >= want_ ) glagDone_[g] = lag;
                }
                TW_LOGD( "playback", "[live] join: an arriving generator's lag moved %u -> %u at %lld; "
                         "it is held from here (no second chase)",
                         (unsigned)glagDone_[g], (unsigned)lag, (long long)pos_ );
            }
            if( held_[a] ) {
                float *out = abuf_[a].data();
                if( !heldBlock_( g, plan, n, out ) ) step = false;
                sub.track    = arr_[a].track;
                sub.slot     = arr_[a].slot;
                sub.blk      = out;
                sub.stride   = (std::size_t)B;
                sub.render   = false;
                sub.rampDone = 0;
                sub.rampN    = 0;
            } else {
                tap.track  = arr_[a].track;
                tap.slot   = arr_[a].slot;
                tap.dst    = abuf_[a].data();
                tap.stride = (std::size_t)B;
            }
        }
    }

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

    // QBX-492: the tapped arriving generators' output into their history.
    if( !pre )
        for( std::size_t a = 0; a < arr_.size(); ++a ) {
            const twLiveRenderState::InsertTap &tap = rs_.taps[a];
            if( held_[a] || tap.track < 0 || !tap.hit ) continue;
            const std::size_t g   = R + a;
            const offset_t    m0  = pos_ - (offset_t)glagDone_[g];
            // A new run starts the record again at its material (O4: the
            // range it did not render is not readable).
            if( !chased_[g] || hrec_[g].frontier != m0 ) hrec_[g].restartAt( m0 );
            chased_[g] = 1;
            for( idx_t c = 0; c < arr_[a].channels; ++c )
                wptrs_[(std::size_t)c] = abuf_[a].data() + (std::size_t)c * (std::size_t)B;
            writeHistory_( g, wptrs_.data(), n );
        }

    // QBX-482 (playback inv. 33): the re-chased staying generators, each
    // ALONE at its new lag (no pass-through: the pump adds the track's own
    // input where it would have rendered it). Their first render here is
    // their reposition - the pump forgot their continuity when it posted the
    // job - so the reset, the chase and the pre-roll are made HERE.
    // QBX-505 (plan 61 M6): the assembled block is written into the
    // re-chase's own record at the block's position (its frontier is pos_);
    // a re-chase no longer rendered here (dropped: no consumer reads it any
    // more) is written silent, so the record's index stays the block's.
    if( !pre && !rechase_.empty() ) {
        for( std::size_t e = 0; e < R; ++e ) {
            const idx_t ch = rechase_[e].channels;
            if( !rechase_[e].proc || rechaseDropped( e ) ) {
                for( idx_t c = 0; c < ch; ++c ) wptrs_[(std::size_t)c] = nullptr;
                crec_[e].write( wptrs_.data(), ch, n );
                continue;
            }
            float *out = oscratch_.data();
            if( !heldBlock_( e, plan, n, out ) ) step = false;
            for( idx_t c = 0; c < ch; ++c )
                wptrs_[(std::size_t)c] = out + (std::size_t)c * (std::size_t)B;
            crec_[e].write( wptrs_.data(), ch, n );
        }
    }
    if( !pre && ( !rechase_.empty() || !arr_.empty() ) ) inStep_.store( step, std::memory_order_release );

    // QBX-505: each root's block into its output record (a null scratch:
    // silence), at the block's position.
    if( !pre ) {
        const std::size_t stride = plan.scratchStride();
        for( std::size_t r = 0; r < roots_.size(); ++r ) {
            const int          ti  = roots_[r];
            const float       *src = plan.scratch( ti, rs_.resultBuf[(std::size_t)ti] );
            const idx_t        ch  = rootCh_[r];
            for( idx_t c = 0; c < ch; ++c )
                rootPtrs_[(std::size_t)c] = src ? src + (std::size_t)c * stride : nullptr;
            rrec_[r].write( rootPtrs_.data(), ch, n );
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
                    l->leaveTimeline();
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
    // QBX-490: and only IN STEP - every held generator's run where the
    // frontier reads it - so whoever renders it from there continues it.
    bool done = pos_ >= at + (offset_t)margin_ * (offset_t)B && inStep_.load( std::memory_order_acquire );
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

// ============================================================================
// QBX-501: THE JOIN JOB.

twLiveJoinJob::twLiveJoinJob()
{
    g_jobs.fetch_add( 1, std::memory_order_relaxed );
    for( std::size_t i = 0; i < kMaxMembers; ++i ) memAt_[i].store( nullptr, std::memory_order_relaxed );
}

twLiveJoinJob::~twLiveJoinJob()
{
    delete slot_.exchange( nullptr, std::memory_order_acq_rel );
    g_jobs.fetch_sub( 1, std::memory_order_relaxed );
}

long twLiveJoinJob::instancesForTest() { return g_jobs.load( std::memory_order_relaxed ); }

bool twLiveJoinJob::handIn( std::shared_ptr<twLiveJoin> m, std::shared_ptr<const twLivePlan> plan )
{
    if( !m || !plan || slotFull() ) return false;
    if( handed_.load( std::memory_order_relaxed ) >= kMaxMembers ) return false;
    HandIn *h  = new HandIn;
    h->member  = std::move( m );
    h->plan    = std::move( plan );
    h->stepsAt = steps_.load( std::memory_order_acquire );
    HandIn *expect = nullptr;
    if( !slot_.compare_exchange_strong( expect, h, std::memory_order_acq_rel ) ) {
        delete h;
        return false;
    }
    handed_.fetch_add( 1, std::memory_order_relaxed );
    return true;
}

std::unique_ptr<twLiveJoinJob::HandIn> twLiveJoinJob::reclaim()
{
    HandIn *h = slot_.exchange( nullptr, std::memory_order_acq_rel );
    if( h ) handed_.fetch_sub( 1, std::memory_order_relaxed );
    return std::unique_ptr<HandIn>( h );
}

bool twLiveJoinJob::allFinished() const
{
    if( slotFull() ) return false;
    const std::size_t n = members();
    for( std::size_t i = 0; i < n; ++i ) {
        const twLiveJoin *m = memAt_[i].load( std::memory_order_acquire );
        if( m && !m->finished() ) return false;
    }
    return true;
}

bool twLiveJoinJob::workerActive() const
{
    if( slotFull() ) return true;
    const std::size_t n = members();
    for( std::size_t i = 0; i < n; ++i ) {
        const twLiveJoin *m = memAt_[i].load( std::memory_order_acquire );
        if( m && m->state() == twLiveJoin::State::Running ) return true;
    }
    return false;
}

void twLiveJoinJob::workerCancel()
{
    std::unique_ptr<HandIn> h = reclaim();
    if( h && h->member ) h->member->cancel();
    const std::size_t n = members();
    for( std::size_t i = 0; i < n; ++i )
        if( twLiveJoin *m = memAt_[i].load( std::memory_order_acquire ) ) m->cancel();
}

std::uint64_t twLiveJoinJob::workerProgress() const
{
    std::uint64_t p = claims();
    const std::size_t n = members();
    for( std::size_t i = 0; i < n; ++i )
        if( const twLiveJoin *m = memAt_[i].load( std::memory_order_acquire ) ) p += m->framesRendered();
    return p;
}

// WORKER: at a step boundary, take the member waiting in the slot.
void twLiveJoinJob::claim_()
{
    if( !slotFull() ) return;
    std::unique_ptr<HandIn> h( slot_.exchange( nullptr, std::memory_order_acq_rel ) );
    if( !h ) return;
    const std::size_t n = n_.load( std::memory_order_relaxed );
    if( n >= kMaxMembers || !h->member || !h->member->claim() ) return;   // cancelled first: dropped
    const std::uint64_t lag = steps_.load( std::memory_order_relaxed ) - h->stepsAt;
    std::uint64_t mx = maxLag_.load( std::memory_order_relaxed );
    while( lag > mx && !maxLag_.compare_exchange_weak( mx, lag, std::memory_order_relaxed ) ) {}
    lagSum_.fetch_add( lag, std::memory_order_relaxed );
    mem_[n]  = std::move( h->member );
    plan_[n] = std::move( h->plan );
    memAt_[n].store( mem_[n].get(), std::memory_order_release );
    n_.store( n + 1, std::memory_order_release );
    claims_.fetch_add( 1, std::memory_order_relaxed );
}

bool twLiveJoinJob::workerStep( const twLivePlan & )
{
    claim_();
    const std::size_t n = n_.load( std::memory_order_relaxed );
    bool any = false, napped = false;
    // Class 0: members with re-chases (staying generators); class 1: arrivals.
    for( int cls = 0; cls < 2; ++cls ) {
        std::size_t cand = 0;
        for( std::size_t i = 0; i < n; ++i )
            if( mem_[i] && mem_[i]->state() == twLiveJoin::State::Running &&
                ( mem_[i]->rechases().empty() ? 1 : 0 ) == cls )
                ++cand;
        if( cand == 0 ) continue;
        any = true;
        for( std::size_t k = 0; k < n; ++k ) {
            const std::size_t i = ( rr_[cls] + 1 + k ) % n;
            twLiveJoin *m = mem_[i].get();
            if( !m || m->state() != twLiveJoin::State::Running ||
                ( m->rechases().empty() ? 1 : 0 ) != cls )
                continue;
            bool nap = false;
            (void)m->stepOnce( *plan_[i], nap );
            if( nap ) { napped = true; continue; }
            rr_[cls] = i;
            steps_.fetch_add( 1, std::memory_order_acq_rel );
            return true;
        }
    }
    if( napped ) {
        // Every running member only waits ahead of the pump: a short nap,
        // outside every busy window (as twLiveJoin::workerStep()'s).
        std::this_thread::sleep_for( std::chrono::microseconds( 200 ) );
        return true;
    }
    (void)any;
    return slotFull();
}
