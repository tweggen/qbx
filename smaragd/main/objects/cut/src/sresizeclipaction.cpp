#include "app/objects/cut/sresizeclipaction.h"
#include "app/model/sobjectpath.h"
#include "app/model/splacements.h"
#include "app/model/sproject.h"
#include "app/actions/sactionregistry.h"
#include "app/model/slink.h"
#include "app/model/sclipwindow.h"
#include "app/objects/cut/scut.h"          // warp anchors only (audio-specific)
#include "app/objects/cut/stakestack.h"
#include "app/objects/cut/stakehelpers.h"
#include "app/model/seditgroups.h"
#include "app/actions/scompositeaction.h"
#include "tw/core/twfraction.h"
#include "tw/core/twlog.h"
#include <QDomElement>

using namespace strackpath;

SResizeClipAction::SResizeClipAction( const QList<int> &clipPath,
                                      offset_t startTime, const Fraction &srcStart,
                                      length_t duration, length_t loopLength,
                                      const Fraction &stretch, int take, bool broadcast )
    : clipPath_( clipPath ), startTime_( startTime ),
      srcStart_( srcStart ), duration_( duration ),
      loopLength_( loopLength ), stretch_( stretch ), take_( take ),
      broadcast_( broadcast )
{
}

SApplyResult SResizeClipAction::apply( SProject *project )
{
    if( !project || clipPath_.isEmpty() ) {
        return {false, nullptr};
    }
    // Edit-group broadcast. The slip syncs to the CORRESPONDING take across
    // members (decision 3: drum-timing fix), so an active-take anchor (-1)
    // resolves to its explicit index before fanning out.
    if( broadcast_ ) {
        QList<QList<int>> targets =
            seditgroups::expandClipPaths( project, clipPath_, pathRoot_ );
        if( targets.size() > 1 ) {
            int t = take_;
            if( t < 0 ) {
                SObject *mixer = splacements::rootNamed( project, pathRoot_ );
                if( SLink *anchor = splacements::placementAt( mixer, clipPath_ ) ) {
                    if( STakeStack *stack = stakes::columnOfLink( anchor ) )
                        t = stack->activeTakeIndex();
                }
            }
            SCompositeAction composite;
            // The paths above are relative to pathRoot_; the composite
            // carries it so its children resolve there too (QBX-245).
            composite.setPathRoot( pathRoot_ );
            for( const QList<int> &p : targets ) {
                composite.append( new SResizeClipAction(
                    p, startTime_, srcStart_, duration_, loopLength_,
                    stretch_, t, false ) );
            }
            return composite.apply( project );
        }
    }
    SObject *mixer = splacements::rootNamed( project, pathRoot_ );
    if( !mixer ) {
        return {false, nullptr};
    }
    // Proposal 41 M2b: resolve through placementAt(), not an inline
    // laneAt()+childAt() duplicate of it -- the inline form used to require
    // the clip's immediate parent to be a LANE, which is exactly what kept
    // resize-clip from reaching a clip already packed into a fragment.
    SLink *link = splacements::placementAt( mixer, clipPath_ );
    if( !link ) {
        return {false, nullptr};
    }
    // THE TAKE COLUMN, AND WHICH SHAPE IT IS.
    //
    //   DIRECT   SLink -> STakeStack          -- the link's object IS the column
    //   WRAPPED  SLink -> SCut -> STakeStack  -- a SHARED or PLACED column
    //
    // The DISCRIMINATOR BELOW IS `take_ >= 0`, NOT THE SHAPE, and that is
    // load-bearing: a composite-lane resize or slip of a WRAPPED column
    // (take_ < 0) edits the WRAPPER and must keep doing exactly that, so the
    // wrapped column is resolved here only for an edit that names a take.
    // On the direct shape nothing changes at all -- `take_ < 0` still lands in
    // the stack branch through `directStack`.
    STakeStack *directStack = dynamic_cast<STakeStack*>( &link->getSObject() );
    STakeStack *column = directStack ? directStack
                       : ( take_ >= 0 ? stakes::columnOfLink( link ) : nullptr );
    if( column ) {
        // THE EMPTY-REFUSAL (plan 53 §4.1 / A0b). A trim that would leave a
        // take with NO MATERIAL AT ALL is refused outright, before anything is
        // mutated, so the refusal costs no rollback.
        //
        // A0a's write-through clamps such a take to ONE FRAME and says so,
        // because the model must keep invariant 1' true whatever a caller
        // does; refusing needs a verb that can REJECT, which is this one. The
        // two are not alternatives: the clamp is the model's floor, this is
        // the edit surface's answer, and a direct model write still gets the
        // clamp.
        //
        // IT IS ANNOUNCED. A resize can fail for other reasons, so a case that
        // asserted only "the action failed" would pass on an accident; the
        // log line is what `assert-log` gates (take_extents_resize.qxa).
        // ONLY ON THE DIRECT SHAPE, because only there does `duration_` become
        // the COLUMN's length (`applyWindowAll` below). On the wrapped shape it
        // is the WRAPPER's window — a window INTO the column, which leaves
        // every take's extent untouched, so there is nothing to refuse.
        if( directStack ) {
            // The length the column will actually get: `applyColumnLength_`
            // floors it at one frame, and refusing against a different number
            // than the model will use is how a refusal and a clamp come to
            // disagree about the same edit.
            const offset_t newDur = duration_ < 1 ? 1 : (offset_t) duration_;
            for( int i = 0; i < column->nTakes(); ++i ) {
                if( column->takeExtentStart( i ) < newDur ) continue;
                qWarning( "resize-clip: REFUSED — the new length %lld would "
                          "leave take %d (extent %lld..%lld) with no material. "
                          "Trim the take or remove it first (plan 53 A0b).",
                          (long long) newDur, i,
                          (long long) column->takeExtentStart( i ),
                          (long long) column->takeExtentEnd( i ) );
                return SApplyResult::refused(
                    QStringLiteral( "Can't shorten the clip that far: a take "
                                    "would be left with nothing to play. Trim "
                                    "or remove that take first." ) );
            }
        }
        int t = ( take_ >= 0 ) ? take_ : column->activeTakeIndex();
        SClipWindow *takeWin = column->takeAt( t );  // may be null (no active take)
        // Warp anchors are audio-only (cut/CONTRACT invariant 4), so this is
        // the one place the take's concrete type still matters.
        SCut *takeCut = takeWin ? dynamic_cast<SCut*>( &takeWin->asObject() )
                                : nullptr;
        // The window the PLACEMENT's geometry belongs to: the wrapper on the
        // wrapped shape, and NOTHING on the direct one -- `STakeStack` is an
        // `SObject`, never an `SClipWindow`, so `SClipWindow::of` is null
        // there and the stack's own write-through is used instead.
        SClipWindow *wrapWin = directStack ? nullptr
                                           : SClipWindow::of( &link->getSObject() );

        offset_t oldStart  = link->getStartTime();
        Fraction oldAnchor = takeWin ? takeWin->contentAnchorExact() : Fraction(0);
        // Blocking (P19): a stale oldDur would bake a wrong window into the
        // inverse action (edit path, bounded block). Read from the object the
        // geometry will be WRITTEN to, so the inverse restores what it changed.
        length_t oldDur     = wrapWin ? wrapWin->durationBlocking()
                                      : column->getDurationBlocking();
        length_t oldLoop    = wrapWin ? wrapWin->loopLength()
                                      : ( takeWin ? takeWin->loopLength() : 0 );
        Fraction oldStretch = wrapWin ? wrapWin->stretchOrRate()
                                      : ( takeWin ? takeWin->stretchOrRate()
                                                  : Fraction(1) );

        std::vector<twWarpAnchor> oldAnchors =
            takeCut ? takeCut->getGrainParams().warpAnchors
                    : std::vector<twWarpAnchor>();

        link->setStartTime( startTime_ );
        if( wrapWin ) {
            // WRAPPED: the placement's geometry is the WRAPPER's window and the
            // takes keep their own -- a wrapper is a WINDOW INTO the column, so
            // its duration and the takes' are legitimately different numbers.
            // Writing the wrapper's duration onto every take (what the stack's
            // write-through does, and what this action used to do to the
            // wrapper by falling through to the generic branch below) breaks
            // stakestack.h invariant 1 in the other direction and was measured
            // making a 2 s clip 4 s long on one Alt-drag.
            wrapWin->setWindowExact( wrapWin->contentAnchorExact(), duration_,
                                     loopLength_, stretch_ );
            // ...and the ANCHOR is the addressed TAKE's, in the take's own
            // geometry. A take-lane slip changes exactly this one number.
            if( takeWin )
                takeWin->setWindowExact( srcStart_, takeWin->durationBlocking(),
                                         takeWin->loopLength(),
                                         takeWin->stretchOrRate() );
        } else {
            // DIRECT: length / loop / stretch write through to every take.
            // Since invariant 1' (plan 53 §4.1) the write-through CLAMPS
            // extents rather than overwriting them, and for a full-extent
            // column that is exactly what it always did.
            column->applyWindowAll( duration_, loopLength_, stretch_ );
            if( takeWin && take_ >= 0 ) {
                // A NAMED take: the anchor is that take's alone. This is the
                // take-lane slip, and moving the others would be the opposite
                // of what it means.
                //
                // ITS OWN EXTENT LENGTH, NOT THE COLUMN'S (plan 53 §4.1 /
                // A0b). `applyWindowAll` above has just clamped every take's
                // extent correctly under 1', so writing `duration_` here would
                // undo that clamp for the one take this edit names — a
                // take-lane slip would silently stretch a partial take to the
                // full column. A slip moves the ANCHOR; the extent is not its
                // business.
                takeWin->setWindowExact( srcStart_, takeWin->durationBlocking(),
                                         loopLength_, stretch_ );
            } else if( takeWin ) {
                // NO take named — an edit to the COLUMN, i.e. a left-edge trim
                // from the arranger. Every take shifts by the SAME delta, so
                // the takes stay ALIGNED WITH EACH OTHER (proposal 42 M3).
                //
                // The anchor used to go to the active take alone while the
                // extent went to all of them, which desynced the column on
                // every left-edge move. Measured, trimming a column's left
                // edge 12000 frames later: the inactive take's anchor stayed
                // at 0 while the active take's moved 24000 -> 12000 — the two
                // moving in OPPOSITE directions, 24000 frames apart, so
                // switching takes afterwards gave different material at the
                // same instant. That is exactly the operation comping needs
                // when a boundary is moved.
                //
                // EACH TAKE KEEPS ITS OWN EXTENT LENGTH (plan 53 §4.1 / A0b,
                // the second item A0a handed over by name).
                //
                // This loop used to write `duration_` onto EVERY take, which
                // was invariant 1 still speaking after `applyWindowAll` had
                // already clamped every extent correctly under 1' — so a
                // left-edge trim of a comped column would silently stretch
                // every partial take back over the whole of it, undoing the
                // comp. It was unreachable while nothing a user could touch
                // made a partial take; A0b is the row that makes them
                // reachable, so it is also the row that fixes it.
                //
                // What a left-edge move actually is: every take shifts by the
                // SAME anchor delta, so they stay ALIGNED WITH EACH OTHER
                // (proposal 42 M3). The LENGTH is `applyWindowAll`'s business
                // and has already happened; reading it back per take is what
                // makes this a pure anchor write.
                const Fraction delta = srcStart_ - oldAnchor;
                for( int i = 0; i < column->nTakes(); ++i )
                    if( SClipWindow *tw = column->takeAt( i ) )
                        tw->setWindowExact( tw->contentAnchorExact() + delta,
                                            tw->durationBlocking(),
                                            loopLength_, stretch_ );
            }
        }
        if( setAnchors_ && takeCut ) takeCut->setWarpAnchors( anchors_ );
        // NO publishColumnChange() here, deliberately: both branches above
        // already went through a PUBLISHING setter on the object the link
        // carries (`applyWindowAll` on the stack, `setWindowExact` on the
        // wrapper), and each of those emits the `durationChanged` the track's
        // slot needs. `select-take` needs the explicit call because it writes
        // no window at all.

        SResizeClipAction *inverse = new SResizeClipAction(
            clipPath_, oldStart, oldAnchor, oldDur, oldLoop, oldStretch,
            take_ );
        if( setAnchors_ ) inverse->setWarpAnchors( oldAnchors );
        return {true, inverse};
    }

    SClipWindow *win = SClipWindow::of( &link->getSObject() );
    if( !win ) {
        return {false, nullptr};   // only a windowed clip has a window to resize
    }
    // Warp anchors are audio-only (cut/CONTRACT invariant 4).
    SCut *cut = dynamic_cast<SCut*>( &win->asObject() );

    // Capture the pre-mutation window for the inverse, then apply the new one.
    offset_t oldStart  = link->getStartTime();
    Fraction oldAnchor = win->contentAnchorExact();
    length_t oldDur    = win->durationBlocking();   // edit path — never stale (P19)
    length_t oldLoop   = win->loopLength();
    Fraction oldStretch = win->stretchOrRate();

    std::vector<twWarpAnchor> oldAnchors =
        cut ? cut->getGrainParams().warpAnchors : std::vector<twWarpAnchor>();

    // PROPOSAL 41 D5: a rate != 1 on an event-exporting cut is REFUSED, not
    // approximated. POSITION_DOMAINS rule 7 — the tick/frame conversion for
    // a fragment's residual events already happened exactly once, inside its
    // own content's window(s); stretching the OUTER placement too would
    // convert a second time, in the frame domain, and the part would stop
    // following tempo (the Ardour <= 6 defect this whole model exists to
    // avoid). Checked here, at the EDIT surface, so the whole action is
    // refused loudly rather than silently degraded — never a Q_ASSERT (this
    // build compiles those out).
    if( cut && stretch_ != Fraction( 1 ) ) {
        twEventClipResolved residual = cut->getContent().resolveEventFeed( 0 );
        if( residual.seq && !residual.seq->empty() ) {
            TW_LOGW( "cut", "resize-clip: refusing stretch=%s on '%s' -- it "
                            "exports residual events (proposal 41 D5)",
                     stretch_.toString().c_str(), cut->getSName().toUtf8().constData() );
            return {false, nullptr};
        }
    }

    link->setStartTime( startTime_ );
    win->setWindowExact( srcStart_, duration_, loopLength_, stretch_ );
    if( setAnchors_ && cut ) cut->setWarpAnchors( anchors_ );

    SResizeClipAction *inverse = new SResizeClipAction(
        clipPath_, oldStart, oldAnchor, oldDur, oldLoop, oldStretch );
    if( setAnchors_ ) inverse->setWarpAnchors( oldAnchors );
    return {true, inverse};
}

void SResizeClipAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "clip", qualifiedToString( pathRoot_, clipPath_ ) );
    elem.setAttribute( "startTime", QString::fromStdString( Fraction(startTime_, 1).toString() ) );
    elem.setAttribute( "srcStart", QString::fromStdString( srcStart_.toString() ) );
    elem.setAttribute( "duration", QString::fromStdString( Fraction(duration_, 1).toString() ) );
    elem.setAttribute( "loopLength", QString::fromStdString( Fraction(loopLength_, 1).toString() ) );
    elem.setAttribute( "stretch", QString::fromStdString( stretch_.toString() ) );
    elem.setAttribute( "take", take_ );
    elem.setAttribute( "broadcast", broadcast_ ? 1 : 0 );
    if( setAnchors_ ) {
        QStringList toks;
        for( const twWarpAnchor &a : anchors_ )
            toks << QString( "%1:%2" ).arg( a.src ).arg( a.warped );
        elem.setAttribute( "warpAnchors", toks.join( "|" ) );
    }
}

bool SResizeClipAction::readXml( const QDomElement &elem, int /*version*/ )
{
    clipPath_    = parseInto( pathRoot_, elem.attribute( "clip" ) );
    startTime_   = (offset_t) parseFractionOrDouble( elem.attribute( "startTime", "0" ).toStdString() ).toDouble();
    duration_    = (length_t) parseFractionOrDouble( elem.attribute( "duration", "0" ).toStdString() ).toDouble();
    loopLength_  = (length_t) parseFractionOrDouble( elem.attribute( "loopLength", "0" ).toStdString() ).toDouble();
    stretch_     = parseFractionOrDouble( elem.attribute( "stretch", "1" ).toStdString() );
    QString anchorStr = elem.attribute( "srcStart" );
    if( !anchorStr.isEmpty() ) {
        srcStart_ = parseFractionOrDouble( anchorStr.toStdString() );
    } else {
        // Legacy scripts/actions carry a warped-domain startOffset; migrate
        // by exact division through the (already parsed) stretch.
        Fraction warped = parseFractionOrDouble(
            elem.attribute( "startOffset", "0" ).toStdString() );
        srcStart_ = stretch_ > Fraction(0) ? warped / stretch_ : warped;
    }
    take_        = elem.attribute( "take", "-1" ).toInt();
    broadcast_   = elem.attribute( "broadcast", "1" ).toInt() != 0;
    // W1: attribute PRESENT (even empty) = replace the anchor list.
    if( elem.hasAttribute( "warpAnchors" ) ) {
        std::vector<twWarpAnchor> parsed;
        for( const QString &tok : elem.attribute( "warpAnchors" )
                 .split( "|", Qt::SkipEmptyParts ) ) {
            const QStringList kv = tok.split( ":" );
            if( kv.size() != 2 ) continue;
            bool okS = false, okW = false;
            const qint64 sv = kv[0].toLongLong( &okS );
            const qint64 wv = kv[1].toLongLong( &okW );
            if( okS && okW ) parsed.push_back( { (int64_t) sv, (int64_t) wv } );
        }
        setWarpAnchors( twWarpMap::sanitize( parsed ) );
    }
    return true;
}

static const bool s_reg_resizeclip = (
    SActionRegistry::instance().registerType(
        QStringLiteral("resize-clip"),
        []{ return new SResizeClipAction; }
    ), true
);
