#ifndef _TW_LIVE_RENDER_H_
#define _TW_LIVE_RENDER_H_

#include "tw/core/twtypes.h"
#include "tw/playback/twliveplan.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

class twComponent;
class twOutputPage;

// ONE TRACK OF A LIVE PLAN, BLOCK-WISE (proposal 21 L1a design D1; QBX-454).
//
// This is the render LiveGraphPump has always made for every plan track - the
// source, the live children, the frozen inputs, the inserts, the fader, the
// channel map and the alignment line - lifted out of the pump so that the one
// other thread allowed to render a live-owned processor, the pump's TAIL
// WORKER (twlivetail.h, playback inv. 22), renders the departing members of a
// hand-back with exactly the same code. Two copies would drift; the tail is
// only right if it is the live run's own continuation, sample for sample.
//
// The per-THREAD state of that render lives in twLiveRenderState: the pointer
// arrays, the retained frozen pages, the read-offset crossfades, the
// positional moves and a blend scratch. The per-TRACK state - the plan's
// scratch blocks and its delay lines - lives in the plan and is partitioned by
// track: the pump renders the tracks its owner table gives it
// (LiveGraphPump::mayRender(), playback inv. 43), the tail worker its job's
// members (the plan's tailMask, twLivePlan::isTailMember()), the join worker
// its job's, and no track is ever rendered by both.

// QBX-428: a POSITIONAL input (the metronome) whose read offset an adopted plan
// moved is pulled through pullAcrossMove() from the first block rendered with
// the new offset (`at`) until the next reposition. Keyed by the plan track's key.
struct twLivePositionalMove {
    std::uint64_t key   = 0;
    std::int64_t  from  = 0;
    std::int64_t  to    = 0;
    offset_t      at    = 0;
    bool          begun = false;   // `at` is set
};

struct twLiveRenderState {
    // One retained page per frozen input of the plan, flattened [track][input]
    // - "keep the previous page like twLevelProbe" (design D1).
    std::vector<std::shared_ptr<twOutputPage> > heldPages;
    std::vector<std::size_t>                    pageBase;
    // Which of a track's two scratch buffers holds its RESULT, per track.
    std::vector<int>                            resultBuf;
    // Pointer arrays handed to render()/pull(), sized for the widest track.
    std::vector<const float *>                  inPtrs;
    std::vector<float *>                        outPtrs;
    // PROPOSAL 60 M10: a frozen input whose read offset the adopted plan moved
    // is read at BOTH offsets for the plan's fadeFrames and blended (D12).
    // Flattened like heldPages; fadeDone >= the plan's fadeFrames = none.
    std::vector<std::int64_t>                   fadeFromOffset;
    std::vector<std::uint32_t>                  fadeDone;
    std::vector<twLivePositionalMove>           posMoves;
    // Two planar scratch blocks (widest x block) for that blend and for
    // feeding a bypass line with an insert's input.
    std::vector<float>                          fadeScratch;

    // THE PUMP renders the tracks its owner table gives it (inv. 43), skips
    // a live child that is a tail MEMBER (twLivePlan::isTailMember(): the
    // tail's block stands in for it) and sums `tailBlock` at the plan's
    // tailParent in its place. THE TAIL WORKER renders only its members,
    // whose live children are members too, and never pulls an input:
    // a device stream is the pump's alone (twLiveInputSource::pull), and a
    // departing track's monitored input ends at the hand-back.
    bool pump = true;

    // QBX-460 (playback inv. 29): THE JOIN. On the pump, 1 for every track its
    // JOIN WORKER renders (an arrival whose chase is off the critical path,
    // twlivejoin.h): MEMBERSHIP (the pump reads it as isJobMember(); whether
    // it renders the track is the owner table's answer, which is the job's
    // from the post to the release), and the sum-side skip of such a live
    // child of a track it renders, summing `joinBlk[child]` in its place
    // (planar, the child's channels, `joinStride` apart; null = silence: the
    // arriving track is still waiting). Empty everywhere else. Sized by the
    // pump on plan adoption, written by it between blocks.
    std::vector<char>          joinMask;
    std::vector<const float *> joinBlk;
    std::size_t                joinStride = 0;

