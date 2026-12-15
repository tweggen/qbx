#include "app/eventui/seventeditorview.h"

#include <algorithm>

#include "app/eventui/seventtimeaxis.h"

#include "app/model/sclipwindow.h"
#include "app/model/slink.h"
#include "app/model/splacements.h"
#include "app/model/splayheadmap.h"
#include "app/model/sproject.h"
#include "app/objects/midi/smidicut.h"
#include "app/objects/midi/smidieventactions.h"
#include "app/shell/sapplication.h"

#include "tw/events/tweventclipset.h"
#include "tw/events/twtempomap.h"

SEventEditorView::SEventEditorView( QWidget *parent )
    : QWidget( parent )
{
    // THE PLAYHEAD'S REPAINT (QBX-433). globalLocatorMoved carries the DRAWN
    // position on every advance under playback and on every locate;
    // transportRunningChanged is the Play / Stop edge, which under the
    // QBX-424 hold and settle moves no drawn position at all but changes what
    // is lit and whether anything sounds.
    SApplication &app = SApplication::app();
    connect( &app, &SApplication::globalLocatorMoved, this,
             [this]( offset_t, offset_t ) { onPlayheadSignal(); } );
    connect( &app, &SApplication::transportRunningChanged, this,
             [this]( bool ) { onPlayheadSignal(); } );
}

SEventEditorView::~SEventEditorView() = default;

void SEventEditorView::setClip( const QString &root, const QList<int> &clipPath )
{
    if( root != clipRoot_ || clipPath != clipPath_ ) {
        // A different clip: the line's move count and its resting place
        // belong to the clip they were taken for.
        playheadMoves_ = 0;
        parkedFrame_   = 0;
        // ...and an audition belongs to the track the old clip was on
        // (QBX-434: switching the edited clip releases the keys).
        releaseAudition( "edited clip switched" );
    }
    clipRoot_ = root;
    clipPath_ = clipPath;
    refresh();
    onPlayheadSignal();
}

void SEventEditorView::submitForClip( SAction *a ) const
{
    if( !a ) return;
    a->setPathRoot( clipRoot_ );
    SApplication::app().submitAction( a );
}

void SEventEditorView::setTimeAxis( SEventTimeAxis *axis )
{
    if( axis_ == axis ) return;
    if( axis_ ) QObject::disconnect( axis_, nullptr, this, nullptr );
    axis_ = axis;
    if( axis_ )
        QObject::connect( axis_, &SEventTimeAxis::axisChanged,
                          this, QOverload<>::of( &QWidget::update ) );
    update();
}

void SEventEditorView::setGrid( const QString &grid )
{
    if( grid_ == grid ) return;
    grid_ = grid;
    update();
}

void SEventEditorView::refresh()
{
    update();
}

QString SEventEditorView::describe() const
{
    const Resolved r = resolve();
    QString out = QStringLiteral( "kind=%1|notes=%2|grid=%3|linked=%4|empty=%5"
                                 "|selection=%6" )
        .arg( kind() )
        .arg( noteCount() )
        .arg( grid_ )
        .arg( ( axis_ && axis_->linked() ) ? 1 : 0 )
        .arg( r.valid() ? 0 : 1 )
        .arg( selectionCount() );
    const QString extra = describeExtra();
    if( !extra.isEmpty() ) out += QStringLiteral( "|" ) + extra;
    return out;
}

// ---------------------------------------------------------------------------
// The playhead (QBX-433) and what it sounds (QBX-432)
// ---------------------------------------------------------------------------

SEventEditorView::Playhead SEventEditorView::playhead() const
{
    Playhead ph;
    SApplication &app = SApplication::app();
    ph.playing = app.isPlaying();
    // THE FUNCTION THE ARRANGER'S CURSOR READS (SMVActualView::localPlayhead):
    // the heard position, with the QBX-424 hold and settle inside it. Never
    // the raw locator, which leads what is heard by out + D while playing.
    ph.master = app.drawnPlayheadPos();

    // ...walked into the clip's ROOT the way the arrangement tab walks it
    // (SMVActualView::localPlayheadAt): the master is the identity.
    if( clipRoot_.isEmpty() ) {
        ph.frame    = ph.master;
        ph.sounding = true;
    } else {
        const splayhead::Position d =
            splayhead::derivedPos( app.getCurrentProject(), clipRoot_, ph.master );
        if( d.sounding ) {
            ph.frame     = d.pos;
            ph.sounding  = true;
            parkedFrame_ = d.pos;   // where it rests once the root goes quiet
        } else {
            ph.frame    = parkedFrame_;
            ph.sounding = false;
        }
    }

    offset_t s = 0, e = 0;
    if( !axis_ || !clipFrames( &s, &e ) ) return ph;   // nothing bound
    ph.valid   = true;
    ph.inClip  = ( ph.frame >= s && ph.frame < e );
    ph.x       = timeLeft() + axis_->xOfFrame( ph.frame );
    ph.visible = ( ph.x >= timeLeft() && ph.x < timeRight() );
    return ph;
}

