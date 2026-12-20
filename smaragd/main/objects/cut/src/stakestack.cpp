#include "app/objects/cut/stakestack.h"
#include <utility>
#include <vector>
#include "app/model/sautofade.h"
#include "app/model/sclipwindow.h"
#include "app/model/slink.h"
#include "app/model/sproject.h"
#include "app/model/sappcontext.h"
#include "app/persistence/sprojectloader.h"
#include "tw/graph/twcomponent.h"
#include "tw/graph/tw_freeze_context.h"
#include "tw/core/twfraction.h"
#include "tw/events/tweventclipset.h"
#include "tw/events/tweventseq.h"
#include "tw/events/twtempomap.h"

#include <QDomElement>
#include <QtGlobal>
#include <QPainter>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

// ---------------------------------------------------------------------------
// Silent placeholder component, served while no take is active. App-side
// twComponent subclassing keeps objects/cut free of a tw/mix dependency
// (twRewire would do the same job but lives outside this slice's engine
// surface — see tools/check_layering.py).
// ---------------------------------------------------------------------------
namespace {
class STakeSilence : public twComponent
{
public:
    explicit STakeSilence( tw303aEnvironment &e ) : twComponent( e ) {}
    bool isSeekable() const override { return true; }
    int seekTo( offset_t ) override { return 0; }
    void reset() override {}
    length_t renderFrames( sample_t *out, length_t n, const sample_t *,
                           length_t, idx_t ) override {
        ::memset( out, 0, n * sizeof( sample_t ) );
        return n;
    }
    void createOutputLatches() override {}
    idx_t getNInputs() const override { return 0; }
    idx_t getNOutputs() const override { return 1; }
    const char *getInputName( idx_t ) const override { return nullptr; }
    const char *getOutputName( idx_t ) const override { return "silence"; }
};
}  // namespace

// ---------------------------------------------------------------------------
// STakeStack
// ---------------------------------------------------------------------------

STakeStack::STakeStack( SProject *project )
    : SObject( project )
{
}

STakeStack::~STakeStack()
{
    delete inlineRenderer_;
    cpSilence_.reset();
}

SObject *STakeStack::takeObjectAt( int index ) const
{
    // THE TAKE LIST belongs to the main thread: every take, the active one
    // included, is reached through here (QBX-421).
    offModelThread_( "STakeStack::takeObjectAt (the take list)" );
    if( index < 0 || index >= childCount() ) return nullptr;
    SLink *lk = childAt( index );
    return lk ? &lk->getSObject() : nullptr;
}

SClipWindow *STakeStack::takeAt( int index ) const
{
    return SClipWindow::of( takeObjectAt( index ) );
}

SContentKind STakeStack::contentKind() const
{
    // Homogeneous by construction (insertTake refuses a mismatch), so the
    // first take answers for the column. An empty column cannot occur in a
    // loaded project (invariant 3) but can exist for an instant while one is
    // being built — Audio is the default everywhere else too.
    if( SObject *first = takeObjectAt( 0 ) ) return first->contentKind();
    return SContentKind::Audio;
}

SLink *STakeStack::insertTake( SClipWindow &window, int atIndex,
                               offset_t tStart, length_t tLen )
{
    SObject &obj = window.asObject();
    if( childCount() > 0 && window.contentKind() != contentKind() ) {
        qWarning( "STakeStack: refusing a take of content kind %d into a "
                  "column of kind %d — a take is an ALTERNATIVE for the same "
                  "region, not a different instrument.",
                  (int) window.contentKind(), (int) contentKind() );
        return nullptr;
    }
    if( tStart < 0 ) tStart = 0;
    SLink *lk = new SLink( obj, nullptr );
    // THE TAKE'S EXTENT START (invariant 1′). It was unconditionally 0 before
    // plan 53 §4.1, and the default still is — which is what keeps every
    // caller written before extents correct without a change.
    lk->setStartTime( tStart );
    lk->setParent( this );                     // appends to childOrder_
    if( atIndex >= 0 && atIndex < childCount() - 1 ) {
        moveChildToIndex( childCount() - 1, atIndex );
        if( atIndex <= activeTake_ )
            ++activeTake_;                     // keep pointing at the same take
    }
    // tLen < 0 MEANS "the window's own duration", which is the duration every
    // pre-extent caller had already sized its window to; an explicit length
    // (add-take length=) narrows the window to it instead.
    if( tLen >= 0 ) window.setDurationFromTimeline( tLen );
    const length_t len = ( tLen >= 0 ) ? tLen : window.duration();
    // THE COLUMN GROWS TO COVER THE NEW TAKE, never shrinks. That is what
    // makes the FIRST take of a fresh column establish its length, exactly as
    // take 0 used to answer for it before duration_ existed.
    if( tStart + (offset_t) len > (offset_t) duration_ )
        duration_ = (length_t) ( tStart + (offset_t) len );
    // THE TAKE'S RECORDED RANGE (QBX-472): what it shows as it ENTERS the
    // column, in its own source units. The loader overwrites it from
    // `<recorded>` where the file says more.
    recorded_[ lk ] = RecordedRange{
        window.contentAnchorExact(),
        window.timelineToSourceExact( Fraction( (int64_t) len ) ) };
    QObject::connect( &obj, SIGNAL( durationChanged( length_t ) ),
                      this, SLOT( onTakeCutChanged( length_t ) ) );
    // Its EVENTS too (QBX-189): a note edit on a take changes nothing a
    // durationChanged announces, and the synthesised sequence holds the
    // take's events.
    QObject::connect( &obj, SIGNAL( eventsChanged( offset_t ) ),
                      this, SLOT( onTakeEventsChanged( offset_t ) ) );
    refreshPartial_();
    compInputsChanged_();
    return lk;
}

// --- take extents (invariant 1′, plan 53 §4.1) ------------------------------

offset_t STakeStack::takeExtentStart( int index ) const
{
    SLink *lk = childAt( index );
    return lk ? lk->getStartTime() : 0;
}

length_t STakeStack::takeExtentLength( int index ) const
{
    SClipWindow *w = takeAt( index );
    return w ? w->duration() : 0;
}

bool STakeStack::takeIsFullExtent( int index ) const
{
    if( index < 0 || index >= childCount() ) return false;
    return takeExtentStart( index ) == 0
        && takeExtentLength( index ) == duration_;
}

void STakeStack::setTakeExtent( int index, offset_t tStart, length_t len )
{
    SLink *lk = childAt( index );
    SClipWindow *w = takeAt( index );
    if( !lk || !w ) return;
    if( tStart < 0 ) tStart = 0;
    if( len < 0 ) len = w->durationBlocking();
    if( len < 1 ) len = 1;
    lk->setStartTime( tStart );
    w->setDurationFromTimeline( len );
    if( tStart + (offset_t) len > (offset_t) duration_ )
        duration_ = (length_t) ( tStart + (offset_t) len );
    refreshPartial_();
    compInputsChanged_();
}

offset_t STakeStack::nextCompEdgeAfter( offset_t columnPos ) const
{
    offset_t edge = -1;
    const auto nearer = [&edge, columnPos]( offset_t cand ) {
        if( cand <= columnPos ) return;
        if( edge < 0 || cand < edge ) edge = cand;
    };

    // The map's boundaries. Segments are sorted, so the first one past
    // `columnPos` is the nearest and no later one can beat it.
    for( const twCompSegment &cs : compMap_.segments() )
        if( (offset_t) cs.at > columnPos ) { nearer( (offset_t) cs.at ); break; }

    // ...and the chosen take's own extent edges. `takeIndexAt` gives -1 where
    // the chosen take has no material, and the run of -1 ends where that
    // take's material BEGINS — so the edge to find is the extent's start when
    // we are before it and its end when we are inside it, which is exactly
    // `twCompColumn::nextTakeEdgeAfter_nolock`.
    const int t = compMap_.takeAt( (int64_t) columnPos );
    const int chosen = ( t >= 0 && t < childCount() ) ? t : activeTake_;
    if( chosen >= 0 && chosen < childCount() ) {
        const offset_t exStart = takeExtentStart( chosen );
        const offset_t exEnd   = takeExtentEnd( chosen );
        if( columnPos < exStart )     nearer( exStart );
        else if( columnPos < exEnd )  nearer( exEnd );
    }

    if( edge >= (offset_t) duration_ ) return -1;   // holds to the column's end
    return edge;
}

twCompColumn::TakeExtent STakeStack::compExtentOf_( int i ) const
{
    // Clamped exactly as `twCompColumn::setInputExtent` clamps it, so the
    // column and `compXfadeAt` hold the same extent and not merely similar
    // ones.
    twCompColumn::TakeExtent e;
    e.start = takeExtentStart( i );
    if( e.start < 0 ) e.start = 0;
    e.len = takeExtentLength( i );
    return e;
}

int64_t STakeStack::compAutoXfade_() const
{
    // Clamped as `twCompColumn::setAutoXfade` clamps it, for the same reason.
    const int64_t f = (int64_t) sautofade::framesOf( getProjectSafe() );
    return f > 0 ? f : 0;
}

twCompColumn::XfadeSpan STakeStack::compXfadeAt( offset_t columnPos ) const
{
    // THE RENDER'S OWN RULE (QBX-196): `xfadeSpanOf` is the body of
    // `twCompColumn::xfadeSpan_nolock`, which `runAt_nolock` asks for every
    // boundary of every page. Asked here with the state `publishCompColumn`
    // hands the column -- the map, the active take, `compExtentOf_` and
    // `compAutoXfade_` -- so a picture drawn from this answer is the fade that
    // is heard, clamps and auto-fade included, and never a reading of
    // `twCompSegment::xfade`.
    const std::vector<twCompSegment> &segs = compMap_.segments();
    for( size_t i = 0; i < segs.size(); ++i ) {
        if( (offset_t) segs[ i ].at < columnPos ) continue;
        if( (offset_t) segs[ i ].at > columnPos ) break;
        return twCompColumn::xfadeSpanOf(
            compMap_, activeTake_, nTakes(), compAutoXfade_(), i,
            [this]( int t ) { return compExtentOf_( t ); } );
    }
    // Not a segment boundary -- an extent edge, or nowhere: the render cuts
    // hard there, and so does the answer.
    twCompColumn::XfadeSpan cut;
    cut.start = columnPos;
    return cut;
}

length_t STakeStack::derivedDuration() const
{
    length_t d = 0;
    for( int i = 0; i < childCount(); ++i ) {
        const offset_t e = takeExtentEnd( i );
        if( e > (offset_t) d ) d = (length_t) e;
    }
    return d;
}

void STakeStack::setColumnDuration( length_t duration )
{
    if( duration < 0 ) duration = 0;
    duration_ = duration;
    refreshPartial_();
    compInputsChanged_();
}

void STakeStack::refreshPartial_()
{
    bool partial = false;
    for( int i = 0; i < childCount(); ++i ) {
        if( !takeIsFullExtent( i ) ) { partial = true; break; }
    }
    hasPartial_ = partial;
}

void STakeStack::removeTake( int index )
{
    SLink *lk = childAt( index );
    if( !lk ) return;
    if( SObject *take = takeObjectAt( index ) ) {
        QObject::disconnect( take, SIGNAL( durationChanged( length_t ) ),
                             this, SLOT( onTakeCutChanged( length_t ) ) );
        QObject::disconnect( take, SIGNAL( eventsChanged( offset_t ) ),
                             this, SLOT( onTakeEventsChanged( offset_t ) ) );
    }
    recorded_.erase( lk );                     // QBX-472
    delete lk;                                 // refcount release → deleteLater
    if( activeTake_ == index ) {
        activeTake_ = -1;
        emit activeTakeChanged( activeTake_ );
    } else if( activeTake_ > index ) {
        --activeTake_;
    }
    // THE COMP MAP NEEDS THE SAME RENUMBERING (plan 53 B10), and it had none:
    // removing take 0 of a comped column left every segment pointing one take
    // off, and a segment naming the removed take pointed at an index that no
    // longer exists.
    //
    // Mirroring the activeTake_ arithmetic directly above, segment by segment:
    // a segment naming the removed take is DROPPED -- the previous segment
    // then extends over its range, which is the only sensible answer once the
    // material it selected is gone -- and a segment above it is decremented.
    //
    // normalized() (inside setCompMap, and applied here through the same
    // constructor) merges the adjacent same-take segments a drop can create,
    // and re-zeroes a first segment's meaningless xfade. Dropping the FIRST
    // segment leaves the map starting later, so positions before the new first
    // one fall back to activeTake_ -- which has just been renumbered too.
    if( !compMap_.empty() ) {
        std::vector<twCompSegment> kept;
        kept.reserve( compMap_.segments().size() );
        for( const twCompSegment &sg : compMap_.segments() ) {
            if( sg.take == index ) continue;
            twCompSegment out = sg;
            if( out.take > index ) --out.take;
            kept.push_back( out );
        }
        // Assigned directly rather than through setCompMap(), which would emit
        // its own durationChanged: the emit at the end of this function is the
        // one that publishes this change, so the track resyncs once.
        compMap_ = twCompMap( std::move( kept ) ).normalized();
        syncCompTicks_();
    }
    // THE COLUMN KEEPS ITS LENGTH (invariant 1′). Removing a take does not
    // shrink the column: duration_ is the column's own property now, and a
    // span whose only take just went away is a span that plays SILENCE — not
    // a reason to move the clip's right edge under the user.
    refreshPartial_();
    compInputsChanged_();
    // Track resync (updateClip resets the clip state chain; the render path
    // to the root is re-frozen, siblings keep their caches). Blocking read:
    // never the stale try-lock duration (proposal 19 Phase 2b).
    emit durationChanged( getDurationBlocking() );
}

