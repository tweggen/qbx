
#include <stdlib.h>
#include "app/model/suifonts.h"
#include <cmath>
#include <functional>

#include <qwidget.h>
#include <qevent.h>
#include <qpainter.h>
#include <qmenu.h>
#include <qlayout.h>
#include <qmessagebox.h>
#include <qinputdialog.h>
#include <qslider.h>
#include <qlabel.h>
#include <qlineedit.h>
#include <qpushbutton.h>
#include <QApplication>
#include <QPolygon>
#include <QSignalBlocker>
#include <QCursor>
#include <QToolTip>

#include "app/shell/sapplication.h"
#include "app/shell/smainwindow.h"
#include "app/shell/slivemonitor.h"
#include "app/shell/slivemonitor.h"
#include "app/shell/smidiinputhub.h"
#include "tw/devices/audio_input.h"
#include "app/shell/ssettings.h"
#include "app/model/sproject.h"
#include "app/objects/mixer/sstdmixer.h"
#include "app/timeline/sstdmixerview.h"
#include "app/timeline/ssubmit.h"
#include "app/timeline/slevelmeter.h"
#include "app/timeline/sfadercurve.h"
#include "app/timeline/spanscale.h"
#include "app/timeline/sstatebutton.h"
#include "app/timeline/smonitorspeaker.h"
#include "app/objects/track/strack.h"
#include "app/objects/track/srecordmode.h"
#include "app/objects/track/sliveinputactions.h"
#include "app/objects/track/sliveinputactions.h"
#include "app/model/slink.h"
#include "app/model/sobjectrenderer.h"
#include "app/model/sproject.h"
#include "app/model/ssolorules.h"
#include "app/timeline/ssmvmixercontrol.h"
#include "app/objects/track/strackcolormodifier.h"
#include "app/objects/track/ssettrackvolumeaction.h"
#include "app/objects/track/ssettrackpanaction.h"
#include "app/objects/track/seteditgroupaction.h"
#include "app/objects/track/ssettrackmuteaction.h"
#include "app/objects/track/ssettracknameaction.h"
#include "app/objects/track/ssettracksoloaction.h"
#include "app/model/seditgroups.h"
#include "app/model/sobjectpath.h"
#include "app/model/splacements.h"
#include "app/objects/track/spluginchain.h"
#include "app/objects/track/spluginslot.h"
#include "app/pluginui/spluginparamereditor.h"
#include "app/model/sobjectpath.h"
#include "app/actions/sactionhistory.h"
#include "app/objects/track/sautomationactions.h"
#include "app/shell/sautomationrecorder.h"
#include <QUndoStack>
#include <QPair>


// The fader mapping now lives in app/timeline/sfadercurve.h, because the Track
// Detail dock drives the same track volume and has to agree with this one.
// Local aliases keep the call sites below unchanged.
static inline double sliderToDB( int v )   { return sFaderToDb( v ); }
static inline int    dbToSlider( double d ) { return sDbToFader( d ); }
static const int FADER_MIN = SFADER_MIN;
static const int FADER_MAX = SFADER_MAX;

// Width of the grip strip down the left side of the control that acts as the
// track-reorder drag handle, and the pixels the pointer must travel before a
// press there turns into a drag.
static const int HANDLE_W = 12;
static const int DRAG_THRESHOLD = 4;

QSize SSMVMixerControl::sizeHint() const
{
    // The view places this head at its lane's geometry (setGeometry), so the
    // hint only has to be non-binding: report what we already are.
    return QSize( width(), height() > 0 ? height() : smv_.getTrackHeight() );
}

/**
 * Called from QSlider
 */
void SSMVMixerControl::sliderValueChanged( int value )
{
    applyVolume_( sliderToDB( value ) );
}

/**
 * Apply a new track volume (in dB), routing through the action system so it is
 * undoable and (once the engine drain goes async) coalescable. Address our track
 * by index-PATH from the root mixer. This used to scan the mixer's DIRECT
 * children for our track, which returned -1 for a track nested in a folder, so
 * a grouped lane's fader silently took the non-undoable fallback below. Same
 * resolution soloToggled() uses; the old top-level scan helper is gone, so
 * nobody can reach for it again.
 */
void SSMVMixerControl::applyVolume_( double newVolume )
{
    SStdMixer *mixer = smv_.getModel();
    const QList<int> trackPath =
        mixer ? strackpath::pathOf( mixer, &tk_ ) : QList<int>();
    // pathOf() returns {} for "the root itself" as well as "not found", but tk_
    // is an STrack and can never BE the root, so empty means unresolvable.
    if( !trackPath.isEmpty() ) {
        // A Touch/Latch/Write pass buffers on the UI thread and commits ONE
        // set-automation-points when the gesture ends (proposal 37 P6, D5) - so
        // a fader drag during playback must NOT submit an action per tick.
        SAutomationRecorder::Target t;
        t.ownerPath = trackPath;
        t.target = QStringLiteral( "self:Volume" );
        if( SApplication::app().isPlaying()
            && SApplication::app().automationRecorder().writeTick(
                   t, newVolume,
                   smv_.contentView() ? smv_.contentView()->localLocatorPos()
                                      : SApplication::app().playheadEditPos() ) )
            return;
        SSetTrackVolumeAction *act =
            new SSetTrackVolumeAction( trackPath, newVolume );
        act->setGesture( volumeGesture_ );
        stimeline::submitActive( act );
    } else {
        tk_.setVolume( newVolume );
        // Direct mutation doesn't go through actions, so invalidate caches manually
        // (asset captures need to reflect volume changes).
        if( SProject *p = SApplication::app().getCurrentProject() )
            p->notifyArrangementChanged();
    }
}

/**
 * THE PAN TWIN OF applyVolume_ (proposal 49 M4).
 *
 * Split out of the slider handler for the reason `applyVolumeDb` is: the
 * double-click reset must commit EXACTLY `SPAN_DEFAULT` (0.0), the value that
 * does no arithmetic at all (D5), and it must not have to go looking for that
 * number in an integer tick.
 *
 * Unlike the fader this mount offers the value to the automation recorder AND
 * has a Read-family display, so the two halves of proposal 37 P6's rule apply
 * to pan exactly as they do to volume.
 */
void SSMVMixerControl::applyPan_( double newPan )
{
    SStdMixer *mixer = smv_.getModel();
    const QList<int> trackPath =
        mixer ? strackpath::pathOf( mixer, &tk_ ) : QList<int>();
    if( !trackPath.isEmpty() ) {
        SAutomationRecorder::Target t;
        t.ownerPath = trackPath;
        t.target = QStringLiteral( "self:Pan" );
        if( SApplication::app().isPlaying()
            && SApplication::app().automationRecorder().writeTick(
                   t, newPan,
                   smv_.contentView() ? smv_.contentView()->localLocatorPos()
                                      : SApplication::app().playheadEditPos() ) )
            return;
        SSetTrackPanAction *act = new SSetTrackPanAction( trackPath, newPan );
        act->setGesture( panGesture_ );
        stimeline::submitActive( act );
    } else {
        tk_.setPan( newPan );
        if( SProject *p = SApplication::app().getCurrentProject() )
            p->notifyArrangementChanged();
    }
}

void SSMVMixerControl::setPanSliderSilently( double p )
{
    if( !qPan_ ) return;
    const bool was = qPan_->blockSignals( true );
    qPan_->setValue( sPanToTick( p ) );
    qPan_->blockSignals( was );
    if( qPanLabel_ ) qPanLabel_->setText( sPanText( p ) );
}

/**
 * PAN IS DEFINED FOR TWO CHANNELS ONLY (49 D1) and the conductor lane refuses
 * it (D2). `SSetTrackPanAction` refuses both, loudly — so a control that stayed
 * live would offer a gesture whose only outcome is a warning in the log. It is
 * DISABLED with a tooltip naming which of the two reasons applies, the same
 * discipline every other announced bound in this tree follows.
 */
void SSMVMixerControl::syncPanEnabled()
{
    if( !qPan_ ) return;
    SProject *proj = SApplication::app().getCurrentProject();
    const int channels = proj ? proj->channels() : 2;
    const bool conductor = tk_.systemRole() == SSystemRole::Conductor;
    const bool ok = ( channels == 2 ) && !conductor;
    qPan_->setEnabled( ok );
    if( qPanLabel_ ) qPanLabel_->setEnabled( ok );
    if( conductor )
        qPan_->setToolTip( tr( "The conductor lane carries no audio, so it "
                               "cannot be panned." ) );
    else if( channels != 2 )
        qPan_->setToolTip( tr( "Pan is defined for 2 channels only; this "
                               "project is %1-channel." ).arg( channels ) );
    else
        qPan_->setToolTip( tr( "Pan: %1\n"
                               "Double-click to centre." )
                               .arg( sPanText( tk_.getPan() ) ) );
}

/**
 * The fader's counterpart to syncPanEnabled(), for the same reason: the
 * conductor lane carries no audio, so a fader there would move and never be
 * heard (QBX-114). Volume has only the one bound, unlike pan, which is also
 * undefined away from width 2 -- hence one branch rather than two.
 */
void SSMVMixerControl::syncVolumeEnabled()
{
    if( !qVolume_ ) return;
    const bool conductor = tk_.systemRole() == SSystemRole::Conductor;
    qVolume_->setEnabled( !conductor );
    if( conductor )
        qVolume_->setToolTip( tr( "The conductor lane carries no audio, so its "
                                  "level cannot be changed." ) );
    else
        qVolume_->setToolTip( tr( "Track volume. Double-click to reset to "
                                  "0.0 dB." ) );
}

/**
 * Wheel over a track head = wheel over the arranger canvas. The head column is
 * part of the same view, so scrolling/zooming there had to work; without this
 * the event just died in the head (QWidget's default ignores it, and the column
 * viewport is not in the canvas' parent chain).
 *
 * The fader is the one exception: it accepts the wheel itself, and since
 * proposal 48 AC4.4 a notch really is 1.0 dB -- see the Wheel branch in
 * eventFilter() below and `sFaderWheelValue()`. This comment used to say "see
 * its singleStep", which was wrong from the day it was written: the curve is
 * non-linear, so ten slider units are a tenth of the travel's dB span only
 * nominally, and QAbstractSlider multiplies the step by wheelScrollLines() as
 * well.
 */
void SSMVMixerControl::wheelEvent( QWheelEvent *ev )
{
    if( !smv_.wheelFromHead( ev ) )
        QWidget::wheelEvent( ev );
}

/**
 * Double-clicking the fader resets it to unity gain (0.0 dB). We intercept the
 * event here rather than subclass QSlider; the slider would otherwise treat the
 * second press as the start of another drag.
 *
 * Also intercept mouse presses on the track label to allow selecting the track
 * from anywhere on the control (d).
 *
 * And intercept Home/End on the fader (item j): QAbstractSlider's own
 * keyPressEvent maps them to "jump to minimum/maximum", so a fader that
 * happens to have keyboard focus would silently steal the transport's
 * go-to-start/-end shortcut. Home/End must always drive the transport,
 * whether or not a fader has focus, so this catches them BEFORE QSlider's
 * handler ever sees them and forwards to the same SMainWindow slots the
 * window-wide shortcuts use.
 */
bool SSMVMixerControl::eventFilter( QObject *watched, QEvent *ev )
{
    if( watched == qVolume_ && ev->type() == QEvent::KeyPress ) {
        QKeyEvent *ke = static_cast<QKeyEvent *>( ev );
        if( ke->key() == Qt::Key_Home || ke->key() == Qt::Key_End ) {
            // NOT QApplication::activeWindow(): a --test-case run never
            // shows the window (main.cpp), so nothing is ever "active" under
            // QT_QPA_PLATFORM=offscreen and that call always returns null
            // there. topLevelWidgets() is the same lookup every testkit
            // gesture verb uses (see strackselectionactions.cpp's
            // mainWindow()) for exactly this reason.
            SMainWindow *mw = nullptr;
            for( QWidget *w : QApplication::topLevelWidgets() ) {
                if( ( mw = qobject_cast<SMainWindow*>( w ) ) ) break;
            }
            if( mw ) {
                if( ke->key() == Qt::Key_Home ) mw->gotoRangeStart();
                else                            mw->gotoRangeEnd();
            }
            return true;   // never let QAbstractSlider touch the fader's value
        }
    }
    // ONE NOTCH IS ONE dB, in BOTH mounts (proposal 48 AC4.4). Filtered here
    // rather than left to QAbstractSlider, whose own wheel handling is
    // `wheelScrollLines() * singleStep` in SLIDER units -- which on this
    // curve is between ~1.9 dB at unity and ~5 dB at -60. The step lives in
    // `sfadercurve.h` so the mixer strip's fader cannot disagree with this one.
    if( watched == qVolume_ && ev->type() == QEvent::Wheel ) {
        QWheelEvent *we = static_cast<QWheelEvent *>( ev );
        const int notches = we->angleDelta().y() / 120;
        if( notches != 0 ) {
            const int next = sFaderWheelValue( qVolume_->value(), notches );
            if( next != qVolume_->value() )
                qVolume_->setValue( next );   // its own signal commits
        }
        return true;      // never let the slider apply its own step as well
    }
    // Double-click the pan control = back to centre, committed as EXACTLY
    // SPAN_DEFAULT rather than through a tick (D4, the applyVolumeDb precedent).
    if( watched == qPan_ && ev->type() == QEvent::MouseButtonDblClick ) {
        QMouseEvent *me = static_cast<QMouseEvent *>( ev );
        if( me->button() == Qt::LeftButton && qPan_->isEnabled() ) {
            setPanSliderSilently( SPAN_DEFAULT );
            applyPan_( SPAN_DEFAULT );
            return true;   // swallow it: no jump-to-position as well
        }
    }
    if( watched == qVolume_ && ev->type() == QEvent::MouseButtonDblClick ) {
        QMouseEvent *me = static_cast<QMouseEvent *>( ev );
        if( me->button() == Qt::LeftButton ) {
            applyVolume_( 0.0 );
            return true;   // swallow it so the slider doesn't also jump-to-position
        }
    }
    // Pass mouse press events from the track label through to parent for selection (d)
    if( watched == qTrkLabel_ && ev->type() == QEvent::MouseButtonPress ) {
        QMouseEvent *me = static_cast<QMouseEvent *>( ev );
        if( me->button() == Qt::LeftButton ) {
            // Modifiers off the EVENT, so Ctrl/Shift work here exactly as they
            // do on the strip itself.
            smv_.applyTrackSelectionClick( &tk_, me->modifiers() );
            return false;  // Let the label still handle it for editing
        }
    }
    return QWidget::eventFilter( watched, ev );
}

