#include "app/samplerui/ssamplerviews.h"

#include "app/actions/saction.h"
#include "app/objects/sampler/ssamplerexchange.h"
#include "app/samplerui/ssamplereditor.h"
#include "app/samplerui/ssamplerzones.h"

#include "tw/sampler/twsamplerprogrammodel.h"

#include <QApplication>
#include <QButtonGroup>
#include <QContextMenuEvent>
#include <QDial>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

using audio::twSamplerProgramModel;
using audio::twSamplerScope;

namespace {

const char *const kResourceMime = "application/x-smaragd-resource";

const twSamplerProgramModel *modelOf( const SSamplerEditor *ed )
{
    SSamplerProgram *p = ed ? ed->program() : nullptr;
    return p ? &p->model() : nullptr;
}

QVector<ssamplerzones::ZoneInfo> zonesOf( const SSamplerEditor *ed )
{
    const twSamplerProgramModel *m = modelOf( ed );
    return m ? ssamplerzones::zones( *m ) : QVector<ssamplerzones::ZoneInfo>();
}

QString idList( const QVector<std::uint32_t> &ids )
{
    QStringList parts;
    for( std::uint32_t id : ids ) parts << QString::number( id );
    return parts.join( QLatin1Char( ';' ) );
}

bool isBlackKey( int key )
{
    switch( key % 12 ) {
    case 1: case 3: case 6: case 8: case 10: return true;
    default: return false;
    }
}

// The zones under a press or a right-click: on the Key view those covering the
// key, on the Map view those whose rectangle holds (key, velocity). ONE answer
// for the left click (which selects them) and the right-click (which selects
// them first, proposal 57 Z2).
QVector<std::uint32_t> zonesOnKey( const SSamplerEditor *ed, int key )
{
    QVector<std::uint32_t> ids;
    if( const twSamplerProgramModel *m = modelOf( ed ) )
        for( std::uint32_t id : m->zonesCoveringKey( key ) ) ids.append( id );
    return ids;
}

QVector<std::uint32_t> zonesOnCell( const SSamplerEditor *ed, int key, int vel )
{
    QVector<std::uint32_t> ids;
    for( const ssamplerzones::ZoneInfo &z : zonesOf( ed ) )
        if( z.covers( key, vel ) ) ids.append( z.id );
    return ids;
}

// Submit select-zones replacing the selection, from a view's own press.
void selectZones( SSamplerEditor *ed, const QVector<std::uint32_t> &ids )
{
    QString why;
    const QString xml = QStringLiteral( "<select-zones zones=\"%1\" mode=\"replace\"/>" )
                            .arg( idList( ids ) );
    if( !ed->submitVerbXml( xml, 0, &why ) ) ed->setStatus( why );
}

}  // namespace

// ============================================================== base =====

SSamplerViewBase::SSamplerViewBase( SSamplerEditor *editor, QWidget *parent )
    : QWidget( parent ), editor_( editor )
{
    setAcceptDrops( true );
}

void SSamplerViewBase::dragEnterEvent( QDragEnterEvent *e )
{
    // A ZIP from outside is not this view's to accept: Qt hands an enter a
    // view ignores up to the editor's body, which takes a zip anywhere, and
    // then delivers the moves and the drop to the body (QBX-376,
    // objects/sampler CONTRACT 43; measured -- a clause here gated nothing).
    // A zip ROW of the media browser is a resource, so it is accepted here and
    // its moves and its drop come HERE: the move below takes a zip anywhere,
    // the drop routes it to the kit.
    // An AUDIO file from outside with no zip (QBX-378) is this view's: its
    // moves and its drop come here and land by the view's own hit test.
    // A FOLDER (QBX-388) -- a media-browser folder row (its own MIME type)
    // or one from outside -- is accepted here, as a zip row is: its moves are
    // taken anywhere and its drop is routed to the kit.
    if( e->mimeData()->hasFormat( QLatin1String( kResourceMime ) ) ||
        SSamplerEditor::carriesFolder( e->mimeData() ) ||
        SSamplerEditor::carriesOutsideAudio( e->mimeData() ) )
        e->acceptProposedAction();
}

void SSamplerViewBase::dragMoveEvent( QDragMoveEvent *e )
{
    // A zip or a folder is taken ANYWHERE: the key under it is ignored.
    if( SSamplerEditor::carriesKit( e->mimeData() ) ) {
        e->acceptProposedAction();
        return;
    }
    int key = -1;
    std::uint32_t zone = 0;
    if( ( e->mimeData()->hasFormat( QLatin1String( kResourceMime ) ) ||
          SSamplerEditor::carriesOutsideAudio( e->mimeData() ) ) &&
        dropTargetAt( e->position().toPoint(), &key, &zone ) )
        e->acceptProposedAction();
    else
        e->ignore();
}

void SSamplerViewBase::dropEvent( QDropEvent *e )
{
    lastDropOk_ = false;
    lastDropWhy_.clear();
    // A zip or a folder builds a drum kit on the instance, whatever it landed
    // on; it never reaches dropOn(), so it never becomes a layer naming it.
    if( editor_->kitDrop( e, &lastDropOk_, &lastDropWhy_ ) ) return;
    // An audio file from outside (QBX-378): the same hit test, then the drop
    // rule with the file copied into the project.
    if( SSamplerEditor::carriesOutsideAudio( e->mimeData() ) ) {
        int key = -1;
        std::uint32_t zone = 0;
        if( !dropTargetAt( e->position().toPoint(), &key, &zone ) ) {
            lastDropWhy_ = QStringLiteral( "nothing to drop on there" );
            editor_->setStatus( lastDropWhy_ );
            return;
        }
        lastDropOk_ = editor_->outsideAudioDrop( e->mimeData(), key, zone, &lastDropWhy_ );
        if( lastDropOk_ ) e->acceptProposedAction();
        return;
    }
    if( !e->mimeData()->hasFormat( QLatin1String( kResourceMime ) ) ) {
        lastDropWhy_ = QStringLiteral( "not a resource drop" );
        return;
    }
    const QString payload =
        QString::fromUtf8( e->mimeData()->data( QLatin1String( kResourceMime ) ) );
    int key = -1;
    std::uint32_t zone = 0;
    if( !dropTargetAt( e->position().toPoint(), &key, &zone ) ) {
        lastDropWhy_ = QStringLiteral( "nothing to drop on there" );
        editor_->setStatus( lastDropWhy_ );
        return;
    }
    e->acceptProposedAction();
    lastDropOk_ = editor_->dropOn( payload, key, zone, &lastDropWhy_ );
    if( !lastDropOk_ ) editor_->setStatus( lastDropWhy_ );
}

