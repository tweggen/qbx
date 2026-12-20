
#include <memory>
#include <QTreeWidget>
#include <QToolButton>
#include "app/timeline/scollapsiblesection.h"
#include "app/model/suifonts.h"
#include <stdlib.h>

#include <cassert>
#include <QComboBox>
#include <QDebug>
#include <QHash>
#include <QMetaObject>
#include <qmessagebox.h>
#include <qaction.h>
#include <QCursor>
#include <QMenu>
#include <QActionGroup>
#include <qtoolbar.h>
#include <QDockWidget>
#include <qfile.h>
#include <qfiledialog.h>
#include <QFileInfo>
#include <QStandardPaths>
#include <QStatusBar>
#include <QFrame>
#include <QLabel>
#include <QInputDialog>
#include <QTimer>
#include <QVBoxLayout>
#include <QCloseEvent>
#include <QApplication>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QUrl>
#include <QMimeData>
#include <QPushButton>
#include <QAbstractSpinBox>
#include <QMouseEvent>
#include <QScrollBar>
#include <QSet>
#include <QScrollArea>
#include <QSlider>
#include <QStackedWidget>

#include <iostream>

#include "app/shell/sapplication.h"
#include "app/shell/skeyaudition.h"
#include "app/shell/saudiorecorder.h"
#include "app/shell/srecordrange.h"
#include "app/timeline/sgridtoolbar.h"
#include "app/shell/smainwindow.h"
#include "app/shell/stransportreadout.h"
#include "app/shell/sviewtabs.h"
#include "app/shell/swindowgeometry.h"
#include "app/shell/sarmindicator.h"
#include "app/shell/ssoloindicator.h"
#include "app/model/sobject.h"
#include "app/model/sproject.h"
#include "app/model/sclipcolors.h"
#include "app/model/sappcontext.h"
#include "app/model/sexternfile.h"
#include "app/media/smediadrop.h"
#include "app/shell/sselfcontained.h"
#include "app/shell/svaultentrybrowsermenu.h"
#include "app/shell/svaultentryui.h"
#include "app/shell/svaultbrowsermenu.h"
#include "app/shell/sdrumkitui.h"
#include "app/shell/sarchivedrop.h"
#include "app/shell/svaultindex.h"
#include "app/objects/midi/smidiclipactions.h"
#include "app/model/sarmcensus.h"
#include "app/model/splacements.h"
#include "app/model/sunusedclips.h"
#include "app/persistence/spurgeunusedclipsaction.h"
#include "app/servicesui/spurgeunusedclipsdialog.h"
#include "app/servicesui/smissingsamplesdialog.h"
#include "app/shell/smissingsamples.h"
#include "app/model/ssolorules.h"
#include "app/actions/scompositeaction.h"
#include "app/actions/ssetpropertyaction.h"
#include "app/objects/track/sliveinputactions.h"
#include "app/objects/track/ssettracksoloaction.h"
#include "app/model/sobjectpath.h"
#include "app/selection/sselectionmanager.h"
#include "app/selection/sclearselectionaction.h"
#include "app/selection/ssetselectionaction.h"
#include "app/shell/ssettings.h"
#include "app/pluginui/spluginnativeeditor.h"
#include "app/servicesui/srecordingprogress.h"
#include "app/servicesui/slogview.h"
#include "app/servicesui/soptions.h"
#include "app/shell/srecordmodeseed.h"
#include "app/objects/track/srecordmode.h"
#include "app/shell/sautofadeseed.h"
#include "app/model/srangeseed.h"
#include "app/shell/sunusedrecordingsview.h"
#include "app/objects/cut/scut.h"
#include "app/objects/wave/splainwave.h"
#include "app/model/slink.h"
#include "app/model/sobjectrenderer.h"
#include "app/objects/track/strack.h"
#include "app/objects/cut/splacerecordingaction.h"
#include "app/objects/cut/ssetpitchaction.h"
#include "app/actions/sactionhistory.h"
#include <QUndoStack>
#include <QPair>
#include "tw/record/recording_session.h"
#include <QFileInfo>
#include "app/model/sprojectprops.h"
#include "app/model/sexternfilelist.h"
#include "app/model/slink.h"
#include "app/objects/cut/scut.h"
#include "app/persistence/sprojectloader.h"
#include "app/servicesui/srenderdialog.h"
#include "app/servicesui/srenderprogress.h"
#include "app/shell/ssettings.h"
#include "app/actions/sactionhistory.h"
#include <QUndoStack>

#include "app/objects/mixer/sstdmixer.h"
#include "app/timeline/sstdmixerview.h"
#include "app/eventui/seventeditordock.h"
#include "app/eventui/seventtimeaxis.h"
#include "app/eventui/spianorollview.h"
#include "app/eventui/svirtualkeyboarddock.h"
#include "app/media/smediadrop.h"
#include "app/mediabrowser/smediabrowserpanel.h"
#include "app/mixerui/smixerpane.h"
#include "app/mixerui/smixerstrip.h"
#include "tw/pages/tw_output_page.h"
#include "app/timeline/slevelmeter.h"
#include "app/timeline/ssmvmixercontrol.h"
#include "app/timeline/sclippropertiespanel.h"
#include "app/timeline/strackdetailpanel.h"
#include "app/pluginui/splugineffectstrip.h"
#include "app/timeline/ssendstrip.h"
#include "app/timeline/sfeelflowpanel.h"
#include "app/timeline/sfeelflowpuppet.h"
#include "app/objects/track/sfeelflowbounce.h"
#include "app/objects/track/sfeelflowpose.h"
#include "app/objects/track/strack.h"
#include "app/servicesui/soptionsdialog.h"
#include "app/servicesui/sprojectsettingsdialog.h"

#include "tw/playback/twspeaker.h"
#include "tw/devices/audio_input.h"

#include "app/objects/mixer/saddtrackaction.h"
#include "app/objects/mixer/sreparenttrackaction.h"
#include "app/objects/mixer/smovetrackaction.h"
#include "app/objects/mixer/sremovetrackaction.h"
#include "app/objects/cut/saddsampleaction.h"
#include "app/objects/track/ssettrackvolumeaction.h"
#include "app/objects/track/strackrndrinline.h"
#include "app/persistence/ssaveprojectaction.h"
#include "app/persistence/sloadprojectaction.h"
#include "app/actions/ssnaptogridaction.h"
#include "app/actions/sgridaction.h"
#include "app/actions/smetronomeaction.h"
#include "app/actions/scycleaction.h"
#include "app/actions/stoggleplaybackaction.h"

#include <QPixmap>
#include <QPainter>
#include <QIcon>
#include <QFont>
#include <QKeySequence>

#include "pix/recon.xpm"
#include "pix/recoff.xpm"
#include "pix/playoff.xpm"
#include "pix/playon.xpm"
#include "pix/stopoff.xpm"
#include "tw/core/twlog.h"

using namespace std;

void SMainWindow::nyi()
{
    QMessageBox::information( nullptr,
                              QGuiApplication::applicationDisplayName()
                                  + QStringLiteral( " warning" ),
                              "This feature is not yet implemented.",
                              QMessageBox::Ok );
}

void SMainWindow::destroyDocksToolbars()
{
    // Clear the extern file list when closing the project.
    if( externFileList_ ) {
        externFileList_->setProject( nullptr );
    }
    // …and the banner with it: it describes a project, and there is about to
    // be none. refreshSelfContainedBanner_ reads currentProject_, which is
    // still set at this point, so hide explicitly rather than re-deriving.
    if( selfContainedBanner_ ) selfContainedBanner_->hide();
    // Drop the detail panel's view of the (about to die) project's tracks.
    detachTrackDetail();
    detachClipProperties();
    detachEventEditor();
    detachMixerPane();
    detachTransportReadout();
}

void SMainWindow::attachTrackDetail()
{
    if( !trackDetailPanel_ ) return;

    // THE DOCK FOLLOWS THE ACTIVE TAB'S ROOT (QBX-231), as the mixer pane
    // does (D12 below). It followed the MASTER mixer's selection only, so a
    // track selected in an arrangement tab -- an asset opened in its own
    // arranger -- never reached it, and the dock went on showing a master
    // track while the user worked on another.
    QObject::disconnect( trackDetailRootConn_ );
    trackDetailRootConn_ = QMetaObject::Connection();
    SObject *root = nullptr;
    if( SViewTabs *tabs = viewTabs() ) {
        trackDetailRootConn_ = connect( tabs, &SViewTabs::activeRootChanged,
                                        trackDetailPanel_, [this]( SObject *r ) {
                                            followTrackDetailRoot_( r );
                                        } );
        root = tabs->activeRoot();
    }
    // The same fallback attachMixerPane() needs, for the same reason: the tabs
    // have no active root until an editor is installed.
    if( !root )
        if( SProject *proj = SApplication::app().getCurrentProject() )
            // The dock FOLLOWS the active tab (the connect above); this is
            // only the pre-install moment, when the master is the root the
            // tabs are about to name. attachMixerPane() states the ordering.
            // check_root_resolution: master -- the pre-install fallback, before any tab names a root
            root = proj->masterRoot();
    followTrackDetailRoot_( root );
}

void SMainWindow::followTrackDetailRoot_( SObject *root )
{
    if( !trackDetailPanel_ ) return;
    // One mixer at a time: drop whatever we were following first.
    QObject::disconnect( trackDetailConn_ );
    trackDetailConn_ = QMetaObject::Connection();

    SStdMixer *mixer = qobject_cast<SStdMixer*>( root );
    if( !mixer ) {
        trackDetailPanel_->setTrack( nullptr );
        return;
    }

    trackDetailConn_ = connect( mixer, &SStdMixer::selectedTrackChanged,
                                trackDetailPanel_, &STrackDetailPanel::setTrack );
    trackDetailPanel_->setTrack( mixer->getSelectedTrack() );
}

QString SMainWindow::describeTrackDetailDock()
{
    if( !trackDetailPanel_ ) return QString();
    // ATTACH ONCE, NEVER AGAIN. A scripted run never goes through the attach
    // sites (the project is adopted by SApplication, not openProjectFile()),
    // so the first call is where the dock starts following. Every later call
    // reads what the signals put there: re-attaching here would re-read the
    // selection and hide a dock that had stopped following.
    if( !trackDetailRootConn_ ) {
        ensureArranger_();
        attachTrackDetail();
    }
    STrack *t = trackDetailPanel_->track();
    SProject *proj = SApplication::app().getCurrentProject();
    QString d = QStringLiteral( "track=%1|path=%2" )
        .arg( t ? t->getSName() : QString(),
              t ? splacements::specOf( proj, t ) : QString() );
    const SPluginEffectStrip *strip =
        trackDetailPanel_->findChild<SPluginEffectStrip *>();
    const int rows = strip ? strip->slotRowCount() : -1;
    d += QStringLiteral( "|rows=%1" ).arg( rows );
    if( rows > 0 ) d += QStringLiteral( "|slot0=" ) + strip->describeSlot( 0 );
    // The METER'S OWN audibility decision, not a second copy of the rule:
    // STrackDetailPanel::meterAudible() is what onMeterTick calls. The meter
    // only runs while live and visible, so this field is the only way a
    // headless gate can see the decision at all. QBX-233.
    //
    // APPENDED LAST, deliberately. assert-track-detail-dock matches
    // SUBSTRINGS, and arrangement_track_inserts.qxa asserts
    // "|path=Drums:0|rows=1|" -- inserting a field between two existing ones
    // breaks every assertion that spans the seam, so a new field goes on the
    // END where it cannot.
    d += QStringLiteral( "|audible=%1" )
             .arg( trackDetailPanel_->meterAudible() ? 1 : 0 );
    return d;
}

// PROPOSAL 48 D12 -- THE PANE FOLLOWS THE ACTIVE TAB'S ROOT, so what it shows
// and what `stimeline::submitActive` stamps on the action are the same
// arrangement. A pane that showed the master while the user worked in a
// second tab would broadcast over the wrong selection and resolve its paths
// against the wrong tree; this repository has already shipped that bug once
// (`SClearSelectionAction` honours `pathRoot_` and the convenience helper did
// not set one, so Ctrl+Shift+A cleared the master's selection from any tab).
namespace {

// THE CLIP BODY COLOUR OF ONE TRACK, from the very function the painter uses
// (app/model/sclipcolors.h). THREE callers need it and hardcoding it -- which
// is what QColor(160,160,160) was -- is exactly the drift proposal 41 M7 fixed
// for the tag chip by giving paint and hit-test one geometry function:
// EVERY PIXEL GATE READS A LOGICAL IMAGE (QBX-125). The classifiers below scan
// bands computed from LOGICAL widget geometry -- `canvas->laneTop( row )`,
// `laneHeight( row )` -- so the image they index has to be in logical units too.
//
// `QWidget::grab()` is not. It honours the widget's devicePixelRatio, so on a
// Retina Mac a 460 px wide canvas grabs to a 920 px image while `laneTop()` goes
// on answering in logical units. Every scan band then lands at half its intended
// y, i.e. on a DIFFERENT LANE than the one the verb named, and the gate reports
// with confidence about pixels it never looked at. Measured before the fix, on
// `feel_flow_heatmap`: the classifier scanned `scanTop=96 scanH=19` of a `w=920`
// image while the renderer had just been handed `rect=460x98`.
//
// Rendering into a QImage we construct AT dpr 1 fixes it WITHOUT RESAMPLING, and
// that matters more here than anywhere else in the app: these gates assert EXACT
// colour identity -- membership in `STrackRendererInline::feelFlowPalette()`, the
// clip body's own rgb, the playhead's -- and scaling a 2x grab down would
// interpolate those colours into values that are in no palette at all. The
// painter simply draws at 1x instead.
//
// It also makes a pixel gate mean the same thing on every display, which is the
// argument inv. 53 already makes for layout rects.
// RESIZING AN UNMAPPED WINDOW DOES NOT RESIZE ITS CHILDREN (QBX-128).
//
// Under `--test-case` the main window is never mapped, so `resize()` updates ITS
// geometry at once while the layout that would pass the new size down never
// runs: the QResizeEvent that drives it is deferred to the eventual show
// (`WA_PendingResizeEvent`), and a layout that was never told it is dirty has
// nothing to do when asked. The canvas therefore keeps whatever size it had, and
// a verb that resizes and then measures is measuring the OLD one.
//
// MEASURED on `take_lane_domain` (canvas 150x89, case asked for 900x600), each
// step applied in turn to the same run:
//
//   after resize()                       canvas 150x89
//   after activate()                     canvas 150x89
//   after invalidate() + activate()      canvas 150x89
//   after draining QEvent::LayoutRequest canvas 150x89
//   after WA_DontShowOnScreen + show()   canvas 460x604
//   after hide() + clearing the attr     canvas 460x604
//
// So only the last one does anything, and the settled geometry SURVIVES going
// back to hidden -- which is what makes this restorable rather than a permanent
// change to the window's state. `invalidate()` is listed because it is the
// obvious fix and it does NOT work: activate() still has no mapped widget to lay
// out against.
//
// WA_DontShowOnScreen is what keeps show() honest: AppKit never maps the window,
// so nothing appears on the developer's desktop mid-suite and the full-screen
// Space hazard of QBX-117 cannot arise. The window is put back exactly as it was
// found, and a window that was ALREADY visible (an ordinary run) is left alone
// entirely -- there the layout reconciles by itself.
//
// Same Qt behaviour as QBX-119, where a never-mapped QDialog lost its resize to
// the next layout pass. The general rule, for any verb: under `--test-case`
// nothing is mapped, so resize-then-measure measures the old size.
static void sResizeAndSettle( QWidget *win, QWidget *view, int winW, int winH )
{
    if( !win ) return;
    win->resize( winW, winH );

    const bool wasHidden = win->isHidden();
    if( wasHidden ) {
        win->setAttribute( Qt::WA_DontShowOnScreen, true );
        win->show();
    }
    // Three passes for the same reason sSettleLayout() takes three: a nested
    // layout settles one level per pass, and this canvas sits inside a scroll
    // area inside the arranger.
    for( int pass = 0; pass < 3; ++pass ) {
        if( QLayout *l = win->layout() ) l->activate();
        if( view ) if( QLayout *l = view->layout() ) l->activate();
        QCoreApplication::sendPostedEvents( nullptr, QEvent::LayoutRequest );
        QCoreApplication::sendPostedEvents();
    }
    if( wasHidden ) {
        win->hide();
        win->setAttribute( Qt::WA_DontShowOnScreen, false );
    }
}

static QImage sGrabLogical( QWidget *w )
{
    if( !w || w->width() < 1 || w->height() < 1 ) return QImage();
    QImage img( w->size(), QImage::Format_ARGB32 );
    img.setDevicePixelRatio( 1.0 );
    img.fill( Qt::transparent );
    w->render( &img );
    return img;
}

// `assert-take-lane` and `assert-lane-overlay` classify grabbed PIXELS with
// it, and since proposal 48 M4 `describeMixerPane` compares the MIXER STRIP's
// header against it (AC4.3). That third caller is what turns "both mounts use
// sclipcolors" from an intention into an assertion.
//
// The UNSELECTED variant: neither pixel verb knows which clip it is about to
// meet, and a selected clip's brighter body is measured through
// assert-lane-overlay's luminance bands rather than by exact identity.
QColor sClipBodyOf( STrack *track )
{
    SProject *proj = SAppContext::get().getCurrentProject();
    // THE ROOT THAT HOLDS THIS TRACK (QBX-246). The colour index is the lane's
    // position WITHIN ITS ROOT, so a track in an arrangement has to be indexed
    // against that arrangement: against the master it is not found at all, and
    // indexForLane's miss is index 0 -- so every arrangement track was painted
    // the first lane's colour, and two neighbours became indistinguishable.
    SObject *root = splacements::rootHolding( proj, track );
    const int idx = ( root && track )
        ? sclipcolors::indexForLane( *root, *track ) : 0;
    return sclipcolors::body( idx, false, track && track->isMuted() );
}

// The CUT MARK the same track's take column rules its comp boundaries with
// (plan 53 §4.4 / QBX-157). The unselected variant, for exactly the reason
// sClipBodyOf() takes it: this verb does not know which clip it is about to
// meet, and the mark is resolved in the SAME state as the body it is drawn on
// (sclipcolors::cutMark's own note), so the pair has to be asked for the same
// way or the classifier would be looking for a colour nothing painted.
QColor sClipCutMarkOf( STrack *track )
{
    SProject *proj = SAppContext::get().getCurrentProject();
    // sClipBodyOf()'s root, for the reason stated there -- and it must be
    // resolved the SAME way, because the mark is drawn on the body and the
    // classifier looks for the pair.
    SObject *root = splacements::rootHolding( proj, track );
    const int idx = ( root && track )
        ? sclipcolors::indexForLane( *root, *track ) : 0;
    return sclipcolors::cutMark( idx, false, track && track->isMuted() );
}

}  // namespace

// --- the mixer pane's TEST SEAMS (proposal 48 M1) -------------------------
// The verbs are in `app/testkit`, which may not include `app/mixerui`; the
// measurement therefore lives here, as `describeTrackDetailLayout` and
// `describeSendStrip` already do.

// EVERY SEAM BELOW BUILDS ITS OWN PANE, and that is forced rather than
// chosen. A `--test-case` run NEVER BINDS ITS PROJECT INTO THE WINDOW:
// `SActionRunner` builds it straight on `SApplication`, and `main.cpp` calls
// `adoptCurrentProject()` only when `!testMode` (its own comment says so).
// So `mixerPane_` is empty for the whole of a scripted run, and a seam that
// read it would measure nothing and report `strips=0` forever. This is the
// same reason `describeTrackDetailLayout` and `describeSendStrip` construct
// an `STrackDetailPanel` of their own instead of reading the live dock.
//
// CONSEQUENCE TO KNOW RATHER THAN REDISCOVER: a gesture and the assertion
// after it run against DIFFERENT pane instances, so what is gated is the VERB
// PATH -- the button's own signal reaching the model -- and never the
// persistence of widget state across the two. `send_strip_ui` has the
// identical limitation and it is the honest one: the model is the thing both
// mounts must agree about.
// THE TEST PANE IS PERSISTENT SINCE M3, and that changes what the seams can
// gate. M1 built a FRESH pane per call, because a `--test-case` run never
// binds its project into the window (inv. 62) and the live `mixerPane_` is
// therefore empty — but a pane that is destroyed before the next verb runs
// cannot hold a METER READING, cannot accumulate a tick counter, and made
// every per-pane view state (the narrow flag) unassertable. M3 needs all
// three, so the seams now keep ONE pane per arrangement for the run.
//
// It is SHOWN with `WA_DontShowOnScreen`, which is what `sSettleLayout`
// already does and what makes its layout run at all; without it a widget
// never receives a resize event and a QScrollArea never lays out.
SMixerPane *SMainWindow::buildScratchMixerPane( const QString &arrangement ) const
{
    SProject *proj = SApplication::app().getCurrentProject();
    if( !proj ) return nullptr;
    // An EMPTY name is the master, exactly as `SAction::pathRoot()` reads it --
    // which is precisely what rootNamed() answers, so the branch was its own
    // first line written out (QBX-246).
    SObject *root = splacements::rootNamed( proj, arrangement );
    if( !root ) return nullptr;

    SMixerPane *&slot = testPanes_[ arrangement ];
    if( !slot ) {
        slot = new SMixerPane( nullptr );
        slot->setAttribute( Qt::WA_DontShowOnScreen, true );
        slot->resize( 640, 260 );
        slot->show();
    }
    // Re-root every time: a second `load-project` in one script gives the
    // project a new root mixer, and a pane still holding the old one would
    // answer from the PREVIOUS load (the shape inv. 60 records for the
    // arranger).
    slot->setRoot( root, arrangement );
    // RE-APPLY THE SECTION MASK, and separately from the rebuild. Until M3
    // `rebuildStrips()` re-read `SOpt::MixerSections` and every seam call
    // rebuilt, so the mask arrived by accident; once `setRoot` became
    // idempotent a `set-option` stopped reaching the strips at all
    // (`mixer_sections` caught it immediately). Applying it is cheap and
    // destroys nothing, which is the difference that matters -- the mask is a
    // per-strip VISIBILITY change, never a structure change.
    slot->applyStoredSections();
    // NOTE: the per-strip state that is neither structure nor the mask (the
    // pan control's enabled state) is deliberately NOT re-applied here. It was,
    // and the M4 sabotage pass showed the call to be DEAD: `SMixerPane` now
    // connects `SProject::channelsChanged` to `refreshStripState()`, which
    // covers the cached pane too. The two differ from the section mask in the
    // one way that matters — `SOpt::MixerSections` emits no signal, so
    // `applyStoredSections()` above has no production route and must stay.
    //
    // The master strip's SIDE (QBX-136, mixerui inv. 17) is the opposite case
    // and is deliberately NOT re-applied here: the pane follows
    // `SSettings::changed` itself, and re-applying it in the seam would make
    // `mixer_master_side`'s live switch pass on a pane that never listens.
    return slot;
}

QString SMainWindow::describeMixerPane( const QString &arrangement ) const
{
    SMixerPane *pane = buildScratchMixerPane( arrangement );
    if( !pane ) return QString();
    // AC4.3, APPENDED HERE rather than computed in the pane, because the
    // comparison is the point: `sClipBodyOf()` is the classifier the
    // ARRANGER's own pixel gates use, and `app/mixerui` cannot reach it. A
    // strip that grew its own palette, or resolved the auto index against the
    // wrong root, or forgot the muted variant, reports a mismatch here and
    // nowhere else -- no audio and no geometry assertion can see a colour.
    //
    // `colors=` is the number of DISTINCT header colours, which is what makes
    // "auto index is the lane's position in the walk" bite: a strip that
    // handed every lane anchor 0 would still match the arranger only if the
    // arranger were equally broken, and would collapse this count to 1.
    int mismatch = 0;
    QSet<QString> distinct;
    for( int i = 0; i <= pane->stripCount(); ++i ) {
        SMixerStrip *st = pane->stripAt( i );
        if( !st || !st->track() ) continue;
        distinct.insert( st->headerColor().name() );
        if( st->headerColor() != sClipBodyOf( st->track() ) ) ++mismatch;
    }
    return pane->describe()
           + QStringLiteral( "|colorMismatch=%1|colors=%2" )
                 .arg( mismatch ).arg( distinct.size() );
}

QString SMainWindow::describeMixerStrip( const QString &trackName,
                                        const QString &arrangement ) const
{
    SMixerPane *pane = buildScratchMixerPane( arrangement );
    if( !pane ) return QString();
    SMixerStrip *strip = pane->stripForTrackNamed( trackName );
    return strip ? strip->describe() : QString();
}

// ONE METER TICK over the test pane. It REQUESTS the pages first, exactly as
// `assert-meter` does: `twLevelProbe` only READS frozen pages (getPageIfExists)
// and never freezes, so without this a strip meter reads a miss on a project
// nothing has rendered — and a case would be asserting the miss path by
// accident. Requesting is the same call the arranger's own meter gate makes.
int SMainWindow::mixerMeterTick( const QString &arrangement, offset_t position,
                                 qint64 nowMs, bool live, bool requestPages,
                                 const QString &hidden )
{
    SMixerPane *pane = buildScratchMixerPane( arrangement );
    if( !pane ) return -1;

    // AC3.5's mechanism. An EMPTY string leaves the pane as it is, so a case
    // that never mentions the dock never touches it.
    if( hidden == QLatin1String( "true" ) )       pane->hide();
    else if( hidden == QLatin1String( "false" ) ) pane->show();

    SProject *proj = SApplication::app().getCurrentProject();
    if( requestPages && proj ) {
        const length_t CAP = twOutputPage::FRAME_CAPACITY;
        const offset_t pageStart = ( position / CAP ) * CAP;
        for( int i = 0; i <= pane->stripCount(); ++i ) {
            SMixerStrip *st = pane->stripAt( i );
            if( !st || !st->track() ) continue;
            if( auto tap = st->track()->getRootComponent() )
                tap->requestPage( pageStart, nullptr, 0, CAP,
                                  proj->getSRate(), nullptr );
        }
    }
    return pane->onMeterTick( position, nowMs, live );
}

bool SMainWindow::mixerStripSet( const QString &trackName, const QString &control,
                                 const QString &gesture, double value,
                                 const QString &arrangement )
{
    SMixerPane *pane = buildScratchMixerPane( arrangement );
    if( !pane ) return false;
    SMixerStrip *strip = pane->stripForTrackNamed( trackName );
    if( !strip ) return false;
    return strip->driveValue( control, gesture, value );
}

bool SMainWindow::mixerStripToggle( const QString &trackName,
                                    const QString &control, bool on,
                                    const QString &arrangement )
{
    SMixerPane *pane = buildScratchMixerPane( arrangement );
    if( !pane ) return false;
    SMixerStrip *strip = pane->stripForTrackNamed( trackName );
    if( !strip ) return false;
    // The button's own click submits the real action, which reaches the MODEL
    // -- so the next assertion, on a fresh pane, sees it.
    return strip->driveControl( control, on );
}

// AC4.2's seam. There is no testkit verb for a CONTEXT MENU anywhere in this
// repository (proposal 41 M2, 45 and 21 L5 each record the same gap), so what
// is gated is the command each item invokes -- `SMixerStrip::runMenuCommand`,
// which is literally what the item's own lambda calls. The menu's LABELS, its
// enabled states and the popup itself stay hand-verified.
bool SMainWindow::mixerStripMenu( const QString &trackName,
                                  const QString &command,
                                  const QString &arrangement )
{
    SMixerPane *pane = buildScratchMixerPane( arrangement );
    if( !pane ) return false;
    SMixerStrip *strip = pane->stripForTrackNamed( trackName );
    if( !strip ) return false;
    return strip->runMenuCommand( command );
}

void SMainWindow::attachMixerPane()
{
    QObject::disconnect( mixerRootConn_ );
    mixerRootConn_ = QMetaObject::Connection();
    if( !mixerPane_ ) return;
    SObject *root = nullptr;
    if( SViewTabs *tabs = viewTabs() ) {
        mixerRootConn_ = connect( tabs, &SViewTabs::activeRootChanged,
                                  mixerPane_, [this]( SObject *r ) {
                                      // The NAME travels with the root: it is
                                      // what every action the pane submits is
                                      // stamped with (D12).
                                      SProject *p = SApplication::app().getCurrentProject();
                                      mixerPane_->setRoot(
                                          r, p ? p->arrangementNameOf( r ) : QString() );
                                  } );
        root = tabs->activeRoot();
    }
    // THE FALLBACK IS NOT BELT-AND-BRACES. The tabs exist from the
    // constructor but have no ACTIVE ROOT until an editor is installed, and
    // `attachMixerPane()` is called right after `installMasterEditor_()` on a
    // path where that ordering is not guaranteed to have published one yet --
    // so following the tabs alone left the pane empty for the whole session
    // (measured: `strips=0` on a project with three tracks). The master root
    // is the same arrangement the tabs would name.
    if( !root )
        if( SProject *proj = SApplication::app().getCurrentProject() )
            // check_root_resolution: master -- the fallback the paragraph above measures: before an editor is installed the tabs name no root
            root = splacements::rootContainer( proj );
    mixerPane_->setRoot( root );
}

void SMainWindow::detachMixerPane()
{
    QObject::disconnect( mixerRootConn_ );
    mixerRootConn_ = QMetaObject::Connection();
    if( mixerPane_ ) mixerPane_->detachProject();
}

void SMainWindow::detachTrackDetail()
{
    QObject::disconnect( trackDetailConn_ );
    trackDetailConn_ = QMetaObject::Connection();
    QObject::disconnect( trackDetailRootConn_ );
    trackDetailRootConn_ = QMetaObject::Connection();
    // Release the STrack pointer (and its plugin strip) BEFORE the project is
    // deleted — the panel holds a raw pointer into the project's object graph.
    if( trackDetailPanel_ ) trackDetailPanel_->setTrack( nullptr );
}

void SMainWindow::attachClipProperties()
{
    if( !clipPropsPanel_ ) return;

    QObject::disconnect( clipPropsConn_ );

    if( !currentProject_ ) {
        clipPropsPanel_->refresh();     // resolves to "no clip selected"
        return;
    }

    // The panel follows the SELECTION, but selection changes are themselves
    // actions, so they already end in notifyArrangementChanged() — the same
    // signal the arranger repaints on. Piggy-backing on it means no new signal
    // and no polling, and it picks up edge drags, undo and .qxa scripts too.
    clipPropsConn_ = connect( currentProject_, &SProject::arrangementChanged,
                              clipPropsPanel_,
                              &SClipPropertiesPanel::refresh );
    clipPropsPanel_->refresh();
}

void SMainWindow::detachClipProperties()
{
    QObject::disconnect( clipPropsConn_ );
    clipPropsConn_ = QMetaObject::Connection();
    // Drop every SLink/SCut the panel resolved BEFORE the project dies. The
    // panel caches no pointers between refreshes, so an empty refresh is all
    // that is needed — but it must happen while the graph is still alive.
    if( clipPropsPanel_ ) clipPropsPanel_->refresh();
}

// Same lifecycle as the clip properties dock, and for the same reason: the
// event editor follows the SELECTION, and selection changes are actions, so
// they already end in notifyArrangementChanged(). No new signal, no polling,
// and undo / .qxa scripts are picked up for free (timeline invariant 8).
void SMainWindow::attachEventEditor()
{
    if( !eventEditor_ ) return;

    QObject::disconnect( eventEditorConn_ );

    if( !currentProject_ ) {
        eventEditor_->refresh();      // resolves to "no event clip selected"
        return;
    }
    if( SEventTimeAxis *axis = eventEditor_->timeAxis() )
        axis->setSampleRate( currentProject_->getSRate() );

    eventEditorConn_ = connect( currentProject_, &SProject::arrangementChanged,
                                eventEditor_, &SEventEditorDock::refresh );
    eventEditor_->refresh();
}

void SMainWindow::attachTransportReadout()
{
    if( viewTabs_ && !readoutTabsConn_ )
        readoutTabsConn_ = connect( viewTabs_, &SViewTabs::activeRootChanged,
                                    this, [this]( SObject * ) {
                                        retargetTransportReadout(); } );
    retargetTransportReadout();
}

void SMainWindow::detachTransportReadout()
{
    QObject::disconnect( readoutPropConn_ );
    QObject::disconnect( readoutArrConn_ );
    QObject::disconnect( readoutRateConn_ );
    QObject::disconnect( readoutRangeConn_ );
    readoutPropConn_ = readoutArrConn_ = readoutRateConn_ = readoutRangeConn_
        = QMetaObject::Connection();
    readoutProject_ = nullptr;
    readoutArranger_ = nullptr;
    refreshTransportReadout();
}

void SMainWindow::retargetTransportReadout()
{
    // Re-points the readout's SIGNALS at the current project and the ACTIVE
    // arranger, and refreshes only when one of them changed. Everything else
    // reaches the labels through those signals, which is what makes a
    // describe of the labels a test of the wiring and not of a refresh.
    bool changed = false;

    SProject *project = SApplication::app().getCurrentProject();
    if( project != readoutProject_ ) {
        QObject::disconnect( readoutPropConn_ );
        QObject::disconnect( readoutArrConn_ );
        QObject::disconnect( readoutRateConn_ );
        readoutPropConn_ = readoutArrConn_ = readoutRateConn_
            = QMetaObject::Connection();
        readoutProject_ = project;
        if( project ) {
            // The ruler mode is a property, and every write of the tempo map
            // announces itself as bpmTempoChanged. NOT arrangementChanged:
            // that fires after EVERY applied action, which is a refresh per
            // edit for nothing - and it would hide a missing locator or range
            // connection from every scripted case, since each verb ends in it.
            readoutPropConn_ = connect( project, &SProject::propertyChanged, this,
                                        [this]( const QString &, const QVariant & ) {
                                            refreshTransportReadout(); } );
            readoutArrConn_ = connect( project, &SProject::bpmTempoChanged, this,
                                       [this]( double ) { refreshTransportReadout(); } );
            readoutRateConn_ = connect( project, &SProject::sampleRateChanged, this,
                                        [this]( int ) { refreshTransportReadout(); } );
        }
        changed = true;
    }

    // The ACTIVE arranger's range: each arranger view holds its own, and the
    // one on screen may be a default it made up and never stored, so the
    // project's range properties are not the answer (QBX-215).
    SStdMixerView *v = viewTabs_
        ? dynamic_cast<SStdMixerView *>( viewTabs_->activeEditor() ) : nullptr;
    SMVActualView *content = v ? v->contentView() : nullptr;
    if( content != readoutArranger_ ) {
        QObject::disconnect( readoutRangeConn_ );
        readoutRangeConn_ = QMetaObject::Connection();
        readoutArranger_ = content;
        if( content )
            readoutRangeConn_ = connect( content, &SMVActualView::rangeChanged,
                                         this, &SMainWindow::refreshTransportReadout );
        changed = true;
    }

    if( changed ) refreshTransportReadout();
}

void SMainWindow::refreshTransportReadout()
{
    if( !transportReadout_ ) return;
    // The APPLICATION's project, not currentProject_: a scripted run sets the
    // project on SApplication directly and never through this window, and
    // the readout must show the project the engine plays either way.
    SProject *project = SApplication::app().getCurrentProject();
    if( !project ) {
        transportReadout_->setState( 0, false, 0, 0, twTempoMap(), 48000, true );
        transportReadout_->setRangeRole( QString() );
        return;
    }
    SMVActualView *c = readoutArranger_;
    const bool bars = project->prop( SProjectProps::RulerMode,
                                     QStringLiteral( "bars" ) ).toString()
                      != QLatin1String( "time" );
    // The DRAWN playhead (proposal 60 M11, shell inv. 6): where the material
    // is heard, the same position the arranger's cursor and the meters use.
    transportReadout_->setState(
        SApplication::app().drawnPlayheadPos(),
        c && c->hasRange(), c ? c->getRangeStart() : 0,
        c ? c->getRangeEnd() : 0,
        project->tempoMap(), project->getSRate(), bars );
    // What the range MEANS to the next take (QBX-174), from the PROPERTIES and
    // through the recorders' own function -- not from the arranger's range
    // above, which may be a default no recorder can see.
    transportReadout_->setRangeRole(
        srecrange::label( srecrange::resolve( project ) ) );
}

QString SMainWindow::latencyText_( double roundTripMs )
{
    return QStringLiteral( "\u21ba %1 ms" ).arg( QString::number( roundTripMs, 'f', 1 ) );
}

void SMainWindow::showLatencyReading( double roundTripMs, const QString &report )
{
    if( !qLatencyLabel_ ) return;
    // The report this reading belongs to: the refresh pushes again only when
    // the report CHANGES, so a seam's reading stays until a real one differs.
    lastLatencyText_ = report;
    qLatencyLabel_->setText( latencyText_( roundTripMs ) );
    // Proposal 60 M10 (D3): the live lane IS plugin-delay-compensated, by
    // delaying the backing, unless constrain is on -- and this number is the
    // DEVICES' round trip, which neither setting changes. The tooltip says
    // which way the plugins' latency is being paid right now.
    const bool constrained = SSettings::instance()
        .value( SOpt::ConstrainDelayCompensation,
                SOpt::def( SOpt::ConstrainDelayCompensation ) ).toBool();
    qLatencyLabel_->setToolTip(
        QStringLiteral( "%1\n%2" )
            .arg( report )
            .arg( constrained
                      ? QStringLiteral( "Delay compensation is CONSTRAINED: the "
                                        "backing is not delayed, so a track "
                                        "monitored through plugins that report "
                                        "latency is heard late by it." )
                      : QStringLiteral( "Plugin delay compensation is on: a track "
                                        "monitored through plugins that report "
                                        "latency is heard with the backing, which "
                                        "is delayed by that latency." ) ) );
}

QString SMainWindow::describeTransportRow()
{
    if( !qTBTransport_ ) return QString();
    QStringList fields;
    for( QAction *a : qTBTransport_->actions() ) {
        QWidget *w = qTBTransport_->widgetForAction( a );
        // The play/stop/record buttons are icon-sized tool buttons.
        if( !w || qobject_cast<QToolButton *>( w ) ) continue;
        bool pinned = false;
        if( w == transportReadout_ ) {
            pinned = transportReadout_->widthPinned();
        } else {
            // The WIDGET's own constraints (the posPinned discipline): a fixed
            // width, or a reserved minimum its own hint fits.
            const int lo = w->minimumWidth(), hi = w->maximumWidth();
            pinned = lo > 0 && ( lo == hi || w->sizeHint().width() <= lo );
        }
        fields << QStringLiteral( "%1=%2" ).arg( w->objectName() ).arg( pinned ? 1 : 0 );
    }
    return fields.join( QLatin1Char( '|' ) )
        + QStringLiteral( "|latency=%1" )
              .arg( qLatencyLabel_ ? qLatencyLabel_->text() : QStringLiteral( "-" ) );
}

bool SMainWindow::transportReadoutFrames( offset_t &pos ) const
{
    if( !transportReadout_ ) return false;
    pos = transportReadout_->positionFrames();
    return true;
}

QString SMainWindow::describeTransportReadout()
{
    if( !transportReadout_ ) return QString();
    // Retarget only - NO forced refresh. A scripted run never goes through
    // the attach sites, so this is where its readout first finds the project
    // and the arranger; after that, what the labels say is what the signals
    // put there.
    ensureArranger_();
    retargetTransportReadout();
    return transportReadout_->describe();
}

bool SMainWindow::dragRange( offset_t from, offset_t to, int phase )
{
    SStdMixerView *v = ensureArranger_();
    retargetTransportReadout();
    return v && v->dragRange( from, to, phase );
}

void SMainWindow::detachEventEditor()
{
    QObject::disconnect( eventEditorConn_ );
    eventEditorConn_ = QMetaObject::Connection();
    // Drop every SLink the dock resolved BEFORE the project dies. It caches no
    // pointers between refreshes, so an empty refresh is the whole cleanup -
    // but it has to happen while the graph is still alive.
    if( eventEditor_ ) eventEditor_->refresh();
}

// The arranger's zoom/scroll -> the editor's axis. Wired here because the shell
// is the ONLY module that sees both app/timeline and app/eventui: the editor
// must not depend on the 4000-line arranger just to share a time axis.
void SMainWindow::linkEventEditorAxis()
{
    if( !eventEditor_ ) return;
    SEventTimeAxis *axis = eventEditor_->timeAxis();
    SStdMixerView *v = ensureArranger_();
    if( !axis || !v ) return;

    SMVActualView *content = v->contentView();
    if( !content ) return;

    // Already following THIS arranger: nothing to (re)seed. Every test seam
    // calls this before driving the editor, and a re-seed there would throw
    // away a scroll the editor made on its own (its scroll bar, an
    // auto-scrolling drag, a Shift+wheel pan) - which the app never does,
    // since in production only a NEW arranger reaches this line (QBX-216).
    if( axisLinkedTo_ == content && axisZoomConn_ && axisScrollConn_ ) return;
    axisLinkedTo_ = content;

    QObject::disconnect( axisZoomConn_ );
    QObject::disconnect( axisScrollConn_ );

    // Seed once, then follow. Both signals matter: a zoom without a scroll and
    // a scroll without a zoom each move the mapping on their own.
    axis->setSecondWidth( content->getSecondWidth() );
    axis->setLeftPixels( (int) content->getUpperLeftX() );

    axisZoomConn_ = connect( content, &SMVActualView::secondWidthChanged, axis,
             [axis, content]( double w ) {
                 if( !axis->linked() ) return;
                 axis->setSecondWidth( w );
                 axis->setLeftPixels( (int) content->getUpperLeftX() );
             } );
    axisScrollConn_ = connect( content, &SMVActualView::leftOffsetChanged, axis,
             [axis, content]( offset_t ) {
                 if( !axis->linked() ) return;
                 axis->setLeftPixels( (int) content->getUpperLeftX() );
             } );
}

void SMainWindow::showClipProperties()
{
    if( !qDockClipProps_ ) return;

    // Round-trip the binding: if it is already up AND focused, F2 closes it.
    // "Focused" rather than merely visible, so F2 from the arranger always
    // brings the panel forward instead of hiding a panel the user is watching.
    if( qDockClipProps_->isVisible() && clipPropsPanel_
        && clipPropsPanel_->isAncestorOf( QApplication::focusWidget() ) ) {
        qDockClipProps_->hide();
        return;
    }

    qDockClipProps_->show();
    qDockClipProps_->raise();       // pulls it out of a tab group
    if( clipPropsPanel_ ) {
        clipPropsPanel_->refresh();
        clipPropsPanel_->focusFirstField();
    }
}

void SMainWindow::showEventEditor( const QString &clipPath )
{
    if( !qDockEventEditor_ || !eventEditor_ ) return;

    qDockEventEditor_->show();
    qDockEventEditor_->raise();       // pulls it out of a tab group

    // Actively re-resolve rather than trust the reactive arrangementChanged
    // connection alone: it is only wired by attachEventEditor(), which a
    // headless test run never calls (SActionRunner sets the project straight
    // on SApplication), and even in the interactive app "open the dock" must
    // show what is ALREADY selected, not wait for the NEXT selection change.
    // `clipPath` is ROOT-QUALIFIED (QBX-244); bindClip parses the qualifier.
    if( !clipPath.isEmpty() )
        eventEditor_->bindClip( clipPath );
    else
        eventEditor_->refresh();

    if( eventEditor_->view() ) eventEditor_->view()->setFocus( Qt::OtherFocusReason );
}

void SMainWindow::createDocksToolbars()
{
    // Populate the extern file list with the current project's files and assets.
    if( externFileList_ && currentProject_ ) {
        externFileList_->setProject( currentProject_ );
    }
    // The banner is a function of WHICH files the project holds and WHERE the
    // project file is, so it follows both. Dropping a sample from a shared
    // library onto a lane makes a self-contained project stop being one, and
    // the banner has to say so at that moment rather than at the next open.
    if( currentProject_ ) {
        connect( currentProject_, &SProject::externFileAdded,
                 this, &SMainWindow::refreshSelfContainedBanner_ );
        connect( currentProject_, &SProject::externFileRemoved,
                 this, &SMainWindow::refreshSelfContainedBanner_ );
    }
    refreshSelfContainedBanner_();
}

bool SMainWindow::saveToPath( const QString &path )
{
    if( !currentProject_ ) return false;

    // Same action the round-trip test and any future script would use.
    SSaveProjectAction action( path );
    SApplyResult r = action.apply( currentProject_ );
    if( !r.applied ) {
        QMessageBox::warning( this, QGuiApplication::applicationDisplayName(),
                              QString( "Could not write project file:\n%1" )
                                  .arg( path ),
                              QMessageBox::Ok );
        return false;
    }

    currentFilePath_ = path;
    SSettings::instance().setLastDir( "project",
                                      QFileInfo( path ).absolutePath() );
    SSettings::instance().addRecentProject( path );
    updateRecentMenu();

    // THE FIX FOR "Ctrl+S then Ctrl+W still prompts unsaved changes": nothing
    // in this codebase ever called QUndoStack::setClean() before. Saving
    // wrote the file but never told the stack the file now MATCHES it, so
    // hasUnsavedChanges() (== !stack->isClean()) stayed true forever after the
    // very first edit, however many times the project was saved. Marking
    // clean HERE — at the point a write just succeeded — is what makes undo
    // walk back OUT of "unsaved" for free: QUndoStack already tracks a clean
    // INDEX, not a hand-rolled bool, so undoing to this exact point re-cleans
    // the stack and redoing past it re-dirties it, with no extra bookkeeping.
    if( SActionHistory *hist = SApplication::app().actionHistory() )
        if( QUndoStack *stack = hist->undoStack() )
            stack->setClean();

    updateWindowTitle();
    // Save As moves the ANCHOR every external reference is measured against, so
    // a project that was self-contained can stop being one (saved elsewhere) or
    // become one (saved beside its samples) without a single file changing.
    refreshSelfContainedBanner_();
    // ...and it moves <project>/media/, which the file list's media rows are
    // read from (QBX-377). The save is applied here directly, not submitted,
    // so no arrangementChanged says so.
    if( externFileList_ ) externFileList_->scheduleMediaRefresh();
    statusBar()->showMessage( QString( "Saved %1" )
                                  .arg( QFileInfo( path ).fileName() ), 2000 );
    return true;
}

bool SMainWindow::fileSave()
{
    if( !currentProject_ ) return false;

    // No path yet (untitled project) -> behave like Save As.
    if( currentFilePath_.isEmpty() ) {
        return fileSaveAs();
    }
    return saveToPath( currentFilePath_ );
}

// The folder the project dialogs start in on a machine that has never saved
// one. Was computed identically in fileSaveAs() and fileOpen(); one copy now,
// so a later decision about it has a single site.
//
// THE DIRECTORY NAME IS DELIBERATELY NOT THE PRODUCT NAME (plan 51 §2, Class
// C). QBX-137 renames what the user READS, and says in as many words that
// "git repo names and file system pathes however still may remain the same".
// A user with projects in ~/Documents/smaragd would otherwise find new ones
// saved somewhere else, which is a data-scatter bug wearing a rename's
// clothes. If this ever should move, it moves in its own ticket.
QString SMainWindow::defaultProjectDir()
{
    QString dir = SSettings::instance().lastDir( "project", QString() );
    if( dir.isEmpty() ) {
        dir = QStandardPaths::writableLocation( QStandardPaths::DocumentsLocation )
            + QDir::separator() + "smaragd";
        QDir().mkpath( dir );
    }
    return dir;
}

bool SMainWindow::fileSaveAs()
{
    if( !currentProject_ ) return false;

    QString startDir;
    if( !currentFilePath_.isEmpty() ) {
        startDir = currentFilePath_;
    } else {
        startDir = defaultProjectDir();
    }

    QFileDialog dialog( this, "Save Project As", startDir,
                        QStringLiteral( "%1 Projects (*.qxp)" )
                            .arg( QGuiApplication::applicationDisplayName() ) );
    dialog.setFileMode( QFileDialog::AnyFile );
    dialog.setAcceptMode( QFileDialog::AcceptSave );
    dialog.setOptions( QFileDialog::DontUseNativeDialog );
    QString fileName;
    if( dialog.exec() == QDialog::Accepted ) {
        fileName = dialog.selectedFiles().isEmpty() ? QString() : dialog.selectedFiles().at( 0 );
    }
    if( fileName.isNull() ) {
        return false;  // user cancelled
    }

    // Ensure the .qxp extension so Open's filter finds it later.
    if( !fileName.endsWith( ".qxp", Qt::CaseInsensitive ) ) {
        fileName += ".qxp";
    }

    return saveToPath( fileName );
}

void SMainWindow::fileClose()
{
    if( !promptSaveUnsavedChanges() ) return;  // User cancelled

    closeProject();             // deletes the project (auto-removes its connections)
    currentFilePath_.clear();
    // No setCentralWidget( NULL ) here: closeProject() already detached the
    // project's shell, and the central widget is centralHost_ for good.
    projectRootWidget_ = NULL;
    updateWindowTitle();
    syncPaletteToProject( NULL );
}

void SMainWindow::updateWindowTitle()
{
    QString name = currentProject_
        ? ( currentFilePath_.isEmpty()
                ? QString( "untitled" )
                : QFileInfo( currentFilePath_ ).fileName() )
        : QString();

    // The product name stays in the title EXPLICITLY rather than being left
    // to the platform. Qt may append the display name to a native title on
    // some platforms and not others (it is QPA-private, not observable from
    // here, and not shipped in the headers) -- so relying on that would mean a
    // title bar with no product name at all on macOS. The cost is a possible
    // doubled name in the native bar on platforms that DO append; cosmetic,
    // and plan 51 §8 says to check it on Windows and X11 before stage 5.
    const QString product = QGuiApplication::applicationDisplayName();
    setWindowTitle( name.isEmpty() ? product
                                   : QStringLiteral( "%1 - %2" )
                                         .arg( product, name ) );
}

void SMainWindow::fileNew()
{
    // FIXME: Delete the old component
    if( !promptSaveUnsavedChanges() ) return;  // User cancelled
    closeProject();

    currentProject_ = new SProject();
    // Seed the record mode from the user's INI (plan 53 §5.2). ONLY here and
    // in the close-project verb's fresh project -- NEVER in fileOpen(), whose
    // new SProject() is the shell the loader fills and whose property load
    // MERGES over what is already there. A seed there would make every project
    // saved before plan 53 read the user's INI value instead of "takes".
    srecmodeseed::seedInto( currentProject_ );
    // ...and the PLAYBACK AUTO-FADE (plan 53 P5, decision D3a (a)), from the
    // user's INI since QBX-192 (SOpt::AutoFadeMs, 3 ms by default). The
    // same rule and the same reason: a seed on the fileOpen path would make
    // every project saved before plan 53 read 3 ms — the property load merges
    // over whatever is already there — and every one of them would render
    // differently than it does today.
    sautofadeseed::seedInto( currentProject_ );
    // ...and the RANGE, bars 5-9 (QBX-236, stored since QBX-350): STORED in
    // the range properties, so the ruler draws what the cycle, a punch, the
    // transport readout, Home/End and the render dialog's time selection all
    // read. The same rule again: never on the fileOpen path, where an old
    // project saved without a range must load without one. Before the
    // project is bound, so it neither dirties it nor takes an undo step.
    srangeseed::seedInto( currentProject_ );

    createDocksToolbars();    
    // (void) efl;
    // qTBExternFileList_->show();

    // Create default main component for mixing. Could instantiate a wave view later here.
    currentProject_->setRootComponent( new SStdMixer( currentProject_ ) );    
    // Find out the main widget.
    // We do have a root component here as we assigned it before.
    installMasterEditor_();
    linkEventEditorAxis();
    SApplication::app().setCurrentProject( currentProject_ );
    attachTrackDetail();
    attachMixerPane();
    attachClipProperties();
    attachEventEditor();
    attachTransportReadout();
    attachStatusIndicators_();

    currentFilePath_.clear();   // fresh project is untitled until saved
    updateWindowTitle();
    syncPaletteToProject( currentProject_ );
}

void SMainWindow::fileOpen()
{
    const QString defaultDir = defaultProjectDir();
    QFileDialog dialog( this, "Open Project", defaultDir,
                        QStringLiteral( "%1 Projects (*.qxp *.QXP)" )
                            .arg( QGuiApplication::applicationDisplayName() ) );
    dialog.setFileMode( QFileDialog::ExistingFile );
    dialog.setOptions( QFileDialog::DontUseNativeDialog );
    QString fileName;
    if( dialog.exec() == QDialog::Accepted ) {
        fileName = dialog.selectedFiles().isEmpty() ? QString() : dialog.selectedFiles().at( 0 );
    }
    if( fileName.isNull() ) {
        qWarning( "Nothing selected in file requester.\n" );
        return;   // user cancelled: keep the current project untouched
    }
    openProjectFile( fileName );
}

bool SMainWindow::openProjectFile( const QString &fileName )
{
    if( fileName.isEmpty() ) return false;

    // FIXME: Delete the old component
    if( !promptSaveUnsavedChanges() ) return false;  // User cancelled
    closeProject();

    SSettings::instance().setLastDir( "project",
                                      QFileInfo( fileName ).absolutePath() );

    // Create an empty project to fill in the data as the reading proceeds.
    currentProject_ = new SProject();
    SApplication::app().setCurrentProject( currentProject_ );

    // Load via the same action a script or round-trip test would use.
    SLoadProjectAction action( fileName );
    SApplyResult r = action.apply( currentProject_ );
    if( !r.applied ) {
        QMessageBox::information( nullptr,
                                  QGuiApplication::applicationDisplayName()
                                      + QStringLiteral( " warning" ),
                                  "Unable to open specified project file.",
                                  QMessageBox::Ok );
        // Failed load — mark as partial so destructor skips unsafe cleanup,
        // then use deleteLater() to safely let Qt clean up child objects.
        SApplication::app().setCurrentProject( NULL );
        currentProject_->markAsPartialLoad();
        currentProject_->deleteLater();
        currentProject_ = NULL;
        projectRootWidget_ = NULL;
        updateWindowTitle();
        return false;
    }

    // Load succeeded; now create UI elements (docks/toolbars) that reference the project
    createDocksToolbars();

    // Find out the main widget.
    // We do have a root component here as we assigned it before.
    installMasterEditor_();
    linkEventEditorAxis();
    SApplication::app().setCurrentProject( currentProject_ );
    attachTrackDetail();
    attachMixerPane();
    attachClipProperties();
    attachEventEditor();
    attachTransportReadout();
    attachStatusIndicators_();

    currentFilePath_ = fileName;   // remember where we loaded from
    updateWindowTitle();
    syncPaletteToProject( currentProject_ );

    SSettings::instance().addRecentProject( fileName );
    updateRecentMenu();

    // Proposal 33 D2: a project that was saved with plugin editors open opens
    // with them open. LAST, deliberately - every dock, the track detail panel
    // and the central widget exist by now, so a restored editor is stacked over
    // a finished window rather than over a half-built one. It is a no-op under
    // --test-case (see SPluginNativeEditor::restoreOpenEditors).
    SPluginNativeEditor::restoreOpenEditors( currentProject_, this );

    // The modal report LAST, and after createDocksToolbars() above has already
    // refreshed the self-contained banner: the window behind a modal dialog
    // must already be correct, because the user reads it while the dialog is up.
    reportMissingSamples_();
    return true;
}

void SMainWindow::refreshSelfContainedBanner_()
{
    if( !selfContainedBanner_ || !selfContainedLabel_ ) return;

    // No project, or one that has never been saved: HIDDEN. An untitled project
    // has no folder for anything to be outside OF, so the warning would be
    // both unanswerable (the button needs a destination) and untrue.
    const QStringList outside =
        currentProject_ ? currentProject_->externalMediaPaths() : QStringList();
    if( outside.isEmpty() ) {
        selfContainedBanner_->hide();
        TW_LOGD( "ui.shell", "resources: project is self-contained" );
        return;
    }
    TW_LOGI( "ui.shell", "resources: project is NOT self-contained — %d file(s) "
                         "outside the project folder",
             (int) outside.size() );

    selfContainedLabel_->setText(
        tr( "<b>Project is not self-contained.</b><br>"
            "%n file(s) used by this project live outside its folder, so "
            "copying or moving the folder alone will not take them along.",
            "", outside.size() ) );
    selfContainedLabel_->setToolTip( outside.join( QStringLiteral( "\n" ) ) );
    if( convertOutsideButton_ )
        convertOutsideButton_->setVisible( !sselfcontained::outsideFiles( currentProject_ ).isEmpty() );
    selfContainedBanner_->show();
}

void SMainWindow::makeSelfContained_()
{
    if( !currentProject_ ) return;
    if( currentProject_->projectFilePath().isEmpty() ) {
        QMessageBox::information(
            this, tr( "Make self-contained" ),
            tr( "Save the project first. The files are copied into the "
                "project file's own folder, and an unsaved project does not "
                "have one yet." ) );
        return;
    }

    const QStringList outside = currentProject_->externalMediaPaths();
    if( outside.isEmpty() ) { refreshSelfContainedBanner_(); return; }

    const QString mediaDir =
        QDir( QFileInfo( currentProject_->projectFilePath() ).absolutePath() )
            .filePath( QStringLiteral( "media" ) );

    if( QMessageBox::question(
            this, tr( "Make self-contained" ),
            tr( "Copy %n item(s) -- files outside the project folder, vault "
                "items and sampler sources -- into\n\n%1\n\nand point the "
                "project at the copies?\n\nThe originals are left exactly "
                "where they are. Undo points the project back at them (the "
                "copies stay). Save the project afterwards for the new "
                "locations to stick.",
                "", outside.size() ).arg( QDir::toNativeSeparators( mediaDir ) ),
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Yes )
        != QMessageBox::Yes )
        return;

    // THE SAME VERB a script runs (plan 59 V3, QBX-360): one undoable step,
    // through the action history, so the references move back on Undo.
    QGuiApplication::setOverrideCursor( Qt::WaitCursor );
    if( SActionHistory *hist = SApplication::app().actionHistory() )
        hist->submit( new SMakeSelfContainedAction );
    QGuiApplication::restoreOverrideCursor();
    const sselfcontained::Report &rep = SMakeSelfContainedAction::lastReport();
    updateWindowTitle();
    refreshSelfContainedBanner_();

    QString msg = tr( "Copied %n file(s) into the project folder.", "", rep.copied );
    if( !rep.missing.isEmpty() )
        msg += tr( "\n\n%n item(s) could not be copied because they are missing "
                   "on this computer. Open the project on a machine that has "
                   "them, make it self-contained there, and save.", "",
                   rep.missing.size() );
    if( !rep.failed.isEmpty() )
        msg += tr( "\n\n%n item(s) could not be copied.", "", rep.failed.size() );

    QMessageBox box( this );
    box.setIcon( rep.failed.isEmpty() && rep.missing.isEmpty()
                     ? QMessageBox::Information : QMessageBox::Warning );
    box.setWindowTitle( tr( "Make self-contained" ) );
    box.setText( msg );
    if( !rep.missing.isEmpty() || !rep.failed.isEmpty() )
        box.setDetailedText( ( rep.missing + rep.failed ).join( QStringLiteral( "\n" ) ) );
    box.exec();
}

void SMainWindow::fileExportBundle()
{
    if( !currentProject_ ) return;
    const QString base =
        currentProject_->projectFilePath().isEmpty()
            ? QStringLiteral( "Untitled" )
            : QFileInfo( currentProject_->projectFilePath() ).completeBaseName();
    // A NEW FOLDER, named by the user: the bundle is the folder.
    const QString folder = QFileDialog::getSaveFileName(
        this, tr( "Export bundle" ),
        QDir( defaultProjectDir() ).filePath( base + tr( " bundle" ) ), QString(), nullptr,
        QFileDialog::DontUseNativeDialog );
    if( folder.isEmpty() ) return;
    const QString qxp = QDir( folder ).filePath( base + QStringLiteral( ".qxp" ) );
    if( QFileInfo::exists( qxp ) ) {
        QMessageBox::warning( this, tr( "Export bundle" ),
                              tr( "%1 exists. An export never overwrites; choose "
                                  "another folder." ).arg( QDir::toNativeSeparators( qxp ) ) );
        return;
    }
    // Not an action on the history: it changes nothing in this project.
    QGuiApplication::setOverrideCursor( Qt::WaitCursor );
    SExportBundleAction exp( qxp );
    const SApplyResult r = exp.apply( currentProject_ );
    QGuiApplication::restoreOverrideCursor();
    delete r.inverse;
    if( r.applied )
        QMessageBox::information( this, tr( "Export bundle" ),
                                  tr( "Exported to\n\n%1\n\nwith every file it uses in "
                                      "its media folder." ).arg( QDir::toNativeSeparators( qxp ) ) );
    else
        QMessageBox::warning( this, tr( "Export bundle" ),
                              tr( "The bundle was not written. An item the project "
                                  "uses may be missing on this computer; the log "
                                  "names it." ) );
}

void SMainWindow::fileImportBundle()
{
    QFileDialog dialog( this, tr( "Import bundle" ), defaultProjectDir(),
                        QStringLiteral( "%1 Projects (*.qxp *.QXP)" )
                            .arg( QGuiApplication::applicationDisplayName() ) );
    dialog.setFileMode( QFileDialog::ExistingFile );
    dialog.setOptions( QFileDialog::DontUseNativeDialog );
    if( dialog.exec() != QDialog::Accepted || dialog.selectedFiles().isEmpty() ) return;
    const QString qxp = dialog.selectedFiles().at( 0 );

    // THE USER CHOOSES (plan 59 §3.8): the bundle's media/ into the vault, or
    // left with the project.
    bool intoVault = false;
    if( SVaultIndex::instance().isActive() ) {
        QMessageBox ask( this );
        ask.setWindowTitle( tr( "Import bundle" ) );
        ask.setText( tr( "Where should the bundle's media go?" ) );
        ask.setInformativeText(
            tr( "Into your vault: each file is added to the vault (one the vault "
                "already has is recognised and not copied again) and the project "
                "references it there.\n\nWith the project: the files stay in the "
                "bundle's media folder, beside the project." ) );
        QPushButton *vault = ask.addButton( tr( "Into my vault" ), QMessageBox::AcceptRole );
        QPushButton *keep  = ask.addButton( tr( "Keep with the project" ), QMessageBox::AcceptRole );
        ask.addButton( QMessageBox::Cancel );
        ask.setDefaultButton( keep );
        ask.exec();
        if( ask.clickedButton() != vault && ask.clickedButton() != keep ) return;
        intoVault = ask.clickedButton() == vault;
    }
    if( !openProjectFile( qxp ) ) return;
    if( !intoVault || !currentProject_ ) return;
    QGuiApplication::setOverrideCursor( Qt::WaitCursor );
    if( SActionHistory *hist = SApplication::app().actionHistory() )
        hist->submit( new SBundleMediaIntoVaultAction );
    QGuiApplication::restoreOverrideCursor();
    updateWindowTitle();
    refreshSelfContainedBanner_();
}

void SMainWindow::fileImportZipIntoVault()
{
    const QString zip = QFileDialog::getOpenFileName(
        this, tr( "Import zip into vault" ), defaultProjectDir(),
        tr( "Zip archives (*.zip *.ZIP)" ), nullptr, QFileDialog::DontUseNativeDialog );
    if( zip.isEmpty() ) return;
    svaultentryui::importIntoVault( this, zip );
}

void SMainWindow::fileImportFolderIntoVault()
{
    const QString dir = QFileDialog::getExistingDirectory(
        this, tr( "Import folder into vault" ), defaultProjectDir(),
        QFileDialog::ShowDirsOnly | QFileDialog::DontUseNativeDialog );
    if( dir.isEmpty() ) return;
    svaultentryui::importIntoVault( this, dir );
}

void SMainWindow::reportMissingSamples_()
{
    if( !currentProject_ ) return;
    // ONE ROW PER MISSING ITEM (QBX-368): the clips' samples and the sampler
    // layers', vault items and files referenced by path alike.
    const QList<smissingsamples::Row> rows = smissingsamples::rows( currentProject_ );
    if( rows.isEmpty() ) return;

    // The items are in the log either way (each placeholder and each layer
    // warns once), and this line counts them.
    TW_LOGW( "ui.shell", "load: %d sample file(s) could not be found",
             (int) rows.size() );

    // NEVER MODAL IN A HEADLESS RUN. exec() would block the process until
    // CTest killed it at its timeout, and the failure would read as a hang
    // rather than as a dialog nobody can see — the qoffscreen failure mode
    // this repo has already paid for once. The same guard SPlainWave::setWave
    // and SPluginNativeEditor::restoreOpenEditors use, for the same reason.
    // The testkit drives the dialog through its own seams instead
    // (missing-samples-dialog).
    if( !SAppContext::get().testOutputDir().isEmpty() ) return;

    // ONE dialog for the whole load, naming every item. What this replaced
    // was one anonymous "Unable to load file." per miss, raised from inside
    // the loader. Its Find missing... button re-links what it finds live
    // (SMissingSamplesDialog).
    SMissingSamplesDialog dlg( currentProject_, this );
    dlg.exec();
}

void SMainWindow::updateRecentMenu()
{
    if( !qRecentMenu_ ) return;
    qRecentMenu_->clear();

    const QStringList recents = SSettings::instance().recentProjects();
    if( recents.isEmpty() ) {
        QAction *a = qRecentMenu_->addAction( "(none)" );
        a->setEnabled( false );
        return;
    }

    int n = 1;
    for( const QString &path : recents ) {
        const QString label =
            QString( "&%1  %2" ).arg( n++ ).arg( QFileInfo( path ).fileName() );
        QAction *a = qRecentMenu_->addAction( label );
        a->setData( path );
        a->setToolTip( path );
        connect( a, &QAction::triggered, this, [this, path] {
            if( !openProjectFile( path ) ) {
                // File gone / unreadable — drop it so the list stays useful.
                SSettings::instance().removeRecentProject( path );
                updateRecentMenu();
            }
        } );
    }
}

// See the header for why this exists and who calls it. Idempotent, repeatable,
// and the ONLY writer of ui/windowGeometry + ui/windowState.
bool SMainWindow::saveWindowLayout( bool force )
{
    // The UI this blob would describe is already gone — closeEvent() has taken
    // its snapshot and torn the project down. Writing now would store a layout
    // with no central widget, which does not round-trip through restoreState().
    if( layoutFrozen_ ) return false;

    // A headless run must not write the developer's preferences: the suite
    // shares one smaragd.ini across `ctest -j4`, and the main window is never
    // shown in a --test-case run at all, so the geometry would describe a
    // window nobody ever mapped. The testkit verb forces its way in on
    // purpose and puts both keys back afterwards.
    if( !force && SApplication::app().isTestCaseMode() ) return false;

    const QByteArray state = saveState();
    // QBX-294: full screen belongs to this session, never to the next one. The
    // blob Qt writes carries the flag, and restored it put every later start
    // back into full screen (on macOS with no menu bar and no way out); the
    // stored copy says MAXIMIZED instead. restoreWindowLayout() maps it too,
    // for an INI written before this.
    const QByteArray geo   = swindowgeometry::withoutFullScreen( saveGeometry() );
    // The timer runs whether or not anything moved; an unchanged INI write is
    // pure churn (and, with several worktrees' apps open, pure contention).
    if( !force && state == lastSavedLayout_ && !lastSavedLayout_.isEmpty()
        && geo == SSettings::instance().windowGeometry() )
        return false;

    SSettings::instance().setWindowGeometry( geo );
    SSettings::instance().setWindowState( state );
    lastSavedLayout_ = state;
    return true;
}

bool SMainWindow::restoreWindowLayout()
{
    const QByteArray geo = SSettings::instance().windowGeometry();
    const bool geoRestored = !geo.isEmpty() && restoreGeometry( geo );
    // QBX-294: never relaunch into full screen. A geometry stored with the
    // full-screen flag (any INI written before saveWindowLayout() dropped it)
    // comes back maximized, which is what the first-run path shows.
    if( geoRestored ) {
        const Qt::WindowStates restored = windowState();
        const Qt::WindowStates relaunch = swindowgeometry::relaunchState( restored );
        if( relaunch != restored ) {
            qInfo() << "restoreWindowLayout: the stored geometry was full screen;"
                       " relaunching maximized instead (QBX-294)";
            setWindowState( relaunch );
        }
    }
    const QByteArray state = SSettings::instance().windowState();
    if( !state.isEmpty() ) restoreState( state );
    return geoRestored;
}

void SMainWindow::applyDefaultDockWidths()
{
    // The two left docks share one column split vertically, so sizing one of
    // them sizes the column. 1/8 is 240 px on a 1920 px screen; the extern
    // file list's own 200 px minimum wins on anything narrower than ~1600.
    resizeDocks( { qDockTrackDetail_ }, { width() / 8 }, Qt::Horizontal );
}

void SMainWindow::openMostRecent()
{
    const QStringList recents = SSettings::instance().recentProjects();
    for( const QString &path : recents ) {
        if( !QFileInfo::exists( path ) ) {
            // Missing on disk: forget it and try the next-newest.
            SSettings::instance().removeRecentProject( path );
            continue;
        }
        // File exists; try to open it
        if( openProjectFile( path ) )
            return;  // Success, we're done
        // File exists but failed to open (corrupted, etc.); remove it and try next
        SSettings::instance().removeRecentProject( path );
    }
    // Nothing to restore — start empty (File → New to begin a session).
    updateRecentMenu();
}

void SMainWindow::checkAudioOutputAtStartup()
{
    auto spk = SApplication::app().getSpeaker();
    if( !spk ) return;
    if( !spk->probeOutputDevice() ) {
        // Falls back to "no output": nothing here opens a device, starts
        // playback, or otherwise changes what Play will try next — the
        // report is purely informational, exactly like a failed Play.
        SApplication::app().notifyAudioOutputUnavailable();
    }
}

void SMainWindow::onAudioOutputDeviceFailed()
{
    QMessageBox box( this );
    box.setIcon( QMessageBox::Warning );
    box.setWindowTitle( "Audio Output Unavailable" );
    box.setText( "The configured audio output device could not be opened." );
    box.setInformativeText(
        QStringLiteral( "%1 will keep running with no audio output. Pick a "
                        "different device in Audio Options, or reconnect the "
                        "interface and try Play again." )
            .arg( QGuiApplication::applicationDisplayName() ) );
    QPushButton *openBtn = box.addButton( "Open Audio Options...",
                                          QMessageBox::AcceptRole );
    box.addButton( QMessageBox::Ok );
    box.setDefaultButton( openBtn );
    box.exec();
    if( box.clickedButton() == openBtn )
        openOptionsDialogAt( 2 );   // 2 = the Audio page (SOptionsDialog's tree order):
                                    // Mouse navigation=0, Event Editor=1, Audio=2. This
                                    // was "1" and landed on Event Editor instead -- the
                                    // Event Editor page was inserted at index 1 after this
                                    // call was written and the index was never bumped.
                                    // Found while wiring AC-b1's "an explicit initialPage
                                    // always wins over the remembered page" guarantee.
}

void SMainWindow::openOptionsDialogAt( int pageIndex )
{
    SOptionsDialog dlg( this, pageIndex );
    dlg.exec();   // pages write to SSettings on OK/Apply; live UI reacts to changed()
}

// Quit through the ORDINARY close path, not through ::exit(0).
//
// That one line was three bugs at once (proposal 46): the window layout was
// never saved (closeEvent is the only thing that saves it), unsaved work was
// discarded with NO PROMPT (promptSaveUnsavedChanges lives in closeEvent too),
// and smaragdOrderlyShutdown() never ran, so the plugin scan thread was never
// stopped and the log's file writer never flushed — which is why the log ends
// mid-session on every machine.
//
// On macOS this is not a menu item nobody uses: Qt gives an action titled
// "Exit" the QuitRole and moves it into the application menu, so Cmd-Q IS this
// slot. close() returning false means the user cancelled the save prompt, and
// cancelling the prompt must now cancel the quit.
void SMainWindow::fileExit()
{
    if( close() )
        qApp->quit();
}

void SMainWindow::onRenderTriggered()
{
    SProject *project = SApplication::app().getCurrentProject();
    if (!project) {
        QMessageBox::warning(this, "No Project", "Please open or create a project first.");
        return;
    }

    // Show render dialog
    SRenderDialog dialog(project, this);
    if (dialog.exec() == QDialog::Accepted) {
        audio::RenderParams params = dialog.getRenderParams();

        // Start render first (creates/resets the RenderSession). A render that
        // did not start gets its reason shown and NO progress dialog: that
        // dialog waits for a render to finish, and one that never ran never
        // does -- an MP3 export used to sit at "0%" forever (QBX-145).
        QString startError;
        if (!SApplication::app().startRender(params, &startError)) {
            QMessageBox::warning(this, QGuiApplication::applicationDisplayName(),
                                 tr("The render could not be started.\n\n%1")
                                     .arg(startError.isEmpty()
                                              ? tr("Unknown error") : startError));
            return;
        }

        // Show progress dialog and start rendering
        SRenderProgressDialog *progressDialog = new SRenderProgressDialog(
            SApplication::app().renderSession(),
            QString::fromStdString(params.outputPath), this);

        // Set dialog to auto-delete when closed
        progressDialog->setAttribute(Qt::WA_DeleteOnClose);

        // Show the dialog (will be modal-like, but allows event processing)
        progressDialog->exec();  // Block until user closes the dialog
    }
}

void SMainWindow::newProject()
{
#if 0
    currentProject_ = new SProject();
    // check_root_resolution: master -- projectRootWidget_ is the MASTER's own detail editor
    projectRootWidget_ = currentProject_->masterRoot()->getDetailEditWidget( this );
    linkEventEditorAxis();
    setCentralWidget( projectRootWidget_ );
    SApplication::app().setCurrentProject( currentProject_ );
    qTBExternFileList = new QToolBar( "Extern file list", this, Left );
    SExternFileList *efl = new SExternFileList( qTBExternFileList, *currentProject_ );
    qTBExternFileList->show();
#endif
}

void SMainWindow::closeProject()
{
    if( !currentProject_ ) return;
    // A COUNT-IN and a TAKE are writing into this project as surely as the
    // transport is, and nothing below stops them: the preamble's timer would
    // start a take in a project that no longer exists, and a running take
    // places its clips into it when it ends. Both are ended here, while the
    // project is still whole (the record button's own stop, onRecordTriggered).
    SApplication::app().cancelRecordPreamble();
    if( SApplication::app().isRecordingActive() ) {
        SApplication::app().stopRecording();
        if( recordingProgressDialog_ ) recordingProgressDialog_->close();
        actRecord_->setIcon( QIcon( QPixmap( (const char **)recoff_xpm ) ) );
    }
    // Stop playback before destroying the project to prevent audio thread access
    if( SApplication::app().isPlaying() ) {
        stopPlaying();
    }
    SApplication::app().setCurrentProject( NULL );

    // Drop the undo history BEFORE the project dies. Commands on the stack hold
    // raw pointers into the project's object graph and some hold a refcount pin
    // (an undo inverse such as SRestoreTrackAction::track_); the history is owned by SApplication, so
    // it outlives the project and its destructors would otherwise call
    // removeRef() on freed objects. Clearing here releases every pin while the
    // objects are still alive, which also lets the project's refcount cascade
    // reach them instead of hard-deleting them out from under live SLinks.
    if( SActionHistory *history = SApplication::app().actionHistory() ) {
        history->undoStack()->clear();
    }

    destroyDocksToolbars();
    // Hand the central widget back, so the project's own QObject tree is not
    // torn up from underneath its destructor.
    //
    // setCentralWidget( nullptr ) DOES NOT MERELY DETACH, whatever the comment
    // that stood here for a long time said. Qt removes the old widget from the
    // layout IMMEDIATELY and then deleteLater()s it (verified against this
    // build's Qt 6.11.1: centralWidget() reads null on the next line, and the
    // widget itself dies on the next turn of the event loop). So the shell this
    // window keeps a pointer to is gone, and BOTH of its stale readings bite:
    //
    //   - within one call chain, before the deferred delete has run, the shell
    //     is alive but is NO LONGER THE CENTRAL WIDGET, so installMasterEditor_
    //     takes its `if( !viewTabs_ )` false branch, never calls
    //     setCentralWidget again, and the freshly loaded project renders into a
    //     window that has no central widget at all - File -> Open looked like a
    //     successful load with a blank window;
    //
    //   - across two keystrokes (Ctrl-W then Ctrl-N) the event loop turns in
    //     between, the deferred delete runs, and the same false branch
    //     dereferences freed memory - SIGSEGV inside QTabWidget::count(), from
    //     SViewTabs::clearAll().
    //
    // Clearing the member is what makes installMasterEditor_ build a fresh
    // shell and re-install it, which is the path a first project already takes.
    //
    // The shell now lives INSIDE centralHost_ rather than being the central
    // widget itself (inv. 63), so it is detached from the host here with the
    // same semantics setCentralWidget( nullptr ) had: out of the layout and
    // hidden now, deleted on the next turn of the event loop.
    if( viewTabs_ ) {
        centralHost_->removeWidget( viewTabs_ );
        viewTabs_->hide();
        viewTabs_->deleteLater();
    }
    viewTabs_ = nullptr;
    projectRootWidget_ = NULL;
    delete currentProject_;
    currentProject_ = NULL;
}

bool SMainWindow::hasUnsavedChanges() const
{
    if( !currentProject_ ) return false;

    // Check if the undo stack is "clean" (no unsaved changes)
    QUndoStack *stack = SApplication::app().actionHistory()->undoStack();
    return !stack->isClean();
}

bool SMainWindow::unsavedChangesForTest() const
{
    // See the header: this reads SApplication's current project, not
    // currentProject_, which a --test-case run never populates (the runner
    // never routes its project through fileNew()/openProjectFile()/
    // adoptCurrentProject()). What matters for the testkit is the undo
    // stack's own clean bit, exactly as `hasUnsavedChanges()` reads it once
    // a project genuinely exists.
    if( !SApplication::app().getCurrentProject() ) return false;
    SActionHistory *hist = SApplication::app().actionHistory();
    QUndoStack *stack = hist ? hist->undoStack() : nullptr;
    return stack && !stack->isClean();
}

bool SMainWindow::promptSaveUnsavedChanges()
{
    if( !hasUnsavedChanges() ) return true;  // No unsaved changes, proceed

    // Determine project name for the dialog
    QString projectName = currentFilePath_.isEmpty() ? "Untitled" :
                         QFileInfo( currentFilePath_ ).fileName();

    QMessageBox msgBox( this );
    msgBox.setWindowTitle( "Unsaved Changes" );
    msgBox.setText( QString( "Unsaved work in project \"%1\"" ).arg( projectName ) );
    msgBox.setStandardButtons( QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel );
    msgBox.setDefaultButton( QMessageBox::Save );
    msgBox.setIcon( QMessageBox::Warning );

    int result = msgBox.exec();

    switch( result ) {
        case QMessageBox::Save:
            // THE OTHER FIX HERE: fileSave() (via fileSaveAs() for an untitled
            // project) can fail to actually save — a write error, or the user
            // cancelling the Save As file dialog — and the old code returned
            // true regardless, which let the caller (fileClose, fileNew,
            // openProjectFile, closeEvent) go on to closeProject() and DISCARD
            // the work the user just asked to keep. Propagate the real
            // outcome: only a save that actually happened may proceed.
            return fileSave();
        case QMessageBox::Discard:
            return true;
        case QMessageBox::Cancel:
        default:
            return false;
    }
}

void SMainWindow::closeEvent( QCloseEvent *event )
{
    if( promptSaveUnsavedChanges() ) {
        // Save window geometry and toolbar/dock state while the full UI —
        // including the project's central widget — still exists. Saving after
        // closeProject() records a layout without a central widget, which does
        // not round-trip through restoreState().
        //
        // layoutFrozen_ is what ENFORCES that, rather than leaving it to the
        // order of the two lines below: the aboutToQuit handler and the
        // autosave timer both run later, and either would otherwise overwrite
        // this good blob with a post-closeProject() one.
        saveWindowLayout();
        layoutFrozen_ = true;
        if( layoutSaveTimer_ ) layoutSaveTimer_->stop();
        closeProject();
        // Ensure all settings are written to disk before exit
        SSettings::instance().value( "dummy" );  // Triggers internal sync
        event->accept();
    } else {
        event->ignore();
    }
}

void SMainWindow::postHint( const QString &text, int durationMs )
{
    statusBar()->showMessage( text, durationMs );
}

// Space (item o): resume from the LAST NAVIGATED locator position, not from
// wherever the transport currently sits.
void SMainWindow::startPlaying()
{
    startPlayingFrom_( true );
}

// Shift+Space (item o): resume from the CURRENT locator position — Space's
// own behaviour before item o, kept verbatim under the new shortcut.
void SMainWindow::startPlayingFromCurrent()
{
    startPlayingFrom_( false );
}

void SMainWindow::startPlayingFrom_( bool fromLastNavigated )
{
    qWarning() << "startPlaying(): Called." << Qt::endl;
    // The APP's current project, not this window's: a headless --test-case
    // run drives SApplication directly and leaves currentProject_ null (the
    // same reason describeTrackHead/ensureArranger_ read it there) — and the
    // `press-play` testkit verb (item o) needs this method to actually run.
    SProject *proj = SApplication::app().getCurrentProject();
    if( !proj ) return;
    if( SApplication::app().isPlaying() ) {
        qWarning() << "startPlaying(): Ought to stop." << Qt::endl;
        SApplication::app().getSpeaker()->stopOutput();
        actPlay_->setIcon( QIcon( QPixmap( (const char **)playoff_xpm ) ) );
        SApplication::app().setPlaying( false );
    } else {
        qWarning() << "startPlaying(): Ought to start." << Qt::endl;
        // FIXME: Add myselves as listener of the root component.
        // check_root_resolution: master -- the transport plays the master
        SObject *root = proj->masterRoot();
        if( !root ) return;
        qWarning() << "startPlaying(): Preparing start." << Qt::endl;

        // Space resumes from the last position the user explicitly navigated
        // to; Shift+Space resumes from wherever the locator happens to sit
        // right now (today's behaviour, unchanged) — item o. This is a plain
        // reposition, not itself a navigation: it must NOT update
        // lastNavigatedLocatorPos_, or a second Space press would chase
        // wherever playback last left the locator instead of returning to the
        // spot the user actually picked.
        if( fromLastNavigated ) {
            SApplication::app().setGlobalLocatorPos(
                SApplication::app().lastNavigatedLocatorPos() );
        }

        // NO graph seek here. Play start used to walk the whole model tree
        // seeking every component to the locator; that cascade takes only each
        // component's mutex(), never its cursorMutex_, so it could land between
        // an in-flight freeze's seekTo(startPos) and its renderFrames() and fill
        // a whole 65536-frame page with audio from the seek target — cached
        // under the ORIGINAL startPos and stamped valid. Position is carried by
        // the page (freezePage_nolock seeks per page, under cursorMutex_) and by
        // the engine's own locator; the offline render dropped its cursor
        // cascade for the same reason and is the exactness gate.
        // Arm cycle (loop) playback from the current project state before output
        // starts, so the loop region is honoured from the first buffer.
        syncCyclePlayback();

        // THE RUN BARRIER (proposal 37 D4 / 4.4), on the main thread and
        // immediately before startOutput() - which is what performs the
        // engine's pre-readahead seekTo(locator) + startReadahead(), so the
        // barrier is ordered ahead of the readahead's first demand. The GUI's
        // Play button reaches the speaker here rather than through
        // SApplication::setPlaybackRunning(), so it needs its own call: a
        // barrier issued on only ONE of the two play paths would make
        // determinism depend on which button was pressed.
        SApplication::app().beginRun( SApplication::app().getGlobalLocatorPos() );

        qWarning() << "startPlaying(): About to call getSpeaker()->startOutput()" << Qt::endl;
        const bool started = SApplication::app().getSpeaker()->startOutput();
        qWarning() << "startPlaying(): After getSpeaker()->startOutput()" << Qt::endl;
        // FALL BACK TO NO OUTPUT on a failed open (task: "audio interface
        // unavailable"): only claim isPlaying, and only flip the icon to
        // "on", when the device actually started. The old code did both
        // unconditionally, so a stale/unplugged configured device left the
        // transport LOOKING like it was running — icon on, isPlaying true —
        // while nothing was pulling from the graph at all: no crash, but a
        // silently broken, confusing state rather than an honest "stopped".
        if( started ) {
            actPlay_->setIcon( QIcon( QPixmap( (const char **)playon_xpm ) ) );
            SApplication::app().setPlaying( true );
        } else {
            SApplication::app().notifyAudioOutputUnavailable();
        }
    }
}

void SMainWindow::stopPlaying()
{
    // See startPlayingFrom_ above: the APP's project, not this window's.
    SProject *proj = SApplication::app().getCurrentProject();
    if( !proj ) return;
    if( SApplication::app().isPlaying() ) {
        SApplication::app().getSpeaker()->stopOutput();
        SApplication::app().setPlaying( false );
    } else {
        // check_root_resolution: master -- the transport plays the master
        SObject *root = proj->masterRoot();
        if( !root ) return;
        // FIXME: Jump to left locator here.
        SApplication::app().setGlobalLocatorPos( 0 );
        //  proj->masterRoot().seekTo( 0 );
    }
    actPlay_->setIcon( QIcon( QPixmap( (const char **)playoff_xpm ) ) );
}

// Jump the global position to the start of the time range, if one is set,
// otherwise to the very beginning (zero). Bound to "0" and Home.
void SMainWindow::gotoRangeStart()
{
    // See startPlayingFrom_ above: the APP's project, not this window's —
    // needed for the `fader-key` testkit verb (item j) to actually run.
    SProject *proj = SApplication::app().getCurrentProject();
    if( !proj ) return;

    offset_t pos = 0;
    if( proj->hasTimeSelection() ) {
        SProject::TimeRange sel = proj->getTimeSelection();
        double sampleRate = proj->getSRate();
        pos = (offset_t)( sel.startSeconds * sampleRate );
    }

    SApplication::app().setGlobalLocatorPos( pos );
    // A direct user navigation (item o): Space must resume from HERE next,
    // not from wherever playback or Stop happens to leave the locator.
    SApplication::app().noteUserNavigatedLocator( pos );
}

// Jump the global position to the end of the time range, if one is set,
// otherwise to the end of the project's arranged content. Bound to End.
void SMainWindow::gotoRangeEnd()
{
    SProject *proj = SApplication::app().getCurrentProject();
    if( !proj ) return;

    offset_t pos;
    if( proj->hasTimeSelection() ) {
        SProject::TimeRange sel = proj->getTimeSelection();
        double sampleRate = proj->getSRate();
        pos = (offset_t)( sel.endSeconds * sampleRate );
    } else {
        pos = (offset_t) proj->getDurationFrames();
    }

    SApplication::app().setGlobalLocatorPos( pos );
    SApplication::app().noteUserNavigatedLocator( pos );
}

// PRE-FLIGHT (main PR #55, kept across proposal 21 L3b): the two endpoints must
// agree on a rate. They share ONE hardware clock, so if the OS has them declared
// differently it resamples one side AND MISREPORTS THAT SIDE'S CLOCK — measured
// on a US-16x08 with capture at 44100 and render at 48000, the capture came in
// 8.6 % fast and the take was 1.47 semitones flat. Nothing in the engine can
// correct for a false clock, so the only honest thing is to say so BEFORE the
// take rather than after it. Warned once per session: a modal before every
// recording would be intolerable, and the user may legitimately go ahead.
void SMainWindow::warnOnEndpointRateMismatch()
{
    if( endpointRateWarningShown_ || !currentProject_ ) return;
    const QString inputDevId = SSettings::instance().audioInputDeviceId();
    uint32_t inRate = 0, outRate = 0;
    QString inName, outName;
    {
        std::unique_ptr<audio::AudioInput> probe = audio::createAudioInput();
        if( probe ) {
            for( const audio::AudioInputDeviceInfo &d : probe->listDevices() ) {
                if( QString::fromStdString( d.id ) == inputDevId ) {
                    inRate = d.sampleRate;
                    inName = QString::fromStdString( d.name );
                    break;
                }
            }
        }
    }
    if( auto spk = SApplication::app().getSpeaker() ) {
        const std::string cur = spk->outputDevice();
        for( const audio::AudioDeviceInfo &d : spk->outputDevices() ) {
            if( d.id == cur ) {
                outRate = d.sampleRate;
                outName = QString::fromStdString( d.name );
                break;
            }
        }
    }
    if( inRate != 0 && outRate != 0 && inRate != outRate ) {
        endpointRateWarningShown_ = true;
        TW_LOGW( "ui.shell",
                 "endpoint rate mismatch: input '%s' = %u Hz, output '%s' = %u Hz",
                 inName.toUtf8().constData(), (unsigned) inRate,
                 outName.toUtf8().constData(), (unsigned) outRate );
        if( SApplication::app().isTestCaseMode() ) return;   // a modal headless hangs
        QMessageBox::warning( this, "Input and output rates differ",
            QString( "The recording input and the playback output are set to "
                     "DIFFERENT sample rates in the operating system:\n\n"
                     "    Input:  %1 — %2 Hz\n"
                     "    Output: %3 — %4 Hz\n\n"
                     "If these are the same interface they share one clock, so "
                     "the OS must resample one side — and it then reports that "
                     "side's rate incorrectly. Recordings can come out pitched "
                     "by the ratio between them, and monitoring can play slow.\n\n"
                     "Set both to the same rate (ideally the project's, %5 Hz) "
                     "in the system sound settings.\n\n"
                     "This warning is shown once per session." )
                .arg( inName.isEmpty() ? QStringLiteral( "System default" ) : inName )
                .arg( inRate )
                .arg( outName.isEmpty() ? QStringLiteral( "System default" ) : outName )
                .arg( outRate )
                .arg( currentProject_->getSRate() ) );
    }
}

void SMainWindow::onRecordTriggered()
{
    // The APP's project, which is what every step below records into: a
    // --test-case run never binds one into this window (adoptCurrentProject),
    // and the button must still work there for press-record (QBX-290).
    if( !SApplication::app().getCurrentProject() ) return;

    // A COUNT-IN or PRE-ROLL in flight is not yet a take (proposal 21 L5), so
    // isRecordingActive() is false - but a second press must still mean "stop",
    // or the button would look dead for the length of the preamble.
    if( SApplication::app().recordPreambleActive() ) {
        SApplication::app().cancelRecordPreamble();
        actRecord_->setIcon( QIcon( QPixmap( (const char **)recoff_xpm ) ) );
        return;
    }

    if( SApplication::app().isRecordingActive() ) {
        // Second press == stop. The recorder ends the capture, finalises the
        // files out of the pages and commits ONE undo step (proposal 21 L3b).
        SApplication::app().stopRecording();
        if( recordingProgressDialog_ ) recordingProgressDialog_->close();
        actRecord_->setIcon( QIcon( QPixmap( (const char **)recoff_xpm ) ) );
        if( projectRootWidget_ ) projectRootWidget_->update();
        return;
    }

    // Where the take begins, for the arranger's in-progress overlay.
    recordingStartPos_ = SApplication::app().getGlobalLocatorPos();

    warnOnEndpointRateMismatch();

    if( !SApplication::app().startRecording() ) {
        // A modal headless is a HANG, not a refusal (a scripted press-record
        // with nothing armed must come back).
        // THE REFUSING RECORDER'S REASON (proposal 58 §2.6). This used to
        // show the AUDIO recorder's message whatever was armed, so a MIDI-only
        // press that was refused always said "no armed tracks".
        const QString why = SApplication::app().recordRefusal();
        if( SApplication::app().isTestCaseMode() ) {
            TW_LOGW( "ui.shell", "Cannot Record: %s", why.toUtf8().constData() );
            return;
        }
        QMessageBox::information(
            this, "Cannot Record",
            QStringLiteral( "Recording could not start: %1" ).arg( why ) );
        return;
    }
    actRecord_->setIcon( QIcon( QPixmap( (const char **)recon_xpm ) ) );

    // NON-MODAL (design D7): a take runs while the app stays usable, and the
    // growing clip is drawn by the arranger from the model rather than by this
    // dialog poking its parent. The dialog polls the recorder and follows a
    // stop that happens anywhere else (a punch-out, the record button again).
    if( !recordingProgressDialog_ ) {
        recordingProgressDialog_ =
            new SRecordingProgressDialog( this );
        QObject::connect( recordingProgressDialog_, &QDialog::finished,
                          this, &SMainWindow::onRecordingFinished );
    }
    // ONE window for every take: without this the second press showed the
    // first take's "complete" with its poll stopped (QBX-290).
    recordingProgressDialog_->beginTake();
    recordingProgressDialog_->show();
    recordingProgressDialog_->raise();
}

// The record BUTTON, for the `press-record` testkit verb: through the QAction,
// so a disabled button refuses as it does under a hand.
bool SMainWindow::pressRecord()
{
    if( !actRecord_ || !actRecord_->isEnabled() ) return false;
    actRecord_->trigger();
    return true;
}

QString SMainWindow::describeRecordingDialog() const
{
    return recordingProgressDialog_ ? recordingProgressDialog_->describe()
                                    : QStringLiteral( "dialog=none" );
}

bool SMainWindow::recordingDialogGesture( const QString &gesture )
{
    if( !recordingProgressDialog_ ) return false;
    if( gesture == QLatin1String( "stop" ) )  { recordingProgressDialog_->pressStop(); return true; }
    if( gesture == QLatin1String( "close" ) ) { recordingProgressDialog_->close();     return true; }
    return false;
}

// The take ended (from the dialog, the record button, or a punch-out). The
// PLACEMENT already happened inside SAudioRecorder::stop() as one undo macro;
// there is nothing left to do here but the UI.
void SMainWindow::onRecordingFinished()
{
    if( SApplication::app().isRecordingActive() )
        SApplication::app().stopRecording();
    actRecord_->setIcon( QIcon( QPixmap( (const char **)recoff_xpm ) ) );
    if( projectRootWidget_ ) projectRootWidget_->update();
}

SMainWindow::SMainWindow()
    : QMainWindow(),
      currentProject_( 0 ),
      projectRootWidget_( NULL )
{
    TW_LOGD( "ui.shell", "*** SMainWindow built on %s at %s ***", __DATE__, __TIME__ );

    actPlay_ = new QAction( 
        QIcon( QPixmap( (const char **)playoff_xpm )),
        "Start playing",
        this);
    actPlay_->setShortcut(Qt::Key_Space);
    // actPlay_->setMenuText("Start");

    // Shift+Space (item o): resume from the CURRENT locator position, i.e.
    // Space's own behaviour before item o. No icon/menu entry of its own —
    // it is reached only through the shortcut, wired below like actGotoStart_.
    actPlayFromCurrent_ = new QAction( "Start playing from current position", this );
    actPlayFromCurrent_->setShortcut( Qt::SHIFT | Qt::Key_Space );

    actStop_ = new QAction(
        QIcon( QPixmap( (const char **)stopoff_xpm )),
        "Stop playing",
        this);
    // actStop_->setMenuText("Stop");
    /*new QAction( "Stop playing", QIcon( QPixmap( "images/player_stop.png" ) ),
                            "Stop", Qt::Key_0, this );*/

    // "0" / Home jump the global position to the start of the time range
    // (if one is set), otherwise to zero (item j).
    actGotoStart_ = new QAction( "Go to range start", this );
    actGotoStart_->setShortcuts( { QKeySequence( Qt::Key_0 ), QKeySequence( Qt::Key_Home ) } );

    // End jumps to the end of the time range (if one is set), otherwise to
    // the end of the project's arranged content (item j).
    actGotoEnd_ = new QAction( "Go to range end", this );
    actGotoEnd_->setShortcut( Qt::Key_End );

    actRecord_ = new QAction(
        QIcon( QPixmap( (const char **)recoff_xpm )),
        "Record",
        this);
    // Set keyboard shortcuts: Ctrl-R (Windows/Linux), Cmd-R (macOS), and numpad *
    actRecord_->setShortcut( Qt::CTRL | Qt::Key_R );
    // Note: macOS uses Cmd which Qt maps to Meta, but Qt::CTRL is more portable
    // To support Cmd-R on macOS, we could add: actRecord_->setShortcut( Qt::META | Qt::Key_R );
    // For now, Ctrl-R works on all platforms

    qTBTransport_ = new QToolBar( "Transport" /*, this*/ );
    qTBTransport_->setObjectName( "toolbar_transport" );
    /*
    actPlay_->addTo( qTBTransport );
    actStop_->addTo( qTBTransport );
    */
    qTBTransport_->addAction( actPlay_ );
    qTBTransport_->addAction( actStop_ );
    qTBTransport_->addAction( actRecord_ );

    // Where the playhead is and what the time selection spans (QBX-215),
    // right beside the controls that move the one and use the other. The
    // locator signals drive the position live; the range, tempo and ruler
    // mode are wired per project and per arranger (attachTransportReadout).
    transportReadout_ = new STransportReadout( this );
    transportReadout_->setObjectName( QStringLiteral( "transport_readout" ) );
    qTBTransport_->addWidget( transportReadout_ );
    QObject::connect( &SApplication::app(), &SApplication::globalLocatorMoved,
                      this, [this]( offset_t, offset_t ) {
                          refreshTransportReadout(); } );
    QObject::connect( &SApplication::app(), &SApplication::locatorAdvanced,
                      this, [this]( offset_t, offset_t ) {
                          refreshTransportReadout(); } );

    // Tempo (BPM) box next to the transport controls. Disabled until a project
    // is current; kept in sync both ways by syncPaletteToProject.
    tempoSpin_ = new QDoubleSpinBox( this );
    tempoSpin_->setDecimals( 3 );              // 3 digits after the decimal
    tempoSpin_->setRange( 1.0, 9999.999 );     // up to 4 digits before the decimal
    tempoSpin_->setKeyboardTracking( false );  // commit on Enter/focus-out
    tempoSpin_->setToolTip( "Tempo (BPM)" );
    tempoSpin_->setFocusPolicy(Qt::ClickFocus);
    tempoSpin_->setEnabled( false );           // enabled by syncPaletteToProject
    // A FIXED width (QBX-364). A spin box's hint already comes from its RANGE,
    // not its value, so it never moved; pinning it makes that a constraint
    // describeTransportRow() can read rather than a property of Qt's sizing.
    tempoSpin_->setObjectName( QStringLiteral( "tempo_box" ) );
    tempoSpin_->setFixedWidth( tempoSpin_->sizeHint().width() );
    qTBTransport_->addWidget( tempoSpin_ );
    QObject::connect( tempoSpin_, SIGNAL( valueChanged(double) ),
                      this, SLOT( onTempoSpinChanged(double) ) );
    // Return in the tempo box commits and then hands the keyboard back, so the
    // next transport/arranger key does not disappear into the spin box. The
    // "back" target is whoever had focus when the box took it — remembered here
    // because a FocusIn event does not carry the widget it came from.
    tempoSpin_->installEventFilter( this );
    QObject::connect( qApp, &QApplication::focusChanged, this,
                      [this]( QWidget *old, QWidget *now ) {
                          if( now == tempoSpin_ && old != tempoSpin_ )
                              tempoPrevFocus_ = old;
                      } );

    // Master level meter (proposal 34), right of the tempo box. It reads the
    // frozen pages of the component the engine plays — the same probe mechanism
    // the track heads use, so master and tracks are mutually consistent.
    qMasterMeter_ = new SLevelMeter( this );
    qMasterMeter_->setOrientation( Qt::Horizontal );
    // 96 px THROUGH THE WIDGET, not through its min/max: setLanes() runs on
    // every meterTick and re-applies the meter's own size constraints, which
    // used to drop a pin set from here. See SLevelMeter::setPinnedLength() --
    // this toolbar is where that was measured.
    qMasterMeter_->setPinnedLength( 96 );
    qMasterMeter_->setMeterLabel( QStringLiteral( "Master level" ) );
    qMasterMeter_->setObjectName( QStringLiteral( "master_meter" ) );
    qTBTransport_->addWidget( qMasterMeter_ );
    QObject::connect( &SApplication::app(), &SApplication::meterTick, this,
                      [this]( offset_t pos, qint64 nowMs, bool live ) {
                          if( !qMasterMeter_ || !qMasterMeter_->isVisible() ) return;
                          // Capped at the monitored pair, like a track head and
                          // like the device (proposal 36 B8): a toolbar row is
                          // the most space-constrained mount there is, and the
                          // master meter is the one place where "what leaves the
                          // building" and "what you hear" are the same question.
                          const int width = SApplication::app().masterChannels();
                          const int shown = qMin( width, SLevelMeter::MONITOR_LANES );
                          qMasterMeter_->setLanes( shown, width );
                          twLevelSampleSet s;
                          if( live && SApplication::app().masterLevel( pos, s, shown ) )
                              qMasterMeter_->pushLevel( s, nowMs );
                          else
                              qMasterMeter_->pushIdle( nowMs );
                      } );
    QObject::connect( &SApplication::app(), &SApplication::meterReset,
                      qMasterMeter_, &SLevelMeter::resetMeter );

    // A configured, expected-to-work output device failed to open (startup
    // probe or a failed Play) — see SApplication::notifyAudioOutputUnavailable.
    QObject::connect( &SApplication::app(), &SApplication::audioOutputDeviceFailed,
                      this, &SMainWindow::onAudioOutputDeviceFailed );

    // THE LATENCY READOUT (proposal 21 L5, design D5's "latency honesty").
    // Refreshed off meterTick because that is the one main-thread tick that
    // keeps running at a standing playhead and for a tail after a stop, so a
    // device opened by ARMING (with the transport stopped) is picked up
    // without another lifecycle edge. The text is only pushed when it CHANGES:
    // a QLabel::setText thirty times a second would repaint the toolbar for
    // nothing.
    qLatencyLabel_ = new QLabel( this );
    qLatencyLabel_->setObjectName( QStringLiteral( "latency_readout" ) );
    // ITS WIDTH IS RESERVED (QBX-364, the author: "0.0 ms" -> "15.3 ms" moved
    // everything right of it). The position readout's two halves, for the
    // same reason (see STransportReadout's constructor): fixed-width digits so
    // the glyphs hold still, and a minimum width that the widest plausible
    // reading -- four digits of milliseconds, ten seconds of round trip --
    // fits, measured as the label's own hint for that text. A minimum rather
    // than a fixed width: a longer reading grows the label once more rather
    // than being cut off.
    {
        QFont f = qLatencyLabel_->font();
        f.setFamily( QStringLiteral( "monospace" ) );
        f.setStyleHint( QFont::TypeWriter );
        qLatencyLabel_->setFont( f );
        qLatencyLabel_->setText( latencyText_( 9999.9 ) );
        qLatencyLabel_->setMinimumWidth( qLatencyLabel_->sizeHint().width() );
        qLatencyLabel_->setText( QStringLiteral( "\u21ba --" ) );
    }
    qTBTransport_->addWidget( qLatencyLabel_ );
    QObject::connect( &SApplication::app(), &SApplication::meterTick, this,
                      [this]( offset_t, qint64, bool ) {
                          if( !qLatencyLabel_ ) return;
                          SApplication &app = SApplication::app();
                          const QString full = app.latencyReport();
                          if( full == lastLatencyText_ ) return;
                          lastLatencyText_ = full;
                          const double rate = app.get303aEnvironment()
                                              && app.get303aEnvironment()->getSRate() > 0
                                                  ? app.get303aEnvironment()->getSRate()
                                                  : 48000.0;
                          const double rt =
                              1000.0 * (double) ( app.inputLatencyFramesProject()
                                                  + app.outputLatencyFramesProject() )
                              / rate;
                          showLatencyReading( rt, full );
                      } );

    addToolBar( Qt::TopToolBarArea, qTBTransport_ );

    QObject::connect( actPlay_, SIGNAL( triggered() ),
                      this, SLOT( startPlaying() ) );
    QObject::connect( actStop_, SIGNAL( triggered() ),
                      this, SLOT( stopPlaying() ) );
    QObject::connect( actRecord_, SIGNAL( triggered() ),
                      this, SLOT( onRecordTriggered() ) );

    // Register the goto-start/-end actions and Shift+Space on the window so
    // their shortcuts are active even though none has a toolbar/menu entry.
    addAction( actGotoStart_ );
    QObject::connect( actGotoStart_, SIGNAL( triggered() ),
                      this, SLOT( gotoRangeStart() ) );
    addAction( actGotoEnd_ );
    QObject::connect( actGotoEnd_, SIGNAL( triggered() ),
                      this, SLOT( gotoRangeEnd() ) );
    addAction( actPlayFromCurrent_ );
    QObject::connect( actPlayFromCurrent_, SIGNAL( triggered() ),
                      this, SLOT( startPlayingFromCurrent() ) );

    qFileMenu_ = new QMenu( "&File", this );
    qFileMenu_->setTearOffEnabled(true);
    qFileMenu_->addAction( "&New...", Qt::CTRL | Qt::Key_N, this, SLOT( fileNew() ) );
    qFileMenu_->addAction( "&Open...", this, SLOT( fileOpen() ) );
    qRecentMenu_ = qFileMenu_->addMenu( "Open &Recent" );
    updateRecentMenu();
    qFileMenu_->addAction( "&Save", Qt::CTRL | Qt::Key_S, this, SLOT( fileSave() ) );
    actSaveAs_ = qFileMenu_->addAction( "Save &as...", Qt::CTRL | Qt::SHIFT | Qt::Key_S, this, SLOT( fileSaveAs() ) );
    // Plan 59 V3 (QBX-360): a folder another user can open, and opening one
    // -- beside Save as, the other ways a project leaves or enters as files.
    qFileMenu_->addAction( "&Export Bundle...", this, SLOT( fileExportBundle() ) );
    qFileMenu_->addAction( "&Import Bundle...", this, SLOT( fileImportBundle() ) );
    // Plan 59 V4 (QBX-361): into the vault, a new folder named after it.
    qFileMenu_->addAction( "Import &Zip into Vault...", this, SLOT( fileImportZipIntoVault() ) );
    qFileMenu_->addAction( "Import F&older into Vault...", this,
                           SLOT( fileImportFolderIntoVault() ) );
    qFileMenu_->addSeparator();
    qFileMenu_->addAction( "&Render...", this, SLOT( onRenderTriggered() ) );
    qFileMenu_->addSeparator();
    // The per-SONG settings (QBX-326), the twin of Edit -> Options for what
    // travels with the project. Disabled with no project (syncPaletteToProject).
    actProjectSettings_ = qFileMenu_->addAction( "&Project Settings..." );
    // NoRole, or macOS takes it away: Qt's TextHeuristicRole gives any item
    // whose text contains "setting" the PreferencesRole and moves it into the
    // application menu, where it would collide with Options (Cmd-,).
    actProjectSettings_->setMenuRole( QAction::NoRole );
    actProjectSettings_->setEnabled( false );
    actProjectSettings_->setToolTip(
        "Settings that belong to this project and are saved with it: the "
        "auto-fade, the device rate, the record mode, snap, grid and ruler." );
    QObject::connect( actProjectSettings_, SIGNAL( triggered() ),
                      this, SLOT( openProjectSettings() ) );
    // Per project (QBX-296). The text carries the rate: syncPaletteToProject.
    actDeviceAtProjectRate_ = qFileMenu_->addAction( "Set Audio &Device to Project Rate" );
    actDeviceAtProjectRate_->setCheckable( true );
    actDeviceAtProjectRate_->setChecked( SProjectProps::deviceAtProjectRateDefault() );
    actDeviceAtProjectRate_->setToolTip(
        "On: the output device is switched to this project's sample rate, for "
        "every application on it, and gets its own rate back when the program "
        "quits. Off: the device keeps its own rate; playback is resampled and "
        "live monitoring is unavailable while the two rates differ." );
    QObject::connect( actDeviceAtProjectRate_, SIGNAL( triggered(bool) ),
                      this, SLOT( toggleDeviceAtProjectRate(bool) ) );
    qFileMenu_->addSeparator();
    qFileMenu_->addAction( "&Close", Qt::CTRL | Qt::Key_W, this, SLOT( fileClose() ) );
    qFileMenu_->addSeparator();
    qFileMenu_->addAction( "E&xit", Qt::CTRL | Qt::Key_Q, this, SLOT( fileExit() ) );
    menuBar()->addMenu( qFileMenu_ );

    QMenu *editMenu = new QMenu( "&Edit", this );
    editMenu->addAction( "&Undo", Qt::CTRL | Qt::Key_Z, this, SLOT( undo() ) );
    editMenu->addAction( "&Redo", Qt::CTRL | Qt::SHIFT | Qt::Key_Z, this, SLOT( redo() ) );
    editMenu->addSeparator();
    // AC-a3: QKeySequence::SelectAll is Ctrl-A / Cmd-A. See
    // selectAllInActiveArranger()'s own comment for why a focused piano roll
    // or QLineEdit is unaffected by this shortcut existing.
    editMenu->addAction( "Select &All", QKeySequence::SelectAll,
                         this, SLOT( selectAllInActiveArranger() ) );
    // Ctrl(Cmd)+Shift+A, explicit rather than a QKeySequence::StandardKey: Qt
    // only defines QKeySequence::Deselect on X11, and this must be the same
    // chord on every platform this app builds for. See
    // deselectAllInActiveArranger()'s own comment for why the piano roll is
    // unaffected by this shortcut existing.
    editMenu->addAction( "Select &None",
                         QKeySequence( Qt::CTRL | Qt::SHIFT | Qt::Key_A ),
                         this, SLOT( deselectAllInActiveArranger() ) );
    editMenu->addSeparator();
    // CLEAN UP TAKES (plan 53 §6.3, QBX-195). In Edit rather than in a Takes
    // menu of its own: there is no Takes menu, and one command does not earn
    // one -- this sits with the other things that act on what is selected.
    // Its SCOPE follows the selection (selected clips, or the whole project
    // when nothing is selected), which is why there is one item here and not
    // two; the dialog says which it is about before anything happens.
    editMenu->addAction( "Clean up &takes...", this,
                         SLOT( cleanupTakesFromMenu() ) );
    // PURGE UNUSED CLIPS (QBX-319), beside Clean up takes: the other command
    // that removes what the project carries and nothing plays. Greyed when
    // there is nothing to purge, decided on aboutToShow (see the member).
    editMenu_ = editMenu;
    actPurgeUnusedClips_ = editMenu->addAction(
        tr( "&Purge unused clips..." ), this,
        SLOT( purgeUnusedClipsFromMenu() ) );
    actPurgeUnusedClips_->setEnabled( false );
    connect( editMenu, &QMenu::aboutToShow, this,
             &SMainWindow::refreshPurgeUnusedClipsEnabled_ );
    editMenu->addSeparator();
    // THE SOLO INDICATOR'S COMMAND (QBX-257). On the menu as well as on the
    // status-bar badge: the badge is a mouse target that only exists while a
    // solo is engaged, and a command reachable only there is neither
    // keyboard-reachable nor scriptable. Disabled until a solo is in force --
    // refreshSoloIndicator() owns that, from the one predicate.
    actClearSolos_ = editMenu->addAction( tr( "Clear all &solos" ), this,
                                          SLOT( clearAllSolos() ) );
    actClearSolos_->setEnabled( false );
    // ...and the record-arm badge's command, for the same reasons one flag
    // over. Since QBX-260 an arm is also what opens an input and takes an
    // instrument live, so "disarm everything" is the one gesture that puts a
    // project back to silence without hunting for the lanes.
    actDisarmAll_ = editMenu->addAction( tr( "&Disarm all tracks" ), this,
                                         SLOT( disarmAllTracks() ) );
    actDisarmAll_->setEnabled( false );
    editMenu->addSeparator();
    // QBX-295: the platform's own Preferences binding (Cmd-, on macOS) plus
    // Ctrl+, everywhere, and an explicit role, so on macOS the item lands in
    // the application menu as Settings... instead of depending on Qt's guess
    // from the label.
    QAction *actOptions = editMenu->addAction( "&Options...", this,
                                               SLOT( showOptionsDialog() ) );
    actOptions->setObjectName( QStringLiteral( "options" ) );
    actOptions->setMenuRole( QAction::PreferencesRole );
    QList<QKeySequence> optionKeys =
        QKeySequence::keyBindings( QKeySequence::Preferences );
    const QKeySequence ctrlComma( Qt::CTRL | Qt::Key_Comma );
    if( !optionKeys.contains( ctrlComma ) ) optionKeys.append( ctrlComma );
    actOptions->setShortcuts( optionKeys );
    menuBar()->addMenu( editMenu );

    buildPaletteToolbar();

    qTestMenu_ = new QMenu( "&Test", this );
    qTestMenu_->setTearOffEnabled(true);
    qTestMenu_->addAction( "&Run Test Sequence...", this, SLOT( runTestSequence() ) );
    qTestMenu_->addAction( "&Volume Burst (track 0)", this, SLOT( runVolumeBurst() ) );
    qTestMenu_->addAction( "Test &Render...", this, SLOT( runTestRender() ) );
    qTestMenu_->addAction( "Set &Time Selection (first half)", this, SLOT( runSetTimeSelection() ) );
    qTestMenu_->addAction( "Save/&Load Round-trip", this, SLOT( runSaveLoadTest() ) );
    qTestMenu_->addAction( "&Group Track Test (tree + undo)", this, SLOT( runGroupTrackTest() ) );
    qTestMenu_->addAction( "Re&order Track Test (exact slot)", this, SLOT( runReorderTrackTest() ) );
    qTestMenu_->addAction( "&Nest Track 1 Under 0 (persist)", this, SLOT( runGroupPersist() ) );
    qTestMenu_->addAction( "Undoable Remo&ve Test (subtree)", this, SLOT( runUndoRemoveTest() ) );
    // The "Set Clip Stretch/Pitch..." prompts that used to live here are gone
    // (proposal 31): the clip properties panel is the numeric-entry surface,
    // and it edits the whole selection through undoable actions. The stretch
    // prompt in particular wrote cut->setStretch() directly — the last
    // per-clip property mutation in the app that bypassed SAction.
    menuBar()->addMenu( qTestMenu_ );

    buildStatusBar();

    // The permanent central widget (see centralHost_ in the header). Installed
    // BEFORE any dock, and never replaced: projects swap their view shell in
    // and out of it, so the dock sizes never see a window without a centre.
    centralHost_ = new QStackedWidget( this );
    centralHost_->setSizePolicy( QSizePolicy::Expanding, QSizePolicy::Expanding );
    setCentralWidget( centralHost_ );

    // Create the persistent extern file list dock. It outlives any single project;
    // its content is managed by setProject() called from createDocksToolbars.
    qDockExternFileList_ = new QDockWidget( tr( "Extern file list" ), this );
    qDockExternFileList_->setObjectName( "dock_extern_file_list" );

    // The dock holds a CONTAINER: the self-contained banner on top, the list
    // below. The banner cannot live inside SExternFileList — that is a
    // QTreeWidget in app_model, a layer that may include no other app module
    // (tools/check_layering.py, APP_DEPS['model'] == set()) and therefore has
    // no way to reach the copy helper the button needs.
    {
        QWidget *container = new QWidget( qDockExternFileList_ );
        QVBoxLayout *vb = new QVBoxLayout( container );
        vb->setContentsMargins( 0, 0, 0, 0 );
        vb->setSpacing( 0 );

        selfContainedBanner_ = new QFrame( container );
        selfContainedBanner_->setObjectName( "banner_not_self_contained" );
        // A WARNING, not an error: a project referencing a shared sample
        // library is a perfectly reasonable way to work. What it is not is
        // portable, and that is what the banner says.
        selfContainedBanner_->setStyleSheet(
            "QFrame#banner_not_self_contained {"
            "  background: palette(alternate-base);"
            "  border-bottom: 1px solid palette(mid); }" );
        QVBoxLayout *bl = new QVBoxLayout( selfContainedBanner_ );
        bl->setContentsMargins( 6, 6, 6, 6 );
        bl->setSpacing( 4 );
        selfContainedLabel_ = new QLabel( selfContainedBanner_ );
        selfContainedLabel_->setWordWrap( true );
        bl->addWidget( selfContainedLabel_ );
        QPushButton *collect =
            new QPushButton( tr( "Make self-contained" ), selfContainedBanner_ );
        collect->setToolTip(
            tr( "Copy every file this project uses from outside its folder -- "
                "vault items and sampler sources included -- into "
                "<project folder>/media/ and point the project at the copies, "
                "so the whole project travels as one folder. Undoable." ) );
        bl->addWidget( collect, 0, Qt::AlignLeft );
        connect( collect, &QPushButton::clicked,
                 this, &SMainWindow::makeSelfContained_ );
        // D7 (plan 59 V4, QBX-361): per OLD outside file, into the vault (and
        // referenced there) or into the project -- one undo step.
        convertOutsideButton_ =
            new QPushButton( tr( "Convert outside files..." ), selfContainedBanner_ );
        convertOutsideButton_->setToolTip(
            tr( "For each file this project names by its place outside the project "
                "folder: add it to your vault and refer to it there, or copy it into "
                "the project folder. Undoable." ) );
        bl->addWidget( convertOutsideButton_, 0, Qt::AlignLeft );
        connect( convertOutsideButton_, &QPushButton::clicked, this, [this]() {
            svaultentryui::convertOutsideFiles( this, currentProject_ );
            updateWindowTitle();
            refreshSelfContainedBanner_();
        } );
        selfContainedBanner_->hide();

        vb->addWidget( selfContainedBanner_ );
        externFileList_ = new SExternFileList( container, nullptr );
        vb->addWidget( externFileList_, 1 );
        qDockExternFileList_->setWidget( container );
    }
    addDockWidget( Qt::LeftDockWidgetArea, qDockExternFileList_ );
    // The list only ANNOUNCES the request (app/model may not reach any other
    // app module); the shell owns the docks and the current project.
    connect( externFileList_, &SExternFileList::unusedRecordingsRequested,
             this, &SMainWindow::showUnusedRecordings );
    // A ZIP DROPPED ON THE LIST is imported into the project (QBX-373, shell
    // inv. 89): the list asks this hook, it knows no archive itself.
    externFileList_->setDropHook( [this]( const QMimeData *mime, bool commit ) {
        return sarchivedrop::dropOnProject( this, mime, commit );
    } );
    // "Add to vault..." on a clip's file (plan 59 V4, QBX-361).
    connect( externFileList_, &SExternFileList::addToVaultRequested, this,
             [this]( const QString &path ) {
                 svaultentryui::addFileToVault( this, path );
                 updateWindowTitle();
                 refreshSelfContainedBanner_();
             } );

    // The track detail panel, docked directly BELOW the extern file list in the
    // same left area. It used to be a child of the arranger's track-control
    // column; as a dock it is persistent (project-independent) and the user can
    // move, float or close it. attachTrackDetail() wires it to a project's mixer.
    qDockTrackDetail_ = new QDockWidget( tr( "Track Detail" ), this );
    qDockTrackDetail_->setObjectName( "dock_track_detail" );
    trackDetailPanel_ = new STrackDetailPanel( qDockTrackDetail_ );
    qDockTrackDetail_->setWidget( trackDetailPanel_ );
    addDockWidget( Qt::LeftDockWidgetArea, qDockTrackDetail_ );
    splitDockWidget( qDockExternFileList_, qDockTrackDetail_, Qt::Vertical );

    // The log dock (proposal 24). Hidden on a first run; from then on
    // restoreState() honours whatever the user left it as, keyed by objectName.
    // visibilityChanged drives the model's drain timer, so a closed log costs
    // nothing at all.
    qDockLog_ = new QDockWidget( tr( "Log" ), this );
    qDockLog_->setObjectName( "dock_log" );
    logView_ = new SLogView( qDockLog_ );
    qDockLog_->setWidget( logView_ );
    addDockWidget( Qt::BottomDockWidgetArea, qDockLog_ );
    qDockLog_->hide();
    connect( qDockLog_, &QDockWidget::visibilityChanged,
             logView_, &SLogView::setLive );

    // The clip properties dock (proposal 31) — ONE window for the whole app.
    // Like the log dock it is hidden on a first run and its objectName is what
    // makes restoreState() bring back whatever the user left it as (docked
    // area, floating, floating geometry, visibility), so it needs no settings
    // key. Created HERE, in the ctor, because restoreWindowLayout() runs later
    // and can only restore docks that already exist.
    qDockClipProps_ = new QDockWidget( tr( "Clip Properties" ), this );
    qDockClipProps_->setObjectName( "dock_clip_properties" );
    clipPropsPanel_ = new SClipPropertiesPanel( qDockClipProps_ );
    qDockClipProps_->setWidget( clipPropsPanel_ );
    addDockWidget( Qt::RightDockWidgetArea, qDockClipProps_ );
    qDockClipProps_->hide();

    // THE UNUSED RECORDINGS DOCK (plan 53 §6.3, P6 / QBX-184). Created in the
    // ctor like every other one (inv. 4: restoreState() can only place docks
    // that already exist), bottom area, hidden on a first run, placed
    // thereafter entirely by `ui/windowState` -- so no settings key of its own.
    //
    // IT IS NOT ON destroyDocksToolbars()'s DETACH LIST, and that is a property
    // rather than an omission: it holds only strings, never a pointer into the
    // project, so there is nothing to dereference after closeProject() deletes
    // it. The mixer pane needs the detach precisely because it does hold
    // tracks (inv. 61).
    //
    // "UNUSED FILES" SINCE QBX-374 (inv. 90): it lists the media-folder files
    // nothing uses as well as recordings. The objectName stays the old one,
    // because it is the key ui/windowState places the dock by.
    qDockUnusedRecordings_ = new QDockWidget( tr( "Unused files" ), this );
    qDockUnusedRecordings_->setObjectName( "dock_unused_recordings" );
    unusedRecordingsView_ = new SUnusedRecordingsView( qDockUnusedRecordings_ );
    qDockUnusedRecordings_->setWidget( unusedRecordingsView_ );
    addDockWidget( Qt::BottomDockWidgetArea, qDockUnusedRecordings_ );
    qDockUnusedRecordings_->hide();
    // The dock accumulates the SESSION's skipped lanes, so it listens to the
    // same signal the status-bar line does -- it just asks the recorder for
    // more detail than that line needs.
    QObject::connect( &SApplication::app(),
                      SIGNAL( recordingLanesSkipped( int, const QString & ) ),
                      unusedRecordingsView_,
                      SLOT( onRecordingLanesSkipped( int, const QString & ) ) );
    // ...and its "Clean up takes..." button runs the SAME gesture the Edit
    // menu's item runs (QBX-195). The dock stays read-only: it asks, the shell
    // acts, and there is one confirmation and one undo step rather than two.
    QObject::connect( unusedRecordingsView_,
                      &SUnusedRecordingsView::cleanupRequested,
                      this, &SMainWindow::cleanupTakesFromMenu );

    // The event editor dock (proposal 37 P4) — the fifth dock, BOTTOM, tabified
    // with the Log so the two share the strip under the arranger. Created here
    // in the ctor for the same reason every other dock is (shell CONTRACT
    // inv. 4: restoreWindowLayout() runs later and can only restore docks that
    // already exist), and hidden on a first run.
    qDockEventEditor_ = new QDockWidget( tr( "Event Editor" ), this );
    qDockEventEditor_->setObjectName( "dock_event_editor" );
    eventEditor_ = new SEventEditorDock( qDockEventEditor_ );
    qDockEventEditor_->setWidget( eventEditor_ );
    addDockWidget( Qt::BottomDockWidgetArea, qDockEventEditor_ );
    tabifyDockWidget( qDockLog_, qDockEventEditor_ );
    qDockEventEditor_->hide();
    // QBX-434: closing the editor (or tabbing another dock over it) is an
    // exit for the keyboard audition. Connected after the initial hide().
    connect( qDockEventEditor_, &QDockWidget::visibilityChanged,
             this, &SMainWindow::onEventEditorVisibility );
    // ...and the audition's hint ("Nothing sounds: ...") goes to the status
    // bar, like every other transient hint.
    if( SKeyAudition *a = SApplication::app().keyAudition() )
        connect( a, &SKeyAudition::hint, this,
                 [this]( const QString &text ) { postHint( text, 4000 ); } );

    // The virtual keyboard (proposal 37 6.3). Bottom as well, beside the
    // editor. It inserts notes at the locator through `add-note` and is the
    // headless note source behind the `virtual-key` verb.
    qDockVirtualKeys_ = new QDockWidget( tr( "Virtual Keyboard" ), this );
    qDockVirtualKeys_->setObjectName( "dock_virtual_keyboard" );
    virtualKeys_ = new SVirtualKeyboardDock( qDockVirtualKeys_ );
    qDockVirtualKeys_->setWidget( virtualKeys_ );
    addDockWidget( Qt::BottomDockWidgetArea, qDockVirtualKeys_ );
    tabifyDockWidget( qDockEventEditor_, qDockVirtualKeys_ );
    qDockVirtualKeys_->hide();

    // The media browser (proposal 38 gate 2) — the SEVENTH dock, RIGHT,
    // tabified with Clip Properties (AC-e1, 2026-08-21 — it was LEFT and
    // hidden by default; only the DEFAULT moved, see below). Created here in
    // the ctor for the reason every dock above is (shell CONTRACT inv. 4),
    // and persisted entirely by its objectName through the existing
    // ui/windowState blob — dock layout stays PER-USER, not per-project; a
    // requester assumption that it was remembered per project is wrong and
    // is left as-is by design, see the PR. Tabified rather than split: both
    // panels are consulted occasionally (properties of a selected clip, a
    // sample being browsed for) rather than watched continuously, so sharing
    // one strip costs nothing either loses by not being permanently visible.
    //
    // Constructing it contacts NOTHING: a media source is registered (which
    // does no I/O) and opened when it is SELECTED, so a dock remembering a
    // dead server costs a banner at the next click rather than a hang at
    // launch (design §B.4).
    qDockMediaBrowser_ = new QDockWidget( tr( "Media Browser" ), this );
    qDockMediaBrowser_->setObjectName( "dock_media_browser" );
    mediaBrowser_ = new SMediaBrowserPanel( qDockMediaBrowser_ );
    // The Vault view's trash items on the rows' context menu (QBX-370).
    svaultbrowsermenu::install( mediaBrowser_ );
    // "Build drum kit from folder" on local folder rows (QBX-351 stage 3).
    sdrumkitui::installBrowserMenu( mediaBrowser_ );
    qDockMediaBrowser_->setWidget( mediaBrowser_ );
    // "Add to vault…" / "Import into vault…" on local rows (plan 59 V4,
    // QBX-361), a provider on the rows' context menu (mediabrowser item 13).
    svaultentrybrowsermenu::install( mediaBrowser_ );
    addDockWidget( Qt::RightDockWidgetArea, qDockMediaBrowser_ );
    tabifyDockWidget( qDockClipProps_, qDockMediaBrowser_ );
    // Visible by default on a FIRST run (no ui/windowState stored yet) — AC-e1.
    // On any LATER run restoreWindowLayout()'s restoreState() call (below,
    // after every dock exists) honours whatever the user left it as, exactly
    // as every other dock's "hidden on a first run" comment already promises;
    // this is the same mechanism, just defaulting the other way. Suppressed
    // under --test-case (proposal 38 trap T10): a headless qxa run must not
    // start showing a window it did not show before, and
    // SPluginNativeEditor::restoreOpenEditors() (called from openProject(),
    // gated the same way) is the existing precedent for suppressing a
    // first-run-shaped default under "not a --test-case run" rather than
    // under whether a layout was stored.
    if( SApplication::app().isTestCaseMode() )
        qDockMediaBrowser_->hide();

    // --- THE NINTH DOCK: the mixer pane (proposal 48 M1 / D10) -------------
    // Bottom area, HIDDEN on a first run -- a mixer is not what a new user
    // needs on screen before they have a track -- and thereafter placed
    // entirely by `ui/windowState`, like every other dock. No settings key of
    // its own for visibility.
    qDockMixer_ = new QDockWidget( tr( "Mixer" ), this );
    qDockMixer_->setObjectName( "dock_mixer" );
    mixerPane_ = new SMixerPane( qDockMixer_ );
    qDockMixer_->setWidget( mixerPane_ );
    addDockWidget( Qt::BottomDockWidgetArea, qDockMixer_ );
    tabifyDockWidget( qDockLog_, qDockMixer_ );
    qDockMixer_->hide();

    // The FEEL FLOW PUPPET (proposal 40 M3e AC 5) -- the EIGHTH dock. Created
    // here in the ctor for the reason every dock above is (shell CONTRACT
    // inv. 4 fixes the restore order, and restoreState() can only place docks
    // that already exist), persisted entirely by its objectName through the
    // existing ui/windowState blob, and HIDDEN on a first run: it is a lab
    // instrument for a feature under development, not something every user
    // should meet on launch. Under --test-case it is hidden as well, the media
    // browser's own rule (trap T10) -- a headless run must not start showing a
    // window it did not show before. Note the main window is never shown at
    // all in a --test-case run, so this is belt AND braces; the verb's PNG
    // grab builds its own parentless instance rather than touching this one.
    qDockFeelFlowPuppet_ = new QDockWidget( tr( "Feel Flow Puppet" ), this );
    qDockFeelFlowPuppet_->setObjectName( "dock_feel_flow_puppet" );
    feelFlowPuppet_ = new SFeelFlowPuppetWidget( qDockFeelFlowPuppet_ );
    qDockFeelFlowPuppet_->setWidget( feelFlowPuppet_ );
    addDockWidget( Qt::RightDockWidgetArea, qDockFeelFlowPuppet_ );
    tabifyDockWidget( qDockMediaBrowser_, qDockFeelFlowPuppet_ );
    qDockFeelFlowPuppet_->hide();

    // The pump. meterTick is the one main-thread tick that keeps running at a
    // standing playhead and for a tail after a stop (proposal 34), which is
    // exactly what an animation driven BY POSITION needs -- and it is the same
    // tick the Feel Flow panel's own readouts ride. A HIDDEN dock does no work
    // at all: the visibility check comes first, before any model read.
    QObject::connect( &SApplication::app(), &SApplication::meterTick, this,
                      [this]( offset_t pos, qint64, bool ) {
                          updateFeelFlowPuppet_( pos );
                      } );

    // Proposal 38 gate 3: a deferred `media:` drop has things to say -- it is
    // fetching, it could not fetch, the target track went away, the project is
    // unsaved so the clip references a machine-local cache. app/media is
    // app_core and owns no widget by contract, so the status line is a HOOK,
    // installed here because this is where the status bar is. A message with
    // nowhere to go is dropped, never queued.
    smediadrop::setStatusHook( [ this ]( const QString &message ) {
        statusBar()->showMessage( message, 6000 );
    } );

    // QBX-302: a plugin re-scan that re-attached inserts says so (the startup
    // scan re-attaches silently and never emits this).
    // QBX-176: A REFUSED EDIT IS SAID, on the transient status line. The
    // history is the app's and outlives this window; the connection dies with
    // the window (context object `this`).
    if( SActionHistory *hist = SApplication::app().actionHistory() )
        QObject::connect( hist, &SActionHistory::refusalAnnounced,
                          this, &SMainWindow::onActionRefused );

    QObject::connect( &SApplication::app(), &SApplication::latePluginsReattached,
                      this, [ this ]( const QString &notice ) {
                          statusBar()->showMessage( notice, 10000 );
                      } );

    // View menu — built here rather than in the menu block above because it
    // needs the docks to exist for their toggleViewAction()s.
    QMenu *viewMenu = new QMenu( tr( "&View" ), this );
    QAction *actLog = qDockLog_->toggleViewAction();
    actLog->setText( tr( "&Log" ) );
    actLog->setShortcut( Qt::CTRL | Qt::SHIFT | Qt::Key_L );
    viewMenu->addAction( actLog );
    QAction *actFiles = qDockExternFileList_->toggleViewAction();
    actFiles->setText( tr( "&Extern file list" ) );
    viewMenu->addAction( actFiles );
    QAction *actDetail = qDockTrackDetail_->toggleViewAction();
    actDetail->setText( tr( "&Track detail" ) );
    viewMenu->addAction( actDetail );
    // The toggle carries NO shortcut: F2 is a separate action below, because it
    // must show+raise+focus rather than blind-toggle a dock that may be buried
    // in a tab group.
    QAction *actProps = qDockClipProps_->toggleViewAction();
    actProps->setText( tr( "Clip &properties" ) );
    viewMenu->addAction( actProps );
    QAction *actEvents = qDockEventEditor_->toggleViewAction();
    actEvents->setText( tr( "&Event editor" ) );
    actEvents->setShortcut( Qt::CTRL | Qt::SHIFT | Qt::Key_E );
    viewMenu->addAction( actEvents );
    QAction *actKeys = qDockVirtualKeys_->toggleViewAction();
    actKeys->setText( tr( "Virtual &keyboard" ) );
    viewMenu->addAction( actKeys );
    // No shortcut in the MVP (design §B.4): every free Ctrl+Shift letter that
    // reads as "media" is already taken or ambiguous, and a binding nobody
    // chose is worse than none.
    QAction *actMixer = qDockMixer_->toggleViewAction();
    actMixer->setText( tr( "Mi&xer" ) );
    // WINDOW-scoped, and checked against the two bindings that already own a
    // bare letter: the event editor's Q (quantize) and the virtual keyboard's
    // note keys. Ctrl+Shift+M collides with neither -- `fix/editor-ui-and-
    // shortcuts` is the precedent for checking rather than assuming.
    actMixer->setShortcut( QKeySequence( QStringLiteral( "Ctrl+Shift+M" ) ) );
    viewMenu->addAction( actMixer );

    QAction *actMedia = qDockMediaBrowser_->toggleViewAction();
    actMedia->setText( tr( "&Media browser" ) );
    viewMenu->addAction( actMedia );
    // No shortcut, for the media browser's own reason: a binding nobody chose
    // is worse than none, and this is a lab instrument besides.
    QAction *actPuppet = qDockFeelFlowPuppet_->toggleViewAction();
    actPuppet->setText( tr( "Feel Flow &puppet" ) );
    viewMenu->addAction( actPuppet );
    // THE NINTH DOCK HAD NO MENU ENTRY AT ALL (QBX-197). It is created hidden,
    // so before this the only ways in were QMainWindow's own dock-area context
    // menu and the resources window's item -- and retiring SCleanupDialog
    // pointed that item here, which would have made one obscure route the main
    // one. No shortcut, for the reason the mixer's comment gives: a binding
    // nobody chose is worse than none.
    QAction *actUnused = qDockUnusedRecordings_->toggleViewAction();
    actUnused->setText( tr( "&Unused files" ) );   // QBX-374, inv. 90
    viewMenu->addAction( actUnused );
    actUnusedFiles_ = actUnused;
    menuBar()->insertMenu( qTestMenu_->menuAction(), viewMenu );

    // F2 (default) opens the clip properties panel. There is no keybinding UI,
    // so the sequence is read once from SSettings — making it a DEFAULT rather
    // than a constant. An unparseable string yields a null QKeySequence, which
    // simply leaves the action unbound (menu item still works).
    actClipProps_ = new QAction( tr( "Clip properties" ), this );
    actClipProps_->setShortcut( QKeySequence::fromString(
        SSettings::instance()
            .value( SOpt::ShortcutClipProperties,
                    SOpt::def( SOpt::ShortcutClipProperties ) ).toString() ) );
    connect( actClipProps_, &QAction::triggered,
             this, &SMainWindow::showClipProperties );
    addAction( actClipProps_ );   // window-wide, no menu home (cf. actGotoStart_)

    // NOTE: window geometry/state restore deliberately does NOT happen here.
    // The saved state describes a window that includes the project's central
    // widget; restoring it before that widget exists (it is only created once
    // a project is opened) freezes the QMainWindow layout at the tiny pre-show
    // size. main() calls restoreWindowLayout() after openMostRecent().

    // --- window-layout persistence (proposal 46 M1/M2) --------------------
    //
    // aboutToQuit is the BELT-AND-BRACES net: closeEvent() is the ordinary
    // route and saves first (setting layoutFrozen_, which makes this a
    // no-op), but a quit that never closes the window — a session logout, the
    // macOS dock menu — reaches only this. It is emitted from inside exec(),
    // while this window is still alive.
    connect( qApp, &QCoreApplication::aboutToQuit,
             this, [this] { saveWindowLayout(); } );

    // ...and the autosave timer, because a SEPARATOR DRAG EMITS NO SIGNAL.
    // QMainWindow has no layout-changed notification of any kind, so there is
    // nothing to connect to and a timer is the only thing standing between a
    // crash (or a force-quit) and the whole session's layout work. The write
    // is skipped when the blob is unchanged, so an idle session costs one
    // saveState() every two minutes and no INI write at all.
    //
    // Not started under --test-case: `ctest -j4` is four processes sharing one
    // smaragd.ini, and saveWindowLayout() would refuse anyway.
    if( !SApplication::app().isTestCaseMode() ) {
        layoutSaveTimer_ = new QTimer( this );
        layoutSaveTimer_->setInterval( 120000 );
        connect( layoutSaveTimer_, &QTimer::timeout,
                 this, [this] { saveWindowLayout(); } );
        layoutSaveTimer_->start();
    }

    // Measure and cache audio device latencies on startup
    // (done after UI is built, will show modal dialog if needed)
    QTimer::singleShot( 100, this, &SMainWindow::measureAudioLatenciesIfNeeded );
}

// Build the status bar. The left area is used for transient showMessage()
// notices (saves, test results, …); the permanent right area carries a mode
// indicator that reflects the active editing gesture (slip, time-stretch, …).
void SMainWindow::setLogDockVisible( bool visible )
{
    if( !qDockLog_ ) return;
    qDockLog_->setVisible( visible );
    // setVisible() emits visibilityChanged, which drives the drain timer — but
    // only when the window itself is shown. In a headless test the dock is
    // never "visible" to Qt, so tell the view directly.
    if( logView_ ) logView_->setLive( visible );
}

int SMainWindow::logViewBacklog() const
{
    return logView_ ? logView_->backlog() : 0;
}

int SMainWindow::logViewRows() const
{
    return logView_ ? logView_->displayedRows() : 0;
}

qint64 SMainWindow::logViewWorstDrainMs() const
{
    return logView_ ? logView_->worstDrainMs() : 0;
}

void SMainWindow::logViewResetDrainStats()
{
    if( logView_ ) logView_->resetDrainStats();
}

void SMainWindow::buildStatusBar()
{
    modeLabel_ = new QLabel( this );
    modeLabel_->setMinimumWidth( 100 );
    statusBar()->addPermanentWidget( modeLabel_ );

    QObject::connect( &SApplication::app(), SIGNAL( statusModeChanged( const QString & ) ),
                      this, SLOT( onStatusModeChanged( const QString & ) ) );
    onStatusModeChanged( SApplication::app().getStatusMode() );

    // A SKIPPED RECORDING LANE IS SAID OUT LOUD (plan 53 B6, QBX-164). The
    // status bar and not a dialog: there is one notice per pass but a pass can
    // skip several lanes for the same reason, and a modal would also be a
    // headless hang. `modeLabel_` is NOT the place -- that is the mixer view's
    // hover/drag mode line and would fight with it -- so this goes to the
    // transient message area, the same one "Saved %1" uses.
    QObject::connect( &SApplication::app(),
                      SIGNAL( recordingLanesSkipped( int, const QString & ) ),
                      this,
                      SLOT( onRecordingLanesSkipped( int, const QString & ) ) );

    // Q11's landing feedback, through the same transient message area and for
    // the same reasons.
    QObject::connect( &SApplication::app(),
                      SIGNAL( takesLanded( int, int, bool ) ),
                      this, SLOT( onTakesLanded( int, int, bool ) ) );
    // Proposal 58 answer 11, through the same transient message area.
    QObject::connect( &SApplication::app(),
                      SIGNAL( recordedIntoArrangements( const QString & ) ),
                      this, SLOT( onRecordedIntoArrangements( const QString & ) ) );

    // THE SOLO INDICATOR (QBX-257), its own permanent widget for the reasons
    // the two notes above give: modeLabel_ belongs to the mixer view's
    // hover/drag mode and the message area is for notices that pass.
    //
    // The BADGE and the MENU ITEM trigger the same QAction, so there is one
    // owner of the enabled state and the two cannot drift. The menus are
    // built before this (see the ctor), so actClearSolos_ already exists.
    soloIndicator_ = new SSoloIndicator( this );
    statusBar()->addPermanentWidget( soloIndicator_ );
    QObject::connect( soloIndicator_, &QToolButton::clicked, this,
                      [this] {
                          if( actClearSolos_ ) actClearSolos_->trigger();
                      } );

    // THE RECORD-ARM BADGE, asked for beside the solo one. Added AFTER it, so
    // the permanent-widget order on screen is solo then arm and the describe
    // seam's field order matches what the user sees.
    armIndicator_ = new SArmIndicator( this );
    statusBar()->addPermanentWidget( armIndicator_ );
    QObject::connect( armIndicator_, &QToolButton::clicked, this,
                      [this] {
                          if( actDisarmAll_ ) actDisarmAll_->trigger();
                      } );
}

// Point the indicator at the current project. THREE things change what it
// says and each has to be heard: a solo flag moving in any root
// (soloSetChanged -- said in BOTH scopes, which is why QBX-257 added it), the
// SCOPE changing (soloTopologyChanged, which setSoloScope emits), and the
// user switching tabs, since the root ON SCREEN is what decides whether the
// badge has to name where the solo is.
void SMainWindow::attachStatusIndicators_()
{
    SProject *proj = SApplication::app().getCurrentProject();

    QObject::disconnect( soloSetConn_ );
    soloSetConn_ = QMetaObject::Connection();
    QObject::disconnect( soloScopeConn_ );
    soloScopeConn_ = QMetaObject::Connection();
    if( proj ) {
        soloSetConn_ = connect( proj, &SProject::soloSetChanged,
                                this, &SMainWindow::refreshSoloIndicator );
        soloScopeConn_ = connect( proj, &SProject::soloTopologyChanged,
                                  this, &SMainWindow::refreshSoloIndicator );
    }
    // The tabs outlive every project, so this one is wired once -- and it
    // moves BOTH badges, because the root on screen is what decides whether
    // either of them has to name where.
    if( viewTabs_ && !soloTabsConn_ )
        soloTabsConn_ = connect( viewTabs_, &SViewTabs::activeRootChanged, this,
                                 [this]( SObject * ) {
                                     refreshSoloIndicator();
                                     refreshArmIndicator();
                                 } );

    // THE ARM SET MOVES THROUGH ONE CHOKEPOINT and SApplication outlives every
    // project, so this is wired once too and needs no per-project re-wiring:
    // `arm-track` is the only writer of the flag and it ends in
    // liveLanesChanged(). See the header for why the signal says "may".
    if( !armSetConn_ )
        armSetConn_ = connect( &SApplication::app(),
                               &SApplication::liveLanesMayHaveChanged,
                               this, &SMainWindow::refreshArmIndicator );

    statusIndicatorsAttached_ = ( proj != nullptr );
    refreshSoloIndicator();
    refreshArmIndicator();
}

void SMainWindow::refreshSoloIndicator()
{
    if( !soloIndicator_ ) return;
    // THE APP's project, not currentProject_: a scripted run sets the project
    // on SApplication directly and never through this window.
    SProject *proj = SApplication::app().getCurrentProject();
    SObject *activeRoot = viewTabs_ ? viewTabs_->activeRoot() : nullptr;
    // The master's label is read from the TAB BAR rather than spelled again
    // here, because the badge's job is to send the user to a tab: the two
    // words have to be the same word. installMasterEditor_ puts it there.
    QString masterLabel = viewTabs_ ? viewTabs_->tabNames().value( 0 )
                                    : QString();
    if( masterLabel.isEmpty() ) masterLabel = tr( "Arrangement" );
    soloIndicator_->refresh( proj, activeRoot, masterLabel );
    if( actClearSolos_ ) actClearSolos_->setEnabled( soloIndicator_->inForce() );
}

void SMainWindow::refreshArmIndicator()
{
    if( !armIndicator_ ) return;
    // Read the same three things from the same places as the solo badge: a
    // second spelling of "which project, which root, what is the master
    // called" is a second chance for the two badges to disagree about where a
    // lane lives.
    SProject *proj = SApplication::app().getCurrentProject();
    SObject *activeRoot = viewTabs_ ? viewTabs_->activeRoot() : nullptr;
    QString masterLabel = viewTabs_ ? viewTabs_->tabNames().value( 0 )
                                    : QString();
    if( masterLabel.isEmpty() ) masterLabel = tr( "Arrangement" );
    armIndicator_->refresh( proj, activeRoot, masterLabel );
    if( actDisarmAll_ ) actDisarmAll_->setEnabled( armIndicator_->inForce() );
}

/**
 * RELEASE EVERY SOLO IN THE PROJECT, as ONE undo step.
 *
 * ONE set-track-solo PER SOLOED LANE, each rooted at the root that actually
 * HOLDS the lane -- never at the active tab's. That distinction is the whole
 * root sweep (QBX-243/244/245) in one line: a macro rooted per tab would
 * resolve "0" against whatever the user happens to be looking at and clear a
 * lane nobody asked about, while leaving the soloed one soloed. The root
 * comes out of splacements::specOf(), which answers for whichever root
 * reaches the object.
 *
 * A SEND'S SOLO IS CLEARED TOO (QBX-398): ssolo::soloedLanesInProject()
 * lists soloed send lanes, and set-track-solo accepts them. The lanes it
 * refuses -- the master and the conductor, splacements::refusesSolo() -- are
 * skipped here rather than left to the verb, because SCompositeAction rolls
 * the WHOLE macro back on the first child that fails, so one such lane would
 * turn "clear every solo" into "clear none of them". None can appear today
 * (no walk lists them, and the verb never sets one); this is the pre-flight
 * that keeps that true rather than assumed.
 */
void SMainWindow::clearAllSolos()
{
    SProject *proj = SApplication::app().getCurrentProject();
    if( !proj ) return;

    SCompositeAction *macro = new SCompositeAction();
    for( SObject *lane : ssolo::soloedLanesInProject( proj ) ) {
        if( !lane ) continue;
        const QString spec = splacements::specOf( proj, lane );
        if( spec.isEmpty() ) continue;          // left the project
        const strackpath::QualifiedPath q = strackpath::parseQualified( spec );
        if( q.idx.isEmpty() ) continue;         // the root itself carries none
        if( splacements::refusesSolo( lane ) ) continue;
        SSetTrackSoloAction *a = new SSetTrackSoloAction( q.idx, false );
        a->setPathRoot( q.root );
        macro->append( a );
    }
    if( macro->count() == 0 ) { delete macro; return; }
    SApplication::app().submitAction( macro );
}

/**
 * DISARM EVERY TRACK IN THE PROJECT, as ONE undo step.
 *
 * clearAllSolos()' shape exactly, one flag over, and for the same three
 * reasons: one `arm-track armed="0"` per armed lane, each ROOTED AT THE ROOT
 * THAT HOLDS THE LANE (`splacements::specOf()`), never at the active tab's --
 * a macro rooted per tab would resolve "0" against whatever the user happens
 * to be looking at, disarm a lane nobody asked about and leave the armed one
 * armed; and SYSTEM LANES ARE SKIPPED HERE rather than left to the verb's own
 * refusal, because SCompositeAction::apply rolls the WHOLE macro back on the
 * first child that fails, so one such lane would turn "disarm everything" into
 * "disarm nothing". `sarm::armedLanesInProject` walks childLinks() only and a
 * system lane is not a member, so today none can appear -- this is the
 * pre-flight that keeps that true rather than assumed.
 */
void SMainWindow::disarmAllTracks()
{
    SProject *proj = SApplication::app().getCurrentProject();
    if( !proj ) return;

    SCompositeAction *macro = new SCompositeAction();
    for( SObject *lane : sarm::armedLanesInProject( proj ) ) {
        if( !lane ) continue;
        const QString spec = splacements::specOf( proj, lane );
        if( spec.isEmpty() ) continue;          // left the project
        const strackpath::QualifiedPath q = strackpath::parseQualified( spec );
        if( q.idx.isEmpty() ) continue;         // the root itself carries none
        if( strackpath::spathIsSystemStep( q.idx.last() ) ) continue;
        SArmTrackAction *a = new SArmTrackAction( q.idx, false );
        a->setPathRoot( q.root );
        macro->append( a );
    }
    if( macro->count() == 0 ) { delete macro; return; }
    SApplication::app().submitAction( macro );
}

QString SMainWindow::describeStatusBar()
{
    // The FIRST read attaches, and only the first: see
    // statusIndicatorsAttached_. Everything after it reports what the signals
    // put there.
    if( !statusIndicatorsAttached_ ) {
        ensureArranger_();
        attachStatusIndicators_();
    }
    const QString mode = modeLabel_ ? modeLabel_->text() : QString();
    QString d = QStringLiteral( "mode=%1" ).arg( mode );
    if( soloIndicator_ ) d += QStringLiteral( "|" ) + soloIndicator_->describe();
    // APPENDED LAST, deliberately -- assert-status-bar matches SUBSTRINGS, so
    // a field inserted between two existing ones breaks every assertion that
    // spans the seam.
    d += QStringLiteral( "|clearSolosEnabled=%1" )
             .arg( actClearSolos_ && actClearSolos_->isEnabled() ? 1 : 0 );
    // The record-arm badge's fields, APPENDED after all of the solo badge's
    // for the same reason they were appended after the mode label's.
    if( armIndicator_ ) d += QStringLiteral( "|" ) + armIndicator_->describe();
    d += QStringLiteral( "|disarmAllEnabled=%1" )
             .arg( actDisarmAll_ && actDisarmAll_->isEnabled() ? 1 : 0 );
    // The TRANSIENT message on the left (QBX-302: the late-plugin notice),
    // APPENDED LAST for the same reason as every field before it.
    d += QStringLiteral( "|message=%1" ).arg( statusBar()->currentMessage() );
    return d;
}

bool SMainWindow::clickSoloIndicator()
{
    if( !statusIndicatorsAttached_ ) {
        ensureArranger_();
        attachStatusIndicators_();
    }
    if( !actClearSolos_ ) return false;
    // THE SEAM DOES THE REFUSAL ITSELF. QAction::trigger() emits whatever the
    // enabled state, so a seam that merely triggered would report success for
    // a build that greys nothing -- and the assertion "the badge does nothing
    // when there is no solo" would hold over a broken one.
    if( !actClearSolos_->isEnabled() ) return false;
    actClearSolos_->trigger();
    return true;
}

bool SMainWindow::clickArmIndicator()
{
    if( !statusIndicatorsAttached_ ) {
        ensureArranger_();
        attachStatusIndicators_();
    }
    if( !actDisarmAll_ ) return false;
    // The seam does the refusal itself, for the reason clickSoloIndicator()
    // gives: QAction::trigger() emits whatever the enabled state.
    if( !actDisarmAll_->isEnabled() ) return false;
    actDisarmAll_->trigger();
    return true;
}

void SMainWindow::onTakesLanded( int takeCount, int trackCount, bool expanded )
{
    // SAY NOTHING WHEN THE LANES OPENED. The user can see what happened --
    // that is the whole point of opening them -- and a status line repeating
    // it would be noise on every single take. The message exists for the case
    // the lanes did NOT open, which is the case where the take is invisible.
    if( expanded ) return;
    statusBar()->showMessage(
        tr( "Recorded %n take(s) on %1 track(s). Press T on a track to show "
            "its take lanes.", "", takeCount ).arg( trackCount ),
        15000 );
}

void SMainWindow::onRecordedIntoArrangements( const QString &message )
{
    // The text is the app's, so the log line the gate reads and the status
    // line the user reads cannot say different things.
    QString m = message;
    if( !m.isEmpty() ) m[0] = m[0].toUpper();
    statusBar()->showMessage( m + QLatin1Char( '.' ), 15000 );
}

// How long a refusal stays on the status line unless the next message
// replaces it first. Long enough to read a sentence; short enough that it is
// gone before it reads as the state of something.
static constexpr int kRefusalMessageMs = 8000;

void SMainWindow::onActionRefused( const QString & /*verb*/,
                                   const QString &reason, int serial )
{
    // THE REASON ALONE (the author's decision, 2026-12-07): the user reads
    // "Can't arm the master lane.", never "arm-track"; the verb is in the
    // history's warn line. TRANSIENT and NON-BLOCKING: the next message
    // replaces it, and nothing here can stop a --test-case run. A dialog per
    // refusal would be unusable -- a refused edit is a routine event.
    statusBar()->showMessage( SActionHistory::refusalMessage( reason ),
                              kRefusalMessageMs );
    refusalShownSerial_ = serial;
}

QString SMainWindow::statusMessage() const
{
    return statusBar()->currentMessage();
}

void SMainWindow::onRecordingLanesSkipped( int count, const QString &firstWhy )
{
    // The capture files are still on disk in every case, and saying so is half
    // the point: the user's take is not gone, it just did not land. Where to
    // find them is the Unused recordings dock's job (P6).
    statusBar()->showMessage(
        tr( "%n armed track(s) did not take the recording: %1. "
            "The captured audio is kept.", "", count ).arg( firstWhy ),
        15000 );
}

void SMainWindow::onStatusModeChanged( const QString &mode )
{
    if( !modeLabel_ ) return;
    modeLabel_->setText( mode );
}

void SMainWindow::runTestSequence()
{
    TW_LOGD( "ui.shell", "runTestSequence() CALLED" );

    // Open file dialog to pick a WAV file.
    TW_LOGD( "ui.shell", "  Opening file dialog..." );
    QString lastDir = SSettings::instance().lastDir("sample", "");
    QFileDialog dialog(this, "Select a WAV file for the test sequence", lastDir, "WAV Files (*.wav);;All Files (*)");
    dialog.setOptions(QFileDialog::DontUseNativeDialog);
    QString filePath;
    if (dialog.exec() == QDialog::Accepted) {
        filePath = dialog.selectedFiles().first();
    }
    TW_LOGD( "ui.shell", "  File dialog closed. filePath=%s", filePath.toStdString().c_str() );

    if (filePath.isEmpty()) {
        TW_LOGD( "ui.shell", "  User cancelled. Returning." );
        return;
    }

    // Save the directory.
    QFileInfo fileInfo(filePath);
    SSettings::instance().setLastDir("sample", fileInfo.absolutePath());

    // Create a new project.
    TW_LOGD( "ui.shell", "  Creating new project..." );
    fileNew();

    if (!currentProject_) {
        TW_LOGE( "ui.shell", "  ERROR: Failed to create new project!" );
        QMessageBox::critical(this, "Error", "Failed to create new project");
        return;
    }

    TW_LOGD( "ui.shell", "  Submitting actions..." );
    // Submit the test sequence actions.
    // 1. Add a track at index 0.
    SApplication::app().submitAction(new SAddTrackAction(0));
    TW_LOGD( "ui.shell", "    Add track action submitted" );

    // 2. Add the sample to track 0 at time 0.
    SApplication::app().submitAction(new SAddSampleAction(QList<int>{0}, filePath, 0));
    TW_LOGD( "ui.shell", "    Add sample action submitted" );

    // 3. Start playback.
    SApplication::app().submitAction(new STogglePlaybackAction(true));
    TW_LOGD( "ui.shell", "    Toggle playback action submitted" );

    statusBar()->showMessage("Test sequence started", 2000);
    TW_LOGD( "ui.shell", "  Test sequence complete!" );
}

// Phase 2b validation: fire a rapid burst of volume changes at track 0 and
// confirm (a) they are audible while playing, (b) the undo stack collapses the
// burst to a single entry via mergeKey()/mergeWith(), and (c) one undo restores
// the pre-burst level. Run "Run Test Sequence..." first so track 0 has audio.
void SMainWindow::runVolumeBurst()
{
    if (!currentProject_) {
        statusBar()->showMessage("Run the Test Sequence first (need a track to drive)", 3000);
        return;
    }

    QUndoStack *stack = SApplication::app().actionHistory()->undoStack();
    int before = stack ? stack->count() : -1;

    // Ramp -24 db .. +6 db over 50 steps, all on track 0. In the current
    // synchronous drain model each one applies immediately, but the QUndoStack
    // merges them (same mergeKey) into a single undo entry.
    const int steps = 50;
    for (int i = 0; i < steps; ++i) {
        double db = -24.0 + (30.0 * i) / (steps - 1);
        SApplication::app().submitAction(new SSetTrackVolumeAction(QList<int>{0}, db));
    }

    int after = stack ? stack->count() : -1;
    TW_LOGD( "ui.shell", "Volume burst: %d actions submitted; undo stack %d -> %d "
                    "(expect +1 if merge worked)", steps, before, after );
    statusBar()->showMessage(
        QString("Volume burst: %1 actions -> undo stack +%2 (expect +1)")
            .arg(steps).arg(after - before), 4000);
}

void SMainWindow::runTestRender()
{
    if (!currentProject_) {
        statusBar()->showMessage("Create or open a project first", 3000);
        return;
    }

    // Open the render dialog
    onRenderTriggered();
}

void SMainWindow::runSetTimeSelection()
{
    if (!currentProject_) {
        statusBar()->showMessage("Create or open a project first", 3000);
        return;
    }

    // Set time selection to first half of project duration
    double duration = currentProject_->getDurationSeconds();
    // The duration is the ARRANGEMENT's now, so an empty project really is 0 —
    // and half of nothing is not a range anything can render.
    if (duration <= 0.0) {
        statusBar()->showMessage("Nothing in the arrangement to select", 3000);
        return;
    }
    currentProject_->setTimeSelection(0.0, duration / 2.0);
    statusBar()->showMessage(
        QString("Time selection set: 0.0 - %1 seconds").arg(duration / 2.0, 0, 'f', 2), 3000);
}

namespace {

// The diagnostic round trips below save the LIVE project to a scratch file, and
// SSaveProjectAction rightly re-anchors it there — external file references are
// stored relative to the project file, so the copy must be written against the
// path it is written to. That anchor is a lie once the probe is over (the
// user's project does not live in %TEMP%), so restore it and keep "the live
// project is never disturbed" true. The saved copy is unaffected.
class ScopedProjectAnchor {
public:
    explicit ScopedProjectAnchor( SProject *project )
        : project_( project ),
          saved_( project ? project->projectFilePath() : QString() ) {}
    ~ScopedProjectAnchor() {
        if( project_ ) project_->setProjectFilePath( saved_ );
    }
    ScopedProjectAnchor( const ScopedProjectAnchor & ) = delete;
    ScopedProjectAnchor &operator=( const ScopedProjectAnchor & ) = delete;
private:
    SProject *project_;
    QString   saved_;
};

} // namespace

// Save/load validation: drive SSaveProjectAction + SLoadProjectAction (the same
// actions the File menu uses) as a self-contained assertion. Saves the live
// project to a temp file, reloads it into a throwaway project, and compares
// track counts. The live project is never disturbed.
void SMainWindow::runSaveLoadTest()
{
    if (!currentProject_) {
        statusBar()->showMessage("Open or create a project first", 3000);
        return;
    }

    // check_root_resolution: master -- a developer self-test driving the master deliberately
    SStdMixer *liveMixer = dynamic_cast<SStdMixer*>(currentProject_->masterRoot());
    int liveTracks = liveMixer ? liveMixer->getNTracks() : -1;

    QString tmpPath = QDir::tempPath() + "/smaragd_roundtrip.qxp";

    // 1. Save the live project via the action.
    ScopedProjectAnchor anchor(currentProject_);
    SSaveProjectAction saveAction(tmpPath);
    if (!saveAction.apply(currentProject_).applied) {
        statusBar()->showMessage("Round-trip FAILED: save error", 5000);
        return;
    }

    // 2. Reload into a throwaway project via the action (live project untouched).
    SProject *probe = new SProject();
    bool loaded = SLoadProjectAction(tmpPath).apply(probe).applied;

    int probeTracks = -1;
    if (loaded) {
        // check_root_resolution: master -- a developer self-test driving the master deliberately
        SStdMixer *probeMixer = dynamic_cast<SStdMixer*>(probe->masterRoot());
        probeTracks = probeMixer ? probeMixer->getNTracks() : -1;
    }
    delete probe;

    bool ok = loaded && (probeTracks == liveTracks);
    QString msg = ok
        ? QString("Round-trip OK: %1 tracks saved and reloaded").arg(liveTracks)
        : QString("Round-trip FAILED: live=%1 reloaded=%2 (loaded=%3)")
              .arg(liveTracks).arg(probeTracks).arg(loaded ? "yes" : "no");
    TW_LOGD( "ui.shell", "%s  [%s]", msg.toUtf8().constData(), tmpPath.toUtf8().constData() );
    statusBar()->showMessage(msg, 5000);
}

// Phase 2 (proposal 05 §1) validation: build a track tree with
// SReparentTrackAction, confirm the nested structure, round-trip it through
// save/load, and confirm undo restores the flat arrangement. Self-contained.
void SMainWindow::runGroupTrackTest()
{
    if (!currentProject_) {
        statusBar()->showMessage("Open or create a project first", 3000);
        return;
    }
    // check_root_resolution: master -- a developer self-test driving the master deliberately
    SStdMixer *mixer = dynamic_cast<SStdMixer*>(currentProject_->masterRoot());
    if (!mixer) {
        statusBar()->showMessage("Group test FAILED: no mixer", 4000);
        return;
    }

    // Need at least two top-level tracks; add until we have two.
    while (mixer->getNTracks() < 2) {
        SApplication::app().submitAction(new SAddTrackAction(-1));
    }
    const int topBefore = mixer->getNTracks();

    // Count the track-typed children of a container (clips don't count).
    auto childTrackCount = [](SObject *container) {
        int n = 0;
        for (SLink *lk : container->childLinks()) {
            if (dynamic_cast<STrack*>(&lk->getSObject())) ++n;
        }
        return n;
    };

    SObject *topTrack0 = &mixer->childAt(0)->getSObject();
    const int nestedBefore = childTrackCount(topTrack0);

    // Move the second top-level track (path {1}) under the first (path {0}).
    SApplication::app().submitAction(
        new SReparentTrackAction(QList<int>{1}, QList<int>{0}));

    const int topAfter = mixer->getNTracks();
    const int nestedAfter = childTrackCount(topTrack0);
    bool grouped = (topAfter == topBefore - 1) && (nestedAfter == nestedBefore + 1);

    // Round-trip the nested arrangement through save/load (live untouched).
    QString tmpPath = QDir::tempPath() + "/smaragd_group.qxp";
    ScopedProjectAnchor anchor(currentProject_);
    bool saved = SSaveProjectAction(tmpPath).apply(currentProject_).applied;
    bool nestedRoundTrips = false;
    int probeTop = -1;
    if (saved) {
        SProject *probe = new SProject();
        if (SLoadProjectAction(tmpPath).apply(probe).applied) {
            // check_root_resolution: master -- a developer self-test driving the master deliberately
            SStdMixer *pm = dynamic_cast<SStdMixer*>(probe->masterRoot());
            if (pm && pm->getNTracks() >= 1) {
                probeTop = pm->getNTracks();
                SObject *pTop0 = &pm->childAt(0)->getSObject();
                nestedRoundTrips = (probeTop == topAfter)
                                   && (childTrackCount(pTop0) == nestedAfter);
            }
        }
        delete probe;
    }

    // Undo the grouping; the flat arrangement should return.
    SApplication::app().actionHistory()->undo();
    bool undone = (mixer->getNTracks() == topBefore)
                  && (childTrackCount(topTrack0) == nestedBefore);

    bool ok = grouped && nestedRoundTrips && undone;
    QString msg = ok
        ? QString("Group test OK: tree built, round-tripped, undone")
        : QString("Group test FAILED: grouped=%1 roundtrip=%2 undone=%3")
              .arg(grouped).arg(nestedRoundTrips).arg(undone);
    TW_LOGD( "ui.shell", "%s (top %d->%d->undo %d; probeTop=%d)",
            msg.toUtf8().constData(), topBefore, topAfter,
            mixer->getNTracks(), probeTop );
    statusBar()->showMessage(msg, 6000);
}

// Validate undoable track-remove: group track 1 under track 0 so the folder has
// a subtree, remove the folder, then undo and confirm the folder AND its nested
// child come back as the *same* objects (the pin preserves identity + subtree).
void SMainWindow::runUndoRemoveTest()
{
    if (!currentProject_) {
        statusBar()->showMessage("Open or create a project first", 3000);
        return;
    }
    // check_root_resolution: master -- a developer self-test driving the master deliberately
    SStdMixer *mixer = dynamic_cast<SStdMixer*>(currentProject_->masterRoot());
    if (!mixer) {
        statusBar()->showMessage("Remove test FAILED: no mixer", 4000);
        return;
    }
    auto childTrackCount = [](SObject *c) {
        int n = 0;
        for (SLink *lk : c->childLinks())
            if (dynamic_cast<STrack*>(&lk->getSObject())) ++n;
        return n;
    };

    while (mixer->getNTracks() < 2) {
        SApplication::app().submitAction(new SAddTrackAction(-1));
    }
    SApplication::app().submitAction(new SReparentTrackAction(QList<int>{1}, QList<int>{0}));
    int topAfterGroup = mixer->getNTracks();
    STrack *folderTrack = dynamic_cast<STrack*>(&mixer->childAt(0)->getSObject());
    int childCount = folderTrack ? childTrackCount(folderTrack) : -1;

    SApplication::app().submitAction(new SRemoveTrackAction(QList<int>{0}));
    int topAfterRemove = mixer->getNTracks();

    SApplication::app().actionHistory()->undo();
    int topAfterUndo = mixer->getNTracks();
    STrack *restored = mixer->getNTracks() > 0
        ? dynamic_cast<STrack*>(&mixer->childAt(0)->getSObject()) : nullptr;
    int restoredChildCount = restored ? childTrackCount(restored) : -1;
    bool identitySame = (restored == folderTrack);

    bool ok = (topAfterRemove == topAfterGroup-1)
              && (topAfterUndo == topAfterGroup)
              && (restoredChildCount == childCount)
              && identitySame;
    QString msg = ok
        ? QString("Undoable remove OK: folder+subtree restored (%1 child, same identity)").arg(childCount)
        : QString("Undoable remove FAILED: top %1->%2->undo %3; child %4->%5; identity=%6")
              .arg(topAfterGroup).arg(topAfterRemove).arg(topAfterUndo)
              .arg(childCount).arg(restoredChildCount).arg(identitySame);
    TW_LOGD( "ui.shell", "%s", msg.toUtf8().constData() );
    statusBar()->showMessage(msg, 6000);
}

// Create a persistent nesting so the indented arranger is visible (the Group
// Track Test self-undoes). Nests track 1 under track 0; Ctrl+Z ungroups.
void SMainWindow::runGroupPersist()
{
    if (!currentProject_) {
        statusBar()->showMessage("Open or create a project first", 3000);
        return;
    }
    // check_root_resolution: master -- a developer self-test driving the master deliberately
    SStdMixer *mixer = dynamic_cast<SStdMixer*>(currentProject_->masterRoot());
    if (!mixer) return;
    while (mixer->getNTracks() < 2) {
        SApplication::app().submitAction(new SAddTrackAction(-1));
    }
    SApplication::app().submitAction(
        new SReparentTrackAction(QList<int>{1}, QList<int>{0}));
    statusBar()->showMessage("Nested track 1 under track 0 (Ctrl+Z to ungroup)", 4000);
}

// Validation for exact-slot reorder: tag the first three tracks with distinct
// volumes (0,1,2 dB) as identity, move track 0 to slot 2 via SMoveTrackAction,
// confirm the new order, round-trip it, and confirm undo restores the exact
// original order. Self-contained.
void SMainWindow::runReorderTrackTest()
{
    if (!currentProject_) {
        statusBar()->showMessage("Open or create a project first", 3000);
        return;
    }
    // check_root_resolution: master -- a developer self-test driving the master deliberately
    SStdMixer *mixer = dynamic_cast<SStdMixer*>(currentProject_->masterRoot());
    if (!mixer) {
        statusBar()->showMessage("Reorder test FAILED: no mixer", 4000);
        return;
    }

    while (mixer->getNTracks() < 3) {
        SApplication::app().submitAction(new SAddTrackAction(-1));
    }

    auto trackAt = [mixer](int i) {
        return dynamic_cast<STrack*>(&mixer->getTrackAt(i)->getSObject());
    };
    for (int i = 0; i < 3; ++i) trackAt(i)->setVolume((double)i);

    // Order signature: the integer volume tag of each top-level track.
    auto orderString = [mixer, trackAt]() {
        QString s;
        for (int i = 0; i < mixer->getNTracks(); ++i)
            s += QString::number((int)trackAt(i)->getVolume());
        return s;
    };

    const QString before = orderString();          // "012..."
    const int n = mixer->getNTracks();

    // Move the first track to slot 2.
    SApplication::app().submitAction(new SMoveTrackAction(QList<int>{0}, 2));
    const QString moved = orderString();           // expect "120..."
    bool reordered = (moved.left(3) == "120");

    // Round-trip the reordered arrangement.
    QString tmpPath = QDir::tempPath() + "/smaragd_reorder.qxp";
    ScopedProjectAnchor anchor(currentProject_);
    bool saved = SSaveProjectAction(tmpPath).apply(currentProject_).applied;
    bool orderRoundTrips = false;
    if (saved) {
        SProject *probe = new SProject();
        if (SLoadProjectAction(tmpPath).apply(probe).applied) {
            // check_root_resolution: master -- a developer self-test driving the master deliberately
            SStdMixer *pm = dynamic_cast<SStdMixer*>(probe->masterRoot());
            if (pm && pm->getNTracks() >= 3) {
                QString ps;
                for (int i = 0; i < 3; ++i)
                    ps += QString::number(
                        (int)dynamic_cast<STrack*>(&pm->getTrackAt(i)->getSObject())->getVolume());
                orderRoundTrips = (ps == "120");
            }
        }
        delete probe;
    }

    // Undo restores the exact original order.
    SApplication::app().actionHistory()->undo();
    const QString undone = orderString();
    bool restored = (undone == before) && (mixer->getNTracks() == n);

    bool ok = reordered && orderRoundTrips && restored;
    QString msg = ok
        ? QString("Reorder test OK: %1 -> %2 -> undo %3")
              .arg(before.left(3)).arg(moved.left(3)).arg(undone.left(3))
        : QString("Reorder test FAILED: reordered=%1 roundtrip=%2 restored=%3 (%4->%5->%6)")
              .arg(reordered).arg(orderRoundTrips).arg(restored)
              .arg(before.left(3)).arg(moved.left(3)).arg(undone.left(3));
    TW_LOGD( "ui.shell", "%s", msg.toUtf8().constData() );
    statusBar()->showMessage(msg, 6000);
}

// Draw a small square "lamp" icon with a single glyph, for the palette buttons.
static QIcon makePaletteIcon( const QString &glyph )
{
    const int sz = 22;

    // Normal state (unchecked)
    QPixmap pm_normal( sz, sz );
    pm_normal.fill( Qt::transparent );
    QPainter pr_normal( &pm_normal );
    pr_normal.setRenderHint( QPainter::Antialiasing, false );
    pr_normal.setPen( QColor( 80, 80, 80 ) );
    pr_normal.setBrush( QColor( 235, 235, 225 ) );
    pr_normal.drawRect( 2, 2, sz - 5, sz - 5 );
    pr_normal.setPen( QColor( 40, 40, 40 ) );
    pr_normal.setFont( QFont( "Helvetica Neue", 9, QFont::Bold ) );
    pr_normal.drawText( QRect( 2, 2, sz - 5, sz - 5 ), Qt::AlignCenter, glyph );
    pr_normal.end();

    // Checked state: darker background with highlight
    QPixmap pm_checked( sz, sz );
    pm_checked.fill( Qt::transparent );
    QPainter pr_checked( &pm_checked );
    pr_checked.setRenderHint( QPainter::Antialiasing, false );
    pr_checked.setPen( QColor( 40, 80, 160 ) );  // Blue border for checked state
    pr_checked.setBrush( QColor( 180, 200, 240 ) );  // Light blue background
    pr_checked.drawRect( 2, 2, sz - 5, sz - 5 );
    pr_checked.setPen( QColor( 20, 40, 100 ) );  // Dark blue text
    pr_checked.setFont( QFont( "Helvetica Neue", 9, QFont::Bold ) );
    pr_checked.drawText( QRect( 2, 2, sz - 5, sz - 5 ), Qt::AlignCenter, glyph );
    pr_checked.end();

    // Create icon with both states
    QIcon icon;
    icon.addPixmap( pm_normal, QIcon::Normal, QIcon::Off );
    icon.addPixmap( pm_checked, QIcon::Normal, QIcon::On );

    // Optional: Add active/pressed state for visual feedback
    icon.addPixmap( pm_checked, QIcon::Active, QIcon::On );

    return icon;
}

// The record-mode selector's four items (QBX-170): the plan-53 mode, the
// label File > Project Settings... uses for it (sprojectsettingsdialog.cpp),
// and the glyph the palette cell shows while it is the project's mode.
namespace {
struct RecordModeRow { const char *mode; const char *label; const char *glyph; };
const RecordModeRow kRecordModeRows[] = {
    { "takes",       QT_TRANSLATE_NOOP( "SMainWindow", "Takes" ),                     "Tk" },
    { "takes-split", QT_TRANSLATE_NOOP( "SMainWindow", "Takes, split at the punch" ), "Ts" },
    { "overdub",     QT_TRANSLATE_NOOP( "SMainWindow", "Overdub" ),                   "Od" },
    { "replace",     QT_TRANSLATE_NOOP( "SMainWindow", "Replace" ),                   "Rp" },
};
} // namespace

void SMainWindow::buildPaletteToolbar()
{
    // Use new grid toolbar for compact, Reaper-like layout
    qTBPalette_ = new SGridToolbar( "Palette", this );
    qTBPalette_->setObjectName( "toolbar_palette" );
    qTBPalette_->setColumns( 7 );  // 7 columns like Reaper
    qTBPalette_->setButtonSize( 24 );

    // Each toggle is a small, square, checkable button with a shortcut. Clicking
    // it (or pressing the shortcut) submits a *-toggle action against the current
    // project; the button's checked state is kept in sync from the project's
    // propertyChanged signal (see syncPaletteToProject / onProjectPropertyChanged),
    // so it tracks the setting however it changes (button, shortcut, or script).
    auto addToggle = [&]( const QString &glyph, const QString &name,
                          const QKeySequence &sc, const char *slot ) -> QAction* {
        QAction *a = new QAction( makePaletteIcon( glyph ), name, this );
        a->setCheckable( true );
        a->setShortcut( sc );
        a->setToolTip( QString( "%1 (%2)" ).arg( name, sc.toString() ) );
        a->setEnabled( false );   // no project yet; enabled by syncPaletteToProject
        QObject::connect( a, SIGNAL( triggered() ), this, slot );
        qTBPalette_->addGridAction( a );  // Use grid layout instead of linear
        return a;
    };

    actSnapToGrid_ = addToggle( "S", "Snap to grid", Qt::ALT | Qt::Key_S, SLOT( toggleSnapToGrid() ) );
    actGrid_       = addToggle( "G", "Grid",         Qt::Key_G, SLOT( toggleGrid() ) );
    actMetronome_  = addToggle( "M", "Metronome",    Qt::Key_M, SLOT( toggleMetronome() ) );
    actCycle_      = addToggle( "C", "Cycle",        Qt::Key_C, SLOT( toggleCycle() ) );
    // PUNCH, beside Cycle (QBX-174): the explicit opt-in. A time selection with
    // Cycle off records only inside itself while this is on; with Cycle on the
    // selection is the loop and this is overridden. The transport readout says
    // which of those is in force.
    actPunch_      = addToggle( "P", "Punch",        Qt::Key_P, SLOT( togglePunch() ) );

    // CONSTRAIN DELAY COMPENSATION (proposal 60 M10, D3/D15). Beside the
    // transport's per-song toggles, but a PER-USER preference: it reads and
    // writes SOpt::ConstrainDelayCompensation, the key the Options page's
    // checkbox edits, so it is enabled without a project and follows the
    // setting however it is written (SSettings::changed).
    actConstrain_ = new QAction( makePaletteIcon( QStringLiteral( "Cd" ) ),
                                 tr( "Constrain delay compensation" ), this );
    actConstrain_->setObjectName( QStringLiteral( "constrainDelayCompensation" ) );
    actConstrain_->setCheckable( true );
    actConstrain_->setToolTip( tr(
        "Constrain delay compensation\n"
        "Off: while a track is monitored through plugins that report latency, "
        "the backing is delayed by that latency, so you hear your input "
        "together with what you play it against.\n"
        "On: the backing is not delayed; the monitored input is heard late by "
        "its plugins' latency. No plugin is bypassed." ) );
    actConstrain_->setChecked( SSettings::instance()
        .value( SOpt::ConstrainDelayCompensation,
                SOpt::def( SOpt::ConstrainDelayCompensation ) ).toBool() );
    QObject::connect( actConstrain_, &QAction::triggered,
                      this, &SMainWindow::toggleConstrainDelayCompensation );
    QObject::connect( &SSettings::instance(), &SSettings::changed, this,
                      [this]( const QString &key ) {
                          if( key != QLatin1String( SOpt::ConstrainDelayCompensation ) )
                              return;
                          if( actConstrain_ )
                              actConstrain_->setChecked( SSettings::instance()
                                  .value( SOpt::ConstrainDelayCompensation,
                                          SOpt::def( SOpt::ConstrainDelayCompensation ) )
                                  .toBool() );
                      } );
    qTBPalette_->addGridAction( actConstrain_ );

    // THE RECORD-MODE SELECTOR, beside Punch (QBX-170, plan 53 §5.2): one
    // palette cell whose glyph is the PROJECT's mode, and whose menu offers the
    // four modes plus "Use as default for new projects". A menu button rather
    // than a combo because the palette is a grid of 24 px cells: a combo wide
    // enough to read "Takes, split at the punch" would not be a cell, and the
    // default item needs a menu to live in anyway. It is not checkable; the
    // checked state lives on the four items, which form an exclusive group.
    actRecordMode_ = new QAction( makePaletteIcon( QStringLiteral( "Tk" ) ),
                                  tr( "Record mode" ), this );
    actRecordMode_->setIconText( QStringLiteral( "Tk" ) );
    actRecordMode_->setEnabled( false );   // enabled by syncPaletteToProject
    QMenu *recordModeMenu = new QMenu( this );
    recordModeGroup_ = new QActionGroup( this );
    recordModeGroup_->setExclusive( true );
    for( const RecordModeRow &r : kRecordModeRows ) {
        QAction *m = recordModeMenu->addAction( tr( r.label ) );
        m->setCheckable( true );
        m->setData( QString::fromLatin1( r.mode ) );
        m->setEnabled( false );
        recordModeGroup_->addAction( m );
    }
    QObject::connect( recordModeGroup_, &QActionGroup::triggered,
                      this, &SMainWindow::pickRecordMode_ );
    recordModeMenu->addSeparator();
    actRecordModeDefault_ =
        recordModeMenu->addAction( tr( "Use as default for new projects" ) );
    actRecordModeDefault_->setEnabled( false );
    QObject::connect( actRecordModeDefault_, &QAction::triggered,
                      this, &SMainWindow::useRecordModeAsDefault_ );
    actRecordMode_->setMenu( recordModeMenu );
    qTBPalette_->addGridAction( actRecordMode_ );
    // A press opens the menu at once (the default, DelayedPopup, would want a
    // HOLD on a button whose own trigger does nothing).
    if( QToolButton *b = qobject_cast<QToolButton *>(
            qTBPalette_->widgetForGridAction( actRecordMode_ ) ) )
        b->setPopupMode( QToolButton::InstantPopup );

    // The metronome's RIGHT-CLICK menu: "Click while recording" and "Count in
    // while recording" (proposal 21 L5 follow-up). addGridAction() builds a
    // QToolButton the caller never sees, so the widget - not the QAction,
    // which has no context-menu policy of its own - has to be looked up
    // afterwards, the same way qArm_/qAuto_ in ssmvmixercontrol.cpp wire theirs.
    actMetronome_->setToolTip( actMetronome_->toolTip()
                               + "\n(Right-click for click/count-in options)" );
    if( QWidget *btn = qTBPalette_->widgetForGridAction( actMetronome_ ) ) {
        btn->setContextMenuPolicy( Qt::CustomContextMenu );
        QObject::connect( btn, SIGNAL( customContextMenuRequested( const QPoint& ) ),
                          this, SLOT( showMetronomeContextMenu() ) );
    }

    addToolBar( Qt::TopToolBarArea, qTBPalette_ );

    // Track grouping toolbar. These act on the arranger's last-clicked track
    // (click a track lane, then Group/Ungroup).
    qTBTracks_ = new QToolBar( "Tracks" );
    qTBTracks_->setObjectName( "toolbar_tracks" );
    qTBTracks_->setIconSize( QSize( 22, 22 ) );
    QAction *aGroup = new QAction( makePaletteIcon( "[" ), "Group track", this );
    aGroup->setToolTip( "Group: wrap the clicked track in a new folder" );
    QObject::connect( aGroup, SIGNAL( triggered() ), this, SLOT( groupTrack() ) );
    qTBTracks_->addAction( aGroup );
    QAction *aUngroup = new QAction( makePaletteIcon( "]" ), "Ungroup track", this );
    aUngroup->setToolTip( "Ungroup: dissolve the clicked folder track" );
    QObject::connect( aUngroup, SIGNAL( triggered() ), this, SLOT( ungroupTrack() ) );
    qTBTracks_->addAction( aUngroup );
    addToolBar( Qt::TopToolBarArea, qTBTracks_ );

    // Reflect whatever project is current at startup (usually none).
    syncPaletteToProject( currentProject_ );
}

void SMainWindow::syncPaletteToProject( SProject *project )
{
    const bool en = ( project != NULL );
    actSnapToGrid_->setEnabled( en );
    actGrid_->setEnabled( en );
    actMetronome_->setEnabled( en );
    actCycle_->setEnabled( en );
    actPunch_->setEnabled( en );
    actRecordMode_->setEnabled( en );
    for( QAction *m : recordModeGroup_->actions() ) m->setEnabled( en );
    actRecordModeDefault_->setEnabled( en );
    // "Save as..." and the tempo box only make sense with a project.
    if( actSaveAs_ ) actSaveAs_->setEnabled( en );
    if( tempoSpin_ ) tempoSpin_->setEnabled( en );
    if( actDeviceAtProjectRate_ ) actDeviceAtProjectRate_->setEnabled( en );
    if( actProjectSettings_ ) actProjectSettings_->setEnabled( en );
    paletteProject_ = project;

    if( !project ) return;

    if( actDeviceAtProjectRate_ ) {
        auto label = [this]( int rate ) {
            actDeviceAtProjectRate_->setText(
                QStringLiteral( "Set Audio &Device to Project Rate (%1 Hz)" ).arg( rate ) );
        };
        label( project->getSRate() );
        // A load sets the rate after the project became current.
        QObject::connect( project, &SProject::sampleRateChanged, this, label );
    }

    readPaletteFromProject_( project );

    // Seed the tempo box and keep it in sync with the project. blockSignals
    // avoids the seed re-submitting to the project. The prior project (if any)
    // was deleted by closeProject(), auto-removing its bpmTempoChanged link.
    if( tempoSpin_ ) {
        tempoSpin_->blockSignals( true );
        tempoSpin_->setValue( project->getBPMTempo() );
        tempoSpin_->blockSignals( false );
        QObject::connect( project, SIGNAL( bpmTempoChanged(double) ),
                          tempoSpin_, SLOT( setValue(double) ) );
    }

    // The previous project (if any) was deleted by closeProject(), which
    // auto-removed its connections, so we only need to connect the new one.
    // UniqueConnection: the test seam (describeProjectSurfaces) may sync the
    // same project again after a no-project read.
    QObject::connect( project, SIGNAL( propertyChanged( QString, QVariant ) ),
                      this, SLOT( onProjectPropertyChanged( QString, QVariant ) ),
                      Qt::UniqueConnection );
    // ...and to the LOAD, which replaces every property without one
    // propertyChanged (QBX-349). Pointer-to-member, or UniqueConnection does
    // nothing and every re-bind would add another connection.
    QObject::connect( project, &SProject::loaded,
                      this, &SMainWindow::onPaletteProjectLoaded_,
                      Qt::UniqueConnection );
}

void SMainWindow::readPaletteFromProject_( SProject *project )
{
    if( !project ) return;
    // setChecked does not emit triggered(), so this won't re-submit actions.
    if( actDeviceAtProjectRate_ )
        actDeviceAtProjectRate_->setChecked(
            project->prop( SProjectProps::DeviceAtProjectRate,
                           SProjectProps::deviceAtProjectRateDefault() ).toBool() );
    actSnapToGrid_->setChecked( project->prop( SProjectProps::SnapToGrid, true ).toBool() );
    actGrid_->setChecked( project->prop( SProjectProps::GridVisible, true ).toBool() );
    actMetronome_->setChecked( project->prop( SProjectProps::Metronome, false ).toBool() );
    actCycle_->setChecked( project->prop( SProjectProps::Cycle, false ).toBool() );
    actPunch_->setChecked( srecrange::resolve( project ).punch );
    refreshPunchToggle_();
    refreshRecordModeSelector_();
}

// QBX-349. `load-project` loads INTO the palette's own SProject: it resets the
// properties to defaults() and merges the file's keys over them (QBX-169), and
// neither step sends a propertyChanged -- persistence inv. 5c, the author's
// decision, because File -> Open sends none either. File -> Open never needs
// this: it builds a new SProject and binds it, and the bind reads everything.
// A load into the bound project is the one route that changes every property
// under a palette that stays bound, so loaded() -- the document boundary
// QBX-316 already raises once per successful load -- re-reads them all.
//
// WHY loaded() AND NOT A propertyChanged PER KEY: propertyChanged has
// listeners that ACT, not only show -- SApplication's auto-fade re-applies
// every lane's fades and invalidates its pages, the metronome rebuilds the
// live plan -- and a load has already built every clip with the file's own
// values. Per-key signals would re-render a document that was just rendered
// for nothing, and break inv. 5c. A view that shows a property listens to
// the boundary instead; the arranger, the ruler's range and the transport
// readout already follow it through rebindAfterLoad_.
void SMainWindow::onPaletteProjectLoaded_()
{
    SProject *proj = qobject_cast<SProject *>( sender() );
    if( !proj || proj != paletteProject_.data() ) return;
    readPaletteFromProject_( proj );
}

void SMainWindow::openProjectSettings()
{
    // The APP's project: a --test-case run never binds one into this window.
    SProject *project = SApplication::app().getCurrentProject();
    if( !project ) return;
    SProjectSettingsDialog dlg( project, this );
    if( SApplication::app().isTestCaseMode() ) {
        // A modal exec() headless is a hang, not a refusal (the QFileDialog
        // lesson). Say what WOULD have opened, so a case can gate the menu
        // item's wire to this slot, and stop.
        TW_LOGI( "ui.shell", "[PROJECT-SETTINGS] would open (test mode, not shown): %s",
                 dlg.describe().toUtf8().constData() );
        return;
    }
    dlg.exec();   // Apply/OK submit one undoable composite each
}

QString SMainWindow::describeProjectSurfaces( bool noProject )
{
    SProject *app = SApplication::app().getCurrentProject();
    if( noProject ) {
        syncPaletteToProject( nullptr );
    } else if( paletteProject_.data() != app ) {
        // THE FIRST READ BINDS (see the header); later reads force nothing.
        syncPaletteToProject( app );
    }
    auto on = []( const QAction *a ) {
        return QString( a && a->isChecked() ? "1" : "0" );
    };
    QStringList items;
    for( QAction *a : qFileMenu_->actions() ) {
        if( a->isSeparator() ) continue;
        QString t = a->text();
        t.remove( '&' );
        items << t + ( a->isEnabled() ? "[on]" : "[off]" );
    }
    return QStringLiteral( "snap=" ) + on( actSnapToGrid_ )
         + QStringLiteral( "|grid=" ) + on( actGrid_ )
         + QStringLiteral( "|deviceRate=" ) + on( actDeviceAtProjectRate_ )
         + QStringLiteral( "|settingsEnabled=" )
         + ( actProjectSettings_ && actProjectSettings_->isEnabled() ? "1" : "0" )
         + QStringLiteral( "|fileMenu=" ) + items.join( ';' )
         + QStringLiteral( "|cycle=" ) + on( actCycle_ )
         + QStringLiteral( "|punch=" ) + on( actPunch_ )
         // QBX-170, APPENDED: the selector's checked item and the glyph its
         // palette cell shows, both off the real actions.
         + QStringLiteral( "|recordMode=" )
         + ( recordModeGroup_ && recordModeGroup_->checkedAction()
                 ? recordModeGroup_->checkedAction()->data().toString()
                 : QStringLiteral( "-" ) )
         + QStringLiteral( "|recordModeShown=" ) + actRecordMode_->iconText()
         // QBX-349, APPENDED: the palette's M toggle, the one toggle no field
         // reported, so a load's re-read of it can be gated.
         + QStringLiteral( "|metronome=" ) + on( actMetronome_ )
         // Proposal 60 M10, APPENDED: the per-user constrain toggle.
         + QStringLiteral( "|constrain=" ) + on( actConstrain_ );
}

bool SMainWindow::triggerProjectSurface( const QString &which )
{
    // Bound first, as a read would: a click on an unbound (disabled) palette
    // is not something a user with a project open can do.
    if( paletteProject_.data() != SApplication::app().getCurrentProject() )
        syncPaletteToProject( SApplication::app().getCurrentProject() );
    QAction *a = nullptr;
    if( which == QLatin1String( "snap" ) )                 a = actSnapToGrid_;
    else if( which == QLatin1String( "grid" ) )            a = actGrid_;
    else if( which == QLatin1String( "deviceRate" ) )      a = actDeviceAtProjectRate_;
    else if( which == QLatin1String( "projectSettings" ) ) a = actProjectSettings_;
    else if( which == QLatin1String( "cycle" ) )           a = actCycle_;
    else if( which == QLatin1String( "punch" ) )           a = actPunch_;
    else if( which == QLatin1String( "constrain" ) )       a = actConstrain_;
    else if( which == QLatin1String( "recordModeDefault" ) ) a = actRecordModeDefault_;
    else if( which.startsWith( QLatin1String( "recordMode:" ) ) ) {
        // One of the selector's four menu items, by the mode it carries; a
        // mode the menu does not offer names no item and is refused.
        const QString mode = which.mid( int( qstrlen( "recordMode:" ) ) );
        for( QAction *m : recordModeGroup_->actions() )
            if( m->data().toString() == mode ) { a = m; break; }
    }
    if( !a || !a->isEnabled() ) return false;
    a->trigger();   // a checkable action toggles, then emits triggered(checked)
    return true;
}

void SMainWindow::onProjectPropertyChanged( const QString &key, const QVariant &value )
{
    // An INVALID value is a REMOVED key (SProject::removeProp, QBX-326: the
    // undo of a Project Settings Apply on a key that was never set), which
    // reads its default again -- not false.
    auto b = [&value]( bool def ) { return value.isValid() ? value.toBool() : def; };
    if( key == SProjectProps::SnapToGrid )       actSnapToGrid_->setChecked( b( true ) );
    else if( key == SProjectProps::GridVisible ) actGrid_->setChecked( b( true ) );
    else if( key == SProjectProps::Metronome )   actMetronome_->setChecked( b( false ) );
    else if( key == SProjectProps::Cycle )       actCycle_->setChecked( b( false ) );
    else if( key == SProjectProps::Punch )
        actPunch_->setChecked( b( srecrange::punchDefault() ) );
    else if( key == SProjectProps::DeviceAtProjectRate && actDeviceAtProjectRate_ )
        actDeviceAtProjectRate_->setChecked(
            b( SProjectProps::deviceAtProjectRateDefault() ) );
    // An undo that REMOVES the key sends an invalid value; the selector reads
    // the project itself (srecmode::projectMode), so that is the default again.
    else if( key == SProjectProps::RecordMode )
        refreshRecordModeSelector_();

    // Cycle toggle or a change to the range markers updates the live loop region.
    if( key == SProjectProps::Cycle || key == SProjectProps::RangeValid
        || key == SProjectProps::RangeStart || key == SProjectProps::RangeEnd ) {
        syncCyclePlayback();
    }
    if( key == SProjectProps::Cycle || key == SProjectProps::Punch
        || key == SProjectProps::RangeValid
        || key == SProjectProps::RangeStart || key == SProjectProps::RangeEnd )
        refreshPunchToggle_();
}

void SMainWindow::refreshPunchToggle_()
{
    if( !actPunch_ ) return;
    const srecrange::Answer r = srecrange::resolve( paletteProject_.data() );
    QString tip = QStringLiteral( "Punch (%1)" ).arg( actPunch_->shortcut().toString() );
    if( r.punchOverridden() )
        tip += QStringLiteral( "\nOverridden: Cycle is on, so the time "
                               "selection is the loop" );
    else if( r.punchWithoutRange() )
        tip += QStringLiteral( "\nNo time selection set: recording is not "
                               "punched" );
    else
        tip += QStringLiteral( "\nWith Cycle off, record only inside the "
                               "time selection" );
    actPunch_->setToolTip( tip );
}

// Push the project's cycle flag and time-range bounds to the speaker, which
// performs the seamless loop in its render callback. Cycling needs a valid
// range, so it is off whenever no range is set.
void SMainWindow::syncCyclePlayback()
{
    auto speaker = SApplication::app().getSpeaker();
    if( !speaker ) return;

    if( !currentProject_ ) {
        speaker->setCycle( false, 0, 0 );
        return;
    }

    bool cycle = currentProject_->prop( SProjectProps::Cycle, false ).toBool();
    offset_t start = (offset_t) currentProject_->prop(
                         SProjectProps::RangeStart, (qulonglong) 0 ).toULongLong();
    offset_t end   = (offset_t) currentProject_->prop(
                         SProjectProps::RangeEnd,   (qulonglong) 0 ).toULongLong();
    bool haveRange = currentProject_->prop( SProjectProps::RangeValid, false ).toBool();

    speaker->setCycle( cycle && haveRange, start, end );
}

void SMainWindow::toggleSnapToGrid()
{
    SApplication::app().submitAction( new SSnapToGridAction( SToggleSettingAction::Toggle ) );
}

void SMainWindow::toggleDeviceAtProjectRate( bool on )
{
    SApplication::app().submitAction(
        new SSetPropertyAction( QString::fromLatin1( SProjectProps::DeviceAtProjectRate ),
                                QVariant( on ) ) );
}

void SMainWindow::toggleGrid()
{
    SApplication::app().submitAction( new SGridAction( SToggleSettingAction::Toggle ) );
}

void SMainWindow::toggleMetronome()
{
    SApplication::app().submitAction( new SMetronomeAction( SToggleSettingAction::Toggle ) );
}

// The metronome button's RIGHT-CLICK menu. Both items write a per-USER
// preference through SSettings directly, NOT an SAction: like
// set-count-in/set-pre-roll and the click level, these are not undoable - a
// preference does not belong on the arrangement's undo stack (soptions.h).
void SMainWindow::showMetronomeContextMenu()
{
    QMenu menu;

    // "CLICK WHILE RECORDING" - SOpt::ClickWhileRecording. Distinct from the
    // metronome switch itself (SProjectProps::Metronome, the "M" button this
    // menu hangs off): unchecking this silences the click for the DURATION OF
    // A TAKE specifically, while plain playback keeps clicking exactly as
    // before (sliveplanbuilder.cpp's metronomeWanted).
    QAction *click = menu.addAction( QStringLiteral( "Click while recording" ) );
    click->setCheckable( true );
    click->setChecked( SSettings::instance()
        .value( SOpt::ClickWhileRecording,
                SOpt::def( SOpt::ClickWhileRecording ) ).toBool() );
    click->setToolTip( QStringLiteral(
        "Whether the beat click sounds while a take is actually recording, "
        "independent of the metronome switch and of plain playback." ) );
    QObject::connect( click, &QAction::triggered, this, []( bool checked ) {
        SSettings::instance().setValue( SOpt::ClickWhileRecording, checked );
        // A per-user setting raises no propertyChanged the way the project's
        // own Metronome switch does (sapplication.cpp), so a live lane already
        // up would not otherwise see this until its next unrelated rebuild.
        SApplication::app().liveLanesChanged();
    } );

    // "COUNT IN WHILE RECORDING" - a convenience on/off toggle over the SAME
    // SOpt::CountInBars the Options dialog's spinbox edits (0..8 bars, 0 =
    // off - soptions.h). A second enable flag was considered and rejected:
    // the spinbox already treats 0 as "off" everywhere it is read
    // (sliveplanbuilder's countIn gate, SApplication's preamble), so a second
    // flag could only disagree with it. Unchecking stashes the current bar
    // count in metronomeLastCountInBars_ and writes 0; checking restores it,
    // or falls back to 2 bars (record_count_in.qxa's own count-in) if nothing
    // was stashed this session yet.
    const int countIn = SSettings::instance()
        .value( SOpt::CountInBars, SOpt::def( SOpt::CountInBars ) ).toInt();
    QAction *ci = menu.addAction( QStringLiteral( "Count in while recording" ) );
    ci->setCheckable( true );
    ci->setChecked( countIn > 0 );
    ci->setToolTip( QStringLiteral(
        "On/off for the count-in bar count (Edit -> Options -> Audio); "
        "unchecking writes 0 bars, checking restores the last count." ) );
    QObject::connect( ci, &QAction::triggered, this, [this]( bool checked ) {
        if( checked ) {
            const int bars = metronomeLastCountInBars_ > 0
                                 ? metronomeLastCountInBars_ : 2;
            SSettings::instance().setValue( SOpt::CountInBars, bars );
        } else {
            const int cur = SSettings::instance()
                .value( SOpt::CountInBars, SOpt::def( SOpt::CountInBars ) )
                .toInt();
            if( cur > 0 ) metronomeLastCountInBars_ = cur;
            SSettings::instance().setValue( SOpt::CountInBars, 0 );
        }
    } );

    menu.exec( QCursor::pos() );
}

void SMainWindow::toggleCycle()
{
    SApplication::app().submitAction( new SCycleAction( SToggleSettingAction::Toggle ) );
}

// Proposal 60 M10: a preference, written directly (not an SAction, as every
// per-user toggle is), and the live lane told at once; its plan signature
// would see it on the next demand tick anyway.
void SMainWindow::toggleConstrainDelayCompensation( bool on )
{
    SSettings::instance().setValue( SOpt::ConstrainDelayCompensation, on );
    SApplication::app().liveLanesChanged();
}

void SMainWindow::togglePunch()
{
    // From the STORED value, not the button's: QAction has already flipped
    // its own checked state by the time triggered() arrives, and the property
    // is what the recorders read. The button follows the property back
    // through onProjectPropertyChanged.
    SProject *project = SApplication::app().getCurrentProject();
    if( !project ) return;
    const bool on = srecrange::resolve( project ).punch;
    // UNDOABLE (QBX-174, the author's decision): Punch decides what the next
    // take does, it is saved with the project, and toggling it is an edit --
    // one undo step that dirties the project, like any Project Settings
    // change (QBX-326). Cycle's toggle is the older, non-undoable kind.
    SApplication::app().submitAction(
        new SSetPropertyAction( QString::fromLatin1( SProjectProps::Punch ),
                                QVariant( !on ), true ) );
    // A refused submit changes no property and so sends no propertyChanged;
    // put back the checked state the click flipped.
    actPunch_->setChecked( srecrange::resolve( project ).punch );
}

void SMainWindow::pickRecordMode_( QAction *item )
{
    SProject *project = SApplication::app().getCurrentProject();
    if( !project || !item ) return;
    const QString want = item->data().toString();
    // UNDOABLE (the author's decision of 2026-12-02, QBX-170): the record mode
    // is saved with the project and decides what the next take does, so a
    // change is an edit -- one undo step that dirties the project, as the
    // Punch toggle and Project Settings' Apply are. Its undo REMOVES the key
    // when the project never stated one (set-property's own inverse).
    //
    // Picking the mode already in force is no edit: the comparison is with
    // srecmode::projectMode(), what the recorders read, so a project that
    // states nothing and reads `takes` takes no undo step for "Takes".
    if( SProjectProps::isRecordMode( want )
        && want != srecmode::projectMode( project ) ) {
        SApplication::app().submitAction(
            new SSetPropertyAction( QString::fromLatin1( SProjectProps::RecordMode ),
                                    QVariant( want ), true ) );
    }
    // The group checked the picked item before anything was submitted; a
    // no-op or a refused submit sends no propertyChanged, so put the check
    // back on what the project says.
    refreshRecordModeSelector_();
}

void SMainWindow::useRecordModeAsDefault_()
{
    SProject *project = SApplication::app().getCurrentProject();
    if( !project ) return;
    // The PROJECT's mode, in the INI's spelling, into SOpt::MidiRecordMode --
    // the one per-user key it may write, and nothing else: no property, no
    // undo step. Plan 53 §5.2's "explicit" item: picking a mode above never
    // reaches the INI, so a project's mode becomes the default only here.
    const QString mode = srecmode::projectMode( project );
    const QString ini = srecmodeseed::storeAsDefault( mode );
    TW_LOGI( "ui.shell", "[RECORD-MODE] new projects will start in '%s' "
                         "(midi/recordMode=%s)",
             mode.toUtf8().constData(), ini.toUtf8().constData() );
    if( statusBar() )
        statusBar()->showMessage(
            tr( "New projects will start in record mode: %1" ).arg( mode ), 4000 );
}

void SMainWindow::refreshRecordModeSelector_()
{
    if( !actRecordMode_ || !recordModeGroup_ ) return;
    SProject *project = paletteProject_.data();
    if( !project ) return;   // unbound: keep the last project's state, greyed
    const QString mode = srecmode::projectMode( project );
    const RecordModeRow *row = &kRecordModeRows[0];
    for( const RecordModeRow &r : kRecordModeRows )
        if( mode == QLatin1String( r.mode ) ) { row = &r; break; }
    for( QAction *m : recordModeGroup_->actions() )
        m->setChecked( m->data().toString() == QLatin1String( row->mode ) );
    const QString glyph = QString::fromLatin1( row->glyph );
    if( actRecordMode_->iconText() != glyph ) {
        actRecordMode_->setIcon( makePaletteIcon( glyph ) );
        actRecordMode_->setIconText( glyph );
    }
    actRecordMode_->setToolTip(
        tr( "Record mode: %1\n"
            "How a recording lands on material already there, for this project.\n"
            "A track or folder can override it; its head then shows a mark on R." )
            .arg( tr( row->label ) ) );
    actRecordModeDefault_->setToolTip(
        tr( "Start every project you create from now on in \"%1\"" )
            .arg( tr( row->label ) ) );
}

bool SMainWindow::eventFilter( QObject *watched, QEvent *event )
{
    if( watched == tempoSpin_ && event->type() == QEvent::KeyPress ) {
        QKeyEvent *ke = static_cast<QKeyEvent*>( event );
        if( ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter ) {
            // Let the spin box interpret and commit the typed text first (it is
            // keyboardTracking=false, so the value lands on this very key), then
            // give the focus back. Deferred to the event loop for exactly that
            // ordering — clearing focus inside the filter would commit through
            // the focus-out path instead and swallow the keypress semantics.
            QTimer::singleShot( 0, this, [this]() {
                if( !tempoSpin_ ) return;
                tempoSpin_->clearFocus();
                QWidget *back = tempoPrevFocus_;
                if( !back || !back->isVisible() ) back = projectRootWidget_;
                if( back ) back->setFocus( Qt::OtherFocusReason );
            } );
        }
    }
    return QMainWindow::eventFilter( watched, event );
}

// Headless test mode never opens the project through the window —
// SActionRunner sets it straight on SApplication — so the arranger does not
// exist yet. Build it the same way openProject() does; later test entry points
// in the same script then share this one view (and its zoom/scroll).
// Build the master editor and install it as tab 0 of the view shell
// (proposal 09 §2). One place, so the three call sites that used to assign
// projectRootWidget_ and call setCentralWidget cannot drift apart.
void SMainWindow::installMasterEditor_()
{
    // The project is NOT always this window's own: a headless --test-case run
    // never opens one through the window -- SActionRunner sets it straight on
    // SApplication -- so currentProject_ stays null for the whole run. Reading
    // only currentProject_ here made this a no-op in every such run, so
    // ensureArranger_() returned null and 34 UI cases segfaulted on the first
    // dereference. That is exactly the ordering ensureArranger_ was written to
    // handle, and its own comment says so.
    SProject *proj = currentProject_ ? currentProject_
                                     : SApplication::app().getCurrentProject();
    // check_root_resolution: master -- installMasterEditor_ installs the MASTER's editor; the name says so
    if( !proj || !proj->masterRoot() ) return;
    // A later load INTO this project gives it a new master root under the
    // tab this call is about to install (QBX-316). Pointer-to-member, so
    // UniqueConnection holds across the repeated installs.
    connect( proj, &SProject::loaded, this, &SMainWindow::rebindAfterLoad_,
             Qt::UniqueConnection );
    if( !viewTabs_ ) {
        viewTabs_ = new SViewTabs( centralHost_ );
        centralHost_->addWidget( viewTabs_ );
        centralHost_->setCurrentWidget( viewTabs_ );
    }
    // check_root_resolution: master -- installMasterEditor_ installs the MASTER's editor; the name says so
    QWidget *editor = proj->masterRoot()->getDetailEditWidget( this );
    // check_root_resolution: master -- installMasterEditor_ installs the MASTER's editor; the name says so
    viewTabs_->setMasterEditor( proj->masterRoot(), editor,
                                tr( "Arrangement" ) );
    // projectRootWidget_ stays the widget the rest of this file pokes for
    // repaints and focus; it is now the SHELL rather than the arranger, which
    // is why every cast to SStdMixerView* had to move to ensureArranger_().
    projectRootWidget_ = viewTabs_;
    viewTabs_->show();
}

// QBX-316. A load that goes INTO the current SProject -- the `load-project`
// verb, from a .qxa or a --run-actions script -- gives the project a new master
// root and lets the old one go. Nothing else tells the shell: the project
// pointer does not change, and the old root's death is a deferred delete. Left
// alone, the master tab kept the PREVIOUS root's arranger, every reach-through
// answered from the previous document, and once that root was deleted its
// view -- still connected to the project's arrangementChanged() -- rebuilt its
// rows from freed memory (lane_view_persists, a SEGFAULT 3 in 3) while
// onRootDestroyed() removed the tab and left the set empty (tabs_master_only).
//
// File -> Open never gets here with a shell: closeProject() detached it before
// the load, and openProjectFile() installs afterwards. So this is the window
// doing what that path does, for the one route that bypasses it.
//
// The old editors MUST be destroyed: SViewTabs::setMasterEditor() only
// detaches them, and a detached view stays connected to the project's
// arrangementChanged() and rebuilds its rows from the old root once that dies
// (sabotage "no delete": lane_view_persists SEGFAULTs 3 in 3). They are
// deleted NOW rather than deleteLater()d so that no signal can reach a stale
// view at all, whatever order the deferred deletes arrive in. That ordering
// argument is NOT gated: a deleteLater() here was measured passing both gates.
void SMainWindow::rebindAfterLoad_()
{
    SProject *proj = qobject_cast<SProject *>( sender() );
    if( !proj || proj != SApplication::app().getCurrentProject() ) return;
    if( !viewTabs_ ) return;
    // check_root_resolution: master -- rebinds the MASTER tab to the master the load installed
    SObject *master = proj->masterRoot();
    if( !master ) return;
    if( viewTabs_->masterEditor() && viewTabs_->editorFor( master )
        == viewTabs_->masterEditor() ) return;

    QList<QWidget *> stale;
    for( int i = 0; i < viewTabs_->count(); ++i )
        if( QWidget *w = viewTabs_->widget( i ) ) stale.append( w );

    installMasterEditor_();
    linkEventEditorAxis();

    for( QWidget *w : stale )
        if( w != viewTabs_->masterEditor() ) delete w;
    TW_LOGI( "ui.shell", "[LOAD] rebound the arranger to the loaded root "
                         "(%d stale editor(s) dropped)", int( stale.size() ) );
}

SViewTabs *SMainWindow::ensureViewShell()
{
    if( !viewTabs_ ) installMasterEditor_();
    return viewTabs_;
}


// A path handed to one of the gesture entry points below may carry its own root
// qualifier ("Drums:0"); with none, it means the root the ACTIVE arranger
// edits. Resolving it against the project's MASTER while handing the result to
// an arrangement's view is exactly the mismatch proposal 09 D21 exists to
// prevent -- and it is the shape that made assert-clip-window read the wrong
// clip for three sessions.
static SObject *sGestureRoot( SProject *proj, SStdMixerView *v,
                              const QString &spec, QList<int> &idxOut )
{
    const strackpath::QualifiedPath q = strackpath::parseQualified( spec );
    idxOut = q.idx;
    const QString name = ( q.root.isEmpty() && v ) ? v->rootName() : q.root;
    return splacements::rootNamed( proj, name );
}

SStdMixerView *SMainWindow::ensureArranger_()
{
    // The ACTIVE tab's arranger (proposal 09 §2). With only the master open --
    // which is every case today -- this is the same widget it always was.
    if( viewTabs_ ) {
        if( SStdMixerView *v =
                dynamic_cast<SStdMixerView*>( viewTabs_->activeEditor() ) )
            return v;
    }
    SProject *proj = SApplication::app().getCurrentProject();
    // check_root_resolution: master -- installMasterEditor_ installs the MASTER's editor; the name says so
    if( !proj || !proj->masterRoot() ) return NULL;
    installMasterEditor_();
    linkEventEditorAxis();
    return viewTabs_
        ? dynamic_cast<SStdMixerView*>( viewTabs_->activeEditor() ) : NULL;
}

// AC-a3: Ctrl/Cmd-A's default answer. Every clip on every lane of the ACTIVE
// arranger's own root becomes selected, as ONE undoable action — an
// arrangement tab and the master keep independent selections (proposal 09
// §3), so this reads v->rootName() rather than assuming the master.
void SMainWindow::selectAllInActiveArranger()
{
    SStdMixerView *v = ensureArranger_();
    SProject *proj = SApplication::app().getCurrentProject();
    if( !v || !proj ) return;
    SObject *root = splacements::rootNamed( proj, v->rootName() );
    if( !root ) return;

    SSelectionManager mgr;
    QList<QList<int>> paths = mgr.allClipPaths( root );
    SAction *action = new SSetSelectionAction( paths );
    action->setPathRoot( v->rootName() );
    SApplication::app().submitAction( action );
}

// Ctrl(Cmd)+Shift+A's default answer: clear the ACTIVE arranger's own
// selection, as ONE undoable action. NOT SApplication::submitClearSelection
// Action() — that helper builds a bare SClearSelectionAction with no path
// root, which SClearSelectionAction::apply() reads as the MASTER
// (sclearselectionaction.cpp:15,18: pathRoot_ defaults empty), so a Ctrl-
// Shift-A on an arrangement tab would clear the master's selection instead of
// its own. setPathRoot(v->rootName()) here is what selectAllInActiveArranger()
// does for the identical reason, immediately above.
void SMainWindow::deselectAllInActiveArranger()
{
    SStdMixerView *v = ensureArranger_();
    if( !v ) return;

    SAction *action = new SClearSelectionAction();
    action->setPathRoot( v->rootName() );
    SApplication::app().submitAction( action );
}

// See the header comment. Runs the tail openProjectFile() runs after a
// successful load (build the central widget, wire the docks, title the
// window) without the load itself -- the project already exists and is
// already the app's current one by the time --run-actions gets here.
void SMainWindow::adoptCurrentProject()
{
    SProject *proj = SApplication::app().getCurrentProject();
    if( !proj || currentProject_ == proj ) return;

    currentProject_ = proj;
    ensureArranger_();
    createDocksToolbars();
    attachTrackDetail();
    attachMixerPane();
    attachClipProperties();
    attachEventEditor();
    attachTransportReadout();
    attachStatusIndicators_();

    // A script that itself did `load-project` already stamped this via
    // SLoadProjectAction::apply() -> SProject::setProjectFilePath(); a
    // script that built a project from scratch leaves it empty, same as a
    // fresh fileNew() project.
    currentFilePath_ = proj->projectFilePath();
    updateWindowTitle();
    syncPaletteToProject( currentProject_ );
}

bool SMainWindow::hoverClipEdge( int rowIdx, int clipIdx, int grabWhere )
{
    SStdMixerView *v = ensureArranger_();
    if( !v ) return false;
    return v->hoverClipEdge( rowIdx, clipIdx, grabWhere );
}

QString SMainWindow::describeFadeHandles( int rowIdx, int clipIdx, int w, int h )
{
    SStdMixerView *v = ensureArranger_();
    if( !v || !v->contentView() ) return QString();
    if( w > 0 && h > 0 )
        sResizeAndSettle( this, v, w + v->getTrackControlWidth() + 48, h + 160 );
    QCoreApplication::processEvents( QEventLoop::ExcludeUserInputEvents );
    return v->describeFadeHandles( rowIdx, clipIdx );
}

bool SMainWindow::dragClipEdge( int rowIdx, int clipIdx, int grabWhere,
                                offset_t dropTime, bool upperHalf,
                                Qt::KeyboardModifiers mods, int phase )
{
    SStdMixerView *v = ensureArranger_();
    if( !v ) return false;
    return v->dragClipEdge( rowIdx, clipIdx, grabWhere, dropTime, upperHalf,
                            mods, phase );
}

bool SMainWindow::doubleClickClip( int rowIdx, int clipIdx )
{
    SStdMixerView *v = ensureArranger_();
    if( !v ) return false;
    return v->doubleClickClip( rowIdx, clipIdx );
}

bool SMainWindow::groupTrackGesture( const QString &trackPath, bool ungroup )
{
    SStdMixerView *v = ensureArranger_();
    if( !v ) return false;
    SProject *proj = SApplication::app().getCurrentProject();
    QList<int> idx_;
    SObject *root = sGestureRoot( proj, v, trackPath, idx_ );
    SObject *lane = splacements::laneAt( root, idx_ );
    STrack *track = dynamic_cast<STrack *>( lane );
    if( !track ) return false;
    return v->groupGesture( track, ungroup );
}

// Resolve an index-path from the root mixer to a track, for the testkit
// entry points below. NULL when the path names no lane.
static STrack *trackAtPath_( const QString &trackPath )
{
    SProject *proj = SApplication::app().getCurrentProject();
    // Same rule as sGestureRoot: a qualifier in the text wins, otherwise the
    // root the ACTIVE arranger edits (proposal 09 D21). This helper takes no
    // view argument, so it asks the shell for the active one.
    const strackpath::QualifiedPath q_ = strackpath::parseQualified( trackPath );
    QString name_ = q_.root;
    if( name_.isEmpty() ) {
        for( QWidget *w : QApplication::topLevelWidgets() ) {
            if( SMainWindow *win = qobject_cast<SMainWindow *>( w ) ) {
                if( SViewTabs *tabs = win->viewTabs() ) {
                    if( SStdMixerView *av =
                            dynamic_cast<SStdMixerView *>( tabs->activeEditor() ) )
                        name_ = av->rootName();
                }
                break;
            }
        }
    }
    SObject *root = splacements::rootNamed( proj, name_ );
    if( !root ) return nullptr;
    SObject *lane = splacements::laneAt( root, q_.idx );
    return dynamic_cast<STrack *>( lane );
}

// --- the media browser's test entry points (proposal 38 gate 2) ------------

bool SMainWindow::mediaBrowserSetSource( const QString &sourceId )
{
    if( !mediaBrowser_ ) return false;
    return mediaBrowser_->selectSource( sourceId );
}

bool SMainWindow::mediaBrowserSetPath( const QString &path,
                                       const QString &expandRow )
{
    if( !mediaBrowser_ ) return false;
    if( !path.isEmpty() && !mediaBrowser_->setBrowsePath( path ) ) return false;
    if( expandRow.isEmpty() ) return true;
    // An expand can only be asked for once the row EXISTS, and the listing that
    // creates it is async -- so the verb waits for the root listing before
    // calling this a second time with the row name. Reporting false here is
    // therefore "no such directory row", which is a case bug, not a timing one.
    return mediaBrowser_->expandRowNamed( expandRow );
}

bool SMainWindow::mediaBrowserActivate( const QString &rowName )
{
    if( !mediaBrowser_ ) return false;
    return mediaBrowser_->activateRowNamed( rowName );
}

bool SMainWindow::mediaBrowserSearch( const QString &needle, bool recursive,
                                      bool viaDebounce )
{
    if( !mediaBrowser_ ) return false;
    return mediaBrowser_->setSearch( needle, recursive, viaDebounce );
}

bool SMainWindow::mediaBrowserSetFilter( const QString &categories )
{
    if( !mediaBrowser_ ) return false;
    return mediaBrowser_->setCategories( categories );
}

QString SMainWindow::mediaBrowserTag( const QString &name, const QStringList &tags )
{
    if( !mediaBrowser_ ) return QStringLiteral( "no media browser" );
    return mediaBrowser_->tagRowNamed( name, tags );
}

QStringList SMainWindow::mediaBrowserMenuItems( int row, const QString &name )
{
    if( !mediaBrowser_ ) return {};
    return mediaBrowser_->rowMenuItems( row, name );
}

QString SMainWindow::mediaBrowserMenuTrigger( int row, const QString &name,
                                              const QString &item, const bool *answer,
                                              const QString *text )
{
    if( !mediaBrowser_ ) return QStringLiteral( "no media browser" );
    return mediaBrowser_->triggerRowMenuItem( row, name, item, answer, text );
}

bool SMainWindow::mediaBrowserExpandAt( int row )
{
    return mediaBrowser_ && mediaBrowser_->expandRowAt( row );
}

QString SMainWindow::dropFilesOn( const QString &target, const QStringList &paths,
                                  const bool *answer, const QString &trackPath,
                                  offset_t timePos )
{
    if( target == QLatin1String( "media-browser" ) ) {
        if( !mediaBrowser_ ) return QStringLiteral( "no media browser" );
        return mediaBrowser_->dropFiles( paths, answer );
    }
    if( target == QLatin1String( "arranger" ) ) {
        // QBX-376: the arranger asks no question either.
        Q_UNUSED( answer );
        SStdMixerView *v = ensureArranger_();
        SMVActualView *canvas = v ? v->contentView() : nullptr;
        if( !canvas ) return QStringLiteral( "no arranger" );
        STrack *track = trackAtPath_( trackPath );
        const int rowIdx = track ? v->rowIndexOfTrack( track ) : -1;
        if( rowIdx < 0 ) return QStringLiteral( "no lane at track path %1" ).arg( trackPath );
        const int th = v->rowHeight( rowIdx );
        const int y  = canvas->laneTop( rowIdx ) + th / 2;
        const int x  = canvas->getXPosOfOffset( timePos );
        if( x < 0 || y < 0 ) return QStringLiteral( "the drop point is off the canvas" );
        // Never shown headless: grow the canvas so the point is inside it, as
        // mediaBrowserDrag does.
        if( canvas->width() < x + 64 || canvas->height() < y + th + 64 )
            canvas->resize( qMax( canvas->width(), x + 64 ), qMax( canvas->height(), y + th + 64 ) );
        QList<QUrl> urls;
        for( const QString &p : paths ) urls << QUrl::fromLocalFile( QFileInfo( p ).absoluteFilePath() );
        QMimeData mime;
        mime.setUrls( urls );
        const QPoint at( x, y );
        // The THREE events (see mediaBrowserDrag). The move starts with the
        // enter's verdict, as Qt carries it over; a handler that ignores the
        // move refuses the drop.
        QDragEnterEvent enter( at, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier );
        QApplication::sendEvent( canvas, &enter );
        if( !enter.isAccepted() ) return QStringLiteral( "the arranger takes no such drop" );
        QDragMoveEvent move( at, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier );
        move.setAccepted( true );
        QApplication::sendEvent( canvas, &move );
        if( !move.isAccepted() ) return QStringLiteral( "the arranger refused the drag move" );
        QDropEvent drop( QPointF( at ), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier );
        QApplication::sendEvent( canvas, &drop );
        if( !drop.isAccepted() ) return QStringLiteral( "the arranger refused the drop" );
        return QString();
    }
    if( target != QLatin1String( "assets" ) )
        return QStringLiteral( "no drop target \"%1\"" ).arg( target );
    if( !externFileList_ ) return QStringLiteral( "no asset store" );
    // The asset store asks no question: `answer` has nothing to stand in for.
    Q_UNUSED( answer );
    QList<QUrl> urls;
    for( const QString &p : paths ) urls << QUrl::fromLocalFile( QFileInfo( p ).absoluteFilePath() );
    QMimeData mime;
    mime.setUrls( urls );
    QWidget *vp = externFileList_->viewport();
    // Never shown headless: give the list a size to drop into.
    if( vp->width() < 32 || vp->height() < 32 )
        externFileList_->resize( qMax( externFileList_->width(), 200 ),
                                 qMax( externFileList_->height(), 200 ) );
    const QPoint at( qMax( 1, vp->width() / 2 ), qMax( 1, vp->height() / 2 ) );
    // THREE events, as mediaBrowserDrag sends them: a Drop with no target a
    // DragEnter established is discarded by Qt.
    QDragEnterEvent enter( at, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier );
    QApplication::sendEvent( vp, &enter );
    if( !enter.isAccepted() ) return QStringLiteral( "the asset store takes no such drop" );
    QDragMoveEvent move( at, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier );
    QApplication::sendEvent( vp, &move );
    QDropEvent drop( QPointF( at ), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier );
    QApplication::sendEvent( vp, &drop );
    if( !drop.isAccepted() ) return QStringLiteral( "the asset store refused the drop" );
    return QString();
}

QString SMainWindow::describeMediaBrowser() const
{
    return mediaBrowser_ ? mediaBrowser_->describe() : QString();
}

bool SMainWindow::mediaBrowserBusy() const
{
    return mediaBrowser_ && mediaBrowser_->isBusy();
}

// The drag, end to end and with no shortcut in it: the panel builds the REAL
// QMimeData its startDrag() builds, and the arranger's REAL dropEvent consumes
// it. Everything in between -- the x/y the drop is delivered at, the row it
// resolves to, the snap, the index-path it derives, the SAddSampleAction it
// submits -- is production code. A verb that submitted `add-sample` itself
// would pass while the gesture was broken (testkit CONTRACT inv. 5).
//
// `trackPath` and `timePos` are turned into PIXELS here, exactly as
// SStdMixerView::dragClipEdge turns its own arguments into pixels, because the
// drop handler reads the position off the event and nothing else.
bool SMainWindow::mediaBrowserDrag( int row, const QString &name,
                                    const QString &trackPath, offset_t timePos,
                                    bool belowLastTrack,
                                    Qt::KeyboardModifiers modifiers )
{
    if( !mediaBrowser_ ) return false;
    SStdMixerView *v = ensureArranger_();
    if( !v ) return false;
    SMVActualView *canvas = v->contentView();
    if( !canvas ) return false;

    // The pixel this drop lands at, and the row height used only to size the
    // off-screen canvas below. `belowLastTrack` targets the empty canvas space
    // dropEvent's own "no row here" branch resolves — trackPath names no track
    // yet, on purpose, so it is not consulted at all in that case.
    int th, y;
    if( belowLastTrack ) {
        th = canvas->getTrackHeight();
        y  = canvas->lanesBottom() + th / 2;
    } else {
        STrack *track = trackAtPath_( trackPath );
        if( !track ) {
            qWarning() << "media-browser-drag: no track at path" << trackPath;
            return false;
        }
        const int rowIdx = v->rowIndexOfTrack( track );
        if( rowIdx < 0 ) {
            qWarning() << "media-browser-drag: track" << trackPath << "has no lane";
            return false;
        }
        th = v->rowHeight( rowIdx );
        y  = canvas->laneTop( rowIdx ) + th / 2;
    }

    QMimeData *mime = mediaBrowser_->createDragMime( row, name );
    if( !mime ) {
        // A DIRECTORY row, an out-of-range row, an unknown name, or a source
        // whose payload this gate does not ship. Refused, never a drop of
        // something else.
        qWarning() << "media-browser-drag: no draggable row for row" << row
                   << "name" << name;
        return false;
    }

    const int x = canvas->getXPosOfOffset( timePos );
    if( x < 0 || y < 0 ) { delete mime; return false; }

    // The window is never shown in a headless run, so the canvas may be smaller
    // than the point we are dropping at -- and rowAtViewY / getTimeOf are pure
    // arithmetic that would happily answer for a point outside it. Grow it, the
    // same way dragClipEdge does, so the drop lands inside the widget.
    if( canvas->width() < x + 64 || canvas->height() < y + th + 64 )
        canvas->resize( qMax( canvas->width(), x + 64 ),
                        qMax( canvas->height(), y + th + 64 ) );

    // THE GESTURE IS THREE EVENTS, NOT ONE, AND THAT IS NOT DECORATION.
    // Qt refuses a bare Drop: QApplication::notify tracks the drag TARGET that
    // a DragEnter established, and a Drop arriving with no active target is
    // discarded before QWidget::event ever sees it (measured -- sendEvent
    // returns false and dropEvent is not called, whether or not the widget is
    // visible; a Qt::WA_DontShowOnScreen show() does not help either). With the
    // enter and the move sent first, the whole sequence delivers to a window
    // that was never shown -- which is what a headless run needs, because a qxa
    // run on Windows uses the REAL platform plugin and a shown window would
    // appear on the developer's screen.
    //
    // It is also better coverage: dragEnterEvent and dragMoveEvent are the two
    // handlers that decide whether the arranger accepts this MIME type at all,
    // and a verb that skipped them would pass on a build that rejected it.
    QDragEnterEvent enter( QPoint( x, y ), Qt::CopyAction, mime,
                           Qt::LeftButton, modifiers );
    QApplication::sendEvent( canvas, &enter );
    QDragMoveEvent move( QPoint( x, y ), Qt::CopyAction, mime,
                         Qt::LeftButton, modifiers );
    QApplication::sendEvent( canvas, &move );
    QDropEvent drop( QPointF( x, y ), Qt::CopyAction, mime,
                     Qt::LeftButton, modifiers );
    const bool delivered = QApplication::sendEvent( canvas, &drop );
    const bool accepted  = drop.isAccepted();
    delete mime;   // the events do not take ownership

    if( !enter.isAccepted() ) {
        qWarning() << "media-browser-drag: the arranger refused the drag ENTER "
                      "-- it does not accept this MIME type";
        return false;
    }
    if( !delivered || !accepted ) {
        // dropEvent returns without accepting when it cannot resolve the row,
        // the track or the project.
        qWarning() << "media-browser-drag: the arranger refused the drop at"
                   << x << y << "belowLastTrack=" << belowLastTrack;
        return false;
    }
    return true;
}

QMimeData *SMainWindow::mediaBrowserDragMime( int row, const QString &name ) const
{
    return mediaBrowser_ ? mediaBrowser_->createDragMime( row, name ) : nullptr;
}

bool SMainWindow::selectTrackGesture( const QString &trackPath,
                                      Qt::KeyboardModifiers mods )
{
    SStdMixerView *v = ensureArranger_();
    if( !v ) return false;
    STrack *track = trackAtPath_( trackPath );
    if( !track ) return false;
    return v->tkClickTrackHead( track, mods );
}

bool SMainWindow::toggleTrackHead( const QString &trackPath,
                                   const QString &which, bool on )
{
    SStdMixerView *v = ensureArranger_();
    if( !v ) return false;
    STrack *track = trackAtPath_( trackPath );
    if( !track ) return false;
    return v->tkToggleTrackHead( track, which, on );
}

bool SMainWindow::clickMonitorSpeaker( const QString &trackPath,
                                       const QString &button, const QString &item )
{
    SStdMixerView *v = ensureArranger_();
    if( !v ) return false;
    STrack *track = trackAtPath_( trackPath );
    if( !track ) return false;
    return v->tkClickMonitorSpeaker( track, button, item );
}

bool SMainWindow::pickArmMenu( const QString &trackPath, const QString &path )
{
    SStdMixerView *v = ensureArranger_();
    if( !v ) return false;
    STrack *track = trackAtPath_( trackPath );
    if( !track ) return false;
    return v->tkPickArmMenu( track, path );
}

QString SMainWindow::describeMonitorMenu( const QString &trackPath, const QString &which )
{
    SStdMixerView *v = ensureArranger_();
    if( !v ) return QString();
    STrack *track = trackAtPath_( trackPath );
    if( !track ) return QString();
    return v->tkDescribeMonitorMenu( track, which );
}

bool SMainWindow::dragTrackHead( const QString &trackPath, int targetRow,
                                 bool nestOnto )
{
    SStdMixerView *v = ensureArranger_();
    if( !v ) return false;
    STrack *track = trackAtPath_( trackPath );
    if( !track ) return false;
    return v->tkDragTrackHead( track, targetRow, nestOnto );
}

bool SMainWindow::sendFaderKey( const QString &trackPath, const QString &key )
{
    SStdMixerView *v = ensureArranger_();
    if( !v ) return false;
    STrack *track = trackAtPath_( trackPath );
    if( !track ) return false;
    return v->tkSendFaderKey( track, key );
}

// QBX-207: the arranger context menu, aimed and read, then one item performed.
//
// Both halves share one private helper because a DESCRIBE that aimed the menu
// differently from the TRIGGER would be the one thing a menu gate must not do:
// assert what one menu offers and then click another.
static SStdMixerView *sAimArrangerMenu( SMainWindow *win, SStdMixerView *v,
                                        STrack *track, offset_t at,
                                        int clipIndex, int takeRow )
{
    (void) win;
    if( !v || !track ) return nullptr;
    // clipIndex < 0 means "the pointer was on the lane, not on a clip", which
    // is the branch the New MIDI clip item lives in. A non-negative index
    // addresses one of the lane's own children, as a right-click on a clip
    // would leave it.
    SLink *clip = nullptr;
    if( clipIndex >= 0 ) {
        const SChildLinks kids = track->childLinks();
        if( clipIndex >= kids.size() ) return nullptr;
        clip = kids.at( clipIndex );
    }
    // takeRow >= 0 aims the SUB-LANE showing that take rather than the
    // track's own lane (QBX-211), which is the only state in which the
    // builder offers "Play <take> alone" at all.
    v->tkAimMenu( track, at, clip, takeRow );
    return v;
}

QString SMainWindow::describeArrangerMenu( const QString &trackPath,
                                           offset_t at, int clipIndex,
                                           int takeRow )
{
    SStdMixerView *v = ensureArranger_();
    if( !v ) return QString();
    STrack *track = trackAtPath_( trackPath );
    if( !sAimArrangerMenu( this, v, track, at, clipIndex, takeRow ) )
        return QString();
    return v->describeMenu();
}

bool SMainWindow::triggerArrangerMenu( const QString &trackPath, offset_t at,
                                       int clipIndex, const QString &item,
                                       int takeRow )
{
    SStdMixerView *v = ensureArranger_();
    if( !v ) return false;
    STrack *track = trackAtPath_( trackPath );
    if( !sAimArrangerMenu( this, v, track, at, clipIndex, takeRow ) )
        return false;
    return v->tkTriggerMenu( item );
}

bool SMainWindow::queueSampleFile( const QString &path )
{
    SStdMixerView *v = ensureArranger_();
    if( !v ) return false;
    v->tkQueueSampleFile( path );
    return true;
}

// QBX-206's twin of the above: one HELD drag rather than one keystroke.
bool SMainWindow::dragFader( const QString &trackPath, double db, int steps )
{
    SStdMixerView *v = ensureArranger_();
    if( !v ) return false;
    STrack *track = trackAtPath_( trackPath );
    if( !track ) return false;
    return v->tkDragFaderDb( track, db, steps );
}

bool SMainWindow::setHeadFaderDb( const QString &trackPath, double db )
{
    SStdMixerView *v = ensureArranger_();
    if( !v ) return false;
    STrack *track = trackAtPath_( trackPath );
    if( !track ) return false;
    return v->tkSetFaderDb( track, db );
}

bool SMainWindow::clickLane( const QString &trackPath, offset_t time,
                             Qt::KeyboardModifiers mods )
{
    SStdMixerView *v = ensureArranger_();
    if( !v ) return false;
    STrack *track = trackAtPath_( trackPath );
    if( !track ) return false;
    return v->clickLane( track, time, mods );
}

bool SMainWindow::pressArrangerKey( const QString &key, QString *taken )
{
    SStdMixerView *v = ensureArranger_();
    if( !v ) return false;
    return v->tkPressKey( key, taken );
}

bool SMainWindow::bandSelect( const QString &fromTrack, int fromTakeRow,
                              offset_t fromTime, const QString &toTrack,
                              int toTakeRow, offset_t toTime,
                              Qt::KeyboardModifiers mods )
{
    SStdMixerView *v = ensureArranger_();
    if( !v ) return false;
    STrack *from = trackAtPath_( fromTrack );
    STrack *to = trackAtPath_( toTrack );
    if( !from || !to ) return false;
    return v->bandSelect( from, fromTakeRow, fromTime, to, toTakeRow, toTime,
                          mods );
}

bool SMainWindow::doubleClickLane( const QString &trackPath, offset_t time,
                                   Qt::KeyboardModifiers mods )
{
    SStdMixerView *v = ensureArranger_();
    if( !v ) return false;
    STrack *track = trackAtPath_( trackPath );
    if( !track ) return false;
    return v->doubleClickLane( track, time, mods );
}

bool SMainWindow::wheelScrollArranger( int deltaY, Qt::KeyboardModifiers mods )
{
    SStdMixerView *v = ensureArranger_();
    if( !v ) return false;
    return v->wheelScroll( deltaY, mods );
}

bool SMainWindow::sendSelectAllShortcut()
{
    QWidget *focus = QApplication::focusWidget();
    if( focus ) {
        // Qt's own precedence: a ShortcutOverride reaches the focus widget
        // BEFORE a WindowShortcut-context QAction is even considered. Accept
        // it there (a piano roll, a QLineEdit) and the ordinary KeyPress goes
        // to the SAME widget instead of anywhere else.
        QKeyEvent overrideEv( QEvent::ShortcutOverride, Qt::Key_A,
                              Qt::ControlModifier );
        QApplication::sendEvent( focus, &overrideEv );
        if( overrideEv.isAccepted() ) {
            QKeyEvent press( QEvent::KeyPress, Qt::Key_A, Qt::ControlModifier );
            QApplication::sendEvent( focus, &press );
            QKeyEvent release( QEvent::KeyRelease, Qt::Key_A,
                               Qt::ControlModifier );
            QApplication::sendEvent( focus, &release );
            return true;
        }
    }
    // Nothing claimed the override: the window's own default, exactly what a
    // real keystroke falls through to.
    selectAllInActiveArranger();
    return true;
}

bool SMainWindow::sendDeselectAllShortcut()
{
    QWidget *focus = QApplication::focusWidget();
    if( focus ) {
        QKeyEvent overrideEv( QEvent::ShortcutOverride, Qt::Key_A,
                              Qt::ControlModifier | Qt::ShiftModifier );
        QApplication::sendEvent( focus, &overrideEv );
        if( overrideEv.isAccepted() ) {
            QKeyEvent press( QEvent::KeyPress, Qt::Key_A,
                             Qt::ControlModifier | Qt::ShiftModifier );
            QApplication::sendEvent( focus, &press );
            QKeyEvent release( QEvent::KeyRelease, Qt::Key_A,
                               Qt::ControlModifier | Qt::ShiftModifier );
            QApplication::sendEvent( focus, &release );
            return true;
        }
    }
    deselectAllInActiveArranger();
    return true;
}

void SMainWindow::cleanupTakesFromMenu()
{
    cleanupTakesGesture( false, false, false, false );
}

void SMainWindow::refreshPurgeUnusedClipsEnabled_()
{
    if( !actPurgeUnusedClips_ ) return;
    // THE APP's project, not currentProject_: a scripted run sets it on
    // SApplication directly. The same list the dialog shows and the verb
    // indexes, so "enabled" and "the verb would accept a row" cannot differ.
    SProject *proj = SApplication::app().getCurrentProject();
    actPurgeUnusedClips_->setEnabled( !sunusedclips::list( proj ).isEmpty() );
}

void SMainWindow::purgeUnusedClipsFromMenu()
{
    purgeUnusedClipsGesture( nullptr );
}

int SMainWindow::purgeUnusedClipsGesture( const QList<int> *scriptedRows )
{
    SProject *proj = SApplication::app().getCurrentProject();
    const QList<sunusedclips::Entry> entries = sunusedclips::list( proj );
    if( entries.isEmpty() ) {
        TW_LOGI( "ui.shell", "purge-unused-clips: nothing to purge" );
        statusBar()->showMessage( tr( "No unused clips to purge." ), 4000 );
        return 0;
    }
    QList<int> rows;
    if( scriptedRows ) {
        rows = *scriptedRows;
    } else {
        QStringList labels;
        for( const sunusedclips::Entry &e : entries )
            labels << e.label( proj->getSRate() );
        if( !SPurgeUnusedClipsDialog::ask( this, labels, &rows ) ) return 0;
    }
    if( rows.isEmpty() ) return 0;

    // The count comes back through the sink, never from the action after the
    // submit: the history deletes an action that leaves no undo step.
    int released = 0;
    SPurgeUnusedClipsAction *act = new SPurgeUnusedClipsAction( rows, false );
    act->reportTo( &released );
    SApplication::app().submitAction( act );
    if( released > 0 )
        statusBar()->showMessage(
            tr( "Purged %n unused clip(s).", "", released ), 4000 );
    return released;
}

bool SMainWindow::purgeUnusedClipsMenuEnabled()
{
    if( !editMenu_ || !actPurgeUnusedClips_ ) return false;
    emit editMenu_->aboutToShow();
    return actPurgeUnusedClips_->isEnabled();
}

bool SMainWindow::triggerPurgeUnusedClipsMenu()
{
    if( !editMenu_ || !actPurgeUnusedClips_ ) return false;
    emit editMenu_->aboutToShow();
    // THE SEAM DOES THE REFUSAL ITSELF, as clickSoloIndicator() does.
    if( !actPurgeUnusedClips_->isEnabled() ) return false;
    actPurgeUnusedClips_->trigger();
    return true;
}

bool SMainWindow::isolateTakeGesture( const QString &clipRef, int takeRow )
{
    SStdMixerView *v = ensureArranger_();
    if( !v ) {
        TW_LOGW( "ui.shell", "isolate-take: no arranger" );
        return false;
    }
    // ROOT-QUALIFIED (QBX-243): "Drums:1,0" names the column in Drums. The
    // gesture runs on the ACTIVE arranger, so a qualifier naming any other
    // root is refused rather than resolved in the wrong tree; a bare path
    // means the active tab's root, as everywhere else in these seams. The
    // bare parse this replaces failed closed on a qualified path.
    const strackpath::QualifiedPath q = strackpath::parseQualified( clipRef );
    if( !q.root.isEmpty() && q.root != v->rootName() ) {
        TW_LOGW( "ui.shell", "isolate-take: %s names a root the active tab "
                 "(\"%s\") does not edit", qPrintable( clipRef ),
                 qPrintable( v->rootName() ) );
        return false;
    }
    return v->isolateTakeGesture( q.idx, takeRow );
}

int SMainWindow::cleanupTakesGesture( bool tracksScope, bool scripted,
                                      bool includeOriginals, bool files )
{
    SStdMixerView *v = ensureArranger_();
    if( !v ) return 0;
    const SStdMixerView::CleanupScope scope =
        tracksScope ? SStdMixerView::CleanupScope::Tracks
                    : SStdMixerView::CleanupScope::SelectionOrProject;
    if( !scripted ) return v->cleanupTakesGesture( scope, nullptr );
    SStdMixerView::CleanupTakesChoices choices;
    choices.includeOriginals = includeOriginals;
    choices.files            = files;
    return v->cleanupTakesGesture( scope, &choices );
}

bool SMainWindow::splitSelectionGesture()
{
    SStdMixerView *v = ensureArranger_();
    if( !v ) return false;
    v->ctSplitSample();
    return true;
}

bool SMainWindow::nudgeClipPitchGesture( int cents )
{
    SStdMixerView *v = ensureArranger_();
    if( !v ) return false;
    QAction *a = v->pitchActionFor( cents );
    if( !a ) {
        TW_LOGW( "ui.shell", "nudge-clip-pitch: no transpose key for %d cents "
                 "(the keys are +100, -100, +10 and -10)", cents );
        return false;
    }
    // trigger() emits whatever the enabled state (QBX-209 S4's lesson), so a
    // disabled key is refused here as the shortcut map would refuse it.
    if( !a->isEnabled() ) return false;
    a->trigger();
    return true;
}

QString SMainWindow::describeClipProperties()
{
    return clipPropsPanel_ ? clipPropsPanel_->describe() : QString();
}

// Build the REAL head off screen at the given lane geometry. Parentless and
// never shown, so no native window appears (a qxa run on Windows uses the real
// platform plugin). resize() runs the real updateLayout()/applyDensity(), which
// is the thing under test.
static std::unique_ptr<SSMVMixerControl> buildHeadForTest_( SStdMixerView &v,
                                                            STrack &track,
                                                            int headHeight,
                                                            int headWidth )
{
    auto head = std::make_unique<SSMVMixerControl>( nullptr, v, track );
    head->resize( headWidth > 0 ? headWidth : SMV_TRACK_CTRL_WIDTH,
                  headHeight > 0 ? headHeight : 1 );
    return head;
}

QString SMainWindow::describeTrackMeter( const QString &trackPath, int headHeight,
                                         int headWidth )
{
    SStdMixerView *v = ensureArranger_();
    if( !v ) return QString();

    // The APP's current project, not this window's: a headless --test-case run
    // drives SApplication directly and leaves SMainWindow::currentProject_ null.
    SProject *proj = SApplication::app().getCurrentProject();
    if( !proj ) return QString();

    // Path-addressed: the old top-level scan could not describe a nested lane's
    // head at all, so the density rules and the audibility rule had no coverage
    // there.
    QList<int> idx_;
    SObject *root = sGestureRoot( proj, v, trackPath, idx_ );
    SObject *lane = splacements::laneAt( root, idx_ );
    STrack *track = dynamic_cast<STrack *>( lane );
    if( !track ) return QString();

    auto head = buildHeadForTest_( *v, *track, headHeight, headWidth );
    return head->describeMeter();
}

// --- proposal 37 P4 test seams -------------------------------------------

// Proposal 45 AC4.1: how many LANE ROWS the arranger is showing. There was no
// row-count observable at all before this, which is why the master lane's row
// could not be gated: describeTrackHead builds a THROWAWAY head straight from
// the model and never consults rows_, so it answers the same whether the row
// exists or not. -1 = no arranger.
int SMainWindow::arrangerRowCount()
{
    SStdMixerView *v = ensureArranger_();
    return v ? v->rowCount() : -1;
}

QString SMainWindow::describeTrackHead( const QString &trackPath,
                                        int headHeight, bool live )
{
    SStdMixerView *v = ensureArranger_();
    if( !v ) return QString();
    if( live ) return v->tkDescribeTrackHead( trackAtPath_( trackPath ) );

    // The APP's project, not this window's: a headless --test-case run drives
    // SApplication directly and leaves currentProject_ null (the same reason
    // describeTrackMeter reads it here).
    SProject *proj = SApplication::app().getCurrentProject();
    if( !proj ) return QString();

    QList<int> idx_;
    SObject *root = sGestureRoot( proj, v, trackPath, idx_ );
    SObject *lane = splacements::laneAt( root, idx_ );
    STrack *track = dynamic_cast<STrack *>( lane );
    if( !track ) return QString();

    // A head built for the assertion and thrown away - parentless and never
    // shown, so no native window appears. resize() runs the real
    // updateLayout()/applyDensity(), which is the thing under test.
    SSMVMixerControl head( nullptr, *v, *track );
    head.resize( SMV_TRACK_CTRL_WIDTH, headHeight > 0 ? headHeight : 1 );
    return head.describeHead();
}


// --- fix/detail-pane-layout test seams ------------------------------------

namespace {

// Every widget a layout TREE positions inside one parent widget. Sub-layouts
// are flattened deliberately: their items live in the SAME parent coordinate
// space, so "no two of these may overlap" is one statement about the whole
// tree, not one per QBoxLayout.
void sCollectLayoutWidgets( QLayout *l, QList<QWidget *> &out )
{
    for( int i = 0; i < l->count(); ++i ) {
        QLayoutItem *item = l->itemAt( i );
        if( QWidget *w = item->widget() ) {
            if( !w->isHidden() ) out << w;
        } else if( QLayout *sub = item->layout() ) {
            sCollectLayoutWidgets( sub, out );
        }
    }
}

struct SDetailLayoutStats {
    int     crushed = 0;
    int     overlap = 0;
    QString worst;          // the first offender, named so a failure is readable
};

// The HONEST minimum: the larger of what the widget's own layout needs and
// what it was explicitly given. Qt's qSmartMinSize() REPLACES the first with
// the second when the second is set, which is precisely the mechanism that let
// a 100 px floor hide a 400 px section — so the audit must not repeat it.
int sHonestMinHeight( const QWidget *w )
{
    // A widget the author PINNED to a fixed height is not being crushed when
    // it is shorter than its own sizeHint -- it is being given exactly what it
    // asked for. `setFixedSize( 20, 20 )` on a QPushButton whose hint is 28 is
    // the arranger track head's own idiom at Full density, and reporting the
    // mixer's copy of it as 12 crushed widgets says nothing about a layout.
    // What the check is FOR is a layout that could not honour a minimum, and
    // for a pinned widget the author's number IS the minimum.
    if( w->minimumHeight() > 0 && w->minimumHeight() == w->maximumHeight() )
        return w->minimumHeight();
    return qMax( w->minimumHeight(), w->minimumSizeHint().height() );
}

// THE WIDTH TWIN (proposal 48 T11), and it is not symmetry for its own sake.
// `sAuditLayout` compared HEIGHTS only, which was right for a vertical dock
// and is BLIND to the axis a horizontal mixer pane fails on: a QHBoxLayout
// handed less than its minimum WIDTH shrinks its children side by side and
// they DO NOT OVERLAP, so a horizontally crushed pane reports
// `crushed == 0, overlap == 0` and the gate passes over the defect. Shipping
// the pane's layout gate on the height-only audit would have been this
// repository's fourth gate sitting beside the layer its defect lives in
// (proposal 39 M2, proposal 41 M5, fix/take-lane-domain).
//
// **IT ASKS THE LAYOUT, NOT THE WIDGET, AND THE ASYMMETRY WITH THE HEIGHT
// CHECK IS DELIBERATE.** The first version compared every widget's own
// `minimumSizeHint().width()` and immediately reported the Track Detail dock
// as crushed: `SPluginEffectStrip`'s Edit button is `setMaximumWidth( 70 )`
// against an 81 px hint. That is an author SQUEEZING a leaf on purpose -- a
// too-narrow button clips its label and nothing else -- whereas a too-short
// one in a vertical stack pushes its neighbours into each other, which is the
// defect the height check exists for. So the width question is asked only of
// widgets that CARRY A LAYOUT, where "handed less than the layout's minimum"
// is exactly T11's sentence and has no benign reading. Returns 0 for a leaf,
// which the caller skips.
int sHonestMinWidth( const QWidget *w )
{
    QLayout *l = w->layout();
    if( !l ) return 0;
    return qMax( w->minimumWidth(), l->minimumSize().width() );
}

void sAuditLayout( QWidget *w, SDetailLayoutStats &st )
{
    if( QLayout *l = w->layout() ) {
        QList<QWidget *> kids;
        sCollectLayoutWidgets( l, kids );
        for( int i = 0; i < kids.size(); ++i ) {
            QWidget *a = kids.at( i );
            const int minH = sHonestMinHeight( a );
            if( minH > 0 && a->height() < minH ) {
                ++st.crushed;
                if( st.worst.isEmpty() )
                    st.worst = QStringLiteral( "%1(h %2<%3)" )
                                   .arg( a->metaObject()->className() )
                                   .arg( a->height() ).arg( minH );
            }
            // The WIDTH half (proposal 48 T11), containers only -- see
            // `sHonestMinWidth`. Counted into the SAME `crushed` total: a
            // crushed widget is a crushed widget, and a gate asserting
            // `crushed == 0` should not have to name an axis.
            const int minW = sHonestMinWidth( a );
            if( minW > 0 && a->width() < minW ) {
                ++st.crushed;
                if( st.worst.isEmpty() )
                    st.worst = QStringLiteral( "%1(w %2<%3)" )
                                   .arg( a->metaObject()->className() )
                                   .arg( a->width() ).arg( minW );
            }
            for( int j = i + 1; j < kids.size(); ++j ) {
                if( a->geometry().intersects( kids.at( j )->geometry() ) ) {
                    ++st.overlap;
                    if( st.worst.isEmpty() )
                        st.worst = QStringLiteral( "%1^%2" )
                                       .arg( a->metaObject()->className(),
                                             kids.at( j )->metaObject()->className() );
                }
            }
        }
    }
    for( QObject *o : w->children() )
        if( QWidget *c = qobject_cast<QWidget *>( o ) )
            if( !c->isHidden() ) sAuditLayout( c, st );
}

// Bring a never-shown widget to the state a docked one is in, at a chosen
// size, WITHOUT putting anything on a screen.
//
// THE `show()` IS LOAD-BEARING AND SO IS `WA_DontShowOnScreen`. A widget that
// is not visible does not RECEIVE a resize event at all — QWidgetPrivate::
// setGeometry_sys only sets WA_PendingResizeEvent and defers it to the show —
// and a QScrollArea lays its viewport and its held widget out from its own
// resizeEvent. So a resize() + layout()->activate() on a hidden panel measures
// a layout that never ran: the first version of this audit reported the SAME
// crushed/overlap counts at 200 px and at 900 px, which is the tell.
// WA_DontShowOnScreen is what makes show() safe here — the widget becomes
// visible to Qt (events, layout, geometry) and is never mapped by the window
// system, so a qxa run on the developer's real platform plugin still puts no
// window on their desktop. Nothing is grabbed and nothing is raised.
void sSettleLayout( QWidget *w, int width, int height )
{
    w->setAttribute( Qt::WA_DontShowOnScreen, true );
    w->resize( width, height );
    w->show();
    for( int pass = 0; pass < 3; ++pass ) {
        if( QLayout *l = w->layout() ) l->activate();
        QCoreApplication::sendPostedEvents( nullptr, QEvent::LayoutRequest );
        QCoreApplication::sendPostedEvents();
    }
}

void sSendDoubleClick( QWidget *target )
{
    const QPointF c( target->width() / 2.0, target->height() / 2.0 );
    const QPointF g = target->mapToGlobal( c.toPoint() );
    QMouseEvent press( QEvent::MouseButtonPress, c, g, Qt::LeftButton,
                       Qt::LeftButton, Qt::NoModifier );
    QMouseEvent dbl( QEvent::MouseButtonDblClick, c, g, Qt::LeftButton,
                     Qt::LeftButton, Qt::NoModifier );
    // The PRESS is deliberately not sent: on a QSlider the style may jump the
    // handle to the click position, which would move the value the double
    // click is about to restore and make the assertion measure two gestures.
    // What is under test is the MouseButtonDblClick filter.
    Q_UNUSED( press );
    QCoreApplication::sendEvent( target, &dbl );
}

}  // namespace

// THE LAYOUT GATE (AC1.7). A geometry relation, never a screenshot:
// `screenshot` grabs the SCREEN's root window, blank under
// QT_QPA_PLATFORM=offscreen, so it proves nothing about one widget's paint.
// "This widget got less space than it needs" and "these two rectangles
// intersect" are questions about QWidget::geometry(), which is the one class
// of paint defect a headless run can measure directly.
//
// The pane is built OFF SCREEN and SETTLED: a widget that is not visible
// never receives a resize event, and a QScrollArea lays out from its own
// resizeEvent -- the tell that this was got wrong is IDENTICAL counts at two
// different sizes.
QString SMainWindow::describeMixerLayout( int paneWidth, int paneHeight,
                                          int stripWidth )
{
    SMixerPane *pane = buildScratchMixerPane( QString() );
    if( !pane ) return QString();
    for( int i = 0; i < pane->stripCount(); ++i )
        if( SMixerStrip *s = pane->stripAt( i ) )
            s->setNarrow( stripWidth <= SMixerStrip::NARROW_WIDTH );

    sSettleLayout( pane, paneWidth > 0 ? paneWidth : 640,
                   paneHeight > 0 ? paneHeight : 260 );

    SDetailLayoutStats st;
    sAuditLayout( pane, st );

    // NAMED, never `findChild<QScrollArea *>()`: the pane holds N+1 of them
    // (one per strip plus its own), and the first one found is whichever the
    // object tree happens to yield (T11).
    bool scrollNeeded = false;
    if( QScrollArea *sa =
            pane->findChild<QScrollArea *>( QStringLiteral( "mixerPaneScroll" ) ) )
        scrollNeeded = sa->widget()
                    && sa->widget()->width() > sa->viewport()->width();

    // AC4.4's OTHER half: THE MASTER DOES NOT SCROLL. Measured rather than
    // asserted from the widget tree alone, because "is it a child of the
    // scroll area" and "does it move when the row scrolls" are different
    // questions and only the second is the promise. So: read both global x
    // positions, drag the pane's own horizontal scrollbar to its maximum, and
    // read them again. The first strip MUST move (or the pane did not scroll
    // at all and the measurement proves nothing -- `scrolled=` reports it);
    // the master MUST NOT.
    int masterPinned = -1, scrolled = 0;
    if( QScrollArea *sa =
            pane->findChild<QScrollArea *>( QStringLiteral( "mixerPaneScroll" ) ) ) {
        SMixerStrip *first  = pane->stripAt( 0 );
        SMixerStrip *master = pane->stripAt( pane->stripCount() );
        if( first && master ) {
            const int x0 = first->mapToGlobal( QPoint( 0, 0 ) ).x();
            const int m0 = master->mapToGlobal( QPoint( 0, 0 ) ).x();
            QScrollBar *bar = sa->horizontalScrollBar();
            const int was = bar->value();
            bar->setValue( bar->maximum() );
            QCoreApplication::sendPostedEvents();
            const int x1 = first->mapToGlobal( QPoint( 0, 0 ) ).x();
            const int m1 = master->mapToGlobal( QPoint( 0, 0 ) ).x();
            bar->setValue( was );
            scrolled     = ( x1 != x0 ) ? 1 : 0;
            masterPinned = ( m1 == m0 ) ? 1 : 0;
        }
    }

    // QBX-100: the pinned block's ARRANGEMENT, over EVERY strip including the
    // master (stripAt( stripCount() )). Each field is the WORST any strip
    // reports -- 0 beats -1 beats 1 -- so one strip laid out the old way fails
    // the case rather than being outvoted by the others.
    int arr[4] = { 1, 1, 1, 1 };
    const char *arrKeys[4] = { "msrColumn", "msrBesideFader", "panAbove",
                               "narrowUnderMsr" };
    // QBX-115: the SHORTEST fader on the pane, for the same reason -- one
    // strip laid out the old way must fail the case, not be averaged away.
    int faderPct = 100;
    for( int i = 0; i <= pane->stripCount(); ++i ) {
        SMixerStrip *s = pane->stripAt( i );
        if( !s ) continue;
        const QString a = s->describeArrangement();
        const auto field = [&a]( const char *name ) {
            const QString key = QLatin1String( name ) + QLatin1Char( '=' );
            const int at = a.indexOf( key );
            if( at < 0 ) return -2;   // the field itself is gone
            return a.mid( at + key.size() ).section( QLatin1Char( '|' ), 0, 0 ).toInt();
        };
        for( int k = 0; k < 4; ++k ) {
            const int v = field( arrKeys[k] );
            if( v == -2 ) { arr[k] = 0; continue; }
            if( v == 0 || ( v == -1 && arr[k] != 0 ) ) arr[k] = v;
        }
        const int p = field( "faderPct" );
        if( p < faderPct ) faderPct = p;
    }

    // The arrangement fields are APPENDED AFTER `worst` so every committed
    // `contains=` string still matches.
    return QStringLiteral(
               "w=%1|h=%2|stripW=%3|crushed=%4|overlap=%5|scrollNeeded=%6"
               "|scrolled=%7|masterPinned=%8|worst=%9"
               "|msrColumn=%10|msrBesideFader=%11|panAbove=%12"
               "|narrowUnderMsr=%13|faderPct=%14" )
        .arg( pane->width() ).arg( pane->height() ).arg( stripWidth )
        .arg( st.crushed ).arg( st.overlap )
        .arg( scrollNeeded ? 1 : 0 )
        .arg( scrolled ).arg( masterPinned )
        .arg( st.worst.isEmpty() ? QStringLiteral( "-" ) : st.worst )
        .arg( arr[0] ).arg( arr[1] ).arg( arr[2] )
        .arg( arr[3] ).arg( faderPct );
}

namespace {

// THE TEST SEAMS' TRACK RESOLVER (QBX-246), and the one place the rule lives.
//
// A seam's `trackPath` MAY NAME ITS OWN ROOT: "0,1" is a master track and
// "Drums:0" is that track inside the arrangement Drums, exactly as every
// action verb's trackPath has read it since proposal 09 D21.
//
// These seams used `rootContainer()` plus a bare `stringToPath()`, which was
// the defect TWICE OVER: the root was assumed, and the qualifier was parsed
// away by a split on commas. Because index {0} exists in every root, the seam
// did not then fail -- it resolved a real track in the master and answered
// confidently about the wrong one. That is why a .qxa could not see inside an
// arrangement, and so why QBX-230..234 each had to be found by clicking.
//
// laneBySpec() peels the qualifier, resolves the root BY NAME, and fails
// CLOSED on a name it does not know, so a mistyped arrangement is refused
// instead of being answered about the master. `SMainWindow::viewPlayheadFor`
// is the same contract spelled with an explicit rootName argument.
STrack *seamTrack( SProject *proj, const QString &trackPath )
{
    QString rootName;   // empty: the path's own qualifier decides, else master
    return dynamic_cast<STrack *>(
        splacements::laneBySpec( proj, trackPath, rootName ) );
}

}  // namespace

QString SMainWindow::describeTrackDetailLayout( const QString &trackPath,
                                                int w, int h )
{
    // The APP's project, describeFeelFlow's own reason.
    SProject *proj = SApplication::app().getCurrentProject();
    if( !proj ) return QString();

    STrack *track = seamTrack( proj, trackPath );
    if( !track ) return QString();

    // Parentless and never shown, exactly as describeTrackHead builds its head:
    // the panel under test is the REAL one, with the REAL FX strip and Feel
    // Flow section inside it, and nothing appears on screen.
    STrackDetailPanel panel( nullptr );
    panel.setTrack( track );
    sSettleLayout( &panel, w > 0 ? w : 320, h > 0 ? h : 260 );

    SDetailLayoutStats st;
    sAuditLayout( &panel, st );

    bool scrollNeeded = false;
    if( QScrollArea *sa = panel.findChild<QScrollArea *>() )
        scrollNeeded = sa->widget()
                    && sa->widget()->height() > sa->viewport()->height();

    // QBX-469: is "+ Add Effect" in VIEW -- shown, and wholly inside the
    // scroll viewport at the scroll position the panel opens with? Geometry
    // read off the settled layout, mapped through the real widget tree, so a
    // button pushed past the viewport's right edge by a wide row reads 0.
    int addEffect = 0, addInstrument = 0;
    if( QScrollArea *sa = panel.findChild<QScrollArea *>() ) {
        QWidget *vp = sa->viewport();
        if( QPushButton *b = panel.findChild<QPushButton *>(
                QStringLiteral( "addEffectBtn" ) ) ) {
            const QRect inVp( b->mapTo( vp, QPoint( 0, 0 ) ), b->size() );
            addEffect = ( b->isVisibleTo( &panel ) && vp->rect().contains( inVp ) )
                            ? 1 : 0;
        }
        if( QPushButton *b = panel.findChild<QPushButton *>(
                QStringLiteral( "addInstrumentBtn" ) ) )
            addInstrument = b->isVisibleTo( &panel ) ? 1 : 0;
    }

    return QStringLiteral( "w=%1|h=%2|crushed=%3|overlap=%4|scrollNeeded=%5|worst=%6"
                           "|addEffect=%7|addInstrument=%8" )
        .arg( panel.width() ).arg( panel.height() )
        .arg( st.crushed ).arg( st.overlap )
        .arg( scrollNeeded ? 1 : 0 )
        .arg( st.worst.isEmpty() ? QStringLiteral( "-" ) : st.worst )
        .arg( addEffect ).arg( addInstrument );
}

QString SMainWindow::driveTrackDetailAddGesture( const QString &trackPath,
                                                 const QString &gesture,
                                                 int w, int h )
{
    SProject *proj = SApplication::app().getCurrentProject();
    if( !proj ) return QString();
    STrack *track = seamTrack( proj, trackPath );
    if( !track ) return QString();

    // The REAL panel, as describeTrackDetailLayout builds it: the gesture
    // lands on the strip the dock mounts, at the geometry the dock gives it.
    STrackDetailPanel panel( nullptr );
    panel.setTrack( track );
    sSettleLayout( &panel, w > 0 ? w : 320, h > 0 ? h : 400 );
    SPluginEffectStrip *strip = panel.findChild<SPluginEffectStrip *>();
    if( !strip ) return QStringLiteral( "refused" );

    QString opened;
    strip->setAddDialogCaptureForTest( &opened );
    bool made = false;
    if( gesture == QLatin1String( "dblclick-below" ) )
        made = strip->driveDoubleClickBelowRows();
    else if( gesture == QLatin1String( "effect-button" ) )
        made = strip->driveAddButton( QStringLiteral( "effect" ) );
    else if( gesture == QLatin1String( "instrument-button" ) )
        made = strip->driveAddButton( QStringLiteral( "instrument" ) );
    strip->setAddDialogCaptureForTest( nullptr );

    if( !made ) return QStringLiteral( "refused" );
    if( opened.isEmpty() ) return QStringLiteral( "opened=0" );
    return QStringLiteral( "opened=1|" ) + opened;
}

QString SMainWindow::describeTrackDetailSections( const QString &trackPath )
{
    SProject *proj = SApplication::app().getCurrentProject();
    if( !proj ) return QString();
    STrack *track = seamTrack( proj, trackPath );
    if( !track ) return QString();
    STrackDetailPanel panel( nullptr );
    panel.setTrack( track );
    sSettleLayout( &panel, 320, 400 );
    return panel.describeSections();
}

bool SMainWindow::clickTrackDetailSection( const QString &trackPath,
                                           const QString &section )
{
    SProject *proj = SApplication::app().getCurrentProject();
    if( !proj ) return false;
    STrack *track = seamTrack( proj, trackPath );
    if( !track ) return false;
    STrackDetailPanel panel( nullptr );
    panel.setTrack( track );
    sSettleLayout( &panel, 320, 400 );
    SCollapsibleSection *sec = panel.section( section );
    if( !sec || !sec->headerButton() ) return false;
    sec->headerButton()->click();
    return true;
}

QString SMainWindow::describeUiFonts( const QString &trackPath )
{
    SProject *proj = SApplication::app().getCurrentProject();
    if( !proj ) return QString();
    STrack *track = seamTrack( proj, trackPath );
    if( !track ) return QString();

    const QFont small = suifonts::smallFont();
    const QFont tree  = suifonts::treeFont();
    QStringList out;
    out << QStringLiteral( "small=%1" ).arg( small.pointSize() )
        << QStringLiteral( "tree=%1" ).arg( tree.pointSize() );
    // One mount: its point size and whether its font IS the named font. A
    // mount that could not be built reports -1 and 0, which no positive
    // assertion can mistake for a match.
    // `<name>Set` is Qt::WA_SetFont: the widget asked for a font EXPLICITLY.
    // That is what keeps the TREE relation from being vacuous where the
    // platform sets no dock-title font (Windows, Linux): there treeFont() IS
    // the application font, so a list that never called setFont() would
    // "equal" it by default. Equality plus Set=1 says the mount chose it.
    auto mount = [&out]( const char *name, const char *rel, const QWidget *w,
                         const QFont &want ) {
        const QString n = QLatin1String( name );
        out << QStringLiteral( "%1=%2" ).arg( n ).arg( w ? w->font().pointSize() : -1 )
            << QStringLiteral( "%1%2=%3" ).arg( n, QLatin1String( rel ) )
                   .arg( w && w->font() == want ? 1 : 0 )
            << QStringLiteral( "%1Set=%2" ).arg( n )
                   .arg( w && w->testAttribute( Qt::WA_SetFont ) ? 1 : 0 );
    };

    const QWidget *headLabel = nullptr;
    std::unique_ptr<SSMVMixerControl> head;
    if( SStdMixerView *v = ensureArranger_() ) {
        head = std::make_unique<SSMVMixerControl>( nullptr, *v, *track );
        headLabel = head->nameWidget();
    }
    mount( "head", "Small", headLabel, small );

    SMixerStrip *strip = nullptr;
    if( SMixerPane *pane = buildScratchMixerPane( QString() ) )
        strip = pane->stripForTrackNamed( track->getSName() );
    // QBX-115 moved the mixer strip (and the insert list it embeds) from
    // smallFont() to treeFont(), so it is compared against TREE now. On a
    // platform that sets no dock-title font -- Windows and Linux -- treeFont()
    // IS the application font and the two can be the same QFont, so this field
    // alone cannot tell the change happened: `stripSet` is what gates that the
    // widget asked for a font at all.
    mount( "strip", "Tree", strip, tree );
    // Reported, no longer asserted. QBX-102's request was "the same size as the
    // track name in the track head"; QBX-115 asked for the media browser's font
    // instead, which is a different named font, so this relation is now
    // incidental -- and on Linux, where the two named fonts coincide, it cannot
    // tell the two apart anyway.
    out << QStringLiteral( "stripEqHead=%1" )
               .arg( headLabel && strip && strip->font() == headLabel->font() ? 1 : 0 );

    {
        STrackDetailPanel panel( nullptr );
        panel.setTrack( track );
        mount( "plugin", "Tree", panel.findChild<SPluginEffectStrip *>(), tree );
    }

    // THE LIVE dock widgets: both lists are built with the window whether or
    // not a project is bound (the media verbs already drive mediaBrowser_).
    mount( "extern", "Tree", externFileList_, tree );
    mount( "media", "Tree",
           mediaBrowser_ ? mediaBrowser_->findChild<QTreeWidget *>() : nullptr, tree );

    return out.join( QLatin1Char( '|' ) );
}

namespace {

// The panel a send-strip query is answered from: the REAL STrackDetailPanel
// with the REAL strip inside it, parentless and never shown — describeTrackHead
// and describeTrackDetailLayout build theirs the same way and for the same
// reason (a --test-case run shows no window at all).
STrack *sSendStripTrack( const QString &trackPath )
{
    SProject *proj = SApplication::app().getCurrentProject();
    if( !proj ) return nullptr;
    // THROUGH laneBySpec, not laneAt: a SEND lane has a strip of its own (it
    // may feed another send), and "$send:Reverb" is the spelling a case will
    // reach for. laneAt cannot resolve a system-lane sentinel at all, so the
    // first version of this returned nothing for one and the assertions read
    // an empty description rather than failing on the lane.
    QString rootName;
    SObject *lane = splacements::laneBySpec( proj, trackPath, rootName );
    return dynamic_cast<STrack *>( lane );
}

}  // namespace

QString SMainWindow::describeSendStrip( const QString &trackPath )
{
    STrack *track = sSendStripTrack( trackPath );
    if( !track ) return QString();
    STrackDetailPanel panel( nullptr );
    panel.setTrack( track );
    sSettleLayout( &panel, 320, 400 );
    SSendStrip *strip = panel.findChild<SSendStrip *>();
    return strip ? strip->describe() : QString();
}

bool SMainWindow::driveSendStrip( const QString &trackPath, const QString &lane,
                                  const QString &control, double value )
{
    STrack *track = sSendStripTrack( trackPath );
    if( !track ) return false;
    STrackDetailPanel panel( nullptr );
    panel.setTrack( track );
    sSettleLayout( &panel, 320, 400 );
    SSendStrip *strip = panel.findChild<SSendStrip *>();
    return strip && strip->driveControl( lane, control, value );
}

bool SMainWindow::doubleClickDetailControl( const QString &which,
                                            const QString &trackPath )
{
    SProject *proj = SApplication::app().getCurrentProject();
    if( !proj ) return false;

    // The two Track Detail controls are the same shape; only the object name
    // differs (proposal 49 M4 added the pan one).
    if( which == QLatin1String( "track-volume" )
        || which == QLatin1String( "track-pan" ) ) {
        // A qualified path ("Drums:0") reaches an arrangement's track, whose
        // fader is the one QBX-231 rooted at its own arrangement.
        STrack *track = dynamic_cast<STrack *>(
            splacements::laneAtQualified( proj, trackPath ) );
        if( !track ) return false;
        STrackDetailPanel panel( nullptr );
        panel.setTrack( track );
        sSettleLayout( &panel, 320, 400 );
        const QString objName =
            ( which == QLatin1String( "track-pan" ) )
                ? QStringLiteral( "trackDetailPanSlider" )
                : QStringLiteral( "trackDetailVolumeSlider" );
        QSlider *ctl = panel.findChild<QSlider *>( objName );
        if( !ctl ) return false;
        sSendDoubleClick( ctl );
        return true;
    }

    static const QHash<QString, QString> kClipFields = {
        { QStringLiteral( "clip-volume" ),    QStringLiteral( "clipVolumeSpin" ) },
        { QStringLiteral( "clip-pan" ),       QStringLiteral( "clipPanSpin" ) },
        // The SLIDER half of the clip pan pair (proposal 49 M4): a separate
        // control name because it is a separate widget with its own filter,
        // and gating only the spin box would leave the slider's reset unproved.
        { QStringLiteral( "clip-pan-slider" ), QStringLiteral( "clipPanSlider" ) },
        // ...and its volume twin (QBX-84), for the same reason.
        { QStringLiteral( "clip-volume-slider" ), QStringLiteral( "clipVolumeSlider" ) },
        { QStringLiteral( "clip-pitch" ),     QStringLiteral( "clipPitchSpin" ) },
        { QStringLiteral( "clip-stretch" ),   QStringLiteral( "clipStretchSpin" ) },
        { QStringLiteral( "clip-formant" ),   QStringLiteral( "clipFormantShiftSpin" ) },
        // The two FADE lengths (plan 53 P5). Their reset means "hand this edge
        // back to the project's auto-fade", which is a different statement
        // from the others' "put this value back to neutral" and is why they
        // are worth addressing by name.
        { QStringLiteral( "clip-fade-in" ),   QStringLiteral( "clipFadeInSpin" ) },
        { QStringLiteral( "clip-fade-out" ),  QStringLiteral( "clipFadeOutSpin" ) },
        { QStringLiteral( "clip-transpose" ), QStringLiteral( "clipTransposeSpin" ) },
        { QStringLiteral( "clip-velocity" ),  QStringLiteral( "clipVelScaleSpin" ) },
    };
    const QString field = kClipFields.value( which );
    if( field.isEmpty() ) return false;

    // The Clip Detail panel has no setter: it reads the current SELECTION, so
    // a throwaway instance built here is bound to exactly what the user (or
    // the script's select-clip) has selected, the same way the docked one is.
    SClipPropertiesPanel panel( nullptr );
    panel.refresh();
    sSettleLayout( &panel, 320, 600 );
    // The clip pan pair is a spin box AND a slider (proposal 49 M4), so the
    // widget is looked up as a plain QWidget and the enabled check asked of
    // that. A findChild<QAbstractSpinBox*> would silently answer null for the
    // slider and the verb would report "no such control" for one that exists.
    QWidget *ctl = panel.findChild<QWidget *>( field );
    if( !ctl || !ctl->isEnabled() ) return false;
    sSendDoubleClick( ctl );
    return true;
}

// --- proposal 40 "Feel Flow" M3 test seams --------------------------------

QString SMainWindow::describeFeelFlow( const QString &trackPath )
{
    // The APP's project, not this window's -- describeTrackHead's own reason
    // (a headless --test-case run drives SApplication directly and leaves
    // currentProject_ null).
    SProject *proj = SApplication::app().getCurrentProject();
    if( !proj ) return QString();

    STrack *track = seamTrack( proj, trackPath );
    if( !track ) return QString();

    // A section built for the assertion and thrown away -- parentless and
    // never shown (describeTrackHead's own SSMVMixerControl shape), so no
    // native window appears and no live QTimer tick races the read: describe()
    // is a pure function of `track` + the current locator, computed
    // synchronously here exactly as it is from the real docked instance's
    // meterTick handler.
    SFeelFlowPanel panel( track, nullptr );
    return panel.describe();
}

bool SMainWindow::grabFeelFlow( const QString &path, const QString &trackPath,
                                int w, int h )
{
    SProject *proj = SApplication::app().getCurrentProject();
    if( !proj ) return false;
    STrack *track = seamTrack( proj, trackPath );
    if( !track ) return false;

    SFeelFlowPanel panel( track, nullptr );
    panel.resize( w > 0 ? w : 320, h > 0 ? h : 200 );
    if( panel.layout() ) panel.layout()->activate();
    const QPixmap pm = panel.grab();
    if( pm.isNull() ) return false;
    return pm.save( path, "PNG" );
}

// --- proposal 40 "Feel Flow" M3e: the puppet dock -------------------------

namespace {

// The first STrack in `node`'s subtree (node itself included) that has a
// completed, non-stale analysis. The DOCK's fallback when the active lane is
// not a track (or has nothing to show) -- a puppet that goes blank because
// the user clicked the master lane would be read as a bug, and the one thing
// a lab instrument must do is show the data that exists.
STrack *firstFeelFlowTrack( SObject *node )
{
    if( !node ) return nullptr;
    if( STrack *t = dynamic_cast<STrack *>( node ) ) {
        if( t->feelFlowHasResult() && !t->feelFlowStale() ) return t;
    }
    for( SLink *lk : node->childLinks() ) {
        if( STrack *t = firstFeelFlowTrack( &lk->getSObject() ) ) return t;
    }
    return nullptr;
}

} // namespace

void SMainWindow::updateFeelFlowPuppet_( offset_t pos )
{
    // A hidden dock does NO work -- not even the model walk below. This check
    // is first for exactly that reason (the Feel Flow panel's own rule).
    if( !feelFlowPuppet_ || !qDockFeelFlowPuppet_
        || !qDockFeelFlowPuppet_->isVisible() )
        return;

    SProject *proj = SApplication::app().getCurrentProject();
    // THE PUPPET FOLLOWS THE ACTIVE TAB'S ROOT (QBX-246), as the track-detail
    // dock and the mixer pane do. What it shows is the ACTIVE LANE, and which
    // lane is active is a property of the root being edited -- so reading the
    // MASTER's active lane while an arrangement tab was in front showed the
    // pose of a track the user was not working on. A wrong answer, not a
    // missing one, which is why nothing looked broken.
    SObject *root = viewTabs_ ? viewTabs_->activeRoot() : nullptr;
    if( !root )
        // check_root_resolution: master -- the same pre-install fallback attachMixerPane() measures, shared by every dock that follows a tab
        root = proj ? proj->masterRoot() : nullptr;

    // The ACTIVE lane when it is a track (the lane the user is working on --
    // the same activeLane() STrackRendererInline::laneFillColor reads), else
    // the first track with a fresh result.
    STrack *track = root ? dynamic_cast<STrack *>( root->activeLane() ) : nullptr;
    if( !track || !track->feelFlowHasResult() )
        track = firstFeelFlowTrack( root );

    // STALE == INVALID, and that rule lives HERE rather than inside
    // sFeelFlowPoseAt(): the pose function never sees the track, and the
    // painter's own visibility rule stays the single place staleness is
    // decided (SFeelFlowTrackBounce::feelFlowForUi()'s own split). The verb
    // MIRRORS this, so the gate and the paint agree by construction.
    if( !track || track->feelFlowStale() ) {
        feelFlowPuppet_->setPose( SFeelFlowPose() );
        return;
    }
    std::shared_ptr<const SFeelFlowUiData> data = track->feelFlowForUi();
    if( !data ) {
        feelFlowPuppet_->setPose( SFeelFlowPose() );
        return;
    }
    // One cached, lock-free read plus one pure function. No demand, no store
    // access, no freeze -- the level meters' discipline verbatim.
    feelFlowPuppet_->setPose( sFeelFlowPoseAt( *data, pos ) );
}

bool SMainWindow::grabFeelFlowPuppet( const QString &path,
                                      const QString &trackPath,
                                      offset_t frame, int w, int h )
{
    SProject *proj = SApplication::app().getCurrentProject();
    if( !proj ) return false;
    STrack *track = seamTrack( proj, trackPath );
    if( !track ) return false;

    // The pose from the SAME function the docked instance paints and the
    // verb asserts, under the SAME stale rule -- never a third answer.
    SFeelFlowPose pose;
    if( !track->feelFlowStale() ) {
        if( std::shared_ptr<const SFeelFlowUiData> data = track->feelFlowForUi() )
            pose = sFeelFlowPoseAt( *data, frame );
    }

    // Parentless and never shown, the grabFeelFlow/describeTrackHead shape.
    SFeelFlowPuppetWidget puppet( nullptr );
    puppet.resize( w > 0 ? w : 220, h > 0 ? h : 260 );
    puppet.setPose( pose );
    const QPixmap pm = puppet.grab();
    if( pm.isNull() ) return false;
    return pm.save( path, "PNG" );
}

bool SMainWindow::clickFeelFlowPanel( const QString &trackPath,
                                      const QString &button )
{
    SProject *proj = SApplication::app().getCurrentProject();
    if( !proj ) return false;
    STrack *track = seamTrack( proj, trackPath );
    if( !track ) return false;

    // The MODE COMBO (QBX-244): setCurrentIndex() on the real control, so its
    // currentIndexChanged -> onModeChanged() wiring is what submits
    // set-feel-flow-mode, addressed through the panel's own root resolution.
    if( button == QLatin1String( "mode-adaptive" )
        || button == QLatin1String( "mode-trained" ) ) {
        SFeelFlowPanel panel( track, nullptr );
        QComboBox *combo =
            panel.findChild<QComboBox *>( QStringLiteral( "feelFlowMode" ) );
        if( !combo ) return false;
        combo->setCurrentIndex( button == QLatin1String( "mode-trained" ) ? 1 : 0 );
        return true;
    }

    const char *slot;
    if( button == QLatin1String( "analyze" ) )      slot = "onAnalyzeClicked";
    else if( button == QLatin1String( "learn" ) )   slot = "onLearnClicked";
    else return false;

    SFeelFlowPanel panel( track, nullptr );
    return QMetaObject::invokeMethod( &panel, slot, Qt::DirectConnection );
}


// --- proposal 39 M1 test seam --------------------------------------------

// Proposal 09 §15. See the header for why this lives on the shell.
bool SMainWindow::viewPlayheadFor( const QString &rootName, offset_t &pos,
                                   bool &sounding, bool *inView ) const
{
    SProject *project = SApplication::app().getCurrentProject();
    SObject *root = splacements::rootNamed( project, rootName );
    if( !root || !viewTabs_ ) return false;
    SStdMixerView *view =
        qobject_cast<SStdMixerView *>( viewTabs_->editorFor( root ) );
    if( !view || !view->contentView() ) return false;
    const SMVActualView::LocalPlayhead lp = view->contentView()->localPlayhead();
    pos = lp.pos;
    sounding = lp.sounding;
    if( inView ) *inView = view->contentView()->playheadInView();
    return true;
}

bool SMainWindow::advanceArrangerFollowClock( qint64 ms )
{
    SStdMixerView *v = ensureArranger_();
    if( !v || !v->contentView() ) return false;
    v->contentView()->tkAdvanceFollowClock( ms );
    return true;
}

QString SMainWindow::describeArrangerFollow()
{
    SStdMixerView *v = ensureArranger_();
    if( !v || !v->contentView() ) return QString();
    return v->contentView()->describeFollow();
}

bool SMainWindow::arrangerViewFrameAt( double fraction, offset_t &pos )
{
    SStdMixerView *v = ensureArranger_();
    if( !v || !v->contentView() ) return false;
    pos = v->contentView()->viewFrameAt( fraction );
    return true;
}

bool SMainWindow::collectClipEnvelope( const QString &clipPath, offset_t start,
                                       length_t length, int width,
                                       std::vector<preview_t> &out,
                                       int takeIndex )
{
    out.clear();
    if( width < 1 ) return false;

    // The APP's project, not this window's: a headless --test-case run drives
    // SApplication directly and leaves currentProject_ null (the same reason
    // describeTrackHead reads it there).
    SProject *proj = SApplication::app().getCurrentProject();
    if( !proj ) return false;
    QList<int> idx_;
    SObject *mixer = sGestureRoot( proj, ensureArranger_(), clipPath, idx_ );
    if( !mixer ) return false;
    SLink *link = splacements::placementAt( mixer, idx_ );
    if( !link ) return false;

    // Through the RENDERER, never through the concrete object type: the canvas
    // may not branch on what a clip IS (main/timeline/CONTRACT.md inv. 2), and
    // a verb that did would silently disagree with the drawn clip the moment
    // either changed.
    SObjectRenderer *rndr = link->getSObject().getInlineRenderer();
    if( !rndr ) return false;

    SEnvelopeWindow win;
    win.leftTime  = start;
    win.rightTime = start + ( length > 0 ? length : 1 );
    win.width     = width;

    out.assign( (size_t) width, preview_t{ 0, 0 } );
    // `collectTakeEnvelope` with takeIndex < 0 forwards to `collectEnvelope`
    // on EVERY renderer (the base class does it), so one call serves both and
    // the -1 path is not a second implementation.
    if( !rndr->collectTakeEnvelope( *link, win, out.data(), takeIndex ) ) {
        out.clear();
        return false;
    }
    return true;
}

bool SMainWindow::collectTrackChildSumEnvelope( const QString &trackPath,
                                               offset_t start, length_t length,
                                               int width,
                                               std::vector<preview_t> &out )
{
    out.clear();
    if( width < 1 ) return false;
    STrack *track = trackAtPath_( trackPath );
    if( !track ) return false;

    SEnvelopeWindow win;
    win.leftTime  = start;
    win.rightTime = start + ( length > 0 ? length : 1 );
    win.width     = width;

    out.assign( (size_t) width, preview_t{ 0, 0 } );
    // The EXACT call STrackRendererInline::draw() makes to paint the overlay -
    // not a re-derivation of it, for the same reason assert-envelope goes
    // through the clip's own renderer.
    if( !track->collectChildSumEnvelope( win, out.data() ) ) {
        out.clear();
        return false;
    }
    return true;
}

// --- the M3.10 pixel gate -------------------------------------------------
//
// The overlay's colour is a RELATION, not a constant (design D4): strictly
// lighter than the lane it sits on, darker than a clip body, so it reads as
// background. A relation that is only ever eyeballed is not gated at all, and
// CLAUDE.md records that the arranger canvas has essentially no paint gate - so
// this measures it from real pixels.
//
// It classifies by that relation on purpose. An "overlay pixel" IS one that is
// strictly lighter than the fill and strictly darker than the clip body: draw
// the overlay darker than the lane, or as light as a clip, and the count falls
// to zero and the assertion fails. The two failure directions are counted
// separately (darkerThanFill / lighterThanClip) so a failure says which way it
// went rather than only that it happened.
namespace {
int sLuminance( QRgb c )
{
    // Rec. 601 luma, integer. The comparison only needs a monotone ordering;
    // what matters is that ONE spelling of "lighter" is used throughout.
    return ( 299 * qRed( c ) + 587 * qGreen( c ) + 114 * qBlue( c ) ) / 1000;
}
}  // namespace

// --- the TAKE-LANE pixel gate --------------------------------------------
//
// A take lane must show the take AT THE POSITION IT PLAYS. That is a claim
// about WHERE material lands on screen, so it can only be gated on pixels: a
// script-level check through collectEnvelope sits BELOW the paint and cannot
// see a paint-domain bug, which proposal 39 M2 and proposal 41 M5 each found
// the hard way.
//
// The measurement is columns, not a luminance histogram: for every column of
// the lane, does drawTakeLane's BODY colour appear in it (material) or not
// (a gap)? Body pixels only -- never wave pixels -- because a SILENT column
// still paints exactly one waveform pixel, at the midline: drawObjectWaveform
// maps min==max==0 to drawLine(x,y,x,y). Counting "any wave pixel" would
// therefore report a gap as material and this gate would measure nothing.
namespace {

// Composite `c` under drawTakeLane's inactive-take dim, USING QT, rather than
// reproducing its rounding here: the dim is p.fillRect(vr, QColor(0,0,0,130))
// and the exact result is Qt's business, not ours.
// sClipBodyOf() MOVED UP to the anonymous namespace above
// `buildScratchMixerPane` (proposal 48 M4): the MIXER pane's seam needs the
// same classifier, to assert that the two mounts resolve one track to one
// colour. Same function, one definition -- which is the whole point of it.

QRgb sTakeDim( QRgb c )
{
    QImage one( 1, 1, QImage::Format_ARGB32_Premultiplied );
    one.fill( QColor::fromRgb( c ) );
    QPainter q( &one );
    q.fillRect( 0, 0, 1, 1, QColor( 0, 0, 0, 130 ) );
    q.end();
    return one.pixel( 0, 0 ) | 0xff000000u;
}

}  // namespace

QString SMainWindow::describeTakeLane( const QString &trackPath, int takeRow,
                                       int w, int h, const QString &pngPath )
{
    SStdMixerView *v = ensureArranger_();
    if( !v || !v->contentView() ) return QString();
    STrack *track = trackAtPath_( trackPath );
    if( !track ) return QString();

    SMVActualView *canvas = v->contentView();
    if( w > 0 && h > 0 ) {           // the same sizing dance as the overlay verb
        sResizeAndSettle( this, v, w + v->getTrackControlWidth() + 48, h + 160 );
    }
    // SETTLE BEFORE GRABBING, which the overlay verb does not need and this one
    // does. Measured: the FIRST grab of a run came back carrying the time grid
    // that `grid-disable` had already switched off, while the second grab in
    // the same run did not -- the disable posts an update and the pending
    // repaint had not run. A grid line is drawn in QColor(160,160,160), the
    // EXACT clip-body colour, so a stale one reads as a full-height column of
    // material and drags the measured clip span (and every percentage derived
    // from it) off by however far away it lands.
    QCoreApplication::processEvents( QEventLoop::ExcludeUserInputEvents );
    canvas->repaint();
    const QImage img = sGrabLogical( canvas );
    if( img.isNull() ) return QString();
    if( !pngPath.isEmpty() ) img.save( pngPath, "PNG" );

    // SEARCH for the row, never rowIndexOfTrack()+1+k: automation sub-lanes
    // can sit between a track's lane and its take rows, and an offset would
    // silently measure one of them.
    //
    // takeRow < 0 addresses the track's OWN (composite) lane instead. Same
    // classifier, one different reference colour -- which is the point: the
    // composite lane and its take lanes become comparable through ONE
    // measurement rather than two that could disagree about what "material"
    // means.
    const bool composite = ( takeRow < 0 );
    int row = -1;
    for( int i = 0; i < v->rowCount(); ++i ) {
        const STrackRow *r = v->rowAt( i );
        if( !r || r->track != track ) continue;
        if( composite ) {
            if( r->subKind == SubLaneKind::None ) { row = i; break; }
        } else if( r->subKind == SubLaneKind::Take && r->takeRow == takeRow ) {
            row = i; break;
        }
    }
    if( row < 0 )
        return QString( "no %1 row on track %2 (rows=%3)"
                        " - is the take lane expanded?" )
            .arg( composite ? QStringLiteral( "composite" )
                            : QStringLiteral( "take %1" ).arg( takeRow ) )
            .arg( trackPath ).arg( v->rowCount() );

    // drawTakeLane is handed QRect(0, laneTop+1, width, laneHeight-2) and
    // paints its clips into that inset by one more row top and bottom. The
    // COMPOSITE lane's renderer is handed the same rect and paints the clip
    // body over its full height, so one row of inset is enough there.
    const int top = canvas->laneTop( row ) + ( composite ? 1 : 2 );
    const int bandH = canvas->laneHeight( row ) - ( composite ? 2 : 4 );
    if( bandH < 3 || top < 0 || top + bandH > img.height() )
        return QString( "row=%1 band=%2,%3 OUTSIDE the %4x%5 grab"
                        " - raise grabHeight" )
            .arg( row ).arg( top ).arg( bandH )
            .arg( img.width() ).arg( img.height() );

    // THE CLIP BODY COLOUR IS THE TRACK'S (app/model/sclipcolors.h), read from
    // the same function the renderer paints with -- as the lane fill below
    // already was. It used to be a hardcoded QColor(160,160,160), which was
    // true only while every clip in every project was one grey.
    //
    // A take lane never draws a SELECTED body (selection lives on the
    // composite lane), so the two mounts ask for different variants: the
    // composite lane's body follows the clip's own selection, and this verb
    // does not know which clip it is about to meet -- so it takes the
    // UNSELECTED variant and reports what it found. A gate that selects a clip
    // and then measures its lane is asking a question this verb cannot answer;
    // that is what assert-lane-overlay's luminance bands are for.
    const QRgb bodyLit  =
        sClipBodyOf( track ).rgb() | 0xff000000u;
    // The lane's own background: the take lanes' constant, or -- for the
    // composite lane -- whatever laneFillColor() derives for THIS track
    // (selection and every STrackColorModifier state), read from the same
    // function the renderer paints with rather than guessed at.
    const QRgb fillLit  = composite
        ? ( STrackRendererInline::laneFillColor( *track ).rgb() | 0xff000000u )
        : ( QColor( 13, 19, 25 ).rgb() | 0xff000000u );
    const QRgb bodyDim  = sTakeDim( bodyLit );
    const QRgb fillDim  = sTakeDim( fillLit );
    // THE CUT MARK, read from the same function the painter draws it with
    // (sclipcolors.h rule 3), so this measurement cannot drift from the paint
    // by a rounding step. Both states, because the dim is decided below.
    const QRgb markLit  = sClipCutMarkOf( track ).rgb() | 0xff000000u;
    const QRgb markDim  = sTakeDim( markLit );

    // ACTIVE or INACTIVE is read off the image rather than off the model, so
    // the verb measures the paint on its own terms: whichever body colour is
    // actually on screen is the one this row was drawn with.
    int litCount = 0, dimCount = 0;
    for( int y = top; y < top + bandH; ++y )
        for( int x = 0; x < img.width(); ++x ) {
            const QRgb c = img.pixel( x, y ) | 0xff000000u;
            if( c == bodyLit ) ++litCount;
            else if( c == bodyDim ) ++dimCount;
        }
    const bool dimmed  = !composite && dimCount > litCount;
    const QRgb bodyRgb = dimmed ? bodyDim : bodyLit;

    // Per column: material iff the body colour appears; plus a histogram of
    // everything that is neither body nor lane fill, whose most frequent
    // member IS the waveform (the file name drawn bottom-right is the same
    // class of pixel and is one to two orders of magnitude rarer).
    const QRgb markRgb = dimmed ? markDim : markLit;
    QVector<int> bodyPerCol( img.width(), 0 );
    QVector<int> markPerCol( img.width(), 0 );
    QHash<QRgb, int> other;
    for( int y = top; y < top + bandH; ++y )
        for( int x = 0; x < img.width(); ++x ) {
            const QRgb c = img.pixel( x, y ) | 0xff000000u;
            if( c == bodyRgb ) { ++bodyPerCol[x]; continue; }
            // THE CUT MARK IS TAKEN OUT OF THE HISTOGRAM, not merely counted
            // beside it: `waveRgb` below is "the most frequent colour that is
            // neither body nor fill", and on a short clip with several marks
            // that is a description the marks could win. Then `waveMeanPct`
            // would measure the marks and go blind to the waveform.
            if( c == markLit || c == markDim ) { ++markPerCol[x]; continue; }
            if( c == fillLit || c == fillDim ) continue;
            ++other[c];
        }
    QRgb waveRgb = 0;
    int  waveBest = 0;
    for( auto it = other.constBegin(); it != other.constEnd(); ++it )
        if( it.value() > waveBest ) { waveBest = it.value(); waveRgb = it.key(); }

    // The clip's SPAN is its outermost material columns. Stated, because it is
    // a bound: a clip that BEGINS or ENDS in silence would report a shorter
    // span than it occupies. The fixture this gate exists for carries material
    // at both ends on purpose, and the case asserts the span itself so a
    // change to that would fail loudly rather than quietly narrow the window.
    int spanFirst = -1, spanLast = -1;
    for( int x = 0; x < img.width(); ++x )
        if( bodyPerCol[x] > 0 ) { if( spanFirst < 0 ) spanFirst = x; spanLast = x; }
    if( spanFirst < 0 )
        return QString( "row=%1 band=%2,%3 dimmed=%4 NO MATERIAL COLUMNS"
                        " (bodyLit=%5 bodyDim=%6) - the take lane painted no"
                        " body at all" )
            .arg( row ).arg( top ).arg( bandH ).arg( dimmed ? 1 : 0 )
            .arg( litCount ).arg( dimCount );

    const int cols = spanLast - spanFirst + 1;
    int materialCols = 0, gapCols = 0, gapRuns = 0;
    int firstGapStart = -1, firstGapEnd = -1;
    bool inGap = false;
    for( int x = spanFirst; x <= spanLast; ++x ) {
        if( bodyPerCol[x] > 0 ) {
            ++materialCols;
            if( inGap ) { inGap = false; if( firstGapEnd < 0 ) firstGapEnd = x; }
            continue;
        }
        ++gapCols;
        if( !inGap ) {
            inGap = true; ++gapRuns;
            if( firstGapStart < 0 ) firstGapStart = x;
        }
    }
    if( inGap && firstGapEnd < 0 ) firstGapEnd = spanLast + 1;

    // The drawn waveform's mean HALF-HEIGHT over the material columns, as a
    // percentage of the lane's half height. This is the only assertion that
    // rides the DRAW terminal rather than the collect one -- the gap metrics
    // above come from the body fill, so without this a draw-side regression
    // would be invisible to this verb.
    double waveSum = 0.0;
    int    waveCols = 0;
    if( waveRgb ) {
        for( int x = spanFirst; x <= spanLast; ++x ) {
            if( bodyPerCol[x] <= 0 ) continue;
            int lo = -1, hi = -1;
            for( int y = top; y < top + bandH; ++y )
                if( ( img.pixel( x, y ) | 0xff000000u ) == waveRgb ) {
                    if( lo < 0 ) lo = y;
                    hi = y;
                }
            if( lo < 0 ) continue;
            waveSum += ( hi - lo ) / 2.0;      // half-height; a lone dot is 0
            ++waveCols;
        }
    }
    const int waveMeanPct = waveCols
        ? (int) qRound( 100.0 * ( waveSum / waveCols ) / ( bandH / 2.0 ) ) : 0;

    auto pct = [cols]( int x, int spanFirst ) {
        return cols > 0 ? (int) qRound( 100.0 * ( x - spanFirst ) / cols ) : -1;
    };

    // THE CUT MARKS (plan 53 §4.4 / QBX-157), counted in RUNS and reported as
    // positions, over the SAME span everything else here is relative to, so the
    // assertions are zoom-independent like the gap percentages.
    //
    // A column counts as marked when the mark colour appears ANYWHERE in it,
    // which is deliberate rather than lenient: a mark is two short ticks at the
    // clip's top and bottom edges (STakeStackRendererInline::drawCutMarks), and
    // the clip's own chrome covers one of them at each outer edge -- the tag
    // chip sits bottom-left, the reference count top-right -- so a rule that
    // wanted both ticks would report the column edges as unmarked and nothing
    // else would be wrong.
    //
    // RUNS rather than columns is what makes the count mean "how many cuts":
    // a mark is one pixel wide today, but a mark at a run boundary and the
    // column edge beside it can land on adjacent columns at a low zoom, and
    // anti-aliasing is not what this gate is about.
    //
    // THE SCAN IS THE WHOLE WIDTH, NOT THE MATERIAL SPAN, and that is a
    // measurement the first run of this verb got wrong. The span begins at the
    // outermost column that carries MATERIAL, and a column's first pixels can
    // legitimately be silent -- test_sawtooth.wav is a ramp, so its first two
    // columns round to zero and the span starts at x=2 while the clip starts at
    // x=1. The mark AT the column's left edge therefore sits one column OUTSIDE
    // the material span, and scanning only inside it dropped exactly the mark
    // the gate is about while reporting a confident three-of-four.
    //
    // The percentages stay relative to the span, so they remain comparable with
    // the gap ones -- which means a mark just outside it reports a small
    // NEGATIVE percentage (or just over 100), and that is the honest number
    // rather than a clamped 0. A lane carrying several take columns reports all
    // of their marks, in x order: the report is about the LANE.
    //
    // ...AND HOW TALL THEY ARE, which is not decoration. The mark is two short
    // TICKS and not a full-height line on purpose (plan 53 §4.4 correction
    // (j)), and the first sabotage pass measured that NOTHING here caught the
    // difference: a full-height mark turns its own column into a gap, and at
    // the column's right edge that merely moves `spanLast` one column in, which
    // takes the mark back out of the span and leaves every other number alone.
    // So the height is reported directly: a tick pair is ~30 % of the band, a
    // full-height line ~95 %.
    //
    // ...AND HOW WIDE EACH ONE IS (QBX-196), in columns, in x order. A comp
    // boundary that crossfades is drawn as a BAND as wide as the fade the
    // audio applies, and a band is one RUN: `cutMarkRuns` and `cutMarkPcts`
    // would report a 3 ms auto-fade and a hard cut identically and say
    // nothing about the extent. Pixels rather than frames, because pixels are
    // what is drawn; a case sets the zoom so that frames per pixel is exact.
    int markCols = 0, markRuns = 0, markTallest = 0;
    QStringList markPcts, markWidths;
    bool inMark = false;
    int markRunStart = -1;
    for( int x = 0; x < img.width(); ++x ) {
        if( markPerCol[x] <= 0 ) {
            if( inMark ) markWidths << QString::number( x - markRunStart );
            inMark = false;
            continue;
        }
        ++markCols;
        if( markPerCol[x] > markTallest ) markTallest = markPerCol[x];
        if( !inMark ) {
            inMark = true;
            ++markRuns;
            markRunStart = x;
            markPcts << QString::number( pct( x, spanFirst ) );
        }
    }
    if( inMark ) markWidths << QString::number( img.width() - markRunStart );
    const int markHeightPct = bandH > 0
        ? (int) qRound( 100.0 * markTallest / bandH ) : 0;

    return QString( "row=%1 dimmed=%2 band=%3,%4 spanFirst=%5 spanLast=%6"
                    " cols=%7 materialCols=%8 gapCols=%9 gapRuns=%10"
                    " firstGapStartPct=%11 firstGapEndPct=%12 waveMeanPct=%13"
                    " cutMarkCols=%14 cutMarkRuns=%15 cutMarkPcts=%16"
                    " cutMarkHeightPct=%17"
                    " waveColor=#%18 bodyColor=#%19 cutMarkColor=#%20"
                    " cutMarkWidths=%21" )
        .arg( row ).arg( dimmed ? 1 : 0 ).arg( top ).arg( bandH )
        .arg( spanFirst ).arg( spanLast ).arg( cols ).arg( materialCols )
        .arg( gapCols ).arg( gapRuns )
        .arg( firstGapStart < 0 ? -1 : pct( firstGapStart, spanFirst ) )
        .arg( firstGapEnd   < 0 ? -1 : pct( firstGapEnd,   spanFirst ) )
        .arg( waveMeanPct )
        .arg( markCols ).arg( markRuns )
        .arg( markPcts.isEmpty() ? QStringLiteral( "-" )
                                 : markPcts.join( QLatin1Char( ',' ) ) )
        .arg( markHeightPct )
        .arg( (uint) ( waveRgb & 0xffffff ), 6, 16, QChar( '0' ) )
        .arg( (uint) ( bodyRgb & 0xffffff ), 6, 16, QChar( '0' ) )
        .arg( (uint) ( markRgb & 0xffffff ), 6, 16, QChar( '0' ) )
        // APPENDED, never inserted: the assert-* verbs match substrings, and a
        // field placed inside the string would break every assertion that
        // spans the seam.
        .arg( markWidths.isEmpty() ? QStringLiteral( "-" )
                                   : markWidths.join( QLatin1Char( ',' ) ) );
}

QString SMainWindow::describeLaneOverlay( const QString &trackPath, int w, int h,
                                          const QString &pngPath, bool bandOnly )
{
    SStdMixerView *v = ensureArranger_();
    if( !v || !v->contentView() ) return QString();
    STrack *track = trackAtPath_( trackPath );
    if( !track ) return QString();

    SMVActualView *canvas = v->contentView();
    // Same sizing dance grabArrangerLanes() does, and for the same reason: the
    // canvas is inside a never-shown window and its geometry belongs to its
    // parents, so resizing the child alone is undone before grab() renders.
    if( w > 0 && h > 0 )
        sResizeAndSettle( this, v, w + v->getTrackControlWidth() + 48, h + 160 );
    const QImage img = sGrabLogical( canvas );
    if( img.isNull() ) return QString();
    if( !pngPath.isEmpty() ) img.save( pngPath, "PNG" );

    const int row = v->rowIndexOfTrack( track );
    if( row < 0 ) return QString();
    // The lane rect the renderer was handed: laneTop()+1 .. +laneHeight()-2,
    // i.e. INSIDE the two 1px separator lines the canvas draws itself. Reading
    // those in would put chrome in the histogram.
    const int top = canvas->laneTop( row ) + 1;
    const int lh  = canvas->laneHeight( row ) - 2;
    if( lh < 1 || top < 0 || top + lh > img.height() ) {
        // Say WHICH way it went. A lane scrolled off the bottom of the grab is
        // the ordinary mistake here - the grab height has to cover every row
        // above the one being measured - and "no lane at that path" is exactly
        // the wrong diagnosis for it.
        return QString( "row=%1 band=%2,%3 OUTSIDE the %4x%5 grab"
                        " - raise grabHeight" )
            .arg( row ).arg( top ).arg( lh )
            .arg( img.width() ).arg( img.height() );
    }

    const QColor fill = STrackRendererInline::laneFillColor( *track );
    const int lumFill = sLuminance( fill.rgb() );
    // The upper bound of the "overlay" band is the CLIP BODY, which is now the
    // track's colour rather than one grey -- same function the painter uses.
    const int lumClip = sLuminance( sClipBodyOf( track ).rgb() );

    // The PLAYHEAD crosses every lane, once, in exactly this colour, and its
    // luminance (129) happens to fall inside the overlay band - so it is
    // counted as chrome by IDENTITY rather than being allowed to pass as
    // material. It is the only such line the canvas draws over a lane once the
    // time grid is off, which is why this verb asks for `grid-disable`.
    const QRgb playhead = QColor( 30, 200, 30 ).rgb() | 0xff000000u;

    // Proposal 40 M2's `bandOnly`: scope the SCAN (never the grab, never the
    // out-of-bounds check above, which still needs the whole lane) to the
    // bottom band -- the exact same integer formula
    // STrackRendererInline::drawFeelFlowBand uses over the exact same rect,
    // so "the rows this verb measures" and "the rows the band paints" are
    // identical, not merely close.
    int scanTop = top, scanH = lh;
    if( bandOnly ) {
        const int bandHeight = qMax( 2, lh / 5 );
        scanTop = top + lh - bandHeight;
        scanH   = bandHeight;
    }

    // Proposal 40 M2 palette follow-up (2026-08-21): the feel-flow band now
    // paints OPAQUE, exact colours out of ONE authoritative LUT
    // (STrackRendererInline::feelFlowPalette()) instead of a partial-alpha
    // tint mixed from the lane fill -- so the STRONGER gate for it is exact
    // membership in that LUT, not a luminance relation. Built and counted
    // only in bandOnly mode: the LUT is the band's OWN colour law and has no
    // meaning over the rest of the lane (the fill, a clip body, the M3
    // folder-sum overlay's own derived tint, ...), and every pre-existing
    // caller (bandOnly=false, e.g. folder_sum_preview.qxa) must see this
    // block do nothing at all.
    QHash<QRgb, int> lutIndexByRgb;
    if( bandOnly ) {
        const auto &pal = STrackRendererInline::feelFlowPalette();
        for( int i = 0; i < (int) pal.size(); ++i ) lutIndexByRgb.insert( pal[i], i );
    }

    int fillPixels = 0, overlayPixels = 0, darkerThanFill = 0;
    int lighterThanClip = 0, clipBodyPixels = 0, playheadPixels = 0;
    int otherPixels = 0;
    int overlayLumMin = 255, overlayLumMax = 0;
    QRgb overlaySample = 0;
    int lutPixels = 0, lutIndexMin = -1, lutIndexMax = -1;
    for( int y = scanTop; y < scanTop + scanH; ++y ) {
        for( int x = 0; x < img.width(); ++x ) {
            const QRgb c = img.pixel( x, y ) | 0xff000000u;
            if( bandOnly ) {
                const auto it = lutIndexByRgb.constFind( c );
                if( it != lutIndexByRgb.constEnd() ) {
                    ++lutPixels;
                    const int idx = it.value();
                    if( lutIndexMin < 0 || idx < lutIndexMin ) lutIndexMin = idx;
                    if( idx > lutIndexMax )                    lutIndexMax = idx;
                }
            }
            if( c == ( fill.rgb() | 0xff000000u ) ) { ++fillPixels; continue; }
            if( c == playhead )     { ++playheadPixels; continue; }
            const int lum = sLuminance( c );
            if( lum == lumClip )    { ++clipBodyPixels; continue; }
            if( lum <  lumFill )    { ++darkerThanFill; continue; }
            if( lum >  lumClip )    { ++lighterThanClip; continue; }
            if( lum > lumFill && lum < lumClip ) {
                ++overlayPixels;
                if( lum < overlayLumMin ) overlayLumMin = lum;
                if( lum > overlayLumMax ) { overlayLumMax = lum; overlaySample = c; }
                continue;
            }
            ++otherPixels;                       // lum == lumFill, colour != fill
        }
    }
    if( !overlayPixels ) { overlayLumMin = 0; overlayLumMax = 0; }

    return QString( "row=%1 band=%2,%3 fill=#%4 fillLum=%5 clipLum=%6"
                    " overlayPixels=%7 overlayLum=%8..%9 overlaySample=#%10"
                    " fillPixels=%11 darkerThanFill=%12 lighterThanClip=%13"
                    " clipBodyPixels=%14 playheadPixels=%15 otherPixels=%16"
                    " lutPixels=%17 lutIndexMin=%18 lutIndexMax=%19" )
        .arg( row ).arg( scanTop ).arg( scanH )
        .arg( (uint) ( fill.rgb() & 0xffffff ), 6, 16, QChar( '0' ) )
        .arg( lumFill ).arg( lumClip )
        .arg( overlayPixels ).arg( overlayLumMin ).arg( overlayLumMax )
        .arg( (uint) ( overlaySample & 0xffffff ), 6, 16, QChar( '0' ) )
        .arg( fillPixels ).arg( darkerThanFill ).arg( lighterThanClip )
        .arg( clipBodyPixels ).arg( playheadPixels ).arg( otherPixels )
        .arg( lutPixels ).arg( lutIndexMin ).arg( lutIndexMax );
}

// --- proposal 39 M3a: the fold path ---------------------------------------
//
// The overlay is SOLD on the collapsed folder ("fold it shut and you can still
// see what is under it"), and nothing reached the fold at all before this - so
// the grab that gated M3.10 was of an EXPANDED folder. This is the one call
// that changes.
//
// ABSOLUTE rather than a toggle, and through toggleTrackCollapsed() rather than
// around it: that call owns the row rebuild and the head column, so a second
// writer of collapsed_ would be a second definition of what "collapsed" does.
bool SMainWindow::setTrackCollapsed( const QString &trackPath, bool collapsed )
{
    SStdMixerView *v = ensureArranger_();
    if( !v ) return false;
    STrack *track = trackAtPath_( trackPath );
    if( !track ) return false;
    if( v->isTrackCollapsed( track ) != collapsed )
        v->toggleTrackCollapsed( track );
    return true;
}

// TEST ENTRY POINT (fix/track-list-polish m): read fold state back, the
// SMVMixerView-side of the same round trip setTrackCollapsed drives. Reads
// STrack::isCollapsed() directly rather than v->isTrackCollapsed(track) —
// same value, but this also works with no arranger at all (a loaded project
// before its view is ever built), which a save/load-only case may want.
bool SMainWindow::isTrackCollapsed( const QString &trackPath )
{
    STrack *track = trackAtPath_( trackPath );
    return track && track->isCollapsed();
}

// TEST ENTRY POINT (proposal 46 M3): the three per-track view properties that
// joined `collapsed` on STrack, in one string.
//
// It reads the MODEL, and that is not a weaker statement than reading the
// arranger: since M3 the arranger has no copy to disagree with — every
// trackHeightScale()/isTrackTakesExpanded()/shownLanes() call delegates
// straight to the track.
//
// It is also the ONLY trustworthy read after a scripted `load-project` (inv.
// 60): ensureArranger_() returns the tab's existing editor while the loader
// gives the project a NEW root mixer, so every arranger reach-through
// afterwards answers from the PREVIOUS load's mixer. What the arranger does
// with these flags — the sub-lane rows it builds — is asserted with
// `assert-lane-alignment rows=` on the NEAR side of a save/load, where the
// view is still the one holding the tracks being read.
QString SMainWindow::describeLaneView( const QString &trackPath )
{
    STrack *track = trackAtPath_( trackPath );
    if( !track ) return QString();
    return QStringLiteral( "laneScale=%1|takesExpanded=%2|automation=%3" )
        .arg( track->laneHeightScale(), 0, 'f', 6 )
        .arg( track->takesExpanded() ? 1 : 0 )
        .arg( STrack::encodeShownAutomation( track->shownAutomationLanes() ) );
}

// TEST ENTRY POINT (fix/track-list-polish m): the arranger's zoom/pan, the
// same two numbers loadViewStateFromProject()/saveViewStateToProject() round
// trip through the project. "" when there is no arranger.
//
// `hScroll` (QBX-255) is the SCROLL BAR's own value, in the same frame domain
// as `scrollX`, so a case can state that the THUMB agrees with the canvas --
// which for three releases it did not after any project open. APPENDED, never
// inserted: the assert-* verbs match substrings of this string, and `hScroll`
// is spelled so the existing `scrollX=([0-9]+)` cannot match inside it (which
// `hScrollX` would have allowed).
QString SMainWindow::arrangerDescribeView()
{
    SStdMixerView *v = ensureArranger_();
    if( !v || !v->contentView() ) return QString();
    return QStringLiteral( "secondWidth=%1|scrollX=%2|hScroll=%3" )
        .arg( v->contentView()->getSecondWidth(), 0, 'f', 6 )
        .arg( (qulonglong) v->contentView()->getLeftOffset() )
        .arg( v->tkHScrollValue() );
}

// --- proposal 37 P6 test seams -------------------------------------------

bool SMainWindow::grabTrackHead( const QString &path, const QString &trackPath,
                                 int headHeight, int w, int h )
{
    SStdMixerView *v = ensureArranger_();
    if( !v ) return false;
    STrack *track = trackAtPath_( trackPath );
    if( !track ) return false;

    // Same off-screen head describeTrackHead builds - parentless, never shown -
    // so what is painted is the widget under test at the size under test.
    SSMVMixerControl head( nullptr, *v, *track );
    head.resize( w > 0 ? w : SMV_TRACK_CTRL_WIDTH,
                 h > 0 ? h : ( headHeight > 0 ? headHeight : 160 ) );
    if( head.layout() ) head.layout()->activate();
    head.describeHead();          // re-applies the density rules for this size
    const QPixmap pm = head.grab();
    if( pm.isNull() ) return false;
    return pm.save( path, "PNG" );
}

bool SMainWindow::grabTrackHead( const QString &trackPath, const QString &path,
                                 int headHeight, int headWidth,
                                 const twLevelSampleSet &level )
{
    SStdMixerView *v = ensureArranger_();
    if( !v ) return false;
    SProject *proj = SApplication::app().getCurrentProject();
    if( !proj ) return false;
    QList<int> idx_;
    SObject *root = sGestureRoot( proj, v, trackPath, idx_ );
    SObject *lane = splacements::laneAt( root, idx_ );
    STrack *track = dynamic_cast<STrack *>( lane );
    if( !track ) return false;

    auto head = buildHeadForTest_( *v, *track, headHeight, headWidth );
    // Applies the density rules to THIS size (Qt does not deliver a resizeEvent
    // to a widget that was never shown, so the grab would otherwise picture the
    // previous layout) AND puts the measured level in the bars, so the meter is
    // visible in the artifact rather than sitting at the floor.
    head->tkPushMeterLevel( level, 0 );
    const QPixmap pm = head->grab();
    if( pm.isNull() ) return false;
    return pm.save( path, "PNG" );
}

bool SMainWindow::dragAutomationPoint( const QString &owner, const QString &target,
                                       int slotIndex, int take, offset_t time,
                                       double value, offset_t toTime,
                                       double toValue, Qt::KeyboardModifiers mods )
{
    SStdMixerView *v = ensureArranger_();
    if( !v ) return false;
    return v->dragAutomationPoint( owner, target, slotIndex, take, time, value,
                                   toTime, toValue, mods );
}

bool SMainWindow::showAutomationLane( const QString &trackPath,
                                      const QString &target, int slotIndex,
                                      bool show )
{
    SStdMixerView *v = ensureArranger_();
    if( !v ) return false;
    STrack *track = trackAtPath_( trackPath );
    if( !track ) return false;
    return v->showAutomationLane( track, target, slotIndex, show );
}

bool SMainWindow::setClipEnvelopeEdit( bool on )
{
    SStdMixerView *v = ensureArranger_();
    if( !v ) return false;
    v->setClipEnvelopeEdit( on );
    return true;
}

bool SMainWindow::grabArrangerLanes( const QString &path, int w, int h )
{
    SStdMixerView *v = ensureArranger_();
    if( !v || !v->contentView() ) return false;
    SMVActualView *canvas = v->contentView();
    // The canvas is inside a never-shown window, so it has whatever size the
    // hidden layout gave it - 150x240 on this machine, which is not a picture
    // of anything. Its PARENT owns its geometry (the same trap grabEventEditor
    // hit with the dock), so the view has to be sized first and its layout
    // activated; resizing only the child is undone before grab() renders.
    if( w > 0 && h > 0 ) {
        // The canvas is inside a never-shown window, so it has whatever size
        // the hidden layout gave it - 150x240 on this machine, which is not a
        // picture of anything. Its geometry belongs to its parents all the way
        // up (the same trap grabEventEditor hit with the dock), so the WINDOW
        // is what has to be resized; resizing the child alone is undone before
        // grab() renders. The extra room is the scrollbars and the toolbars.
        resize( w + v->getTrackControlWidth() + 48, h + 160 );
        if( layout() ) layout()->activate();
        if( v->layout() ) v->layout()->activate();
    }
    const QPixmap pm = canvas->grab();
    if( pm.isNull() ) return false;
    return pm.save( path, "PNG" );
}

QString SMainWindow::describeEventEditor( const QString &clipPath,
                                          const QString &kind, bool rebind )
{
    if( !eventEditor_ ) return QString();
    // The editor's axis mirrors the arranger's zoom/scroll, so the arranger has
    // to exist before the description (and the PNG) mean anything.
    ensureArranger_();
    linkEventEditorAxis();
    if( !kind.isEmpty() ) eventEditor_->setKind( kind );

    // Empty clipPath = whatever the SELECTION resolves to, which is the
    // production behaviour. A named path binds the dock explicitly, so a case
    // can describe a clip it has not selected. ROOT-QUALIFIED (QBX-244):
    // "Drums:0,0" is the arrangement's clip, a bare "0,0" the master's.
    //
    // `rebind = false` describes the dock AS IT STANDS, binding nothing: the
    // only way to see what a GESTURE bound (the double-click), since the
    // selection-follow above would otherwise re-resolve it and hide a wrong
    // binding behind a right selection.
    if( rebind ) eventEditor_->bindClip( clipPath );
    return eventEditor_->describe();
}

// The piano roll a playhead/keys seam reads: the dock switched to the piano
// roll and, for a named clip, bound to it -- through the same axis link the
// production dock has, so the line's x is the x the paint would use.
static SPianoRollView *pianoRollForSeam( SEventEditorDock *dock,
                                         const QString &clipPath )
{
    if( !dock ) return nullptr;
    dock->setKind( QStringLiteral( "pianoroll" ) );
    if( !clipPath.isEmpty() ) dock->bindClip( clipPath );
    return dock->pianoRoll();
}

QString SMainWindow::describePianoRollPlayhead( const QString &clipPath )
{
    if( !eventEditor_ ) return QString();
    ensureArranger_();
    linkEventEditorAxis();
    SPianoRollView *roll = pianoRollForSeam( eventEditor_, clipPath );
    return roll ? roll->describePlayhead() : QString();
}

QString SMainWindow::describePianoRollKeys( const QString &clipPath )
{
    if( !eventEditor_ ) return QString();
    ensureArranger_();
    linkEventEditorAxis();
    SPianoRollView *roll = pianoRollForSeam( eventEditor_, clipPath );
    if( !roll ) return QString();
    roll->pollInputKeys();
    return roll->describeKeys();
}

void SMainWindow::onEventEditorVisibility( bool visible )
{
    if( !visible && eventEditor_ ) eventEditor_->releaseAudition( "event editor closed" );
}

bool SMainWindow::pianoRollKey( const QString &clipPath, const QString &phase,
                                int key, int pointer, QString *why )
{
    if( !eventEditor_ ) { if( why ) *why = QStringLiteral( "no event editor" ); return false; }
    if( phase == QLatin1String( "close-editor" ) ) {
        // The dock's own handler: a headless run never shows the dock, so
        // QDockWidget::visibilityChanged cannot fire here.
        qDockEventEditor_->hide();
        onEventEditorVisibility( false );
        return true;
    }
    ensureArranger_();
    linkEventEditorAxis();
    SPianoRollView *roll = pianoRollForSeam( eventEditor_, clipPath );
    if( !roll ) { if( why ) *why = QStringLiteral( "no piano roll bound" ); return false; }
    return roll->tkAuditionKey( phase, key, pointer, why );
}

bool SMainWindow::grabEventEditor( const QString &path, int w, int h )
{
    if( !eventEditor_ || !qDockEventEditor_ ) return false;

    // The dock's LAYOUT owns the widget's geometry, so a resize() while it is
    // parented is undone before grab() renders - the first version of this grab
    // produced a 620x186 strip of whatever the hidden main window happened to
    // allot. Detach, size, grab, re-attach: the widget under test is still the
    // real one, at a size a human can read.
    const bool detach = ( w > 0 && h > 0 );
    if( detach ) {
        eventEditor_->setParent( nullptr );
        eventEditor_->resize( w, h );
        if( eventEditor_->layout() ) eventEditor_->layout()->activate();
    }
    const QPixmap pm = eventEditor_->grab();
    if( detach ) qDockEventEditor_->setWidget( eventEditor_ );
    if( pm.isNull() ) return false;
    return pm.save( path, "PNG" );
}

bool SMainWindow::dragNote( const QString &clipPath, qint64 tick, int key,
                            int channel, qint64 toTick, int toKey,
                            const QString &edge, const QString &lane,
                            double toValue, Qt::KeyboardModifiers mods,
                            const QString &phase )
{
    if( !eventEditor_ ) return false;
    // The axis must exist before a gesture can be expressed in pixels; the
    // arranger owns the zoom the editor mirrors.
    ensureArranger_();
    linkEventEditorAxis();

    // A release lets go of the drag already held: re-binding would refresh
    // the view under it.
    if( phase != QLatin1String( "release" ) ) eventEditor_->bindClip( clipPath );
    SPianoRollView *roll = eventEditor_->pianoRoll();
    if( !roll ) return false;
    return roll->tkDragNote( tick, key, channel, toTick, toKey, edge, lane,
                             toValue, mods, phase );
}

bool SMainWindow::eventEditorKey( const QString &clipPath,
                                  const QString &keyName, int repeats )
{
    if( !eventEditor_ ) return false;
    // Same preamble as dragNote: the axis must exist before the view can
    // resolve anything, and the arranger owns the zoom the editor mirrors.
    ensureArranger_();
    linkEventEditorAxis();

    eventEditor_->bindClip( clipPath );
    SPianoRollView *roll = eventEditor_->pianoRoll();
    if( !roll ) return false;
    return roll->tkPressKey( keyName, repeats );
}

bool SMainWindow::eventEditorDoubleClick( const QString &clipPath,
                                          qint64 tick, int key )
{
    if( !eventEditor_ ) return false;
    ensureArranger_();
    linkEventEditorAxis();

    eventEditor_->bindClip( clipPath );
    SPianoRollView *roll = eventEditor_->pianoRoll();
    if( !roll ) return false;
    return roll->tkDoubleClick( tick, key );
}

bool SMainWindow::scrollEventEditorTime( const QString &clipPath,
                                         const QString &to )
{
    if( !eventEditor_ ) return false;
    ensureArranger_();
    linkEventEditorAxis();

    eventEditor_->bindClip( clipPath );
    return eventEditor_->tkScrollTime( to );
}

bool SMainWindow::dragNotePastEdge( const QString &clipPath, qint64 tick,
                                    int key, const QString &edge, int steps )
{
    if( !eventEditor_ ) return false;
    ensureArranger_();
    linkEventEditorAxis();

    eventEditor_->bindClip( clipPath );
    SPianoRollView *roll = eventEditor_->pianoRoll();
    if( !roll ) return false;
    return roll->tkDragPastEdge( tick, key, edge, steps );
}

bool SMainWindow::drawCc( const QString &clipPath, int controller,
                          qint64 tick, double value )
{
    if( !eventEditor_ ) return false;
    ensureArranger_();
    linkEventEditorAxis();

    eventEditor_->bindClip( clipPath );
    if( !eventEditor_->tkShowCcLane( controller ) ) return false;
    SPianoRollView *roll = eventEditor_->pianoRoll();
    if( !roll ) return false;
    return roll->tkDrawCc( controller, tick, value );
}

int SMainWindow::scrollEventEditorKeys( const QString &clipPath, int topKey )
{
    if( !eventEditor_ ) return -1;
    ensureArranger_();
    linkEventEditorAxis();

    eventEditor_->bindClip( clipPath );
    SPianoRollView *roll = eventEditor_->pianoRoll();
    if( !roll ) return -1;
    return roll->tkScrollKeys( topKey );
}

bool SMainWindow::virtualKey( int key, double velocity, qint64 durationTicks )
{
    if( !virtualKeys_ ) return false;
    return virtualKeys_->pressNote( key, velocity, durationTicks );
}

bool SMainWindow::virtualKeyHold( int key, double velocity )
{
    if( !virtualKeys_ ) return false;
    if( key < 0 || key > 127 ) return false;
    virtualKeys_->holdNote( key, velocity );
    return true;
}

bool SMainWindow::virtualKeyRelease( int key )
{
    if( !virtualKeys_ ) return false;
    if( key < 0 ) { virtualKeys_->releaseAll(); return true; }
    if( key > 127 ) return false;
    virtualKeys_->releaseNote( key );
    return true;
}

QString SMainWindow::describeVirtualKeys() const
{
    return virtualKeys_ ? virtualKeys_->describe() : QString();
}

bool SMainWindow::grabLevelMeter( const QString &path, const twLevelSampleSet &s,
                                  bool vertical, int w, int h )
{
    SLevelMeter meter( nullptr );
    const int lanes = s.lanes > 0 ? s.lanes : 1;
    meter.setLanes( lanes, lanes );
    meter.setOrientation( vertical ? Qt::Vertical : Qt::Horizontal );
    meter.resize( w, h );

    // Two pushes a simulated second apart: the first sets the peak and arms the
    // hold, the second lets the peak decay away from it so the held tick is drawn
    // in a DIFFERENT place than the bar top — otherwise the grab could not tell
    // the two apart. Every lane decays together, so a multi-lane grab shows the
    // held ticks at their own heights.
    meter.pushLevel( s, 0 );
    twLevelSampleSet decayed = s;
    for( int i = 0; i < lanes; ++i ) decayed.lane[i].peak *= 0.5f;
    meter.pushLevel( decayed, 250 );

    const QPixmap pm = meter.grab();
    if( pm.isNull() ) return false;
    return pm.save( path, "PNG" );
}

bool SMainWindow::arrangerSetLaneView( int laneScaleRow, double laneScale,
                                       int toggleTakesRow, int baseTrackHeight,
                                       int topRow )
{
    SStdMixerView *v = ensureArranger_();
    if( !v ) return false;
    if( toggleTakesRow >= 0 ) {
        const STrackRow *r = v->rowAt( toggleTakesRow );
        if( !r || !r->track ) return false;
        v->toggleTrackTakesExpanded( r->track );
    }
    if( laneScaleRow >= 0 && laneScale > 0.0 ) {
        const STrackRow *r = v->rowAt( laneScaleRow );
        if( !r || !r->track ) return false;
        v->setTrackHeightScale( r->track, laneScale );
    }
    if( baseTrackHeight > 0 ) v->tkSetBaseTrackHeight( baseTrackHeight );
    if( topRow >= 0 )         v->tkSetTopRow( topRow );
    return true;
}

QString SMainWindow::arrangerLaneAlignment()
{
    SStdMixerView *v = ensureArranger_();
    if( !v ) return QStringLiteral( "no arranger view" );
    return v->tkCheckLaneAlignment();
}

bool SMainWindow::arrangerSetZoomPan( double secondWidth, qlonglong scrollX )
{
    SStdMixerView *v = ensureArranger_();
    if( !v || !v->contentView() ) return false;
    if( secondWidth > 0.0 ) v->contentView()->setSecondWidth( secondWidth );
    if( scrollX >= 0 )      v->contentView()->setLeftOffset( (offset_t) scrollX );
    return true;
}

QString SMainWindow::arrangerDescribeScrollRange()
{
    SStdMixerView *v = ensureArranger_();
    if( !v || !v->contentView() || v->rowCount() <= 0 ) return QString();
    const int maxScroll = v->tkVerticalScrollMaximum();
    // Scroll exactly as far as the real scrollbar's own maximum allows —
    // NOT to rowCount()-1, which tkSetTopRow() would happily accept but which
    // is not what a mouse wheel can actually reach (see the header comment on
    // tkVerticalScrollMaximum()). maxScroll is PIXELS since fix/arranger-ui-
    // fixes C (it used to be a row index) — go through the content view's
    // own pixel setter, not tkSetTopRow(), which now takes a ROW.
    v->contentView()->setTopPixel( maxScroll );
    const int lastRow = v->rowCount() - 1;
    const int bottom = v->contentView()->laneTop( lastRow ) + v->rowHeight( lastRow );
    const int canvasHeight = v->contentView()->height();
    return QStringLiteral( "maxScroll=%1|lastRowBottom=%2|canvasHeight=%3|fullyVisible=%4" )
        .arg( maxScroll ).arg( bottom ).arg( canvasHeight )
        .arg( bottom <= canvasHeight ? "true" : "false" );
}

void SMainWindow::groupTrack()
{
    SStdMixerView *v = ensureArranger_();
    if( v ) v->ctGroupTrack();
}

void SMainWindow::ungroupTrack()
{
    SStdMixerView *v = ensureArranger_();
    if( v ) v->ctUngroupTrack();
}

void SMainWindow::onTempoSpinChanged( double bpm )
{
    // Through the set-tempo VERB (proposal 37 D2): it is the only tempo write,
    // it re-derives every beats-timebase link so MIDI clips stay on their bar,
    // and it coalesces a spin-box drag into one undo step. The resulting
    // bpmTempoChanged updates the grid and echoes back to the box, but
    // setValue to an unchanged value emits nothing, so there is no loop.
    if( currentProject_ ) SApplication::app().submitAction( new SSetTempoAction( bpm ) );
}

void SMainWindow::undo()
{
    SApplication::app().actionHistory()->undo();
    // Refresh the view after undo
    if (projectRootWidget_) {
        projectRootWidget_->update();
    }
}

void SMainWindow::redo()
{
    SApplication::app().actionHistory()->redo();
    // Refresh the view after redo
    if (projectRootWidget_) {
        projectRootWidget_->update();
    }
}

void SMainWindow::showOptionsDialog()
{
    // -1 = no explicit page (AC-b1): the dialog opens on whichever page it
    // was last CLOSED on, rather than always on Mouse navigation. Every
    // OTHER caller of openOptionsDialogAt() names a real page on purpose and
    // must keep winning over that memory -- see the sentinel's own comment.
    openOptionsDialogAt( -1 );
}

void SMainWindow::showUnusedRecordings()
{
    // THE RESOURCES WINDOW ASKS THE QUESTION; THE DOCK ANSWERS IT (QBX-197).
    // This used to open SCleanupDialog, which carried its OWN regex over the
    // recorder's naming and its own reference walk, and deleted with
    // QFile::remove -- permanently, and on the looser of the app's two name
    // tests. The dock reads srecfiles::scanUnused, which is now the only
    // definition of "a file the recorder wrote", and removal goes through
    // cleanup-takes to the TRASH.
    //
    // show + raise + refresh rather than a blind toggle, for the reason the F2
    // action gives: a dock may be closed, or open but buried in a tab group,
    // and a toggle would then HIDE the thing the user just asked for. The
    // refresh is because the dock is cheap to rescan and the user has just
    // said they want current information.
    //
    // NO PROJECT IS NOT AN ERROR HERE, which is why the warning box the dialog
    // showed is gone: the dock is honest with no project open (it then lists
    // only what this session reported as skipped) and saying so in a modal was
    // only necessary because the dialog had nothing to show.
    if( !qDockUnusedRecordings_ ) return;
    qDockUnusedRecordings_->show();
    qDockUnusedRecordings_->raise();
    if( unusedRecordingsView_ ) unusedRecordingsView_->refresh();
}

QString SMainWindow::describeUnusedFilesDock()
{
    if( !qDockUnusedRecordings_ || !unusedRecordingsView_ ) return QString();
    // Refreshed first, as showUnusedRecordings() does: a scripted run never
    // shows the dock, and what is asserted is what a user opening it sees.
    unusedRecordingsView_->refresh();
    return QStringLiteral( "dock=%1|menu=%2|" )
               .arg( qDockUnusedRecordings_->windowTitle(),
                     actUnusedFiles_ ? actUnusedFiles_->text() : QString() )
           + unusedRecordingsView_->describe();
}

QString SMainWindow::describeExternFileList()
{
    if( !externFileList_ ) return QString();
    // BIND ONCE, as describeTrackDetailDock attaches once: a scripted run
    // never reaches createDocksToolbars(), so the first call is where the
    // list starts listening. Through setProject(), the production binding.
    SProject *proj = SApplication::app().getCurrentProject();
    if( proj && externFileList_->project() != proj ) externFileList_->setProject( proj );
    // NOT a refresh: only what a trigger marked stale is re-read, as the
    // list's own timer would once visible (a --test-case run never shows
    // it). A list that missed a trigger shows the miss here.
    externFileList_->flushMediaRefresh();
    return externFileList_->describe();
}

void SMainWindow::measureAudioLatenciesIfNeeded()
{
    SSettings &settings = SSettings::instance();
    QString outDeviceId = settings.audioDeviceId();
    QString inDeviceId = settings.audioInputDeviceId();

    // Check if both latencies are already cached
    bool outKnown = settings.audioOutputLatencyFrames( outDeviceId ) > 0;
    bool inKnown = settings.audioInputLatencyFrames( inDeviceId ) > 0;

    if( outKnown && inKnown ) {
        return;  // Both latencies cached, nothing to do
    }

    // Show modal dialog while measuring
    QDialog progressDlg( this );
    progressDlg.setWindowTitle( "Initializing Audio" );
    progressDlg.setModal( true );
    progressDlg.setWindowFlags( progressDlg.windowFlags() & ~Qt::WindowContextHelpButtonHint );

    QVBoxLayout *layout = new QVBoxLayout( &progressDlg );
    QLabel *label = new QLabel( "Checking audio devices..." );
    layout->addWidget( label );

    progressDlg.setMinimumWidth( 300 );
    progressDlg.setMinimumHeight( 100 );
    progressDlg.show();
    QApplication::processEvents();

    // Measure output latency if not cached
    if( !outKnown ) {
        auto spk = SApplication::app().getSpeaker();
        if( spk ) {
            audio::AudioBackend *backend = spk->getBackend();
            if( backend ) {
                uint32_t latency = backend->getLatencyFrames();
                if( latency > 0 ) {
                    settings.setAudioOutputLatencyFrames( outDeviceId, latency );
                }
            }
        }
    }

    // Measure input latency if not cached
    if( !inKnown ) {
        std::unique_ptr<audio::AudioInput> input = audio::createAudioInput();
        if( input ) {
            // Try to open with a 500ms timeout
            if( input->openDevice( inDeviceId.toStdString(), 48000 ) == 0 ) {
                uint32_t latency = input->getLatencyFrames();
                if( latency > 0 ) {
                    settings.setAudioInputLatencyFrames( inDeviceId, latency );
                }
                input->closeDevice();
            }
        }
    }

    progressDlg.close();
}

SMainWindow::~SMainWindow()
{
}