void STakeStack::setActiveTake( int index )
{
    if( index < -1 || index >= childCount() ) return;
    if( index == activeTake_ ) return;
    activeTake_ = index;                       // the mutation …
    compInputsChanged_();
    emit activeTakeChanged( index );
    // … then the notification (proposal 15 ordering): the track's slot runs
    // updateClip (content-epoch bump + state-chain reset — our component
    // identity just changed) and invalidateRenderPath. During playback,
    // proposal 16 serves the old take until the new pages land.
    // Blocking read: never the stale try-lock duration (proposal 19 Phase 2b).
    emit durationChanged( getDurationBlocking() );
}

void STakeStack::setCompMap( const twCompMap &map )
{
    const twCompMap next = map.normalized();
    if( next == compMap_ ) return;
    compMap_ = next;                           // the mutation ...
    syncCompTicks_();
    compInputsChanged_();
    // ... then the notification, in the SAME order and by the SAME route
    // `setActiveTake` uses (proposal 15 ordering): the track's slot runs
    // updateClip -- a content-epoch bump and a state-chain reset, because our
    // component identity just changed -- and invalidateRenderPath. N1 has no
    // consumer, so this publishes a change nothing hears yet; wiring it now is
    // what means N2 adds a component and no plumbing.
    emit durationChanged( getDurationBlocking() );
}

// --- the comp map's musical anchor (plan 53 P3) -----------------------------

void STakeStack::syncCompTicks_()
{
    compTicks_.clear();
    if( contentKind() != SContentKind::Event || compMap_.empty() ) return;
    const twTempoMap &tmap = getProject().tempoMap();
    const int         rate = getProject().getSRate();
    compTicks_.reserve( compMap_.segments().size() );
    for( const twCompSegment &sg : compMap_.segments() )
        compTicks_.push_back(
            tmap.framesToTickLen( (int64_t) sg.at, rate ).ticks() );
}

bool STakeStack::rederiveMusicalPositions()
{
    // An AUDIO column's comp boundary is a position in a recording and must
    // not move when the tempo does -- the same asymmetry `onTakeCutChanged`
    // explains for `duration_`. So: event columns only, and only when
    // `syncCompTicks_` had something to record.
    if( contentKind() != SContentKind::Event ) return false;

    // THE COLUMN'S LENGTH, AGAIN, AND THE ORDER IS THE WHOLE REASON.
    // `onTakeCutChanged` already follows `derivedDuration()` for an event
    // column, but it only fires on a TAKE's duration change -- and a tempo
    // edit moves each take's extent in two independent steps, the LINK's start
    // (`rederiveStartTime`) and the WINDOW's length. Whichever runs second is
    // not announced, so `duration_` could be left mid-move: measured on an
    // undo of `set-tempo` over a two-bar column, `extents=[0-192000;
    // 96000-192000] duration=288000`, which is 192000 + 96000 -- the OLD
    // length added to the NEW start, and a column longer than its takes reach
    // with no reason to be.
    //
    // This is called from the same loop, AFTER every one of this object's
    // links has been re-derived, so here the move is complete.
    bool moved = false;
    {
        const length_t derived = derivedDuration();
        if( derived > 0 && derived != duration_ ) {
            duration_ = derived;
            refreshPartial_();
            moved = true;
        }
    }

    // REPUBLISHED HERE WHATEVER MOVED (QBX-421). The takes' LINK starts --
    // their extent starts -- were re-derived by this same loop just before,
    // and no link tells its column it moved. While the render read the model
    // that did not matter: it found the new starts at the next collect. Now
    // it reads what was PUBLISHED, and the last publish ran mid-move (a
    // take's new length, `onTakeCutChanged`, before its link's new start), so
    // a column whose length came out unchanged kept the OLD extent start:
    // measured, `midi_take_extent` heard its take's note at bar 2 of the old
    // tempo after halving it. A map that moved republishes through
    // `setCompMap` below; everything else republishes here, once.
    if( compMap_.empty() || compTicks_.size() != compMap_.segments().size() ) {
        compInputsChanged_();
        return moved;
    }

    const twTempoMap &tmap = getProject().tempoMap();
    const int         rate = getProject().getSRate();
    std::vector<twCompSegment> segs = compMap_.segments();
    bool mapMoved = false;
    for( std::size_t i = 0; i < segs.size(); ++i ) {
        const int64_t at =
            tmap.ticksToFrames( TickLen( compTicks_[i] ), rate ).floorToInt();
        if( at != segs[i].at ) { segs[i].at = at; mapMoved = true; }
        // `xfade` IS LEFT ALONE, deliberately. It is a crossfade LENGTH in
        // frames, and on an event column it means nothing to begin with:
        // notes do not crossfade, so `twCompColumn`'s equal-power ramp has no
        // event-path counterpart and no gate sets one here. Moving a number
        // nothing reads would be invention, not parity.
    }
    if( !mapMoved ) {
        compInputsChanged_();
        return moved;
    }
    // Through `setCompMap`: it normalizes and it publishes the change the
    // track needs in order to re-collect the clip. It also re-syncs the ticks
    // from these frames, which would feed the conversion's own rounding back
    // into the anchor, so the anchors are put back verbatim afterwards -- they
    // are what produced these frames and they have not changed.
    const std::vector<Fraction> anchors = compTicks_;
    setCompMap( twCompMap( std::move( segs ) ) );
    compTicks_ = anchors;
    return true;
}

void STakeStack::applyColumnLength_( length_t duration, bool wholeWindow,
                                     length_t loopLength,
                                     const Fraction &stretch )
{
    if( duration < 1 ) duration = 1;
    const length_t oldDur = duration_;
    duration_ = duration;

    forwardSuppressed_ = true;
    for( int i = 0; i < childCount(); ++i ) {
        SClipWindow *take = takeAt( i );
        SLink *lk = childAt( i );
        if( !take || !lk ) continue;

        offset_t tStart = lk->getStartTime();
        length_t len    = take->duration();
        // THE CLAMP (invariant 1′). A take that reached the OLD end was clamped
        // BY the column and follows it; a take that ended earlier was not, and
        // must stay where the user put it. For a full-extent column every take
        // is in the first case, so this is exactly "set every take's duration".
        const bool reachedOldEnd = ( tStart + (offset_t) len == (offset_t) oldDur );
        if( reachedOldEnd ) len = (length_t) ( (offset_t) duration - tStart );
        else if( tStart + (offset_t) len > (offset_t) duration )
            len = (length_t) ( (offset_t) duration - tStart );

        // A take pushed entirely outside the new column. Not refused HERE —
        // refusing needs a verb that can reject, which is `resize-clip`'s job
        // (plan 53 A0b) — so the model clamps to one frame and says so, which
        // keeps invariant 1′'s "⊆ [0, duration_)" true whatever a caller does.
        if( tStart >= (offset_t) duration ) {
            tStart = (offset_t) duration - 1;
            len = 1;
            qWarning( "STakeStack: take %d clamped to one frame — the column's "
                      "new length %lld leaves it no room. resize-clip refuses "
                      "this (plan 53 A0b); a direct model write cannot.",
                      i, (long long) duration );
        }
        if( len < 1 ) {
            len = 1;
            qWarning( "STakeStack: take %d clamped to one frame at %lld — the "
                      "column's new length %lld would have emptied it.",
                      i, (long long) tStart, (long long) duration );
        }

        lk->setStartTime( tStart );
        if( wholeWindow ) {
            // Slip offsets live in the stretched OUTPUT domain: a stretch
            // change rescales them so every take keeps pointing at the same
            // material. The content anchor is authoritative (proposal 18
            // Phase 3): a stretch change does not move it, so the old
            // warped-offset rescale (and its per-take rounding) is gone.
            take->setWindowExact( take->contentAnchorExact(), len,
                                  loopLength, stretch );
        } else {
            take->setDurationFromTimeline( len );
        }
    }
    forwardSuppressed_ = false;
    refreshPartial_();
    compInputsChanged_();
    // Emit the value we just set on the COLUMN — NOT getDuration(), which used
    // to read the active take via SCut::getSnapshot()'s try-lock and could
    // return the stale pre-edit duration when a background revalidation worker
    // held the cut mutex. That stale value reached the track
    // (STrack::trackChildDurationChanged → twTrackMix::updateClip), leaving a
    // split clip's HEAD at its full pre-split length so it bled into the tail
    // region — the confirmed takes_group_broadcast flake (proposal 19
    // Phase 2b). Emitting the authoritative value is race-free, and since
    // invariant 1′ that value is duration_ rather than any take's.
    emit durationChanged( duration_ );
}

void STakeStack::setDurationAll( length_t duration )
{
    applyColumnLength_( duration, false, 0, Fraction( 1 ) );
}

// --- a COLUMN EDGE MOVE (QBX-466) -------------------------------------------

STakeStack::ColumnGeometry STakeStack::columnGeometry() const
{
    ColumnGeometry g;
    g.duration  = duration_;
    g.map       = compMap_;
    g.compTicks = compTicks_;
    for( int i = 0; i < childCount(); ++i ) {
        TakeGeometry t;
        SLink *lk = childAt( i );
        if( SClipWindow *w = takeAt( i ) ) {
            t.len     = w->durationBlocking();
            t.anchor  = w->contentAnchorExact();
            t.loop    = w->loopLength();
            t.stretch = w->stretchOrRate();
        }
        t.tStart = lk ? lk->getStartTime() : 0;
        g.takes.push_back( t );
    }
    return g;
}

bool STakeStack::restoreColumnGeometry( const ColumnGeometry &g )
{
    if( (int) g.takes.size() != childCount() ) {
        qWarning( "STakeStack::restoreColumnGeometry: %d take(s) recorded, "
                  "%d now -- nothing restored", (int) g.takes.size(),
                  childCount() );
        return false;
    }
    forwardSuppressed_ = true;
    for( int i = 0; i < childCount(); ++i ) {
        SLink *lk = childAt( i );
        SClipWindow *w = takeAt( i );
        if( !lk || !w ) continue;
        const TakeGeometry &t = g.takes[ (size_t) i ];
        lk->setStartTime( t.tStart );
        w->setWindowExact( t.anchor, t.len, t.loop, t.stretch );
    }
    forwardSuppressed_ = false;
    duration_ = g.duration;
    // VERBATIM, ticks included: re-deriving the ticks from the frames would
    // feed the conversion's rounding back into the musical anchor (the same
    // reason rederiveMusicalPositions puts them back by hand).
    compMap_   = g.map;
    compTicks_ = g.compTicks;
    refreshPartial_();
    compInputsChanged_();
    emit durationChanged( duration_ );
    return true;
}

bool STakeStack::edgeMovedExtent( const ColumnGeometry &from, int index,
                                  offset_t shift, length_t newDur,
                                  offset_t *ns, offset_t *ne )
{
    if( index < 0 || index >= (int) from.takes.size() ) return false;
    const TakeGeometry &t = from.takes[ (size_t) index ];
    const offset_t a = t.tStart;
    const offset_t e = t.tStart + (offset_t) t.len;
    const offset_t newEnd = shift + (offset_t) newDur;
    // The LEFT edge: a take that began at the column's start was clamped BY
    // it and follows it; one that began later keeps its start unless the
    // new start passes it.
    *ns = ( a == 0 ) ? shift : std::max( a, shift );
    // The RIGHT edge: `applyColumnLength_`'s rule, in the same frames.
    *ne = ( e == (offset_t) from.duration ) ? newEnd : std::min( e, newEnd );
    return *ne > *ns;
}

// How far a window's anchor moves, in its CONTENT's units, for `x` timeline
// frames: through the window's own map (`timelineToSourceExact`, an audio
// cut's stretch, an event clip's ticks and rate), measured from its CURRENT
// anchor so the answer does not depend on where a live drag has left it. A
// negative distance is the mirror of the positive one: the event conversion
// is a LENGTH and takes no negative frames.
static Fraction anchorDeltaOf( const SClipWindow &w, offset_t x )
{
    if( x == 0 ) return Fraction( 0 );
    const Fraction a = w.contentAnchorExact();
    if( x > 0 ) return w.timelineToSourceExact( Fraction( (int64_t) x ) ) - a;
    return a - w.timelineToSourceExact( Fraction( (int64_t) -x ) );
}

