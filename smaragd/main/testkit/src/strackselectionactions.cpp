#include "app/testkit/strackselectionactions.h"
#include "app/actions/sactionregistry.h"
#include "app/shell/smainwindow.h"
#include "app/model/sproject.h"
#include "app/model/splacements.h"
#include "app/objects/mixer/sstdmixer.h"
#include "app/objects/track/strack.h"
#include "app/objects/track/strackpath.h"
#include <QApplication>
#include <QDebug>
#include <QDomElement>
#include <QStringList>

// The arranger lives under the main window, and testkit may not include
// app/timeline (tools/check_layering.py) — so the gesture verbs reach it
// through the shell, the same route drag-clip-edge uses. The ASSERTION does
// not: the selection set lives on SStdMixer, which testkit may include.
static SMainWindow *mainWindow()
{
    for( QWidget *w : QApplication::topLevelWidgets() ) {
        if( SMainWindow *win = qobject_cast<SMainWindow *>( w ) ) return win;
    }
    return nullptr;
}

static bool parseModifiers( const QString &modStr, Qt::KeyboardModifiers &out,
                            const char *who )
{
    out = Qt::NoModifier;
    const QString s = modStr.trimmed();
    if( s.isEmpty() ) return true;
    const QStringList parts = s.split( '+', Qt::SkipEmptyParts );
    for( const QString &raw : parts ) {
        const QString m = raw.trimmed().toLower();
        if( m == "ctrl" )       out |= Qt::ControlModifier;
        else if( m == "shift" ) out |= Qt::ShiftModifier;
        else if( m == "alt" )   out |= Qt::AltModifier;
        else {
            qWarning() << who << ": unknown modifier:" << raw;
            return false;
        }
    }
    return true;
}

// --- select-track -----------------------------------------------------------

SApplyResult SSelectTrackAction::apply( SProject * /*project*/ )
{
    SMainWindow *win = mainWindow();
    if( !win ) {
        qWarning() << "select-track: no main window";
        return { false, nullptr };
    }
    Qt::KeyboardModifiers mods = Qt::NoModifier;
    if( !parseModifiers( modifiers_, mods, "select-track" ) ) {
        return { false, nullptr };
    }
    if( !win->selectTrackGesture( trackPath_, mods ) ) {
        qWarning() << "select-track: no track at" << trackPath_;
        return { false, nullptr };
    }
    return { true, nullptr };   // selection is view state: nothing to undo
}

void SSelectTrackAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", trackPath_ );
    if( !modifiers_.isEmpty() ) elem.setAttribute( "modifiers", modifiers_ );
}

bool SSelectTrackAction::readXml( const QDomElement &elem, int /*version*/ )
{
    trackPath_ = elem.attribute( "trackPath", "0" );
    modifiers_ = elem.attribute( "modifiers", "" );
    Qt::KeyboardModifiers ignored;
    return parseModifiers( modifiers_, ignored, "select-track" );
}

// --- track-head-toggle ------------------------------------------------------

SApplyResult STrackHeadToggleAction::apply( SProject * /*project*/ )
{
    SMainWindow *win = mainWindow();
    if( !win ) {
        qWarning() << "track-head-toggle: no main window";
        return { false, nullptr };
    }
    if( !win->toggleTrackHead( trackPath_, control_, on_ ) ) {
        qWarning() << "track-head-toggle: no head for" << trackPath_
                   << "or unknown control" << control_;
        return { false, nullptr };
    }
    // The button pushed whatever actions it pushes (a macro for a broadcast);
    // undoing THAT reverses the gesture. Nothing to invert here.
    return { true, nullptr };
}

void STrackHeadToggleAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", trackPath_ );
    elem.setAttribute( "control", control_ );
    elem.setAttribute( "on", on_ ? "1" : "0" );
}

bool STrackHeadToggleAction::readXml( const QDomElement &elem, int /*version*/ )
{
    trackPath_ = elem.attribute( "trackPath", "0" );
    control_   = elem.attribute( "control", "mute" ).trimmed().toLower();
    static const QStringList known{ "mute", "solo", "arm", "takes", "group" };
    if( !known.contains( control_ ) ) {
        qWarning() << "track-head-toggle: unknown control:" << control_;
        return false;
    }
    const QString v = elem.attribute( "on", "1" );
    on_ = ( v == "1" || v.compare( "true", Qt::CaseInsensitive ) == 0 );
    return true;
}

