#include "app/eventui/spianorollview.h"

#include <algorithm>
#include <cmath>

#include <QAction>
#include <QApplication>
#include <QFocusEvent>
#include <QHideEvent>
#include <QKeyEvent>
#include <QTouchEvent>
#include <QKeySequence>
#include <QMouseEvent>
#include <QPainter>
#include <QResizeEvent>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QTimer>
#include <QWheelEvent>

#include "app/eventui/seventtimeaxis.h"

#include "app/model/slink.h"
#include "app/model/splacements.h"
#include "app/model/sproject.h"
#include "app/objects/midi/smidicut.h"
#include "app/objects/midi/smidieventactions.h"
#include "app/objects/track/strack.h"
#include "app/servicesui/soptions.h"
#include "app/shell/sapplication.h"
#include "app/shell/skeyaudition.h"
#include "app/shell/smidiinputheldkeys.h"
#include "app/shell/ssettings.h"

namespace {

// A black key in every octave, so the grid reads as a keyboard rather than as
// squared paper.
bool isBlackKey( int key )
{
    switch( ( ( key % 12 ) + 12 ) % 12 ) {
    case 1: case 3: case 6: case 8: case 10: return true;
    default: return false;
    }
}

// The same predicate SMVActualView::hasPrimaryMod uses (sstdmixerview.cpp) --
// duplicated rather than shared because the two views do not share a
// translation unit and eventui may not depend on timeline (CONTRACT). On
// macOS Qt::ControlModifier IS Command by default, so this one predicate
// drives the piano roll's zoom gestures with Cmd on macOS and Ctrl elsewhere.
bool hasPrimaryMod( Qt::KeyboardModifiers m ) { return m & Qt::ControlModifier; }

// The wheel response AT 100 % SENSITIVITY -- byte-for-byte the arranger's own
// constants (SMV_WHEEL_VSCROLL_STEP / _ZOOM_H_BASE / _ZOOM_V_BASE in
// sstdmixerview.cpp), so the piano roll's DEFAULT feel matches the arranger's
// exactly, gesture-for-gesture and notch-for-notch, as asked.
constexpr int    PR_WHEEL_VSCROLL_STEP = 600;
constexpr double PR_WHEEL_ZOOM_H_BASE  = 1.2;
constexpr double PR_WHEEL_ZOOM_V_BASE  = 1.5;

// The QAction a window's shortcut map would fire for `seq` while `focus` has
// the focus, or null (QBX-221). Qt's own matcher (QShortcutMap, private) is
// approximated with the rules that decide the cases this module meets: the
// action must be enabled, bound to a widget in the same window, and reachable
// from `focus` by its context. Visibility is deliberately NOT tested -- a
// headless run never shows the main window, and a shown one would pass.
QAction *shortcutThatWouldWin( QWidget *focus, const QKeySequence &seq )
{
    QWidget *win = focus->window();
    for( QAction *a : win->findChildren<QAction *>() ) {
        if( !a->isEnabled() || !a->shortcuts().contains( seq ) ) continue;
        for( QObject *o : a->associatedObjects() ) {
            QWidget *w = qobject_cast<QWidget *>( o );
            if( !w || w->window() != win || !w->isEnabled() ) continue;
            switch( a->shortcutContext() ) {
            case Qt::WidgetShortcut:
                if( w == focus ) return a;
                break;
            case Qt::WidgetWithChildrenShortcut:
                if( w == focus || w->isAncestorOf( focus ) ) return a;
                break;
            default:   // WindowShortcut, ApplicationShortcut
                return a;
            }
        }
    }
    return nullptr;
}

// Two ranges, on purpose (QBX-342). A note VELOCITY runs 1..127: a velocity
// of 0 is a note-off in MIDI 1.0, and Nassau never stores one meaning "play"
// (QBX-337). A CONTROLLER value runs 0..127: CC 0 is sustain off, a mod wheel
// at rest, CC7 silence - the bottom of the range, not a hole in it. The CC
// lane used to share clampVel(), so 0 could not be drawn.
double clampVel( double v )
{
    return v < 1.0 ? 1.0 : ( v > 127.0 ? 127.0 : v );
}

double clampCc( double v )
{
    return v < 0.0 ? 0.0 : ( v > 127.0 ? 127.0 : v );
}

// THE TWO LIT-KEY SHADES (QBX-432). Fixed, like the rest of this view's
// palette, and chosen against it: both read against a WHITE key (225) and a
// BLACK key (25) by hue as well as by level, they differ from each other in
// hue (amber vs blue) so the kinds cannot be confused, and a key label drawn
// on either in LIT_TEXT keeps a contrast above 7:1 (WCAG AAA; amber ~9.6:1,
// blue ~7.4:1). The grid row of a lit key gets the same shade at ROW_ALPHA,
// low enough that the notes on it keep their own colours.
const QColor LIT_INPUT( 255, 170, 40 );      // held on the track's input
const QColor LIT_PLAYBACK( 60, 170, 255 );   // sounded by the clip, heard now
const QColor LIT_TEXT( 20, 20, 25 );
constexpr int ROW_ALPHA = 48;

// The playhead line: the arranger's cursor colours (SMVActualView::
// paintEvent), bright when the edited clip is under it in a root that is
// heard, dimmed otherwise.
const QColor PLAYHEAD_BRIGHT( 30, 200, 30 );
const QColor PLAYHEAD_DIM( 60, 110, 60 );

QString keyList( const QSet<int> &keys )
{
    if( keys.isEmpty() ) return QStringLiteral( "-" );
    QList<int> v = keys.values();
    std::sort( v.begin(), v.end() );
    QStringList out;
    for( int k : v ) out << QString::number( k );
    return out.join( QLatin1Char( ';' ) );
}

bool sameNotes( const std::vector<SEvent> &a, const std::vector<SEvent> &b )
{
    if( a.size() != b.size() ) return false;
    for( size_t i = 0; i < a.size(); ++i ) {
        if( a[ i ].t != b[ i ].t || a[ i ].dur != b[ i ].dur
            || a[ i ].key != b[ i ].key || a[ i ].channel != b[ i ].channel
            || a[ i ].value != b[ i ].value ) return false;
    }
    return true;
}

}  // namespace

SPianoRollView::SPianoRollView( QWidget *parent )
    : SEventEditorView( parent )
{
    setFocusPolicy( Qt::StrongFocus );
    setMinimumHeight( 120 );

    // The note grid's vertical scroll: the full 0-127 MIDI pitch range is
    // rarely visible at once at a 6 px row height, so it has to be reachable
    // by scrolling rather than only by refresh()'s auto-centre-on-the-notes
    // (that still runs first and picks a sensible default, same as before).
    keyScroll_ = new QScrollBar( Qt::Vertical, this );

    // Auto-scroll (QBX-216): while a drag sits past an edge of the grid, the
    // visible area follows it. The timer is the real-time driver; every step
    // is autoScrollStep(), which the test seam calls directly.
    autoScroll_ = new QTimer( this );
    autoScroll_->setInterval( 30 );
    connect( autoScroll_, &QTimer::timeout, this,
             [this]() { autoScrollStep(); } );
    connect( keyScroll_, &QScrollBar::valueChanged, this, [this]( int v ) {
        // Value 0 (the scrollbar's own top) shows the HIGHEST keys, so this
        // is an inversion rather than a direct assignment - see
        // layoutKeyScroll() for the matching forward mapping.
        topKey_ = 127 - v;
        update();
    } );
    layoutKeyScroll();

    // Mouse-wheel navigation config: cache now, refresh whenever the user
    // changes it in Options (own SOpt namespace -- see the header comment
    // and main/servicesui's Event Editor page).
    loadWheelConfig();
    connect( &SSettings::instance(), &SSettings::changed,
             this, [this]( const QString & ) { loadWheelConfig(); } );

    // LIT KEYS, the INPUT half (QBX-432): a private tap of the edited track's
    // MIDI input. Re-pointed on every refresh (a set-track-input is an action,
    // so it ends in one) and whenever the live set or the port list may have
    // moved.
    heldInput_ = new SMidiInputHeldKeys( this );
    connect( heldInput_, &SMidiInputHeldKeys::changed,
             this, QOverload<>::of( &QWidget::update ) );
    SApplication &app = SApplication::app();
    connect( &app, &SApplication::liveLanesMayHaveChanged,
             this, [this]() { syncInputSource(); } );
    connect( &app, &SApplication::midiInputPortsChanged,
             this, [this]() { syncInputSource(); } );

    // THE KEYBOARD AUDITION (QBX-434): each touch point is a pointer of its
    // own, so the key column takes touch. A touch that does not start there
    // is left to Qt's mouse synthesis (event() ignores its TouchBegin).
    setAttribute( Qt::WA_AcceptTouchEvents );
    // A key the audition let go of by itself (the track left the project, a
    // document boundary) goes dark here too.
    if( SKeyAudition *a = app.keyAudition() ) {
        connect( a, &SKeyAudition::keyReleased, this,
                 [this]( const void *owner, int key ) {
                     if( owner != this ) return;
                     for( auto it = auditionKeys_.begin(); it != auditionKeys_.end(); ) {
                         if( it.value() == key ) it = auditionKeys_.erase( it );
                         else ++it;
                     }
                     unmarkIfFree( key );
                 } );
    }
}

SPianoRollView::~SPianoRollView()
{
    releaseAudition( "piano roll destroyed" );
}

// ---------------------------------------------------------------------------
// Geometry
// ---------------------------------------------------------------------------

int SPianoRollView::timeRight() const
{
    // The vertical key scroll bar sits over the grid's right edge.
    return width() - ( keyScroll_ ? keyScroll_->sizeHint().width() : 0 );
}

bool SPianoRollView::isAutoScrollDrag() const
{
    // The gestures that are ABOUT a position: a note or a marquee that should
    // be able to reach what is not on screen yet. A velocity or CC drag is
    // about a value, so it never scrolls.
    return drag_.kind == DragKind::Move || drag_.kind == DragKind::Copy
        || drag_.kind == DragKind::Resize || drag_.kind == DragKind::Marquee;
}

