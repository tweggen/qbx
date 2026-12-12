#include "app/shell/sgesturewatch.h"

#include <QCoreApplication>
#include <QEvent>
#include <QMouseEvent>
#include <QWidget>

namespace {
// The dynamic property markScope() sets on a scope's root widget.
const char *const kScopeProperty = "smaragdGestureScope";
}

SGestureWatch::SGestureWatch( QObject *parent )
    : QObject( parent )
{
}

SGestureWatch &SGestureWatch::instance()
{
    // Parented to the application, so it lives exactly as long as the event
    // loop whose events it filters.
    static SGestureWatch *watch = nullptr;
    static bool installed = false;
    if( !watch ) watch = new SGestureWatch( QCoreApplication::instance() );
    if( !installed && QCoreApplication::instance() ) {
        QCoreApplication::instance()->installEventFilter( watch );
        installed = true;
    }
    return *watch;
}

void SGestureWatch::markScope( QWidget *root )
{
    if( !root ) return;
    root->setProperty( kScopeProperty, true );
    instance();   // the filter has to be in place before the first press
}

bool SGestureWatch::inScope( QObject *receiver )
{
    for( QWidget *w = qobject_cast<QWidget *>( receiver ); w;
         w = w->parentWidget() ) {
        if( w->property( kScopeProperty ).toBool() ) return true;
    }
    return false;
}

QString SGestureWatch::describe() const
{
    return QStringLiteral( "gesture=%1|began=%2|ended=%3" )
        .arg( active_ ? 1 : 0 ).arg( began_ ).arg( ended_ );
}

void SGestureWatch::end()
{
    active_ = false;
    ++ended_;
    // QUEUED (see the header): the release this came from has not reached
    // its widget yet - an event filter runs first.
    QMetaObject::invokeMethod( this, [this]() { emit gestureEnded(); },
                               Qt::QueuedConnection );
}

bool SGestureWatch::eventFilter( QObject *watched, QEvent *event )
{
    switch( event->type() ) {
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonDblClick: {
        const auto *me = static_cast<QMouseEvent *>( event );
        if( !active_ && me->button() == Qt::LeftButton && inScope( watched ) ) {
            active_ = true;
            ++began_;
        }
        break;
    }
    case QEvent::MouseButtonRelease:
    case QEvent::MouseMove: {
        // The release that lets go of the left button, wherever it lands (a
        // grab sends it to the pressed widget, a popup may take it); and a
        // hover move with the button up, for a release nobody delivered.
        const auto *me = static_cast<QMouseEvent *>( event );
        if( active_ && !( me->buttons() & Qt::LeftButton ) ) end();
        break;
    }
    default:
        break;
    }
    return QObject::eventFilter( watched, event );   // observe, never consume
}