Fraction STakeStack::edgeAnchorDelta( offset_t shift ) const
{
    const int ref = activeTake_ >= 0 ? activeTake_ : 0;
    const SClipWindow *w = takeAt( ref );
    return w ? anchorDeltaOf( *w, shift ) : Fraction( 0 );
}

// --- silence in a revealed region (QBX-472) ---------------------------------

namespace { STakeStack::RevealPolicy s_revealPolicy = nullptr; }

void STakeStack::setRevealSilencePolicy( RevealPolicy p ) { s_revealPolicy = p; }

bool STakeStack::revealSilencePreferred()
{
    return s_revealPolicy ? s_revealPolicy() : false;
}

STakeStack::RecordedRange STakeStack::currentSourceRange_( int i ) const
{
    RecordedRange r;
    if( const SClipWindow *w = takeAt( i ) ) {
        r.from = w->contentAnchorExact();
        r.to   = w->timelineToSourceExact(
            Fraction( (int64_t) w->durationBlocking() ) );
    }
    return r;
}

bool STakeStack::takeRecordedRange( int index, RecordedRange *out ) const
{
    if( index < 0 || index >= childCount() ) return false;
    const auto it = recorded_.find( childAt( index ) );
    // A take that never went through insertTake has no entry: its current
    // extent is the best statement of what it holds.
    *out = ( it != recorded_.end() ) ? it->second : currentSourceRange_( index );
    return true;
}

void STakeStack::setTakeRecordedRange( int index, const RecordedRange &r )
{
    if( index < 0 || index >= childCount() ) return;
    recorded_[ childAt( index ) ] = r;
}

bool STakeStack::revealedExtent( const ColumnGeometry &from, int index,
                                 offset_t shift, length_t newDur,
                                 bool revealSilence,
                                 offset_t *ns, offset_t *ne ) const
{
    const bool ok = edgeMovedExtent( from, index, shift, newDur, ns, ne );
    if( !revealSilence || index < 0 || index >= (int) from.takes.size() )
        return ok;
    const SClipWindow *w = takeAt( index );
    RecordedRange rec;
    if( !w || !takeRecordedRange( index, &rec ) ) return ok;
    const TakeGeometry &t = from.takes[ (size_t) index ];
    const offset_t a = t.tStart;
    const offset_t e = t.tStart + (offset_t) t.len;
    // The source take `index` shows at column frame a + x, through its own
    // window's map (the same measure the move gives its anchor), so where
    // the clamp lands and what the anchor says there cannot disagree.
    // Monotone in x, so the bounds are found by bisection: exact for an
    // audio cut's stretch, and as exact as the anchor for an event take.
    const auto srcAt = [&]( offset_t x ) { return t.anchor + anchorDeltaOf( *w, x ); };
    if( *ns < a ) {
        // GROWING LEFT: the earliest x in [ns - a, 0] still inside the
        // recording. A start already before the recording (an earlier
        // reveal) keeps its start: an extend never shrinks a lane.
        offset_t lo = *ns - a, hi = 0;
        if( srcAt( lo ) < rec.from ) {
            while( hi - lo > 1 ) {
                const offset_t mid = lo + ( hi - lo ) / 2;
                if( srcAt( mid ) >= rec.from ) hi = mid; else lo = mid;
            }
            *ns = a + hi;
        }
    }
    if( *ne > e ) {
        // GROWING RIGHT: the latest end x in [len, ne - a] still inside it.
        offset_t lo = (offset_t) t.len, hi = *ne - a;
        if( srcAt( hi ) > rec.to ) {
            while( hi - lo > 1 ) {
                const offset_t mid = lo + ( hi - lo ) / 2;
                if( srcAt( mid ) <= rec.to ) lo = mid; else hi = mid;
            }
            *ne = a + lo;
        }
    }
    return *ne > *ns;
}

void STakeStack::moveColumnEdges( const ColumnGeometry &from, offset_t shift,
                                  const Fraction *edgeAnchorDeltaIn,
                                  length_t newDur, length_t loopLength,
                                  const Fraction &stretch, bool revealSilence )
{
    const Fraction edgeAnchorDelta = edgeAnchorDeltaIn ? *edgeAnchorDeltaIn
                                                       : this->edgeAnchorDelta( shift );
    if( newDur < 1 ) newDur = 1;
    if( (int) from.takes.size() != childCount() ) {
        qWarning( "STakeStack::moveColumnEdges: geometry of %d take(s) for "
                  "%d -- nothing moved", (int) from.takes.size(), childCount() );
        return;
    }
    // Every take's anchor below is computed BEFORE any window is written,
    // because the clipped ones are measured through their own window's map.
    std::vector<Fraction> anchors( from.takes.size() );
    std::vector<offset_t> starts( from.takes.size() ), ends( from.takes.size() );
    for( int i = 0; i < childCount(); ++i ) {
        const TakeGeometry &t = from.takes[ (size_t) i ];
        offset_t ns = 0, ne = 0;
        if( !revealedExtent( from, i, shift, newDur, revealSilence, &ns, &ne ) ) {
            // The model's floor, as in applyColumnLength_: resize-clip
            // refuses this before it gets here, a direct caller cannot.
            const offset_t newEnd = shift + (offset_t) newDur;
            if( ns >= newEnd ) ns = newEnd - 1;
            if( ns < shift ) ns = shift;
            ne = ns + 1;
            qWarning( "STakeStack: take %d clamped to one frame -- the edge "
                      "move leaves it no material (resize-clip refuses this).",
                      i );
        }
        // THE MATERIAL STAYS PUT: the anchor moves by exactly as much as the
        // extent's start moved. A take that FOLLOWED the edge takes the edge's
        // own delta (the commit's exact Fraction, the same one for every
        // follower, so the lanes stay aligned with each other); one the trim
        // CLIPPED is measured through its own window; one that kept its start
        // keeps its anchor.
        Fraction anchor = t.anchor;
        if( t.tStart == 0 && ns == shift ) anchor = anchor + edgeAnchorDelta;
        else if( ns != t.tStart ) {
            const SClipWindow *w = takeAt( i );
            if( w ) anchor = anchor + anchorDeltaOf( *w, ns - t.tStart );
        }
        anchors[ (size_t) i ] = anchor;
        starts[ (size_t) i ] = ns;
        ends[ (size_t) i ] = ne;
    }

    forwardSuppressed_ = true;
    for( int i = 0; i < childCount(); ++i ) {
        SLink *lk = childAt( i );
        SClipWindow *w = takeAt( i );
        if( !lk || !w ) continue;
        const offset_t ns = starts[ (size_t) i ], ne = ends[ (size_t) i ];
        lk->setStartTime( ns - shift );
        w->setWindowExact( anchors[ (size_t) i ], (length_t) ( ne - ns ),
                           loopLength, stretch );
    }
    forwardSuppressed_ = false;
    duration_ = newDur;

    // THE COMP MAP MOVES WITH THE MATERIAL (column frames shift by -shift).
    // The segment sounding at the new start is pinned to 0, so an extension
    // is answered by whatever sounded at the old start, and the boundaries a
    // trim passes collapse into it.
    const std::vector<twCompSegment> &old = from.map.segments();
    if( !old.empty() && shift != 0 ) {
        std::vector<twCompSegment> segs;
        bool havePinned = false;
        twCompSegment pinned;
        for( size_t k = 0; k < old.size(); ++k ) {
            twCompSegment s = old[ k ];
            const int64_t p = ( k == 0 && s.at == 0 ) ? 0 : s.at - (int64_t) shift;
            if( p <= 0 ) {
                pinned = s; pinned.at = 0; pinned.xfade = 0; havePinned = true;
            } else {
                s.at = p;
                segs.push_back( s );
            }
        }
        if( havePinned ) segs.insert( segs.begin(), pinned );
        compMap_ = twCompMap( std::move( segs ) ).normalized();
        syncCompTicks_();
    } else {
        compMap_   = from.map;
        compTicks_ = from.compTicks;
    }
    refreshPartial_();
    compInputsChanged_();
    emit durationChanged( duration_ );
}

void STakeStack::setDuration( length_t duration )
{
    setDurationAll( duration );
}

void STakeStack::applyWindowAll( length_t duration, length_t loopLength,
                                 const Fraction &stretch )
{
    applyColumnLength_( duration, true, loopLength, stretch );
}

void STakeStack::onTakeCutChanged( length_t )
{
    if( forwardSuppressed_ ) return;
    // FORWARD FOR EVERY TAKE, not only the audible one (plan 53 §4.1).
    //
    // It used to forward for the active take alone, on the reasoning that only
    // the active take reaches the mix. Under a comp map that was already false
    // (pre-existing since proposal 43 N2, for hand-made comps), and under
    // invariant 1′ it is false for every recording over existing material: an
    // INACTIVE take is audible wherever the map or the extents put it, so a
    // later slip, volume or fade edit on it would bump no epoch and invalidate
    // no range — the edit would simply not be heard until something else
    // happened to re-freeze the page.
    //
    // The cost is a resync the mix already debounces, which is why this is the
    // simplest correct answer rather than a per-take audibility test that
    // would have to re-derive what the map says.
    SObject *obj = dynamic_cast<SObject *>( sender() );
    if( !obj ) return;

    // AN EVENT COLUMN'S OWN LENGTH FOLLOWS ITS TAKES (plan 53 P3, QBX-181).
    //
    // `duration_` is a stored FRAME value and nothing re-derived it, which is
    // a defect the moment the takes are MUSICAL. An event take's window
    // derives its length from `lengthTicks_` and its link is born
    // `timebase=beats`, so `set-tempo` moves both ends of every extent — and
    // left the column at the length it happened to have when it was built.
    // Measured on `main`, one union column over one bar after
    // `set-tempo bpm="60"`: `extents=[0-192000;0-192000] duration=96000`. The
    // takes reach 192000, the column says 96000, and invariant 1′ ("every take
    // has an extent ⊆ [0, duration_)") is false on every tempo change over an
    // event column. What the user sees is the clip's tail cut off.
    //
    // ONLY FOR EVENT CONTENT, and the asymmetry is the design rather than
    // caution. A0a deliberately lets an AUDIO column be longer than its takes
    // reach — a span no take covers plays silence, which is what
    // `merge-columns` relies on for a gap between operands — and an audio
    // take's length changes only through the edit paths that already clamp it
    // (`setDurationAll` / `applyWindowAll` / `setTakeExtent`), all of which
    // keep `duration_` right themselves. Nothing re-derives an EVENT take's
    // length; the tempo map does, behind everyone's back.
    //
    // `derivedDuration()` already exists and is exactly max(tStart + len), so
    // this is one assignment, before `refreshPartial_()` reads `duration_`
    // through `takeIsFullExtent`.
    if( contentKind() == SContentKind::Event ) {
        const length_t derived = derivedDuration();
        if( derived > 0 ) duration_ = derived;
    }

    // A take's own duration IS its extent length, so this is also where a
    // column learns it has become (or stopped being) partial.
    refreshPartial_();
    compInputsChanged_();
    // Blocking read: never the stale try-lock duration (proposal 19 Phase 2b).
    emit durationChanged( getDurationBlocking() );
}

// --- SObject delegation ----------------------------------------------------

std::shared_ptr<twComponent> STakeStack::ensureSilence()
{
    std::shared_ptr<twComponent> s = std::atomic_load( &cpSilence_ );
    if( s ) return s;
    // MADE ON THE MAIN THREAD (QBX-421), by the first publish. It used to be
    // made by whichever thread asked first -- a worker, measured: three of
    // the four creations in the take/comp cases -- and assigned to a plain
    // shared_ptr other workers were reading. A worker that still gets here
    // has found a stack nothing published: counted, and it gets a silence of
    // its own through a compare-exchange, so the one that wins is the one
    // everybody reads.
    offModelThread_( "STakeStack::ensureSilence (lazy create)" );
    tw303aEnvironment *env = SAppContext::get().get303aEnvironment();
    if( !env ) return nullptr;
    std::shared_ptr<twComponent> made = std::make_shared<STakeSilence>( *env );
    made->init();
    std::shared_ptr<twComponent> expected;
    if( std::atomic_compare_exchange_strong( &cpSilence_, &expected, made ) )
        return made;
    return expected;
}

