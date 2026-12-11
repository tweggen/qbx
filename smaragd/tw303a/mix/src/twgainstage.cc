#include "tw/mix/twgainstage.h"
#include "tw/mix/twpanlaw.h"

#include "tw/graph/tw303aenv.h"
#include "tw/pages/io_vector.h"
#include "tw/core/twlog.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

// ------------------------------------------------------------------ lifecycle

twGainStage::twGainStage( tw303aEnvironment &env0 )
    : twComponent( env0 )
{
    setBufferSize( env.getBufferSize() );
}

twGainStage::~twGainStage() = default;

const char *twGainStage::getInputName( idx_t ) const
{
    return "Gain stage input";
}

const char *twGainStage::getOutputName( idx_t ) const
{
    return "Gain stage output";
}

void twGainStage::createOutputLatches()
{
    // ONE port. The channel dimension is in the page (proposal 36 4.2).
    pOutputLatches_.resize( 1 );
    pOutputLatches_[0] = std::make_shared<twStreamingLatch>( shared_from_this(), 0, 4096 );
}

int twGainStage::seekTo( offset_t offset )
{
    // freezePage_nolock() calls this immediately before the render, inside
    // cursorMutex_, which is how the narrow render learns the position its
    // signature does not carry. Deliberately NOT forwarded upstream: this
    // component reads its producer POSITIONALLY (fetchInputPage(0, pageStart)),
    // so moving the producer's cursor from here would only race its own freeze --
    // the same rule twPluginInsert::seekTo and twPluginChain::seekTo follow.
    renderPos_.store( offset, std::memory_order_relaxed );
    return 0;
}

void twGainStage::reset()
{
    // Class infinity, pure: there is no DSP state to clear. The output of a
    // frame is a function of that frame's input and its POSITION, which is why
    // range invalidation over this component is exact.
}

// --------------------------------------------------------------------- params

void twGainStage::setGainDb( double gainDb )
{
    {
        std::lock_guard<std::mutex> lock( paramMutex_ );
        if( gainDb_ == gainDb ) return;
        gainDb_ = gainDb;
    }
    // The scalar is baked into every page we have already published.
    bumpContentEpoch();
}

double twGainStage::gainDb() const
{
    std::lock_guard<std::mutex> lock( paramMutex_ );
    return gainDb_;
}

void twGainStage::setMuted( bool muted, offset_t atFrame )
{
    {
        std::lock_guard<std::mutex> lock( paramMutex_ );
        if( muted_ == muted && muteAnchor_ == atFrame ) return;
        muted_      = muted;
        muteAnchor_ = atFrame;
    }
    bumpContentEpoch();
}

bool twGainStage::muted() const
{
    std::lock_guard<std::mutex> lock( paramMutex_ );
    return muted_;
}

void twGainStage::setPan( double pan )
{
    {
        std::lock_guard<std::mutex> lock( paramMutex_ );
        if( pan_ == pan ) return;
        pan_ = pan;
    }
    // Baked into every page already published, like the fader.
    bumpContentEpoch();
}

double twGainStage::pan() const
{
    std::lock_guard<std::mutex> lock( paramMutex_ );
    return pan_;
}

void twGainStage::setPanCurve( std::shared_ptr<const twAutomationCurve> curve,
                               bool absolute )
{
    {
        std::lock_guard<std::mutex> lock( paramMutex_ );
        if( panCurve_ == curve && panAbsolute_ == absolute ) return;
        panCurve_    = std::move( curve );
        panAbsolute_ = absolute;
    }
    bumpContentEpoch();
}

std::shared_ptr<const twAutomationCurve> twGainStage::panCurve() const
{
    std::lock_guard<std::mutex> lock( paramMutex_ );
    return panCurve_;
}

length_t twGainStage::muteRampFrames() const
{
    // ~1.5 ms, the middle of the 1-2 ms the design asks for. Rate-derived, so a
    // 96 kHz project gets the same TIME rather than the same frame count.
    const int sr = env.getSRate();
    const length_t n = (length_t) ( ( sr > 0 ? sr : 48000 ) * 3 / 2000 );
    return n > 0 ? n : 1;
}

// --- automation (proposal 37 P5) --------------------------------------------