// THE RIGHT-CLICK (proposal 57 Z2): the view's own hit test, then the editor's
// one handler, which selects first and pops the one builder's menu up.
void SSamplerViewBase::contextMenuEvent( QContextMenuEvent *e )
{
    SSamplerProgram::View view = SSamplerProgram::View::Key;
    int key = -1, vel = -1;
    QVector<std::uint32_t> pointed;
    if( !menuTargetAt( e->pos(), &view, &key, &vel, &pointed ) ) {
        e->ignore();
        return;
    }
    e->accept();
    editor_->openZoneMenu( view, key, vel, pointed, e->globalPos() );
}

// THE ZONE EDGE DRAG (QBX-379, absorbing QBX-280; samplerui CONTRACT item 20;
// the author, 2026-12-06). The hit test, the grab rules, the value and the
// refusal are ssampleredges'; this is the gesture:
//   press on an edge   the drag is ARMED; nothing is selected or submitted;
//   move               once the pointer is Qt's start-drag distance from the
//                      press the drag has STARTED, and the edge follows it in
//                      whole steps -- a LOCAL preview, nothing submitted;
//   release            not started: a CLICK, which selects what a plain click
//                      at the press point selects; started and moved: ONE
//                      set-zone of that one zone, so one undo step (refused,
//                      with the reason, when it would invert the range);
//                      started and back where it began: nothing;
//   Escape             cancels; the release that follows does nothing.

namespace {

Qt::CursorShape cursorFor( ssampleredges::Edge e )
{
    return ssampleredges::isVelocity( e ) ? Qt::SizeVerCursor : Qt::SizeHorCursor;
}

const ssamplerzones::ZoneInfo *zoneIn( const QVector<ssamplerzones::ZoneInfo> &zones,
                                       std::uint32_t id )
{
    for( const ssamplerzones::ZoneInfo &z : zones )
        if( z.id == id ) return &z;
    return nullptr;
}

}  // namespace

bool SSamplerViewBase::beginEdgeDrag( const QPoint &pos )
{
    ssampleredges::Surface surface = ssampleredges::Surface::Key;
    if( !edgeSurface( &surface ) ) return false;
    const QVector<ssamplerzones::ZoneInfo> zones = zonesOf( editor_ );
    const ssampleredges::Hit hit =
        ssampleredges::edgeAt( surface, zones, editor_->selectedZones(), pos );
    if( !hit.ok() ) return false;
    drag_        = EdgeDrag();
    drag_.active = true;
    drag_.zone   = hit.zone;
    drag_.edge   = hit.edge;
    drag_.from   = ssampleredges::valueOf( zones[hit.index], hit.edge );
    drag_.to     = drag_.from;
    drag_.press  = pos;
    drag_.last   = pos;
    setCursor( cursorFor( hit.edge ) );
    update();
    return true;
}

void SSamplerViewBase::mouseMoveEvent( QMouseEvent *e )
{
    const QPoint pos = e->position().toPoint();
    if( sound_.active ) {
        if( e->buttons() & Qt::LeftButton ) moveSoundDrag_( pos );
        return;
    }
    if( !drag_.active ) {
        if( e->buttons() == Qt::NoButton ) hoverCursor_( pos );
        return;
    }
    if( !( e->buttons() & Qt::LeftButton ) ) return;
    drag_.last = pos;
    if( !drag_.started &&
        ( pos - drag_.press ).manhattanLength() >= QApplication::startDragDistance() )
        drag_.started = true;
    if( drag_.started ) {
        ssampleredges::Surface surface = ssampleredges::Surface::Key;
        edgeSurface( &surface );
        drag_.to = ssampleredges::dragValue( surface, drag_.edge, drag_.from, pos - drag_.press );
        const QVector<ssamplerzones::ZoneInfo> zones = zonesOf( editor_ );
        const ssamplerzones::ZoneInfo *z = zoneIn( zones, drag_.zone );
        drag_.why = z ? ssampleredges::refusal( *z, drag_.edge, drag_.to )
                      : tr( "Zone %1 no longer exists." ).arg( drag_.zone );
        showDragWhy_( drag_.why );
    }
    update();
}

void SSamplerViewBase::mouseReleaseEvent( QMouseEvent *e )
{
    if( sound_.active && e->button() == Qt::LeftButton ) {
        releaseSoundDrag_( e->position().toPoint() );
        return;
    }
    if( !drag_.active || e->button() != Qt::LeftButton ) return;
    const EdgeDrag d = drag_;
    drag_ = EdgeDrag();
    update();
    hoverCursor_( e->position().toPoint() );
    if( !d.started ) {
        // A CLICK on an edge: what a plain click at the press point does.
        showDragWhy_( QString() );
        clickAt( d.press );
        return;
    }
    if( d.to == d.from ) {   // back where it began: nothing to do
        showDragWhy_( QString() );
        return;
    }
    if( !d.why.isEmpty() ) {   // refused: the reason stays on the status line
        shownWhy_.clear();
        editor_->setStatus( d.why );
        return;
    }
    showDragWhy_( QString() );
    // ONE set-zone of the one zone grabbed, absolute (`=`), no gesture: one
    // undo step. On a library instance the verb records it in the overlay.
    QString why;
    const QString xml = QStringLiteral( "<set-zone zone=\"%1\" %2=\"=%3\"/>" )
                            .arg( d.zone )
                            .arg( ssampleredges::attrOf( d.edge ) )
                            .arg( d.to );
    if( !editor_->submitVerbXml( xml, 0, &why ) ) editor_->setStatus( why );
}

void SSamplerViewBase::keyPressEvent( QKeyEvent *e )
{
    if( sound_.active && e->key() == Qt::Key_Escape ) {
        cancelSoundDrag_();
        e->accept();
        return;
    }
    if( drag_.active && e->key() == Qt::Key_Escape ) {
        cancelEdgeDrag_();
        e->accept();
        return;
    }
    QWidget::keyPressEvent( e );
}

bool SSamplerViewBase::event( QEvent *e )
{
    // While a drag is in progress Escape is the drag's: claim it before any
    // shortcut of the window could take it.
    if( e->type() == QEvent::ShortcutOverride && ( drag_.active || sound_.active ) &&
        static_cast<QKeyEvent *>( e )->key() == Qt::Key_Escape ) {
        e->accept();
        return true;
    }
    return QWidget::event( e );
}