void SPianoRollView::updateAutoScroll()
{
    const bool outside = isAutoScrollDrag()
        && ( drag_.cur.x() < timeLeft() || drag_.cur.x() >= timeRight()
             || ( drag_.kind != DragKind::Resize
                  && ( drag_.cur.y() < 0 || drag_.cur.y() >= gridHeight() ) ) );
    if( outside ) { if( !autoScroll_->isActive() ) autoScroll_->start(); }
    else          autoScroll_->stop();
}

bool SPianoRollView::autoScrollStep()
{
    if( !axis_ || !isAutoScrollDrag() ) return false;

    // Faster the further past the edge the pointer is, within bounds that
    // keep a slight overshoot controllable.
    auto stepFor = []( int overshoot ) {
        return std::max( 4, std::min( 80, overshoot / 2 ) );
    };
    bool moved = false;

    int dx = 0;
    if( drag_.cur.x() >= timeRight() )
        dx = stepFor( drag_.cur.x() - timeRight() + 1 );
    else if( drag_.cur.x() < timeLeft() )
        dx = -stepFor( timeLeft() - drag_.cur.x() );
    if( dx != 0 ) {
        const int before = axis_->leftPixels();
        axis_->setLeftPixels( before + dx );   // clamps at 0
        const int applied = axis_->leftPixels() - before;
        if( applied != 0 ) {
            // The press point is in WIDGET pixels; the content under it moved
            // left by `applied`, so it does too. Without this a marquee would
            // stretch from the wrong place and a move would jump by the scroll.
            drag_.press.rx() -= applied;
            moved = true;
        }
    }

    // Pitch, for every gesture except a resize (which only changes length).
    if( drag_.kind != DragKind::Resize && keyScroll_ ) {
        int dv = 0;   // scroll bar value 0 = the HIGHEST keys
        if( drag_.cur.y() < 0 )                  dv = -1;
        else if( drag_.cur.y() >= gridHeight() ) dv = 1;
        if( dv != 0 ) {
            const int beforeTop = topKey_;
            keyScroll_->setValue( keyScroll_->value() + dv );
            const int rows = topKey_ - beforeTop;
            if( rows != 0 ) {
                drag_.press.ry() += rows * keyHeight_;
                moved = true;
            }
        }
    }

    if( moved ) update();
    return moved;
}

int SPianoRollView::gridHeight() const
{
    const int h = height() - VEL_H - ccLanes_.size() * CC_H;
    return h < 40 ? 40 : h;
}

SPianoRollView::Band SPianoRollView::bandAt( int y, int *ccLaneOut ) const
{
    if( ccLaneOut ) *ccLaneOut = -1;
    if( y < 0 ) return Band::None;
    if( y < velTop() ) return Band::Grid;
    if( y < velTop() + VEL_H ) return Band::Velocity;
    const int rel = y - ( velTop() + VEL_H );
    const int lane = rel / CC_H;
    if( lane >= 0 && lane < ccLanes_.size() ) {
        if( ccLaneOut ) *ccLaneOut = lane;
        return Band::Cc;
    }
    return Band::None;
}

int SPianoRollView::yOfKey( int key ) const
{
    return ( topKey_ - key ) * keyHeight_;
}

int SPianoRollView::keyOfY( int y ) const
{
    // Floor division: a y inside a row belongs to that row; above the top of
    // the grid belongs to a higher key.
    const int row = ( y >= 0 ) ? ( y / keyHeight_ )
                               : ( -( ( -y + keyHeight_ - 1 ) / keyHeight_ ) );
    int k = topKey_ - row;
    if( k < 0 ) k = 0;
    if( k > 127 ) k = 127;
    return k;
}

void SPianoRollView::layoutKeyScroll()
{
    if( !keyScroll_ ) return;

    const int gh = gridHeight();
    const int scrollW = keyScroll_->sizeHint().width();
    keyScroll_->setGeometry( width() - scrollW, 0, scrollW, gh );

    const int rows = std::max( 1, gh / keyHeight_ );
    // Value 0 = topKey_ 127 (the highest keys, at the scrollbar's own top);
    // value maxV = topKey_ rows-1 (key 0 sits in the bottom row) - the whole
    // 0..127 range is reachable by construction, whatever gridHeight() is.
    const int maxV = std::max( 0, 128 - rows );
    const QSignalBlocker block( keyScroll_ );   // this is a SYNC, not a gesture
    keyScroll_->setRange( 0, maxV );
    keyScroll_->setPageStep( rows );
    keyScroll_->setValue( std::max( 0, std::min( maxV, 127 - topKey_ ) ) );
}

QString SPianoRollView::NoteId::str() const
{
    return QStringLiteral( "%1:%2:%3" ).arg( tick ).arg( key ).arg( channel );
}

QString SPianoRollView::idStr( const SEvent &e )
{
    return QStringLiteral( "%1:%2:%3" ).arg( e.t ).arg( e.key ).arg( e.channel );
}

QRect SPianoRollView::noteRect( const Resolved &r, const SEvent &e ) const
{
    const int x0 = xOfTick( r, e.t ) + KEYS_W;
    const int x1 = xOfTick( r, e.t + ( e.dur > 0 ? e.dur : 1 ) ) + KEYS_W;
    const int y  = yOfKey( e.key );
    int w = x1 - x0;
    if( w < 2 ) w = 2;
    return QRect( x0, y, w, keyHeight_ );
}

int SPianoRollView::noteAt( const Resolved &r, const std::vector<SEvent> &notes,
                            const QPoint &pos, bool *onEndEdge ) const
{
    if( onEndEdge ) *onEndEdge = false;
    for( int i = (int) notes.size() - 1; i >= 0; --i ) {
        const QRect nr = noteRect( r, notes[ (size_t) i ] );
        if( !nr.contains( pos ) ) continue;
        if( onEndEdge ) *onEndEdge = ( pos.x() >= nr.right() - EDGE_PX );
        return i;
    }
    return -1;
}

// ---------------------------------------------------------------------------
// Refresh
// ---------------------------------------------------------------------------

void SPianoRollView::refresh()
{
    const Resolved r = resolve();
    const std::vector<SEvent> notes = notesOf( r );
    noteCount_ = (int) notes.size();

    // Prune a selection whose notes are gone (an undo, another editor, a
    // reload). Ids are ADDRESSES, not pointers, so this is the whole cleanup.
    QSet<QString> live;
    for( const SEvent &e : notes ) live.insert( idStr( e ) );
    selected_.intersect( live );

    // Centre the key range on what the clip actually holds, so a freshly bound
    // view - and a headless assertion, which never scrolls - shows the notes.
    if( !notes.empty() ) {
        int lo = 127, hi = 0;
        for( const SEvent &e : notes ) {
            lo = std::min( lo, e.key );
            hi = std::max( hi, e.key );
        }
        const int rows = std::max( 1, gridHeight() / keyHeight_ );
        if( hi > topKey_ || lo <= topKey_ - rows ) {
            int want = hi + 2;
            if( want > 127 ) want = 127;
            if( want < rows - 1 ) want = rows - 1;
            topKey_ = want;
        }
    }
    layoutKeyScroll();
    syncInputSource();
    update();
}

// ---------------------------------------------------------------------------
// Lit keys (QBX-432)
// ---------------------------------------------------------------------------

STrack *SPianoRollView::editedTrack() const
{
    // The EDITED TRACK: the lane that holds the bound placement, resolved
    // from the path on every call (inv. 1) -- never a cached pointer.
    const Resolved r = resolve();
    if( !r.valid() || clipPath_.size() < 1 ) return nullptr;
    QList<int> lanePath = clipPath_;
    lanePath.removeLast();
    SObject *root = splacements::rootNamed( r.project, clipRoot_ );
    SObject *holder = root ? splacements::containerAt( root, lanePath ) : nullptr;
    return dynamic_cast<STrack *>( holder );
}

void SPianoRollView::syncInputSource()
{
    if( !heldInput_ ) return;
    QString port;
    int channel = -1;
    if( STrack *tr = editedTrack() ) {
        if( tr->hasMidiTrackInput() ) {
            port    = tr->trackInputMidiPort();
            channel = tr->trackInputMidiChannel();
        }
    }
    heldInput_->setSource( port, channel );
}

SPianoRollView::LitKeys SPianoRollView::litKeys() const
{
    LitKeys lit;
    if( heldInput_ ) lit.input = heldInput_->held();
    // The PLAYBACK half at the line's own frame: playhead() is the one
    // function the playhead line is drawn from (QBX-433).
    lit.playback = soundingKeys( playhead() );
    return lit;
}

QString SPianoRollView::describeKeys() const
{
    const LitKeys lit = litKeys();
    const QString port = heldInput_ ? heldInput_->port() : QString();
    const int ch = heldInput_ ? heldInput_->channel() : -1;
    // `shown` is what the view's own playhead handler last repainted the
    // playback shade for (playheadChanged): the wiring, not the function.
    return QStringLiteral( "input=%1|playback=%2|port=%3|channel=%4|tap=%5|"
                           "shown=%6|" )
        .arg( keyList( lit.input ), keyList( lit.playback ), port,
              ch < 0 ? QStringLiteral( "any" ) : QString::number( ch ) )
        .arg( ( heldInput_ && heldInput_->tapped() ) ? 1 : 0 )
        .arg( keyList( lastPlaybackLit_ ) );
}

int SPianoRollView::pollInputKeys()
{
    syncInputSource();
    return heldInput_ ? heldInput_->poll() : 0;
}

void SPianoRollView::markAuditionKey( int key, bool down )
{
    if( heldInput_ ) heldInput_->holdLocal( key, down );
}

// ---------------------------------------------------------------------------
// The keyboard audition (QBX-434, CONTRACT inv. 24)
// ---------------------------------------------------------------------------