// --- THE COMP COLUMN: built on the MAIN thread, read anywhere (QBX-420) -----
//
// The column used to be rebuilt from the model on EVERY ask, and its comment
// said every ask came from the main thread. Measured, they did not: the mix
// resolves each clip once per PAGE (`twTrackMix::planPage` ->
// `twView::resolve` -> `resolveClip`), and that runs on the scheduler's
// workers, so the takes, the map, the extents, each take's volume, pan, fade
// and gain envelope, and the project's auto-fade were all read off the main
// thread while the main thread was free to be editing them.
//
// So the rebuild is now a PUBLISH, done on the main thread at the moments the
// inputs change, and a worker only ever reads what was published:
//
//   - `compInputsChanged_()`, from every mutation of this column's own state
//     (the take list, an extent, the length, the map, the active take, a
//     take's window length) -- the call sites that already dropped the
//     synthesised event sequence, except a take's EVENTS, which the audio
//     column does not read;
//   - `bumpRenderChainEpoch()`, which the invalidation walk calls on this
//     object for every edit INSIDE it (a take's volume, pan, fade, envelope or
//     slip), before the containing track stales its pages;
//   - `projectRenderPropertiesChanged()`, for the project's auto-fade, which
//     no walk through this object announces (`sautofade::reapplyAll`);
//   - and every MAIN-thread ask, so a main-thread reader sees exactly the
//     model it is looking at, as before.
//
// Publishing is the ONLY thing that reads the model for the column, and it
// refuses off the main thread (counted, logged once, and a Q_ASSERT in a
// debug build): `twRtThreadGuard::noteMainThreadRefusal`, gated at the end of
// every --test-case run by `SActionRunner`.

bool STakeStack::onModelThread_()
{
    // A process that never marked a main thread (an engine-only unit test)
    // has no second thread to tell it apart from, and runs everything on one.
    return !twRtThreadGuard::mainThreadKnown() || twRtThreadGuard::onMainThread();
}

bool STakeStack::offModelThread_( const char *what )
{
    if( onModelThread_() ) return false;
    twRtThreadGuard::noteMainThreadRefusal( what );
    // `noteMainThreadRefusal` logs only the FIRST refusal in the process; this
    // names each kind once, so a run that reaches two of them says so.
    static std::mutex m;
    static std::vector<const char *> reported;
    std::lock_guard<std::mutex> lock( m );
    if( std::find( reported.begin(), reported.end(), what ) == reported.end() ) {
        reported.push_back( what );
        qWarning( "%s reached off the main thread: a model read the render "
                  "must not make (QBX-421). Counted in "
                  "twRtThreadGuard::mainThreadRefusals.", what );
    }
    return true;
}

bool STakeStack::resolvesThroughComp() const
{
    // THE MODEL'S answer (`compMap_`, `hasPartial_`, the take count), which the
    // main thread reassigns. The render asks `routesThroughComp_()` instead.
    offModelThread_( "STakeStack::resolvesThroughComp (compMap_/hasPartial_)" );
    return nTakes() > 0 && ( !compMap_.empty() || hasPartial_ );
}

void STakeStack::compInputsChanged_()
{
    invalidateEventComp_();
    publishCompColumn();
}

void STakeStack::bumpRenderChainEpoch()
{
    // Not a page invalidation -- this object owns no page cache, and the
    // containing track's own bump (which the walk reaches AFTER this one, the
    // walk being depth-first) is what stales the pages. Publishing here is
    // what makes the column those pages are re-frozen from the CURRENT one.
    publishCompColumn();
}

void STakeStack::projectRenderPropertiesChanged()
{
    publishCompColumn();
}

void STakeStack::publishCompColumn()
{
    if( !onModelThread_() ) {
        // THE REBUILD READS THE MODEL, and the model belongs to the main thread
        // (THREADING.md). Refused rather than performed: a worker keeps
        // reading the column as last published, which is a consistent one.
        twRtThreadGuard::noteMainThreadRefusal( "STakeStack::publishCompColumn" );
        Q_ASSERT_X( false, "STakeStack::publishCompColumn",
                    "the comp column is rebuilt from the model on the main "
                    "thread only (QBX-420)" );
        return;
    }

    // THE SILENCE, made here and not by whichever thread first needs it
    // (QBX-421). Once per stack; every later publish finds it.
    ensureSilence();

    // THE DEGENERATE PATH'S TAKE (QBX-421): which object is active, and where
    // its extent starts. Published on EVERY publish, routed or not, and BEFORE
    // the flag below, so a worker that reads `compRouted_ == false` finds the
    // take the same publish chose. A worker never reads `activeTake_` or the
    // child list -- measured on main, it did on every page plan and freeze of
    // a column without a map or a partial take.
    {
        auto rt = std::make_shared<RenderTake>();
        rt->take = activeTakeObject();
        rt->tStart = rt->take ? takeExtentStart( activeTake_ ) : 0;
        std::atomic_store( &renderTake_,
                           std::shared_ptr<const RenderTake>( std::move( rt ) ) );
    }

    const bool routed = resolvesThroughComp();
    // NO COLUMN FOR A DEGENERATE STACK, as before: with no map and every take
    // full the active take's own component is handed out and nothing is
    // built (proposal 43 N2). The flag still has to be published, so a worker
    // stops routing through a column the model has just left.
    if( !routed ) {
        compRouted_.store( false, std::memory_order_release );
        return;
    }
    // THE SYNTHESISED EVENT SEQUENCE (QBX-189), rebuilt here when anything it
    // is made of has moved, and before the flag, so a worker that routes
    // through the comp reads a sequence that exists.
    if( contentKind() == SContentKind::Event ) publishEventComp_();
    // A stack that is not (yet, or any longer) in a project has no channel
    // count and no engine to build against. It publishes when it is linked:
    // an insert, its own `readPostChildrenAttributes`, or the first
    // main-thread ask.
    if( !getProjectSafe() || !SAppContext::get().get303aEnvironment() ) return;

    std::shared_ptr<twCompColumn> col = std::atomic_load( &cpComp_ );
    if( !col ) {
        col = std::make_shared<twCompColumn>(
            *( SAppContext::get().get303aEnvironment() ),
            (idx_t) getProject().channels() );
        col->init();
    }
    // Rebuilt from the CURRENT takes and the CURRENT map on every publish: a
    // take list that went stale would render a take that no longer exists.
    // Each setter takes the column's own mutex, so a worker freezing a page
    // sees the column either before this publish or after it, per setter --
    // and the page that is wrong for a moment is a page the invalidation that
    // follows this publish stales.
    std::vector<twCompColumn::ResolveFn> fns;
    fns.reserve( (size_t) nTakes() );
    for( int i = 0; i < nTakes(); ++i ) {
        SObject *t = takeObjectAt( i );
        fns.push_back( [t]( offset_t p ) {
            return t ? t->resolveClip( p ) : twResolvedClip{};
        } );
    }
    col->setTakes( std::move( fns ) );
    // THE EXTENTS, after setTakes (which rebuilds the entry list) and before
    // the map: the column is the ONE object that honours them (invariant 1′),
    // and it needs them in place before anything asks it to plan a page.
    for( int i = 0; i < nTakes(); ++i ) {
        const twCompColumn::TakeExtent e = compExtentOf_( i );
        col->setInputExtent( i, e.start, e.len );
    }
    // THE PROJECT'S AUTO-FADE (plan 53 P5, D3a): the length a boundary with no
    // crossfade of its own gets. Set before the map, with the extents, because
    // the column clamps it against both -- and set on EVERY publish, like the
    // takes and the map, so a change to the project property reaches the
    // column through `projectRenderPropertiesChanged` rather than needing it
    // torn down.
    //
    // A column that resolves through this path always HAS boundaries: with no
    // map and every take full, `getRootComponent` hands out the active take's
    // own component and never builds a column at all (the degenerate case,
    // proposal 43 N2). So the auto-fade reaches exactly the joins that exist,
    // and a project written before plan 53 -- whose property reads 0 -- renders
    // through here byte for byte as it did.
    col->setAutoXfade( compAutoXfade_() );
    // EACH TAKE'S OWN GAIN (QBX-185), after setTakes for the same reason the
    // extents are and on every publish for the same reason the auto-fade is: a
    // `set-clip-volume take=` edit reaches the column through the invalidation
    // walk's `bumpRenderChainEpoch` rather than needing it torn down.
    //
    // WHY IT HAS TO BE HERE AT ALL. These four values used to reach the mix
    // only through `STrack::refreshClipGainCurves`, which composes ONE entry
    // per placement and reads it from `SClipWindow::parametersOf` — the ACTIVE
    // take. The column renders each region from whichever take the map
    // selects, so an inactive take's own volume, pan, fade and envelope were
    // carried, serialized, editable and never heard. The funnel now pushes
    // NEUTRAL for a column that resolves through here
    // (`appliesOwnWindowGain`), and the per-region truth is these calls.
    for( int i = 0; i < nTakes(); ++i ) {
        twCompColumn::TakeGain g;
        // THE TAKE'S OWN WINDOW, not `parametersOf` and not the active take:
        // one take, one set of parameters, which is the whole point.
        if( SClipWindow *w = takeAt( i ) ) {
            SObject &o = w->asObject();
            // dB to linear, so it composes with the envelope as a PRODUCT,
            // i.e. the two sum in dB — the identical conversion and the
            // identical reason as `setClipGainScalar`'s call site
            // (mix/CONTRACT.md inv. 21).
            g.scalar = std::pow( 10.0, o.getVolume() / 20.0 );
            g.pan    = o.getPan();
            g.curve  = o.automationCurve( QStringLiteral( "cut:Gain" ) );
            // A FADE IS AUDIO-ONLY (cut/CONTRACT inv. 4), and an event take's
            // edges are note-offs rather than steps in a waveform — the same
            // guard, and the same reason, as the auto-fade's in
            // `refreshClipGainCurves`.
            if( o.contentKind() == SContentKind::Audio ) {
                g.fade = o.clipFade();
                // THE TAKE'S OWN LENGTH, because a fade-out is anchored to
                // the end of the window it belongs to. Not the extent length
                // in the column's frames: the two coincide for a bounded take
                // (invariant 1') and differ for an unbounded one.
                g.fadeLen = o.getDurationBlocking();
            }
        }
        col->setInputGain( i, g );
    }
    col->setCompMap( compMap_, activeTake_ );
    // The column first, then the flag: a worker that reads `routed` reads a
    // column that exists and is filled.
    std::atomic_store( &cpComp_, col );
    compRouted_.store( true, std::memory_order_release );
}

bool STakeStack::routesThroughComp_()
{
    // ON THE MAIN THREAD the model is the truth and the column is brought up
    // to it first, so a main-thread reader sees what it is looking at --
    // exactly what the rebuild-on-every-ask gave it before. OFF IT, the
    // published flag, which the same publish wrote: a worker never reads
    // `compMap_` or `hasPartial_`, which the main thread reassigns.
    if( onModelThread_() ) {
        publishCompColumn();
        return resolvesThroughComp();
    }
    return compRouted_.load( std::memory_order_acquire );
}

std::shared_ptr<twComponent> STakeStack::publishedCompColumn_()
{
    std::shared_ptr<twCompColumn> col = std::atomic_load( &cpComp_ );
    if( col ) return col;
    // Routed but nothing published: a stack not linked into a project when
    // the map arrived. Silence, never a model read from here.
    return ensureSilence();
}

std::shared_ptr<twComponent> STakeStack::getRootComponent()
{
    // THE RESOLUTION RULE (plan 53 §4.1): a map OR a partial take goes through
    // the comp column. No map and every take full is the DEGENERATE case and
    // takes the ORIGINAL path, byte for byte (proposal 43 N2).
    if( routesThroughComp_() ) return publishedCompColumn_();
    // THE TAKE AS PUBLISHED (QBX-421), on every thread: on the main one
    // `routesThroughComp_` has just published it.
    const std::shared_ptr<const RenderTake> rt = publishedTake_();
    if( rt && rt->take ) return rt->take->getRootComponent();
    return ensureSilence();
}


QList<SObject::SDirtyRange> STakeStack::mapChildRangesToSelf(
    SLink *childLink, const QList<SDirtyRange> &childRanges )
{
    // EVERY TAKE MAPS (plan 53 §4.1), for the reason onTakeCutChanged spells:
    // a comped or partial column makes an inactive take audible over its own
    // span, so an edit inside it must reach an epoch. The old body returned {}
    // for every take but the active one, which is what made a slip on a comped
    // inactive take inaudible until something else re-froze the page.
    if( !childLink ) return {};
    const int index = indexOfChild( childLink );
    if( index < 0 ) return {};

    // The base already SHIFTS by the child link's startTime -- and since
    // invariant 1' that start time IS the take's tStart, so the shift the
    // containment map has always applied is exactly the one extents need.
    const QList<SDirtyRange> shifted =
        SObject::mapChildRangesToSelf( childLink, childRanges );

    // ...then INTERSECT with the extent: an edit outside the take's own span
    // is windowed away and must bump nothing, which is what keeps a partial
    // take's invalidation as narrow as a plain clip's.
    const offset_t s = takeExtentStart( index );
    const offset_t e = takeExtentEnd( index );
    QList<SDirtyRange> out;
    for( const SDirtyRange &r : shifted ) {
        const offset_t a = std::max( r.start, s );
        const offset_t b = std::min( r.end, e );
        if( b > a ) out.append( { a, b } );
    }
    return out;
}