void SSamplerViewBase::cancelEdgeDrag_()
{
    const QPoint last = drag_.last;
    drag_ = EdgeDrag();
    showDragWhy_( QString() );
    hoverCursor_( last );
    update();
}

void SSamplerViewBase::hoverCursor_( const QPoint &pos )
{
    ssampleredges::Surface surface = ssampleredges::Surface::Key;
    if( !edgeSurface( &surface ) ) return;
    const ssampleredges::Hit hit =
        ssampleredges::edgeAt( surface, zonesOf( editor_ ), editor_->selectedZones(), pos );
    if( hit.ok() )
        setCursor( cursorFor( hit.edge ) );
    else
        unsetCursor();
}

// The drag's refusal on the status line while it lasts; cleared again only
// when the status still shows it (another message is left alone).
void SSamplerViewBase::showDragWhy_( const QString &why )
{
    if( why == shownWhy_ ) return;
    if( !why.isEmpty() )
        editor_->setStatus( why );
    else if( editor_->statusText() == shownWhy_ )
        editor_->setStatus( QString() );
    shownWhy_ = why;
}

QString SSamplerViewBase::describeDrag() const
{
    if( !drag_.active ) return QString();
    const QString state = !drag_.started          ? QStringLiteral( "armed" )
                          : !drag_.why.isEmpty() ? QStringLiteral( "refused" )
                                                 : QStringLiteral( "dragging" );
    return QStringLiteral( "%1:%2:%3>%4:%5" )
        .arg( drag_.zone )
        .arg( ssampleredges::edgeName( drag_.edge ) )
        .arg( drag_.from )
        .arg( drag_.to )
        .arg( state );
}

QString SSamplerViewBase::cursorName() const
{
    if( !testAttribute( Qt::WA_SetCursor ) ) return QStringLiteral( "arrow" );
    switch( cursor().shape() ) {
    case Qt::ArrowCursor:   return QStringLiteral( "arrow" );
    case Qt::SizeHorCursor: return QStringLiteral( "hsize" );
    case Qt::SizeVerCursor: return QStringLiteral( "vsize" );
    default:                return QStringLiteral( "other" );
    }
}

// THE SOUND DRAG (QBX-393; objects/sampler CONTRACT 48; the author,
// 2026-12-07): a pad onto a pad, a key onto a key, EXCHANGES the two sounds;
// onto an empty key it MOVES the sound. The gesture has the edge drag's
// shape -- press arms, Qt's start-drag distance starts it, release submits,
// Escape cancels, a release before the start is a click -- and submits ONE
// exchange-zone-keys. Whether that would be refused is
// ssamplerexchange::plan, the function the verb applies.

bool SSamplerViewBase::beginSoundDrag( const QPoint &pos )
{
    QString why;
    const int key = soundKeyAt( pos, &why );
    if( key < 0 ) return false;
    SSamplerProgram *prog = editor_->program();
    if( !prog || prog->model().zonesCoveringKey( key ).empty() ) return false;   // no sound to drag
    sound_         = SoundDrag();
    sound_.active  = true;
    sound_.fromKey = key;
    sound_.toKey   = key;
    sound_.press   = pos;
    sound_.last    = pos;
    return true;
}

void SSamplerViewBase::moveSoundDrag_( const QPoint &pos )
{
    sound_.last = pos;
    if( !sound_.started &&
        ( pos - sound_.press ).manhattanLength() >= QApplication::startDragDistance() ) {
        sound_.started = true;
        setCursor( Qt::ClosedHandCursor );
    }
    if( !sound_.started ) return;
    QString why;
    sound_.toKey = soundKeyAt( pos, &why );
    if( why.isEmpty() && sound_.toKey >= 0 && sound_.toKey != sound_.fromKey ) {
        SSamplerProgram *prog = editor_->program();
        if( !prog ) {
            why = tr( "The instrument has no program." );
        } else {
            const ssamplerexchange::Plan p =
                ssamplerexchange::plan( prog->model(), sound_.fromKey, sound_.toKey );
            if( !p.ok ) {
                why = p.why;
                if( !why.isEmpty() ) why[0] = why[0].toUpper();
                why += tr( "; nothing changed." );
            }
        }
    }
    sound_.why = why;
    showDragWhy_( why );
    update();
}

void SSamplerViewBase::releaseSoundDrag_( const QPoint &pos )
{
    const SoundDrag d = sound_;
    sound_ = SoundDrag();
    unsetCursor();
    hoverCursor_( pos );
    update();
    if( !d.started ) {
        // A CLICK on a sound: what a plain click there does.
        showDragWhy_( QString() );
        clickAt( d.press );
        return;
    }
    if( !d.why.isEmpty() ) {   // refused: the reason stays on the status line
        shownWhy_.clear();
        editor_->setStatus( d.why );
        return;
    }
    showDragWhy_( QString() );
    if( d.toKey < 0 || d.toKey == d.fromKey ) return;   // nowhere, or back where it began
    QString why;
    const QString xml = QStringLiteral( "<exchange-zone-keys fromKey=\"%1\" toKey=\"%2\"/>" )
                            .arg( d.fromKey )
                            .arg( d.toKey );
    if( !editor_->submitVerbXml( xml, 0, &why ) ) editor_->setStatus( why );
}

void SSamplerViewBase::cancelSoundDrag_()
{
    const QPoint last = sound_.last;
    sound_ = SoundDrag();
    showDragWhy_( QString() );
    unsetCursor();
    hoverCursor_( last );
    update();
}

QString SSamplerViewBase::describeSoundDrag() const
{
    if( !sound_.active ) return QString();
    const QString state = !sound_.started          ? QStringLiteral( "armed" )
                          : !sound_.why.isEmpty() ? QStringLiteral( "refused" )
                                                  : QStringLiteral( "dragging" );
    return QStringLiteral( "%1:%2>%3:%4" )
        .arg( soundViewName() )
        .arg( sound_.fromKey )
        .arg( sound_.toKey )
        .arg( state );
}

ssamplerzones::ZoneInfo SSamplerViewBase::previewOf( const ssamplerzones::ZoneInfo &z ) const
{
    // The preview shows only a drag that would be applied: a refused one
    // leaves the zone where it is (the status line says why).
    if( !drag_.active || !drag_.started || !drag_.why.isEmpty() || z.id != drag_.zone ) return z;
    return ssampleredges::withValue( z, drag_.edge, drag_.to );
}

// =============================================================== key =====