void SPianoRollView::auditionPress( int pointer, int key )
{
    key = std::max( 0, std::min( 127, key ) );
    const auto it = auditionKeys_.constFind( pointer );
    if( it != auditionKeys_.constEnd() && it.value() == key ) return;
    // One key per pointer: SKeyAudition::press releases this pointer's old
    // key before it sounds the new one (a glissando), and its mark goes.
    const int old = ( it != auditionKeys_.constEnd() ) ? it.value() : -1;
    auditionKeys_[pointer] = key;
    if( old >= 0 ) unmarkIfFree( old );
    markAuditionKey( key, true );   // lit whether or not anything sounds
    if( SKeyAudition *a = SApplication::app().keyAudition() )
        a->press( this, pointer, editedTrack(), key, drawChannel() );
    update();
}

void SPianoRollView::auditionRelease( int pointer )
{
    const auto it = auditionKeys_.find( pointer );
    if( it == auditionKeys_.end() ) return;
    const int key = it.value();
    auditionKeys_.erase( it );
    if( SKeyAudition *a = SApplication::app().keyAudition() )
        a->release( this, pointer );
    unmarkIfFree( key );
    update();
}

void SPianoRollView::unmarkIfFree( int key )
{
    for( int k : auditionKeys_ )
        if( k == key ) return;   // another pointer still holds it
    markAuditionKey( key, false );
}

void SPianoRollView::releaseAudition( const char *why )
{
    if( SKeyAudition *a = SApplication::app().keyAudition() )
        a->releaseAll( this, why );
    const QList<int> keys = auditionKeys_.values();
    auditionKeys_.clear();
    for( int k : keys ) markAuditionKey( k, false );
    if( !keys.isEmpty() ) update();
}

bool SPianoRollView::auditionTouch( int id, int state, const QPoint &pos )
{
    const auto st = (QEventPoint::State) state;
    const bool held = auditionKeys_.contains( id );
    if( st == QEventPoint::State::Pressed ) {
        if( pos.x() >= KEYS_W || bandAt( pos.y() ) != Band::Grid ) return false;
        if( !resolve().valid() ) return false;
        auditionPress( id, keyOfY( pos.y() ) );
        return true;
    }
    if( !held ) return false;
    if( st == QEventPoint::State::Released ) {
        auditionRelease( id );
        return true;
    }
    // Moved or stationary: the finger slides along the column.
    const int y = std::max( 0, std::min( gridHeight() - 1, pos.y() ) );
    auditionPress( id, keyOfY( y ) );
    return true;
}

bool SPianoRollView::tkAuditionKey( const QString &phase, int key, int pointer,
                                    QString *why )
{
    auto refuse = [why]( const QString &m ) { if( why ) *why = m; return false; };
    if( !resolve().valid() ) return refuse( QStringLiteral( "no clip bound" ) );
    if( phase == QLatin1String( "focus-out" ) ) {
        QFocusEvent fo( QEvent::FocusOut, Qt::OtherFocusReason );
        QCoreApplication::sendEvent( this, &fo );
        return true;
    }
    // A headless run never shows the dock; give the view a size that holds
    // the key's row, as tkDragNote does (inv. 11).
    if( width() < KEYS_W + 200 || height() < 400 ) resize( std::max( width(), KEYS_W + 600 ),
                                                           std::max( height(), 400 ) );
    // Scroll so the key's row is on the grid, as a user would.
    const int rows = std::max( 1, gridHeight() / keyHeight_ );
    if( key > topKey_ || key <= topKey_ - rows ) {
        topKey_ = std::max( rows - 1, std::min( 127, key + rows / 2 ) );
        layoutKeyScroll();
    }
    const int y = yOfKey( key ) + keyHeight_ / 2;
    if( y < 0 || y >= gridHeight() ) return refuse( QStringLiteral( "the key's row is off the grid" ) );
    const QPoint pos( KEYS_W / 2, y );
    const bool mouse = pointer < 0;
    if( phase == QLatin1String( "press" ) ) {
        if( !mouse ) return auditionTouch( pointer, (int) QEventPoint::State::Pressed, pos )
                         || refuse( QStringLiteral( "the touch did not land on the keys" ) );
        QMouseEvent ev( QEvent::MouseButtonPress, QPointF( pos ), mapToGlobal( QPointF( pos ) ),
                        Qt::LeftButton, Qt::LeftButton, Qt::NoModifier );
        QCoreApplication::sendEvent( this, &ev );
        return true;
    }
    if( !auditionKeys_.contains( mouse ? SKeyAudition::kMousePointer : pointer ) )
        return refuse( QStringLiteral( "that pointer holds no key" ) );
    if( phase == QLatin1String( "move" ) ) {
        if( !mouse ) return auditionTouch( pointer, (int) QEventPoint::State::Updated, pos );
        QMouseEvent ev( QEvent::MouseMove, QPointF( pos ), mapToGlobal( QPointF( pos ) ),
                        Qt::NoButton, Qt::LeftButton, Qt::NoModifier );
        QCoreApplication::sendEvent( this, &ev );
        return true;
    }
    if( phase == QLatin1String( "release" ) ) {
        if( !mouse ) return auditionTouch( pointer, (int) QEventPoint::State::Released, pos );
        QMouseEvent ev( QEvent::MouseButtonRelease, QPointF( pos ), mapToGlobal( QPointF( pos ) ),
                        Qt::LeftButton, Qt::NoButton, Qt::NoModifier );
        QCoreApplication::sendEvent( this, &ev );
        return true;
    }
    return refuse( QStringLiteral( "unknown phase %1" ).arg( phase ) );
}

QString SPianoRollView::describeAudition() const
{
    QStringList out;
    for( auto it = auditionKeys_.constBegin(); it != auditionKeys_.constEnd(); ++it )
        out << QStringLiteral( "%1:%2" ).arg( it.key() ).arg( it.value() );
    return out.isEmpty() ? QStringLiteral( "-" ) : out.join( ';' );
}

void SPianoRollView::focusOutEvent( QFocusEvent *ev )
{
    // EVERY EXIT RELEASES (inv. 12's rule, inv. 24): a key held while the
    // focus leaves would otherwise sound until the next press.
    releaseAudition( "focus-out" );
    SEventEditorView::focusOutEvent( ev );
}

void SPianoRollView::hideEvent( QHideEvent *ev )
{
    releaseAudition( "piano roll hidden" );
    SEventEditorView::hideEvent( ev );
}

void SPianoRollView::playheadChanged( const Playhead &ph )
{
    SEventEditorView::playheadChanged( ph );
    // The PLAYBACK shade follows the line: a note's start or end crossed
    // repaints the key column and the tinted rows.
    QSet<int> now = soundingKeys( ph );
    if( now != lastPlaybackLit_ ) {
        lastPlaybackLit_ = std::move( now );
        update();
    }
}

QString SPianoRollView::describeExtra() const
{
    // botKey is the LOWEST key currently visible in the grid - together with
    // topKey_ it is what a case checks the full 0-127 range against after
    // scrolling to either end (tkScrollKeys).
    const int rows = std::max( 1, gridHeight() / keyHeight_ );
    const int botKey = std::max( 0, topKey_ - ( rows - 1 ) );
    // There is no tool= field any more: the editor has no modes (QBX-221).
    return QStringLiteral( "topKey=%1|keyH=%2|ccLanes=%3|botKey=%4" )
        .arg( topKey_ ).arg( keyHeight_ )
        .arg( ccLanes_.size() ).arg( botKey );
}

void SPianoRollView::addCcLane( int controller )
{
    if( controller < 0 || controller > 127 ) return;
    if( ccLanes_.contains( controller ) ) return;
    ccLanes_.append( controller );
    layoutKeyScroll();
    update();
}

void SPianoRollView::removeCcLane( int controller )
{
    ccLanes_.removeAll( controller );
    layoutKeyScroll();
    update();
}

// ---------------------------------------------------------------------------
// Painting
// ---------------------------------------------------------------------------

