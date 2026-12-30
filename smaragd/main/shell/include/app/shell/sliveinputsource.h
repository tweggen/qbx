#ifndef _SLIVEINPUTSOURCE_H_
#define _SLIVEINPUTSOURCE_H_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "tw/core/twtypes.h"
#include "tw/playback/twliveplan.h"

namespace audio {
class CaptureBridge;
}

/**
 * ONE PULL PER DEVICE PER BLOCK, FANNED OUT TO EVERY ARMED TRACK (QBX-401).
 *
 * `CaptureBridge::pullLive()` POPS the bridge's live ring: whatever one call
 * takes, no other call sees. Until QBX-401 every armed track's source called
 * it, so two tracks armed on one input device took blocks from each other --
 * measured, the first-rendered track lost about one block in nine and the
 * second sounded in about one block in nine, whether the two tracks named the
 * same channels or different channels of the device (the channel mask picks
 * channels out of frames one pop has already taken).
 *
 * This object is now the ring's one consumer. The pump renders every track of
 * a plan once per block, on one thread, in an order of its own (children
 * before parents); whichever source of a device is rendered FIRST in a block
 * pops the block into this object's planar scratch, and every other source of
 * that device reads the same frames out of it. "First in a block" is told by a
 * SERIAL, not by render order and not by position: each source keeps the
 * serial of the block it last read, and a source whose serial already equals
 * the current one has had this block, so the pump has moved on and the next
 * pull is a new block. That is order-free (a reparent can reorder the plan),
 * and it never mistakes a repeated position (a loop, a locate onto the same
 * frame) for the same block.
 *
 * The resync after a stall or a catch-up (QBX-320/323) goes through the same
 * gate: the pump asks EVERY stream source to discard the same `owed` frames,
 * and the device's backlog is one backlog, so it is dropped once and every
 * source reports that one count.
 *
 * ONE PER PLAN PER BRIDGE, built on the main thread with the plan and then
 * touched ONLY by the pump thread (THREADING.md: the pump allocates nothing
 * and takes no lock in its steady state; this allocates in its constructor and
 * nowhere else). A plan COPY shares it with the plan it was copied from, and
 * that is right: the pump renders one plan at a time, so the two are never
 * pulled at once, and the serials carry across.
 */
class SLiveInputFanout
{
public:
    SLiveInputFanout( audio::CaptureBridge *bridge, length_t blockFrames );

    audio::CaptureBridge *bridge() const { return bridge_; }
    unsigned devChannels() const { return devChannels_; }

    /// Pump thread. Make the current block's frames available to the consumer
    /// whose last-read serial is `seen` -- popping the device for them when
    /// this is the first pull of a new block -- and return how many frames
    /// that block holds (at most `frames`). The planes are `plane(c)`.
    std::size_t pull( std::uint64_t &seen, std::size_t frames );
    /// Pump thread. The resync: drop the oldest `frames` of the device's live
    /// ring ONCE per resync, however many sources ask.
    std::size_t discard( std::uint64_t &seen, std::size_t frames );

    /// Pump thread (QBX-530). The ring entry the next block goes into: every
    /// source of the device is told the same tag, and the device pull of the
    /// block carries it (CaptureBridge::pullLive()).
    void tagBlock( std::uint64_t tag ) { tag_ = tag; }
    /// Pump thread (QBX-530). A restart's replay: ask the device ONCE per
    /// restart, however many sources ask (the same gate as discard()).
    std::size_t rewind( std::uint64_t &seen, std::uint64_t fromTag, std::uint64_t starved );

    const float *plane( unsigned c ) const
    { return planes_[ c < devChannels_ ? c : 0u ]; }

    /// Diagnostics (relaxed): device pops and the frames they returned.
    std::uint64_t pops() const { return pops_.load( std::memory_order_relaxed ); }
    std::uint64_t framesPopped() const
    { return framesPopped_.load( std::memory_order_relaxed ); }

private:
    audio::CaptureBridge *bridge_ = nullptr; // borrowed; SLiveMonitor owns it
    std::vector<float>    scratch_;          // planar, devCh x blockFrames
    std::vector<float *>  planes_;           // into scratch_, one per device ch
    unsigned              devChannels_ = 1;