/**
 * Called by SObject, if track volume changes (model -> view).
 */
void SSMVMixerControl::sliderValueChanged( double value )
{
    setSliderSilently( value );
}

/**
 * Move the fader to reflect a model-side volume change WITHOUT emitting
 * valueChanged() (which would submit a redundant action and corrupt the undo
 * stack during an undo). Always refreshes the dB readout.
 */
void SSMVMixerControl::setSliderSilently( double value )
{
    int newValue = dbToSlider( value );
    if( qVolume_->value() != newValue ) {
        QSignalBlocker block( qVolume_ );
        qVolume_->setValue( newValue );
    }
    if( qVolLabel_ ) {
        qVolLabel_->setText( QString::asprintf( "%+.1f dB", value ) );
    }
}

void SSMVMixerControl::setTreeInfo( int depth, bool foldable, bool collapsed )
{
    depth_ = depth;
    foldable_ = foldable;
    collapsed_ = collapsed;
    // Indent the content: [depth indent][fold gutter][grip][content].
    int left = depth_*SMV_TRACK_INDENT + SMV_FOLD_W + HANDLE_W;
    qLayout_->setContentsMargins( left, 2, 4, 2 );
    update();
}

// The grip's left edge, accounting for indent + fold gutter.
static inline int gripLeft( int depth ) { return depth*SMV_TRACK_INDENT + SMV_FOLD_W; }

// Draw the indented grip strip and, for parents, a fold triangle to its left.
void SSMVMixerControl::paintEvent( QPaintEvent *ev )
{
    // Base colour by selection state. The PRIMARY (the lane the Track Detail
    // dock follows) is the brightest, other selected lanes sit between it and
    // an unselected one — so a multi-selection is visible as a block without
    // losing which lane is the anchor.
    QColor baseColor = primary_  ? QColor( 64, 100, 140 )
                     : selected_ ? QColor( 56, 86, 122 )
                                 : QColor( 48, 70, 100 );

    // Apply track state modifiers (muted, solo, armed for recording)
    STrackColorModifier mod = STrackColorModifier::fromTrackState( tk_ );
    QColor bgColor = mod.apply( baseColor );

    QPainter p( this );
    p.fillRect( rect(), bgColor );

    QWidget::paintEvent( ev );

    int gx = gripLeft( depth_ );
    QRect handle( gx, 0, HANDLE_W, height() );
    p.fillRect( handle, dragging_ ? QColor( 40, 90, 160 ) : QColor( 70, 70, 80 ) );
    p.setPen( QColor( 165, 165, 175 ) );
    int cx = gx + HANDLE_W/2;
    int cy = height()/2;
    for( int i=-3; i<=3; ++i ) {
        p.drawPoint( cx-2, cy + i*6 );
        p.drawPoint( cx+1, cy + i*6 );
    }

    if( foldable_ ) {
        int fx = depth_*SMV_TRACK_INDENT;
        int midY = SMV_FOLD_W/2 + 2;
        p.setPen( QColor( 60, 60, 60 ) );
        p.setBrush( QColor( 60, 60, 60 ) );
        QPolygon tri;
        if( collapsed_ ) {                      // ▸ collapsed
            tri << QPoint( fx+3, midY-4 ) << QPoint( fx+3, midY+4 ) << QPoint( fx+9, midY );
        } else {                                // ▾ expanded
            tri << QPoint( fx+2, midY-3 ) << QPoint( fx+10, midY-3 ) << QPoint( fx+6, midY+3 );
        }
        p.drawPolygon( tri );
    }
}

void SSMVMixerControl::mousePressEvent( QMouseEvent *ev )
{
    int x = ev->pos().x();
    int fx = depth_*SMV_TRACK_INDENT;
    int gx = gripLeft( depth_ );

    // A left click on the fold triangle toggles this parent's children.
    if( ev->button()==Qt::LeftButton && foldable_ && x>=fx && x<fx+SMV_FOLD_W ) {
        ev->accept();
        // Toggling rebuilds the control column (deletes controls, incl. this
        // one) — do it after this event returns, never inside the handler.
        SStdMixerView *view = &smv_;
        STrack *tk = &tk_;
        QMetaObject::invokeMethod( view, [view, tk]() { view->toggleTrackCollapsed( tk ); },
                                   Qt::QueuedConnection );
        return;
    }
    // A left press on the grip strip arms a track-reorder drag.
    if( ev->button()==Qt::LeftButton && x>=gx && x<gx+HANDLE_W ) {
        // Grabbing the grip of a lane that is ALREADY part of the selection
        // must not collapse it — that is what makes dragging several tracks at
        // once possible. Grabbing any other lane selects it first, so the drag
        // and the highlight agree.
        SStdMixer *mixer = smv_.getModel();
        if( mixer && !mixer->isTrackSelected( &tk_ ) )
            smv_.applyTrackSelectionClick( &tk_, ev->modifiers() );
        dragArmed_ = true;
        dragging_ = false;
        dragPressPos_ = ev->pos();
        ev->accept();
        return;
    }

    // Select this track for the detail panel on click. Plain = just this one,
    // Ctrl = toggle, Shift = extend the lane range (see
    // SStdMixerView::applyTrackSelectionClick).
    if( ev->button()==Qt::LeftButton ) {
        smv_.applyTrackSelectionClick( &tk_, ev->modifiers() );
    }

    QWidget::mousePressEvent( ev );
}

// Right-clicking a head shows the arranger's TRACK menu — the same one the
// timeline canvas offers, so the multi-track operations are reachable from the
// place the multi-selection is made.
void SSMVMixerControl::contextMenuEvent( QContextMenuEvent *ev )
{
    smv_.showTrackContextMenu( &tk_, ev->globalPos() );
    ev->accept();
}

void SSMVMixerControl::mouseMoveEvent( QMouseEvent *ev )
{
    if( dragArmed_ && (ev->buttons() & Qt::LeftButton) ) {
        if( !dragging_ ) {
            if( abs( ev->pos().y()-dragPressPos_.y() ) < DRAG_THRESHOLD ) return;
            dragging_ = true;
            setCursor( Qt::ClosedHandCursor );
            smv_.beginTrackDrag( this );
            update();   // repaint the grip in its "active" colour
        }
        // Report the pointer in the control-column's coordinate space.
        smv_.updateTrackDrag( mapToParent( ev->pos() ).y() );
        ev->accept();
        return;
    }
    QWidget::mouseMoveEvent( ev );
}

void SSMVMixerControl::resizeEvent( QResizeEvent *ev )
{
    QWidget::resizeEvent( ev );
    updateLayout();
}

void SSMVMixerControl::mouseReleaseEvent( QMouseEvent *ev )
{
    if( dragging_ ) {
        dragging_ = false;
        dragArmed_ = false;
        unsetCursor();
        update();
        int y = mapToParent( ev->pos() ).y();
        ev->accept();
        // endTrackDrag can rebuild the control column (deleting controls,
        // including this one). Run it after this event returns so we never
        // mutate/destroy widgets from inside their own event dispatch.
        SStdMixerView *view = &smv_;
        QMetaObject::invokeMethod( view, [view, y]() { view->endTrackDrag( y ); },
                                   Qt::QueuedConnection );
        return;
    }
    dragArmed_ = false;
    QWidget::mouseReleaseEvent( ev );
}

// The tracks this head's toggles act on: the whole selection when this lane is
// part of it, otherwise this lane alone (SStdMixerView::selectionTargets holds
// the rule). Pressing M on an UNSELECTED lane therefore never reaches a lane
// the user is not pointing at.
QList<STrack *> SSMVMixerControl::toggleTargets() const
{
    return smv_.selectionTargets( &tk_ );
}

// Mute and solo go through the action system (path-addressed, so a nested lane
// is nameable) rather than writing the model directly: that is what makes them
// undoable, scriptable — and testable, which is why nested solo could break and
// stay broken. The model write itself is unchanged; setMuted()/setSolo() still
// do the lazy invalidation (proposal 06), so no notifyArrangementChanged() here.
//
// Broadcasting over a selection is ONE undo step (a macro), because the user
// made one gesture. Each target gets its own absolute value — `on`, the state
// the pressed button now shows — so a mixed selection ends up uniform rather
// than inverted lane by lane.
void SSMVMixerControl::muteToggled( bool on )
{
    SStdMixer *mixer = smv_.getModel();
    if( !mixer ) { tk_.setMuted( on ); return; }
    const QList<STrack *> targets = toggleTargets();
    QUndoStack *stack = SApplication::app().actionHistory()->undoStack();
    const bool macro = targets.size() > 1 && stack;
    if( macro ) stack->beginMacro( QStringLiteral( "Mute tracks" ) );
    for( STrack *t : targets ) {
        if( t->isMuted() == on ) continue;      // nothing to undo for this one
        stimeline::submitActive(
            new SSetTrackMuteAction( strackpath::pathOf( mixer, t ), on ) );
    }
    if( macro ) stack->endMacro();
}

void SSMVMixerControl::soloToggled( bool on )
{
    SStdMixer *mixer = smv_.getModel();
    if( !mixer ) { tk_.setSolo( on ); return; }
    const QList<STrack *> targets = toggleTargets();
    QUndoStack *stack = SApplication::app().actionHistory()->undoStack();
    const bool macro = targets.size() > 1 && stack;
    if( macro ) stack->beginMacro( QStringLiteral( "Solo tracks" ) );
    for( STrack *t : targets ) {
        if( t->isSolo() == on ) continue;
        stimeline::submitActive(
            new SSetTrackSoloAction( strackpath::pathOf( mixer, t ), on ) );
    }
    if( macro ) stack->endMacro();
}

void SSMVMixerControl::onMutedChanged( bool on )
{
    QSignalBlocker block( qMute_ );   // don't bounce back into muteToggled
    qMute_->setChecked( on );
    update();  // Repaint to show/hide gray background
}

void SSMVMixerControl::onSoloChanged( bool on )
{
    QSignalBlocker block( qSolo_ );
    qSolo_->setChecked( on );
    update();  // Repaint to show/hide yellow background
}

// The "G" shortcut (proposal 17 phase 4, decision 4): grouped -> dissolve
// the WHOLE group (every member, wherever it lives); ungrouped -> lock this
// track and its subtree together under a fresh id. One undo macro either
// way. Arbitrary sets beyond the shortcut go through set-edit-group.
void SSMVMixerControl::groupToggled( bool /*checked*/ )
{
    SStdMixer *mixer = smv_.getModel();
    if( !mixer ) return;
    SObject *root = mixer;
    QUndoStack *stack = SApplication::app().actionHistory()->undoStack();

    QList<QPair<QList<int>, int>> assignments;   // (trackPath, group id)
    if( tk_.getEditGroup() != 0 ) {
        QList<SObject *> members;
        seditgroups::membersOf( root, tk_.getEditGroup(), members );
        for( SObject *m : members )
            assignments.append( qMakePair( strackpath::pathOf( root, m ), 0 ) );
    } else {
        // A multi-selection locks into ONE group: that is the gesture's whole
        // point, and the per-track shortcut is just its one-element case.
        const int freshId = seditgroups::maxEditGroupId( root ) + 1;
        QList<SObject *> lanes;
        for( STrack *t : toggleTargets() )
            seditgroups::collectSubtreeLanes( t, lanes );
        for( SObject *l : lanes ) {
            const QList<int> p = strackpath::pathOf( root, l );
            bool dup = false;
            for( const auto &a : assignments ) if( a.first == p ) { dup = true; break; }
            if( !dup ) assignments.append( qMakePair( p, freshId ) );
        }
    }

    const bool macro = assignments.size() > 1 && stack;
    if( macro ) stack->beginMacro( QStringLiteral( "Edit group" ) );
    for( const auto &a : assignments )
        stimeline::submitActive(
            new SSetEditGroupAction( a.first, a.second ) );
    if( macro ) stack->endMacro();
}

void SSMVMixerControl::onEditGroupChanged( int id )
{
    QSignalBlocker block( qGroup_ );
    qGroup_->setChecked( id != 0 );
}

void SSMVMixerControl::takesToggled( bool on )
{
    // View-level UI state; triggers refreshTrackTree(), which rebuilds the
    // control column (this control dies via deleteLater — safe from here).
    // Over the selection like the other toggles, and driven TO the pressed
    // button's state rather than toggled per lane, so a mixed selection ends
    // up uniform. The target list is captured before the first rebuild.
    const QList<STrack *> targets = toggleTargets();
    for( STrack *t : targets ) {
        if( smv_.isTrackTakesExpanded( t ) != on ) smv_.toggleTrackTakesExpanded( t );
    }
}

// ARM IS A VERB SINCE PROPOSAL 21 L1b. It used to be a direct model write on
// the grounds that arming is transport state rather than project state; it is
// now `arm-track`, for two reasons that outweigh that. It decides whether a
// track is MONITORED, which re-wires the mixer and hands a plugin chain to
// another thread - so it has to go through the one place that owns that
// ordering (SAppContext::liveLanesChanged, raised by the verb) - and a user who
// armed the wrong lane of a multi-selection has the same right to undo it as
// one who muted it. Over the selection like the other two.
void SSMVMixerControl::armToggled( bool on )
{
    SStdMixer *mixer = smv_.getModel();
    if( !mixer ) {
        for( STrack *t : toggleTargets() ) t->setArmedForRecording( on );
        return;
    }
    const QList<STrack *> targets = toggleTargets();
    QUndoStack *stack = SApplication::app().actionHistory()->undoStack();
    const bool macro = targets.size() > 1 && stack;
    if( macro ) stack->beginMacro( QStringLiteral( "Arm tracks" ) );
    for( STrack *t : targets ) {
        if( t->isArmedForRecording() == on ) continue;
        stimeline::submitActive(
            new SArmTrackAction( strackpath::pathOf( mixer, t ), on ) );
    }
    if( macro ) stack->endMacro();
}

void SSMVMixerControl::onArmedChanged( bool on )
{
    QSignalBlocker block( qArm_ );
    qArm_->setChecked( on );
}