SSamplerKeyView::SSamplerKeyView( SSamplerEditor *editor, QWidget *parent )
    : SSamplerViewBase( editor, parent )
{
    setFixedSize( SSamplerEditor::keyViewSize() );
    setMouseTracking( true );   // the resize cursor over an edge (QBX-379)
}

bool SSamplerKeyView::edgeSurface( ssampleredges::Surface *s ) const
{
    *s = ssampleredges::Surface::Key;
    return true;
}

QPoint SSamplerKeyView::keyCentre( int key )
{
    return QPoint( key * kKeyWidth + kKeyWidth / 2, kKeysTop + 40 );
}

int SSamplerKeyView::keyAt( const QPoint &pos )
{
    const int k = pos.x() / kKeyWidth;
    return ( pos.x() >= 0 && k >= 0 && k <= 127 ) ? k : -1;
}

void SSamplerKeyView::paintEvent( QPaintEvent * )
{
    QPainter p( this );
    const QPalette &pal = palette();
    p.fillRect( rect(), pal.color( QPalette::Base ) );

    // Octave labels: C of every octave.
    p.setPen( pal.color( QPalette::Text ) );
    QFont f = font();
    f.setPointSizeF( std::max( 6.0, f.pointSizeF() * 0.8 ) );
    p.setFont( f );
    for( int k = 0; k <= 127; k += 12 )
        p.drawText( QRect( k * kKeyWidth, 0, 12 * kKeyWidth, kZoneTop ),
                    Qt::AlignLeft | Qt::AlignVCenter, ssamplerzones::keyName( k ) );

    // The zones, one bar per zone, stacked into rows.
    const QVector<ssamplerzones::ZoneInfo> zones = zonesOf( editor_ );
    const QVector<std::uint32_t> sel = editor_->selectedZones();
    for( int i = 0; i < zones.size(); ++i ) {
        const ssamplerzones::ZoneInfo z = previewOf( zones[i] );   // a drag's local preview
        const int row = i % kZoneRows;
        const QRect r( z.keyLo * kKeyWidth, kZoneTop + row * kZoneRow,
                       ( z.keyHi - z.keyLo + 1 ) * kKeyWidth - 1, kZoneRow - 2 );
        const bool selected = sel.contains( z.id );
        p.fillRect( r, selected ? pal.color( QPalette::Highlight ) : pal.color( QPalette::Mid ) );
        // The root key, a tick: drawn wherever it is, outside the bar too
        // (the core ties rootKey to no range; QBX-379), so it can be grabbed.
        const bool inside = z.rootKey >= z.keyLo && z.rootKey <= z.keyHi;
        p.setPen( selected && inside ? pal.color( QPalette::HighlightedText ) : pal.color( QPalette::Text ) );
        const int rx = z.rootKey * kKeyWidth + kKeyWidth / 2;
        p.drawLine( rx, r.top(), rx, r.bottom() );
    }

    // The keyboard.
    const QSet<int> held = editor_->heldKeys();
    const int keysH = height() - kKeysTop;
    for( int k = 0; k <= 127; ++k ) {
        const QRect r( k * kKeyWidth, kKeysTop, kKeyWidth - 1, keysH - 1 );
        QColor c = isBlackKey( k ) ? pal.color( QPalette::Text ) : pal.color( QPalette::Window );
        if( held.contains( k ) ) c = pal.color( QPalette::Highlight );
        p.fillRect( r, c );
        if( k % 12 == 0 ) {
            p.setPen( pal.color( QPalette::Dark ) );
            p.drawLine( r.left(), kKeysTop, r.left(), height() );
        }
    }

    // A sound drag in progress (QBX-393): the key it came from and the key it
    // would land on, outlined.
    const SoundDrag &sd = soundDrag();
    if( sd.active && sd.started ) {
        QPen pen( pal.color( QPalette::Highlight ) );
        pen.setWidth( 2 );
        p.setPen( pen );
        p.setBrush( Qt::NoBrush );
        p.drawRect( QRect( sd.fromKey * kKeyWidth, kKeysTop, kKeyWidth - 1, keysH - 1 ) );
        if( sd.toKey >= 0 && sd.why.isEmpty() )
            p.fillRect( QRect( sd.toKey * kKeyWidth, kKeysTop, kKeyWidth - 1, keysH - 1 ),
                        pal.color( QPalette::Highlight ) );
    }
}

void SSamplerKeyView::mousePressEvent( QMouseEvent *e )
{
    if( e->button() != Qt::LeftButton ) return;
    const QPoint pos = e->position().toPoint();
    // A press on a bar's edge or root marker starts a drag, not a selection.
    if( beginEdgeDrag( pos ) ) return;
    // A press on a key a zone covers arms a SOUND drag (QBX-393): the click
    // that selects comes on release, unless it became a drag.
    if( beginSoundDrag( pos ) ) return;
    clickAt( pos );
}

int SSamplerKeyView::soundKeyAt( const QPoint &pos, QString * ) const
{
    return rect().contains( pos ) ? keyAt( pos ) : -1;
}

void SSamplerKeyView::clickAt( const QPoint &pos )
{
    const int key = keyAt( pos );
    if( key < 0 ) return;
    selectZones( editor_, zonesOnKey( editor_, key ) );
}

bool SSamplerKeyView::menuTargetAt( const QPoint &pos, SSamplerProgram::View *view, int *key,
                                    int *vel, QVector<std::uint32_t> *pointed ) const
{
    *view = SSamplerProgram::View::Key;
    *key  = keyAt( pos );
    *vel  = -1;
    if( *key >= 0 ) *pointed = zonesOnKey( editor_, *key );
    return true;
}

bool SSamplerKeyView::dropTargetAt( const QPoint &pos, int *key, std::uint32_t *zone ) const
{
    const int k = keyAt( pos );
    if( k < 0 ) return false;
    *key  = k;
    *zone = 0;
    return true;
}

// =============================================================== pad =====