bool STakeStack::windowStep( offset_t clipRel, SWindowStep &out ) const
{
    // THE TAKE THAT SOUNDS HERE (proposal 58 R0). A column that resolves
    // through the comp map is HEARD through it -- for audio since plan 53, for
    // events since QBX-189 -- so the walk steps where the ear goes:
    // `takeIndexAt`, the one place the degenerate case is spelled. Without a
    // map and with every take full that is the active take, which is what
    // this always stepped into, byte for byte.
    const bool comp = resolvesThroughComp();
    const int index = comp ? takeIndexAt( (int64_t) clipRel ) : activeTake_;
    SObject *take = takeObjectAt( index );
    if( !take ) return false;               // no take sounds here: nothing audible
    // SUBTRACT tStart AND REFUSE OUTSIDE THE EXTENT (invariant 1′). The
    // identity this used to be is the full-extent case of exactly this, and a
    // position the active take has no material for is not a position IN it —
    // reporting it would make a position walk claim an arrangement that is
    // silent there.
    const offset_t s = takeExtentStart( index );
    const offset_t e = takeExtentEnd( index );
    if( clipRel < s || clipRel >= e ) return false;
    out.content = take;
    out.pos     = clipRel - s;
    return true;
}

twEventClipResolved STakeStack::resolveEventClip( offset_t clipPos )
{
    // THE RESOLUTION RULE, the audio side's own (plan 53 §4.1): a map OR a
    // partial take goes through the comp; no map and every take full is the
    // DEGENERATE case and keeps the original path, byte for byte -- the same
    // split `getRootComponent` makes between the comp column and the active
    // take's component.
    if( routesThroughComp_() ) {
        // QBX-189. ONE sequence, synthesised from every take along the map,
        // already in COLUMN frames -- so the map is the identity (null).
        //
        // What this replaces resolved through the ACTIVE take alone, extent-
        // shifted (QBX-181): wherever that take had no material the column
        // played SILENCE instead of the take the map names. Measured on main
        // with `midi_comp_audible.qxa`'s fixture: the feed held the pass's
        // notes and none of the part's, although the map gives the part
        // everything outside the pass.
        //
        // AS PUBLISHED (QBX-421): a collect resolves the column once per PAGE,
        // on whatever thread collects -- an instrument's page freeze is a
        // worker -- so it reads the sequence the main thread last built and
        // never builds. On the main thread `routesThroughComp_` has just
        // published, which rebuilds only if something moved.
        twEventClipResolved out;
        out.seq = std::atomic_load( &eventCompSeq_ );
        return out;
    }

    // THE DEGENERATE COLUMN: every take full-extent, so the active take's
    // extent starts at 0 and the shift below composes nothing. Kept as it was
    // (QBX-181) rather than special-cased away, so a column that is partial
    // for an instant mid-edit cannot take a third path.
    //
    // THE TAKE AS PUBLISHED (QBX-421), for the reason `resolveClip` gives:
    // an instrument's page freeze collects on a worker.
    const std::shared_ptr<const RenderTake> rt = publishedTake_();
    SObject *take = rt ? rt->take : nullptr;
    if( !take ) return twEventClipResolved{};
    const offset_t tStart = rt->tStart;

    twEventClipResolved out =
        take->resolveEventClip( clipPos - tStart );
    if( tStart == 0 ) return out;          // nothing to compose

    // COMPOSE, never replace: the take's own map carries its slip and its loop
    // (`SMidiCut::resolveEventClip` picks `twEventSlipMap` or
    // `twEventLoopMap`), and a column position has to go through BOTH. A
    // single slip map built here would silently drop a looped take's wraps --
    // and with them `runFrames`, which is what tells the enumeration where the
    // mapping breaks.
    const twEventMapPosFn inner = out.map;
    const int64_t shift = (int64_t) tStart;
    out.map = [inner, shift]( int64_t columnPos ) -> twEventMapping {
        const int64_t takePos = columnPos - shift;
        if( !inner ) return twEventMapping{ takePos, INT64_MAX };
        return inner( takePos );
    };
    return out;
}

std::shared_ptr<const twEventSeq> STakeStack::buildEventComp_()
{
    offModelThread_( "STakeStack::buildEventComp_" );
    eventCompBuilds_.fetch_add( 1 );
    const int n = nTakes();
    const offset_t colEnd = (offset_t) duration_;

    // 1. THE RUNS: which take sounds over which span of the column. The rule
    //    is `twCompColumn`'s, through its own public `takeAtOf`: the map's
    //    take where it says one, else the active take, and SILENCE wherever
    //    that take has no material (outside its extent). A run ends at every
    //    map boundary and at the chosen take's extent edges, which is
    //    `runAt_nolock`'s walk with no crossfade in it.
    //
    //    `xfade` IS IGNORED, deliberately: notes do not crossfade, so a comp
    //    crossfade on an event column is a HARD SWITCH at the boundary (the
    //    ticket's second point; `rederiveMusicalPositions` already treats the
    //    number as meaningless here). Two takes overlapping over a fade would
    //    attack both takes' notes in it -- a doubled performance, not a fade.
    struct Run { int take; offset_t a; offset_t b; };
    std::vector<Run> runs;
    const std::vector<twCompSegment> &segs = compMap_.segments();
    for( offset_t pos = 0; pos < colEnd; ) {
        const int t = twCompColumn::takeAtOf( compMap_, activeTake_, n, pos );
        offset_t next = colEnd;
        for( const twCompSegment &sg : segs )
            if( (offset_t) sg.at > pos ) { next = std::min( next, (offset_t) sg.at ); break; }
        bool sounding = false;
        if( t >= 0 ) {
            const offset_t s = takeExtentStart( t );
            const offset_t e = takeExtentEnd( t );
            if( pos < s )      next = std::min( next, s );
            else if( pos < e ) { next = std::min( next, e ); sounding = true; }
        }
        // ONE CLIP PER CONTIGUOUS RUN OF ONE TAKE, not one per segment: a
        // boundary that does not change the take is not a place to cut a
        // note, and a clip edge synthesises a note-off for everything held
        // there.
        if( sounding ) {
            if( !runs.empty() && runs.back().take == t && runs.back().b == pos )
                runs.back().b = next;
            else
                runs.push_back( Run{ t, pos, next } );
        }
        if( next <= pos ) break;            // defensive: no progress
        pos = next;
    }

    // 2. ONE CLIP PER RUN, each in a one-clip set of its OWN and resolved
    //    through its take's OWN resolveEventClip -- which already applies the
    //    take's window, slip, loop, transpose and velocity -- shifted from the
    //    run's frames into the take's (zero at its extent start). The clip
    //    edges are what give a note still held where its take stops answering
    //    its synthesised note-off AT THAT BOUNDARY, rather than at the
    //    column's end or its own (QBX-189's first point).
    //
    // 3. COLLECT EACH RUN once, so every event lands in COLUMN frames, and
    //    keep it as a flat note-on / note-off stream: `twEventSeq::stateAt`
    //    pairs an open note-on with its note-off FIFO, and keeping the offs
    //    keeps their `twEventSynthesisedOff` flag, so the feed still says
    //    which releases the column invented.
    //
    //    A NOTE HELD ACROSS A COMP BOUNDARY IS SPLIT THERE (QBX-340, author
    //    decision 2026-12-01, reversing QBX-189's "not attacked"): a run that
    //    starts strictly INSIDE its take's extent is collected FROM ITS START,
    //    and the chase set that collect reports -- the take's notes held
    //    there, as the take resolves them -- becomes note-ons AT the run's
    //    start. Their releases are the ones the same collect already derives
    //    for a chased note (its own end, the run's edge, a loop wrap or the
    //    content's own note-off), so nothing here has to invent one. That is
    //    why the runs are collected one SET each: a window starting at the
    //    run's start in a shared set would also re-issue the previous run's
    //    clip-end note-offs (events/CONTRACT inv. 9) and pick up the next
    //    run's events at its far edge.
    //
    //    A run starting at its take's OWN left edge (its extent start, which
    //    includes the column's left edge) attacks nothing: a note held there
    //    is one the take's window starts in the middle of, and a plain clip
    //    passing its own left edge does not attack such a note either
    //    (events/CONTRACT inv. 8). It is collected from 0, as every run was
    //    before QBX-340, so its clip's left edge is passed rather than
    //    chased.
    //
    //    The note is in the sequence ONCE, from the run's start: the run
    //    before it never collected it. So a transport start inside the run
    //    chases it once (`stateAt`), and a start exactly on the run's start
    //    sees only the attack event (`stateAt` counts events BEFORE P).
    //
    //    Equal to QBX-189's single shared collect wherever nothing is split:
    //    each one-clip collect sorts its clip's events stably, and the merge
    //    below sorts stably again, which is the one stable sort the shared
    //    collect made over the same events in the same clip order.
    twEventBlock all;
    for( size_t i = 0; i < runs.size(); ++i ) {
        const Run &run = runs[ i ];
        SObject *take = takeObjectAt( run.take );
        if( !take ) continue;
        const offset_t exStart = takeExtentStart( run.take );
        const int64_t shift = (int64_t) ( run.a - exStart );
        twEventClipSet one;
        one.insertClip(
            reinterpret_cast<const void *>( (uintptr_t) ( i + 1 ) ),
            (int64_t) run.a, (int64_t) ( run.b - run.a ),
            [take, shift]( int64_t clipPos ) {
                twEventClipResolved r = take->resolveEventClip( clipPos + shift );
                const twEventMapPosFn inner = r.map;
                r.map = [inner, shift]( int64_t p ) -> twEventMapping {
                    const int64_t takePos = p + shift;
                    if( !inner ) return twEventMapping{ takePos, INT64_MAX };
                    return inner( takePos );
                };
                return r;
            } );

        const bool split = run.a > exStart;
        const int64_t from = split ? (int64_t) run.a : 0;
        twEventBlock blk;
        one.collect( from, (int64_t) colEnd - from, blk );

        if( split ) {
            for( const twHeldNote &h : blk.chase.notes ) {
                twEvent on;
                on.time    = (int64_t) run.a;
                on.kind    = twEventKind::NoteOn;
                on.channel = h.channel;
                on.key     = h.key;
                on.value   = h.velocity;
                all.events.push_back( on );
            }
        }
        for( const twEvent &e : blk.events ) {
            twEvent out = e;
            out.time += from;
            if( e.payloadSize ) {
                const uint8_t *pl = blk.payload( e );
                out.payloadOffset = all.addPayload( pl, pl ? e.payloadSize : 0 );
                out.payloadSize   = pl ? e.payloadSize : 0;
            }
            all.events.push_back( out );
        }
    }
    all.sortEvents();

    twEventSeqBuilder b;
    b.reserve( all.events.size() );
    for( const twEvent &e : all.events ) {
        twEvent out = e;
        out.noteId = -1;                    // the outer collect mints its own
        if( e.payloadSize ) {
            const uint8_t *pl = all.payload( e );
            b.addWithPayload( out, pl, pl ? e.payloadSize : 0 );
        } else {
            b.add( out );
        }
    }
    return b.build();
}

void STakeStack::publishEventComp_()
{
    // MAIN THREAD ONLY, reached only through `publishCompColumn`, which has
    // already refused any other. Rebuilt when the generation has moved since
    // the last build -- read BEFORE the build, so an invalidation landing
    // during one leaves it stale for the next publish -- and stored for the
    // collecting threads to `atomic_load`.
    const unsigned long long gen = eventCompGen_.load();
    if( eventCompSeqGen_ == gen && std::atomic_load( &eventCompSeq_ ) ) return;
    std::atomic_store( &eventCompSeq_, buildEventComp_() );
    eventCompSeqGen_ = gen;
}

void STakeStack::onTakeEventsChanged( offset_t )
{
    // Drop the synthesised sequence AND republish it (QBX-421: built here, on
    // the main thread, not by the next collect). NOT forwarded as our own
    // eventsChanged, and that is measured: the rendered pages are already
    // invalidated by the dirty-range walk up from the take
    // (`mapChildRangesToSelf`), so with a forward added and then removed
    // `midi_comp_audible_render` still hears a note added to a take at once.
    invalidateEventComp_();
    publishCompColumn();
}

offset_t STakeStack::mapTimelineToComponentPos( offset_t off )
{
    // THROUGH THE COMP COLUMN (plan 53 §4.1), which means the IDENTITY: the
    // component a comped-or-partial column resolves to is the column itself,
    // addressed in the column's own frame domain. Delegating to the active
    // take would hand back a position in a DIFFERENT component's domain.
    if( routesThroughComp_() ) return off;
    const std::shared_ptr<const RenderTake> rt = publishedTake_();
    if( rt && rt->take ) return rt->take->mapTimelineToComponentPos( off );
    return off;
}