void SSMVMixerControl::commitTrackName()
{
    if( !qTrkLabel_ ) return;
    const QString typed = qTrkLabel_->text();
    if( typed == tk_.getSName() ) return;   // no edit -> no undo entry

    // Deliberately NOT over toggleTargets(): mute/solo/arm apply one boolean to
    // every selected lane, but one typed string on four lanes would just give
    // four identically-named tracks. A name is per-track.
    // editingFinished also fires on the focus-out a head rebuild or a teardown
    // causes, so the model may already be gone; there is nothing to commit
    // against then.
    SStdMixer *mixer = smv_.getModel();
    const QList<int> path = mixer ? strackpath::pathOf( mixer, &tk_ )
                                  : QList<int>();
    if( path.isEmpty() ) {
        // Not reachable from the mixer root (a head outliving its track, say):
        // put the model's name back rather than dropping the edit silently.
        qTrkLabel_->setText( tk_.getSName() );
        return;
    }
    stimeline::submitActive( new SSetTrackNameAction( path, typed ) );
}

SSMVMixerControl::~SSMVMixerControl()
{
    // Deletes all widgets by default
}

SSMVMixerControl::SSMVMixerControl(
    QWidget *parent, SStdMixerView &smv, STrack &tk )
    : QWidget( parent ),
      dragArmed_( false ),
      dragging_( false ),
      smv_( smv ),
      tk_( tk )
{
    qLayout_ = new QGridLayout( this );
    // Reserve the left edge for [fold triangle][grip]; setTreeInfo() widens this
    // by the indent for nested tracks.
    qLayout_->setContentsMargins( SMV_FOLD_W + HANDLE_W, 2, 4, 2 );
    qLayout_->setSpacing( 2 );

    // THE SMALL FONT (app/model/suifonts.h, QBX-102): the application default
    // at 9 pt. The mixer strip and the insert list read the SAME function, so
    // "the same size as the track name in the track head" is one spelling.
    const QFont smallFont = suifonts::smallFont();

    qTrkLabel_ = new QLineEdit( tk_.getSName(), this );
    qTrkLabel_->setFrame( false );
    qTrkLabel_->setFont( smallFont );
    // A QLineEdit asks for a fair minimum width. Beside the button row that
    // would push the fixed-size buttons out of the head instead of squeezing
    // the name, so let it be squeezed (placeLabel decides when it fits at all).
    qTrkLabel_->setMinimumWidth( 24 );
    // Install event filter to pass mouse clicks through to parent for track selection
    qTrkLabel_->installEventFilter( this );
    // Lose focus when Enter/Return is pressed
    QObject::connect( qTrkLabel_, &QLineEdit::returnPressed,
                      qTrkLabel_, &QLineEdit::clearFocus );
    // ...and COMMIT the typed name. This field used to be wired to nothing at
    // all: it was seeded from the model once and no edit ever reached it, so a
    // rename was not saved, not undoable, and lost the next time the head was
    // rebuilt. editingFinished covers both endings of the gesture — Enter (via
    // the clearFocus above) and clicking away.
    QObject::connect( qTrkLabel_, &QLineEdit::editingFinished,
                      this, &SSMVMixerControl::commitTrackName );
    // Keep the field honest about the model: an undo, a script or any other
    // writer must show up here. Skipped while the user is typing, so a
    // rebuild-triggered refresh cannot eat a half-entered name.
    QObject::connect( &tk_, &SObject::sNameChanged,
                      this, [this]( const QString &n ) {
        if( qTrkLabel_ && !qTrkLabel_->hasFocus() && qTrkLabel_->text() != n )
            qTrkLabel_->setText( n );
    } );

    // THE NAME BOX (QBX-143): the name, and the monitor speaker right after
    // it, REAPER style. One widget, so placeLabel() moves both together.
    qNameBox_ = new QWidget( this );
    {
        QHBoxLayout *nameRow = new QHBoxLayout( qNameBox_ );
        nameRow->setContentsMargins( 0, 0, 0, 0 );
        nameRow->setSpacing( 2 );
        nameRow->addWidget( qTrkLabel_, 1 );
        // No speaker on a SYSTEM lane: set-monitor-mode refuses it for every
        // mode (proposal 45 D6), so the lane has no mode to show. Asked of
        // the verbs' own predicate, as R is below (QBX-396).
        liveInputRefused_ = splacements::refusesSystemLaneVerbs( &tk_ );
        if( !liveInputRefused_ ) {
            qMon_ = new SMonitorSpeaker( qNameBox_ );
            qMon_->setFixedSize( MON_W, MON_W );
            nameRow->addWidget( qMon_, 0, Qt::AlignVCenter );
        }
    }

    // Vertical fader, like a channel strip on a console. Works in tenths of a
    // dB; loud at the top (Qt vertical sliders put the maximum at the top).
    qVolume_ = new QSlider( Qt::Vertical, this );
    qVolume_->setRange( FADER_MIN, FADER_MAX );
    qVolume_->setSingleStep( 10 );    // 1.0 dB per arrow key / wheel notch
    qVolume_->setPageStep( 60 );      // 6.0 dB per page
    qVolume_->setTickPosition( QSlider::TicksRight );
    qVolume_->setTickInterval( 120 ); // a tick every 12 dB
    // Watch for a double-click on the fader to reset it to 0.0 dB.
    qVolume_->installEventFilter( this );

    qVolLabel_ = new QLabel( this );
    qVolLabel_->setAlignment( Qt::AlignHCenter );
    qVolLabel_->setFont( smallFont );
    // Set fixed width to prevent layout shifting when digit count changes
    QFontMetrics fm( smallFont );
    int maxWidth = fm.horizontalAdvance( "-96.0 dB" ) + 4;
    qVolLabel_->setFixedWidth( maxWidth );

    // THE PAN CONTROL (proposal 49 M4, D4). Horizontal, under the fader's dB
    // readout, because pan IS a left-right quantity and a vertical pan control
    // reads as a second fader. Ticks are -100..100 (`spanscale.h`), which
    // round-trip exactly, so the control never commits a value it does not show.
    qPan_ = new QSlider( Qt::Horizontal, this );
    qPan_->setRange( SPAN_TICK_MIN, SPAN_TICK_MAX );
    qPan_->setSingleStep( 1 );     // 1 % per arrow key
    qPan_->setPageStep( 10 );      // 10 % per page
    qPan_->setTickPosition( QSlider::NoTicks );
    qPan_->setFixedHeight( 12 );
    qPan_->setMinimumWidth( 24 );
    qPan_->installEventFilter( this );   // double-click = centre
    connect( qPan_, &QSlider::valueChanged, this, [this]( int tick ) {
        if( applyingReadValue_ ) return;
        applyPan_( sTickToPan( tick ) );
    } );
    // ONE DRAG IS ONE UNDO STEP (QBX-206).
    connect( qPan_, &QSlider::sliderPressed, this,
             [this]{ panGesture_ = SAction::newGesture(); } );
    connect( qPan_, &QSlider::sliderReleased, this,
             [this]{ panGesture_ = 0; } );

    qPanLabel_ = new QLabel( this );
    qPanLabel_->setAlignment( Qt::AlignHCenter );
    qPanLabel_->setFont( smallFont );
    // "L100" is the widest reading; fixing the width stops the column shifting
    // as the text changes, exactly as the dB readout does.
    qPanLabel_->setFixedWidth( fm.horizontalAdvance( "L100" ) + 4 );
    qPanLabel_->setText( sPanText( tk_.getPan() ) );

    // Small square Mute / Solo toggle buttons. Mute (red when on) silences this
    // track; Solo (yellow when on) silences every track that is not soloed.
    // Small square Mute / Solo toggle buttons. A compact bold font keeps the
    // single glyph from being clipped inside the 20x20 button (the default
    // FreeSans size was too tall) while preserving the native button look.
    QFont btnFont = QApplication::font();
    btnFont.setPointSize( 8 );
    btnFont.setBold( true );
    // EVERY COLOUR ON THESE BUTTONS COMES FROM app/timeline/sstatebutton.h
    // (QBX-354): one light-grey letter on one dark face while released, the
    // identity colours while engaged, every letter at least 4.5:1 on its face.
    // The old released rule was a lone `color:#303030`, chosen for the light
    // native face before the dark theme shipped, and under that theme it sat
    // on #3C3634 at 1.1:1. Each sheet is complete -- face, letter AND border
    // -- so the widget style cannot substitute its own face for the one the
    // letter was chosen against; see the header.
    qMute_ = new QPushButton( "M", this );
    qMute_->setCheckable( true );
    qMute_->setFixedSize( 20, 20 );
    qMute_->setFont( btnFont );
    qMute_->setToolTip( "Mute" );
    qMute_->setStyleSheet( SStateButton::styleSheet( SStateButton::Kind::Mute ) );
    qSolo_ = new QPushButton( "S", this );
    // NO S WHERE SOLO HAS NO MEANING (QBX-398, the author's convention
    // `solo-on-sends-hidden-on-master-conductor`): the master is the sum every
    // solo is heard through and the conductor carries no audio, so set-track-
    // solo refuses both. A SEND keeps its S -- soloing an FX return is a normal
    // mixing move. Asked of the verb's own test, once (a role is immutable),
    // never of a list of lane kinds here; applyDensity() reads the member.
    soloRefused_ = splacements::refusesSolo( &tk_ );
    qSolo_->setCheckable( true );
    qSolo_->setFixedSize( 20, 20 );
    qSolo_->setFont( btnFont );
    qSolo_->setToolTip( "Solo" );
    qSolo_->setStyleSheet( SStateButton::styleSheet( SStateButton::Kind::Solo ) );

    qArm_ = new QPushButton( "R", this );
    qArm_->setCheckable( true );
    qArm_->setFixedSize( 20, 20 );
    qArm_->setFont( btnFont );
    qArm_->setToolTip( "Arm for Recording / Monitoring\n"
                       "(Right-click for input, channels and monitor mode)" );
    qArm_->setStyleSheet( SStateButton::styleSheet( SStateButton::Kind::Arm ) );
    qArm_->setContextMenuPolicy( Qt::CustomContextMenu );
    // The record-mode mark (QBX-170): a dot in R's top-right corner, placed by
    // applyDensity() for the button's size and shown by refreshRecordModeMark_.
    qRecModeMark_ = new QLabel( qArm_ );
    qRecModeMark_->setAttribute( Qt::WA_TransparentForMouseEvents );
    qRecModeMark_->setFixedSize( 7, 7 );
    qRecModeMark_->hide();

    qTakes_ = new QPushButton( "T", this );
    qTakes_->setCheckable( true );
    qTakes_->setFixedSize( 20, 20 );
    qTakes_->setFont( btnFont );
    qTakes_->setToolTip( "Show take lanes (takes stack up when you record over a clip)" );
    qTakes_->setStyleSheet( SStateButton::styleSheet( SStateButton::Kind::Takes ) );

    qGroup_ = new QPushButton( "G", this );
    qGroup_->setCheckable( true );
    qGroup_->setFixedSize( 20, 20 );
    qGroup_->setFont( btnFont );
    qGroup_->setToolTip( "Edit group: lock this track (and its subtree) together" );
    qGroup_->setStyleSheet( SStateButton::styleSheet( SStateButton::Kind::Group ) );

    // Proposal 37 6.1 - the second pair. Both are FULL-DENSITY ONLY and both
    // additionally require the button column to still fit vertically: five
    // buttons need 108 px of a 132 px Full lane, and seven need 152, so
    // unconditional buttons would clip exactly the shortest Full lanes.
    qInstr_ = new QPushButton( "I", this );
    qInstr_->setFixedSize( 20, 20 );
    qInstr_->setFont( btnFont );
    qInstr_->setToolTip( "Instrument: open its parameter editor" );
    qInstr_->setStyleSheet( SStateButton::styleSheet( SStateButton::Kind::Instrument ) );
    qInstr_->hide();      // no instrument until slot 0 says so

    qAuto_ = new QPushButton( "A", this );
    qAuto_->setFixedSize( 20, 20 );
    qAuto_->setFont( btnFont );
    qAuto_->setContextMenuPolicy( Qt::CustomContextMenu );

    // Mute over Solo over Arm in a column. QBoxLayout (not QVBoxLayout) so the
    // compact density can lay the same buttons out in a row.
    qBtnCol_ = new QBoxLayout( QBoxLayout::TopToBottom );
    qBtnCol_->setContentsMargins( 0, 0, 0, 0 );
    qBtnCol_->setSpacing( 2 );
    qBtnCol_->addWidget( qMute_, 0, Qt::AlignTop );
    qBtnCol_->addWidget( qSolo_, 0, Qt::AlignTop );
    qBtnCol_->addWidget( qArm_, 0, Qt::AlignTop );
    qBtnCol_->addWidget( qTakes_, 0, Qt::AlignTop );
    qBtnCol_->addWidget( qGroup_, 0, Qt::AlignTop );
    qBtnCol_->addWidget( qInstr_, 0, Qt::AlignTop );
    qBtnCol_->addWidget( qAuto_, 0, Qt::AlignTop );
    qBtnCol_->addStretch( 1 );

    // Fader with its dB readout directly beneath it, both centred so they line
    // up as one column.
    qFaderCol_ = new QBoxLayout( QBoxLayout::TopToBottom );
    qFaderCol_->setContentsMargins( 0, 0, 0, 0 );
    qFaderCol_->setSpacing( 1 );
    qFaderCol_->addWidget( qVolume_, 1, Qt::AlignHCenter );
    qFaderCol_->addWidget( qVolLabel_, 0, Qt::AlignHCenter );
    qFaderCol_->addWidget( qPan_, 0, Qt::AlignHCenter );
    qFaderCol_->addWidget( qPanLabel_, 0, Qt::AlignHCenter );

    // Level meter (proposal 34), beside the fader in Full and under it in
    // Compact — qStripRow_ flips direction, so one insert covers both. It fits
    // without squeezing anything: at the default 120 px column the content width
    // is 120 - (SMV_FOLD_W + the 8 px resizer handle) - 4 = 92, of which the
    // buttons and the fader/readout column use 20 + 4 + ~55 = 79, leaving ~13 px
    // that the trailing stretch was absorbing. The meter takes 8 + 4 spacing.
    qMeter_ = new SLevelMeter( this );
    // Bind ONCE: the track's twRewire is created only when null
    // (STrack::buildComponents), so its identity is stable for this head's life.
    qMeter_->setMeterLabel( QString() );   // undo the live label, if it was set
    probe_.setTap( tk_.getRootComponent() );
    syncMeterLanes();

    // Fader column beside the meter (they lie down together in Compact).
    qFaderRow_ = new QBoxLayout( QBoxLayout::LeftToRight );
    qFaderRow_->setContentsMargins( 0, 0, 0, 0 );
    qFaderRow_->setSpacing( 4 );
    qFaderRow_->addLayout( qFaderCol_ );
    qFaderRow_->addWidget( qMeter_ );
    qFaderRow_->addStretch( 1 );

    // The track name sits at the top of this column, i.e. next to the M/S/R/T/G
    // buttons rather than on a full-width row of its own above the strip: at the
    // minimal 120 px column there is no horizontal room for the name BESIDE the
    // fader, so it takes the width above it instead.
    qRightCol_ = new QBoxLayout( QBoxLayout::TopToBottom );
    qRightCol_->setContentsMargins( 0, 0, 0, 0 );
    qRightCol_->setSpacing( 2 );
    qRightCol_->addWidget( qNameBox_, 0 );
    qRightCol_->addLayout( qFaderRow_, 1 );

    // Mute/Solo column, then the name + fader/meter column.
    qStripRow_ = new QBoxLayout( QBoxLayout::LeftToRight );
    qStripRow_->setContentsMargins( 0, 0, 0, 0 );
    qStripRow_->setSpacing( 4 );
    qStripRow_->addLayout( qBtnCol_, 0 );
    qStripRow_->addLayout( qRightCol_, 1 );

    // The head is placed by the view at exactly its lane's size (which can be
    // small, and differs from lane to lane), so it must be free to take that
    // size: a minimum width only, and a layout that never pushes a minimum
    // height back onto the widget. updateLayout() hides what does not fit.
    setMinimumWidth( SMV_TRACK_CTRL_WIDTH );
    setMinimumHeight( 0 );
    setSizePolicy( QSizePolicy::Expanding, QSizePolicy::Ignored );

    qLayout_->addLayout( qStripRow_, 0, 0 );
    qLayout_->setRowStretch( 0, 1 );
    qLayout_->setSizeConstraint( QLayout::SetNoConstraint );

    // Seed widgets from the current track state.
    setSliderSilently( tk_.getVolume() );
    setPanSliderSilently( tk_.getPan() );
    syncPanEnabled();
    syncVolumeEnabled();
    qMute_->setChecked( tk_.isMuted() );
    qSolo_->setChecked( tk_.isSolo() );
    qArm_->setChecked( tk_.isArmedForRecording() );
    refreshRecordModeMark_();   // refreshes the arm tooltip too
    qTakes_->setChecked( smv_.isTrackTakesExpanded( &tk_ ) );
    qGroup_->setChecked( tk_.getEditGroup() != 0 );
    refreshAutomationButton();

    // Metering: one app-wide tick drives every meter (proposal 34). Connecting
    // per head is deliberate — heads are deleteLater()'d on every
    // refreshTrackTree(), so the connections drop themselves.
    outlivingConnections_ << QObject::connect(
        &SApplication::app(), &SApplication::meterTick,
        this, &SSMVMixerControl::onMeterTick );
    outlivingConnections_ << QObject::connect(
        &SApplication::app(), &SApplication::meterReset,
        qMeter_, &SLevelMeter::resetMeter );
    // QBX-292: the tooltip names why an armed track is not live, and that
    // reason moves with the transport and the arm, not with this head.
    if( SLiveMonitor *mon = SApplication::app().liveMonitor() )
        outlivingConnections_ << QObject::connect(
            mon, &SLiveMonitor::skipsChanged,
            this, &SSMVMixerControl::refreshArmTooltip_ );
    // QBX-300: and those three go when the TRACK goes, not when this head
    // does (see outlivingConnections_). Measured before this: open-project
    // deleted the old project, the next setCurrentProject's reportSkips_()
    // emitted skipsChanged, and a head of the old master view read the freed
    // STrack in armTooltipText_ (ASan: freed by ~SProject, allocated by
    // SAddTrackAction::apply). The handler reads nothing of the track: when
    // destroyed() is emitted, ~STrack has already run.
    QObject::connect( &tk_, &QObject::destroyed,
                      this, &SSMVMixerControl::onTrackDestroyed_ );

    // THE MONITOR SPEAKER (QBX-143). A click asks for the next mode, a
    // right-click opens the Monitor menu. The glyph follows the track's mode
    // (trackInputChanged, which setMonitorMode emits, undo included); the
    // face follows the LIVE LANE, which says when the set of monitored inputs
    // moved -- a sender that outlives the project, so its connection is cut
    // with the track's life (QBX-300).
    if( qMon_ ) {
        QObject::connect( qMon_, &QPushButton::clicked,
                          this, [this]() { monitorSpeakerClicked_(); } );
        QObject::connect( qMon_, &QWidget::customContextMenuRequested,
                          this, [this]( const QPoint & ) { showSpeakerMenu_(); } );
        QObject::connect( &tk_, &STrack::trackInputChanged,
                          this, [this]() { refreshMonitorSpeaker_(); } );
        if( SLiveMonitor *mon = SApplication::app().liveMonitor() )
            outlivingConnections_ << QObject::connect(
                mon, &SLiveMonitor::monitoredInputsChanged,
                this, [this]() { refreshMonitorSpeaker_(); } );
        // QBX-141: what a DEFAULT lane resolves to moves with the user's
        // default monitoring, which changes no track and so raises no
        // trackInputChanged. SApplication raises liveLanesMayHaveChanged()
        // for the key (shell inv. 99) -- a superset, so the refresh compares
        // and repaints only on a difference. An outliving sender too.
        outlivingConnections_ << QObject::connect(
            &SApplication::app(), &SApplication::liveLanesMayHaveChanged,
            this, [this]() { refreshMonitorSpeaker_(); } );
        refreshMonitorSpeaker_();
    }

    QObject::connect( qVolume_, SIGNAL( valueChanged( int ) ),
                      this, SLOT( sliderValueChanged( int ) ) );
    QObject::connect( &tk_, SIGNAL( volumeChanged( double ) ),
                      this, SLOT( sliderValueChanged( double ) ) );
    // MODEL -> VIEW for pan. `panChanged` is emitted by SObject::setPan, so an
    // undo, a load or another mount's edit moves this control too.
    QObject::connect( &tk_, &SObject::panChanged,
                      this, [this]( double p ) {
        setPanSliderSilently( p );
        syncPanEnabled();
    } );
    // THE PROJECT'S CHANNEL COUNT decides whether pan is offered at all (D1),
    // and it changes without this track changing. The mixer pane needed the
    // same connection for the same reason — there, a cached pane kept a
    // width-2 strip live at width 6, which is what found this.
    if( SProject *proj = SApplication::app().getCurrentProject() ) {
        QObject::connect( proj, &SProject::channelsChanged,
                          this, [this]( int ) { syncPanEnabled(); } );
        // THE RECORD-MODE MARK follows arrangementChanged, which the action
        // chokepoint emits after EVERY applied action, undo and redo included:
        // the project's `set-property recordMode` and `set-track-record-mode`
        // on this lane or on a folder above it are all actions, and a folder's
        // change reaches a child lane by no signal of the child's own. It
        // READS THE TRACK, and the project outlives it: a track removed by an
        // action leaves this head retired (deleteLater, never delivered under
        // --test-case) while the next action still emits. So it is an
        // outliving connection (QBX-300), cut when the track dies.
        outlivingConnections_ << QObject::connect(
            proj, &SProject::arrangementChanged,
            this, [this]() { refreshRecordModeMark_(); } );
    }
    QObject::connect( qMute_, SIGNAL( toggled( bool ) ),
                      this, SLOT( muteToggled( bool ) ) );
    QObject::connect( qSolo_, SIGNAL( toggled( bool ) ),
                      this, SLOT( soloToggled( bool ) ) );
    QObject::connect( qArm_, SIGNAL( toggled( bool ) ),
                      this, SLOT( armToggled( bool ) ) );
    QObject::connect( qArm_, SIGNAL( customContextMenuRequested( const QPoint& ) ),
                      this, SLOT( showChannelMenu() ) );
    QObject::connect( qTakes_, SIGNAL( toggled( bool ) ),
                      this, SLOT( takesToggled( bool ) ) );
    QObject::connect( qGroup_, SIGNAL( toggled( bool ) ),
                      this, SLOT( groupToggled( bool ) ) );
    QObject::connect( qInstr_, SIGNAL( clicked() ),
                      this, SLOT( instrumentClicked() ) );
    QObject::connect( qAuto_, SIGNAL( clicked() ),
                      this, SLOT( automationClicked() ) );
    QObject::connect( qAuto_, SIGNAL( customContextMenuRequested( const QPoint& ) ),
                      this, SLOT( showAutomationModeMenu() ) );
    // A write pass ends when the CONTROL is released (Touch commits there;
    // Latch and Write hold to the transport stop) - proposal 37 P6. The UNDO
    // STACK needs the very same boundary (QBX-206), so the gesture token is
    // minted and cleared on the same pair.
    QObject::connect( qVolume_, &QSlider::sliderPressed, this, [this]() {
        volumeGesture_ = SAction::newGesture();
    } );
    QObject::connect( qVolume_, &QSlider::sliderReleased, this, [this]() {
        volumeGesture_ = 0;
        SApplication::app().automationRecorder().releaseControl();
    } );
    QObject::connect( &tk_, SIGNAL( editGroupChanged( int ) ),
                      this, SLOT( onEditGroupChanged( int ) ) );
    QObject::connect( &tk_, SIGNAL( mutedChanged( bool ) ),
                      this, SLOT( onMutedChanged( bool ) ) );
    QObject::connect( &tk_, SIGNAL( soloChanged( bool ) ),
                      this, SLOT( onSoloChanged( bool ) ) );
    QObject::connect( &tk_, SIGNAL( armedForRecordingChanged( bool ) ),
                      this, SLOT( onArmedChanged( bool ) ) );

    // Connect to mixer's track selection changes for highlighting. BOTH
    // signals: the set moves without the primary moving (Ctrl-click on a third
    // lane) and the primary moves without the set changing, and each has to
    // repaint this head.
    SStdMixer *mixer = smv_.getModel();
    if( mixer ) {
        QObject::connect( mixer, SIGNAL( selectedTrackChanged( STrack * ) ),
                          this, SLOT( onSelectedTrackChanged( STrack * ) ) );
        QObject::connect( mixer, SIGNAL( selectedTracksChanged() ),
                          this, SLOT( onSelectionChanged() ) );
        // Seed from the selection as it stands.
        onSelectionChanged();
    }

    // Seed the density from the size we start at, in case the first geometry
    // the view hands us happens to match the default one (no resize event).
    updateLayout();
}

