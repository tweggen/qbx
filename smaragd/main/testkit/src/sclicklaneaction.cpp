#include "app/testkit/sclicklaneaction.h"
#include "app/actions/sactionregistry.h"
#include "app/shell/smainwindow.h"
#include <QApplication>
#include <QDebug>
#include <QDomElement>
#include <QStringList>

// The arranger lives under the main window, and testkit may not include
// app/timeline (tools/check_layering.py) — so both verbs reach it through the
// shell, the same route drag-clip-edge / select-track use.
static SMainWindow *mainWindow_()
{
    for( QWidget *w : QApplication::topLevelWidgets() ) {
        if( SMainWindow *win = qobject_cast<SMainWindow *>( w ) ) return win;
    }
    return nullptr;
}

static bool parseModifiers_( const QString &modStr, Qt::KeyboardModifiers &out,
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

// --- click-lane --------------------------------------------------------

SApplyResult SClickLaneAction::apply( SProject * /*project*/ )
{
    SMainWindow *win = mainWindow_();
    if( !win ) {
        qWarning() << "click-lane: no main window";
        return { false, nullptr };
    }
    Qt::KeyboardModifiers mods = Qt::NoModifier;
    if( !parseModifiers_( modifiers_, mods, "click-lane" ) ) {
        return { false, nullptr };
    }
    if( !win->clickLane( trackPath_, time_, mods ) ) {
        qWarning() << "click-lane: no track at" << trackPath_;
        return { false, nullptr };
    }
    // Track/clip selection is view state; a press+release with no movement
    // never arms a move/duplicate/resize gesture, so nothing else here needs
    // an inverse.
    return { true, nullptr };
}

void SClickLaneAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", trackPath_ );
    elem.setAttribute( "time", QString::number( (qint64) time_ ) );
    if( !modifiers_.isEmpty() ) elem.setAttribute( "modifiers", modifiers_ );
}

bool SClickLaneAction::readXml( const QDomElement &elem, int /*version*/ )
{
    trackPath_ = elem.attribute( "trackPath", "0" );
    bool ok = false;
    time_ = (offset_t) elem.attribute( "time", "0" ).toLongLong( &ok );
    if( !ok || time_ < 0 ) {
        qWarning() << "click-lane: invalid time:" << elem.attribute( "time" );
        return false;
    }
    modifiers_ = elem.attribute( "modifiers", "" );
    Qt::KeyboardModifiers ignored;
    return parseModifiers_( modifiers_, ignored, "click-lane" );
}

// --- double-click-lane -----------------------------------------------------

SApplyResult SDoubleClickLaneAction::apply( SProject * /*project*/ )
{
    SMainWindow *win = mainWindow_();
    if( !win ) {
        qWarning() << "double-click-lane: no main window";
        return { false, nullptr };
    }
    Qt::KeyboardModifiers mods = Qt::NoModifier;
    if( !parseModifiers_( modifiers_, mods, "double-click-lane" ) ) {
        return { false, nullptr };
    }
    if( !win->doubleClickLane( trackPath_, time_, mods ) ) {
        qWarning() << "double-click-lane: no track at" << trackPath_;
        return { false, nullptr };
    }
    // Whatever the real handler did (open/front a tab, show take lanes,
    // toggle a fold) carries its own undo story where it has one; a fold
    // toggle is view state, same as click-lane's selection.
    return { true, nullptr };
}

void SDoubleClickLaneAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", trackPath_ );
    elem.setAttribute( "time", QString::number( (qint64) time_ ) );
    if( !modifiers_.isEmpty() ) elem.setAttribute( "modifiers", modifiers_ );
}

bool SDoubleClickLaneAction::readXml( const QDomElement &elem, int /*version*/ )
{
    trackPath_ = elem.attribute( "trackPath", "0" );
    bool ok = false;
    time_ = (offset_t) elem.attribute( "time", "0" ).toLongLong( &ok );
    if( !ok || time_ < 0 ) {
        qWarning() << "double-click-lane: invalid time:" << elem.attribute( "time" );
        return false;
    }
    modifiers_ = elem.attribute( "modifiers", "" );
    Qt::KeyboardModifiers ignored;
    return parseModifiers_( modifiers_, ignored, "double-click-lane" );
}