void SPianoRollView::paintEvent( QPaintEvent * )
{
    QPainter p( this );
    const QRect all = rect();
    p.fillRect( all, QColor( 40, 42, 46 ) );

    const Resolved r = resolve();
    const int gh = gridHeight();
    // THE SAME TWO FUNCTIONS the seams read (inv. 22, 23).
    const Playhead ph = playhead();
    const LitKeys lit = litKeys();

    // --- key rows + the painted keyboard ---------------------------------
    const int rows = gh / keyHeight_ + 1;
    for( int i = 0; i < rows; ++i ) {
        const int key = topKey_ - i;
        if( key < 0 ) break;
        const int y = i * keyHeight_;
        const QRect row( KEYS_W, y, all.width() - KEYS_W, keyHeight_ );
        p.fillRect( row, isBlackKey( key ) ? QColor( 34, 36, 40 )
                                           : QColor( 48, 50, 55 ) );
        const QRect keyRect( 0, y, KEYS_W, keyHeight_ );
        p.fillRect( keyRect, isBlackKey( key ) ? QColor( 25, 25, 28 )
                                               : QColor( 225, 225, 225 ) );
        // LIT (QBX-432): input and playback in their own shades; a key lit
        // both ways shows both, input on the left half.
        const bool litIn = lit.input.contains( key );
        const bool litPb = lit.playback.contains( key );
        if( litIn && litPb ) {
            p.fillRect( QRect( 0, y, KEYS_W / 2, keyHeight_ ), LIT_INPUT );
            p.fillRect( QRect( KEYS_W / 2, y, KEYS_W - KEYS_W / 2, keyHeight_ ),
                        LIT_PLAYBACK );
        } else if( litIn || litPb ) {
            p.fillRect( keyRect, litIn ? LIT_INPUT : LIT_PLAYBACK );
        }
        if( litIn || litPb ) {
            QColor tint = litIn ? LIT_INPUT : LIT_PLAYBACK;
            tint.setAlpha( ROW_ALPHA );
            p.fillRect( row, tint );
        }
        p.setPen( QColor( 30, 31, 34 ) );
        p.drawLine( 0, y, all.width(), y );
        if( key % 12 == 0 && keyHeight_ >= 8 ) {
            p.setPen( ( litIn || litPb ) ? LIT_TEXT : QColor( 90, 90, 90 ) );
            p.drawText( QRect( 2, y, KEYS_W - 4, keyHeight_ ),
                        Qt::AlignLeft | Qt::AlignVCenter,
                        QStringLiteral( "C%1" ).arg( key / 12 - 1 ) );
        }
    }

    // --- the grid, straight off the tempo map through the shared axis -----
    if( r.valid() && axis_ ) {
        const qint64 g = gridTicks( r );
        if( g > 0 ) {
            const qint64 firstTick = tickOfX( r, 0 );
            qint64 t = ( firstTick / g ) * g;
            if( t > firstTick ) t -= g;
            const qint64 beat = r.seq ? r.seq->ppq() : 960;
            for( int guard = 0; guard < 4096; ++guard, t += g ) {
                const int x = xOfTick( r, t ) + KEYS_W;
                if( x > all.width() ) break;
                if( x < KEYS_W ) continue;
                const bool onBeat = ( beat > 0 && ( t % beat ) == 0 );
                p.setPen( onBeat ? QColor( 84, 86, 92 ) : QColor( 58, 60, 65 ) );
                p.drawLine( x, 0, x, gh );
            }
        }
    }

    // --- notes (the DRAG PREVIEW, when one is live) -----------------------
    std::vector<SEvent> notes = notesOf( r );
    if( drag_.kind == DragKind::Move || drag_.kind == DragKind::Resize
        || drag_.kind == DragKind::Velocity || drag_.kind == DragKind::Copy )
        notes = previewNotes( r, notes );

    for( const SEvent &e : notes ) {
        QRect nr = noteRect( r, e );
        if( nr.bottom() < 0 || nr.top() > gh ) continue;
        nr = nr.intersected( QRect( KEYS_W, 0, all.width() - KEYS_W, gh ) );
        if( nr.isEmpty() ) continue;
        const bool sel = selected_.contains( idStr( e ) );
        const int shade = (int) ( 90.0 + 120.0 * clampVel( e.value ) / 127.0 );
        p.fillRect( nr, sel ? QColor( 250, 210, 90 )
                            : QColor( 70, shade, 220 ) );
        p.setPen( QColor( 20, 20, 25 ) );
        p.drawRect( nr.adjusted( 0, 0, -1, -1 ) );
    }

    // --- velocity lane ----------------------------------------------------
    const int vt = velTop();
    p.fillRect( QRect( 0, vt, all.width(), VEL_H ), QColor( 30, 32, 36 ) );
    p.setPen( QColor( 70, 72, 78 ) );
    p.drawLine( 0, vt, all.width(), vt );
    p.setPen( QColor( 150, 150, 150 ) );
    p.drawText( QRect( 2, vt, KEYS_W - 4, VEL_H ),
                Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral( "VEL" ) );
    for( const SEvent &e : notes ) {
        const int x = xOfTick( r, e.t ) + KEYS_W;
        if( x < KEYS_W || x > all.width() ) continue;
        const int h = (int) ( VEL_H * clampVel( e.value ) / 127.0 );
        const bool sel = selected_.contains( idStr( e ) );
        p.fillRect( QRect( x, vt + VEL_H - h, 3, h ),
                    sel ? QColor( 250, 210, 90 ) : QColor( 110, 170, 230 ) );
    }

    // --- CC lanes ---------------------------------------------------------
    std::vector<SEvent> events;
    if( r.seq ) events = r.seq->events();
    for( int lane = 0; lane < ccLanes_.size(); ++lane ) {
        const int top = ccTop( lane );
        const int cc = ccLanes_.at( lane );
        p.fillRect( QRect( 0, top, all.width(), CC_H ), QColor( 28, 30, 34 ) );
        p.setPen( QColor( 70, 72, 78 ) );
        p.drawLine( 0, top, all.width(), top );
        p.setPen( QColor( 150, 150, 150 ) );
        p.drawText( QRect( 2, top, KEYS_W - 4, CC_H ),
                    Qt::AlignLeft | Qt::AlignVCenter,
                    QStringLiteral( "CC%1" ).arg( cc ) );
        for( const SEvent &e : events ) {
            if( e.kind != twEventKind::ControlChange ) continue;
            if( (int) e.paramId != cc ) continue;
            const int x = xOfTick( r, e.t ) + KEYS_W;
            if( x < KEYS_W || x > all.width() ) continue;
            const int h = (int) ( CC_H * clampCc( e.value ) / 127.0 );
            p.fillRect( QRect( x, top + CC_H - h, 3, h ),
                        QColor( 120, 200, 140 ) );
        }
    }

    // --- the playhead (QBX-433): where the transport is HEARD -------------
    // Across every band, in the time span only; off it, nothing is drawn and
    // nothing scrolls (event-editor-playhead-line-no-follow).
    if( ph.valid && ph.visible ) {
        p.setPen( ph.bright() ? PLAYHEAD_BRIGHT : PLAYHEAD_DIM );
        p.drawLine( ph.x, 0, ph.x, all.height() - 1 );
    }

    // --- marquee ----------------------------------------------------------
    if( drag_.kind == DragKind::Marquee ) {
        const QRect m = QRect( drag_.press, drag_.cur ).normalized();
        p.setPen( QColor( 250, 210, 90 ) );
        p.drawRect( m );
    }
}

// ---------------------------------------------------------------------------
// Gestures - every one of them commits ONE action, on release
// ---------------------------------------------------------------------------

void SPianoRollView::mousePressEvent( QMouseEvent *ev )
{
    setFocus( Qt::MouseFocusReason );
    const QPoint pos = ev->position().toPoint();
    drag_ = Drag();
    drag_.press = pos;
    drag_.cur   = pos;

    const Resolved r = resolve();
    if( !r.valid() || !axis_ ) { ev->accept(); return; }
    if( pos.x() < KEYS_W ) {   // the keyboard column
        // QBX-434: the key column SOUNDS the key it was pressed on.
        if( ev->button() == Qt::LeftButton && bandAt( pos.y() ) == Band::Grid )
            auditionPress( SKeyAudition::kMousePointer, keyOfY( pos.y() ) );
        ev->accept();
        return;
    }

    int ccLane = -1;
    const Band band = bandAt( pos.y(), &ccLane );
    const std::vector<SEvent> notes = notesOf( r );

    if( band == Band::Grid ) {
        bool onEdge = false;
        const int idx = noteAt( r, notes, pos, &onEdge );

        // There are no tool modes (QBX-221): a press selects, moves or
        // resizes; a DOUBLE-click on empty grid creates a note
        // (mouseDoubleClickEvent) and Delete/Backspace removes the selection
        // (keyPressEvent).
        if( idx >= 0 ) {
            const SEvent &e = notes[ (size_t) idx ];
            const QString id = idStr( e );
            // AC-a2: Ctrl on a note BODY (not an edge — that stays a plain
            // resize) arms a COPY drag instead of toggling the selection
            // immediately. The toggle is deferred to commitDrag(), which
            // checks whether the pointer ever crossed Qt's own drag
            // threshold: a Ctrl press that never moves is still a plain
            // toggle, exactly as before this gesture existed (regression:
            // piano_roll_edits.qxa never itself presses Ctrl, but the plain
            // click path below must keep working unchanged for it).
            if( hasPrimaryMod( ev->modifiers() ) && !onEdge ) {
                drag_.kind = DragKind::Copy;
            } else {
                if( ev->modifiers() & Qt::ControlModifier ) {
                    if( selected_.contains( id ) ) selected_.remove( id );
                    else                           selected_.insert( id );
                } else if( !selected_.contains( id ) ) {
                    selectOnly( id );
                }
                drag_.kind = onEdge ? DragKind::Resize : DragKind::Move;
            }
            drag_.anchor    = id;
            drag_.pressTick = tickOfX( r, pos.x() - KEYS_W );
            drag_.pressKey  = keyOfY( pos.y() );
        } else {
            if( !( ev->modifiers() & Qt::ControlModifier ) ) selected_.clear();
            drag_.kind = DragKind::Marquee;
        }
        update();
        ev->accept();
        return;
    }

    if( band == Band::Velocity ) {
        // The bar under the pointer is the note whose START is nearest to x -
        // the same rule the bars are drawn by (one 3 px bar at the note start).
        int best = -1, bestDx = 1 << 30;
        for( int i = 0; i < (int) notes.size(); ++i ) {
            const int x = xOfTick( r, notes[ (size_t) i ].t ) + KEYS_W;
            const int dx = std::abs( x - pos.x() );
            if( dx < bestDx ) { bestDx = dx; best = i; }
        }
        if( best >= 0 && bestDx <= 8 ) {
            drag_.kind   = DragKind::Velocity;
            drag_.anchor = idStr( notes[ (size_t) best ] );
            drag_.value  = clampVel( 127.0 * ( velTop() + VEL_H - pos.y() )
                                     / (double) VEL_H );
            update();
        }
        ev->accept();
        return;
    }

    if( band == Band::Cc ) {
        drag_.kind   = DragKind::Cc;
        drag_.ccLane = ccLane;
        drag_.value  = clampCc( 127.0 * ( ccTop( ccLane ) + CC_H - pos.y() )
                                / (double) CC_H );
        ev->accept();
        return;
    }
    ev->accept();
}

void SPianoRollView::mouseDoubleClickEvent( QMouseEvent *ev )
{
    // A double-click on EMPTY note grid creates a note there (QBX-221), which
    // is what replaced the Draw tool. Qt delivers press, release, DOUBLE-
    // CLICK, release: the first press already ran as an ordinary press (an
    // empty spot clears the selection and arms a marquee, which its release
    // committed as nothing), so this handler sees a settled view.
    const QPoint pos = ev->position().toPoint();
    const Resolved r = resolve();
    if( ev->button() == Qt::LeftButton && r.valid() && axis_
        && pos.x() >= KEYS_W && bandAt( pos.y() ) == Band::Grid ) {
        const std::vector<SEvent> notes = notesOf( r );
        if( noteAt( r, notes, pos ) < 0 ) {
            drag_ = Drag();
            const qint64 g = gridTicks( r );
            const qint64 t = snapTick( r, tickOfX( r, pos.x() - KEYS_W ) );
            const qint64 d = drawDurTicks_ > 0 ? drawDurTicks_
                                               : ( g > 0 ? g : 240 );
            const int key = keyOfY( pos.y() );
            // The new note is the selection, so Delete straight after takes
            // it back out. Set BEFORE the submit, like commitDrag(): the
            // arrangementChanged refresh then finds it live and keeps it.
            SEvent made;
            made.t = std::max<qint64>( 0, t );
            made.key = key;
            made.channel = drawChannel();
            selectOnly( idStr( made ) );
            submitForClip(
                new SAddNoteAction( clipPath_, made.t, d, key, drawVelocity_,
                                    drawChannel(), 64.0, -1, true ) );
            update();
            ev->accept();
            return;
        }
    }
    // Anywhere else -- on a note, in a lane, on the keyboard column -- a
    // double-click is a second press, which is what QWidget's own default
    // does with it.
    mousePressEvent( ev );
}