void twGainStage::setVolumeCurve( std::shared_ptr<const twAutomationCurve> curve,
                                  bool absolute )
{
    {
        std::lock_guard<std::mutex> lock( paramMutex_ );
        if( volCurve_ == curve && volAbsolute_ == absolute ) return;
        volCurve_    = std::move( curve );
        volAbsolute_ = absolute;
    }
    // Every page this component has published baked in the OLD curve. The
    // EXACT range is the caller's business (the app knows which frames the edit
    // moved and calls invalidatePagesInRange); this is the whole-component
    // fallback for a curve that was swapped wholesale.
    bumpContentEpoch();
}

std::shared_ptr<const twAutomationCurve> twGainStage::volumeCurve() const
{
    std::lock_guard<std::mutex> lock( paramMutex_ );
    return volCurve_;
}

void twGainStage::setMuteCurve( std::shared_ptr<const twAutomationCurve> curve )
{
    {
        std::lock_guard<std::mutex> lock( paramMutex_ );
        if( muteCurve_ == curve ) return;
        muteCurve_ = std::move( curve );
    }
    bumpContentEpoch();
}

std::shared_ptr<const twAutomationCurve> twGainStage::muteCurve() const
{
    std::lock_guard<std::mutex> lock( paramMutex_ );
    return muteCurve_;
}

void twGainStage::setChannels( idx_t n )
{
    if( n < 1 ) n = 1;
    if( channels_.exchange( (int) n, std::memory_order_acq_rel ) == (int) n ) {
        return;
    }
    // Cached pages of the old width read as misses (proposal 36 4.5); bump so
    // they are re-frozen rather than rejected for the rest of the session.
    bumpContentEpoch();
}

// ------------------------------------------------------------------- envelope

twGainStage::Envelope twGainStage::envelope() const
{
    Envelope e;
    {
        std::lock_guard<std::mutex> lock( paramMutex_ );
        e.baseDb      = gainDb_;
        e.base        = std::pow( 10., gainDb_ / 20. );
        e.muted       = muted_;
        e.muteAnchor  = muteAnchor_;
        // ONE read of each shared_ptr, into the local the whole page then uses
        // (THREADING rule 2). A swap racing this page is picked up by the NEXT
        // one, which is exactly what the content-epoch bump makes happen.
        e.vol         = volCurve_;
        e.volAbsolute = volAbsolute_;
        e.mute        = muteCurve_;
        e.pan         = pan_;
        e.panCu       = panCurve_;
        e.panAbsolute = panAbsolute_;
    }
    e.ramp = muteRampFrames();
    return e;
}

// The mute multiplier a STEP table gives at `pos`. The ramp starts AT the
// breakpoint and runs forward, so the value is position-deterministic: a page
// rendered out of order, twice, or on another thread produces the same samples.
double twGainStage::muteFactorFromCurve( const twAutomationCurve &c, offset_t pos,
                                         length_t ramp )
{
    const std::vector<twCurvePoint> &pts = c.points();
    if( pts.empty() ) return 1.0;

    // Last point at or below pos.
    std::size_t lo = 0, hi = pts.size();
    while( lo < hi ) {
        const std::size_t mid = lo + ( hi - lo ) / 2;
        if( pts[mid].frame <= pos ) lo = mid + 1; else hi = mid;
    }
    if( lo == 0 ) return 1.0;          // before the first point: AUDIBLE
    const std::size_t i = lo - 1;

    const double target = ( pts[i].value >= 0.5 ) ? 0.0 : 1.0;
    const double prev   = ( i == 0 ) ? 1.0
                                     : ( ( pts[i - 1].value >= 0.5 ) ? 0.0 : 1.0 );
    if( prev == target ) return target;

    const offset_t d = pos - pts[i].frame;
    if( ramp <= 0 || d >= (offset_t) ramp ) return target;
    const double t = (double) d / (double) ramp;
    return prev + ( target - prev ) * t;
}

bool twGainStage::curveIsFlatOver( const twAutomationCurve &c, offset_t start,
                                   length_t n )
{
    if( n <= 1 ) return true;
    const std::vector<twCurvePoint> &pts = c.points();
    if( pts.empty() ) return true;

    const offset_t end = start + n;                       // exclusive
    // A breakpoint strictly inside the span always breaks flatness.
    for( const twCurvePoint &p : pts )
        if( p.frame > start && p.frame < end ) return false;

    // Which point governs the whole span?
    std::size_t lo = 0, hi = pts.size();
    while( lo < hi ) {
        const std::size_t mid = lo + ( hi - lo ) / 2;
        if( pts[mid].frame <= start ) lo = mid + 1; else hi = mid;
    }
    if( lo == 0 )            return true;                 // holds the first value
    const std::size_t i = lo - 1;
    if( i + 1 >= pts.size() ) return true;                // holds the last value
    return pts[i].shape == twCurveShape::Step;
}