SSamplerPadView::SSamplerPadView( SSamplerEditor *editor, QWidget *parent )
    : SSamplerViewBase( editor, parent )
{
    setFixedSize( SSamplerEditor::padViewSize() );
    banks_ = new QButtonGroup( this );
    banks_->setExclusive( true );
    for( int b = 0; b < SSamplerProgram::kPadBanks; ++b ) {
        auto *btn = new QPushButton( QString( QChar( 'A' + b ) ), this );
        btn->setObjectName( QStringLiteral( "bank%1" ).arg( b ) );
        btn->setCheckable( true );
        btn->setToolTip( tr( "Bank %1" ).arg( QChar( 'A' + b ) ) );
        btn->setGeometry( kGap + b * 64, kGap, 56, 30 );
        banks_->addButton( btn, b );
        bankButton_[b] = btn;
        connect( btn, &QPushButton::clicked, this, [this, b]() {
            SSamplerProgram *prog = editor_->program();
            const int pad = prog ? prog->pad() : 0;
            // The pad stays where it is when it exists in the new bank; a
            // bank-5 switch from pad 12..15 (n 92..95, keyless without a
            // row) falls back to pad 0 rather than being refused.
            const bool keeps = prog ? prog->padExists( b, pad ) : ( b < 5 || pad < 12 );
            QString why;
            if( !editor_->submitVerbXml(
                    QStringLiteral( "<set-sampler-view padBank=\"%1\" pad=\"%2\"/>" )
                        .arg( b ).arg( keeps ? pad : 0 ),
                    0, &why ) )
                editor_->setStatus( why );
        } );
    }
}

QRect SSamplerPadView::cellRect( int pad )
{
    const int col = pad % 4;
    const int row = 3 - pad / 4;   // pad 0 bottom left
    return QRect( kGap + col * ( kCell + kGap ), kGridTop + row * ( kCell + kGap ), kCell, kCell );
}

int SSamplerPadView::padAt( const QPoint &pos )
{
    for( int p = 0; p < SSamplerProgram::kPadsPerBank; ++p )
        if( cellRect( p ).contains( pos ) ) return p;
    return -1;
}

bool SSamplerPadView::clickBank( int bank )
{
    if( bank < 0 || bank >= SSamplerProgram::kPadBanks ) return false;
    bankButton_[bank]->click();
    return true;
}

void SSamplerPadView::refreshFromModel()
{
    SSamplerProgram *prog = editor_->program();
    const int bank = prog ? prog->padBank() : 0;
    if( QAbstractButton *b = banks_->button( bank ) ) b->setChecked( true );
    update();
}

void SSamplerPadView::paintEvent( QPaintEvent * )
{
    QPainter p( this );
    const QPalette &pal = palette();
    p.fillRect( rect(), pal.color( QPalette::Window ) );
    SSamplerProgram *prog = editor_->program();
    const twSamplerProgramModel *m = modelOf( editor_ );
    const twSamplerProgramModel empty;
    const twSamplerProgramModel &model = m ? *m : empty;
    const int bank = prog ? prog->padBank() : 0;
    const int selPad = prog ? prog->pad() : 0;
    for( int pad = 0; pad < SSamplerProgram::kPadsPerBank; ++pad ) {
        const QRect r = cellRect( pad );
        const int key = model.padKey( SSamplerProgram::padNumberOf( bank, pad ) );
        const bool selected = ( pad == selPad );
        if( key < 0 ) {
            p.setPen( pal.color( QPalette::Mid ) );
            p.drawRect( r.adjusted( 0, 0, -1, -1 ) );
            continue;
        }
        p.fillRect( r, selected ? pal.color( QPalette::Highlight ) : pal.color( QPalette::Button ) );
        p.setPen( selected ? pal.color( QPalette::HighlightedText ) : pal.color( QPalette::ButtonText ) );
        const int zonesOnKey = (int) model.zonesCoveringKey( key ).size();
        const QString text =
            QStringLiteral( "%1%2\n%3\n%4" )
                .arg( QChar( 'A' + bank ) )
                .arg( pad + 1, 2, 10, QLatin1Char( '0' ) )
                .arg( ssamplerzones::keyName( key ) )
                .arg( zonesOnKey == 0 ? tr( "empty" )
                                      : ( zonesOnKey == 1 ? tr( "1 zone" )
                                                          : tr( "%1 zones" ).arg( zonesOnKey ) ) );
        p.drawText( r, Qt::AlignCenter, text );
        if( editor_->heldKeys().contains( key ) ) {
            QPen pen( pal.color( QPalette::Highlight ) );
            pen.setWidth( 3 );
            p.setPen( pen );
            p.drawRect( r.adjusted( 1, 1, -2, -2 ) );
        }
    }
    // A sound drag in progress (QBX-393): the pad it would land on, outlined.
    const SoundDrag &sd = soundDrag();
    if( sd.active && sd.started && sd.why.isEmpty() ) {
        const int to = padAt( sd.last );
        if( to >= 0 ) {
            QPen pen( pal.color( QPalette::Text ) );
            pen.setWidth( 3 );
            pen.setStyle( Qt::DashLine );
            p.setPen( pen );
            p.setBrush( Qt::NoBrush );
            p.drawRect( cellRect( to ).adjusted( 1, 1, -2, -2 ) );
        }
    }
}

void SSamplerPadView::mousePressEvent( QMouseEvent *e )
{
    if( e->button() != Qt::LeftButton ) return;
    const QPoint pos = e->position().toPoint();
    if( padAt( pos ) < 0 ) return;
    // A press on a pad whose key a zone covers arms a SOUND drag (QBX-393):
    // the click that selects the pad comes on release, unless it became a
    // drag.
    if( beginSoundDrag( pos ) ) return;
    clickAt( pos );
}

int SSamplerPadView::soundKeyAt( const QPoint &pos, QString *why ) const
{
    const int pad = padAt( pos );
    if( pad < 0 ) return -1;
    SSamplerProgram *prog = editor_->program();
    const int bank = prog ? prog->padBank() : 0;
    const int key = prog ? prog->model().padKey( SSamplerProgram::padNumberOf( bank, pad ) ) : -1;
    if( key < 0 && why )
        *why = tr( "Pad %1%2 has no key, so it holds no sound; nothing changed." )
                   .arg( QChar( 'A' + bank ) )
                   .arg( pad + 1, 2, 10, QLatin1Char( '0' ) );
    return key;
}

void SSamplerPadView::clickAt( const QPoint &pos )
{
    const int pad = padAt( pos );
    if( pad < 0 ) return;
    SSamplerProgram *prog = editor_->program();
    const int bank = prog ? prog->padBank() : 0;
    QString why;
    if( !editor_->submitVerbXml( QStringLiteral( "<set-sampler-view padBank=\"%1\" pad=\"%2\"/>" )
                                     .arg( bank ).arg( pad ),
                                 0, &why ) )
        editor_->setStatus( why );
}

