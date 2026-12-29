#ifndef _TW_LIVE_OWNER_H_
#define _TW_LIVE_OWNER_H_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace audio { class twPluginSlotProcessor; }
class twLivePlan;

// THE LIVE LANE'S OWNER TABLE (QBX-499, plan 61 M1 §3.1; playback inv. 38).
//
// Every track of the live lane has ONE owner - the freeze path, the pump, or
// one worker job (the join or the hand-back tail) - and one insert of a track
// may carry an OVERRIDE: a staying generator the join worker re-chases
// (inv. 33) is the job's while the rest of its chain is the pump's. The owner
// of a track owns its processors, its delay lines, its held frozen pages and
// its scratch; the unit is the track, not the processor (a folder or an audio
// track with no insert still has a line).
//
// THE TABLE DECIDES ON THE PUMP (QBX-500, plan 61 M2, playback inv. 43). The
// table MIRRORS each transfer at the edge that makes it
// (LiveGraphPump::transfer_(), §3.1's table: the authority of each edge stays
// where it was), and every ownership decision the pump makes - a render, a
// reposition, a pre-roll, a carry, a catch-up, a transport application - asks
// mayRender(). A check at the end of every pump wake compares the table with
// the membership the jobs were built from (twLivePlan::isTailMember(), the
// pump's isJobMember(), the live job's processors and re-chases) and counts
// each disagreement (LiveGraphPump::ownerShadowDisagreements()). In M1 (QBX-499)
// the table was that check's shadow and the masks decided.
//
// PUMP-ONLY. The table is indexed by the PUMP's adopted plan and remapped by
// IDENTITY at each adoption (a track's key when non-zero, else its first
// insert; a track with neither starts at Pump in each plan). Workers never read
// it: they render their job's member list. It is allocated at an adoption or at
// a job's post, never inside a block (inv. 15).
enum class twLiveOwner : std::uint8_t { Freeze = 0, Pump = 1, Join = 2, Tail = 3 };

// The owner's CRITICALITY CLASS (§3.6): the RT is hard (it owns no entry),
// the pump firm (a late block is dead), the worker jobs soft (a late frame is a
// fade, by the overload order, inv. 42), the freeze path soft and anticipative
// (it renders ahead; a miss is a counted page miss).
enum class twLiveCriticality : std::uint8_t { Hard = 0, Firm = 1, Soft = 2, Anticipative = 3 };

inline twLiveCriticality twLiveCriticalityOf( twLiveOwner o )
{
    switch( o ) {
    case twLiveOwner::Pump:   return twLiveCriticality::Firm;
    case twLiveOwner::Join:
    case twLiveOwner::Tail:   return twLiveCriticality::Soft;
    case twLiveOwner::Freeze: return twLiveCriticality::Anticipative;
    }
    return twLiveCriticality::Hard;
}

// THE EDGES the pump mirrors (§3.1's table), one counter each.
//   Arm          Freeze -> Pump   a track the adopted plan names for the first time
//                                 (SLiveMonitor set it live-owned before publishing)
//   JoinPost     Pump -> Job      decideJoin() posts the job (an arrival, a re-chase)
//   TailHandOff  Pump -> Job      a plan whose tail masks the track is adopted
//   JoinRelease  Job -> Pump      releaseJoin(): the hand-back, or a cancelled job let go
//   TailTake     Job -> Pump      pumpTake() at a seek: the pump renders the tail itself
//   TailGive     Pump -> Job      ...and gives it back (pumpRelease())
//   JoinToTail   Job -> Job       the join's part of a departing track goes to its tail
//   Claim        Job -> Freeze    the monitor claimed the tail (Released), observed
//   TakeBack     Freeze -> Job    the monitor took a claimed tail back (inv. 34), observed
//   TailCancel   Job -> Pump      a plan that no longer masks a departing track names it
//                                 (the hand-back abandoned: an arm over a disarm)
//   Leave        any -> gone      the adopted plan no longer names the track
enum class twLiveEdge : std::uint8_t {
    Arm = 0, JoinPost, TailHandOff, JoinRelease, TailTake, TailGive, JoinToTail, Claim,
    TakeBack, TailCancel, Leave, kCount
};
const char *twLiveEdgeName( twLiveEdge e );
const char *twLiveOwnerName( twLiveOwner o );