static const bool s_reg_doubleclicklane =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "double-click-lane" ),
          [] { return new SDoubleClickLaneAction; } ),
      true );

// --- band-select (QBX-229) ---------------------------------------------------

SApplyResult SBandSelectAction::apply( SProject * /*project*/ )
{
    SMainWindow *win = mainWindow_();
    if( !win ) {
        qWarning() << "band-select: no main window";
        return { false, nullptr };
    }
    Qt::KeyboardModifiers mods = Qt::NoModifier;
    if( !parseModifiers_( modifiers_, mods, "band-select" ) ) {
        return { false, nullptr };
    }
    if( !win->bandSelect( fromTrack_, fromTakeRow_, fromTime_,
                          toTrack_, toTakeRow_, toTime_, mods ) ) {
        qWarning() << "band-select: no band from" << fromTrack_ << fromTime_
                   << "to" << toTrack_ << toTime_
                   << "(no such lane, or the press landed on something that"
                      " is not empty space)";
        return { false, nullptr };
    }
    // The band submitted its own set-selection, which carries the inverse.
    return { true, nullptr };
}

void SBandSelectAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "fromTrack", fromTrack_ );
    if( fromTakeRow_ >= 0 ) elem.setAttribute( "fromTakeRow", fromTakeRow_ );
    elem.setAttribute( "fromTime", QString::number( (qint64) fromTime_ ) );
    elem.setAttribute( "toTrack", toTrack_ );
    if( toTakeRow_ >= 0 ) elem.setAttribute( "toTakeRow", toTakeRow_ );
    elem.setAttribute( "toTime", QString::number( (qint64) toTime_ ) );
    if( !modifiers_.isEmpty() ) elem.setAttribute( "modifiers", modifiers_ );
}

bool SBandSelectAction::readXml( const QDomElement &elem, int /*version*/ )
{
    fromTrack_ = elem.attribute( "fromTrack", "0" );
    toTrack_   = elem.attribute( "toTrack", "0" );
    bool ok1 = false, ok2 = false, ok3 = false, ok4 = false;
    fromTakeRow_ = elem.attribute( "fromTakeRow", "-1" ).toInt( &ok1 );
    toTakeRow_   = elem.attribute( "toTakeRow", "-1" ).toInt( &ok2 );
    fromTime_ = (offset_t) elem.attribute( "fromTime", "0" ).toLongLong( &ok3 );
    toTime_   = (offset_t) elem.attribute( "toTime", "0" ).toLongLong( &ok4 );
    if( !ok1 || !ok2 || !ok3 || !ok4 || fromTime_ < 0 || toTime_ < 0 ) {
        qWarning() << "band-select: invalid take row or time";
        return false;
    }
    modifiers_ = elem.attribute( "modifiers", "" );
    Qt::KeyboardModifiers ignored;
    return parseModifiers_( modifiers_, ignored, "band-select" );
}

static const bool s_reg_bandselect =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "band-select" ),
          [] { return new SBandSelectAction; } ),
      true );

// --- split-selection -----------------------------------------------------

SApplyResult SSplitSelectionAction::apply( SProject * /*project*/ )
{
    SMainWindow *win = mainWindow_();
    if( !win ) {
        qWarning() << "split-selection: no main window";
        return { false, nullptr };
    }
    if( !win->splitSelectionGesture() ) {
        qWarning() << "split-selection: no arranger";
        return { false, nullptr };
    }
    // ctSplitSample() submits its own SCompositeAction of SSplitClipAction
    // children (or nothing at all, when no selected clip qualified); undoing
    // THAT reverses the gesture.
    return { true, nullptr };
}

void SSplitSelectionAction::writeXml( QDomElement & /*elem*/ ) const
{
}