    // QBX-482 (playback inv. 33): A RE-CHASED STAYING GENERATOR. On the pump,
    // one entry per insert the JOIN WORKER holds for a re-chase (its mapping
    // changed on a kept run): `render` false - the pump does not render it
    // and its output is the pass-through plus `blk` (planar, the track's
    // channels, `stride` apart; null = nothing: the generator is waiting),
    // in a chain pre-roll the pass-through alone; `render` true - the pump
    // renders it again (handed back) and, while `rampDone < rampN`, scales
    // its own contribution (output minus pass-through) by rampDone / rampN,
    // the fade-in a late hand-back still owes. Empty everywhere else. Sized
    // by the pump in the call that posts the job or adopts a plan, written by
    // it between blocks.
    struct InsertSubst {
        int            track    = -1;
        int            slot     = -1;
        const float   *blk      = nullptr;
        std::size_t    stride   = 0;
        bool           render   = false;
        std::uint32_t  rampDone = 0;
        std::uint32_t  rampN    = 0;
    };
    std::vector<InsertSubst>   subst;

    // QBX-492 (playback inv. 29 as amended): AN ARRIVING GENERATOR'S OWN
    // OUTPUT, kept by the JOIN WORKER for its history. One entry per insert
    // the worker taps: after the insert renders (not in a chain pre-roll, not
    // substituted), its own contribution - output minus the pass-through -
    // is copied to `dst` (planar, the track's channels, `stride` apart) and
    // `hit` set. `track` -1 = off. Empty everywhere but on the join worker;
    // sized by the job's constructor (the pump's adoption).
    struct InsertTap {
        int          track  = -1;
        int          slot   = -1;
        float       *dst    = nullptr;
        std::size_t  stride = 0;
        bool         hit    = false;
    };
    std::vector<InsertTap>     taps;
    // QBX-492: frozen inputs the JOIN WORKER no longer sums (flattened like
    // heldPages; non-zero = skipped): a member of an arriving folder armed
    // while the folder arrives is live from that plan on - the pump renders
    // it - so its frozen copy in the job's plan stops, as a frozen copy does
    // at any arm. Empty everywhere but on the join worker.
    std::vector<char>          frozenMute;

    // Counters, owned by the caller (may be null).
    std::atomic<std::uint64_t> *frozenMisses = nullptr;
    std::atomic<std::uint64_t> *shortfalls   = nullptr;

    // Size every vector for `plan` (null: empty). ALLOCATES: on plan
    // adoption (the pump) or on the main thread (the tail worker's copy).
    void adopt( const twLivePlan *plan );
};

namespace twlive {

// Render track `index` of `plan` for [pos, pos + frames) into its scratch and
// record the result buffer in rs.resultBuf. `tailBlock` (planar, `tailCh`
// channels, `frames` each; null = silence) is what the pump sums at
// plan.tailParent in place of the masked children. Pump or tail worker thread;
// no allocation.
//
// `preRoll` (QBX-442, playback inv. 24): non-null renders the track as part
// of the pump's CHAIN PRE-ROLL before an arrival or a reposition - output
// discarded by the caller, so no counter moves for it: no input is pulled
// (a device stream is consumed only by the blocks the RT plays; the pre-roll
// runs on silence there), a live child is summed only if it is pre-rolled too
// ((*preRoll)[child] != 0; its scratch holds this pre-roll block), the frozen
// inputs are read without retaining a page, without the read-offset crossfade
// and without counting a miss, and no insert is handed its input history.
// Everything stateful the block would touch - the inserts' runs, the bypass
// and alignment lines - is advanced exactly as a block at `pos` would.
void renderLiveTrack( twLiveRenderState &rs, const twLivePlan &plan, int index,
                      length_t frames, offset_t pos,
                      const float *const *tailBlock = nullptr, idx_t tailCh = 0,
                      const std::vector<char> *preRoll = nullptr );

// Sum one frozen input's page at `pos` into `dst` (planar, `channels` x
// `frames`). Returns false on a miss - silence for that input this block.
// `pos` is the READ position (the block's position plus the input's
// frozenOffset), and may be below 0 (silence there). `keep` false reads
// without the per-input retained page: the old offset of a crossfade must not
// evict the page the new one keeps.
bool sumFrozenInput( twLiveRenderState &rs, int trackIndex, std::size_t inputIndex,
                     const std::shared_ptr<twComponent> &comp, float *dst,
                     std::size_t stride, idx_t channels, length_t frames, offset_t pos,
                     bool keep = true );

}  // namespace twlive

#endif  // _TW_LIVE_RENDER_H_