// THE ARM BUTTON'S RIGHT-CLICK MENU IS THE INPUT SELECTOR (proposal 21 L1b,
// design D9). One menu, three sections: which device, which channels of it,
// and whether to monitor. The device and the mask are two halves of ONE
// portable string ("audio:<device>:<mask>") so a project carries what the user
// picked and SSettings carries only the machine-local id; the monitor mode is
// its own verb because it is the thing a performer changes most often.
void SSMVMixerControl::showChannelMenu()
{
    QMenu menu( "Input Channels" );
    if( !buildChannelMenu_( menu ) ) return;
    // Show menu at cursor position
    menu.exec( QCursor::pos() );
}

// THE MONITOR MENU, ONE BUILDER (QBX-143). The arm button's right-click menu
// has it as its "Monitor" submenu and the monitor speaker's right-click opens
// it as the whole menu; both call this, so the two can never disagree about an
// item, a label, a tooltip or which one is checked. Each item submits through
// setMonitorMode_, over the selection, as one undo step.
void SSMVMixerControl::fillMonitorMenu_( QMenu *mon )
{
    // QBX-141: DEFAULT first, labelled with what the Options default is NOW,
    // so the row says what choosing it will do.
    struct Row { QString label; STrack::MonitorMode mode; const char *tip; };
    const Row rows[] = {
        { QStringLiteral( "Default (Options: %1)" )
              .arg( monitorModeWord_( SLiveMonitor::defaultMonitorMode() ) ),
          STrack::MonitorMode::Default,
          "Follow the default monitoring set in Options > Recording" },
        { QStringLiteral( "Auto (tape machine)" ), STrack::MonitorMode::Auto,
          "Audio input: while stopped or recording, the track's own material "
          "on Play. MIDI input: always, on top of the track's own notes" },
        { QStringLiteral( "On" ),  STrack::MonitorMode::On,  "Always monitor the input" },
        { QStringLiteral( "Off" ), STrack::MonitorMode::Off, "Never monitor the input" },
    };
    for( const Row &r : rows ) {
        QAction *a = mon->addAction( r.label );
        a->setCheckable( true );
        a->setChecked( tk_.getMonitorMode() == r.mode );
        a->setToolTip( QString::fromUtf8( r.tip ) );
        const STrack::MonitorMode m = r.mode;
        connect( a, &QAction::triggered, this, [this, m]() { setMonitorMode_( m ); } );
    }
}

QString SSMVMixerControl::monitorModeWord_( STrack::MonitorMode m )
{
    switch( m ) {
        case STrack::MonitorMode::On:  return QStringLiteral( "On" );
        case STrack::MonitorMode::Off: return QStringLiteral( "Off" );
        default:                       return QStringLiteral( "Auto" );
    }
}

// The speaker's right-click: the Monitor menu itself, titled as the arm
// menu's submenu is.
void SSMVMixerControl::buildSpeakerMenu_( QMenu &menu )
{
    menu.setTitle( QStringLiteral( "Monitor" ) );
    fillMonitorMenu_( &menu );
}

void SSMVMixerControl::showSpeakerMenu_()
{
    QMenu menu;
    buildSpeakerMenu_( menu );
    menu.exec( QCursor::pos() );
}

// The speaker's left click: the NEXT mode, Default -> On -> Off -> Auto ->
// Default (QBX-141), as one
// `set-monitor-mode` (one per selected lane, in one macro, like every head
// toggle). The speaker's lit state is not touched here: it follows the live
// lane, which the verb's own liveLanesChanged() re-derives.
void SSMVMixerControl::monitorSpeakerClicked_()
{
    setMonitorMode_( SMonitorSpeaker::nextMode( tk_.getMonitorMode() ) );
}