// --- click-monitor-speaker / assert-monitor-menu (QBX-143) --------------------

SApplyResult SClickMonitorSpeakerAction::apply( SProject * )
{
    SMainWindow *win = mainWindow();
    if( !win ) {
        qWarning() << "click-monitor-speaker: no main window";
        return { false, nullptr };
    }
    if( !win->clickMonitorSpeaker( trackPath_, button_, item_ ) ) {
        qWarning() << "click-monitor-speaker: no speaker on a head for" << trackPath_
                   << "or no menu item" << item_;
        return { false, nullptr };
    }
    // The button pushed its own set-monitor-mode; undoing THAT reverses it.
    return { true, nullptr };
}

void SClickMonitorSpeakerAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", trackPath_ );
    elem.setAttribute( "button", button_ );
    if( !item_.isEmpty() ) elem.setAttribute( "item", item_ );
}

bool SClickMonitorSpeakerAction::readXml( const QDomElement &elem, int /*version*/ )
{
    trackPath_ = elem.attribute( "trackPath", "0" );
    button_    = elem.attribute( "button", "left" ).trimmed().toLower();
    item_      = elem.attribute( "item" );
    if( button_ != QLatin1String( "left" ) && button_ != QLatin1String( "right" ) ) {
        qWarning() << "click-monitor-speaker: unknown button:" << button_;
        return false;
    }
    if( button_ == QLatin1String( "right" ) && item_.isEmpty() ) {
        qWarning() << "click-monitor-speaker: button=\"right\" needs an item";
        return false;
    }
    return true;
}

// --- pick-arm-menu (QBX-465) -------------------------------------------------

SApplyResult SPickArmMenuAction::apply( SProject * )
{
    SMainWindow *win = mainWindow();
    if( !win ) {
        qWarning() << "pick-arm-menu: no main window";
        return { false, nullptr };
    }
    if( !win->pickArmMenu( trackPath_, item_ ) ) {
        qWarning() << "pick-arm-menu: no arm menu on a head for" << trackPath_
                   << "or no enabled item at" << item_;
        return { false, nullptr };
    }
    // The menu pushed its own verbs; undoing THOSE reverses the pick.
    return { true, nullptr };
}

void SPickArmMenuAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", trackPath_ );
    elem.setAttribute( "item", item_ );
}

bool SPickArmMenuAction::readXml( const QDomElement &elem, int /*version*/ )
{
    trackPath_ = elem.attribute( "trackPath", "0" );
    item_      = elem.attribute( "item" );
    if( item_.trimmed().isEmpty() ) {
        qWarning() << "pick-arm-menu: needs an item";
        return false;
    }
    return true;
}

SApplyResult SAssertMonitorMenuAction::apply( SProject * )
{
    SMainWindow *win = mainWindow();
    if( !win ) {
        qWarning() << "assert-monitor-menu: no main window";
        return { false, nullptr };
    }
    const QString desc = win->describeMonitorMenu( trackPath_, menu_ );
    qInfo().noquote() << "assert-monitor-menu:" << menu_ << "of" << trackPath_ << desc;
    if( desc.isEmpty() ) {
        qWarning().noquote() << "assert-monitor-menu FAILED: no" << menu_
                             << "Monitor menu on a head for" << trackPath_;
        return { false, nullptr };
    }
    if( !contains_.isEmpty() && !desc.contains( contains_ ) ) {
        qWarning().noquote() << "assert-monitor-menu FAILED:" << desc << "lacks" << contains_;
        return { false, nullptr };
    }
    if( !absent_.isEmpty() && desc.contains( absent_ ) ) {
        qWarning().noquote() << "assert-monitor-menu FAILED:" << desc
                             << "unexpectedly contains" << absent_;
        return { false, nullptr };
    }
    if( !sameAs_.isEmpty() ) {
        const QString other = win->describeMonitorMenu( trackPath_, sameAs_ );
        if( other != desc ) {
            qWarning().noquote() << "assert-monitor-menu FAILED: the" << menu_ << "menu"
                                 << desc << "differs from the" << sameAs_ << "menu" << other;
            return { false, nullptr };
        }
    }
    return { true, nullptr };
}

void SAssertMonitorMenuAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", trackPath_ );
    elem.setAttribute( "menu", menu_ );
    if( !contains_.isEmpty() ) elem.setAttribute( "contains", contains_ );
    if( !absent_.isEmpty() )   elem.setAttribute( "absent", absent_ );
    if( !sameAs_.isEmpty() )   elem.setAttribute( "sameAs", sameAs_ );
}

bool SAssertMonitorMenuAction::readXml( const QDomElement &elem, int /*version*/ )
{
    trackPath_ = elem.attribute( "trackPath", "0" );
    menu_      = elem.attribute( "menu", "speaker" ).trimmed().toLower();
    contains_  = elem.attribute( "contains" );
    absent_    = elem.attribute( "absent" );
    sameAs_    = elem.attribute( "sameAs" ).trimmed().toLower();
    auto known = []( const QString &m ) {
        return m == QLatin1String( "speaker" ) || m == QLatin1String( "arm" );
    };
    if( !known( menu_ ) || ( !sameAs_.isEmpty() && !known( sameAs_ ) ) ) {
        qWarning() << "assert-monitor-menu: menu/sameAs must be speaker or arm";
        return false;
    }
    return true;
}

// --- drag-track -------------------------------------------------------------

SApplyResult SDragTrackAction::apply( SProject * /*project*/ )
{
    SMainWindow *win = mainWindow();
    if( !win ) {
        qWarning() << "drag-track: no main window";
        return { false, nullptr };
    }
    if( !win->dragTrackHead( trackPath_, targetRow_, nestOnto_ ) ) {
        qWarning() << "drag-track: no head for" << trackPath_
                   << "or bad targetRow" << targetRow_;
        return { false, nullptr };
    }
    // The drop pushed its own action(s) — a macro when several tracks moved.
    return { true, nullptr };
}

void SDragTrackAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", trackPath_ );
    elem.setAttribute( "targetRow", targetRow_ );
    elem.setAttribute( "mode", nestOnto_ ? "onto" : "before" );
}

bool SDragTrackAction::readXml( const QDomElement &elem, int /*version*/ )
{
    trackPath_ = elem.attribute( "trackPath", "0" );
    bool ok = false;
    targetRow_ = elem.attribute( "targetRow", "0" ).toInt( &ok );
    if( !ok || targetRow_ < 0 ) {
        qWarning() << "drag-track: invalid targetRow:"
                   << elem.attribute( "targetRow" );
        return false;
    }
    const QString mode = elem.attribute( "mode", "onto" ).trimmed().toLower();
    if( mode == "onto" )        nestOnto_ = true;
    else if( mode == "before" ) nestOnto_ = false;
    else {
        qWarning() << "drag-track: unknown mode:" << mode;
        return false;
    }
    return true;
}

// --- fader-key ---------------------------------------------------------------

SApplyResult SHeadFaderAction::apply( SProject * /*project*/ )
{
    SMainWindow *win = mainWindow();
    if( !win ) {
        qWarning() << "head-fader: no main window";
        return { false, nullptr };
    }
    if( !win->setHeadFaderDb( trackPath_, db_ ) ) {
        qWarning() << "head-fader: no head for" << trackPath_
                   << "(a hidden lane has none), or the fader already holds"
                      " that tick";
        return { false, nullptr };
    }
    // NOT undoable itself: the fader's own handler submits the real
    // set-track-volume (or an automation write tick while playing), and THAT
    // is the undo step -- exactly as the automation UI gestures are.
    return { true, nullptr };
}

void SHeadFaderAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", trackPath_ );
    elem.setAttribute( "db", QString::number( db_ ) );
}

bool SHeadFaderAction::readXml( const QDomElement &elem, int /*version*/ )
{
    trackPath_ = elem.attribute( "trackPath", "0" );
    db_        = elem.attribute( "db", "0" ).toDouble();
    return true;
}

static const bool s_reg_headfader = (
    SActionRegistry::instance().registerType(
        QStringLiteral("head-fader"),
        []{ return new SHeadFaderAction; }
    ), true
);