bool SSamplerPadView::dropTargetAt( const QPoint &pos, int *key, std::uint32_t *zone ) const
{
    const int pad = padAt( pos );
    if( pad < 0 ) return false;
    SSamplerProgram *prog = editor_->program();
    const twSamplerProgramModel empty;
    const twSamplerProgramModel &model = prog ? prog->model() : empty;
    const int k = model.padKey( SSamplerProgram::padNumberOf( prog ? prog->padBank() : 0, pad ) );
    if( k < 0 ) return false;
    *key  = k;
    *zone = 0;
    return true;
}

// =============================================================== map =====

SSamplerMapView::SSamplerMapView( SSamplerEditor *editor, QWidget *parent )
    : SSamplerViewBase( editor, parent )
{
    setFixedSize( SSamplerEditor::mapViewSize() );
    setMouseTracking( true );   // the resize cursor over an edge (QBX-280, QBX-379)
}

bool SSamplerMapView::edgeSurface( ssampleredges::Surface *s ) const
{
    *s = ssampleredges::Surface::Map;
    return true;
}

QPoint SSamplerMapView::pointFor( int key, int vel )
{
    return QPoint( kLeft + key * kKeyW + kKeyW / 2, kTop + ( 127 - vel ) * kVelH + kVelH / 2 );
}

bool SSamplerMapView::cellAt( const QPoint &pos, int *key, int *vel )
{
    const int x = pos.x() - kLeft;
    const int y = pos.y() - kTop;
    if( x < 0 || y < 0 ) return false;
    const int k = x / kKeyW;
    const int v = 127 - y / kVelH;
    if( k > 127 || v < 0 ) return false;
    *key = k;
    *vel = v;
    return true;
}

void SSamplerMapView::paintEvent( QPaintEvent * )
{
    QPainter p( this );
    const QPalette &pal = palette();
    p.fillRect( rect(), pal.color( QPalette::Window ) );
    const QRect grid( kLeft, kTop, 128 * kKeyW, 128 * kVelH );
    p.fillRect( grid, pal.color( QPalette::Base ) );

    // Axes: octaves along the bottom, velocity 0/64/127 on the left.
    p.setPen( pal.color( QPalette::Text ) );
    QFont f = font();
    f.setPointSizeF( std::max( 6.0, f.pointSizeF() * 0.8 ) );
    p.setFont( f );
    for( int k = 0; k <= 127; k += 12 ) {
        p.drawText( QRect( kLeft + k * kKeyW, grid.bottom() + 2, 12 * kKeyW, 20 ),
                    Qt::AlignLeft | Qt::AlignTop, ssamplerzones::keyName( k ) );
        p.setPen( pal.color( QPalette::Midlight ) );
        p.drawLine( kLeft + k * kKeyW, kTop, kLeft + k * kKeyW, grid.bottom() );
        p.setPen( pal.color( QPalette::Text ) );
    }
    for( int v : { 0, 64, 127 } )
        p.drawText( QRect( 0, pointFor( 0, v ).y() - 8, kLeft - 4, 16 ),
                    Qt::AlignRight | Qt::AlignVCenter, QString::number( v ) );

    const QVector<ssamplerzones::ZoneInfo> zones = zonesOf( editor_ );
    const QVector<std::uint32_t> sel = editor_->selectedZones();
    for( const ssamplerzones::ZoneInfo &drawn : zones ) {
        const ssamplerzones::ZoneInfo z = previewOf( drawn );   // a drag's local preview
        const QRect r( kLeft + z.keyLo * kKeyW, kTop + ( 127 - z.velHi ) * kVelH,
                       ( z.keyHi - z.keyLo + 1 ) * kKeyW, ( z.velHi - z.velLo + 1 ) * kVelH );
        const bool selected = sel.contains( z.id );
        QColor fill = selected ? pal.color( QPalette::Highlight ) : pal.color( QPalette::Mid );
        fill.setAlpha( 150 );
        p.fillRect( r, fill );
        p.setPen( pal.color( QPalette::Text ) );
        p.drawRect( r.adjusted( 0, 0, -1, -1 ) );
        // THE VELOCITY GAPS (DESIGN §2): hatched, outlined in the bright text
        // colour so a gap reads on any theme.
        for( const auto &g : z.gaps ) {
            const QRect gr( r.left(), kTop + ( 127 - g.second ) * kVelH, r.width(),
                            ( g.second - g.first + 1 ) * kVelH );
            p.fillRect( gr, QBrush( pal.color( QPalette::BrightText ), Qt::BDiagPattern ) );
            p.setPen( pal.color( QPalette::BrightText ) );
            p.drawRect( gr.adjusted( 0, 0, -1, -1 ) );
        }
        p.setPen( selected ? pal.color( QPalette::HighlightedText ) : pal.color( QPalette::Text ) );
        p.drawText( r.adjusted( 2, 1, -1, -1 ), Qt::AlignLeft | Qt::AlignTop, QString::number( z.id ) );
    }
}

void SSamplerMapView::mousePressEvent( QMouseEvent *e )
{
    if( e->button() != Qt::LeftButton ) return;
    const QPoint pos = e->position().toPoint();
    // A press on a rectangle's key or velocity edge starts a drag, not a
    // selection.
    if( beginEdgeDrag( pos ) ) return;
    clickAt( pos );
}

void SSamplerMapView::clickAt( const QPoint &pos )
{
    int key = 0, vel = 0;
    if( !cellAt( pos, &key, &vel ) ) return;
    selectZones( editor_, zonesOnCell( editor_, key, vel ) );
}

bool SSamplerMapView::menuTargetAt( const QPoint &pos, SSamplerProgram::View *view, int *key,
                                    int *vel, QVector<std::uint32_t> *pointed ) const
{
    *view = SSamplerProgram::View::Map;
    int k = 0, v = 0;
    if( cellAt( pos, &k, &v ) ) {
        *key     = k;
        *vel     = v;
        *pointed = zonesOnCell( editor_, k, v );
    } else {
        // Outside the grid (the axes): a menu, with no key and no zone.
        *key = -1;
        *vel = -1;
    }
    return true;
}

bool SSamplerMapView::dropTargetAt( const QPoint &pos, int *key, std::uint32_t *zone ) const
{
    int k = 0, v = 0;
    if( !cellAt( pos, &k, &v ) ) return false;
    // On a zone rectangle: that zone (the first that holds the point, in
    // program order); on empty grid: the key, as the Key view takes it.
    for( const ssamplerzones::ZoneInfo &z : zonesOf( editor_ ) )
        if( z.covers( k, v ) ) {
            *key  = -1;
            *zone = z.id;
            return true;
        }
    *key  = k;
    *zone = 0;
    return true;
}

// ============================================================== zone =====