QSet<int> SEventEditorView::soundingKeys( const Playhead &ph ) const
{
    QSet<int> out;
    if( !ph.valid || !ph.playing || !ph.sounding ) return out;
    const Resolved r = resolve();
    if( !r.valid() ) return out;

    // THE PLAYBACK WALK, not a second reading of the note table: one clip
    // entry keyed and resolved exactly as STrack::childAdded inserts an event
    // placement into the track's own twEventClipSet, collected over one frame.
    SLink *key = r.link;
    const offset_t start = key->hasStartTime() ? key->getStartTime() : 0;
    twEventClipSet set;
    set.insertClip( key, start, key->getSObject().getDurationBlocking(),
                    [key]( offset_t clipPos ) {
                        return key->getSObject().resolveEventClip( clipPos );
                    } );
    twEventBlock block;
    set.collect( ph.frame, 1, block );
    for( const twHeldNote &h : block.chase.notes )
        if( h.key >= 0 && h.key <= 127 ) out.insert( h.key );
    // Events at the frame itself, in the block's order (offs before ons): a
    // note ending exactly here has stopped, one starting here sounds.
    for( const twEvent &ev : block.events ) {
        if( ev.key < 0 || ev.key > 127 ) continue;
        if( ev.kind == twEventKind::NoteOn && ev.value > 0.0 ) out.insert( ev.key );
        else if( ev.kind == twEventKind::NoteOff
                 || ( ev.kind == twEventKind::NoteOn && ev.value <= 0.0 ) )
            out.remove( ev.key );
    }
    return out;
}

QString SEventEditorView::describePlayhead() const
{
    const Playhead ph = playhead();
    return QStringLiteral( "playing=%1|master=%2|frame=%3|x=%4|visible=%5|"
                           "sounding=%6|inClip=%7|bright=%8|moves=%9|" )
        .arg( ph.playing ? 1 : 0 )
        .arg( (qlonglong) ph.master )
        .arg( (qlonglong) ph.frame )
        .arg( ph.valid ? QString::number( ph.x ) : QStringLiteral( "-" ) )
        .arg( ph.visible ? 1 : 0 )
        .arg( ph.sounding ? 1 : 0 )
        .arg( ph.inClip ? 1 : 0 )
        .arg( ph.bright() ? 1 : 0 )
        .arg( playheadMoves_ );
}

void SEventEditorView::onPlayheadSignal()
{
    playheadChanged( playhead() );
}

void SEventEditorView::playheadChanged( const Playhead &ph )
{
    // Repaint the column the line was last drawn in and the one it moves to
    // (the arranger's 3 px columns, SMVActualView::globalLocatorMoved), never
    // the axis: the editor does not follow the playhead (QBX-433).
    const int newX = ( ph.valid && ph.visible ) ? ph.x : -1;
    if( newX == lastPlayheadX_ ) return;
    if( lastPlayheadX_ >= 0 ) update( lastPlayheadX_ - 1, 0, 3, height() );
    if( newX >= 0 )           update( newX - 1, 0, 3, height() );
    lastPlayheadX_ = newX;
    ++playheadMoves_;
}

// ---------------------------------------------------------------------------
// Resolution — path in, nothing cached out (rule 1)
// ---------------------------------------------------------------------------

SEventEditorView::Resolved SEventEditorView::resolve() const
{
    Resolved r;
    if( clipPath_.isEmpty() ) return r;

    SProject *project = SApplication::app().getCurrentProject();
    if( !project ) return r;
    // THE ROOT THE CLIP WAS BOUND IN (QBX-244), never the master by default:
    // index {0,0} exists in every root, so resolving an arrangement's path
    // against the master edits a DIFFERENT clip and succeeds.
    SObject *mixer = splacements::rootNamed( project, clipRoot_ );
    if( !mixer ) return r;

    SLink *link = splacements::placementAt( mixer, clipPath_ );
    if( !link ) return r;

    SObject *obj = &link->getSObject();
    // A take stack presents its ACTIVE lane through the generic take seam; a
    // stack is homogeneous by contentKind, so a MIDI stack yields a MIDI take
    // or nothing at all.
    if( SClipWindow *w = obj->windowTakeAt( -1 ) ) obj = &w->asObject();
    SMidiCut *cut = dynamic_cast<SMidiCut *>( obj );
    if( !cut ) return r;

    r.project = project;
    r.link    = link;
    r.cut     = cut;
    r.seq     = cut->sequence();
    return r;
}

bool SEventEditorView::clipFrames( offset_t *start, offset_t *end ) const
{
    const Resolved r = resolve();
    if( !r.valid() ) return false;
    // The PLACEMENT's object, not the take: a take column's own extent is
    // what the arranger draws, and the window shows that whole extent.
    const offset_t s = r.link->hasStartTime() ? r.link->getStartTime() : 0;
    const length_t d = r.link->getSObject().getDuration();
    if( start ) *start = s;
    if( end )   *end   = s + ( d > 0 ? (offset_t) d : 0 );
    return true;
}

