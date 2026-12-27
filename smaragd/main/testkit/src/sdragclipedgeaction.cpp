#include "app/testkit/sdragclipedgeaction.h"
#include "app/actions/sactionregistry.h"
#include "app/shell/smainwindow.h"
#include <QApplication>
#include <QDomElement>
#include <QDebug>

SDragClipEdgeAction::SDragClipEdgeAction( int track, int clip, int grabWhere,
                                          offset_t toTime, bool upperHalf,
                                          Qt::KeyboardModifiers mods )
    : track_( track ), clip_( clip ), grabWhere_( grabWhere ),
      toTime_( toTime ), upperHalf_( upperHalf ), mods_( mods )
{
}

SApplyResult SDragClipEdgeAction::apply( SProject * /*project*/ )
{
    // The arranger lives under the main window. In test mode the window is
    // built but never shown, which is fine — the gesture handlers work off the
    // view's own time/zoom mapping, not off screen geometry.
    SMainWindow *win = NULL;
    for( QWidget *w : QApplication::topLevelWidgets() ) {
        if( ( win = qobject_cast<SMainWindow*>( w ) ) ) break;
    }
    if( !win ) {
        qWarning() << "SDragClipEdgeAction: no main window";
        return {false, nullptr};
    }
    if( !win->dragClipEdge( track_, clip_, grabWhere_, toTime_, upperHalf_, mods_,
                            phase_ ) ) {
        if( phase_ == 2 || phase_ == 3 )
            qWarning() << "SDragClipEdgeAction: phase=release/move but no drag is held";
        else if( phase_ == 0 || phase_ == 1 )
            qWarning() << "SDragClipEdgeAction: no clip at track" << track_
                       << "index" << clip_ << "(or a drag is still held)";
        return {false, nullptr};
    }
    // The drag submits its own SResizeClipAction on release; undoing that is
    // what reverses this gesture.
    return {true, nullptr};
}

void SDragClipEdgeAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "track", track_ );
    elem.setAttribute( "clip", clip_ );
    if( grabWhere_ > 64 ) {
        elem.setAttribute( "edge", "loopmarker" );
        elem.setAttribute( "marker", grabWhere_ - 64 );
    } else
    elem.setAttribute( "edge", grabWhere_ == 1 ? "end"
                             : grabWhere_ == 2 ? "body"
                             : grabWhere_ == 3 ? "tag"
                             : grabWhere_ == 4 ? "fadein"
                             : grabWhere_ == 5 ? "fadeout" : "start" );
    elem.setAttribute( "toTime", QString::number( (qint64) toTime_ ) );
    elem.setAttribute( "half", upperHalf_ ? "upper" : "lower" );

    QStringList mods;
    if( mods_ & Qt::ControlModifier ) mods << "ctrl";
    if( mods_ & Qt::AltModifier )     mods << "alt";
    if( mods_ & Qt::ShiftModifier )   mods << "shift";
    if( !mods.isEmpty() ) elem.setAttribute( "modifiers", mods.join( "+" ) );
    if( phase_ == 1 ) elem.setAttribute( "phase", "press-move" );
    else if( phase_ == 2 ) elem.setAttribute( "phase", "release" );
    else if( phase_ == 3 ) elem.setAttribute( "phase", "move" );
}