namespace {

struct KnobSpec {
    const char *attr;
    const char *label;
};

const KnobSpec kAmp[]      = { { "level", "Level" }, { "pan", "Pan" }, { "tune", "Tune" } };
const KnobSpec kDrive[]    = { { "drive", "Drive" }, { "driveMix", "Mix" } };
const KnobSpec kFilter[]   = { { "cutoff", "Cutoff" }, { "resonance", "Reso" },
                               { "filterEnvAmount", "Env amt" }, { "filterKeyTrack", "Key trk" } };
const KnobSpec kEnvelope[] = { { "attack", "Attack" }, { "hold", "Hold" }, { "decay", "Decay" },
                               { "sustain", "Sustain" }, { "release", "Release" } };
const KnobSpec kLayer[]    = { { "level", "Level" }, { "tune", "Tune" }, { "pan", "Pan" } };

constexpr int kTicks = 1000;

QString formatValue( double v, bool integer, const QString &zeroText = QString() )
{
    if( integer ) {
        const long long n = std::llround( v );
        if( n == 0 && !zeroText.isEmpty() ) return zeroText;
        return QString::number( n );
    }
    return QString::number( v, 'g', 4 );
}

}  // namespace

SSamplerZoneView::SSamplerZoneView( SSamplerEditor *editor, QWidget *parent )
    : SSamplerViewBase( editor, parent )
{
    setFixedSize( SSamplerEditor::zoneViewSize() );
    auto *outer = new QVBoxLayout( this );
    outer->setContentsMargins( 8, 6, 8, 6 );
    outer->setSpacing( 4 );
    header_ = new QLabel( this );
    header_->setObjectName( QStringLiteral( "zoneHeader" ) );
    outer->addWidget( header_ );
    auto *grid = new QGridLayout;
    grid->setHorizontalSpacing( 6 );
    grid->setVerticalSpacing( 2 );
    outer->addLayout( grid );
    outer->addStretch( 1 );

    auto addKnob = [this, grid]( int row, int col, const QString &id, bool layer, int layerIndex,
                                 const char *attr, const QString &label,
                                 const QString &zeroText = QString() ) {
        Knob k;
        k.zeroText   = zeroText;
        k.id         = id;
        k.layer      = layer;
        k.layerIndex = layerIndex;
        k.attr       = QString::fromLatin1( attr );
        const twSamplerScope scope = layer ? twSamplerScope::Layer : twSamplerScope::Zone;
        twSamplerProgramModel::paramRange( scope, attr, &k.lo, &k.hi );
        k.integer  = twSamplerProgramModel::paramIsInteger( scope, attr );
        k.logScale = ( k.attr == QLatin1String( "cutoff" ) && k.lo > 0.0 );
        auto *cell = new QWidget( this );
        auto *v    = new QVBoxLayout( cell );
        v->setContentsMargins( 0, 0, 0, 0 );
        v->setSpacing( 0 );
        auto *name = new QLabel( label, cell );
        name->setAlignment( Qt::AlignHCenter );
        k.dial = new QDial( cell );
        k.dial->setObjectName( id );
        k.dial->setFixedSize( 40, 40 );
        k.dial->setRange( 0, ( k.integer && k.hi - k.lo <= kTicks ) ? int( k.hi - k.lo ) : kTicks );
        k.dial->setToolTip( id );
        k.value = new QLabel( cell );
        k.value->setAlignment( Qt::AlignHCenter );
        v->addWidget( name );
        v->addWidget( k.dial, 0, Qt::AlignHCenter );
        v->addWidget( k.value );
        grid->addWidget( cell, row, col );
        const int index = knobs_.size();
        knobs_.append( k );
        connect( k.dial, &QDial::valueChanged, this, [this, index]() { onDial_( index ); } );
        // THE GESTURE (QBX-206): a token minted on press stamps every action of
        // the drag, so set-zone's mergeKey folds the drag into ONE undo step;
        // released, the next drag is a step of its own.
        connect( k.dial, &QDial::sliderPressed, this,
                 [this, index]() { knobs_[index].gesture = SAction::newGesture(); } );
        connect( k.dial, &QDial::sliderReleased, this,
                 [this, index]() { knobs_[index].gesture = 0; } );
    };

    auto rowLabel = [this, grid]( int row, const QString &text ) {
        auto *l = new QLabel( text, this );
        l->setAlignment( Qt::AlignRight | Qt::AlignVCenter );
        grid->addWidget( l, row, 0 );
    };

    int row = 0;
    rowLabel( row, tr( "Amp" ) );
    for( int i = 0; i < 3; ++i )
        addKnob( row, 1 + i, QStringLiteral( "zone.%1" ).arg( kAmp[i].attr ), false, 0, kAmp[i].attr,
                 tr( kAmp[i].label ) );
    ++row;
    rowLabel( row, tr( "Drive" ) );
    for( int i = 0; i < 2; ++i )
        addKnob( row, 1 + i, QStringLiteral( "zone.%1" ).arg( kDrive[i].attr ), false, 0,
                 kDrive[i].attr, tr( kDrive[i].label ) );
    ++row;
    rowLabel( row, tr( "Filter" ) );
    for( int i = 0; i < 4; ++i )
        addKnob( row, 1 + i, QStringLiteral( "zone.%1" ).arg( kFilter[i].attr ), false, 0,
                 kFilter[i].attr, tr( kFilter[i].label ) );
    ++row;
    rowLabel( row, tr( "Envelope" ) );
    for( int i = 0; i < 5; ++i )
        addKnob( row, 1 + i, QStringLiteral( "zone.%1" ).arg( kEnvelope[i].attr ), false, 0,
                 kEnvelope[i].attr, tr( kEnvelope[i].label ) );
    ++row;
    rowLabel( row, tr( "Layers" ) );
    for( int l = 0; l < 4; ++l )
        for( int i = 0; i < 3; ++i )
            addKnob( row, 1 + l * 3 + i, QStringLiteral( "layer%1.%2" ).arg( l + 1 ).arg( kLayer[i].attr ),
                     true, l, kLayer[i].attr,
                     tr( "L%1 %2" ).arg( l + 1 ).arg( tr( kLayer[i].label ) ) );
    // THE CHOKE GROUP (QBX-352), in the Amp row's spare columns: an integer
    // knob over the core's 0..127, one step per group, 0 shown as "Off". It
    // edits through set-zone like every zone knob (selected scope, one drag
    // one undo step, an overlay edit on a library instance). Added LAST so it
    // is appended to describeKnobs(), never inserted into it.
    addKnob( 0, 5, QStringLiteral( "zone.choke" ), false, 0, "choke", tr( "Choke" ), tr( "Off" ) );
    refreshFromModel();
}

