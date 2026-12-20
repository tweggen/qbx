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
            // QBX-472: every member reveals the same way, decided once.
            if( reveal_ == Reveal::Unset )
                reveal_ = STakeStack::revealSilencePreferred() ? Reveal::Silence
                                                               : Reveal::Material;
            for( const QList<int> &p : targets ) {
                SResizeClipAction *member = new SResizeClipAction(
                    p, startTime_, srcStart_, duration_, loopLength_,
                    stretch_, t, false );
                member->setReveal( reveal_ );
                composite.append( member );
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
        // THE REFERENCE TAKE: the one `srcStart_` is the anchor OF. A named
        // take for a slip; otherwise the active take — and, for a column with
        // no active take, take 0, so a column edge move still has an anchor
        // to measure the edge by (QBX-466; before it, such a column moved its
        // link and left every take's material to slide with it).
        int t = ( take_ >= 0 ) ? take_ : column->activeTakeIndex();
        if( t < 0 && take_ < 0 && directStack ) t = 0;
        SClipWindow *takeWin = column->takeAt( t );  // may be null (no active take)
        const Fraction refAnchor = takeWin ? takeWin->contentAnchorExact()
                                           : Fraction( 0 );
        // A COLUMN EDGE MOVE (QBX-466): how far the column's window moves
        // over its own material, in column frames. The anchor delta is what
        // the edge moved by in the SOURCE domain, so a pure move of the clip
        // (start changed, anchor not) is 0 here — the takes ride along with
        // the link — and a trim/extend is the edge's own distance.
        //
        // In TIMELINE frames: an audio anchor is in source frames, so the
        // stretch converts it exactly; an event anchor is in TICKS, which this
        // module cannot convert back (objects/midi owns the tempo map's
        // window), and there the edge has moved exactly as far as the start
        // did — a gesture that moves the anchor of an event column without
        // moving its start (a whole-column slip) has no surface.
        const bool edgeMove = directStack && take_ < 0;
        const Fraction edgeDelta = srcStart_ - refAnchor;
        // QBX-472: silence or prior material in what the move reveals, the
        // user's choice READ HERE, at the edit, and pinned (see setReveal).
        if( edgeMove && reveal_ == Reveal::Unset )
            reveal_ = STakeStack::revealSilencePreferred() ? Reveal::Silence
                                                           : Reveal::Material;
        const bool revealSilence = edgeMove && reveal_ == Reveal::Silence;
        offset_t edgeShift = 0;
        if( edgeMove && edgeDelta != Fraction( 0 ) ) {
            if( column->contentKind() == SContentKind::Event )
                edgeShift = startTime_ - link->getStartTime();
            else
                edgeShift = (offset_t) ( edgeDelta
                    * ( stretch_ > Fraction( 0 ) ? stretch_ : Fraction( 1 ) ) )
                        .floorToInt();
        }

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
        if( directStack && !columnRestore_ ) {
            // The length the column will actually get: the model floors it at
            // one frame, and refusing against a different number than the
            // model will use is how a refusal and a clamp come to disagree
            // about the same edit.
            //
            // THE SAME EXTENT RULE THE MOVE APPLIES (QBX-466), so a LEFT trim
            // that passes a take's end is refused exactly as a right trim that
            // passes its start always was. A named-take slip moves no edge
            // (shift 0), which is the test this used to be.
            const length_t newDur = duration_ < 1 ? 1 : duration_;
            const STakeStack::ColumnGeometry g0 = column->columnGeometry();
            for( int i = 0; i < column->nTakes(); ++i ) {
                offset_t ns = 0, ne = 0;
                if( column->revealedExtent( g0, i, edgeShift, newDur,
                                            revealSilence, &ns, &ne ) )
                    continue;
                qWarning( "resize-clip: REFUSED — the new window %lld..%lld "
                          "(column frames) would leave take %d (extent "
                          "%lld..%lld) with no material. Trim the take or "
                          "remove it first (plan 53 A0b).",
                          (long long) edgeShift,
                          (long long) ( edgeShift + (offset_t) newDur ), i,
                          (long long) column->takeExtentStart( i ),
                          (long long) column->takeExtentEnd( i ) );
                return SApplyResult::refused(
                    QStringLiteral( "Can't shorten the clip that far: a take "
                                    "would be left with nothing to play. Trim "
                                    "or remove that take first." ) );
            }
        }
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
        Fraction oldAnchor = refAnchor;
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

        std::shared_ptr<STakeStack::ColumnGeometry> columnBefore;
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
        } else if( take_ >= 0 ) {
            // DIRECT, A NAMED TAKE: length / loop / stretch write through to
            // every take (the write-through CLAMPS extents, plan 53 §4.1), and
            // the anchor is that take's alone. This is the take-lane slip, and
            // moving the others would be the opposite of what it means.
            //
            // ITS OWN EXTENT LENGTH, NOT THE COLUMN'S (plan 53 §4.1 / A0b).
            // `applyWindowAll` has just clamped every take's extent correctly
            // under 1', so writing `duration_` here would undo that clamp for
            // the one take this edit names. A slip moves the ANCHOR; the
            // extent is not its business.
            column->applyWindowAll( duration_, loopLength_, stretch_ );
            if( takeWin )
                takeWin->setWindowExact( srcStart_, takeWin->durationBlocking(),
                                         loopLength_, stretch_ );
        } else {
            // DIRECT, NO TAKE NAMED — an edit to the COLUMN: a trim or an
            // extend of either edge, from the arranger's edge drag, the clip
            // properties panel or a script. QBX-466: EVERY LANE'S WINDOW
            // CHANGES IDENTICALLY AND NO LANE'S MATERIAL MOVES —
            // `STakeStack::moveColumnEdges`, the SAME function the live drag
            // writes every mouse move, so what the drag showed is what lands.
            //
            // What this branch did before: `applyWindowAll` (the right-edge
            // clamp, with no idea the LEFT edge had moved) and then every
            // take's anchor shifted by the active take's delta. For a column
            // of full-extent takes — every loop recording — that was already
            // the right answer; for a take that began LATER than the column
            // it slid that take's window along with the edge, and it left the
            // comp map's boundaries where they were in COLUMN frames, i.e.
            // moved every one of them on the timeline by the trim.
            //
            // THE INVERSE RESTORES EXACTLY (setColumnRestore): a trim clips
            // takes and collapses comp segments, which the opposite extend
            // cannot know to bring back.
            columnBefore = std::make_shared<STakeStack::ColumnGeometry>(
                column->columnGeometry() );
            if( columnRestore_ )
                column->restoreColumnGeometry( *columnRestore_ );
            else
                column->moveColumnEdges( *columnBefore, edgeShift, &edgeDelta,
                                         duration_, loopLength_, stretch_,
                                         revealSilence );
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
        if( columnBefore ) inverse->columnRestore_ = columnBefore;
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
    if( reveal_ == Reveal::Material ) elem.setAttribute( "reveal", "material" );
    if( reveal_ == Reveal::Silence )  elem.setAttribute( "reveal", "silence" );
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
    // QBX-472: absent = the user's preference at the first apply.
    const QString reveal = elem.attribute( "reveal" );
    if( reveal.isEmpty() )                    reveal_ = Reveal::Unset;
    else if( reveal == QLatin1String( "material" ) ) reveal_ = Reveal::Material;
    else if( reveal == QLatin1String( "silence" ) )  reveal_ = Reveal::Silence;
    else {
        qWarning( "resize-clip: reveal must be material or silence, not '%s'",
                  qPrintable( reveal ) );
        return false;
    }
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
