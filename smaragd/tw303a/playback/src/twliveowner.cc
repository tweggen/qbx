#include "tw/playback/twliveowner.h"

#include "tw/playback/twliveplan.h"

// QBX-499 (plan 61 M1): the owner table. See twliveowner.h.

const char *twLiveEdgeName( twLiveEdge e )
{
    switch( e ) {
    case twLiveEdge::Arm:         return "arm";
    case twLiveEdge::JoinPost:    return "joinPost";
    case twLiveEdge::TailHandOff: return "tailHandOff";
    case twLiveEdge::JoinRelease: return "joinRelease";
    case twLiveEdge::TailTake:    return "tailTake";
    case twLiveEdge::TailGive:    return "tailGive";
    case twLiveEdge::JoinToTail:  return "joinToTail";
    case twLiveEdge::Claim:       return "claim";
    case twLiveEdge::TakeBack:    return "takeBack";
    case twLiveEdge::TailCancel:  return "tailCancel";
    case twLiveEdge::Leave:       return "leave";
    default:                      return "?";
    }
}

const char *twLiveOwnerName( twLiveOwner o )
{
    switch( o ) {
    case twLiveOwner::Freeze: return "freeze";
    case twLiveOwner::Pump:   return "pump";
    case twLiveOwner::Join:   return "join";
    case twLiveOwner::Tail:   return "tail";
    }
    return "?";
}

twLiveOwnerTable::Identity twLiveOwnerTable::identityOf( const twLivePlan &plan, std::size_t track )
{
    Identity id;
    if( track >= plan.tracks.size() ) return id;
    const twLiveTrackPlan &t = plan.tracks[track];
    id.key = t.key;
    if( id.key == 0 )
        for( const std::shared_ptr<audio::twPluginSlotProcessor> &sp : t.inserts )
            if( sp ) { id.ins = sp.get(); break; }
    return id;
}

void twLiveOwnerTable::remap( const twLivePlan &plan, twLiveOwnerEntry fresh,
                              std::vector<int> &carried, std::vector<int> &left,
                              std::vector<twLiveOwnerEntry> &oldOwners )
{
    const std::size_t n = plan.tracks.size(), m = ids_.size();
    oldOwners.assign( m, twLiveOwnerEntry{} );
    for( std::size_t j = 0; j < m; ++j ) oldOwners[j] = track( j );
    std::vector<Identity> ids( n );
    std::unique_ptr<std::atomic<std::uint32_t>[]> ent( n ? new std::atomic<std::uint32_t>[n] : nullptr );
    std::vector<char> taken( m, 0 );
    carried.assign( n, -1 );
    for( std::size_t i = 0; i < n; ++i ) {
        ids[i] = identityOf( plan, i );
        int from = -1;
        if( ids[i].any() )
            for( std::size_t j = 0; j < m; ++j )
                if( !taken[j] && ids_[j] == ids[i] ) { from = (int)j; break; }
        carried[i] = from;
        twLiveOwnerEntry e = fresh;
        if( from >= 0 ) {
            taken[(std::size_t)from] = 1;
            e = oldOwners[(std::size_t)from];
        }
        ent[i].store( twLiveOwnerEntry::pack( e.owner, e.job ), std::memory_order_relaxed );
    }
    left.clear();
    for( std::size_t j = 0; j < m; ++j ) if( !taken[j] ) left.push_back( (int)j );
    ids_.swap( ids );
    ent_.swap( ent );
}

void twLiveOwnerTable::reserveOverrides( std::size_t n )
{
    if( n <= ovCap_ ) return;
    std::vector<const audio::twPluginSlotProcessor *> p( n, nullptr );
    std::unique_ptr<std::atomic<std::uint32_t>[]> e( new std::atomic<std::uint32_t>[n] );
    for( std::size_t i = 0; i < n; ++i ) e[i].store( 0, std::memory_order_relaxed );
    for( std::size_t i = 0; i < ovN_; ++i ) {
        p[i] = ovProc_[i];
        e[i].store( ovEnt_[i].load( std::memory_order_relaxed ), std::memory_order_relaxed );
    }
    ovProc_.swap( p );
    ovEnt_.swap( e );
    ovCap_ = n;
}

bool twLiveOwnerTable::addOverride( const audio::twPluginSlotProcessor *p, twLiveOwnerEntry e )
{
    const int at = findOverride( p );
    if( at >= 0 ) {
        ovEnt_[(std::size_t)at].store( twLiveOwnerEntry::pack( e.owner, e.job ), std::memory_order_relaxed );
        return true;
    }
    if( ovN_ >= ovCap_ ) return false;
    ovProc_[ovN_] = p;
    ovEnt_[ovN_].store( twLiveOwnerEntry::pack( e.owner, e.job ), std::memory_order_relaxed );
    ++ovN_;
    return true;
}

void twLiveOwnerTable::removeOverride( std::size_t i )
{
    if( i >= ovN_ ) return;
    for( std::size_t k = i + 1; k < ovN_; ++k ) {
        ovProc_[k - 1] = ovProc_[k];
        ovEnt_[k - 1].store( ovEnt_[k].load( std::memory_order_relaxed ), std::memory_order_relaxed );
    }
    --ovN_;
    ovProc_[ovN_] = nullptr;
}