SApplyResult SFaderKeyAction::apply( SProject * /*project*/ )
{
    SMainWindow *win = mainWindow();
    if( !win ) {
        qWarning() << "fader-key: no main window";
        return { false, nullptr };
    }
    if( !win->sendFaderKey( trackPath_, key_ ) ) {
        qWarning() << "fader-key: no head for" << trackPath_
                   << "or unknown key" << key_;
        return { false, nullptr };
    }
    // The keystroke reaches the transport (a manual seek); nothing here to
    // undo, exactly like select-track.
    return { true, nullptr };
}

SApplyResult SArrangerMenuAction::apply( SProject * /*project*/ )
{
    SMainWindow *win = mainWindow();
    if( !win ) {
        qWarning() << "arranger-menu: no main window";
        return { false, nullptr };
    }
    if( !win->triggerArrangerMenu( trackPath_, (offset_t) at_, clip_, item_,
                                   takeRow_ ) ) {
        qWarning() << "arranger-menu: no lane at" << trackPath_
                   << "or the menu does not offer" << item_
                   << "(or offers it greyed)";
        return { false, nullptr };
    }
    // The GESTURE is not undoable; whatever the item submitted is. Opening a
    // menu and clicking it is not itself an edit -- the same rule select-track
    // and fader-key follow.
    return { true, nullptr };
}

void SArrangerMenuAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", trackPath_ );
    elem.setAttribute( "at", (qlonglong) at_ );
    elem.setAttribute( "clip", clip_ );
    elem.setAttribute( "item", item_ );
    elem.setAttribute( "takeRow", takeRow_ );
}

bool SArrangerMenuAction::readXml( const QDomElement &elem, int /*version*/ )
{
    trackPath_ = elem.attribute( "trackPath", "0" );
    at_        = elem.attribute( "at", "0" ).toLongLong();
    clip_      = elem.attribute( "clip", "-1" ).toInt();
    takeRow_   = elem.attribute( "takeRow", "-1" ).toInt();
    item_      = elem.attribute( "item" );
    if( item_.isEmpty() ) {
        qWarning() << "arranger-menu: `item` is required";
        return false;
    }
    return true;
}

SApplyResult SQueueSampleFileAction::apply( SProject * /*project*/ )
{
    SMainWindow *win = mainWindow();
    if( !win ) {
        qWarning() << "queue-sample-file: no main window";
        return { false, nullptr };
    }
    if( !win->queueSampleFile( path_ ) ) {
        qWarning() << "queue-sample-file: no arranger to queue" << path_ << "on";
        return { false, nullptr };
    }
    // Nothing is placed and nothing is undoable -- the insert that consumes
    // this answer is.
    return { true, nullptr };
}

void SQueueSampleFileAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "path", path_ );
}

bool SQueueSampleFileAction::readXml( const QDomElement &elem, int /*version*/ )
{
    path_ = elem.attribute( "path" );
    if( path_.isEmpty() ) {
        qWarning() << "queue-sample-file: `path` is required";
        return false;
    }
    return true;
}

SApplyResult SAssertArrangerMenuAction::apply( SProject * /*project*/ )
{
    SMainWindow *win = mainWindow();
    if( !win ) {
        qWarning() << "assert-arranger-menu: no main window";
        return { false, nullptr };
    }
    const QString desc =
        win->describeArrangerMenu( trackPath_, (offset_t) at_, clip_,
                                   takeRow_ );
    if( desc.isEmpty() ) {
        qWarning() << "assert-arranger-menu: no lane at" << trackPath_
                   << "(or no arranger)";
        return { false, nullptr };
    }
    if( !contains_.isEmpty() && !desc.contains( contains_ ) ) {
        qWarning().noquote() << "assert-arranger-menu FAILED: expected"
                             << contains_ << "in" << desc;
        return { false, nullptr };
    }
    if( !absent_.isEmpty() && desc.contains( absent_ ) ) {
        qWarning().noquote() << "assert-arranger-menu FAILED: did NOT expect"
                             << absent_ << "in" << desc;
        return { false, nullptr };
    }
    return { true, nullptr };
}

void SAssertArrangerMenuAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", trackPath_ );
    elem.setAttribute( "at", (qlonglong) at_ );
    elem.setAttribute( "clip", clip_ );
    elem.setAttribute( "takeRow", takeRow_ );
    elem.setAttribute( "contains", contains_ );
    elem.setAttribute( "absent", absent_ );
}