void SPianoRollView::mouseMoveEvent( QMouseEvent *ev )
{
    // QBX-434: a GLISSANDO - the held key follows the pointer along the
    // column, one key at a time (the row under it, clamped to the grid).
    if( auditionKeys_.contains( SKeyAudition::kMousePointer ) ) {
        const int y = std::max( 0, std::min( gridHeight() - 1,
                                             (int) ev->position().y() ) );
        auditionPress( SKeyAudition::kMousePointer, keyOfY( y ) );
        ev->accept();
        return;
    }
    if( drag_.kind == DragKind::None ) { ev->ignore(); return; }
    drag_.cur = ev->position().toPoint();
    if( drag_.kind == DragKind::Velocity )
        drag_.value = clampVel( 127.0 * ( velTop() + VEL_H - drag_.cur.y() )
                                / (double) VEL_H );
    else if( drag_.kind == DragKind::Cc && drag_.ccLane >= 0 )
        drag_.value = clampCc( 127.0 * ( ccTop( drag_.ccLane ) + CC_H
                                         - drag_.cur.y() ) / (double) CC_H );
    updateAutoScroll();
    update();
    ev->accept();
}

void SPianoRollView::mouseReleaseEvent( QMouseEvent *ev )
{
    if( auditionKeys_.contains( SKeyAudition::kMousePointer ) ) {   // QBX-434
        auditionRelease( SKeyAudition::kMousePointer );
        ev->accept();
        return;
    }
    autoScroll_->stop();
    drag_.cur = ev->position().toPoint();
    if( drag_.kind == DragKind::Velocity )
        drag_.value = clampVel( 127.0 * ( velTop() + VEL_H - drag_.cur.y() )
                                / (double) VEL_H );
    else if( drag_.kind == DragKind::Cc && drag_.ccLane >= 0 )
        drag_.value = clampCc( 127.0 * ( ccTop( drag_.ccLane ) + CC_H
                                         - drag_.cur.y() ) / (double) CC_H );
    commitDrag();
    ev->accept();
}

std::vector<SEvent> SPianoRollView::previewNotes(
    const Resolved &r, const std::vector<SEvent> &notes,
    QSet<QString> *touchedIds ) const
{
    std::vector<SEvent> out = notes;
    if( !r.valid() ) return out;

    // Which notes the gesture moves: the SELECTION when the grabbed note is
    // part of it, the grabbed note alone otherwise. The house rule, the same
    // one a track-level gesture aimed into a selection follows (timeline
    // invariant 12).
    const bool wholeSelection = selected_.contains( drag_.anchor );

    // The ANCHOR's new position decides the delta for everyone, so a multi-note
    // drag keeps its internal spacing exactly.
    qint64 anchorTick = 0, anchorDur = 0;
    int anchorKey = -1;
    for( const SEvent &e : notes ) {
        if( idStr( e ) == drag_.anchor ) {
            anchorTick = e.t; anchorDur = e.dur; anchorKey = e.key; break;
        }
    }
    if( anchorKey < 0 ) return out;

    if( drag_.kind == DragKind::Move ) {
        const qint64 dRaw = tickOfX( r, drag_.cur.x() - KEYS_W )
                          - tickOfX( r, drag_.press.x() - KEYS_W );
        qint64 newTick = snapTick( r, anchorTick + dRaw );
        if( newTick < 0 ) newTick = 0;
        const qint64 dTick = newTick - anchorTick;
        const int dKey = keyOfY( drag_.cur.y() ) - keyOfY( drag_.press.y() );
        for( SEvent &e : out ) {
            if( !( wholeSelection ? selected_.contains( idStr( e ) )
                                  : idStr( e ) == drag_.anchor ) ) continue;
            e.t = std::max<qint64>( 0, e.t + dTick );
            e.key = std::min( 127, std::max( 0, e.key + dKey ) );
            if( touchedIds ) touchedIds->insert( idStr( e ) );
        }
    } else if( drag_.kind == DragKind::Resize ) {
        const qint64 minDur = std::max<qint64>( 1, gridTicks( r ) / 8 );
        const qint64 newEnd = snapTick( r, tickOfX( r, drag_.cur.x() - KEYS_W ) );
        qint64 newDur = newEnd - anchorTick;
        if( newDur < minDur ) newDur = minDur;
        const qint64 dDur = newDur - anchorDur;
        for( SEvent &e : out ) {
            if( !( wholeSelection ? selected_.contains( idStr( e ) )
                                  : idStr( e ) == drag_.anchor ) ) continue;
            e.dur = std::max( minDur, e.dur + dDur );
            if( touchedIds ) touchedIds->insert( idStr( e ) );
        }
    } else if( drag_.kind == DragKind::Velocity ) {
        for( SEvent &e : out ) {
            if( !( wholeSelection ? selected_.contains( idStr( e ) )
                                  : idStr( e ) == drag_.anchor ) ) continue;
            e.value = drag_.value;
            if( touchedIds ) touchedIds->insert( idStr( e ) );
        }
    } else if( drag_.kind == DragKind::Copy ) {
        // AC-a2: same delta math as Move, but the ORIGINALS in `out` are left
        // untouched and a NEW SEvent is appended per dragged note — `out`
        // already contains the originals (it started life as a copy of
        // `notes`), so this only ever grows the table, never mutates it.
        const qint64 dRaw = tickOfX( r, drag_.cur.x() - KEYS_W )
                          - tickOfX( r, drag_.press.x() - KEYS_W );
        qint64 newTick = snapTick( r, anchorTick + dRaw );
        if( newTick < 0 ) newTick = 0;
        const qint64 dTick = newTick - anchorTick;
        const int dKey = keyOfY( drag_.cur.y() ) - keyOfY( drag_.press.y() );
        for( const SEvent &e : notes ) {
            if( !( wholeSelection ? selected_.contains( idStr( e ) )
                                  : idStr( e ) == drag_.anchor ) ) continue;
            SEvent c = e;
            c.t   = std::max<qint64>( 0, e.t + dTick );
            c.key = std::min( 127, std::max( 0, e.key + dKey ) );
            // A copy landing back on its own source address is a legitimate
            // no-op (e.g. a Ctrl-drag that crossed the pixel threshold but
            // snapped back to where it started): refuse it rather than
            // producing a second note at an address idStr() cannot tell
            // apart from the original.
            if( c.t == e.t && c.key == e.key ) continue;
            out.push_back( c );
        }
    }
    std::sort( out.begin(), out.end() );
    return out;
}

void SPianoRollView::commitDrag()
{
    autoScroll_->stop();
    const DragKind kind = drag_.kind;
    if( kind == DragKind::None ) return;

    const Resolved r = resolve();
    if( !r.valid() ) { drag_ = Drag(); update(); return; }

    if( kind == DragKind::Marquee ) {
        const QRect m = QRect( drag_.press, drag_.cur ).normalized();
        for( const SEvent &e : notesOf( r ) )
            if( noteRect( r, e ).intersects( m ) ) selected_.insert( idStr( e ) );
        drag_ = Drag();
        update();
        return;
    }

    if( kind == DragKind::Cc ) {
        if( drag_.ccLane >= 0 && drag_.ccLane < ccLanes_.size() && r.seq ) {
            const int cc = ccLanes_.at( drag_.ccLane );
            const qint64 t = snapTick( r, tickOfX( r, drag_.cur.x() - KEYS_W ) );
            // set-events is ABSOLUTE over the whole table, so the new state is
            // "everything, minus the point being replaced, plus the new one".
            std::vector<SEvent> events = r.seq->events();
            events.erase(
                std::remove_if( events.begin(), events.end(),
                                [&]( const SEvent &e ) {
                                    return e.kind == twEventKind::ControlChange
                                        && (int) e.paramId == cc && e.t == t;
                                } ),
                events.end() );
            SEvent e;
            e.t = t;
            e.kind = twEventKind::ControlChange;
            e.channel = 0;
            e.paramId = (quint32) cc;
            e.value = drag_.value;
            events.push_back( e );
            std::sort( events.begin(), events.end() );
            submitForClip(
                new SSetEventsAction( clipPath_, events, -1 ) );
        }
        drag_ = Drag();
        update();
        return;
    }

    if( kind == DragKind::Copy ) {
        // AC-a2: a Ctrl press that never crossed Qt's own drag threshold is a
        // plain TOGGLE, not a copy — exactly what this note's Ctrl-click did
        // before this gesture existed. Only a real drag commits anything.
        const QPoint delta = drag_.cur - drag_.press;
        if( delta.manhattanLength() < QApplication::startDragDistance() ) {
            const QString anchor = drag_.anchor;
            drag_ = Drag();
            if( selected_.contains( anchor ) ) selected_.remove( anchor );
            else                               selected_.insert( anchor );
            update();
            return;
        }

        // drag_ is still live here (previewNotes() reads press/cur/anchor
        // off it), exactly as the shared Move/Resize/Velocity path below
        // reads it before clearing.
        const std::vector<SEvent> notes = notesOf( r );
        const std::vector<SEvent> next = previewNotes( r, notes );
        drag_ = Drag();

        if( !sameNotes( next, notes ) ) {
            // Select exactly the NEW addresses — the copies, never the
            // originals — by diffing `next` against the BEFORE table.
            QSet<QString> before;
            for( const SEvent &e : notes ) before.insert( idStr( e ) );
            QSet<QString> keep;
            for( const SEvent &e : next ) {
                const QString id = idStr( e );
                if( !before.contains( id ) ) keep.insert( id );
            }
            selected_ = keep;
            commitNotes( r, next );
        }
        update();
        return;
    }

    // Move / Resize / Velocity: the preview is DISCARDED and the resulting
    // absolute state is submitted as ONE set-notes (revert-then-action). The
    // model never saw an intermediate position, so there is nothing to undo
    // but the gesture itself.
    const std::vector<SEvent> notes = notesOf( r );
    QSet<QString> touched;
    const std::vector<SEvent> next = previewNotes( r, notes, &touched );
    const Drag done = drag_;
    drag_ = Drag();

    if( !sameNotes( next, notes ) ) {
        // Follow the selection to the new ADDRESSES before the action lands,
        // so the arrangementChanged refresh does not prune it away.
        //
        // `touched` is exactly the set of notes the gesture moved (see
        // previewNotes()'s doc comment) — NOT "every note whose new address
        // happens to be in the OLD selection", which was the bug: on a
        // Resize the id does not depend on duration, so that check was
        // constant-true across the whole selection and every drag selected
        // everything in the clip.
        const bool wholeSelection = selected_.contains( done.anchor );
        QSet<QString> keep = touched;
        if( !wholeSelection ) {
            // A single-note gesture moved exactly one address; everything
            // else kept its own, so the previous selection still resolves.
            keep.unite( selected_ );
        }
        selected_ = keep;
        commitNotes( r, next );
    }
    update();
}