twResolvedClip STakeStack::resolveClip( offset_t off )
{
    // A comped column resolves to ITSELF, at the column's own position: the
    // map is read per REGION inside freezePage, which is the whole point --
    // the mix resolves once per PAGE and a page is 1.37 s, far coarser than a
    // comp boundary.
    //
    // THE COLUMN AS PUBLISHED (QBX-420): this is the per-page ask, and it
    // runs on the scheduler's workers, so it reads what the main thread last
    // published and never the model.
    if( routesThroughComp_() )
        return twResolvedClip{ publishedCompColumn_(), off };
    // Read the active take ONCE and resolve the whole clip through it, so the
    // component and the mapping can't come from different takes (getRootComponent
    // and mapTimelineToComponentPos used to resolve the take separately) nor from
    // different reader generations of the same take (SCut::resolveClip fuses it).
    //
    // THE TAKE AS PUBLISHED (QBX-421): this branch runs on the scheduler's
    // workers too -- every page plan and freeze of a column with no map and
    // no partial take -- so it reads the take the main thread last chose,
    // never `activeTake_` and the child list.
    const std::shared_ptr<const RenderTake> rt = publishedTake_();
    if( rt && rt->take ) return rt->take->resolveClip( off );
    return twResolvedClip{ ensureSilence(), off };
}

int STakeStack::seekTo( offset_t off )
{
    // THROUGH THE COMP COLUMN (plan 53 §4.1): it seeks every take it holds,
    // which is what a column whose takes are each only audible somewhere
    // needs. Seeking the active take alone left every other contributing take
    // where the last seek had put it.
    if( routesThroughComp_() ) return publishedCompColumn_()->seekTo( off );
    const std::shared_ptr<const RenderTake> rt = publishedTake_();
    if( rt && rt->take ) return rt->take->seekTo( off );
    return 0;
}

length_t STakeStack::getDuration() const
{
    // THE COLUMN'S OWN LENGTH (invariant 1′). It used to be the ACTIVE take's,
    // else take 0's — which is precisely what a partial take makes untenable:
    // W1's column, whose active take covers only its first half, would report
    // half its length and the clip's right edge would move as the user clicked
    // between takes.
    //
    // NO LOCK AND NO STALE-VALUE HAZARD, which is the quiet win here: the old
    // body went through SCut::getSnapshot()'s try-lock and could return the
    // pre-edit duration under background-worker contention (proposal 19
    // Phase 2b), which is why getDurationBlocking() had to exist at all for a
    // column. duration_ is the column's own field, written on the main thread.
    return duration_;
}

length_t STakeStack::getDurationBlocking() const
{
    // Identical to getDuration() since invariant 1′ — see there. Kept as its
    // own override because the SObject seam names it and every caller on the
    // edit/signal path asks for it by this name.
    return duration_;
}

bool STakeStack::hasPreview() const
{
    // NO EXTENT TEST HERE, deliberately. An extent is at least one frame
    // (`setTakeExtent` and the write-through both clamp to 1), so a take that
    // exists always has SOME material and the honest answer to "is there a
    // preview" is still its own. What 1' changes is WHERE that material is,
    // which is getPreview's business below.
    SObject *take = activeTakeObject();
    return take ? take->hasPreview() : false;
}

int STakeStack::getPreview( preview_t *dest, offset_t start, length_t length,
                            offset_t nProbes )
{
    SObject *take = activeTakeObject();
    if( !take ) return -1;
    if( !dest || nProbes < 1 || length < 1 ) return -1;

    // THE DEGENERATE COLUMN TAKES THE ORIGINAL PATH, byte for byte: the active
    // take covers [0, duration_), so every probe is its own and there is
    // nothing to window. Same rule as the audio resolution (see
    // resolvesThroughComp) and the painters below, for the same reason.
    if( takeIsFullExtent( activeTake_ ) )
        return take->getPreview( dest, start, length, nProbes );

    // WINDOWED TO THE ACTIVE TAKE'S EXTENT (plan 53 §4.1, handed over by A0a).
    // Outside it the column has NO MATERIAL, and a preview that answered the
    // take's samples there would claim a waveform where silence plays. Zero is
    // how this seam spells "no material" — `fillBodyByMaterial` and the
    // folder-sum overlay already read `min == 0 && max == 0` as a gap.
    for( offset_t i = 0; i < nProbes; ++i ) { dest[ i ].min = 0; dest[ i ].max = 0; }

    const offset_t exStart = takeExtentStart( activeTake_ );
    const offset_t exEnd   = takeExtentEnd( activeTake_ );

    // Probe i spans column positions starting at `start + (i*length)/nProbes`.
    // Inverting that grid with CEILING division keeps a probe out of the range
    // unless its own start is inside the extent, so no probe is ever filled
    // from material the take does not have there. A probe STRADDLING an extent
    // edge is resolved by its start, which is the same half-open convention
    // `takeCoversPos` uses; at preview resolution that is at most one column.
    const auto probeStart = [start, length, nProbes]( offset_t i ) -> offset_t {
        return start + (offset_t) ( ( (int64_t) i * (int64_t) length )
                                    / (int64_t) nProbes );
    };
    const auto ceilProbe = [length, nProbes]( int64_t d ) -> offset_t {
        if( d <= 0 ) return 0;
        if( d >= (int64_t) length ) return (offset_t) nProbes;
        return (offset_t) ( ( d * (int64_t) nProbes + (int64_t) length - 1 )
                            / (int64_t) length );
    };

    offset_t i0 = ceilProbe( (int64_t) ( exStart - start ) );
    offset_t i1 = ceilProbe( (int64_t) ( exEnd   - start ) );
    if( i0 < 0 ) i0 = 0;
    if( i1 > nProbes ) i1 = nProbes;
    if( i1 <= i0 ) return 0;        // the window misses the extent entirely

    const offset_t subStart = probeStart( i0 ) - exStart;   // TAKE-relative
    const length_t subLen   = (length_t) ( probeStart( i1 ) - probeStart( i0 ) );
    if( subLen < 1 ) return 0;
    const int rc = take->getPreview( dest + i0, subStart, subLen, i1 - i0 );
    // A failing sub-collect leaves the zeros, which is the right answer for
    // "no material known" on this seam and keeps the caller's array valid.
    return rc < 0 ? rc : 0;
}

QWidget *STakeStack::getDetailEditWidget( QWidget * )
{
    return nullptr;
}

QWidget *STakeStack::getInlineEditWidget( QWidget * )
{
    return nullptr;
}

SObjectRenderer *STakeStack::getInlineRenderer()
{
    if( !inlineRenderer_ )
        inlineRenderer_ = new STakeStackRendererInline( *this );
    return inlineRenderer_;
}

// --- serialization -----------------------------------------------------------

int STakeStack::serializeSelfAttributes( QTextStream &o )
{
    SObject::serializeSelfAttributes( o );
    o << " activeTake=\"" << activeTake_ << "\"";
    // THE COLUMN'S LENGTH, WRITTEN ONLY WHEN IT CARRIES INFORMATION (plan 53
    // §4.1): a column whose length equals max_i( tStart_i + len_i ) is fully
    // described by its takes, and the loader derives exactly that maximum when
    // the attribute is absent. So a full-extent column — every file written
    // before FORMAT_VERSION 3, and every golden — re-serializes with NO
    // duration= attribute at all and byte-identically.
    //
    // It becomes informative when the column is LONGER than its takes reach:
    // Q5's one-take placeholder (§4.2) and any column whose last take was
    // removed are the cases, and both are unrepresentable without it.
    if( duration_ != derivedDuration() )
        o << " duration=\"" << (qlonglong) duration_ << "\"";
    return 0;
}

int STakeStack::serializeInlineChildren( QTextStream &o )
{
    // Written only when non-empty, exactly like `<automation>`: an empty map
    // is the degenerate "activeTake_ everywhere", so every file written before
    // proposal 43 -- and every golden -- re-serializes byte-unchanged.
    if( !compMap_.empty() ) {
        o << "<comp>\n";
        for( const twCompSegment &s : compMap_.segments() ) {
            o << "<seg at='" << (qlonglong) s.at << "' take='" << s.take << "'";
            if( s.xfade != 0 ) o << " xfade='" << (qlonglong) s.xfade << "'";
            o << "/>\n";
        }
        o << "</comp>\n";
    }
    // THE RECORDED RANGES (QBX-472), only the ones that say more than the
    // take's current extent: the loader captures exactly that extent when it
    // inserts the take, so an absent entry reads back the same answer, and an
    // untouched column -- every file and golden written before -- writes no
    // `<recorded>` at all.
    bool opened = false;
    for( int i = 0; i < childCount(); ++i ) {
        const auto it = recorded_.find( childAt( i ) );
        if( it == recorded_.end() ) continue;
        const RecordedRange cur = currentSourceRange_( i );
        if( it->second.from == cur.from && it->second.to == cur.to ) continue;
        if( !opened ) { o << "<recorded>\n"; opened = true; }
        o << "<take i='" << i << "' from='"
          << QString::fromStdString( it->second.from.toString() ) << "' to='"
          << QString::fromStdString( it->second.to.toString() ) << "'/>\n";
    }
    if( opened ) o << "</recorded>\n";
    return 0;
}

int STakeStack::readPostChildrenAttributes( QDomElement &element )
{
    // The base call is not decoration: since proposal 37 P5 it is what reads
    // the inline <automation> child. A stack carries no lane of its own today
    // (a clip envelope lives on each TAKE), but an override that silently
    // dropped a known payload is exactly the trap the next owner would fall in.
    SObject::readPostChildrenAttributes( element );

    const QDomElement compEl = element.firstChildElement( "comp" );
    if( !compEl.isNull() ) {
        std::vector<twCompSegment> segs;
        for( QDomElement e = compEl.firstChildElement( "seg" ); !e.isNull();
             e = e.nextSiblingElement( "seg" ) ) {
            twCompSegment s;
            s.at    = e.attribute( "at", "0" ).toLongLong();
            s.take  = e.attribute( "take", "0" ).toInt();
            s.xfade = e.attribute( "xfade", "0" ).toLongLong();
            segs.push_back( s );
        }
        compMap_ = twCompMap( std::move( segs ) ).normalized();
        syncCompTicks_();
    }

    // QBX-472: a take whose recorded range differs from its extent.
    const QDomElement recEl = element.firstChildElement( "recorded" );
    for( QDomElement e = recEl.firstChildElement( "take" ); !e.isNull();
         e = e.nextSiblingElement( "take" ) ) {
        const int i = e.attribute( "i", "-1" ).toInt();
        if( i < 0 || i >= childCount() ) continue;
        RecordedRange r;
        r.from = parseFractionOrDouble( e.attribute( "from", "0" ).toStdString() );
        r.to   = parseFractionOrDouble( e.attribute( "to", "0" ).toStdString() );
        setTakeRecordedRange( i, r );
    }

    int at = element.attribute( "activeTake", "-1" ).toInt();
    if( at < -1 || at >= childCount() ) at = -1;
    activeTake_ = at;

    // THE COLUMN'S LENGTH (plan 53 §4.1). Absent means "as the takes imply
    // it", which is every file written before FORMAT_VERSION 3 — their takes
    // are all full-extent and all the same length, so the maximum IS that
    // length and nothing about them loads differently.
    //
    // AFTER the takes, necessarily: instantiateFromDomElement has already
    // inserted every one of them (that is what readPostChildrenAttributes
    // means), so derivedDuration() has something to derive from.
    if( element.hasAttribute( "duration" ) )
        duration_ = (length_t) element.attribute( "duration", "0" ).toLongLong();
    else
        duration_ = derivedDuration();
    refreshPartial_();
    compInputsChanged_();
    return 0;
}