// ---------------------------------------------------------------------------
// Ticks <-> frames <-> pixels (rule 3)
// ---------------------------------------------------------------------------

offset_t SEventEditorView::frameOfTick( const Resolved &r, qint64 tick ) const
{
    if( !r.valid() ) return 0;
    // The SAME expression SMidiCut::rebuild_nolock derives a note's frame
    // position with: (tick - anchor) * rate * framesPerTick, floored once.
    const twTempoMap &map = r.project->tempoMap();
    const Fraction framesPerTick =
        map.ticksToFrames( TickLen( (int64_t) 1 ), r.project->getSRate() );
    const Fraction rel = ( Fraction( (int64_t) tick ) - r.cut->getSrcStartTicks() )
                         * r.cut->getRateExact() * framesPerTick;
    const offset_t start = r.link->hasStartTime() ? r.link->getStartTime() : 0;
    return start + (offset_t) rel.floorToInt();
}

qint64 SEventEditorView::tickOfFrame( const Resolved &r, offset_t frame ) const
{
    if( !r.valid() ) return 0;
    const offset_t start = r.link->hasStartTime() ? r.link->getStartTime() : 0;
    const Fraction rel( (int64_t) ( frame - start ) );
    // The window's own inverse, so a round trip through the two lands where
    // resize-clip's slip arithmetic would put it.
    return (qint64) r.cut->timelineToSourceExact( rel ).floorToInt();
}

int SEventEditorView::xOfTick( const Resolved &r, qint64 tick ) const
{
    if( !axis_ ) return 0;
    return axis_->xOfFrame( frameOfTick( r, tick ) );
}

qint64 SEventEditorView::tickOfX( const Resolved &r, int x ) const
{
    if( !axis_ ) return 0;
    return tickOfFrame( r, axis_->frameOfX( x ) );
}

qint64 SEventEditorView::gridTicks( const Resolved &r ) const
{
    const int ppq = r.seq ? r.seq->ppq() : SMidiSequence::DEFAULT_PPQ;
    // The verb's own parser, so the editor's grid and `quantize-notes grid=`
    // can never disagree about what "1/8t" means.
    return SQuantizeNotesAction::gridTicks( grid_, ppq );
}

qint64 SEventEditorView::snapTick( const Resolved &r, qint64 tick ) const
{
    const qint64 g = gridTicks( r );
    if( g <= 0 ) return tick;
    if( tick < 0 ) tick = 0;
    return ( ( tick + g / 2 ) / g ) * g;
}

std::vector<SEvent> SEventEditorView::notesOf( const Resolved &r ) const
{
    std::vector<SEvent> out;
    if( !r.seq ) return out;
    for( const SEvent &e : r.seq->events() )
        if( e.kind == twEventKind::NoteOn ) out.push_back( e );
    std::sort( out.begin(), out.end() );
    return out;
}

void SEventEditorView::commitNotes( const Resolved &r,
                                    const std::vector<SEvent> &notes,
                                    quint64 gesture )
{
    if( !r.valid() ) return;
    // ONE action per gesture (rule 2). set-notes is absolute: the previous note
    // state IS the inverse, so undo is exact and the CCs underneath survive.
    //
    // ...and ONE UNDO STEP per gesture, which rule 2 did not get on its own:
    // the action's merge key was the clip, so the undo stack folded every
    // gesture on a clip into one entry (QBX-203). A caller that commits once
    // passes no token and stands alone.
    submitForClip( new SSetNotesAction( clipPath_, notes, -1, true, gesture ) );
}

// ---------------------------------------------------------------------------
// The kind registry
// ---------------------------------------------------------------------------

SEventEditorRegistry &SEventEditorRegistry::instance()
{
    static SEventEditorRegistry reg;
    return reg;
}

void SEventEditorRegistry::registerKind( const QString &kind,
                                         const QString &label, Factory f )
{
    for( Entry &e : entries_ ) {
        if( e.kind == kind ) { e.label = label; e.factory = std::move( f ); return; }
    }
    entries_.push_back( Entry{ kind, label, std::move( f ) } );
}

QStringList SEventEditorRegistry::kinds() const
{
    QStringList out;
    for( const Entry &e : entries_ ) out << e.kind;
    return out;
}

QString SEventEditorRegistry::labelFor( const QString &kind ) const
{
    for( const Entry &e : entries_ ) if( e.kind == kind ) return e.label;
    return QString();
}

SEventEditorView *SEventEditorRegistry::create( const QString &kind,
                                                QWidget *parent ) const
{
    for( const Entry &e : entries_ )
        if( e.kind == kind && e.factory ) return e.factory( parent );
    return nullptr;
}