bool SPianoRollView::tkPressKey( const QString &keyName, int repeats )
{
    int                   qtKey = 0;
    Qt::KeyboardModifiers mods  = Qt::NoModifier;
    if(      keyName == QLatin1String( "left" ) )   qtKey = Qt::Key_Left;
    else if( keyName == QLatin1String( "right" ) )  qtKey = Qt::Key_Right;
    else if( keyName == QLatin1String( "up" ) )     qtKey = Qt::Key_Up;
    else if( keyName == QLatin1String( "down" ) )   qtKey = Qt::Key_Down;
    else if( keyName == QLatin1String( "delete" ) ) qtKey = Qt::Key_Delete;
    else if( keyName == QLatin1String( "backspace" ) ) qtKey = Qt::Key_Backspace;
    else if( keyName == QLatin1String( "select-all" ) ) {
        qtKey = Qt::Key_A;
        // The same modifier hasPrimaryMod() tests for, so the select-all
        // branch is entered rather than the default ignore().
        mods  = Qt::ControlModifier;
    }
    else {
        qWarning() << "tkPressKey: unknown key name:" << keyName;
        return false;
    }

    // EACH PRESS GOES THROUGH THE SHORTCUT MAP FIRST, as a real one does
    // (QBX-221). Qt offers the focus widget a ShortcutOverride before it
    // dispatches a QAction shortcut; only if nobody on the way up accepts it
    // does a matching shortcut fire, and then the key press is NEVER
    // delivered. A seam that skipped this step sent Delete straight to
    // keyPressEvent and so could not see that the arranger's window-wide
    // "Remove sample" was taking the key and deleting the clip being edited.
    auto press = [&]( bool autorep ) {
        QKeyEvent over( QEvent::ShortcutOverride, qtKey, mods, QString(),
                        autorep );
        over.ignore();
        QApplication::sendEvent( this, &over );
        if( !over.isAccepted() ) {
            if( QAction *a = shortcutThatWouldWin(
                    this, QKeySequence( QKeyCombination( mods,
                                                         Qt::Key( qtKey ) ) ) ) ) {
                qWarning().noquote()
                    << "tkPressKey:" << keyName << "is taken by the window"
                    << "shortcut" << a->text() << "- the view never sees it";
                a->trigger();
                return;
            }
        }
        QKeyEvent ev( QEvent::KeyPress, qtKey, mods, QString(), autorep );
        QApplication::sendEvent( this, &ev );
    };

    // THE FIRST PRESS IS NOT AN AUTO-REPEAT, every following one is -- which
    // is exactly what a held key delivers, and what the nudge gesture token
    // keys off.
    press( false );
    for( int i = 0; i < repeats; ++i ) press( true );
    return true;
}

void SPianoRollView::selectOnly( const QString &id )
{
    selected_.clear();
    selected_.insert( id );
}

void SPianoRollView::nudgeSelection( qint64 dTicks, int dKey )
{
    const Resolved r = resolve();
    if( !r.valid() || selected_.isEmpty() ) return;
    std::vector<SEvent> notes = notesOf( r );
    QSet<QString> moved;
    for( SEvent &e : notes ) {
        if( !selected_.contains( idStr( e ) ) ) continue;
        e.t = std::max<qint64>( 0, e.t + dTicks );
        e.key = std::min( 127, std::max( 0, e.key + dKey ) );
        moved.insert( idStr( e ) );
    }
    std::sort( notes.begin(), notes.end() );
    selected_ = moved;
    commitNotes( r, notes, nudgeGesture_ );
}

void SPianoRollView::keyPressEvent( QKeyEvent *ev )
{
    // Space belongs to the transport, always (proposal 37 6.3). Anything this
    // view does not consume is ignore()d and propagates, which is what keeps
    // the shell's shortcuts alive while the editor holds focus.
    const Resolved r = resolve();
    const qint64 g = r.valid() ? gridTicks( r ) : 0;

    // AC-a3 / issue (f): Ctrl/Cmd-A selects every note of the BOUND CLIP;
    // Ctrl/Cmd-Shift-A clears this view's OWN note selection and leaves the
    // arranger's clip selection alone. event() below is what routes BOTH
    // keystrokes here instead of into the shell's window-level QActions
    // (which address clips, not notes) — this handler is reached only once
    // that ShortcutOverride has already won. View state only in either case
    // (like every other selection change in this file, and per
    // eventui/CONTRACT.md rule 15); nothing to undo.
    if( ev->key() == Qt::Key_A && hasPrimaryMod( ev->modifiers() ) ) {
        if( ev->modifiers() & Qt::ShiftModifier ) {
            selected_.clear();
            update();
            ev->accept();
            return;
        }
        if( r.valid() ) {
            selected_.clear();
            for( const SEvent &e : notesOf( r ) ) selected_.insert( idStr( e ) );
            update();
        }
        ev->accept();
        return;
    }

    // ONE HOLD OF AN ARROW KEY IS ONE UNDO STEP (QBX-203). Auto-repeat is the
    // one gesture in this view that submits a STREAM of absolute states, so it
    // is the one that needs a token: refreshed only on a press that is not a
    // repeat, so every repeat of a hold shares it and the next press does not.
    if( !ev->isAutoRepeat() ) nudgeGesture_ = SAction::newGesture();

    switch( ev->key() ) {
    case Qt::Key_Left:   nudgeSelection( -( g > 0 ? g : 240 ), 0 ); break;
    case Qt::Key_Right:  nudgeSelection(  ( g > 0 ? g : 240 ), 0 ); break;
    case Qt::Key_Up:     nudgeSelection( 0,  1 ); break;
    case Qt::Key_Down:   nudgeSelection( 0, -1 ); break;
    case Qt::Key_Delete:
    case Qt::Key_Backspace: {
        // CONSUMED even with nothing selected (QBX-221): Delete inside the
        // editor is about notes, never about the clip being edited, so the
        // key must not travel on to anything that would read it as "remove
        // the clip". With nothing selected it does nothing at all.
        if( !r.valid() || selected_.isEmpty() ) break;
        const std::vector<SEvent> notes = notesOf( r );
        std::vector<SEvent> keep;
        for( const SEvent &e : notes )
            if( !selected_.contains( idStr( e ) ) ) keep.push_back( e );
        selected_.clear();
        commitNotes( r, keep );
        break;
    }
    default:
        ev->ignore();
        return;
    }
    ev->accept();
}

bool SPianoRollView::event( QEvent *ev )
{
    // See the header comment: accepting Ctrl/Cmd-A's ShortcutOverride here —
    // Shift held or not — is what stops the shell's window-level "Select
    // All" / "Select None" QActions from firing instead of keyPressEvent()
    // while this view has focus. Every other key (Space included) is left
    // alone, so the shell's shortcuts stay reachable exactly as they were.
    // QBX-434: TOUCH on the key column, one key per touch point. A
    // TouchBegin with no point on the column is IGNORED, so Qt synthesises
    // the mouse events every other gesture of this view is built on.
    switch( ev->type() ) {
    case QEvent::TouchBegin:
    case QEvent::TouchUpdate:
    case QEvent::TouchEnd: {
        QTouchEvent *te = static_cast<QTouchEvent *>( ev );
        bool any = false;
        for( const QEventPoint &p : te->points() )
            any = auditionTouch( p.id(), (int) p.state(), p.position().toPoint() ) || any;
        if( ev->type() == QEvent::TouchBegin && !any ) { ev->ignore(); return false; }
        ev->accept();
        return true;
    }
    case QEvent::TouchCancel: {
        QList<int> touches;
        for( auto it = auditionKeys_.constBegin(); it != auditionKeys_.constEnd(); ++it )
            if( it.key() >= 0 ) touches << it.key();
        for( int id : touches ) auditionRelease( id );
        ev->accept();
        return true;
    }
    default:
        break;
    }
    if( ev->type() == QEvent::ShortcutOverride ) {
        QKeyEvent *ke = static_cast<QKeyEvent*>( ev );
        if( ke->key() == Qt::Key_A && hasPrimaryMod( ke->modifiers() ) ) {
            ev->accept();
            return true;
        }
    }
    return SEventEditorView::event( ev );
}

void SPianoRollView::resizeEvent( QResizeEvent *ev )
{
    QWidget::resizeEvent( ev );
    layoutKeyScroll();
    update();
}

// ---------------------------------------------------------------------------
// Mouse-wheel pan/zoom -- matches SMVActualView's default gesture mapping
// (sstdmixerview.cpp), through the piano roll's own SOpt::Event* keys.
// ---------------------------------------------------------------------------