bool SAssertArrangerMenuAction::readXml( const QDomElement &elem,
                                         int /*version*/ )
{
    trackPath_ = elem.attribute( "trackPath", "0" );
    at_        = elem.attribute( "at", "0" ).toLongLong();
    clip_      = elem.attribute( "clip", "-1" ).toInt();
    takeRow_   = elem.attribute( "takeRow", "-1" ).toInt();
    contains_  = elem.attribute( "contains" );
    absent_    = elem.attribute( "absent" );
    return true;
}

SApplyResult SFaderDragAction::apply( SProject * /*project*/ )
{
    SMainWindow *win = mainWindow();
    if( !win ) {
        qWarning() << "fader-drag: no main window";
        return { false, nullptr };
    }
    if( !win->dragFader( trackPath_, db_, steps_ ) ) {
        qWarning() << "fader-drag: no head for" << trackPath_
                   << "or the fader already sits at" << db_ << "dB";
        return { false, nullptr };
    }
    // The GESTURE is not undoable; what it submits is. Each set-track-volume
    // the drag produced went through the history on its own, exactly as a
    // user's drag does, which is the whole point of driving the real control.
    return { true, nullptr };
}

void SFaderDragAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", trackPath_ );
    elem.setAttribute( "db", db_ );
    elem.setAttribute( "steps", steps_ );
}

bool SFaderDragAction::readXml( const QDomElement &elem, int /*version*/ )
{
    trackPath_ = elem.attribute( "trackPath", "0" );
    db_        = elem.attribute( "db", "0" ).toDouble();
    steps_     = elem.attribute( "steps", "4" ).toInt();
    if( steps_ < 1 ) {
        qWarning() << "fader-drag: steps must be >= 1, got" << steps_;
        return false;
    }
    return true;
}

void SFaderKeyAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", trackPath_ );
    elem.setAttribute( "key", key_ );
}

bool SFaderKeyAction::readXml( const QDomElement &elem, int /*version*/ )
{
    trackPath_ = elem.attribute( "trackPath", "0" );
    key_       = elem.attribute( "key", "Home" );
    if( key_ != QStringLiteral( "Home" ) && key_ != QStringLiteral( "End" ) ) {
        qWarning() << "fader-key: unknown key:" << key_;
        return false;
    }
    return true;
}

// --- assert-track-volume ------------------------------------------------------

SApplyResult SAssertTrackVolumeAction::apply( SProject *project )
{
    // The path text may carry its own root qualifier ("Drums:0"); an
    // explicit pathRoot_ is the fallback for the bare spelling.
    const strackpath::QualifiedPath q_ = strackpath::parseQualified( trackPath_ );
    SObject *root = splacements::rootNamed(
        project, q_.root.isEmpty() ? pathRoot_ : q_.root );
    SObject *lane = splacements::laneAt( root, q_.idx );
    STrack *track = dynamic_cast<STrack *>( lane );
    if( !track ) {
        qWarning() << "assert-track-volume: no track at" << trackPath_;
        return { false, nullptr };
    }
    const double actual = track->getVolume();
    if( qAbs( actual - volumeDb_ ) > tolerance_ ) {
        qWarning() << "assert-track-volume FAILED: expected" << volumeDb_
                   << "dB but got" << actual << "dB (tolerance" << tolerance_ << ")";
        return { false, nullptr };
    }
    return { true, nullptr };
}

void SAssertTrackVolumeAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", trackPath_ );
    elem.setAttribute( "volumeDb", QString::number( volumeDb_ ) );
    elem.setAttribute( "tolerance", QString::number( tolerance_ ) );
}

bool SAssertTrackVolumeAction::readXml( const QDomElement &elem, int /*version*/ )
{
    trackPath_ = elem.attribute( "trackPath", "0" );
    volumeDb_  = elem.attribute( "volumeDb", "0" ).toDouble();
    tolerance_ = elem.attribute( "tolerance", "0.001" ).toDouble();
    return true;
}

// --- assert-track-pan ---------------------------------------------------------