double twGainStage::factorAt( const Envelope &e, offset_t pos,
                              idx_t channel, idx_t nChannels )
{
    // 1. The fader, plus its lane. TRIM SUMS IN dB, which is the same thing as
    //    multiplying the gains — the identity that makes "static value x curve"
    //    a single number rather than two multiplies.
    double g;
    if( e.vol ) {
        const double db = e.volAbsolute ? e.vol->valueAt( pos )
                                        : ( e.baseDb + e.vol->valueAt( pos ) );
        g = std::pow( 10., db / 20. );
    } else {
        g = e.base;
    }

    // 2. Mute. A LANE wins over the structural anchor: the anchor is the
    //    button's one-shot transition, the curve is the whole arrangement's.
    double m;
    if( e.mute ) {
        m = muteFactorFromCurve( *e.mute, pos, e.ramp );
    } else if( e.muteAnchor == kRampImmediate ) {
        m = e.muted ? 0.0 : 1.0;
    } else {
        const offset_t d = pos - e.muteAnchor;
        if( d <= 0 ) {
            m = e.muted ? 1.0 : 0.0;                    // before the change
        } else if( d >= (offset_t) e.ramp ) {
            m = e.muted ? 0.0 : 1.0;                    // after it
        } else {
            const double t = (double) d / (double) e.ramp;
            m = e.muted ? ( 1.0 - t ) : t;
        }
    }
    // 3. Pan (proposal 49 D1/D2/D3). A fourth factor, and the only per-channel
    //    one. Width 2 only; a centred envelope with no lane does not even call
    //    the law, so at pan 0 this factor is not part of the product at all
    //    (D5).
    //
    //    THE LANE IS INTERPOLATED IN PAN-VALUE SPACE and the law is applied to
    //    the RESULT (D3): interpolating the two GAINS separately would be a
    //    second implementation of the law, and a Linear sweep would then not
    //    follow the cos curve. TRIM SUMS in the pan domain and clamps ONCE
    //    after the sum, exactly as the fader's Trim sums in dB.
    if( nChannels == 2 && ( channel == 0 || channel == 1 ) ) {
        double p = e.pan;
        if( e.panCu ) {
            p = e.panAbsolute ? e.panCu->valueAt( pos )
                              : ( e.pan + e.panCu->valueAt( pos ) );
            // ONE clamp, on the SUM, before the law (D3). It is kept for
            // intent and is NOT GATED, deliberately and said out loud:
            // `twPanLaw` saturates at |p| >= 1 by construction (D1), so
            // deleting these two lines changes no output anywhere and no
            // case can bite them. A law that stopped saturating would need
            // them, which is the only reason they are still here.
            if( p < -1.0 ) p = -1.0;
            else if( p > 1.0 ) p = 1.0;
        }
        if( p != 0.0 ) {
            const twPanGains pg = twPanLaw( p );
            return g * m * ( channel == 0 ? pg.l : pg.r );
        }
    }
    return g * m;
}

bool twGainStage::isFlat( const Envelope &e, offset_t start, length_t n )
{
    if( n <= 0 ) return true;
    // A curve is flat over the span only when one segment governs the whole of
    // it AND that segment holds. Getting this right is what lets a STEP lane
    // keep the pure-copy path over the stretches between its points.
    if( e.vol && !curveIsFlatOver( *e.vol, start, n ) ) return false;
    // A PAN CURVE BREAKS FLATNESS EXACTLY AS A VOLUME CURVE DOES (proposal 49
    // trap T11). Without this a pan sweep would render at its first frame's
    // value for a whole flat-volume page — a smooth sweep heard as a staircase
    // one page wide. A CONSTANT pan still cannot break flatness and is not
    // consulted here.
    if( e.panCu && !curveIsFlatOver( *e.panCu, start, n ) ) return false;
    if( e.mute ) {
        // The RAMP reaches `ramp` frames past a breakpoint, so a span that
        // starts inside one is not flat either.
        if( !curveIsFlatOver( *e.mute, start - (offset_t) e.ramp, n + e.ramp ) )
            return false;
        return true;
    }
    if( e.muteAnchor == kRampImmediate ) return true;
    // Flat iff the whole span sits entirely on one side of the ramp.
    const offset_t end = start + n;                              // exclusive
    if( end <= e.muteAnchor ) return true;                       // wholly before
    if( start >= e.muteAnchor + (offset_t) e.ramp ) return true; // wholly after
    return false;
}