SLink *STakeStack::instantiateFromDomElement(
    SProjectLoader &projectLoader, QDomElement &element, SObject *parent )
{
    (void) parent;
    STakeStack *stack = new STakeStack( &projectLoader.getProject() );
    stack->readPreChildrenAttributes( element );
    QDomNode childNode = element.firstChild();
    while( !childNode.isNull() ) {
        if( childNode.isElement() && childNode.nodeName() == "SLink" ) {
            QDomElement childElement = childNode.toElement();
            QString objectId = childElement.attribute( "objectId" );
            SLink *contentLink =
                projectLoader.getObjectDictionary().value( objectId );
            if( contentLink ) {
                if( SClipWindow *take =
                        SClipWindow::of( &contentLink->getSObject() ) ) {
                    // THE TAKE'S EXTENT START, READ RATHER THAN DISCARDED
                    // (plan 53 §4.1). A take link's startTime has always been
                    // written (SLink::hasStartTime() is unconditionally true),
                    // always as 0, and this loader threw it away — insertTake
                    // forced setStartTime( 0 ). Under invariant 1′ it is the
                    // take's tStart, and the take's own duration (already
                    // loaded onto its window) is the extent's length, so
                    // tLen = -1 reads it from there.
                    //
                    // For every file written before FORMAT_VERSION 3 this
                    // parses the 0 that was always there, which is exactly
                    // what the old forced 0 produced.
                    const offset_t tStart = (offset_t) parseFractionOrDouble(
                        childElement.attribute( "startTime", "0" )
                            .toStdString() ).toDouble();
                    // May be refused on a content-kind mismatch (see
                    // insertTake); that warns for itself and costs one take,
                    // never the column.
                    stack->insertTake( *take, -1, tStart, -1 );
                } else {
                    qWarning( "STakeStack: child %s is not a clip window, "
                              "skipped", qPrintable( objectId ) );
                }
            } else {
                qWarning( "STakeStack: object not in dictionary: %s",
                          qPrintable( objectId ) );
            }
        }
        childNode = childNode.nextSibling();
    }
    stack->readPostChildrenAttributes( element );
    return new SLink( *stack );
}

static const bool s_reg_stakestack = (
    SProjectLoader::registerSObjectClass(
        "STakeStack", STakeStack::instantiateFromDomElement,
        // A CONTAINER of takes: one unloadable take costs its own link, never
        // the column and its siblings (proposal 37 D8a).
        SElementKind::Container ), true );

// ---------------------------------------------------------------------------
// STakeStackRendererInline
// ---------------------------------------------------------------------------

namespace {

/**
 * A render context SHIFTED INTO ONE TAKE'S OWN DOMAIN (plan 53 §4.1 / A0b).
 *
 * A take's material starts at column frame `tStart`, but the take's own
 * renderer indexes from its own zero — every content renderer spells its
 * position as `ctx.getTimeOf( x ) - lk.getStartTime()`, which yields the
 * COLUMN position. Subtracting `tStart` from the time the context reports
 * therefore hands the take exactly its own offset, through the one seam the
 * whole delegation already goes through. For `tStart == 0` it is the identity,
 * which is why a full-extent take is drawn by literally the old code path.
 *
 * THE SHIFT GOES IN THE CONTEXT RATHER THAN IN A TEMPORARY SLink because the
 * link is SHARED: it is the placement every other reader sees, and the take
 * renderers also read its loop, stretch and colours from it. Shifting the
 * clock is local to this draw; re-pointing the link would not be.
 */
class TakeShiftContext : public SRenderContext
{
public:
    TakeShiftContext( SRenderContext &base, offset_t shift )
        : SRenderContext( base.getPainter() ), base_( base ), shift_( shift )
    {
        setVisibRect( base.getVisibRect() );
        setClipColors( base.clipColors() );
    }
    offset_t getTimeOf( int x ) const override
    { return base_.getTimeOf( x ) - shift_; }
private:
    SRenderContext &base_;
    offset_t        shift_;
};

/**
 * ONE RUN of consecutive columns over which the SAME take sounds.
 *
 * `take` is `STakeStack::takeIndexAt`'s answer, so -1 means NO MATERIAL — the
 * hatched span of §4.4, not a take index to look up.
 */
struct CompRun {
    int      c0    = 0;    // first column (pixel or probe) of the run
    int      c1    = 0;    // one PAST the last
    int      take  = -1;
    offset_t tStart = 0;   // that take's extent start; the shift to draw it by
};

/**
 * Group `[0, n)` columns into runs by WHICH TAKE SOUNDS at each one.
 *
 * `columnPosOf( i )` gives column `i`'s position in the STACK's own frame
 * domain. The walk is PER COLUMN and uses only that FORWARD map, which is the
 * whole reason it is shaped this way: the map from a pixel to a column frame
 * is affine for a plain or stretched clip but PIECEWISE for a warped one
 * (`cutSourceTimeOf`'s anchor path) and per-tile for a looped one, so
 * inverting it to find a segment's pixel would be wrong on exactly the clips
 * comping is used on. Asking forward, column by column, cannot be wrong — and
 * it is the same per-column cost `drawGainEnvelope` and `fillBodyByMaterial`
 * already pay.
 *
 * ONE walk for the paint and the collect, so the envelope a script reads and
 * the picture on screen cannot disagree about where a take begins.
 */
template <typename PosFn>
std::vector<CompRun> compRuns( const STakeStack &st, int n, PosFn columnPosOf )
{
    std::vector<CompRun> runs;
    if( n < 1 ) return runs;
    for( int i = 0; i < n; ++i ) {
        const offset_t pos = columnPosOf( i );
        const int t = st.takeIndexAt( (int64_t) pos );
        if( !runs.empty() && runs.back().take == t ) { runs.back().c1 = i + 1; continue; }
        CompRun r;
        r.c0 = i;
        r.c1 = i + 1;
        r.take = t;
        r.tStart = ( t >= 0 ) ? st.takeExtentStart( t ) : 0;
        runs.push_back( r );
    }
    return runs;
}

}  // namespace

STakeStackRendererInline::STakeStackRendererInline( STakeStack &stack )
    : SObjectRenderer( (SObject &)stack )
{
}

STakeStack &STakeStackRendererInline::stack() const
{
    return (STakeStack &)getObject();
}

SObject *STakeStackRendererInline::takeFor( int takeIndex ) const
{
    STakeStack &st = stack();
    return takeIndex < 0 ? st.activeTakeObject() : st.takeObjectAt( takeIndex );
}

void STakeStackRendererInline::drawTake( SLink &lk, SRenderContext &ctx,
                                         int takeIndex )
{
    // The take-lane terminal. NO "no take" hatch and NO n/N badge: a take lane
    // draws one alternative, and a row that this column has no take for is
    // skipped by the caller before it ever gets here (drawTakeLane's
    // "this stack has fewer takes" continue). Same link, same context, so the
    // domain map the caller already folded — a wrapping cut's slip, stretch and
    // loop tiling — is the one this take is drawn in.
    // `takeIndex < 0` MEANS "THE AUDIBLE ONE", AND FOR A COLUMN THE AUDIBLE
    // ONE IS THE COMP RESULT — so it is draw(), exactly as the base class
    // default would have done. Reading it as "the active take, windowed"
    // instead is a mistake that silently reroutes every ORDINARY clip paint
    // through the per-take path: measured here, it made a comped column's
    // envelope come back as the active take's extent rather than the comp,
    // which an all-zero span can hide.
    if( takeIndex < 0 ) { draw( lk, ctx ); return; }

    SObject *take = takeFor( takeIndex );
    if( !take ) return;
    SObjectRenderer *rndr = take->getInlineRenderer();
    if( !rndr ) return;

    STakeStack &st = stack();
    const int t = takeIndex;
    // ...AND ONLY OVER ITS OWN EXTENT, since 1' (plan 53 §4.4: "each take row
    // draws its material over its extent only"). A full-extent take is the
    // original call, unshifted and unclipped.
    if( st.takeIsFullExtent( t ) ) {
        rndr->draw( lk, ctx );              // my link but his object (CLIP_MODEL)
        return;
    }

    QPainter &p = ctx.getPainter();
    const QRect vr = ctx.getVisibRect();
    const offset_t base = lk.getStartTime();
    const offset_t exStart = st.takeExtentStart( t );
    const offset_t exEnd   = st.takeExtentEnd( t );

    // The extent's PIXEL span, found by asking the forward map per column
    // (see compRuns for why it is never inverted). Clipping is what keeps the
    // waveform inside the extent while the take's own renderer still lays its
    // material out across the whole rect — so a take drawn on a take lane and
    // the same take drawn in a comp segment line up to the pixel.
    int x0 = -1, x1 = -1;
    for( int x = vr.left(); x <= vr.right(); ++x ) {
        const offset_t pos = ctx.getTimeOf( x ) - base;
        if( pos >= exStart && pos < exEnd ) { if( x0 < 0 ) x0 = x; x1 = x + 1; }
    }
    if( x0 < 0 ) return;                    // the extent is off screen

    TakeShiftContext shifted( ctx, exStart );
    p.save();
    p.setClipRect( QRect( x0, vr.y(), x1 - x0, vr.height() ), Qt::IntersectClip );
    rndr->draw( lk, shifted );
    p.restore();
}

bool STakeStackRendererInline::collectTakeEnvelope( SLink &lk,
                                                    const SEnvelopeWindow &win,
                                                    preview_t *out,
                                                    int takeIndex )
{
    // See drawTake: -1 is the COMP RESULT, not the active take windowed.
    if( takeIndex < 0 ) return collectEnvelope( lk, win, out );

    SObject *take = takeFor( takeIndex );
    if( !take ) return false;
    SObjectRenderer *rndr = take->getInlineRenderer();
    if( !rndr ) return false;

    STakeStack &st = stack();
    const int t = takeIndex;
    if( st.takeIsFullExtent( t ) )
        return rndr->collectEnvelope( lk, win, out );

    // WINDOWED, like drawTake above. Outside the extent the probes stay ZERO,
    // which is how this seam spells "no material" — `fillBodyByMaterial` leaves
    // such a column unpainted, so the take-lane fill shows through exactly
    // where the take has nothing.
    const int w = win.width < 1 ? 1 : win.width;
    for( int i = 0; i < w; ++i ) { out[ i ].min = 0; out[ i ].max = 0; }

    const offset_t base = lk.getStartTime();
    const offset_t exStart = st.takeExtentStart( t );
    const offset_t exEnd   = st.takeExtentEnd( t );
    // An SEnvelopeWindow is linear BY CONTRACT (sobjectrenderer.h), so the
    // probe grid is interpolated rather than asked per column here.
    const auto posOf = [&win, w, base]( int i ) -> offset_t {
        const int64_t span = (int64_t) win.rightTime - (int64_t) win.leftTime;
        return (offset_t) ( (int64_t) win.leftTime
                            + ( span * (int64_t) i ) / (int64_t) w ) - base;
    };

    int i0 = -1, i1 = -1;
    for( int i = 0; i < w; ++i ) {
        const offset_t pos = posOf( i );
        if( pos >= exStart && pos < exEnd ) { if( i0 < 0 ) i0 = i; i1 = i + 1; }
    }
    if( i0 < 0 ) return true;               // nothing of this take is in view

    SEnvelopeWindow sub;
    sub.leftTime  = posOf( i0 ) + base - exStart;
    sub.rightTime = ( i1 < w ? posOf( i1 ) : (offset_t) ( win.rightTime - base ) )
                    + base - exStart;
    sub.width     = i1 - i0;
    if( sub.width < 1 ) return true;
    // A declining sub-collect leaves the zeros: an event take has no waveform
    // and its extent is still an extent, so TRUE is the honest answer — the
    // caller must not fall back to a solid fill over a windowed take.
    rndr->collectEnvelope( lk, sub, out + i0 );
    return true;
}

// The brush a span with NO MATERIAL is drawn in: the SAME hatch the "no take"
// column has always used. §4.4 says the uncovered span is "hatched, as `no
// take` is drawn today", and one brush is what makes the two read as the same
// statement — "there is nothing here" — rather than as two different ones.
static QBrush noMaterialBrush()
{
    return QBrush( QColor( 70, 70, 70 ), Qt::BDiagPattern );
}

/**
 * THE CUT MARKS (plan 53 §4.4 part 2, QBX-157): "lightly indicating the
 * cutting positions".
 *
 * There are two kinds and they are one kind in the code, which is the point:
 *
 *   INSIDE the column, every boundary of the run walk `draw()` has already
 *   made -- so a comp boundary and the edge of a take's EXTENT are marked by
 *   the same rule, because they are the same thing to a listener (the material
 *   changes here). Walking the runs rather than `compMap().segments()` is what
 *   buys that: `takeIndexAt` folds the extents in, and a mark loop over the
 *   segments alone would miss the edge where a partial take runs out and leave
 *   the one visible discontinuity in the picture unexplained.
 *
 *   AT the column's own two edges, where a split or a record edge cut the
 *   material. This is the case the brief is really about: two columns a
 *   `takes-split` pass left abutting carry the same body colour over
 *   continuous-looking material, so without a mark the cut between them is
 *   invisible.
 *
 * TWO SHORT TICKS, NOT ONE FULL-HEIGHT LINE, and that is load-bearing twice
 * over. On screen a full-height ruling drawn across the waveform competes with
 * the content it annotates, which is the opposite of recessive. And for the
 * gates: the pixel classifiers (`assert-take-lane`, `assert-lane-overlay`)
 * decide "material" per COLUMN by whether the body colour appears anywhere in
 * it, so an opaque full-height mark would turn its own column into a GAP --
 * a cut mark would manufacture the very discontinuity it describes, and
 * `spanFirst` / `gapRuns` would move in every composite-lane case already in
 * the suite. Ticks leave the middle of the column alone, so they are visible
 * to a classifier that LOOKS for them and invisible to every one that does not.
 */