SApplyResult SAssertTrackPanAction::apply( SProject *project )
{
    const strackpath::QualifiedPath q_ = strackpath::parseQualified( trackPath_ );
    SObject *root = splacements::rootNamed(
        project, q_.root.isEmpty() ? pathRoot_ : q_.root );
    SObject *lane = splacements::laneAt( root, q_.idx );
    STrack *track = dynamic_cast<STrack *>( lane );
    if( !track ) {
        qWarning() << "assert-track-pan: no track at" << trackPath_;
        return { false, nullptr };
    }
    const double actual = track->getPan();
    if( qAbs( actual - pan_ ) > tolerance_ ) {
        qWarning() << "assert-track-pan FAILED: expected" << pan_
                   << "but got" << actual << "(tolerance" << tolerance_ << ")";
        return { false, nullptr };
    }
    return { true, nullptr };
}

void SAssertTrackPanAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", trackPath_ );
    elem.setAttribute( "pan", QString::number( pan_ ) );
    elem.setAttribute( "tolerance", QString::number( tolerance_ ) );
}

bool SAssertTrackPanAction::readXml( const QDomElement &elem, int /*version*/ )
{
    trackPath_ = elem.attribute( "trackPath", "0" );
    pan_       = elem.attribute( "pan", "0" ).toDouble();
    tolerance_ = elem.attribute( "tolerance", "1e-6" ).toDouble();
    return true;
}

// --- assert-track-selection -------------------------------------------------

SApplyResult SAssertTrackSelectionAction::apply( SProject *project )
{
    SObject *root = splacements::rootNamed( project, pathRoot_ );
    SStdMixer *mixer = dynamic_cast<SStdMixer *>( root );
    if( !mixer ) {
        qWarning() << "assert-track-selection: no root mixer";
        return { false, nullptr };
    }

    QStringList have;
    for( STrack *t : mixer->getSelectedTracks() ) {
        const QList<int> p = strackpath::pathOf( mixer, t );
        // A selected track that is no longer IN the tree resolves to the empty
        // path; report it as such rather than silently dropping it.
        have << ( p.isEmpty() ? QStringLiteral( "<detached>" )
                              : strackpath::pathToString( p ) );
    }
    QStringList want = paths_.split( ';', Qt::SkipEmptyParts );
    for( QString &w : want ) w = w.trimmed();

    // Compared as a SET: click order is not part of the contract.
    QStringList haveSorted = have;  haveSorted.sort();
    QStringList wantSorted = want;  wantSorted.sort();
    if( haveSorted != wantSorted ) {
        qWarning() << "assert-track-selection FAILED: expected"
                   << wantSorted << "but the selection is" << haveSorted;
        return { false, nullptr };
    }

    if( hasPrimary_ ) {
        STrack *p = mixer->getSelectedTrack();
        const QString actual =
            p ? strackpath::pathToString( strackpath::pathOf( mixer, p ) )
              : QString();
        if( actual != primary_.trimmed() ) {
            qWarning() << "assert-track-selection FAILED: expected primary"
                       << primary_ << "but it is" << actual;
            return { false, nullptr };
        }
    }
    return { true, nullptr };
}

void SAssertTrackSelectionAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "paths", paths_ );
    if( hasPrimary_ ) elem.setAttribute( "primary", primary_ );
}

bool SAssertTrackSelectionAction::readXml( const QDomElement &elem, int /*version*/ )
{
    paths_      = elem.attribute( "paths", "" );
    hasPrimary_ = elem.hasAttribute( "primary" );
    primary_    = elem.attribute( "primary", "" );
    return true;
}

static const bool s_reg_selecttrack =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "select-track" ),
          [] { return new SSelectTrackAction; } ),
      true );

static const bool s_reg_asserttrackpan =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "assert-track-pan" ),
          [] { return new SAssertTrackPanAction; } ),
      true );

static const bool s_reg_trackheadtoggle =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "track-head-toggle" ),
          [] { return new STrackHeadToggleAction; } ),
      true );

static const bool s_reg_clickmonitorspeaker =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "click-monitor-speaker" ),
          [] { return new SClickMonitorSpeakerAction; } ),
      true );

static const bool s_reg_pickarmmenu =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "pick-arm-menu" ),
          [] { return new SPickArmMenuAction; } ),
      true );

static const bool s_reg_assertmonitormenu =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "assert-monitor-menu" ),
          [] { return new SAssertMonitorMenuAction; } ),
      true );