void twGainStage::applyGain( const sample_t *src, sample_t *dst, length_t n,
                             offset_t start, const Envelope &e,
                             idx_t channel, idx_t nChannels )
{
    if( n <= 0 ) return;

    // A CONSTANT pan cannot break flatness: it is the same factor for every
    // frame of the span. isFlat() therefore needs no pan term in M2 (a pan
    // CURVE is proposal 49 M3's, and T11 is where it has to be added).
    if( isFlat( e, start, n ) ) {
        // UNITY INCLUDES PAN (trap T10): the factor asked here is the channel's
        // own, so a panned track's near side is still a pure copy and its far
        // side is scaled -- and a track at 0 dB with a non-zero pan never takes
        // the copy path on the side that must fall.
        const double f = factorAt( e, start, channel, nChannels );
        // UNITY IS A PURE COPY, with no multiply at all. This is what makes the
        // fader move byte-identical over a corpus that never touches a fader:
        // the samples that come out are the ones that went in.
        if( f == 1.0 ) {
            if( dst != src ) std::copy( src, src + n, dst );
            return;
        }
        if( f == 0.0 ) {
            std::fill( dst, dst + n, 0.0f );
            return;
        }
        const sample_t g = (sample_t) f;
        for( length_t i = 0; i < n; ++i ) dst[i] = src[i] * g;
        return;
    }

    // The ramp crosses this span: per-sample, and exact.
    for( length_t i = 0; i < n; ++i ) {
        dst[i] = src[i] * (sample_t) factorAt( e, start + i, channel, nChannels );
    }
}

// ------------------------------------------------------------ the wide render

length_t twGainStage::renderPageWide( twOutputPage &page, length_t frames,
                                      const sample_t * /*input*/,
                                      length_t /*inputLength*/ )
{
    if( state_.load( std::memory_order_acquire ) == ComponentState::ZOMBIE ) {
        page.fillSilence();
        return 0;
    }

    length_t n = frames;
    if( n > (length_t) page.channelFrames() ) n = (length_t) page.channelFrames();
    if( n <= 0 ) return 0;

    const idx_t nCh = (idx_t) page.channels();
    const Envelope e = envelope();
    // Proposal 60 M5 (D10): the envelope is evaluated at the MATERIAL's
    // position, P - Lin (see walkLatency()). Lin 0 is the pre-M5 position.
    const offset_t curvePos =
        page.startPosition - (offset_t) inputLatency_.load( std::memory_order_acquire );

    // 4.4 rule 2: take the producer's whole PAGE and pick channels ourselves.
    std::shared_ptr<twOutputPage> src = fetchInputPage( 0, page.startPosition );

    if( !src || src->validAspects == 0 ) {
        for( idx_t c = 0; c < nCh; ++c ) {
            sample_t *dst = page.channelPtr( c );
            std::fill( dst, dst + n, 0.0f );
        }
        return n;
    }

    const length_t m = std::min<length_t>( n, (length_t) src->validFrames );

    for( idx_t c = 0; c < nCh; ++c ) {
        sample_t *dst = page.channelPtr( c );
        // Rule 1's clamp: a narrower producer plays on every channel.
        const sample_t *s = src->channelPtr( twPageClampChannel( *src, c ) );
        applyGain( s, dst, m, curvePos, e, c, nCh );
        if( m < n ) std::fill( dst + m, dst + n, 0.0f );
    }

    return n;
}

// ------------------------------------------------------------ the legacy pull

