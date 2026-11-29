#include "app/pluginui/spluginedittoggle.h"

#include "tw/core/twlog.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QEvent>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QWindow>

namespace spluginedittoggle {

namespace {

struct History {
    QPointer<QWidget> current;
    QPointer<QWidget> previous;
    // `seen` rather than a sentinel time: the clock starts at the first use,
    // so a history written relative to it can hold negative times.
    bool              seen      = false;
    std::int64_t      changedAt = 0;

    QPointer<QWidget> frontAtGesture;
    std::int64_t      gestureGap = -1;
    int               raises = 0;
};

History &history()
{
    static History h;
    return h;
}

QElapsedTimer &clock()
{
    static QElapsedTimer t;
    if( !t.isValid() ) t.start();
    return t;
}

// The top-level WIDGET a focus window belongs to, or null when the window is
// none of ours (a plugin's own floating window, another application's) or is a
// popup (a context menu is not something the user "has in front").
QWidget *widgetForWindow( QWindow *w )
{
    if( !w ) return nullptr;
    QWindow *top = w;
    while( top->parent() ) top = top->parent();
    const Qt::WindowType type = top->type();
    if( type == Qt::Popup || type == Qt::ToolTip ) return nullptr;
    for( QWidget *tl : QApplication::topLevelWidgets() )
        if( tl->windowHandle() == top ) return tl;
    return nullptr;
}

class InputSnapshotFilter : public QObject {
public:
    using QObject::QObject;

protected:
    bool eventFilter( QObject *watched, QEvent *e ) override
    {
        const QEvent::Type t = e->type();
        // NOT MouseButtonDblClick: the second press of a double-click arrives
        // as that, a few hundred ms after the first press activated the main
        // window, and a snapshot there would forget what was in front.
        const bool input =
            t == QEvent::MouseButtonPress ||
            ( t == QEvent::KeyPress && !static_cast<QKeyEvent *>( e )->isAutoRepeat() );
        // An ignored press propagates to the parent and passes through here
        // again, which is harmless: the same instant gives the same answer.
        // Nothing INSIDE an open popup either: the context menu's own item
        // press must not overwrite the right-press that opened it.
        if( input && watched && watched->isWidgetType() &&
            !QApplication::activePopupWidget() )
            noteGestureInput( nowMs() );   // idempotent for one instant
        return QObject::eventFilter( watched, e );
    }

};

}  // namespace

std::int64_t nowMs() { return clock().elapsed(); }

void ensureInstalled()
{
    static bool installed = false;
    if( installed || !qApp ) return;
    installed = true;
    clock();
    qApp->installEventFilter( new InputSnapshotFilter( qApp ) );
    QObject::connect( qGuiApp, &QGuiApplication::focusWindowChanged, qApp,
                      []( QWindow *w ) {
                          // A popup opening or closing is not an activation of
                          // anything the user can have in front: leave the
                          // history where it was.
                          if( w ) {
                              QWindow *top = w;
                              while( top->parent() ) top = top->parent();
                              if( top->type() == Qt::Popup || top->type() == Qt::ToolTip )
                                  return;
                          }
                          noteActivation( widgetForWindow( w ), nowMs() );
                      } );
}

void noteActivation( QWidget *window, std::int64_t atMs )
{
    History &h = history();
    QWidget *top = window ? window->window() : nullptr;
    if( top == h.current.data() && h.seen ) return;
    h.seen      = true;
    h.previous  = h.current;
    h.current   = top;
    h.changedAt = atMs;
}

QWidget *frontWindowAt( std::int64_t atMs )
{
    const History &h = history();
    if( h.seen && atMs - h.changedAt < kActivationGraceMs &&
        atMs >= h.changedAt )
        return h.previous.data();   // that activation was the press's own
    return h.current.data();
}

void noteGestureInput( std::int64_t atMs )
{
    History &h = history();
    h.frontAtGesture = frontWindowAt( atMs );
    h.gestureGap     = h.seen ? atMs - h.changedAt : -1;
    TW_LOGD( "pluginui",
             "edit toggle: input at %lld ms, last activation %lld ms before it, "
             "in front: %s",
             (long long) atMs,
             (long long) h.gestureGap,
             h.frontAtGesture ? h.frontAtGesture->metaObject()->className() : "none" );
}

QWidget *frontAtGesture() { return history().frontAtGesture.data(); }

std::int64_t gestureActivationGapMs() { return history().gestureGap; }

Decision decide( bool open, bool floating, bool inFront )
{
    if( !open )    return Decision::Open;
    if( floating ) return Decision::CloseFloating;
    if( inFront )  return Decision::Close;
    return Decision::Raise;
}

QString decisionName( Decision d )
{
    switch( d ) {
    case Decision::Open:          return QStringLiteral( "open" );
    case Decision::Close:         return QStringLiteral( "close" );
    case Decision::Raise:         return QStringLiteral( "raise" );
    case Decision::CloseFloating: return QStringLiteral( "close-floating" );
    }
    return QString();
}

void raiseWindow( QWidget *w, bool showWindow )
{
    if( !w ) return;
    ++history().raises;
    if( !showWindow ) return;   // --test-case: nothing on screen
    if( w->isMinimized() ) w->showNormal();
    else                   w->show();
    w->raise();
    w->activateWindow();
}

int raiseCount() { return history().raises; }

}  // namespace spluginedittoggle
