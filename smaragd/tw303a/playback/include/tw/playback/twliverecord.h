#ifndef _TW_LIVE_RECORD_H_
#define _TW_LIVE_RECORD_H_

#include "tw/core/twtypes.h"

#include <cstddef>
#include <cstdint>
#include <memory>

// QBX-493: THE DELAY RINGS' POOL. Every live record's ring (today: the
// alignment and bypass lines) is ONE heap buffer with exactly ONE owner at
// any time: the record that holds its Ring. A Ring is taken here by
// twLivePlan::finalize() on the main thread - reused from the pool when one
// of the size is free, else allocated UNINITIALISED (a record never reads a
// frame it was not written) - and given back by its deleter when its plan is
// destroyed, which is never on the pump (it retires plans to the main
// thread, LiveGraphPump::drainRetired()). The pump moves Rings between plans
// at adoption (twLivePlan::carryDelayLine, CarryMode::Swap): O(1), nothing
// copied, nothing allocated, nothing freed. The pool keeps at most
// kMaxPooledFloats; a Ring given back past that, or while another thread
// holds the pool, is freed.
class twLiveRingPool {
public:
    struct Give {
        std::size_t floats = 0;
        void operator()( float *p ) const;
    };
    using Ring = std::unique_ptr<float[], Give>;

    static constexpr std::size_t kMaxPooledFloats = (std::size_t)24 << 20;   // 96 MB

    // Main thread (finalize()). Never zero-filled.
    static Ring take( std::size_t floats );

    // Process-wide counters, for the gates.
    static std::uint64_t allocs();    // new buffers
    static std::uint64_t reuses();    // taken from the pool
    static std::uint64_t returns();   // given back into the pool
    static std::uint64_t frees();     // given back and freed
    static std::size_t   pooledFloats();
};

// THE STREAM TAP (QBX-502, plan 61 M4): how a STREAM record is read back -
// `delay` frames behind the frame being written, and, after an adoption,
// the D12 crossfade out of the old tap and the fade-in after a hole. It is
// the reader's state, not the record's: the record holds frames, the tap
// says which of them a block plays. (Today the one reader of an alignment
// or bypass record's tap is the line that owns it: twLivePlan::DelayLine.)
struct twLiveStreamTap {
    std::uint32_t delay   = 0;
    // The crossfade from a tap the previous plan used (D12): the first
    // `fadeLen` frames blend the old tap into the new one.
    std::uint32_t fadeFromDelay = 0;
    std::uint32_t fadeLen  = 0;
    std::uint32_t fadeDone = 0;
    // Frames run since adoption, and the first one whose tap reads a frame
    // that was really written (a record with no history reads silence until
    // then, and fades in over `fadeLen` from there, so a delay inserted into
    // a running stream is a short hole, never a click).
    std::uint64_t run       = 0;
    std::uint64_t validFrom = 0;
};

// THE LIVE OUTPUT RECORD (QBX-502, plan 61 §3.2, M4; playback invs. 44-46).
//
// ONE record type for rendered output that is read later: a planar ring of
// `cap` frames per channel, frame `index` at (index % cap), holding the
// frames [floor, frontier) - the ones really written and still held. Two
// index domains say what an index MEANS:
//
// - STREAM: the n-th frame the node produced on this record's stream (a
//   count, not a position). Read by stream: readStream() (a tap `delay`
//   behind the frame being written, with its crossfade and fade-in - exactly
//   what twLivePlan::runDelayLine() always played) and readBack() (the
//   insert's input history, twLiveInputHistory, only this timeline's
//   frames). The alignment line (the track output's record) and the bypass
//   line (the insert input's record) are stream records (M4); so are the
//   RENDERED-AHEAD buffers (QBX-505, plan 61 M6): the join's root records
//   (an arriving root's output, a sum), each re-chased generator's record of
//   the ASSEMBLED block the consumer plays (the history replay, the seam
//   crossfade and the fade-in made by the job, plan 61 N3), and the tail's
//   record of the departing members' sum. Their stream index is the
//   position of the block the pump plays it at (the job's run from `want`,
//   the tail's from its start); a tail restart begins a new run there
//   (restartAt()). They are read on another thread than the one that
//   writes them, through the bounds the writer PUBLISHES (readAhead()).
// - MATERIAL: the material position of the frame. readMaterial() defines one
//   thing: a frame outside [floor, frontier) is MISSING (written as silence
//   and counted); the caller applies A4 (silence, then a fadeFrames
//   fade-in). The join's generator history is a material record (QBX-504,
//   plan 61 M5: twLiveJoin::historyForTest()).
//
// O3 (inv. 44) ONE WRITER: the record is written only by its node's owner -
// the party that renders the track (the pump for a track mayRender() gives
// it, the tail or join worker for its job's members) - and read only below
// `frontier` (every read here is of an index < frontier by construction).
// O4 (inv. 45) NO OVERWRITE: write() appends at `frontier` and advances it;
// a written index is never written again. A ring position is reused only
// once its index has left [floor, frontier). A carry (adoption) does not
// write: it hands the record's frames, with their indices, to the record of
// the same identity in the next plan. A material record never leaves a
// stale frame readable: a skipped range either is written or moves `floor`
// (restartAt()).
// O6 (inv. 46) MISSING IS NEVER INVENTED: a material read outside [floor,
// frontier) reports MISSING; a stream read never plays a frame of another
// timeline (readBack() offers only `timeline`'s frames, and a reposition
// zeroes it), nor a frame below `floor` (silence, faded in), and a growing
// tap holds the old one until the new has history (the crossfade, A2).
//
// Pump (or worker) thread, by its one writer; no allocation; the ring is
// taken by finalize() on the main thread and moved, never shared (QBX-493).
struct twLiveOutputRecord {
    enum class Domain : std::uint8_t { Stream, Material };

