#include "app/shell/sliveinputsource.h"

#include <algorithm>
#include <cmath>

#include "tw/record/capture_bridge.h"

// --- the fan-out (QBX-401) --------------------------------------------------

SLiveInputFanout::SLiveInputFanout( audio::CaptureBridge *bridge,
                                    length_t blockFrames )
    : bridge_( bridge )
{
    devChannels_ = bridge_ ? bridge_->inputChannels() : 1u;
    if( devChannels_ < 1u ) devChannels_ = 1u;
    if( blockFrames < 1 ) blockFrames = 1;

    // PLANAR since L3b: pullLive() writes one buffer per device channel, which
    // is also what the sources want. Sized here, on the main thread -- the
    // pump allocates nothing.
    scratch_.assign( (std::size_t) blockFrames * devChannels_, 0.0f );
    planes_.resize( devChannels_ );
    for( unsigned c = 0; c < devChannels_; ++c )
        planes_[c] = scratch_.data() + (std::size_t) c * (std::size_t) blockFrames;
}

std::size_t SLiveInputFanout::pull( std::uint64_t &seen, std::size_t frames )
{
    if( seen == serial_ ) {
        // This consumer has had the block the scratch holds: the pump is on
        // the NEXT block, and this is its first pull of it. Pop the device.
        //
        // Never ask for more than the scratch holds. The plan sized it for the
        // device block, and the pump renders exactly that -- a bigger request
        // would be a plan/pump disagreement, and truncating is the only
        // allocation-free answer.
        const std::size_t cap = scratch_.size() / devChannels_;
        const std::size_t want = std::min( frames, cap );
        got_ = bridge_ ? bridge_->pullLive( planes_.data(), devChannels_, want, 0, tag_ ) : 0;
        ++serial_;
        pops_.fetch_add( 1, std::memory_order_relaxed );
        framesPopped_.fetch_add( got_, std::memory_order_relaxed );
    }
    seen = serial_;
    return std::min( frames, got_ );
}

std::size_t SLiveInputFanout::discard( std::uint64_t &seen, std::size_t frames )
{
    if( seen == discardSerial_ ) {
        discarded_ = bridge_ ? bridge_->discardLive( frames ) : 0;
        ++discardSerial_;
    }
    seen = discardSerial_;
    return std::min( frames, discarded_ );
}

std::size_t SLiveInputFanout::rewind( std::uint64_t &seen, std::uint64_t fromTag,
                                     std::uint64_t starved )
{
    if( seen == rewindSerial_ ) {
        rewound_ = bridge_ ? bridge_->rewindLive( fromTag, starved ) : 0;
        ++rewindSerial_;
    }
    seen = rewindSerial_;
    return rewound_;
}

// --- one armed track's view of it -------------------------------------------

SLiveAudioInputSource::SLiveAudioInputSource( std::shared_ptr<SLiveInputFanout> fanout,
                                              unsigned mask, idx_t outChannels )
    : fanout_( std::move( fanout ) )
{
    const unsigned devChannels = fanout_ ? fanout_->devChannels() : 1u;
    if( outChannels < 1 ) outChannels = 1;

    // Which DEVICE channels the mask selects, in order. An empty selection is
    // channel 0: `audio:default:0` and `audio:default:` both mean "the first
    // channel", which is what an unqualified spelling should do.
    std::vector<int> selected;
    for( unsigned c = 0; c < devChannels && c < 32u; ++c )
        if( mask & ( 1u << c ) ) selected.push_back( (int) c );
    if( selected.empty() ) selected.push_back( 0 );

    srcOfOut_.resize( (std::size_t) outChannels );
    for( idx_t c = 0; c < outChannels; ++c ) {
        const std::size_t i = std::min( (std::size_t) c, selected.size() - 1 );
        srcOfOut_[(std::size_t) c] = selected[i];
    }
}

std::size_t SLiveAudioInputSource::pull( float *const *out, std::size_t channels,
                                         std::size_t frames, offset_t /*pos*/ )
{
    if( !fanout_ || !out || frames == 0 ) return 0;

    const std::size_t n = fanout_->pull( seen_, frames );
    if( n == 0 ) return 0;

    double peak = peak_.load( std::memory_order_relaxed );
    for( std::size_t c = 0; c < channels; ++c ) {
        float *dst = out[c];
        if( !dst ) continue;
        const unsigned sc =
            ( c < srcOfOut_.size() ) ? (unsigned) srcOfOut_[c] : 0u;
        const float *src = fanout_->plane( sc );
        for( std::size_t i = 0; i < n; ++i ) {
            const float v = src[i];
            dst[i] = v;
            const double a = ( v < 0.0f ) ? -(double) v : (double) v;
            if( a > peak ) peak = a;
        }
    }
    peak_.store( peak, std::memory_order_relaxed );
    pulled_.fetch_add( n, std::memory_order_relaxed );
    return n;
}

std::size_t SLiveAudioInputSource::discard( std::size_t frames )
{
    return fanout_ ? fanout_->discard( discardSeen_, frames ) : 0;
}

std::size_t SLiveAudioInputSource::rewind( std::uint64_t fromTag, std::uint64_t starvedFrames )
{
    return fanout_ ? fanout_->rewind( rewindSeen_, fromTag, starvedFrames ) : 0;
}

double SLiveAudioInputSource::takePeak()
{
    return peak_.exchange( 0.0, std::memory_order_relaxed );
}