bool SSplitSelectionAction::readXml( const QDomElement & /*elem*/, int /*version*/ )
{
    return true;
}

// --- cleanup-takes-gesture (plan 53 §6.3, QBX-195) -----------------------

SApplyResult SCleanupTakesGestureAction::apply( SProject * /*project*/ )
{
    SMainWindow *win = mainWindow_();
    if( !win ) {
        qWarning() << "cleanup-takes-gesture: no main window";
        return { false, nullptr };
    }
    const bool tracks = ( scope_ == QLatin1String( "tracks" ) );
    const bool scripted = ( answer_ != QLatin1String( "ask" ) );
    const int removed = win->cleanupTakesGesture( tracks, scripted,
                                                  includeOriginals_, files_ );
    if( expectRemoved_ >= 0 && removed != expectRemoved_ ) {
        qWarning() << "cleanup-takes-gesture FAILED: removed" << removed
                   << "take(s), expected" << expectRemoved_
                   << "- scope" << scope_ << "answer" << answer_;
        return { false, nullptr };
    }
    qDebug() << "cleanup-takes-gesture: scope" << scope_ << "answer" << answer_
             << "removed" << removed;
    // The gesture submits its own `cleanup-takes`, whose undo reverses the
    // sweep; there is nothing for this verb to invert.
    return { true, nullptr };
}

void SCleanupTakesGestureAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "scope", scope_ );
    elem.setAttribute( "answer", answer_ );
    if( includeOriginals_ ) elem.setAttribute( "includeOriginals", "1" );
    if( files_ )            elem.setAttribute( "files", "1" );
    if( expectRemoved_ >= 0 )
        elem.setAttribute( "expectRemoved", expectRemoved_ );
}

bool SCleanupTakesGestureAction::readXml( const QDomElement &elem, int )
{
    scope_  = elem.attribute( "scope", "selection" );
    answer_ = elem.attribute( "answer", "yes" );
    includeOriginals_ =
        elem.attribute( "includeOriginals", "0" ) != QLatin1String( "0" );
    files_ = elem.attribute( "files", "0" ) != QLatin1String( "0" );
    expectRemoved_ = elem.attribute( "expectRemoved", "-1" ).toInt();
    return true;
}

static const bool s_reg_cleanup_takes_gesture =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "cleanup-takes-gesture" ),
          [] { return new SCleanupTakesGestureAction; } ),
      true );

// --- isolate-take-gesture (plan 53 §4.3, QBX-186) ------------------------

SApplyResult SIsolateTakeGestureAction::apply( SProject * /*project*/ )
{
    SMainWindow *win = mainWindow_();
    if( !win ) {
        qWarning() << "isolate-take-gesture: no main window";
        return { false, nullptr };
    }
    const bool went = win->isolateTakeGesture( clip_, take_ );
    if( went == expectRefused_ ) {
        qWarning() << "isolate-take-gesture FAILED: clip" << clip_ << "take"
                   << take_ << ( went ? "was isolated" : "was REFUSED" )
                   << "- expected" << ( expectRefused_ ? "a refusal"
                                                       : "an isolate" );
        return { false, nullptr };
    }
    qDebug() << "isolate-take-gesture: clip" << clip_ << "take" << take_
             << ( went ? "isolated" : "refused, as expected" );
    // The gesture submits its own `select-take`, whose undo restores the comp
    // map; there is nothing for this verb to invert.
    return { true, nullptr };
}

void SIsolateTakeGestureAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "clip", clip_ );
    elem.setAttribute( "take", take_ );
    if( expectRefused_ ) elem.setAttribute( "expectRefused", "1" );
}

bool SIsolateTakeGestureAction::readXml( const QDomElement &elem, int )
{
    clip_ = elem.attribute( "clip" );
    take_ = elem.attribute( "take", "-1" ).toInt();
    expectRefused_ =
        elem.attribute( "expectRefused", "0" ) != QLatin1String( "0" );
    return true;
}

static const bool s_reg_isolate_take_gesture =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "isolate-take-gesture" ),
          [] { return new SIsolateTakeGestureAction; } ),
      true );

