#ifndef APP_SHELL_SGESTUREWATCH_H
#define APP_SHELL_SGESTUREWATCH_H

#include <QObject>
#include <QString>

class QWidget;

// IS A MOUSE GESTURE UNDER WAY IN A VIEW THAT FOLLOWS THE PLAYHEAD? (QBX-142)
//
// The author's rule (convention no-autoscroll-during-drag): while ANY mouse
// drag is active in the arranger or an editor, follow-the-playhead does not
// page-flip, and on release it catches up ONCE if the playhead has left the
// view (timeline CONTRACT inv. 71). This is the one place that answers the
// first half, for every view at once.
//
// ONE SEAM, NOT ONE FLAG PER GESTURE. It is an event filter on the
// application, so it sees every mouse press before the widget it is meant for
// does. A LEFT press (or double click) on a widget inside a SCOPE - a widget
// tree a view registered with markScope(): the arranger (SStdMixerView, so its
// canvas, ruler band, track heads and automation lanes) and the event editor
// (SEventEditorDock, so its piano roll, velocity and CC lanes and its ruler) -
// starts a gesture; the release that lets go of the left button ends it,
// wherever it lands. Nothing in a view's press handler has to remember to say
// so, so a gesture added later is covered the day it is written, and a
// gesture in the editor stops the ARRANGER's flip, which a flag on the
// arranger's canvas could never see (a linked editor scrolls with it, so the
// notes would move under the pointer).
//
// A hover move with no left button held also ends a gesture: the backstop for
// a release some popup swallowed (QBX-237 kept the same one on the canvas).
//
// gestureEnded() is QUEUED: it reaches its receivers after the releasing
// widget has handled the release. A catch-up flip that ran first would scroll
// the view under a release that is still being turned into a time - the clip,
// the range end or the note would land where the pointer now points after the
// flip, not where the user let go.
class SGestureWatch : public QObject
{
    Q_OBJECT
public:
    // The one watch, installed on qApp the first time it is asked for.
    static SGestureWatch &instance();

    // Presses on `root` or anything inside it count. A dynamic property on
    // the root, so a widget detached and re-attached keeps it.
    static void markScope( QWidget *root );

    bool active() const { return active_; }

    // "gesture=<0|1>|began=<n>|ended=<n>" - for describe() seams.
    QString describe() const;

signals:
    // A gesture that began in a scope has ended. Queued (see above).
    void gestureEnded();

protected:
    bool eventFilter( QObject *watched, QEvent *event ) override;

private:
    explicit SGestureWatch( QObject *parent );
    static bool inScope( QObject *receiver );
    void end();

    bool active_ = false;
    quint64 began_ = 0;
    quint64 ended_ = 0;
};

#endif  // APP_SHELL_SGESTUREWATCH_H