static const bool s_reg_dragtrack =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "drag-track" ),
          [] { return new SDragTrackAction; } ),
      true );

static const bool s_reg_arrangermenu =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "arranger-menu" ),
          [] { return new SArrangerMenuAction; } ),
      true );

static const bool s_reg_assertarrangermenu =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "assert-arranger-menu" ),
          [] { return new SAssertArrangerMenuAction; } ),
      true );

static const bool s_reg_queuesamplefile =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "queue-sample-file" ),
          [] { return new SQueueSampleFileAction; } ),
      true );

static const bool s_reg_faderdrag =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "fader-drag" ),
          [] { return new SFaderDragAction; } ),
      true );

static const bool s_reg_faderkey =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "fader-key" ),
          [] { return new SFaderKeyAction; } ),
      true );

static const bool s_reg_asserttrackvolume =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "assert-track-volume" ),
          [] { return new SAssertTrackVolumeAction; } ),
      true );

static const bool s_reg_asserttrackselection =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "assert-track-selection" ),
          [] { return new SAssertTrackSelectionAction; } ),
      true );

// --- assert-track-name -------------------------------------------------

static STrack *trackAt( SProject *project, const QString &pathRoot_,
                        const QString &path )
{
    // The path text may carry its own root qualifier ("Drums:0"); an
    // explicit pathRoot_ is the fallback for the bare spelling.
    const strackpath::QualifiedPath q_ = strackpath::parseQualified( path );
    SObject *root = splacements::rootNamed(
        project, q_.root.isEmpty() ? pathRoot_ : q_.root );
    SObject *lane = splacements::laneAt( root, q_.idx );
    return dynamic_cast<STrack *>( lane );
}

SApplyResult SAssertTrackNameAction::apply( SProject *project )
{
    STrack *track = trackAt( project, pathRoot_, trackPath_ );
    if( !track ) {
        qWarning() << "assert-track-name: no track at" << trackPath_;
        return { false, nullptr };
    }
    const QString actual = track->getSName();

    if( !name_.isEmpty() && actual != name_ ) {
        qWarning() << "assert-track-name FAILED: expected" << name_
                   << "but got" << actual;
        return { false, nullptr };
    }
    if( !prefix_.isEmpty() && !actual.startsWith( prefix_ ) ) {
        qWarning() << "assert-track-name FAILED: expected prefix" << prefix_
                   << "but got" << actual;
        return { false, nullptr };
    }
    if( !suffix_.isEmpty() && !actual.endsWith( suffix_ ) ) {
        qWarning() << "assert-track-name FAILED: expected suffix" << suffix_
                   << "but got" << actual;
        return { false, nullptr };
    }
    if( !differsFrom_.isEmpty() ) {
        STrack *other = trackAt( project, pathRoot_, differsFrom_ );
        if( !other ) {
            qWarning() << "assert-track-name: no track at" << differsFrom_
                       << "(differsFrom)";
            return { false, nullptr };
        }
        if( actual == other->getSName() ) {
            qWarning() << "assert-track-name FAILED:" << trackPath_ << "and"
                       << differsFrom_ << "have the same name" << actual;
            return { false, nullptr };
        }
    }
    return { true, nullptr };
}

void SAssertTrackNameAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", trackPath_ );
    if( !name_.isEmpty() )        elem.setAttribute( "name", name_ );
    if( !prefix_.isEmpty() )      elem.setAttribute( "prefix", prefix_ );
    if( !suffix_.isEmpty() )      elem.setAttribute( "suffix", suffix_ );
    if( !differsFrom_.isEmpty() ) elem.setAttribute( "differsFrom", differsFrom_ );
}

bool SAssertTrackNameAction::readXml( const QDomElement &elem, int /*version*/ )
{
    trackPath_   = elem.attribute( "trackPath", "0" );
    name_        = elem.attribute( "name", "" );
    prefix_      = elem.attribute( "prefix", "" );
    suffix_      = elem.attribute( "suffix", "" );
    differsFrom_ = elem.attribute( "differsFrom", "" );
    return true;
}

static const bool s_reg_asserttrackname =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "assert-track-name" ),
          [] { return new SAssertTrackNameAction; } ),
      true );