    std::uint64_t key      = 0;    // node identity (the track's key)
    Domain        domain   = Domain::Stream;
    idx_t         channels = 1;
    std::size_t   cap      = 0;    // frames per channel
    float        *buf      = nullptr;   // planar, channels * cap, at (index % cap)
    offset_t      floor    = 0;    // first index really written and still held
    offset_t      frontier = 0;    // first index not yet written
    // Stream only (QBX-442, playback inv. 24): how many of the newest frames
    // held belong to the timeline being rendered NOW - zeroed at every
    // reposition that leaves the timeline (a seek, a wrap, a transport edge),
    // carried with the frames. Never more than held().
    std::uint64_t timeline = 0;
    // QBX-493: the buffer `buf` points into, when the record owns it (every
    // record finalize() makes; null over borrowed storage, as the unit tests
    // build). Its ONE owner; moved, never shared.
    twLiveRingPool::Ring ring;

    // Frames held: [floor, frontier), never more than cap.
    std::uint64_t held() const { return (std::uint64_t)( frontier - floor ); }
    // The ring position of `index` (any index, negative too).
    std::size_t at( offset_t index ) const
    {
        const offset_t c = (offset_t)cap;
        const offset_t m = index % c;
        return (std::size_t)( m < 0 ? m + c : m );
    }
    float *channel( idx_t c ) const { return buf + (std::size_t)c * cap; }

    // THE ONE WRITE (O4): `n` frames of `src` (planar, `nch` channels; the
    // record's channels past `nch` are not written; a null channel writes
    // silence) at `frontier`, which advances by n; `floor` follows so that
    // held() <= cap.
    void write( const float *const *src, idx_t nch, length_t n );

    // A reposition that leaves the timeline (QBX-442): nothing held is this
    // timeline's any more.
    void leaveTimeline() { timeline = 0; }
    // The ring was moved away (a swap carry): nothing is held.
    void forget() { floor = frontier; timeline = 0; }

    // STREAM READ through `tap` of the `n` frames whose output indices are
    // [at, at + n) (the block just written: at = frontier - n), into `io`
    // (planar, `nch` channels): frame i reads index at + i - tap.delay, which
    // is silence below `heldFrom` (the floor before the block was written),
    // then the fade-in after `tap.validFrom` and the crossfade from
    // `tap.fadeFromDelay`. Does not advance the tap (streamStep() does).
    void readStream( const twLiveStreamTap &tap, float *const *io, idx_t nch, offset_t at,
                     length_t n, offset_t heldFrom ) const;
    // The stream's block: write `io` at the frontier, then read it back
    // through `tap` in place (so a delay shorter than the block reads what
    // was just written), and advance the tap. This is runDelayLine().
    void streamStep( twLiveStreamTap &tap, float *const *io, idx_t nch, length_t n );

    // STREAM READ of the input history (twLiveInputHistory): the frames this
    // timeline holds before the frontier, and the `n` frames that begin
    // `back` frames before it (n <= back) into `dst`; a frame older than the
    // timeline's, or a channel the record does not have, is silence.
    length_t timelineFrames() const;
    void readBack( sample_t *const *dst, idx_t nch, length_t back, length_t n ) const;

    // MATERIAL READ: frames [m, m + n) into `dst` (`nch` planar channels).
    // A frame outside [floor, frontier) is MISSING: written as silence and
    // counted in the return value. A channel the record does not have is
    // silence (not missing).
    length_t readMaterial( offset_t m, length_t n, float *const *dst, idx_t nch ) const;
    // A material record whose writer jumps (O4): the range it skipped is not
    // readable - `floor` and `frontier` move to `m`. (A rendered-ahead stream
    // record's new run, M6: a tail restart, a job's start at `want`.)
    void restartAt( offset_t m ) { floor = frontier = m; timeline = 0; }

    // READ AHEAD (QBX-505, plan 61 M6): a RENDERED-AHEAD record is written on
    // its job's thread (the join or tail worker, or the pump holding the
    // tail) and read on another (the pump, or the tail reading a job's), so
    // its reader never reads `floor` or `frontier` - the writer's own - but
    // the bounds the writer PUBLISHED after the frames (release; the job's
    // written(), the tail's startPos() and written()): [lo, hi), lo the run's
    // first index, hi its frontier. Only `buf`, `cap` and `channels`, fixed
    // while the run lasts, are read besides the frames.
    // heldAhead(): how many of the frames [idx, idx + n) are held as of
    // those bounds from idx on - 0 when idx is below lo, below hi - cap
    // (lapped), or at or past hi (O3: never a frame at or after the
    // frontier seen), else min(n, hi - idx).
    length_t heldAhead( offset_t idx, length_t n, offset_t lo, offset_t hi ) const;
    // readAhead(): those frames into `dst` (planar, `nch` channels `stride`
    // apart; a channel the record does not have is not written). `whole`:
    // all n or nothing (0, nothing copied); else the held ones from idx.
    // Returns the frames copied.
    length_t readAhead( offset_t idx, length_t n, float *dst, std::size_t stride, idx_t nch,
                        offset_t lo, offset_t hi, bool whole ) const;
};

#endif