int SSamplerZoneView::ticksFor_( const Knob &k, double v ) const
{
    const int n = k.dial->maximum();
    if( k.hi <= k.lo || n <= 0 ) return 0;
    v = std::clamp( v, k.lo, k.hi );
    double t;
    if( k.logScale ) t = std::log( v / k.lo ) / std::log( k.hi / k.lo );
    else             t = ( v - k.lo ) / ( k.hi - k.lo );
    return (int) std::lround( t * n );
}

double SSamplerZoneView::valueFor_( const Knob &k, int ticks ) const
{
    const int n = k.dial->maximum();
    const double t = n > 0 ? double( ticks ) / n : 0.0;
    double v = k.logScale ? k.lo * std::pow( k.hi / k.lo, t ) : k.lo + t * ( k.hi - k.lo );
    if( k.integer ) v = std::round( v );
    return v;
}

void SSamplerZoneView::refreshFromModel()
{
    applying_ = true;
    const twSamplerProgramModel *m = modelOf( editor_ );
    const QVector<std::uint32_t> sel = editor_->selectedZones();
    shownZone_ = ( m && !sel.isEmpty() ) ? sel.first() : 0;
    std::vector<std::uint32_t> layers;
    if( shownZone_ ) layers = m->layerIds( shownZone_ );
    if( !shownZone_ ) {
        header_->setText( tr( "No zone selected: hold a key, or click a zone in the Key or Map view." ) );
    } else {
        const ssamplerzones::ZoneInfo *zi = nullptr;
        const QVector<ssamplerzones::ZoneInfo> zones = ssamplerzones::zones( *m );
        for( const auto &z : zones )
            if( z.id == shownZone_ ) zi = &z;
        QString text = tr( "Zone %1" ).arg( shownZone_ );
        if( zi )
            text += tr( "   keys %1 to %2, velocity %3 to %4" )
                        .arg( ssamplerzones::keyName( zi->keyLo ), ssamplerzones::keyName( zi->keyHi ) )
                        .arg( zi->velLo )
                        .arg( zi->velHi );
        if( sel.size() > 1 ) text += tr( "   (%1 zones selected: the knobs set them all)" ).arg( sel.size() );
        header_->setText( text );
    }
    for( Knob &k : knobs_ ) {
        std::uint32_t target = 0;
        if( !k.layer ) target = shownZone_;
        else if( k.layerIndex < (int) layers.size() ) target = layers[k.layerIndex];
        const bool enabled = target != 0;
        k.dial->setEnabled( enabled );
        if( !enabled ) {
            k.value->setText( QStringLiteral( "-" ) );
            continue;
        }
        std::string text;
        m->value( k.layer ? twSamplerScope::Layer : twSamplerScope::Zone, target,
                  k.attr.toStdString(), &text );
        bool ok = false;
        const double v = QString::fromStdString( text ).toDouble( &ok );
        if( !ok ) continue;
        // A dial the hand holds shows the hand (its own echo would fight it).
        if( !k.dial->isSliderDown() ) k.dial->setValue( ticksFor_( k, v ) );
        k.value->setText( formatValue( v, k.integer, k.zeroText ) );
    }
    applying_ = false;
    update();
}

void SSamplerZoneView::onDial_( int index )
{
    if( applying_ || index < 0 || index >= knobs_.size() ) return;
    const Knob &k = knobs_[index];
    const twSamplerProgramModel *m = modelOf( editor_ );
    if( !m || !shownZone_ ) return;
    const double v = valueFor_( k, k.dial->value() );
    // `=` forces an ABSOLUTE value (a leading sign would be a relative edit,
    // DESIGN §2.1); QString::number is the C locale.
    const QString value = QStringLiteral( "=" ) +
                          ( k.integer ? QString::number( (long long) std::llround( v ) )
                                      : QString::number( v, 'g', 10 ) );
    QString xml;
    if( !k.layer ) {
        QVector<std::uint32_t> sel = editor_->selectedZones();
        if( sel.isEmpty() ) sel.append( shownZone_ );
        xml = QStringLiteral( "<set-zone zones=\"%1\" %2=\"%3\"/>" ).arg( idList( sel ), k.attr, value );
    } else {
        const std::vector<std::uint32_t> layers = m->layerIds( shownZone_ );
        if( k.layerIndex >= (int) layers.size() ) return;
        xml = QStringLiteral( "<set-layer layer=\"%1\" %2=\"%3\"/>" )
                  .arg( layers[k.layerIndex] )
                  .arg( k.attr, value );
    }
    k.value->setText( formatValue( v, k.integer, k.zeroText ) );
    QString why;
    if( !editor_->submitVerbXml( xml, k.gesture, &why ) ) editor_->setStatus( why );
}

QDial *SSamplerZoneView::dialFor( const QString &id ) const
{
    for( const Knob &k : knobs_ )
        if( k.id == id ) return k.dial;
    return nullptr;
}

bool SSamplerZoneView::setKnob( const QString &id, double value )
{
    for( int i = 0; i < knobs_.size(); ++i ) {
        Knob &k = knobs_[i];
        if( k.id != id ) continue;
        if( !k.dial->isEnabled() ) return false;
        const int t = ticksFor_( k, value );
        if( k.dial->value() == t ) onDial_( i );   // setValue would not emit
        else                       k.dial->setValue( t );
        return true;
    }
    return false;
}

QString SSamplerZoneView::describeKnobs() const
{
    QStringList parts;
    for( const Knob &k : knobs_ )
        parts << QStringLiteral( "%1=%2" ).arg( k.id, k.dial->isEnabled() ? k.value->text()
                                                                         : QStringLiteral( "-" ) );
    return parts.join( QLatin1Char( ',' ) );
}

// The Zone view shows the FIRST selected zone, so there is nothing to select
// first, and it has no key to pass (newZoneRange answers without a click).
bool SSamplerZoneView::menuTargetAt( const QPoint &, SSamplerProgram::View *view, int *key,
                                     int *vel, QVector<std::uint32_t> * ) const
{
    *view = SSamplerProgram::View::Zone;
    *key  = -1;
    *vel  = -1;
    return true;
}

bool SSamplerZoneView::dropTargetAt( const QPoint &, int *key, std::uint32_t *zone ) const
{
    if( !shownZone_ ) return false;
    *key  = -1;
    *zone = shownZone_;
    return true;
}