// Mode -> glyph and live lane -> face. The face is ASKED of the live monitor
// (isInputMonitored), the answer its published closure gives; this head never
// works the rule out for itself.
void SSMVMixerControl::refreshMonitorSpeaker_()
{
    if( !qMon_ ) return;
    const STrack::MonitorMode resolved =
        tk_.resolvedMonitorMode( SLiveMonitor::defaultMonitorMode() );
    qMon_->setMode( tk_.getMonitorMode(), resolved );
    const SLiveMonitor *mon = SApplication::app().liveMonitor();
    const bool lit = mon && mon->isInputMonitored( &tk_ );
    qMon_->setLit( lit );
    QString what;
    switch( resolved ) {
        case STrack::MonitorMode::On:  what = QStringLiteral( "On" );  break;
        case STrack::MonitorMode::Off: what = QStringLiteral( "Off" ); break;
        default:
            what = QStringLiteral( "Auto (input while stopped or recording)" );
            break;
    }
    QString tip = ( tk_.getMonitorMode() == STrack::MonitorMode::Default )
        ? QStringLiteral( "Monitor: Default, which Options sets to %1" ).arg( what )
        : QStringLiteral( "Monitor: %1" ).arg( what );
    tip += lit ? QStringLiteral( "\nThe input is audible now" )
               : QStringLiteral( "\nThe input is not audible now" );
    tip += QStringLiteral( "\n(Click: On, Off, Auto, Default. Right-click: choose)" );
    if( qMon_->toolTip() != tip ) qMon_->setToolTip( tip );
}

bool SSMVMixerControl::buildChannelMenu_( QMenu &menu )
{
    SProject *project = SApplication::app().getCurrentProject();
    if( !project ) {
        qWarning( "No project available" );
        return false;
    }

    // Enumerating devices needs no OPEN device — `listDevices()` is documented
    // to work on a never-opened instance (WASAPIInput::listDevices() stands up
    // its own temporary enumerator). Opening one here just to size a menu would
    // be exactly the driver-splash-screen cost `listDevices()` exists to avoid.
    std::unique_ptr<audio::AudioInput> input = audio::createAudioInput();
    if( !input ) {
        qWarning( "No audio input backend available" );
        return false;
    }

    uint32_t currentSelection = tk_.getRecordingChannels();

    // --- MONITOR MODE, first: it is the switch a performer reaches for. The
    //     same menu the monitor speaker opens (fillMonitorMenu_, QBX-143).
    fillMonitorMenu_( menu.addMenu( QStringLiteral( "Monitor" ) ) );

    // Picking a device AND its channel(s) in one click is two verbs under the
    // hood — `setTrackInput_` (the device+mask spec) and `setRecordingChannels`
    // (the model's own recordingChannels_, which also re-writes the same mask
    // back onto trackInput once the device is set) — batched into one undo
    // entry so a single menu click is a single Ctrl+Z.
    QUndoStack *undoStack = SApplication::app().actionHistory()->undoStack();
    auto pickDeviceChannels = [this, undoStack]
            ( const QString &device, unsigned trackMask, uint32_t recordingMask ) {
        if( undoStack ) undoStack->beginMacro( QStringLiteral( "Set track input" ) );
        setTrackInput_( device, trackMask );
        setRecordingChannels( recordingMask );
        if( undoStack ) undoStack->endMacro();
    };

    // Fills in one device's Mono/Stereo groups once its channel count is
    // KNOWN — either a WASAPI endpoint (its mix format is free to read) or an
    // ASIO device the Options page has already probed and cached (below).
    auto buildMonoStereo = [this, pickDeviceChannels]
            ( QMenu *monoMenu, QMenu *stereoMenu, const QString &id,
              uint32_t chCount, bool isCurrentDevice, uint32_t currentSelection ) {
        for( uint32_t ch = 0; ch < chCount; ++ch ) {
            QAction *chAction = monoMenu->addAction( QString::number( ch + 1 ) );
            chAction->setCheckable( true );
            chAction->setChecked( isCurrentDevice && currentSelection == (1U << ch) );
            connect( chAction, &QAction::triggered, this, [pickDeviceChannels, id, ch]() {
                pickDeviceChannels( id, 1U << ch, 1U << ch );
            } );
        }
        // Every ADJACENT pair (1+2, 2+3, 3+4, ..., n-1+n), not just the
        // non-overlapping ones — a stereo source is not necessarily wired to
        // the odd/even boundary.
        for( uint32_t pair = 0; pair + 1 < chCount; ++pair ) {
            QString label = QStringLiteral( "%1+%2" ).arg( pair + 1 ).arg( pair + 2 );
            QAction *pairAction = stereoMenu->addAction( label );
            pairAction->setCheckable( true );
            uint32_t pairMask = (1U << pair) | (1U << (pair + 1));
            pairAction->setChecked( isCurrentDevice && currentSelection == pairMask );
            connect( pairAction, &QAction::triggered, this, [pickDeviceChannels, id, pairMask]() {
                pickDeviceChannels( id, pairMask, pairMask );
            } );
        }
    };

    // --- THE INPUT DEVICE. "None" is a real choice and the default: a track
    //     with no input is not a monitoring source however it is armed. Every
    //     other device is its OWN submenu — "All Channels" plus Mono/Stereo
    //     groups sized from THAT DEVICE'S OWN reported channel count, never
    //     from whatever device happens to be open elsewhere.
    {
        QMenu *dev = menu.addMenu( QStringLiteral( "Input device" ) );
        QAction *none = dev->addAction( QStringLiteral( "None" ) );
        none->setCheckable( true );
        none->setChecked( !tk_.hasTrackInput() );
        connect( none, &QAction::triggered, this,
                 [this]() { setTrackInput_( QString(), 0u ); } );
        dev->addSeparator();
        const QString current = tk_.trackInputAudioDevice();
        for( const audio::AudioInputDeviceInfo &d : input->listDevices() ) {
            const QString id   = QString::fromStdString( d.id );
            const QString name = QString::fromStdString( d.name );
            const bool isCurrentDevice = tk_.hasTrackInput() && current == id;

            QMenu *devMenu = dev->addMenu( name.isEmpty() ? id : name );

            QAction *allAct = devMenu->addAction( QStringLiteral( "All Channels" ) );
            allAct->setCheckable( true );
            allAct->setChecked( isCurrentDevice && currentSelection == 0 );
            connect( allAct, &QAction::triggered, this, [pickDeviceChannels, id]() {
                pickDeviceChannels( id, 1u, 0u );
            } );

            devMenu->addSeparator();
            QMenu *monoMenu   = devMenu->addMenu( QStringLiteral( "Mono" ) );
            QMenu *stereoMenu = devMenu->addMenu( QStringLiteral( "Stereo" ) );

            // channels==0 from listDevices() means "not known without opening"
            // (ASIO, proposal 35) — and THIS MENU MUST NEVER OPEN A DRIVER
            // ITSELF: it can pop up mid-session, during playback or a take,
            // where a driver open is unwelcome. Edit -> Options -> Audio is
            // the deliberate "configure this device" gesture that probes an
            // ASIO device once and caches the result; fall back to that cache.
            uint32_t chCount = d.channels;
            if( chCount == 0 ) chCount = SSettings::instance().audioInputChannelCount( id );
            if( chCount > 0 ) {
                buildMonoStereo( monoMenu, stereoMenu, id, chCount,
                                  isCurrentDevice, currentSelection );
            } else {
                QAction *hint = monoMenu->addAction(
                    QStringLiteral( "Channel count unknown — open in Options → Audio" ) );
                hint->setEnabled( false );
            }
        }

        // --- THE COMPUTER KEYBOARD, plus every MIDI port this machine offers
        //     (proposal 21 L2, design D9). `SMidiInputHub::listPorts()` reports
        //     the keyboard FIRST and it gets its own top-level entry here: its
        //     spec is the bare word "keyboard", never "midi:<name>:...", which
        //     is STrack's own special case (trackInputMidiPort()) rather than a
        //     name this menu would have to spell correctly.
        SMidiInputHub *hub = SApplication::app().midiInputHub();
        const std::vector<audio::MidiPortInfo> midiPorts =
            hub ? hub->listPorts() : std::vector<audio::MidiPortInfo>();
        if( !midiPorts.empty() ) dev->addSeparator();
        for( const audio::MidiPortInfo &p : midiPorts ) {
            const QString name = QString::fromStdString( p.name );
            if( QString::fromStdString( p.id ) == QStringLiteral( "keyboard" ) ) {
                QAction *a = dev->addAction(
                    name.isEmpty() ? QStringLiteral( "Keyboard" ) : name );
                a->setCheckable( true );
                a->setChecked( tk_.getTrackInput() == QStringLiteral( "keyboard" ) );
                connect( a, &QAction::triggered, this, [this]() {
                    setTrackInputSpec_( QStringLiteral( "keyboard" ) );
                } );
                continue;
            }
            // A submenu per port, for the channel: "any" (the whole point of a
            // MIDI port over an audio one is that most instruments want every
            // channel) plus 1..16, matching `midi:<port>:<ch|any>`.
            QMenu *portMenu = dev->addMenu( QStringLiteral( "MIDI: %1" ).arg( name ) );
            const bool onThisPort = tk_.trackInputMidiPort() == name;
            QAction *any = portMenu->addAction( QStringLiteral( "Any channel" ) );
            any->setCheckable( true );
            any->setChecked( onThisPort && tk_.trackInputMidiChannel() < 0 );
            connect( any, &QAction::triggered, this, [this, name]() {
                setTrackInputSpec_( QStringLiteral( "midi:%1:any" ).arg( name ) );
            } );
            portMenu->addSeparator();
            for( int ch = 0; ch < 16; ++ch ) {
                QAction *chAct = portMenu->addAction(
                    QStringLiteral( "Channel %1" ).arg( ch + 1 ) );
                chAct->setCheckable( true );
                chAct->setChecked( onThisPort && tk_.trackInputMidiChannel() == ch );
                connect( chAct, &QAction::triggered, this, [this, name, ch]() {
                    setTrackInputSpec_(
                        QStringLiteral( "midi:%1:%2" ).arg( name ).arg( ch ) );
                } );
            }
        }
    }

    return true;
}

// The two live-input verbs, over the SELECTION like every other head toggle.
void SSMVMixerControl::setTrackInput_( const QString &device, unsigned mask )
{
    const QString spec = device.isEmpty()
        ? QStringLiteral( "none" )
        : QStringLiteral( "audio:%1:%2" ).arg( device ).arg( mask, 0, 16 );
    setTrackInputSpec_( spec );
}

// The MIDI/keyboard counterpart (proposal 21 L2, design D9): `spec` is already
// the portable spelling STrack wants ("keyboard" or "midi:<port>:<ch|any>"),
// so unlike setTrackInput_ above there is nothing here to assemble from a
// device id and a mask - just the same submit-over-the-selection macro.
void SSMVMixerControl::setTrackInputSpec_( const QString &spec )
{
    SStdMixer *mixer = smv_.getModel();
    if( !mixer ) return;
    const QList<STrack *> targets = toggleTargets();
    QUndoStack *stack = SApplication::app().actionHistory()->undoStack();
    const bool macro = targets.size() > 1 && stack;
    if( macro ) stack->beginMacro( QStringLiteral( "Set track input" ) );
    for( STrack *t : targets )
        stimeline::submitActive(
            new SSetTrackInputAction( strackpath::pathOf( mixer, t ), spec ) );
    if( macro ) stack->endMacro();
    refreshArmTooltip_();
}

void SSMVMixerControl::setMonitorMode_( STrack::MonitorMode mode )
{
    SStdMixer *mixer = smv_.getModel();
    if( !mixer ) return;
    const QList<STrack *> targets = toggleTargets();
    QUndoStack *stack = SApplication::app().actionHistory()->undoStack();
    const bool macro = targets.size() > 1 && stack;
    if( macro ) stack->beginMacro( QStringLiteral( "Set monitor mode" ) );
    for( STrack *t : targets ) {
        if( t->getMonitorMode() == mode ) continue;
        stimeline::submitActive(
            new SSetMonitorModeAction( strackpath::pathOf( mixer, t ), mode ) );
    }
    if( macro ) stack->endMacro();
    refreshArmTooltip_();
}

void SSMVMixerControl::onTrackDestroyed_()
{
    for( const QMetaObject::Connection &c : outlivingConnections_ )
        QObject::disconnect( c );
    outlivingConnections_.clear();
}

// The tooltip is where the live state is ANNOUNCED, including the one failure a
// user cannot otherwise see: openLive() REFUSES a device whose rate is not the
// project rate, because a ring entry is stamped in PROJECT frames and the RT
// sums it straight into the device buffer. Monitoring then silently does not
// happen, so it is said here as well as logged.
void SSMVMixerControl::refreshArmTooltip_()
{
    qArm_->setToolTip( armTooltipText_() );
}

// QBX-170. The view's model is the root that HOLDS this lane (the master's
// mixer, or an arrangement's container), which is what srecmode walks down
// from to find a folder ancestor -- the same root the recorders hand it.
SSMVMixerControl::RecordModeState SSMVMixerControl::recordModeState_() const
{
    const SStdMixer *root = smv_.getModel();
    const SProject *project = root ? root->getProjectSafe() : nullptr;
    return { srecmode::resolveMode( root, &tk_, project ),
             srecmode::projectMode( project ) };
}

void SSMVMixerControl::refreshRecordModeMark_()
{
    if( qRecModeMark_ ) {
        const RecordModeState rm = recordModeState_();
        // ONLY WHEN IT DIFFERS from the project's: a lane that states the
        // project's own mode is not marked for stating it.
        const bool differs = ( rm.resolved != rm.project );
        if( differs ) {
            // Coloured for the RESOLVED mode; the tooltip names it. Takes
            // borrows the T button's blue, Overdub the G button's green --
            // asked of the table those buttons are painted from, so the borrow
            // cannot drift from them (QBX-354 darkened both).
            QColor c = SStateButton::engaged( SStateButton::Kind::Takes ).face;
            if( rm.resolved == QLatin1String( "takes-split" ) ) c = QColor( "#8060c0" );
            else if( rm.resolved == QLatin1String( "overdub" ) )
                c = SStateButton::engaged( SStateButton::Kind::Group ).face;
            else if( rm.resolved == QLatin1String( "replace" ) ) c = QColor( "#d08020" );
            // arrangementChanged fires on EVERY applied action, so restyle
            // only when the colour actually moves.
            const QString css =
                QStringLiteral( "QLabel { background:%1; border:1px solid #202020;"
                                " border-radius:2px; }" ).arg( c.name() );
            if( qRecModeMark_->styleSheet() != css )
                qRecModeMark_->setStyleSheet( css );
        }
        qRecModeMark_->setVisible( differs );
    }
    refreshArmTooltip_();
}