void SPianoRollView::loadWheelConfig()
{
    SSettings &s = SSettings::instance();
    wheelPlain_     = s.value( SOpt::EventWheelPlain,
                               SOpt::def( SOpt::EventWheelPlain ) ).toInt();
    wheelShift_     = s.value( SOpt::EventWheelShift,
                               SOpt::def( SOpt::EventWheelShift ) ).toInt();
    wheelCtrl_      = s.value( SOpt::EventWheelCtrl,
                               SOpt::def( SOpt::EventWheelCtrl ) ).toInt();
    wheelCtrlShift_ = s.value( SOpt::EventWheelCtrlShift,
                               SOpt::def( SOpt::EventWheelCtrlShift ) ).toInt();
    wheelZoomToCursor_ = s.value( SOpt::EventZoomToCursor,
                                  SOpt::def( SOpt::EventZoomToCursor ) ).toBool();
    wheelInvertZoom_   = s.value( SOpt::EventInvertZoom,
                                  SOpt::def( SOpt::EventInvertZoom ) ).toBool();

    // Clamped exactly as SMVActualView::loadWheelConfig() clamps the
    // arranger's copy -- a zero or negative factor from a hand-edited INI
    // would divide the scroll threshold by zero and stall every gesture.
    int pct = s.value( SOpt::EventWheelSensitivityPct,
                       SOpt::def( SOpt::EventWheelSensitivityPct ) ).toInt();
    pct = qBound( 10, pct, 500 );
    wheelSensitivity_ = pct / 100.0;

    wheelVScrollStep_ = (int) std::lround( PR_WHEEL_VSCROLL_STEP / wheelSensitivity_ );
    if( wheelVScrollStep_ < 1 ) wheelVScrollStep_ = 1;
    wheelZoomHFactor_ = ( wheelSensitivity_ == 1.0 )
                        ? PR_WHEEL_ZOOM_H_BASE
                        : std::pow( PR_WHEEL_ZOOM_H_BASE, wheelSensitivity_ );
    wheelZoomVFactor_ = ( wheelSensitivity_ == 1.0 )
                        ? PR_WHEEL_ZOOM_V_BASE
                        : std::pow( PR_WHEEL_ZOOM_V_BASE, wheelSensitivity_ );
    // A sensitivity change carried over from the old threshold means nothing
    // under the new one -- same reasoning as the arranger's copy.
    wheelVScrollAccum_ = 0;
}

int SPianoRollView::wheelActionFor( Qt::KeyboardModifiers mods ) const
{
    const bool ctrl  = hasPrimaryMod( mods );
    const bool shift = mods & Qt::ShiftModifier;
    if( ctrl && shift ) return wheelCtrlShift_;
    if( ctrl )          return wheelCtrl_;
    if( shift )         return wheelShift_;
    return wheelPlain_;
}

void SPianoRollView::wheelEvent( QWheelEvent *ev )
{
    // SEventEditorView declares no wheelEvent() of its own, so the fallback
    // for an unconsumed gesture is QWidget's (same call SMVActualView's own
    // wheelEvent() falls back to).
    if( !applyWheel( ev ) )
        QWidget::wheelEvent( ev );
}

bool SPianoRollView::applyWheel( QWheelEvent *ev )
{
    int dy = ev->angleDelta().y();
    int dx = ev->angleDelta().x();

    // Same trackpad/Magic-Mouse X<->Y swap SMVActualView::applyWheel applies,
    // for the same physical-mouse modifier combinations on macOS.
    if( dy == 0 && dx != 0 ) dy = dx;

#ifdef Q_OS_MACOS
    // Physical-Ctrl+scroll is the OS accessibility "zoom using scroll
    // gesture" on macOS; leave it alone exactly as the arranger does.
    if( ev->modifiers() & Qt::MetaModifier ) return false;
#endif

    if( dy == 0 ) return false;
    const int dir = ( dy > 0 ) ? +1 : -1;   // +1 = wheel away from the user ("up")

    const int action = wheelActionFor( ev->modifiers() );
    const QPoint pos = ev->position().toPoint();

    switch( action ) {

    case SOpt::ScrollVertical: {
        // Accumulate sub-notch deltas and step one key row per
        // wheelVScrollStep_ units, exactly as the arranger accumulates
        // before stepping one track lane. +delta = wheel up = reveal higher
        // keys (the same "toward upper rows" sense the arranger's plain
        // wheel scrolls tracks in).
        if( keyScroll_ ) {
            wheelVScrollAccum_ += dy;
            const int rows = wheelVScrollAccum_ / wheelVScrollStep_;
            if( rows != 0 ) {
                wheelVScrollAccum_ -= rows * wheelVScrollStep_;
                keyScroll_->setValue( keyScroll_->value() - rows );
            }
        }
        break;
    }

    case SOpt::ScrollHorizontal: {
        // Pan the shared time axis by ~1/8 of the visible span per notch,
        // scaled by sensitivity -- the arranger's own formula, over the axis
        // instead of SMVActualView's own upperLeftOffset_.
        if( !axis_ ) return false;
        const offset_t span = axis_->frameOfX( width() ) - axis_->frameOfX( 0 );
        offset_t step = (offset_t) ( (double) ( span / 8 ) * wheelSensitivity_ );
        if( step < 1 ) step = 1;
        const offset_t cur  = axis_->leftFrame();
        const offset_t next = ( dir > 0 ) ? ( cur > step ? cur - step : 0 )
                                          : cur + step;
        axis_->setLeftFrame( next );
        break;
    }

    case SOpt::ZoomHorizontal: {
        if( !axis_ ) return false;
        bool in = ( dir > 0 );
        if( wheelInvertZoom_ ) in = !in;
        const double newW = axis_->secondWidth()
                           * ( in ? wheelZoomHFactor_ : 1.0 / wheelZoomHFactor_ );
        // Zoom-to-cursor only over the note grid / lanes, not the keyboard
        // column: there is no time under a pointer sitting in KEYS_W, so that
        // falls back to keeping the left edge -- the same fallback the
        // arranger uses when the gesture comes from its track-head column
        // (anchorX < 0 there).
        if( wheelZoomToCursor_ && pos.x() >= KEYS_W ) {
            const offset_t t = axis_->frameOfX( pos.x() );   // pre-zoom
            axis_->setSecondWidth( newW );
            const double ahead = (double) pos.x() / newW * axis_->sampleRate();
            const offset_t left = ( (double) t > ahead )
                                 ? (offset_t) ( (double) t - ahead ) : 0;
            axis_->setLeftFrame( left );
        } else {
            axis_->setSecondWidth( newW );
        }
        break;
    }

    case SOpt::ZoomVertical: {
        // The arranger zooms track height; the piano roll's vertical analogue
        // is its own key-row height (CONTRACT "known debt": no zoom of its
        // own on the vertical axis existed before this).
        bool in = ( dir > 0 );
        if( wheelInvertZoom_ ) in = !in;
        int h = in ? (int) ( keyHeight_ * wheelZoomVFactor_ )
                   : (int) ( keyHeight_ / wheelZoomVFactor_ );
        // A gentle sensitivity can round back to keyHeight_ on a small
        // integer; move a pixel instead, same reasoning as the arranger's
        // track-height zoom.
        if( in  && h <= keyHeight_ ) h = keyHeight_ + 1;
        if( !in && h >= keyHeight_ ) h = keyHeight_ - 1;
        if( h < 2 )  h = 2;
        if( h > 40 ) h = 40;
        keyHeight_ = h;
        layoutKeyScroll();
        update();
        break;
    }

    case SOpt::None:
    default:
        return false;
    }
    ev->accept();
    return true;
}

// ---------------------------------------------------------------------------
// The test entry point (`drag-note`)
// ---------------------------------------------------------------------------

bool SPianoRollView::tkDragNote( qint64 tick, int key, int channel,
                                 qint64 toTick, int toKey, const QString &edge,
                                 const QString &lane, double toValue,
                                 Qt::KeyboardModifiers mods,
                                 const QString &phase )
{
    auto send = [&]( QEvent::Type type, int x, int y, Qt::MouseButton button,
                     Qt::MouseButtons buttons ) {
        const QPointF local( x, y );
        QMouseEvent ev( type, local, mapToGlobal( local ), button, buttons,
                        mods );
        QApplication::sendEvent( this, &ev );
    };
    // QBX-142: let go of a drag a "press-move" left held, where it is.
    if( phase == QLatin1String( "release" ) ) {
        if( drag_.kind == DragKind::None ) return false;
        send( QEvent::MouseButtonRelease, drag_.cur.x(), drag_.cur.y(),
              Qt::LeftButton, Qt::NoButton );
        return true;
    }

    const Resolved r = resolve();
    if( !r.valid() || !axis_ ) return false;

    const std::vector<SEvent> notes = notesOf( r );
    const SEvent *hit = nullptr;
    for( const SEvent &e : notes ) {
        if( e.t != tick || e.key != key ) continue;
        if( channel >= 0 && e.channel != channel ) continue;
        hit = &e;
        break;
    }
    if( !hit ) return false;

    const bool velocityLane = ( lane == QLatin1String( "velocity" ) );
    const bool resizeEnd    = ( edge == QLatin1String( "end" ) );

    const int xStart = xOfTick( r, hit->t ) + KEYS_W;
    const int xEnd   = xOfTick( r, hit->t + ( hit->dur > 0 ? hit->dur : 1 ) )
                     + KEYS_W;
    const int xTo    = xOfTick( r, toTick ) + KEYS_W;
    if( xStart < 0 || xTo < 0 ) return false;

    // The view is never SHOWN in a headless run, so it has whatever size the
    // layout last gave it. Grow it until both ends of the gesture are inside:
    // the handlers work off the axis, not off screen geometry, so this changes
    // nothing but the hit-testable area (the trick dragClipEdge uses).
    const int destKey = ( velocityLane || resizeEnd ) ? hit->key : toKey;
    const int lowKey  = std::min( hit->key, destKey );
    const int keyRows = std::max( 1, ( topKey_ - lowKey ) + 3 );
    const int needH   = keyRows * keyHeight_ + VEL_H
                      + ccLanes_.size() * CC_H + 8;
    const int needW   = std::max( std::max( xStart, xEnd ), xTo ) + 64;
    if( height() < needH || width() < needW )
        resize( std::max( width(), needW ), std::max( height(), needH ) );

    int x0, x1, y0, y1;
    if( velocityLane ) {
        x0 = x1 = xStart;
        y0 = velTop() + VEL_H
           - (int) ( VEL_H * clampVel( hit->value ) / 127.0 ) + 1;
        // The TARGET is not clamped by the lane's own rule: the seam must not
        // do the handler's job, or a sabotaged handler would pass (QBX-342).
        // It may land ON the lane's floor (velTop() + VEL_H, the first row
        // below it), which is where a user who drags down past the bottom
        // of the lane releases - the only place a raw value of 0 comes from.
        y1 = velTop() + VEL_H - (int) ( VEL_H * toValue / 127.0 );
        if( y0 < velTop() )              y0 = velTop();
        if( y0 >= velTop() + VEL_H )     y0 = velTop() + VEL_H - 1;
        if( y1 < velTop() )              y1 = velTop();
        if( y1 > velTop() + VEL_H )      y1 = velTop() + VEL_H;
    } else {
        // A press must land clear of the end grab band for a MOVE, and inside
        // it for a RESIZE - the same two-band rule drag-clip-edge follows.
        x0 = resizeEnd ? xEnd - 1
                       : std::min( xStart + 1, ( xStart + xEnd ) / 2 );
        if( x0 < xStart ) x0 = xStart;
        x1 = resizeEnd ? xTo : xTo + ( x0 - xStart );
        y0 = yOfKey( hit->key ) + keyHeight_ / 2;
        y1 = yOfKey( destKey ) + keyHeight_ / 2;
        if( y0 < 0 || y1 < 0 ) return false;
    }

    send( QEvent::MouseButtonPress,   x0, y0, Qt::LeftButton, Qt::LeftButton );
    send( QEvent::MouseMove,          x1, y1, Qt::NoButton,   Qt::LeftButton );
    if( phase != QLatin1String( "press-move" ) )
        send( QEvent::MouseButtonRelease, x1, y1, Qt::LeftButton, Qt::NoButton );
    return true;
}