// --- wheel-scroll (AC-g1) ------------------------------------------------

SApplyResult SWheelScrollAction::apply( SProject * /*project*/ )
{
    SMainWindow *win = mainWindow_();
    if( !win ) {
        qWarning() << "wheel-scroll: no main window";
        return { false, nullptr };
    }
    Qt::KeyboardModifiers mods = Qt::NoModifier;
    if( !parseModifiers_( modifiers_, mods, "wheel-scroll" ) ) {
        return { false, nullptr };
    }
    if( !win->wheelScrollArranger( deltaY_, mods ) ) {
        qWarning() << "wheel-scroll: no arranger, or deltaY=0";
        return { false, nullptr };
    }
    return { true, nullptr };   // view state; nothing to undo
}

void SWheelScrollAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "deltaY", deltaY_ );
    if( !modifiers_.isEmpty() ) elem.setAttribute( "modifiers", modifiers_ );
}

bool SWheelScrollAction::readXml( const QDomElement &elem, int /*version*/ )
{
    deltaY_ = elem.attribute( "deltaY", "600" ).toInt();
    modifiers_ = elem.attribute( "modifiers", "" );
    Qt::KeyboardModifiers ignored;
    return parseModifiers_( modifiers_, ignored, "wheel-scroll" );
}

// --- select-all (AC-a3) --------------------------------------------------

SApplyResult SSelectAllAction::apply( SProject * /*project*/ )
{
    SMainWindow *win = mainWindow_();
    if( !win ) {
        qWarning() << "select-all: no main window";
        return { false, nullptr };
    }
    win->sendSelectAllShortcut();
    return { true, nullptr };
}

void SSelectAllAction::writeXml( QDomElement & /*elem*/ ) const
{
}

bool SSelectAllAction::readXml( const QDomElement & /*elem*/, int /*version*/ )
{
    return true;
}

static const bool s_reg_clicklane =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "click-lane" ),
          [] { return new SClickLaneAction; } ),
      true );

static const bool s_reg_splitselection =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "split-selection" ),
          [] { return new SSplitSelectionAction; } ),
      true );

static const bool s_reg_wheelscroll =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "wheel-scroll" ),
          [] { return new SWheelScrollAction; } ),
      true );

static const bool s_reg_selectall =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "select-all" ),
          [] { return new SSelectAllAction; } ),
      true );

// --- press-arranger-key (QBX-324) -----------------------------------------

static bool knownArrangerKey_( const QString &k )
{
    return k == QLatin1String( "ctrl+return" )
        || k == QLatin1String( "ctrl+enter" );
}

SApplyResult SPressArrangerKeyAction::apply( SProject * /*project*/ )
{
    SMainWindow *win = mainWindow_();
    if( !win ) {
        qWarning() << "press-arranger-key: no main window";
        return { false, nullptr };
    }
    QString taken;
    if( !win->pressArrangerKey( key_, &taken ) ) {
        qWarning() << "press-arranger-key: no arranger, or unknown key" << key_;
        return { false, nullptr };
    }
    QString takenPlain = taken;
    takenPlain.remove( QLatin1Char( '&' ) );
    if( !takenBy_.isEmpty() && takenPlain != takenBy_ ) {
        qWarning().noquote() << "press-arranger-key:" << key_
            << "expected to be taken by" << takenBy_ << "but"
            << ( taken.isEmpty() ? QStringLiteral( "no shortcut took it" )
                                 : QStringLiteral( "it was taken by " ) + takenPlain );
        return { false, nullptr };
    }
    return { true, nullptr };   // what the key triggered carries its own undo
}

void SPressArrangerKeyAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "key", key_ );
    if( !takenBy_.isEmpty() ) elem.setAttribute( "takenBy", takenBy_ );
}