// The arm button's tooltip, and describeHead()'s `armTip=` field, from ONE
// function: the seam reports what the button shows.
QString SSMVMixerControl::armTooltipText_() const
{
    QString tip = QStringLiteral(
        "Arm for Recording / Monitoring\n"
        "(Right-click for input, channels and monitor mode)" );
    tip += QStringLiteral( "\nInput: %1" )
               .arg( tk_.hasTrackInput() ? tk_.getTrackInput()
                                         : QStringLiteral( "none" ) );
    // QBX-141: a Default lane names what it resolves to as well.
    tip += QStringLiteral( "\nMonitor: %1" )
               .arg( STrack::monitorModeToString( tk_.getMonitorMode() ) );
    if( tk_.getMonitorMode() == STrack::MonitorMode::Default )
        tip += QStringLiteral( " (%1 in Options)" )
                   .arg( STrack::monitorModeToString(
                             SLiveMonitor::defaultMonitorMode() ) );
    // QBX-170: the lane's RESOLVED record mode, beside its monitor mode, and
    // what it differs from when it does -- the words for the R button's mark.
    {
        const RecordModeState rm = recordModeState_();
        tip += QStringLiteral( "\nRecord mode: %1" ).arg( rm.resolved );
        if( rm.resolved != rm.project )
            tip += QStringLiteral( " (the project's is %1)" ).arg( rm.project );
    }
    // The input-channel selection is visible HERE without opening the menu
    // (main PR #52): the default is no longer "all channels", so a user who
    // never opens the menu still sees which input is being recorded.
    {
        const uint32_t channels = tk_.getRecordingChannels();
        if( channels == 0 ) tip += QStringLiteral( "\nSelected: All Channels" );
        else {
            QString channelStr;
            for( uint32_t ch = 0; ch < 32; ++ch )
                if( channels & ( 1U << ch ) ) {
                    if( !channelStr.isEmpty() ) channelStr += ", ";
                    channelStr += QString::number( ch + 1 );
                }
            tip += QStringLiteral( "\nSelected: %1" ).arg( channelStr );
        }
    }
    if( SLiveMonitor *mon = SApplication::app().liveMonitor() ) {
        if( mon->rateRefusals() > 0 )
            tip += QStringLiteral( "\nMONITORING OFF: the audio device will not "
                                   "run at the project rate" );
        // QBX-292: an armed track the live path leaves out says why, the
        // same reason the [LIVE] log line gives.
        const QString why = mon->skipReason( &tk_ );
        if( !why.isEmpty() )
            tip += QStringLiteral( "\nNOT MONITORED: %1" ).arg( why );
    }
    return tip;
}

void SSMVMixerControl::setRecordingChannels( uint32_t channels )
{
    // Like ARM itself, this follows the selection: picking the input channels
    // for one armed lane out of several selected ones is never what was meant.
    for( STrack *t : toggleTargets() ) t->setRecordingChannels( channels );

    // And the same mask is the second half of `trackInput` (design D9): the
    // recording path and the monitoring path must not be able to disagree about
    // which channels of the device this track is listening to.
    if( tk_.hasTrackInput() )
        setTrackInput_( tk_.trackInputAudioDevice(), channels ? channels : 1u );

    refreshArmTooltip_();
}

// Highlight follows the selection SET, not just the primary: with several
// tracks selected every one of their heads is lit, which is the only way the
// user can see what a broadcast toggle is about to hit. `track` is unused —
// this is wired to both selection signals.
void SSMVMixerControl::onSelectedTrackChanged( STrack * )
{
    onSelectionChanged();
}

void SSMVMixerControl::onSelectionChanged()
{
    SStdMixer *mixer = smv_.getModel();
    const bool wasSelected = selected_;
    const bool wasPrimary  = primary_;
    selected_ = mixer && mixer->isTrackSelected( &tk_ );
    primary_  = mixer && mixer->getSelectedTrack() == &tk_;
    if( wasSelected != selected_ || wasPrimary != primary_ ) {
        update();  // Repaint to update background color
    }
}

// Proposal 34 — one metering tick for this track's meter.
void SSMVMixerControl::onMeterTick( offset_t pos, qint64 nowMs, bool live )
{
    // The fader's READ display (proposal 37 P6) runs first and unconditionally:
    // it is not the meter's business and it must keep working on a lane whose
    // meter is hidden by the density rules.
    pumpReadValue( pos );
    pumpReadPan( pos );

    // A hidden meter does ZERO work: this is the first and cheapest layer of the
    // repaint-storm defence (30 heads x 30 Hz), and in Tiny density every meter
    // in the project is hidden.
    if( !qMeter_ || !qMeter_->isVisible() ) return;

    // Meters follow mute/solo. This is already EMERGENT — an inaudible track has
    // its mixer input plug nulled (SStdMixer::reconnectTracksToMixer), so nothing
    // pulls or freezes its pages and the mute's epoch bump stales the old ones —
    // but the pages are the TRACK's own output and can legitimately still hold
    // audio (another consumer may have frozen them). Check the model too, so the
    // result does not depend on which path won: THREADING rule 4.
    if( !live ) { qMeter_->pushIdle( nowMs ); return; }

    // THE shared rule (app/model/ssolorules.h) — the same one the mixer routes
    // by. Spelling it out here a second time is how the meter and the ear got to
    // disagree about nested lanes.
    if( !ssolo::isLaneAudible( smv_.getModel(), &tk_ ) ) {
        qMeter_->pushIdle( nowMs );
        return;
    }

    // A LIVE-OWNED track has NO FROZEN PAGES to read (proposal 21 L1b): its
    // audio is rendered by the pump and its chain is excluded from the frozen
    // sum, so the probe would MISS every tick and the bar would decay to the
    // floor while the performer is playing. The head therefore shows the
    // PRE-FX INPUT level, which is the one thing measurable from the main
    // thread, and the meter's label says so. A post-FX live meter would need
    // the pump to publish levels by position - engine work, and not this phase.
    if( tk_.isLiveOwnedLane() ) {
        if( SLiveMonitor *mon = SApplication::app().liveMonitor() ) {
            const double peak = mon->takeInputPeak( &tk_ );
            twLevelSample ls;
            ls.peak       = (float) peak;
            // No RMS is available without keeping a window on the pump thread,
            // and a wrong one would read as a quiet signal. Report the peak as
            // both and let the bar be a peak bar: honest, if coarse.
            ls.meanSquare = (float) ( peak * peak );
            ls.frames     = 1;
            ls.clipped    = peak >= 1.0;
            qMeter_->setMeterLabel(
                QStringLiteral( "Input level (pre-FX) - this track is MONITORED, "
                                "so it has no frozen pages to read" ) );
            qMeter_->pushLevel( ls, nowMs );
            return;
        }
    }

    // Re-bind every tick rather than only in the ctor: setTap() is a pointer
    // compare that no-ops when unchanged, and it makes the meter self-healing if
    // the track's components are ever rebuilt under it — a meter silently dead
    // because it bound before its tap existed is a whole bug class avoided for
    // one comparison.
    probe_.setTap( tk_.getRootComponent() );

    const int shown = syncMeterLanes();

    twLevelSampleSet s;
    if( probe_.advanceTo( pos, s, shown ) ) qMeter_->pushLevel( s, nowMs );
    else                                    qMeter_->pushIdle( nowMs );
}

// Proposal 36 B8 — how many lanes this head's meter draws.
//
// The width is the TAP's declared width. For a track that IS the project's,
// since B4 built one twTrackMix / twPluginChain / twRewire of the project's
// width rather than a per-track bus count; asking the component rather than
// SProject keeps the meter and the audio reading one number, and it is the same
// number §4.5's width-mismatch rule compares a cached page against.
//
// The drawn count is capped at SLevelMeter::MONITOR_LANES — see the constant for
// why the head follows the device rule rather than growing.
int SSMVMixerControl::syncMeterLanes()
{
    std::shared_ptr<twComponent> tap = tk_.getRootComponent();
    const int width = tap ? (int) tap->getOutputChannels() : 1;
    const int shown = qMin( width > 0 ? width : 1, SLevelMeter::MONITOR_LANES );
    if( qMeter_ ) qMeter_->setLanes( shown, width );   // no-op when unchanged
    return shown;
}

int SSMVMixerControl::tkPushMeterLevel( const twLevelSampleSet &s, qint64 nowMs )
{
    const int shown = syncMeterLanes();
    updateLayout();
    if( qMeter_ ) qMeter_->pushLevel( s, nowMs );
    return shown;
}

bool SSMVMixerControl::tkClickMonitor()
{
    if( !qMon_ ) return false;
    qMon_->click();     // clicked() -> monitorSpeakerClicked_, as a user's click
    return true;
}

namespace {
// The Monitor menu of `which`, built by the head's own builders into `holder`
// and returned; nullptr when there is none.
QMenu *monitorMenuOf( QMenu &holder, const QString &which,
                      const std::function<void( QMenu & )> &speaker,
                      const std::function<bool( QMenu & )> &arm )
{
    if( which == QLatin1String( "speaker" ) ) { speaker( holder ); return &holder; }
    if( which != QLatin1String( "arm" ) || !arm( holder ) ) return nullptr;
    for( QAction *a : holder.actions() )
        if( a->menu() && a->menu()->title() == QLatin1String( "Monitor" ) )
            return a->menu();
    return nullptr;
}
}

QString SSMVMixerControl::tkDescribeMonitorMenu( const QString &which )
{
    if( !qMon_ && which == QLatin1String( "speaker" ) ) return QString();
    QMenu holder;
    QMenu *m = monitorMenuOf( holder, which,
                              [this]( QMenu &x ) { buildSpeakerMenu_( x ); },
                              [this]( QMenu &x ) { return buildChannelMenu_( x ); } );
    if( !m ) return QString();
    QStringList items;
    for( QAction *a : m->actions() ) {
        if( a->isSeparator() ) continue;
        items << QStringLiteral( "%1=%2{%3}" )
                     .arg( a->text() ).arg( a->isChecked() ? 1 : 0 ).arg( a->toolTip() );
    }
    return QStringLiteral( "%1[%2]" ).arg( m->title(), items.join( QLatin1Char( '|' ) ) );
}

bool SSMVMixerControl::tkPickMonitorMenu( const QString &which, const QString &label )
{
    if( !qMon_ && which == QLatin1String( "speaker" ) ) return false;
    QMenu holder;
    QMenu *m = monitorMenuOf( holder, which,
                              [this]( QMenu &x ) { buildSpeakerMenu_( x ); },
                              [this]( QMenu &x ) { return buildChannelMenu_( x ); } );
    if( !m ) return false;
    for( QAction *a : m->actions() )
        if( a->text() == label ) { a->trigger(); return true; }
    return false;
}

bool SSMVMixerControl::tkPickArmMenu( const QString &path )
{
    if( !qArm_ || liveInputRefused_ ) return false;   // no R, no menu (QBX-396)
    QStringList steps;
    for( const QString &s : path.split( QLatin1Char( '>' ) ) )
        if( !s.trimmed().isEmpty() ) steps << s.trimmed();
    if( steps.isEmpty() ) return false;
    QMenu holder;
    if( !buildChannelMenu_( holder ) ) return false;
    QMenu *m = &holder;
    for( int i = 0; i < steps.size(); ++i ) {
        QAction *hit = nullptr;
        for( QAction *a : m->actions() ) {
            const QString label = a->menu() ? a->menu()->title() : a->text();
            if( !a->isSeparator() && label == steps[i] ) { hit = a; break; }
        }
        if( !hit || !hit->isEnabled() ) return false;
        const bool leaf = ( i + 1 == steps.size() );
        if( !leaf ) {
            if( !hit->menu() ) return false;
            m = hit->menu();
            continue;
        }
        if( hit->menu() ) return false;
        hit->trigger();
        return true;
    }
    return false;
}

bool SSMVMixerControl::tkClickToggle( const QString &which, bool on )
{
    QPushButton *b = nullptr;
    if(      which == QStringLiteral( "mute" ) )  b = qMute_;
    // ...nor an S on the master or the conductor (QBX-398).
    else if( which == QStringLiteral( "solo" ) )  b = soloRefused_ ? nullptr : qSolo_;
    // A system lane has no R to press (QBX-396), so there is nothing to click.
    else if( which == QStringLiteral( "arm" ) )   b = liveInputRefused_ ? nullptr : qArm_;
    else if( which == QStringLiteral( "takes" ) ) b = qTakes_;
    else if( which == QStringLiteral( "group" ) ) b = qGroup_;
    if( !b ) return false;
    // click() and not setChecked(): the point is to go through the button's
    // own toggled() signal, which is the wire the broadcast hangs off.
    if( b->isChecked() != on ) b->click();
    return true;
}

// Proposal 45 AC4.4: move THIS HEAD's fader to `db` and let it commit.
//
// It drives the SLIDER rather than calling applyVolume_ directly, so the real
// chain runs -- valueChanged -> sliderToDB -> applyVolume_ -> pathOf() ->
// set-track-volume (or an automation write tick while playing). That chain is
// the thing under test: a head whose slider moves and whose action never fires
// is D9's write-side defect, and only a HEARD level can tell the two apart.
//
// The head exists only because the lane has a ROW, so this verb cannot reach a
// hidden lane at all -- which is the point rather than a limitation.
//
// THE CURVE DOES NOT ROUND-TRIP (the fader is an integer control:
// sDbToFader(0.0) is tick -191 and sFaderToDb of that is +0.0625 dB), so a
// caller asserts a BAND around the dB it asked for, never an exact value.
bool SSMVMixerControl::tkDragFaderDb( double db, int steps )
{
    if( !qVolume_ ) return false;
    const int to = dbToSlider( db );
    const int from = qVolume_->value();
    if( to == from ) return false;          // tkSetFaderDb's reason, same answer
    if( steps < 1 ) steps = 1;

    // setSliderDown() is QAbstractSlider's OWN public spelling of "the handle
    // is held", and is what Qt's mousePressEvent/mouseReleaseEvent call
    // internally -- so sliderPressed and sliderReleased are emitted exactly as
    // a real drag emits them, and the gesture bookkeeping under test is the
    // production one. Deliberately NOT a synthetic QMouseEvent at the handle's
    // rectangle: a head built off screen is never mapped, so its children's
    // geometry is whatever the layout last guessed, and a press would land
    // somewhere else (or nowhere) for reasons that have nothing to do with
    // what this gates.
    qVolume_->setSliderDown( true );
    for( int i = 1; i <= steps; ++i )
        qVolume_->setValue( from + ( ( to - from ) * i ) / steps );
    qVolume_->setSliderDown( false );
    return true;
}