// One entry: owner (bits 0-3), criticality (bits 4-7), job id (bits 16-31).
struct twLiveOwnerEntry {
    twLiveOwner   owner = twLiveOwner::Pump;
    std::uint16_t job   = 0;
    static std::uint32_t pack( twLiveOwner o, std::uint16_t job )
    {
        return (std::uint32_t)o | ( (std::uint32_t)twLiveCriticalityOf( o ) << 4 ) |
               ( (std::uint32_t)job << 16 );
    }
    static twLiveOwnerEntry unpack( std::uint32_t v )
    {
        twLiveOwnerEntry e;
        e.owner = (twLiveOwner)( v & 0xfu );
        e.job   = (std::uint16_t)( v >> 16 );
        return e;
    }
    static twLiveCriticality criticality( std::uint32_t v ) { return (twLiveCriticality)( ( v >> 4 ) & 0xfu ); }
    bool operator==( const twLiveOwnerEntry &o ) const
    {
        // Freeze and Pump carry no job: only a job's id is part of its owner.
        if( owner != o.owner ) return false;
        return ( owner != twLiveOwner::Join && owner != twLiveOwner::Tail ) || job == o.job;
    }
    bool operator!=( const twLiveOwnerEntry &o ) const { return !( *this == o ); }
};

class twLiveOwnerTable {
public:
    struct Identity {
        std::uint64_t                      key = 0;
        const audio::twPluginSlotProcessor *ins = nullptr;
        bool any() const { return key != 0 || ins != nullptr; }
        bool operator==( const Identity &o ) const
        {
            if( key != 0 || o.key != 0 ) return key == o.key;
            return ins != nullptr && ins == o.ins;
        }
    };

    std::size_t size() const { return ids_.size(); }
    const Identity &identity( std::size_t i ) const { return ids_[i]; }
    twLiveOwnerEntry track( std::size_t i ) const
    { return twLiveOwnerEntry::unpack( ent_[i].load( std::memory_order_relaxed ) ); }
    std::uint32_t trackRaw( std::size_t i ) const { return ent_[i].load( std::memory_order_relaxed ); }
    void setTrack( std::size_t i, twLiveOwnerEntry e )
    { ent_[i].store( twLiveOwnerEntry::pack( e.owner, e.job ), std::memory_order_relaxed ); }

    // The insert overrides (at most one per re-chased generator of the job).
    std::size_t overrides() const { return ovN_; }
    const audio::twPluginSlotProcessor *overrideProc( std::size_t i ) const { return ovProc_[i]; }
    twLiveOwnerEntry overrideEntry( std::size_t i ) const
    { return twLiveOwnerEntry::unpack( ovEnt_[i].load( std::memory_order_relaxed ) ); }
    // -1 = no override for `p`.
    int findOverride( const audio::twPluginSlotProcessor *p ) const
    {
        for( std::size_t i = 0; i < ovN_; ++i ) if( ovProc_[i] == p ) return (int)i;
        return -1;
    }
    // Capacity for `n` overrides, the ones held kept (an allocation: at a
    // job's post, which allocates the job too, or at an adoption).
    void reserveOverrides( std::size_t n );
    // False when full (never: reserveOverrides() sizes it at the post).
    bool addOverride( const audio::twPluginSlotProcessor *p, twLiveOwnerEntry e );
    void removeOverride( std::size_t i );

    // Rebuild for `plan`: one entry per track, `fresh` for a track whose
    // identity `old` does not hold; `carried[i]` = the old index (-1 = none),
    // `left` = old indices no new track took. Allocates (adoption only).
    void remap( const twLivePlan &plan, twLiveOwnerEntry fresh, std::vector<int> &carried,
                std::vector<int> &left, std::vector<twLiveOwnerEntry> &oldOwners );

    static Identity identityOf( const twLivePlan &plan, std::size_t track );

private:
    std::vector<Identity>                         ids_;
    std::unique_ptr<std::atomic<std::uint32_t>[]> ent_;
    std::vector<const audio::twPluginSlotProcessor *> ovProc_;
    std::unique_ptr<std::atomic<std::uint32_t>[]>     ovEnt_;
    std::size_t                                       ovN_   = 0;
    std::size_t                                       ovCap_ = 0;
};

#endif  // _TW_LIVE_OWNER_H_