bool SDragClipEdgeAction::readXml( const QDomElement &elem, int /*version*/ )
{
    track_ = elem.attribute( "track", "0" ).toInt();
    clip_  = elem.attribute( "clip", "0" ).toInt();

    const QString phase = elem.attribute( "phase", "" );
    if( phase.isEmpty() )                   phase_ = 0;
    else if( phase == "press-move" )        phase_ = 1;
    else if( phase == "release" )           phase_ = 2;
    else if( phase == "move" )              phase_ = 3;
    else {
        qWarning() << "SDragClipEdgeAction::readXml: phase must be empty,"
                      " press-move, move or release, got" << phase;
        return false;
    }

    QString edge = elem.attribute( "edge", "end" );
    bool ok0 = false;
    if( edge == "end" )       grabWhere_ = 1;
    else if( edge == "start") grabWhere_ = 0;
    else if( edge == "body" ) grabWhere_ = 2;
    else if( edge == "tag" )  grabWhere_ = 3;   // proposal 41 D15/M7
    else if( edge == "fadein" )  grabWhere_ = 4;   // proposal 43 N5 UI
    else if( edge == "fadeout" ) grabWhere_ = 5;
    else if( edge == "loopmarker" ) {
        // QBX-491: loop boundary `marker` (1 = the first repetition's start),
        // SStdMixerView::GrabLoopMarker + k.
        const int k = elem.attribute( "marker", "1" ).toInt( &ok0 );
        if( !ok0 || k < 1 ) {
            qWarning() << "SDragClipEdgeAction::readXml: marker must be >= 1, got"
                       << elem.attribute( "marker" );
            return false;
        }
        grabWhere_ = 64 + k;
    }
    else {
        qWarning() << "SDragClipEdgeAction::readXml: unknown edge:" << edge;
        return false;
    }

    QString half = elem.attribute( "half", "lower" );
    if( half != "lower" && half != "upper" ) {
        qWarning() << "SDragClipEdgeAction::readXml: unknown half:" << half;
        return false;
    }
    upperHalf_ = ( half == "upper" );

    mods_ = Qt::NoModifier;
    const QString modStr = elem.attribute( "modifiers", "" ).trimmed();
    if( !modStr.isEmpty() ) {
        const QStringList parts = modStr.split( '+', Qt::SkipEmptyParts );
        for( const QString &raw : parts ) {
            const QString m = raw.trimmed().toLower();
            if( m == "ctrl" )       mods_ |= Qt::ControlModifier;
            else if( m == "alt" )   mods_ |= Qt::AltModifier;
            else if( m == "shift" ) mods_ |= Qt::ShiftModifier;
            else {
                qWarning() << "SDragClipEdgeAction::readXml: unknown modifier:" << raw;
                return false;
            }
        }
    }

    bool ok = false;
    toTime_ = (offset_t) elem.attribute( "toTime", "0" ).toLongLong( &ok );
    if( !ok || toTime_ < 0 ) {
        qWarning() << "SDragClipEdgeAction::readXml: invalid toTime:"
                   << elem.attribute( "toTime" );
        return false;
    }
    return true;
}

static const bool s_reg_dragclipedge = (
    SActionRegistry::instance().registerType(
        QStringLiteral("drag-clip-edge"),
        []{ return new SDragClipEdgeAction; }
    ), true
);

// ----------------------------------------------------------- double-click-clip

SDoubleClickClipAction::SDoubleClickClipAction( int track, int clip )
    : track_( track ), clip_( clip )
{
}

SApplyResult SDoubleClickClipAction::apply( SProject * /*project*/ )
{
    SMainWindow *win = NULL;
    for( QWidget *w : QApplication::topLevelWidgets() ) {
        if( ( win = qobject_cast<SMainWindow*>( w ) ) ) break;
    }
    if( !win ) {
        qWarning() << "SDoubleClickClipAction: no main window";
        return {false, nullptr};
    }
    if( !win->doubleClickClip( track_, clip_ ) ) {
        qWarning() << "SDoubleClickClipAction: no clip at track" << track_
                   << "index" << clip_;
        return {false, nullptr};
    }
    // Opening a dock has nothing to undo.
    return {true, nullptr};
}

void SDoubleClickClipAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "track", track_ );
    elem.setAttribute( "clip", clip_ );
}

bool SDoubleClickClipAction::readXml( const QDomElement &elem, int /*version*/ )
{
    track_ = elem.attribute( "track", "0" ).toInt();
    clip_  = elem.attribute( "clip", "0" ).toInt();
    return true;
}

static const bool s_reg_doubleclickclip = (
    SActionRegistry::instance().registerType(
        QStringLiteral("double-click-clip"),
        []{ return new SDoubleClickClipAction; }
    ), true
);