bool SSMVMixerControl::tkSetFaderDb( double db )
{
    if( !qVolume_ ) return false;
    const int tick = dbToSlider( db );
    if( qVolume_->value() == tick ) {
        // setValue() emits nothing when the tick is unchanged, so a case that
        // asked for a value the fader already holds would silently assert
        // nothing. Say so rather than reporting success.
        return false;
    }
    qVolume_->setValue( tick );
    return true;
}

bool SSMVMixerControl::tkSendFaderKey( const QString &key )
{
    Qt::Key k = Qt::Key_unknown;
    if(      key == QStringLiteral( "Home" ) ) k = Qt::Key_Home;
    else if( key == QStringLiteral( "End" ) )  k = Qt::Key_End;
    else return false;
    // QApplication::sendEvent runs the exact same dispatch a real keystroke
    // would (installed event filters first, then the target's own event()),
    // so this reaches eventFilter() above precisely as focus + a keystroke
    // would — without needing real OS-level focus under QT_QPA_PLATFORM=offscreen.
    QKeyEvent ev( QEvent::KeyPress, k, Qt::NoModifier );
    QApplication::sendEvent( qVolume_, &ev );
    return true;
}

bool SSMVMixerControl::hasInstrumentSlot() const
{
    SPluginChain *chain = tk_.getPluginChain();
    if( !chain || chain->getSlotCount() <= 0 ) return false;
    SPluginSlot *slot = chain->getSlotAt( 0 );
    // The DESCRIPTOR's flag, not the live plugin's: a slot whose plugin is
    // missing on this machine keeps its identity (plugins/CONTRACT), and the
    // head must still show that the track is an instrument track.
    return slot && slot->getDescriptor().isInstrument;
}

void SSMVMixerControl::instrumentClicked()
{
    SPluginChain *chain = tk_.getPluginChain();
    SPluginSlot *slot = chain ? chain->getSlotAt( 0 ) : nullptr;
    if( !slot ) return;

    SStdMixer *mixer = smv_.getModel();
    SObject *root = mixer ? static_cast<SObject *>( mixer ) : nullptr;
    if( !root ) return;
    const QString trackPath =
        strackpath::pathToString( strackpath::pathOf( root, &tk_ ) );

    // The generic parameter editor, as its own window - the same widget the FX
    // strip opens on a double-click, so a parameter edit is the same undoable
    // set-plugin-param either way (pluginui/CONTRACT inv. 3). The native
    // editor is proposal 33 M3.
    SPluginParamEditor *editor =
        new SPluginParamEditor( slot, trackPath, 0, nullptr );
    editor->setAttribute( Qt::WA_DeleteOnClose );
    editor->setWindowTitle( tr( "%1 - %2" )
        .arg( tk_.getSName(), slot->getDescriptor().name.empty()
                                  ? tr( "Instrument" )
                                  : QString::fromStdString(
                                        slot->getDescriptor().name ) ) );
    editor->resize( 340, 420 );
    editor->show();
}

const QWidget *SSMVMixerControl::nameWidget() const
{
    return qTrkLabel_;
}

QString SSMVMixerControl::describeHead()
{
    // Apply the density rules for the CURRENT size before describing them: Qt
    // delivers no resizeEvent to a widget that was never shown, so a headless
    // caller's resize() alone would describe the previous layout. Same reason
    // as describeMeter().
    updateLayout();

    struct Row { QPushButton *b; const char *tag; };
    const Row rows[] = { { qMute_, "M" }, { qSolo_, "S" }, { qArm_, "R" },
                         { qTakes_, "T" }, { qGroup_, "G" },
                         { qInstr_, "I" }, { qAuto_, "A" } };
    QStringList visible;
    int nVisible = 0;
    for( const Row &r : rows )
        if( r.b && !r.b->isHidden() ) { visible << QLatin1String( r.tag ); ++nVisible; }
    QStringList ink;   // QBX-354's `ink=`, hidden buttons included
    for( const Row &r : rows )
        if( r.b ) ink << SStateButton::describe( QLatin1String( r.tag ), r.b );
    // QBX-143, APPENDED at the end of ink=: the monitor speaker, read back off
    // its own sheet like every other button. Absent on a system lane, which
    // has no speaker.
    if( qMon_ ) ink << SStateButton::describe( QStringLiteral( "Mon" ), qMon_ );

    const int btn = ( density_ == Density::Full ) ? 20 : 16;
    const QMargins m = qLayout_->contentsMargins();
    const int contentW = width() - m.left() - m.right();
    const int contentH = height() - m.top() - m.bottom();
    const bool columnVertical =
        ( qBtnCol_->direction() == QBoxLayout::TopToBottom );
    // "Hiding beats clipping" made assertable: the VISIBLE strip has to fit the
    // lane it was given, in the direction the buttons are laid out.
    const int run = nVisible > 0 ? nVisible * btn + ( nVisible - 1 ) * 2 : 0;
    const bool fitH = columnVertical ? ( contentH >= run )
                                     : ( nVisible == 0 || contentH >= btn );
    const bool fitW = columnVertical ? ( nVisible == 0 || contentW >= btn )
                                     : ( contentW >= run );

    const char *dens = density_ == Density::Full ? "Full"
                     : density_ == Density::Compact ? "Compact" : "Tiny";
    const char *spot = labelSpot_ == LabelSpot::BesideButtons ? "beside"
                     : labelSpot_ == LabelSpot::InButtonRow ? "inrow" : "ownline";

    // `Amode` is the MODE GLYPH (proposal 37 P6): the track's automation mode,
    // reported at EVERY density - the button hides on a short lane, the mode
    // does not stop existing. Appended after `name=` on purpose, so every
    // committed `contains=` written against the P4 string still matches.
    // `pan` is the pan control's TEXT (spanscale's one spelling) plus whether
    // the control is shown and enabled. Appended AFTER `Amode=` for the reason
    // `Amode` was appended after `name=`: every committed `contains=` string
    // must still match (AC4.1).
    return QStringLiteral( "density=%1|w=%2|h=%3|btns=%4|I=%5|A=%6"
                           "|fitW=%7|fitH=%8|name=%9|Amode=%10"
                           "|pan=%11|panShown=%12|panOn=%13|volOn=%14" )
        .arg( QLatin1String( dens ) ).arg( width() ).arg( height() )
        .arg( visible.join( QLatin1Char( ',' ) ) )
        .arg( ( qInstr_ && !qInstr_->isHidden() ) ? 1 : 0 )
        .arg( ( qAuto_ && !qAuto_->isHidden() ) ? 1 : 0 )
        .arg( fitW ? 1 : 0 ).arg( fitH ? 1 : 0 )
        .arg( QLatin1String( spot ) )
        .arg( sAutomationModeToString( trackAutomationMode() ) )
        .arg( sPanText( tk_.getPan() ) )
        .arg( ( qPan_ && !qPan_->isHidden() ) ? 1 : 0 )
        .arg( ( qPan_ && qPan_->isEnabled() ) ? 1 : 0 )
        // QBX-114: the FADER's enabled state, appended last for the same
        // AC4.1 reason `pan` was. 0 on the conductor, which carries no audio.
        .arg( ( qVolume_ && qVolume_->isEnabled() ) ? 1 : 0 )
        // QBX-292: the arm button's tooltip, its lines joined by " / ".
        // Appended LAST, for the same reason.
        + QStringLiteral( "|armTip=" )
        + armTooltipText_().replace( QLatin1Char( '\n' ), QStringLiteral( " / " ) )
        // QBX-170, APPENDED after armTip: the lane's resolved record mode
        // (at EVERY density, as Amode: the mode does not stop existing on a
        // short lane), and whether the mark is ON SCREEN -- read off the mark
        // and the R button it rides on, not recomputed, so a mark that failed
        // to show reads 0 here.
        + QStringLiteral( "|recMode=" ) + recordModeState_().resolved
        + QStringLiteral( "|recModeMark=" )
        + ( qRecModeMark_ && !qRecModeMark_->isHidden() && !qArm_->isHidden()
                ? QStringLiteral( "1" ) : QStringLiteral( "0" ) )
        // QBX-382, APPENDED LAST: whether the R button is LIT, read off the
        // button itself (its checked state, which follows the track's
        // armedForRecordingChanged), never recomputed from the model -- so a
        // gate can hold it against the live monitor's own answer and see the
        // two agree: lit and live, or off and not live.
        + QStringLiteral( "|armLit=" )
        + ( qArm_ && qArm_->isChecked() ? QStringLiteral( "1" ) : QStringLiteral( "0" ) )
        // QBX-354, APPENDED LAST: every state button's face and letter, at
        // rest and (where its sheet has one) engaged, read back off the sheet
        // each button CARRIES -- the text QStyleSheetStyle paints from -- and
        // never asked of the colour table, so a button styled past the table
        // reports what it really paints. Hidden buttons are reported too: a
        // button hides on a short lane, its colours do not stop existing.
        // `assert-button-contrast` holds each pair to WCAG AA.
        + QStringLiteral( "|ink=" ) + ink.join( QLatin1Char( ',' ) )
        // QBX-143, APPENDED LAST: the monitor speaker. `monitor=` is the mode
        // its GLYPH shows and `monLit=` whether it is LIT, both read off the
        // widget (its mode and its checked state), never recomputed: the lit
        // state is SLiveMonitor::isInputMonitored's answer as the head last
        // heard it, so a head that missed monitoredInputsChanged reads stale
        // here. `monShown=` is whether it is on screen at this height (it
        // rides with the name). On a system lane there is no speaker:
        // `monitor=none|monLit=0|monShown=0`.
        + QStringLiteral( "|monitor=" )
        + ( qMon_ ? SMonitorSpeaker::modeText( qMon_->mode() ) : QStringLiteral( "none" ) )
        + QStringLiteral( "|monLit=" )
        + ( qMon_ && qMon_->isLit() ? QStringLiteral( "1" ) : QStringLiteral( "0" ) )
        + QStringLiteral( "|monShown=" )
        + ( qMon_ && !qMon_->isHidden() && qNameBox_ && !qNameBox_->isHidden()
                ? QStringLiteral( "1" ) : QStringLiteral( "0" ) )
        // QBX-141, APPENDED LAST: the mode the speaker's glyph RESOLVES to,
        // read off the widget like `monitor=` -- the Options default for a
        // Default lane (`monitor=default`), the mode itself otherwise; `none`
        // where there is no speaker.
        + QStringLiteral( "|monRes=" )
        + ( qMon_ ? SMonitorSpeaker::modeText( qMon_->resolvedMode() )
                  : QStringLiteral( "none" ) );
}

QString SSMVMixerControl::describeMeter()
{
    if( !qMeter_ ) return QStringLiteral( "vis=0" );
    // Apply the density rules for the CURRENT size before describing them: Qt
    // does not deliver a resizeEvent to a widget that was never shown, so a
    // headless caller's resize() alone would describe the previous layout.
    // Same reason for the lane sync: a headless head never receives a meterTick.
    syncMeterLanes();
    updateLayout();
    return qMeter_->describe();
}

SSMVMixerControl::Density SSMVMixerControl::densityFor( int h ) const
{
    if( h >= DENSITY_FULL_MIN_H )    return Density::Full;
    if( h >= DENSITY_COMPACT_MIN_H ) return Density::Compact;
    return Density::Tiny;
}