static void drawCutMarks( QPainter &p, const QRect &vr, SRenderContext &ctx,
                          STakeStack &st, SLink &lk,
                          const std::vector<CompRun> &runs )
{
    if( vr.width() < 1 || vr.height() < 4 ) return;

    const int tick = qMax( 2, vr.height() / 6 );
    const int yTop = vr.top();
    const int yBot = vr.bottom() - tick + 1;
    const QColor markColor = ctx.clipColors().cutMark;
    p.setPen( markColor );
    auto mark = [&]( int x ) {
        if( x < vr.left() || x > vr.right() ) return;
        p.drawLine( x, yTop, x, yTop + tick - 1 );
        p.drawLine( x, yBot, x, yBot + tick - 1 );
    };
    // A CROSSFADE'S BAND (QBX-196): the same two ticks, as wide as the fade.
    // STILL TICKS and not a full-height block, for the reason the header gives
    // the line: an opaque band down the whole lane would leave its columns
    // with no body pixel, and every classifier would read the fade as a GAP.
    auto band = [&]( int x0, int x1 ) {        // [x0, x1], viewport-clipped
        x0 = qMax( x0, vr.left() );
        x1 = qMin( x1, vr.right() );
        if( x1 < x0 ) return;
        p.fillRect( QRect( x0, yTop, x1 - x0 + 1, tick ), markColor );
        p.fillRect( QRect( x0, yBot, x1 - x0 + 1, tick ), markColor );
    };

    // The column frame under pixel column `i` of `vr`: the SAME forward map
    // `compRuns` walked to find the boundaries, so a band and the run edge it
    // sits on are placed by one mapping.
    const offset_t base = lk.getStartTime();
    const auto posOf = [&ctx, &vr, base]( int i ) -> offset_t {
        return ctx.getTimeOf( vr.left() + i ) - base;
    };

    // INSIDE: one mark per run boundary. Run 0 starts at the left edge of the
    // visible rect, which is NOT a boundary of anything -- it is where the
    // viewport happens to begin -- so the walk starts at 1.
    //
    // A BOUNDARY THAT CROSSFADES IS DRAWN AS A BAND over the span the AUDIO
    // fades (plan 53 §4.4, QBX-196). The span is `STakeStack::compXfadeAt`,
    // which is `twCompColumn::xfadeSpanOf` -- the function the render asks
    // -- and NEVER `twCompSegment::xfade`: the project auto-fade stands in for
    // a boundary that declares none, and the length is clamped to the
    // neighbouring boundaries and to both takes' extents. A painter reading
    // the attribute would draw no band at all on a new project's boundaries
    // and too wide a one wherever a clamp bites.
    //
    // The boundary's own frame is the first comp edge past the column before
    // the run starts -- `nextCompEdgeAfter`, the walk `compRuns` itself
    // answers with -- so the band is asked about the edge the run walk found,
    // not about a position this function guessed. An EXTENT edge is no
    // segment and answers a hard cut, which is what the render does there.
    //
    // A band covers the visible columns whose frame lies inside the span, by
    // the same forward map the runs were found with. A fade narrower than one
    // pixel covers none and keeps the LINE: at a zoom where 3 ms is a sliver,
    // the line is the honest picture of it.
    const int w = vr.width();
    for( size_t i = 1; i < runs.size(); ++i ) {
        const int c = runs[ i ].c0;
        const offset_t edge = st.nextCompEdgeAfter( posOf( c - 1 ) );
        const twCompColumn::XfadeSpan xf =
            ( edge >= 0 ) ? st.compXfadeAt( edge ) : twCompColumn::XfadeSpan{};
        if( xf.len > 0 ) {
            const offset_t xs = xf.start;
            const offset_t xe = xf.start + (offset_t) xf.len;
            const auto inSpan = [&]( int j ) {
                const offset_t f = posOf( j );
                return f >= xs && f < xe;
            };
            // The map is monotone, so the covered columns are one contiguous
            // run. A scan of the whole width, not a walk outward from `c`: at
            // a coarse zoom the fade can sit wholly on one side of the
            // boundary column, and a scan cannot miss that.
            int j0 = -1, j1 = -2;
            for( int j = 0; j < w; ++j )
                if( inSpan( j ) ) { if( j0 < 0 ) j0 = j; j1 = j; }
            if( j1 >= j0 ) {
                band( vr.left() + j0, vr.left() + j1 );
                continue;
            }
        }
        mark( vr.left() + c );
    }

    // THE COLUMN'S OWN EDGES, told apart from a VIEWPORT CLAMP by TIME and not
    // by geometry. The clip loop hands this renderer a rect already cut down to
    // the viewport (`vr.setLeft( visibRect.x() )`), so `vr.left()` is the
    // column's left edge on one repaint and an arbitrary scroll position on the
    // next; marking it unconditionally would draw a cut in the middle of the
    // arrangement as soon as the user scrolled.
    //
    // The comparison is in ONE PIXEL'S WORTH OF TIME rather than in frames: the
    // clip is inset by a pixel (`startX + 1`), and how many frames a pixel is
    // depends on the zoom and, on a warped clip, on where you ask -- so a frame
    // tolerance would be right at exactly one zoom level.
    //
    // It also answers correctly for the WRAPPED shape (`SLink -> SCut ->
    // STakeStack`, a placed column): a slipped wrapper window shows the middle
    // of the material, the column's own frame 0 is nowhere on screen, and no
    // edge mark is drawn -- which is right, because that clip edge is a WINDOW
    // edge and not a cut in the material.
    const offset_t t0   = ctx.getTimeOf( vr.left() );
    const offset_t px   = qAbs( ctx.getTimeOf( vr.left() + 1 ) - t0 );
    const offset_t tol  = 2 * px + 1;
    const offset_t dur  = (offset_t) st.getDuration();
    if( qAbs( t0 - base ) <= tol ) mark( vr.left() );
    if( qAbs( ctx.getTimeOf( vr.right() + 1 ) - base - dur ) <= tol )
        mark( vr.right() );
}

void STakeStackRendererInline::draw( SLink &lk, SRenderContext &ctx )
{
    QPainter &p = ctx.getPainter();
    const QRect vr = ctx.getVisibRect();
    STakeStack &st = stack();

    // HOISTED out of the comp branch below so the cut marks can walk the SAME
    // runs the paint did, rather than making a second walk that could disagree
    // with it about where a take begins. A degenerate column leaves it empty,
    // which is the honest answer: no map and no partial take means no cut
    // INSIDE the column, only its own two edges.
    std::vector<CompRun> runs;

    if( !st.activeTakeObject() && st.nTakes() == 0 ) {
        p.fillRect( vr, noMaterialBrush() );
        p.setPen( QColor( 150, 150, 150 ) );
        p.drawText( vr, Qt::AlignCenter, QStringLiteral( "no take" ) );
    } else if( !st.resolvesThroughComp() ) {
        // THE DEGENERATE COLUMN KEEPS THE ORIGINAL PATH, byte for byte: no
        // map, every take full-extent, so the comp result IS the active take
        // across the whole clip. Same rule as the audio resolution
        // (resolvesThroughComp) and for the same reason — every project that
        // has never been comped must look exactly as it did, which is what
        // the screenshot gates assert.
        if( SObject *take = st.activeTakeObject() )
            if( SObjectRenderer *rndr = take->getInlineRenderer() )
                rndr->draw( lk, ctx );    // my link but his object (CLIP_MODEL)
    } else {
        // THE COMP RESULT, SEGMENT BY SEGMENT (plan 53 §4.4). Per run the take
        // that SOUNDS there, drawn in its own domain and clipped to the run; a
        // run whose take has no material is hatched. This is what closes X10:
        // before it, a comped column drew the ACTIVE take across the whole
        // clip, so the picture showed material the column does not play and
        // hid material it does.
        //
        // GATED SINCE P7 (QBX-157) — and it is worth knowing what it took,
        // because for one whole ticket it was not. A0b shipped this branch with
        // a note saying that reverting it to the old active-take-only draw
        // passed the WHOLE suite, 449/449: this is pure PAINT, and a paint
        // behaviour needs a PIXEL gate. `collectEnvelope` below was gated
        // (`assert-envelope`, clip and `take=`) and the two share ONE run walk
        // (`compRuns`) so they cannot drift — but that is an argument, not a
        // gate. `take_comp_backdrop.qxa` is the gate: it grabs the composite
        // lane and asserts the comp result's SHAPE on it (a hole where the
        // selected take has no material, at 25–75 % of a column whose active
        // take covers all of it), and the same three quarters as ENERGY through
        // the audio path, on one fixture.
        const offset_t base = lk.getStartTime();
        runs = compRuns( st, vr.width(),
                         [&ctx, &vr, base]( int i ) -> offset_t {
                             return ctx.getTimeOf( vr.left() + i ) - base;
                         } );
        for( const CompRun &r : runs ) {
            const QRect rr( vr.left() + r.c0, vr.y(), r.c1 - r.c0, vr.height() );
            if( rr.width() < 1 ) continue;
            if( r.take < 0 ) {
                p.fillRect( rr, noMaterialBrush() );
                continue;
            }
            SObject *take = st.takeObjectAt( r.take );
            SObjectRenderer *rndr = take ? take->getInlineRenderer() : nullptr;
            if( !rndr ) continue;
            TakeShiftContext shifted( ctx, r.tStart );
            p.save();
            p.setClipRect( rr, Qt::IntersectClip );
            rndr->draw( lk, shifted );
            p.restore();
        }
    }

    // AFTER the content and BEFORE the badge: a mark annotates the material, so
    // it goes on top of it -- and the "no take" column has no cut in it to show
    // (its whole extent is the absence the hatch already states).
    if( st.activeTakeObject() || st.nTakes() > 0 )
        drawCutMarks( p, vr, ctx, st, lk, runs );

    if( st.nTakes() > 1 ) {
        p.setPen( QColor( 240, 220, 80 ) );
        p.drawText( vr.adjusted( 2, 0, 0, 0 ),
                    Qt::AlignTop | Qt::AlignLeft,
                    QStringLiteral( "%1/%2" )
                        .arg( st.activeTakeIndex() + 1 )
                        .arg( st.nTakes() ) );
    }
}

// The COLLECT terminal (proposal 39 M1), and since 1' the COMP RESULT's — the
// same run walk draw() makes, with a collect terminal instead of a draw one, so
// the envelope a script reads is the envelope on screen. No take, no envelope:
// the "no take" hatch has no waveform to describe.
bool STakeStackRendererInline::collectEnvelope( SLink &lk,
                                                const SEnvelopeWindow &win,
                                                preview_t *out )
{
    STakeStack &st = stack();
    if( !st.resolvesThroughComp() ) {
        // The degenerate column: the active take's own envelope, unchanged.
        SObject *take = st.activeTakeObject();
        if( !take ) return false;
        SObjectRenderer *rndr = take->getInlineRenderer();
        if( !rndr ) return false;
        return rndr->collectEnvelope( lk, win, out );
    }
    if( st.nTakes() == 0 ) return false;

    const int w = win.width < 1 ? 1 : win.width;
    for( int i = 0; i < w; ++i ) { out[ i ].min = 0; out[ i ].max = 0; }

    const offset_t base = lk.getStartTime();
    // Linear BY CONTRACT (sobjectrenderer.h), the same grid collectTakeEnvelope
    // interpolates.
    const auto posOf = [&win, w]( int i ) -> offset_t {
        const int64_t span = (int64_t) win.rightTime - (int64_t) win.leftTime;
        return (offset_t) ( (int64_t) win.leftTime
                            + ( span * (int64_t) i ) / (int64_t) w );
    };
    const std::vector<CompRun> runs =
        compRuns( st, w, [&posOf, base]( int i ) -> offset_t
                         { return posOf( i ) - base; } );

    bool any = false;
    for( const CompRun &r : runs ) {
        if( r.take < 0 ) continue;          // no material: the zeros stand
        SObject *take = st.takeObjectAt( r.take );
        SObjectRenderer *rndr = take ? take->getInlineRenderer() : nullptr;
        if( !rndr ) continue;
        SEnvelopeWindow sub;
        sub.leftTime  = posOf( r.c0 ) - r.tStart;
        sub.rightTime = ( r.c1 < w ? posOf( r.c1 ) : (offset_t) win.rightTime )
                        - r.tStart;
        sub.width     = r.c1 - r.c0;
        if( sub.width < 1 ) continue;
        if( rndr->collectEnvelope( lk, sub, out + r.c0 ) ) any = true;
    }
    // TRUE once ANY run had an envelope: the array describes the comp result,
    // zeros and all. False only when nothing in view could describe itself,
    // which is the "unknown material" case the caller must not read as "no
    // material" (an all-event column).
    return any;
}