bool SPressArrangerKeyAction::readXml( const QDomElement &elem, int /*version*/ )
{
    key_ = elem.attribute( "key", QStringLiteral( "ctrl+return" ) );
    takenBy_ = elem.attribute( "takenBy" );
    if( !knownArrangerKey_( key_ ) ) {
        qWarning() << "press-arranger-key: key must be ctrl+return or"
                      " ctrl+enter, got" << key_;
        return false;
    }
    return true;
}

static const bool s_reg_pressarrangerkey =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "press-arranger-key" ),
          [] { return new SPressArrangerKeyAction; } ),
      true );

// --- deselect-all (issue f) ------------------------------------------------

SApplyResult SDeselectAllAction::apply( SProject * /*project*/ )
{
    SMainWindow *win = mainWindow_();
    if( !win ) {
        qWarning() << "deselect-all: no main window";
        return { false, nullptr };
    }
    win->sendDeselectAllShortcut();
    return { true, nullptr };
}

void SDeselectAllAction::writeXml( QDomElement & /*elem*/ ) const
{
}

bool SDeselectAllAction::readXml( const QDomElement & /*elem*/, int /*version*/ )
{
    return true;
}

static const bool s_reg_deselectall =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "deselect-all" ),
          [] { return new SDeselectAllAction; } ),
      true );

// --- nudge-clip-pitch (QBX-243) --------------------------------------------

SApplyResult SNudgeClipPitchAction::apply( SProject * /*project*/ )
{
    SMainWindow *win = mainWindow_();
    if( !win ) {
        qWarning() << "nudge-clip-pitch: no main window";
        return { false, nullptr };
    }
    if( !win->nudgeClipPitchGesture( cents_ ) ) {
        qWarning() << "nudge-clip-pitch: no arranger, or no transpose key for"
                   << cents_ << "cents";
        return { false, nullptr };
    }
    // The gesture submits its own composite of `set-pitch` (or nothing, when no
    // target resolved); undoing THAT reverses it.
    return { true, nullptr };
}

void SNudgeClipPitchAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "cents", cents_ );
}

bool SNudgeClipPitchAction::readXml( const QDomElement &elem, int /*version*/ )
{
    bool ok = false;
    cents_ = elem.attribute( "cents", "100" ).toInt( &ok );
    return ok;
}

static const bool s_reg_nudge_clip_pitch =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "nudge-clip-pitch" ),
          [] { return new SNudgeClipPitchAction; } ),
      true );

// --- assert-clip-properties (QBX-243) --------------------------------------

SApplyResult SAssertClipPropertiesAction::apply( SProject * /*project*/ )
{
    SMainWindow *win = mainWindow_();
    if( !win ) {
        qWarning() << "assert-clip-properties: no main window";
        return { false, nullptr };
    }
    const QString desc = win->describeClipProperties();
    if( desc.isEmpty() ) {
        qWarning() << "assert-clip-properties: no clip properties panel";
        return { false, nullptr };
    }
    if( !contains_.isEmpty() && !desc.contains( contains_ ) ) {
        qWarning().noquote() << "assert-clip-properties FAILED: expected"
                             << contains_ << "in" << desc;
        return { false, nullptr };
    }
    if( !absent_.isEmpty() && desc.contains( absent_ ) ) {
        qWarning().noquote() << "assert-clip-properties FAILED: did not expect"
                             << absent_ << "in" << desc;
        return { false, nullptr };
    }
    qDebug().noquote() << "assert-clip-properties: OK -" << desc;
    return { true, nullptr };
}

void SAssertClipPropertiesAction::writeXml( QDomElement &elem ) const
{
    if( !contains_.isEmpty() ) elem.setAttribute( "contains", contains_ );
    if( !absent_.isEmpty() )   elem.setAttribute( "absent", absent_ );
}

bool SAssertClipPropertiesAction::readXml( const QDomElement &elem, int /*version*/ )
{
    contains_ = elem.attribute( "contains" );
    absent_   = elem.attribute( "absent" );
    return true;
}

static const bool s_reg_assert_clip_properties =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "assert-clip-properties" ),
          [] { return new SAssertClipPropertiesAction; } ),
      true );