// The head is sized to its lane, and lanes are individually sized — so the
// strip reshapes itself to whatever it is given rather than overflowing its
// widget (which Qt would simply clip, the "squashed head" symptom).
void SSMVMixerControl::applyDensity( Density d )
{
    const int btn = ( d == Density::Full ) ? 20 : 16;
    for( QPushButton *b : { qMute_, qSolo_, qArm_, qTakes_, qGroup_,
                            qInstr_, qAuto_ } )
        b->setFixedSize( btn, btn );
    // The record-mode mark sits in R's top-right corner. Smaller on the 16 px
    // button, where a 7 px dot covers the top of the glyph (looked at in a
    // grab, QBX-170).
    if( qRecModeMark_ ) {
        const int dot = ( d == Density::Full ) ? 7 : 5;
        qRecModeMark_->setFixedSize( dot, dot );
        qRecModeMark_->move( btn - dot - 1, 1 );
    }

    // NO R ON A SYSTEM LANE (QBX-396, the author's convention
    // `no-refuse-only-controls-on-system-lanes`): arm-track is refused there,
    // so the button could only ever announce "Can't arm the master lane.".
    // The two densities that show R below show it only where the lane takes
    // the verb. The column-fit counts in this function still COUNT R, on
    // purpose: a system lane then changes density, name spot and second pair
    // at exactly the heights an ordinary lane does, and hiding R only closes
    // its slot (T and G move up one) -- nothing else in the head moves.
    //
    // The second button pair (proposal 37 6.1): Full density only, and only
    // while the COLUMN still fits. "I" additionally needs slot 0 to actually be
    // an instrument - a button that opens nothing is worse than no button.
    const bool showAuto  = ( d == Density::Full ) && buttonColumnFits( btn, 6 );
    const bool showInstr = ( d == Density::Full ) && hasInstrumentSlot()
                         && buttonColumnFits( btn, showAuto ? 7 : 6 );
    qAuto_->setVisible( showAuto );
    qInstr_->setVisible( showInstr );

    switch( d ) {
    case Density::Full:
        // Buttons in a column beside the name + tall fader with its dB readout.
        qBtnCol_->setDirection( QBoxLayout::TopToBottom );
        qStripRow_->setDirection( QBoxLayout::LeftToRight );
        qFaderRow_->setDirection( QBoxLayout::LeftToRight );
        qMute_->show(); qSolo_->setVisible( !soloRefused_ );
        qArm_->setVisible( !liveInputRefused_ ); qTakes_->show(); qGroup_->show();
        qVolume_->show();
        qVolLabel_->show();
        // THE PAN CONTROL IS FULL-DENSITY ONLY (D4). It is the least urgent
        // thing in the strip: a fader you cannot see is worse than a meter you
        // cannot see, and a pan you cannot see is worse than neither. Hiding
        // beats clipping, exactly as the rest of this switch has it.
        qPan_->show();
        qPanLabel_->setVisible( height() >= 132 );
        qMeter_->show();
        placeLabel( LabelSpot::BesideButtons );
        break;
    case Density::Compact: {
        // Small buttons beside a horizontal fader; the dB readout only survives
        // while there is room for another row.
        qFaderRow_->setDirection( QBoxLayout::TopToBottom );
        qMute_->show(); qSolo_->setVisible( !soloRefused_ );
        qArm_->setVisible( !liveInputRefused_ ); qTakes_->show(); qGroup_->show();
        qVolume_->show();
        qVolLabel_->setVisible( height() >= 84 );
        qPan_->hide();
        qPanLabel_->hide();
        // The meter is the first thing to go when the rows stack up: a fader you
        // cannot see is worse than a meter you cannot see.
        qMeter_->setVisible( height() >= 60 );
        // The buttons stay a COLUMN as long as one fits vertically — that is
        // what leaves the name a place beside them. Five 16 px buttons need 92
        // px of the ~96 a default 100 px lane has; below that they lie down into
        // a row, which fills the minimal 120 px column all by itself and pushes
        // the name back onto a line of its own.
        if( buttonColumnFits( btn, 5 ) ) {
            qBtnCol_->setDirection( QBoxLayout::TopToBottom );
            qStripRow_->setDirection( QBoxLayout::LeftToRight );
            placeLabel( LabelSpot::BesideButtons );
        } else {
            qBtnCol_->setDirection( QBoxLayout::LeftToRight );
            qStripRow_->setDirection( QBoxLayout::TopToBottom );
            placeLabel( nameFitsInButtonRow( btn ) ? LabelSpot::InButtonRow
                                                   : LabelSpot::OwnLine );
        }
        break;
    }
    case Density::Tiny:
        // Barely a lane: the name, and Mute/Solo beside it while a single
        // button row still fits under it. Hiding beats clipping — a
        // half-drawn fader reads as a rendering bug.
        qBtnCol_->setDirection( QBoxLayout::LeftToRight );
        qStripRow_->setDirection( QBoxLayout::TopToBottom );
        qFaderRow_->setDirection( QBoxLayout::TopToBottom );
        qArm_->hide(); qTakes_->hide(); qGroup_->hide();
        qMute_->setVisible( height() >= 38 );
        qSolo_->setVisible( height() >= 38 && !soloRefused_ );
        qVolume_->hide();
        qVolLabel_->hide();
        qPan_->hide();
        qPanLabel_->hide();
        qMeter_->hide();
        // Only M/S here, so the name usually does fit beside them — which is the
        // whole strip on a lane this short.
        placeLabel( nameFitsInButtonRow( btn ) ? LabelSpot::InButtonRow
                                               : LabelSpot::OwnLine );
        break;
    }

    // The fader lies down whenever it is short of vertical room (or the column
    // is wide enough to make a horizontal fader the nicer shape).
    const bool horizontalFader = wideMode_ || ( d != Density::Full );
    qVolume_->setOrientation( horizontalFader ? Qt::Horizontal : Qt::Vertical );
    qVolume_->setMinimumHeight( horizontalFader ? 16 : 40 );
    qVolume_->setMaximumHeight( horizontalFader ? 20 : QWIDGETSIZE_MAX );

    // The meter lies down with the fader so the two read as one control.
    qMeter_->setOrientation( horizontalFader ? Qt::Horizontal : Qt::Vertical );

    // In Tiny the name is the whole strip; keep it off the grip and readable.
    qNameBox_->setVisible( height() >= 14 );
    // ...and the monitor speaker after it, while its 16 px still fit.
    if( qMon_ ) qMon_->setVisible( monitorSpeakerFits() );
}

// Move the name to the spot the current shape of the strip calls for. A no-op
// when it is already there, because applyDensity() runs on every resize and
// re-inserting a widget on each pixel of a drag would thrash the layout.
void SSMVMixerControl::placeLabel( LabelSpot spot )
{
    if( labelSpot_ == spot ) return;
    // removeWidget() is a no-op on the layouts that do not hold it.
    qRightCol_->removeWidget( qNameBox_ );
    qStripRow_->removeWidget( qNameBox_ );
    qBtnCol_->removeWidget( qNameBox_ );

    switch( spot ) {
    case LabelSpot::BesideButtons:
        qRightCol_->insertWidget( 0, qNameBox_, 0 );
        break;
    case LabelSpot::InButtonRow:
        // Just before the trailing stretch, centred against the small buttons.
        qBtnCol_->insertWidget( qBtnCol_->count()-1, qNameBox_, 1,
                                Qt::AlignVCenter );
        break;
    case LabelSpot::OwnLine:
        qStripRow_->insertWidget( 0, qNameBox_, 0 );
        break;
    }
    // The name takes the row's slack when it is in it; otherwise the trailing
    // stretch does (that is what keeps the buttons packed to the top/left).
    qBtnCol_->setStretch( qBtnCol_->count()-1,
                          spot == LabelSpot::InButtonRow ? 0 : 1 );
    labelSpot_ = spot;
}

// Does a column of `nBtns` buttons of this size still fit the lane's height?
// Below that the buttons have to lie down into a row.
bool SSMVMixerControl::buttonColumnFits( int btn, int nBtns ) const
{
    const QMargins m = qLayout_->contentsMargins();
    return height() - m.top() - m.bottom() >= nBtns*btn + (nBtns-1)*2;
}

// Does a name field wide enough to read still fit beside the visible buttons?
// Purely a width question: the button row is fixed-size, so what is left over is
// what the name would get.
bool SSMVMixerControl::nameFitsInButtonRow( int btn ) const
{
    int nBtns = 0;
    for( QPushButton *b : { qMute_, qSolo_, qArm_, qTakes_, qGroup_,
                            qInstr_, qAuto_ } )
        if( !b->isHidden() ) ++nBtns;
    if( nBtns == 0 ) return false;      // no row to ride on
    const QMargins m = qLayout_->contentsMargins();
    int content = width() - m.left() - m.right();
    int row = nBtns*btn + (nBtns-1)*2;  // qBtnCol_ spacing is 2
    // The monitor speaker rides with the name (QBX-143), so the name keeps its
    // readable width BESIDE it: the speaker's room is counted, never taken
    // out of the name.
    const int speaker = ( qMon_ && monitorSpeakerFits() ) ? MON_W + 2 : 0;
    return content - row - 2 - speaker >= NAME_MIN_W;
}

bool SSMVMixerControl::monitorSpeakerFits() const
{
    const QMargins m = qLayout_->contentsMargins();
    return height() - m.top() - m.bottom() >= MON_W;
}

void SSMVMixerControl::updateLayout()
{
    // Applied on every resize, not only on a mode flip: some rules (the dB
    // readout) depend on the height *within* a density. Every setter below
    // no-ops when the value is unchanged, so this stays cheap during a drag.
    wideMode_ = width() > WIDE_MODE_THRESHOLD;
    density_  = densityFor( height() );
    applyDensity( density_ );
}

// ---------------------------------------------------------------------------
// The "A" button: the track's automation MODE (proposal 37 P6, design D5/6.1)
// ---------------------------------------------------------------------------
//
// One button, one mode, EVERY lane the track owns. See the declaration in the
// header for why that is the only unambiguous reading of a single head button.

namespace {

// One addressable lane of `track`: its own `self:` lanes plus every `param:`
// lane on every plugin slot in its chain.
struct LaneAddr {
    QString target;
    int     slotIndex = -1;
    SAutomationLane *lane = nullptr;
};

QList<LaneAddr> lanesOfTrack( STrack &tk )
{
    QList<LaneAddr> out;
    const QList<SAutomationLane *> own = tk.automationLanes();
    for( SAutomationLane *l : own ) out.append( LaneAddr{ l->target(), -1, l } );
    if( SPluginChain *chain = tk.getPluginChain() ) {
        for( int i = 0; i < chain->getSlotCount(); ++i ) {
            SPluginSlot *slot = chain->getSlotAt( i );
            if( !slot ) continue;
            const QList<SAutomationLane *> sl = slot->automationLanes();
            for( SAutomationLane *l : sl )
                out.append( LaneAddr{ l->target(), i, l } );
        }
    }
    return out;
}

// The six modes in cycle order. Off first, so a fresh track's button reads
// "nothing is being consumed" and the first click turns Trim on.
const SAutomationMode kModeCycle[] = {
    SAutomationMode::Off,  SAutomationMode::Trim,  SAutomationMode::Read,
    SAutomationMode::Touch, SAutomationMode::Latch, SAutomationMode::Write
};

}  // namespace

SAutomationMode SSMVMixerControl::trackAutomationMode() const
{
    const QList<LaneAddr> lanes = lanesOfTrack( const_cast<STrack &>( tk_ ) );
    if( lanes.isEmpty() ) return SAutomationMode::Off;
    const SAutomationMode first = lanes.first().lane->mode();
    for( const LaneAddr &a : lanes )
        if( a.lane->mode() != first ) return first;   // they disagree: report
                                                      // the first, which is the
                                                      // track's own Volume lane
                                                      // whenever there is one
    return first;
}

void SSMVMixerControl::setTrackAutomationMode( SAutomationMode m )
{
    SStdMixer *mixer = smv_.getModel();
    if( !mixer ) return;
    const QList<int> trackPath = strackpath::pathOf( mixer, &tk_ );
    if( trackPath.isEmpty() ) return;

    QList<LaneAddr> lanes = lanesOfTrack( tk_ );
    QUndoStack *stack = SApplication::app().actionHistory()->undoStack();

    if( lanes.isEmpty() ) {
        // Nothing to set a mode ON. Create the lane the head's own control
        // writes to, so the button is never a silent no-op.
        stimeline::submitActive(
            new SAddAutomationLaneAction( trackPath,
                                          QStringLiteral( "self:Volume" ), m,
                                          -1, -1,
                                          std::vector<SAutomationPoint>(),
                                          QString() ) );
        refreshAutomationButton();
        return;
    }

    // ONE undo step for one gesture (timeline inv. 12's rule, applied to the
    // lanes of a track rather than to a selection of tracks).
    const bool macro = ( lanes.size() > 1 ) && stack;
    if( macro ) stack->beginMacro( QStringLiteral( "Automation mode" ) );
    for( const LaneAddr &a : lanes )
        stimeline::submitActive(
            new SSetAutomationModeAction( trackPath, a.target, m,
                                          a.slotIndex, -1 ) );
    if( macro ) stack->endMacro();
    refreshAutomationButton();
}

void SSMVMixerControl::automationClicked()
{
    const SAutomationMode cur = trackAutomationMode();
    int i = 0;
    for( int k = 0; k < 6; ++k ) if( kModeCycle[k] == cur ) { i = k; break; }
    setTrackAutomationMode( kModeCycle[( i + 1 ) % 6] );
}

void SSMVMixerControl::showAutomationModeMenu()
{
    QMenu menu;
    const SAutomationMode cur = trackAutomationMode();
    for( SAutomationMode m : kModeCycle ) {
        QString label = sAutomationModeToString( m );
        if( !label.isEmpty() ) label[0] = label[0].toUpper();
        QAction *a = menu.addAction( label );
        a->setCheckable( true );
        a->setChecked( m == cur );
        QObject::connect( a, &QAction::triggered, &menu,
                          [this, m]() { setTrackAutomationMode( m ); } );
    }
    menu.exec( QCursor::pos() );
}

void SSMVMixerControl::refreshAutomationButton()
{
    if( !qAuto_ ) return;
    const SAutomationMode m = trackAutomationMode();
    // The letter stays "A" at every density - three of the six modes start
    // with a letter another button already uses (R/T/L/W vs Arm/Takes), and a
    // 20 px square is not the place to introduce that ambiguity. The MODE is
    // carried by colour and by the tooltip, and it is `Amode=` in
    // describeHead(), which is what a test reads.
    // The face follows the mode; the colours are app/timeline/sstatebutton.h's
    // (QBX-354), where Off is the released look of every other button.
    qAuto_->setStyleSheet( SStateButton::automationStyleSheet( m ) );
    qAuto_->setToolTip( tr( "Automation mode: %1\n"
                            "Click to cycle, right-click to pick.\n"
                            "Applies to every automation lane on this track." )
                            .arg( sAutomationModeToString( m ) ) );
}

// ---------------------------------------------------------------------------
// The fader shows the READ value while a Read-family Volume lane exists
// ---------------------------------------------------------------------------

void SSMVMixerControl::pumpReadValue( offset_t pos )
{
    SAutomationLane *lane = tk_.automationLane( QStringLiteral( "self:Volume" ) );
    if( !lane || !SAutomationRecorder::isReadFamily( lane->mode() ) ) {
        lastReadDb_ = 1e30;
        return;
    }
    // A pass being RECORDED on this very lane must show the hand, not the
    // curve - otherwise the fader fights the finger that is dragging it.
    SAutomationRecorder::Target t;
    SStdMixer *mixer = smv_.getModel();
    t.ownerPath = mixer ? strackpath::pathOf( mixer, &tk_ ) : QList<int>();
    t.target = QStringLiteral( "self:Volume" );
    if( SApplication::app().automationRecorder().isRecording( t ) ) return;

    const double db = lane->valueAt( pos );
    if( qAbs( db - lastReadDb_ ) < 0.05 ) return;    // sub-slider-step: nothing
                                                     // would move on screen
    lastReadDb_ = db;
    applyingReadValue_ = true;
    setSliderSilently( db );
    applyingReadValue_ = false;
}

// The pan twin, same rule and same reasons (proposal 49 M4).
void SSMVMixerControl::pumpReadPan( offset_t pos )
{
    if( !qPan_ ) return;
    SAutomationLane *lane = tk_.automationLane( QStringLiteral( "self:Pan" ) );
    if( !lane || !SAutomationRecorder::isReadFamily( lane->mode() ) ) {
        lastReadPan_ = 1e30;
        return;
    }
    SAutomationRecorder::Target t;
    SStdMixer *mixer = smv_.getModel();
    t.ownerPath = mixer ? strackpath::pathOf( mixer, &tk_ ) : QList<int>();
    t.target = QStringLiteral( "self:Pan" );
    if( SApplication::app().automationRecorder().isRecording( t ) ) return;

    const double p = lane->valueAt( pos );
    // One tick is 1 % of the travel: below that nothing would move on screen.
    if( qAbs( p - lastReadPan_ ) < 0.005 ) return;
    lastReadPan_ = p;
    applyingReadValue_ = true;
    setPanSliderSilently( p );
    applyingReadValue_ = false;
}