    // Pump thread only.
    std::uint64_t serial_ = 0;        // the block the scratch holds
    std::size_t   got_ = 0;           // ...and how many frames it holds
    std::uint64_t discardSerial_ = 0;
    std::size_t   discarded_ = 0;
    std::uint64_t tag_ = 0;            // QBX-530: the block's ring entry
    std::uint64_t rewindSerial_ = 0;
    std::size_t   rewound_ = 0;

    std::atomic<std::uint64_t> pops_{ 0 };
    std::atomic<std::uint64_t> framesPopped_{ 0 };
};

/**
 * An `AudioInput` device ring, seen as a `twLiveInputSource` (proposal 21
 * L1b, design D1/D9).
 *
 * `pull()` runs ON THE PUMP THREAD and is ALLOCATION-FREE: the channel map is
 * sized once, on the main thread, when the plan is built. It must not block,
 * must not take a component mutex and must not touch Qt, which is why the
 * device is reached through `CaptureBridge::pullLive` -- a ring POP, no lock,
 * no allocation -- and nothing else.
 *
 * SINCE L3b THE DEVICE IS THE BRIDGE'S, not this object's and not the
 * monitor's directly (design D7: ONE input pump, three sinks). The bridge
 * thread is the input ring's single consumer and fans the frames out; the
 * LIVE sink is popped by ONE `SLiveInputFanout` per plan (QBX-401), and this
 * object reads its track's channels out of that. Recording is a second sink
 * on the SAME bridge, which is what makes "monitoring and recording read one
 * device" true rather than aspirational.
 *
 * `pos` is IGNORED. A device ring is a stream: what it has is what was
 * captured, and the pump stamps the block with the position it is rendering
 * at. Only a synthetic source (the L1a harness) is a function of position.
 *
 * THE CHANNEL MASK is the second half of `audio:<device>:<mask>` -- a hex bit
 * set over the DEVICE's channels. The selected channels are laid onto the
 * track's channels in order, and the last one repeats when the track is wider
 * than the selection: monitoring a mono microphone on a stereo track is the
 * common case and "silence on the right" would be a bug report. Mask 0 means
 * "channel 0", which is what an unqualified `audio:` spelling asks for.
 */
class SLiveAudioInputSource : public twLiveInputSource
{
public:
    SLiveAudioInputSource( std::shared_ptr<SLiveInputFanout> fanout, unsigned mask,
                           idx_t outChannels );

    std::size_t pull( float *const *out, std::size_t channels,
                      std::size_t frames, offset_t pos ) override;
    /// QBX-320: the resync after a clock stall -- drop the oldest `frames` of
    /// the bridge's live ring, once per device (the fan-out's gate). Pump
    /// thread, like pull().
    std::size_t discard( std::size_t frames ) override;
    /// QBX-530: the ring entry of the next block, and a restart's replay
    /// (the fan-out's gate: once per device).
    void        tagBlock( std::uint64_t tag ) override
    { if( fanout_ ) fanout_->tagBlock( tag ); }
    std::size_t rewind( std::uint64_t fromTag, std::uint64_t starvedFrames ) override;
    bool        isStream() const override { return true; }

    /// The peak of everything pulled since the last call, 0..1, then reset.
    /// The pre-FX input meter reads it from the main thread; the pump writes
    /// it. A plain relaxed atomic: a meter never synchronises anything.
    double takePeak();
    /// The peak without clearing it (diagnostics, `describe()`).
    double peekPeak() const
    { return peak_.load( std::memory_order_relaxed ); }
    std::uint64_t framesPulled() const
    { return pulled_.load( std::memory_order_relaxed ); }
    const SLiveInputFanout *fanout() const { return fanout_.get(); }

private:
    std::shared_ptr<SLiveInputFanout> fanout_;
    std::vector<int>     srcOfOut_;          // out channel c <- device channel
    std::uint64_t        seen_ = 0;          // pump thread: the fan-out's serial
    std::uint64_t        discardSeen_ = 0;   // pump thread: ...and its resync's
    std::uint64_t        rewindSeen_ = 0;    // pump thread: ...and its replay's (QBX-530)
    std::atomic<double>  peak_{ 0.0 };
    std::atomic<std::uint64_t> pulled_{ 0 };
};

#endif // _SLIVEINPUTSOURCE_H_