bool SPianoRollView::tkDrawCc( int controller, qint64 tick, double value )
{
    const Resolved r = resolve();
    if( !r.valid() || !axis_ || !r.seq ) return false;
    // Only a lane that is SHOWN can be drawn in - the dock's CC control is what
    // shows one (SEventEditorDock::tkShowCcLane), exactly as for a user.
    const int lane = ccLanes_.indexOf( controller );
    if( lane < 0 ) return false;

    const int x = xOfTick( r, tick ) + KEYS_W;
    if( x < KEYS_W ) return false;

    // Never shown in a headless run: grow until the lane and the tick are on
    // the hit-testable area (tkDragNote's trick). The bands hang from the
    // BOTTOM (gridHeight() is what is left), so any height keeps the lane.
    const int needH = 4 * keyHeight_ + VEL_H + ccLanes_.size() * CC_H + 8;
    const int needW = x + 64;
    if( height() < needH || width() < needW )
        resize( std::max( width(), needW ), std::max( height(), needH ) );

    // Press INSIDE the lane (its middle row, so the press is a Cc gesture by
    // bandAt()), then move and release at the target height. The target is
    // NOT clamped by the lane's rule - that is the handler's job, and a seam
    // that did it would pass a sabotaged handler. It may land on the lane's
    // FLOOR (the first row below it), which is where a user who drags down
    // past the bottom of the lane lets go: the only place a raw 0 comes from.
    const int top = ccTop( lane );
    const int y0  = top + CC_H / 2;
    int y1 = top + CC_H - (int) ( CC_H * value / 127.0 );
    if( y1 < top )        y1 = top;
    if( y1 > top + CC_H ) y1 = top + CC_H;

    auto send = [&]( QEvent::Type type, int y, Qt::MouseButton button,
                     Qt::MouseButtons buttons ) {
        const QPointF local( x, y );
        QMouseEvent ev( type, local, mapToGlobal( local ), button, buttons,
                        Qt::NoModifier );
        QApplication::sendEvent( this, &ev );
    };
    send( QEvent::MouseButtonPress,   y0, Qt::LeftButton, Qt::LeftButton );
    if( drag_.kind != DragKind::Cc ) return false;   // the press missed the lane
    send( QEvent::MouseMove,          y1, Qt::NoButton,   Qt::LeftButton );
    send( QEvent::MouseButtonRelease, y1, Qt::LeftButton, Qt::NoButton );
    return true;
}

int SPianoRollView::tkScrollKeys( int topKey )
{
    if( !keyScroll_ ) return topKey_;

    const int rows = std::max( 1, gridHeight() / keyHeight_ );
    const int minTopKey = rows - 1;   // the lowest topKey_ that still shows key 0
    const int clamped = std::max( minTopKey, std::min( 127, topKey ) );
    const int maxV = std::max( 0, 128 - rows );
    const int v = std::max( 0, std::min( maxV, 127 - clamped ) );

    // The REAL scrollbar under test, not a direct topKey_ assignment: this is
    // the same call a dragged handle makes, so its valueChanged lambda is
    // what actually moves topKey_ (a no-op setValue, when v already matches,
    // means topKey_ was already correct - see layoutKeyScroll()).
    keyScroll_->setValue( v );
    return topKey_;
}

bool SPianoRollView::tkDoubleClick( qint64 tick, int key )
{
    const Resolved r = resolve();
    if( !r.valid() || !axis_ || key < 0 || key > 127 ) return false;

    const int x = xOfTick( r, tick ) + KEYS_W + 1;
    if( x < KEYS_W ) return false;
    // Bring `key` into the grid if it is scrolled away, through the same
    // scrollbar a user would drag, then grow the never-shown widget until
    // the spot is inside it (tkDragNote's trick).
    if( key > topKey_ || yOfKey( key ) + keyHeight_ > gridHeight() )
        tkScrollKeys( std::min( 127, key + 2 ) );
    const int rows  = std::max( 1, ( topKey_ - key ) + 3 );
    const int needH = rows * keyHeight_ + VEL_H + ccLanes_.size() * CC_H + 8;
    const int needW = x + 64;
    if( height() < needH || width() < needW )
        resize( std::max( width(), needW ), std::max( height(), needH ) );
    const int y = yOfKey( key ) + keyHeight_ / 2;
    if( y < 0 || bandAt( y ) != Band::Grid ) return false;

    auto send = [&]( QEvent::Type type, Qt::MouseButton button,
                     Qt::MouseButtons buttons ) {
        const QPointF local( x, y );
        QMouseEvent ev( type, local, mapToGlobal( local ), button, buttons,
                        Qt::NoModifier );
        QApplication::sendEvent( this, &ev );
    };
    send( QEvent::MouseButtonPress,    Qt::LeftButton, Qt::LeftButton );
    send( QEvent::MouseButtonRelease,  Qt::LeftButton, Qt::NoButton );
    send( QEvent::MouseButtonDblClick, Qt::LeftButton, Qt::LeftButton );
    send( QEvent::MouseButtonRelease,  Qt::LeftButton, Qt::NoButton );
    return true;
}

bool SPianoRollView::autoScrolling() const
{
    return autoScroll_ && autoScroll_->isActive();
}

bool SPianoRollView::tkDragPastEdge( qint64 tick, int key, const QString &edge,
                                     int steps )
{
    const Resolved r = resolve();
    if( !r.valid() || !axis_ || key < 0 || key > 127 ) return false;

    // A never-shown widget has whatever size the layout last gave it; give it
    // a usable one (tkDragNote's trick) so "the edge" is somewhere real.
    if( width() < 640 || height() < 360 )
        resize( std::max( width(), 640 ), std::max( height(), 360 ) );
    layoutKeyScroll();

    // The press: on the note's body when there is one at (tick, key), so it
    // is a MOVE; otherwise on empty grid, so it is a MARQUEE.
    int x = xOfTick( r, tick ) + KEYS_W + 1;
    for( const SEvent &e : notesOf( r ) ) {
        if( e.t != tick || e.key != key ) continue;
        const int xs = xOfTick( r, e.t ) + KEYS_W;
        const int xe = xOfTick( r, e.t + ( e.dur > 0 ? e.dur : 1 ) ) + KEYS_W;
        x = std::min( xs + 1, ( xs + xe ) / 2 );   // clear of the end band
        break;
    }
    const int y = yOfKey( key ) + keyHeight_ / 2;
    if( x < timeLeft() || x >= timeRight() || y < 0 || y >= gridHeight() )
        return false;   // the press has to be on screen, as a user's is

    int ex = x, ey = y;
    if(      edge == QLatin1String( "right" ) )  ex = timeRight() + 40;
    else if( edge == QLatin1String( "left" ) )   ex = timeLeft() - 30;
    else if( edge == QLatin1String( "top" ) )    ey = -20;
    else if( edge == QLatin1String( "bottom" ) ) ey = gridHeight() + 20;
    else return false;

    auto send = [&]( QEvent::Type type, int px, int py, Qt::MouseButton button,
                     Qt::MouseButtons buttons ) {
        const QPointF local( px, py );
        QMouseEvent ev( type, local, mapToGlobal( local ), button, buttons,
                        Qt::NoModifier );
        QApplication::sendEvent( this, &ev );
    };
    send( QEvent::MouseButtonPress, x, y, Qt::LeftButton, Qt::LeftButton );
    send( QEvent::MouseMove, ex, ey, Qt::NoButton, Qt::LeftButton );
    const bool armed = autoScrolling();
    if( armed )
        for( int i = 0; i < steps; ++i ) autoScrollStep();
    send( QEvent::MouseButtonRelease, ex, ey, Qt::LeftButton, Qt::NoButton );
    return armed;
}

// The KIND REGISTRY entry (proposal 37 6.2). A static initializer, which is why
// app_ui must stay an OBJECT library - a STATIC one would drop this silently.
static const bool s_reg_pianoroll = (
    SEventEditorRegistry::instance().registerKind(
        QStringLiteral( "pianoroll" ), QStringLiteral( "Piano Roll" ),
        []( QWidget *parent ) -> SEventEditorView * {
            return new SPianoRollView( parent );
        } ),
    true
);