// Also the width-1 render: the base renderFrames() forwards here, exactly as it
// does for twRewire, so a mono track's chain grows one transparent copy and
// nothing else.
//
// KNOWN NARROWING, recorded rather than papered over: a plug pull is MONO by
// construction (proposal 36 4.4 rule 1), so only channel 0 of the producer can
// reach this seam. That is the same narrowing twPluginInsert::calcOutputTo
// carries, and it is why the wide path above exists.
//
// The mute RAMP needs a position, and a streaming pull has no page identity.
// renderPos_ is used: authoritative when the pull came from freezePage_nolock
// (which seeks first), and 0 for a free-running pull -- where the anchor is
// kRampImmediate in every path the app builds today anyway.
length_t twGainStage::calcOutputTo( IOVector& dest, idx_t idx )
{
    if( state_.load( std::memory_order_acquire ) == ComponentState::ZOMBIE ) {
        return dest.fillSilence( 0, dest.length() );
    }

    const length_t n = dest.length();
    if( n <= 0 ) return 0;

    std::shared_ptr<twLatchOutput> plug;
    {
        std::lock_guard<std::mutex> lock( mutex() );
        if( idx != 0 || pInputPlugs_.empty() || !pInputPlugs_[0] ) {
            return dest.fillSilence( 0, n );
        }
        plug = pInputPlugs_[0];
    }   // lock RELEASED before the pull into the producer

    std::vector<sample_t> buffer( (std::size_t) n, 0.0f );
    const length_t got = static_cast<twLatchStreamingOutput *>( plug.get() )
                             ->readStreamingData( buffer.data(), n );
    if( got <= 0 ) return dest.fillSilence( 0, n );

    const Envelope e = envelope();
    // Output channel 0 of a page the component's own width: the plug seam is
    // mono by construction, and channel 0 is the one it carries.
    // Proposal 60 M5: at the material's position, as the page render.
    applyGain( buffer.data(), buffer.data(), got,
               renderPos_.load( std::memory_order_relaxed )
                   - (offset_t) inputLatency_.load( std::memory_order_acquire ), e,
               0, getOutputChannels() );

    return dest.copyFrom( IOVector::CreateFromBuffer( buffer.data(), got ), 0, got );
}

// ------------------------------------------------------------------ latency

// Proposal 60 M5 (QBX-410): the base step (path = own + max over the input,
// own 0), plus Lin, published for the render. A moved Lin moves the curves'
// evaluation and so this component's output: it is reported as moved, which
// bumps this epoch and everything downstream on the walk.
twComponent::LatencyVisit twGainStage::walkLatency( LatencyWalk &walk )
{
    std::vector<std::shared_ptr<twComponent>> ins;
    latencyInputs( ins );
    LatencyVisit me;
    std::uint32_t lin = 0;
    for( const std::shared_ptr<twComponent> &c : ins ) {
        const LatencyVisit v = walk.visit( c );
        if( v.path > lin ) lin = v.path;
        me.moved = me.moved || v.moved;
    }
    const bool linMoved =
        inputLatency_.exchange( lin, std::memory_order_acq_rel ) != lin;
    const std::uint64_t p = (std::uint64_t) ownLatencyFrames() + lin;
    me.path  = p > UINT32_MAX ? UINT32_MAX : (std::uint32_t) p;
    me.moved = me.moved || linMoved;
    pathLatency_.store( me.path, std::memory_order_release );
    if( me.moved ) bumpContentEpoch();
    return me;
}

// ------------------------------------------------------------------- teardown

void twGainStage::teardown()
{
    state_.store( ComponentState::ZOMBIE, std::memory_order_release );

    if( auto parent = parentComponent_.lock() ) {
        if( myInputIndex_ >= 0 ) {
            parent->removeInput( myInputIndex_ );
        }
    }

    std::vector<std::shared_ptr<twComponent> > depsCopy;
    {
        std::lock_guard<std::mutex> lock( mutex() );
        depsCopy = dependents_;
    }
    for( auto dep : depsCopy ) {
        if( dep ) dep->onDependencyTeardown( shared_from_this() );
    }

    // CASCADE UPSTREAM. twRewire::teardown() tears down whatever feeds it, and
    // that is how a track's whole chain gets torn down; standing between the
    // rewire and the chain, this component has to keep that cascade unbroken or
    // the plugin chain and the trackmix would never be told at all.
    std::vector<std::shared_ptr<twComponent> > inputsCopy;
    {
        std::lock_guard<std::mutex> lock( mutex() );
        for( const std::shared_ptr<twLatchOutput> &plug : pInputPlugs_ ) {
            if( !plug ) continue;
            std::shared_ptr<twComponent> comp = twProducerOf( plug.get() );
            if( comp ) inputsCopy.push_back( comp );
        }
    }
    for( auto &input : inputsCopy ) {
        input->teardown();
    }
}
