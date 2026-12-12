#include "app/timeline/smonitorspeaker.h"

#include "app/timeline/sstatebutton.h"

#include <QFont>
#include <QPainter>
#include <QPainterPath>
#include <QPolygonF>
#include <QRectF>

SMonitorSpeaker::SMonitorSpeaker( QWidget *parent )
    : QPushButton( parent )
{
    // Checkable so that LIT is the `:checked` rule of the head's one colour
    // table; nextCheckState() keeps a click from ever flipping it.
    setCheckable( true );
    setStyleSheet( SStateButton::styleSheet( SStateButton::Kind::Monitor ) );
    setContextMenuPolicy( Qt::CustomContextMenu );
    setFocusPolicy( Qt::NoFocus );
}

void SMonitorSpeaker::setMode( STrack::MonitorMode m,
                               STrack::MonitorMode resolved )
{
    if( m == mode_ && resolved == resolved_ ) return;
    mode_     = m;
    resolved_ = resolved;
    update();
}

void SMonitorSpeaker::setLit( bool lit )
{
    if( isChecked() != lit ) setChecked( lit );
}

STrack::MonitorMode SMonitorSpeaker::nextMode( STrack::MonitorMode m )
{
    switch( m ) {
        case STrack::MonitorMode::Default: return STrack::MonitorMode::On;
        case STrack::MonitorMode::On:      return STrack::MonitorMode::Off;
        case STrack::MonitorMode::Off:     return STrack::MonitorMode::Auto;
        case STrack::MonitorMode::Auto:    return STrack::MonitorMode::Default;
    }
    return STrack::MonitorMode::Default;
}

void SMonitorSpeaker::paintEvent( QPaintEvent *e )
{
    // The face and the border, from the sheet. The button has no text.
    QPushButton::paintEvent( e );

    // The letter colour of the state being shown, off the sheet this button
    // CARRIES -- the same read-back the head's `ink=` field reports.
    const SStateButton::Painted p = SStateButton::painted( this );
    QColor ink = ( isChecked() && p.hasEngaged ) ? p.engaged.letter : p.rest.letter;
    if( !ink.isValid() ) ink = palette().buttonText().color();

    QPainter g( this );
    g.setRenderHint( QPainter::Antialiasing, true );
    // A 16-unit design box, centred and scaled to the button.
    const qreal side = qMin( width(), height() );
    g.translate( ( width() - side ) / 2.0, ( height() - side ) / 2.0 );
    g.scale( side / 16.0, side / 16.0 );

    // The speaker: a small box and its cone, left of centre so the mode mark
    // has the right-hand third.
    QPainterPath speaker;
    speaker.addRect( QRectF( 2.5, 6.0, 2.5, 4.0 ) );
    speaker.addPolygon( QPolygonF( { QPointF( 5.0, 6.0 ), QPointF( 8.5, 3.0 ),
                                     QPointF( 8.5, 13.0 ), QPointF( 5.0, 10.0 ),
                                     QPointF( 5.0, 6.0 ) } ) );
    speaker.setFillRule( Qt::WindingFill );
    g.setPen( Qt::NoPen );
    g.setBrush( ink );
    g.drawPath( speaker );

    QPen pen( ink, 1.3, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin );
    g.setPen( pen );
    g.setBrush( Qt::NoBrush );
    // DEFAULT draws the mark of the mode it resolves to, underlined: what the
    // lane will do, and that the Options default is why (QBX-141).
    const STrack::MonitorMode mark =
        ( mode_ == STrack::MonitorMode::Default ) ? resolved_ : mode_;
    if( mode_ == STrack::MonitorMode::Default )
        g.drawLine( QPointF( 10.0, 14.3 ), QPointF( 14.8, 14.3 ) );
    switch( mark ) {
        case STrack::MonitorMode::Default:   // never: resolved_ is explicit
        case STrack::MonitorMode::On:
            // Two sound waves: the input is always on its way out.
            g.drawArc( QRectF( 6.5, 5.5, 5.0, 5.0 ), -50 * 16, 100 * 16 );
            g.drawArc( QRectF( 5.5, 3.0, 8.5, 10.0 ), -50 * 16, 100 * 16 );
            break;
        case STrack::MonitorMode::Off:
            // Struck through: the input is never heard.
            g.drawLine( QPointF( 10.5, 5.5 ), QPointF( 14.5, 10.5 ) );
            g.drawLine( QPointF( 14.5, 5.5 ), QPointF( 10.5, 10.5 ) );
            break;
        case STrack::MonitorMode::Auto: {
            // An "A": the transport decides (tape machine).
            QPainterPath a;
            QFont f = font();
            f.setBold( true );
            f.setPixelSize( 8 );
            a.addText( QPointF( 9.6, 11.0 ), f, QStringLiteral( "A" ) );
            g.setPen( Qt::NoPen );
            g.setBrush( ink );
            g.drawPath( a );
            break;
        }
    }
}
