#include "app/testkit/seventuitestactions.h"

#include <QApplication>
#include <QDebug>
#include <QDir>
#include <QDomElement>
#include <QMap>
#include <QPair>
#include <QThread>

#include <cmath>
#include <utility>

#include "app/actions/sactionregistry.h"
#include "app/shell/sapplication.h"
#include "app/shell/skeyaudition.h"
#include "app/shell/smainwindow.h"
#include "app/testkit/smidiintestactions.h"
#include "tw/devices/midi_out_scheduler.h"

namespace {

// The docks live under the main window, and testkit may not include
// app/eventui — so reach them through the shell, the same route drag-clip-edge
// and assert-meter take (testkit CONTRACT inv. 5).
SMainWindow *mainWindow()
{
    for( QWidget *w : QApplication::topLevelWidgets() )
        if( SMainWindow *win = qobject_cast<SMainWindow *>( w ) ) return win;
    return nullptr;
}

// Same spelling as drag-clip-edge's own `modifiers` attribute
// (sdragclipedgeaction.cpp) — each testkit file keeps its own copy of this
// rather than sharing one, matching the existing convention (click-lane,
// select-track each have their own too).
bool parseModifiers( const QString &modStr, Qt::KeyboardModifiers &out )
{
    out = Qt::NoModifier;
    const QString s = modStr.trimmed();
    if( s.isEmpty() ) return true;
    const QStringList parts = s.split( '+', Qt::SkipEmptyParts );
    for( const QString &raw : parts ) {
        const QString m = raw.trimmed().toLower();
        if( m == "ctrl" )       out |= Qt::ControlModifier;
        else if( m == "alt" )   out |= Qt::AltModifier;
        else if( m == "shift" ) out |= Qt::ShiftModifier;
        else {
            qWarning() << "drag-note: unknown modifier:" << raw;
            return false;
        }
    }
    return true;
}

}  // namespace

// ------------------------------------------------------------- virtual-key

SApplyResult SVirtualKeyAction::apply( SProject * )
{
    SMainWindow *win = mainWindow();
    if( !win ) {
        qWarning() << "virtual-key: no main window";
        return { false, nullptr };
    }

    // --- PLAY the port (proposal 21 L2) -----------------------------------
    if( release_ ) {
        if( !win->virtualKeyRelease( key_ ) ) {
            qWarning() << "virtual-key: release failed for key" << key_;
            return { false, nullptr };
        }
        return { true, nullptr };
    }
    if( hold_ ) {
        if( !win->virtualKeyHold( key_, velocity_ ) ) {
            qWarning() << "virtual-key: hold failed for key" << key_;
            return { false, nullptr };
        }
        if( durationMs_ > 0 ) {
            // Paced on the ONE steady clock, pumping: a bare sleep would stop
            // the locator, the meters and the pumps the case is measuring.
            const qint64 due = audio::MidiOutScheduler::hostNowNs()
                               + (qint64) durationMs_ * 1000000LL;
            while( audio::MidiOutScheduler::hostNowNs() < due ) {
                QCoreApplication::processEvents();
                QThread::msleep( 1 );
            }
            win->virtualKeyRelease( key_ );
        }
        return { true, nullptr };
    }

    if( !win->virtualKey( key_, velocity_, durationTicks_ ) ) {
        qWarning() << "virtual-key: no event clip to write into (key" << key_
                   << ")";
        return { false, nullptr };
    }
    // The keyboard submits its own add-note; undoing THAT is what reverses this
    // gesture, exactly as for drag-clip-edge.
    return { true, nullptr };
}

void SVirtualKeyAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "key", key_ );
    elem.setAttribute( "velocity", QString::number( velocity_ ) );
    elem.setAttribute( "durationTicks", QString::number( durationTicks_ ) );
    if( hold_ )    elem.setAttribute( "hold", "1" );
    if( release_ ) elem.setAttribute( "release", "1" );
    if( durationMs_ > 0 ) elem.setAttribute( "durationMs", durationMs_ );
}

bool SVirtualKeyAction::readXml( const QDomElement &elem, int )
{
    key_ = elem.attribute( "key", "60" ).toInt();
    velocity_ = elem.attribute( "velocity", "100" ).toDouble();
    durationTicks_ = elem.attribute( "durationTicks", "960" ).toLongLong();
    hold_    = elem.attribute( "hold", "0" ).toInt() != 0;
    release_ = elem.attribute( "release", "0" ).toInt() != 0;
    durationMs_ = elem.attribute( "durationMs", "0" ).toInt();
    // key=-1 means "every held key" and is legal for RELEASE only.
    if( release_ && key_ == -1 ) return true;
    if( key_ < 0 || key_ > 127 ) {
        qWarning() << "virtual-key: key out of range:" << key_;
        return false;
    }
    return true;
}

// ---------------------------------------------------------------- drag-note

QStringList SDragNoteAction::knownAttributes() const
{
    return { QStringLiteral( "clip" ),    QStringLiteral( "tick" ),
             QStringLiteral( "key" ),     QStringLiteral( "channel" ),
             QStringLiteral( "toTick" ),  QStringLiteral( "toKey" ),
             QStringLiteral( "edge" ),    QStringLiteral( "lane" ),
             QStringLiteral( "toValue" ), QStringLiteral( "modifiers" ),
             QStringLiteral( "phase" ) };
}

QStringList SEventEditorKeyAction::knownAttributes() const
{
    return { "clip", "key", "repeat" };
}

SApplyResult SEventEditorKeyAction::apply( SProject * )
{
    SMainWindow *win = mainWindow();
    if( !win ) {
        qWarning() << "event-editor-key: no main window";
        return { false, nullptr };
    }
    if( !win->eventEditorKey( clip_, key_, repeats_ ) ) {
        qWarning() << "event-editor-key: the view refused" << key_
                   << "on clip" << clip_;
        return { false, nullptr };
    }
    // NOT undoable ITSELF: what it drives may submit an action of its own (a
    // nudge or a delete submits `set-notes`), and that is what lands on the
    // undo stack -- the same shape drag-note has.
    return { true, nullptr };
}

void SEventEditorKeyAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "clip", clip_ );
    elem.setAttribute( "key", key_ );
    elem.setAttribute( "repeat", QString::number( repeats_ ) );
}

bool SEventEditorKeyAction::readXml( const QDomElement &elem, int )
{
    clip_    = elem.attribute( "clip" );
    key_     = elem.attribute( "key" );
    repeats_ = elem.attribute( "repeat", "0" ).toInt();

    static const QStringList kKeys = {
        QStringLiteral( "left" ),   QStringLiteral( "right" ),
        QStringLiteral( "up" ),     QStringLiteral( "down" ),
        QStringLiteral( "delete" ), QStringLiteral( "backspace" ),
        QStringLiteral( "select-all" )
    };
    if( !kKeys.contains( key_ ) ) {
        qWarning() << "event-editor-key: unknown key:" << key_
                   << "- expected one of" << kKeys.join( QLatin1Char( ',' ) );
        return false;
    }
    if( repeats_ < 0 ) {
        qWarning() << "event-editor-key: repeat must not be negative";
        return false;
    }
    return true;
}

// ------------------------------------------------ event-editor-double-click

QStringList SEventEditorDoubleClickAction::knownAttributes() const
{
    return { "clip", "tick", "key" };
}

SApplyResult SEventEditorDoubleClickAction::apply( SProject * )
{
    SMainWindow *win = mainWindow();
    if( !win ) {
        qWarning() << "event-editor-double-click: no main window";
        return { false, nullptr };
    }
    if( !win->eventEditorDoubleClick( clip_, tick_, key_ ) ) {
        qWarning() << "event-editor-double-click: no grid spot at tick"
                   << tick_ << "key" << key_ << "in clip" << clip_;
        return { false, nullptr };
    }
    // Not undoable itself: the add-note the gesture submits is.
    return { true, nullptr };
}

void SEventEditorDoubleClickAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "clip", clip_ );
    elem.setAttribute( "tick", QString::number( tick_ ) );
    elem.setAttribute( "key", key_ );
}

bool SEventEditorDoubleClickAction::readXml( const QDomElement &elem, int )
{
    clip_ = elem.attribute( "clip" );
    tick_ = elem.attribute( "tick", "0" ).toLongLong();
    key_  = elem.attribute( "key", "60" ).toInt();
    if( key_ < 0 || key_ > 127 ) {
        qWarning() << "event-editor-double-click: key out of range:" << key_;
        return false;
    }
    return true;
}

// ------------------------------------------------- scroll-event-editor-time

QStringList SScrollEventEditorTimeAction::knownAttributes() const
{
    return { "clip", "to" };
}

SApplyResult SScrollEventEditorTimeAction::apply( SProject * )
{
    SMainWindow *win = mainWindow();
    if( !win ) {
        qWarning() << "scroll-event-editor-time: no main window";
        return { false, nullptr };
    }
    if( !win->scrollEventEditorTime( clip_, to_ ) ) {
        qWarning() << "scroll-event-editor-time: nothing to scroll for clip"
                   << clip_ << "to" << to_;
        return { false, nullptr };
    }
    return { true, nullptr };   // view state only; nothing to undo
}

void SScrollEventEditorTimeAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "clip", clip_ );
    elem.setAttribute( "to", to_ );
}

bool SScrollEventEditorTimeAction::readXml( const QDomElement &elem, int )
{
    clip_ = elem.attribute( "clip" );
    to_   = elem.attribute( "to", "start" );
    bool isNumber = false;
    to_.toInt( &isNumber );
    if( !isNumber && to_ != QLatin1String( "start" )
        && to_ != QLatin1String( "end" ) ) {
        qWarning() << "scroll-event-editor-time: to must be start, end or a"
                   << "pixel value, got" << to_;
        return false;
    }
    return true;
}

// ------------------------------------------------------------------ draw-cc

SApplyResult SDrawCcAction::apply( SProject * )
{
    SMainWindow *win = mainWindow();
    if( !win ) {
        qWarning() << "draw-cc: no main window";
        return { false, nullptr };
    }
    if( !win->drawCc( clip_, controller_, tick_, value_ ) ) {
        qWarning() << "draw-cc: no CC" << controller_ << "lane to draw in"
                   << "(no clip, a controller the combo does not offer, or"
                   << "the press missed the lane) in clip" << clip_;
        return { false, nullptr };
    }
    // Not undoable itself: the set-events the release commits is.
    return { true, nullptr };
}

void SDrawCcAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "clip", clip_ );
    elem.setAttribute( "controller", controller_ );
    elem.setAttribute( "tick", QString::number( tick_ ) );
    elem.setAttribute( "value", QString::number( value_ ) );
}

bool SDrawCcAction::readXml( const QDomElement &elem, int )
{
    clip_       = elem.attribute( "clip" );
    controller_ = elem.attribute( "controller", "1" ).toInt();
    tick_       = elem.attribute( "tick", "0" ).toLongLong();
    value_      = elem.attribute( "value", "0" ).toDouble();
    if( controller_ < 0 || controller_ > 127 || tick_ < 0 ) {
        qWarning() << "draw-cc: controller must be 0-127 and tick >= 0";
        return false;
    }
    return true;
}

// ------------------------------------------------------ drag-note-past-edge

QStringList SDragNotePastEdgeAction::knownAttributes() const
{
    return { "clip", "tick", "key", "edge", "steps" };
}

SApplyResult SDragNotePastEdgeAction::apply( SProject * )
{
    SMainWindow *win = mainWindow();
    if( !win ) {
        qWarning() << "drag-note-past-edge: no main window";
        return { false, nullptr };
    }
    if( !win->dragNotePastEdge( clip_, tick_, key_, edge_, steps_ ) ) {
        qWarning() << "drag-note-past-edge: the gesture at tick" << tick_
                   << "key" << key_ << "did not arm auto-scroll past the"
                   << edge_ << "edge (press off screen, or no clip)";
        return { false, nullptr };
    }
    // Not undoable itself: the set-notes a move releases into is.
    return { true, nullptr };
}

void SDragNotePastEdgeAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "clip", clip_ );
    elem.setAttribute( "tick", QString::number( tick_ ) );
    elem.setAttribute( "key", key_ );
    elem.setAttribute( "edge", edge_ );
    elem.setAttribute( "steps", steps_ );
}

bool SDragNotePastEdgeAction::readXml( const QDomElement &elem, int )
{
    clip_  = elem.attribute( "clip" );
    tick_  = elem.attribute( "tick", "0" ).toLongLong();
    key_   = elem.attribute( "key", "60" ).toInt();
    edge_  = elem.attribute( "edge", "right" );
    steps_ = elem.attribute( "steps", "10" ).toInt();
    static const QStringList kEdges = { "right", "left", "top", "bottom" };
    if( !kEdges.contains( edge_ ) ) {
        qWarning() << "drag-note-past-edge: unknown edge:" << edge_
                   << "- expected one of" << kEdges.join( QLatin1Char( ',' ) );
        return false;
    }
    if( key_ < 0 || key_ > 127 || steps_ < 0 ) {
        qWarning() << "drag-note-past-edge: key must be 0-127 and steps >= 0";
        return false;
    }
    return true;
}

SApplyResult SDragNoteAction::apply( SProject * )
{
    SMainWindow *win = mainWindow();
    if( !win ) {
        qWarning() << "drag-note: no main window";
        return { false, nullptr };
    }
    Qt::KeyboardModifiers mods = Qt::NoModifier;
    if( !parseModifiers( modifiers_, mods ) ) {
        return { false, nullptr };
    }
    if( !win->dragNote( clip_, tick_, key_, channel_, toTick_, toKey_, edge_,
                        lane_, toValue_, mods, phase_ ) ) {
        if( phase_ == QLatin1String( "release" ) ) {
            qWarning() << "drag-note: phase=release, but no drag is held";
            return { false, nullptr };
        }
        qWarning() << "drag-note: no note at tick" << tick_ << "key" << key_
                   << "in clip" << clip_;
        return { false, nullptr };
    }
    return { true, nullptr };
}

void SDragNoteAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "clip", clip_ );
    elem.setAttribute( "tick", QString::number( tick_ ) );
    elem.setAttribute( "key", key_ );
    elem.setAttribute( "channel", channel_ );
    elem.setAttribute( "toTick", QString::number( toTick_ ) );
    elem.setAttribute( "toKey", toKey_ );
    elem.setAttribute( "edge", edge_ );
    elem.setAttribute( "lane", lane_ );
    elem.setAttribute( "toValue", QString::number( toValue_ ) );
    if( !modifiers_.isEmpty() ) elem.setAttribute( "modifiers", modifiers_ );
    if( !phase_.isEmpty() ) elem.setAttribute( "phase", phase_ );
}

bool SDragNoteAction::readXml( const QDomElement &elem, int )
{
    clip_    = elem.attribute( "clip" );
    tick_    = elem.attribute( "tick", "0" ).toLongLong();
    key_     = elem.attribute( "key", "60" ).toInt();
    channel_ = elem.attribute( "channel", "-1" ).toInt();
    toTick_  = elem.attribute( "toTick", "0" ).toLongLong();
    toKey_   = elem.attribute( "toKey", "-1" ).toInt();
    edge_    = elem.attribute( "edge" );
    lane_    = elem.attribute( "lane", "notes" );
    toValue_ = elem.attribute( "toValue", "-1" ).toDouble();
    modifiers_ = elem.attribute( "modifiers", "" );
    phase_     = elem.attribute( "phase", "" );

    if( !phase_.isEmpty() && phase_ != QLatin1String( "press-move" )
        && phase_ != QLatin1String( "release" ) ) {
        qWarning() << "drag-note: unknown phase:" << phase_
                   << "- expected press-move or release";
        return false;
    }
    if( !edge_.isEmpty() && edge_ != QLatin1String( "end" ) ) {
        qWarning() << "drag-note: unknown edge:" << edge_;
        return false;
    }
    if( lane_ != QLatin1String( "notes" )
        && lane_ != QLatin1String( "velocity" ) ) {
        qWarning() << "drag-note: unknown lane:" << lane_;
        return false;
    }
    if( lane_ == QLatin1String( "velocity" ) && toValue_ < 0.0 ) {
        qWarning() << "drag-note: lane=velocity needs toValue";
        return false;
    }
    if( lane_ == QLatin1String( "notes" ) && edge_.isEmpty() && toKey_ < 0 ) {
        // A move needs a destination key; a resize does not.
        toKey_ = key_;
    }
    Qt::KeyboardModifiers ignored;
    return parseModifiers( modifiers_, ignored );
}

// ---------------------------------------------------- scroll-event-editor-keys

SApplyResult SScrollEventEditorKeysAction::apply( SProject * )
{
    SMainWindow *win = mainWindow();
    if( !win ) {
        qWarning() << "scroll-event-editor-keys: no main window";
        return { false, nullptr };
    }
    const int result = win->scrollEventEditorKeys( clip_, topKey_ );
    if( result < 0 ) {
        qWarning() << "scroll-event-editor-keys: no piano roll bound"
                      " (clip" << clip_ << ")";
        return { false, nullptr };
    }
    return { true, nullptr };   // a scroll position is view state, not undoable
}

void SScrollEventEditorKeysAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "clip", clip_ );
    elem.setAttribute( "topKey", topKey_ );
}

bool SScrollEventEditorKeysAction::readXml( const QDomElement &elem, int )
{
    clip_   = elem.attribute( "clip" );
    topKey_ = elem.attribute( "topKey", "0" ).toInt();
    return true;
}

// ------------------------------------------------------- assert-event-editor

QStringList SAssertEventEditorAction::knownAttributes() const
{
    return { QStringLiteral( "clip" ),     QStringLiteral( "kind" ),
             QStringLiteral( "contains" ), QStringLiteral( "absent" ),
             QStringLiteral( "grabPng" ),  QStringLiteral( "grabWidth" ),
             QStringLiteral( "grabHeight" ), QStringLiteral( "rebind" ) };
}

SApplyResult SAssertEventEditorAction::apply( SProject * )
{
    SMainWindow *win = mainWindow();
    if( !win ) {
        qWarning() << "assert-event-editor: no main window";
        return { false, nullptr };
    }

    if( !rebind_ && !clip_.isEmpty() ) {
        qWarning() << "assert-event-editor: rebind=\"0\" describes what is"
                      " bound already, so it cannot also name a clip";
        return { false, nullptr };
    }
    const QString desc = win->describeEventEditor( clip_, kind_, rebind_ );
    if( desc.isEmpty() ) {
        qWarning() << "assert-event-editor FAILED: the dock described nothing"
                   << "(kind" << kind_ << ")";
        return { false, nullptr };
    }
    if( !contains_.isEmpty() && !desc.contains( contains_ ) ) {
        qWarning() << "assert-event-editor FAILED: editor reports" << desc
                   << "which lacks" << contains_;
        return { false, nullptr };
    }
    if( !absent_.isEmpty() && desc.contains( absent_ ) ) {
        qWarning() << "assert-event-editor FAILED: editor reports" << desc
                   << "which unexpectedly contains" << absent_;
        return { false, nullptr };
    }

    if( !grabPng_.isEmpty() ) {
        if( grabPng_.contains( '/' ) || grabPng_.contains( '\\' )
            || grabPng_.contains( ".." ) ) {
            qWarning() << "assert-event-editor: grabPng contains path"
                          " separators:" << grabPng_;
            return { false, nullptr };
        }
        SApplication &app = SApplication::app();
        if( app.testOutputDir().isEmpty() || !app.ensureOutputDirExists() ) {
            qWarning() << "assert-event-editor FAILED: no usable test output"
                          " directory";
            return { false, nullptr };
        }
        const QString out = QDir( app.testOutputDir() ).filePath( grabPng_ );
        if( !win->grabEventEditor( out, grabWidth_, grabHeight_ ) ) {
            qWarning() << "assert-event-editor FAILED: could not paint the"
                          " editor into" << out;
            return { false, nullptr };
        }
    }
    return { true, nullptr };   // an assertion has nothing to undo
}

void SAssertEventEditorAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "clip", clip_ );
    elem.setAttribute( "kind", kind_ );
    elem.setAttribute( "contains", contains_ );
    elem.setAttribute( "absent", absent_ );
    elem.setAttribute( "grabPng", grabPng_ );
    elem.setAttribute( "grabWidth", grabWidth_ );
    elem.setAttribute( "grabHeight", grabHeight_ );
    if( !rebind_ ) elem.setAttribute( "rebind", "0" );
}

bool SAssertEventEditorAction::readXml( const QDomElement &elem, int )
{
    clip_       = elem.attribute( "clip" );
    kind_       = elem.attribute( "kind", "pianoroll" );
    contains_   = elem.attribute( "contains" );
    absent_     = elem.attribute( "absent" );
    grabPng_    = elem.attribute( "grabPng" );
    grabWidth_  = elem.attribute( "grabWidth", "720" ).toInt();
    grabHeight_ = elem.attribute( "grabHeight", "360" ).toInt();
    rebind_     = elem.attribute( "rebind", "1" ) != QLatin1String( "0" );
    return true;
}

// ------------------------------------------------- assert-piano-roll-playhead

QStringList SAssertPianoRollPlayheadAction::knownAttributes() const
{
    return { QStringLiteral( "clip" ),     QStringLiteral( "contains" ),
             QStringLiteral( "absent" ),   QStringLiteral( "minFrame" ),
             QStringLiteral( "maxFrame" ), QStringLiteral( "minMoves" ) };
}

namespace {

// One `name=<integer>|` field of a describe string; false when absent.
bool intField( const QString &desc, const QString &name, qint64 &out )
{
    const QString key = name + QLatin1Char( '=' );
    int at = -1;
    if( desc.startsWith( key ) ) at = 0;
    else {
        const int i = desc.indexOf( QLatin1Char( '|' ) + key );
        if( i >= 0 ) at = i + 1;
    }
    if( at < 0 ) return false;
    const int from = at + key.size();
    const int to = desc.indexOf( QLatin1Char( '|' ), from );
    bool ok = false;
    out = desc.mid( from, to < 0 ? -1 : to - from ).toLongLong( &ok );
    return ok;
}

}  // namespace

SApplyResult SAssertPianoRollPlayheadAction::apply( SProject * )
{
    SMainWindow *win = mainWindow();
    if( !win ) {
        qWarning() << "assert-piano-roll-playhead: no main window";
        return { false, nullptr };
    }
    SApplication &app = SApplication::app();
    // The view's own answer, between two reads of the raw locator; a pair
    // that straddles a publication is read again (the viewLag discipline of
    // assert-heard-position). The lag is the raw value less what the view's
    // drawnPlayheadPos() gave, so it is never recomputed here.
    QString desc;
    QString lag = QStringLiteral( "-" );
    for( int attempt = 0; attempt < 50; ++attempt ) {
        const offset_t before = app.getGlobalLocatorPos();
        desc = win->describePianoRollPlayhead( attempt == 0 ? clip_ : QString() );
        if( app.getGlobalLocatorPos() != before ) continue;
        qint64 master = 0;
        if( intField( desc, QStringLiteral( "master" ), master ) )
            lag = QString::number( (qlonglong) ( before - master ) );
        break;
    }
    if( desc.isEmpty() ) {
        qWarning() << "assert-piano-roll-playhead FAILED: no piano roll bound"
                   << "(clip" << clip_ << ")";
        return { false, nullptr };
    }
    desc += QStringLiteral( "lag=%1|" ).arg( lag );

    bool ok = true;
    if( !contains_.isEmpty() && !desc.contains( contains_ ) ) ok = false;
    if( !absent_.isEmpty() && desc.contains( absent_ ) ) ok = false;
    qint64 frame = 0, moves = 0;
    const bool haveFrame = intField( desc, QStringLiteral( "frame" ), frame );
    const bool haveMoves = intField( desc, QStringLiteral( "moves" ), moves );
    if( minFrame_ >= 0 && ( !haveFrame || frame < minFrame_ ) ) ok = false;
    if( maxFrame_ >= 0 && ( !haveFrame || frame > maxFrame_ ) ) ok = false;
    if( minMoves_ >= 0 && ( !haveMoves || moves < minMoves_ ) ) ok = false;
    if( !ok ) {
        qWarning().noquote() << "assert-piano-roll-playhead FAILED: seam is"
                             << ( "\"" + desc + "\"" ) << "- contains"
                             << ( "\"" + contains_ + "\"" ) << "absent"
                             << ( "\"" + absent_ + "\"" ) << "frame in ["
                             << minFrame_ << "," << maxFrame_ << "] moves >="
                             << minMoves_;
        return { false, nullptr };
    }
    qDebug().noquote() << "assert-piano-roll-playhead: OK -" << ( "\"" + desc + "\"" );
    return { true, nullptr };
}

void SAssertPianoRollPlayheadAction::writeXml( QDomElement &elem ) const
{
    if( !clip_.isEmpty() )     elem.setAttribute( "clip", clip_ );
    if( !contains_.isEmpty() ) elem.setAttribute( "contains", contains_ );
    if( !absent_.isEmpty() )   elem.setAttribute( "absent", absent_ );
    if( minFrame_ >= 0 ) elem.setAttribute( "minFrame", QString::number( minFrame_ ) );
    if( maxFrame_ >= 0 ) elem.setAttribute( "maxFrame", QString::number( maxFrame_ ) );
    if( minMoves_ >= 0 ) elem.setAttribute( "minMoves", minMoves_ );
}

bool SAssertPianoRollPlayheadAction::readXml( const QDomElement &elem, int )
{
    clip_     = elem.attribute( "clip" );
    contains_ = elem.attribute( "contains" );
    absent_   = elem.attribute( "absent" );
    minFrame_ = elem.attribute( "minFrame", "-1" ).toLongLong();
    maxFrame_ = elem.attribute( "maxFrame", "-1" ).toLongLong();
    minMoves_ = elem.attribute( "minMoves", "-1" ).toInt();
    return true;
}

// ----------------------------------------------------- assert-piano-roll-keys

SApplyResult SAssertPianoRollKeysAction::apply( SProject * )
{
    SMainWindow *win = mainWindow();
    if( !win ) {
        qWarning() << "assert-piano-roll-keys: no main window";
        return { false, nullptr };
    }
    const QString desc = win->describePianoRollKeys( clip_ );
    if( desc.isEmpty() ) {
        qWarning() << "assert-piano-roll-keys FAILED: no piano roll bound"
                   << "(clip" << clip_ << ")";
        return { false, nullptr };
    }
    if( ( !contains_.isEmpty() && !desc.contains( contains_ ) )
        || ( !absent_.isEmpty() && desc.contains( absent_ ) ) ) {
        qWarning().noquote() << "assert-piano-roll-keys FAILED: seam is"
                             << ( "\"" + desc + "\"" ) << "- contains"
                             << ( "\"" + contains_ + "\"" ) << "absent"
                             << ( "\"" + absent_ + "\"" );
        return { false, nullptr };
    }
    qDebug().noquote() << "assert-piano-roll-keys: OK -" << ( "\"" + desc + "\"" );
    return { true, nullptr };
}

void SAssertPianoRollKeysAction::writeXml( QDomElement &elem ) const
{
    if( !clip_.isEmpty() )     elem.setAttribute( "clip", clip_ );
    if( !contains_.isEmpty() ) elem.setAttribute( "contains", contains_ );
    if( !absent_.isEmpty() )   elem.setAttribute( "absent", absent_ );
}

bool SAssertPianoRollKeysAction::readXml( const QDomElement &elem, int )
{
    clip_     = elem.attribute( "clip" );
    contains_ = elem.attribute( "contains" );
    absent_   = elem.attribute( "absent" );
    return true;
}

// ------------------------------------------------------------ piano-roll-key

SApplyResult SPianoRollKeyAction::apply( SProject * )
{
    SMainWindow *win = mainWindow();
    if( !win ) {
        qWarning() << "piano-roll-key: no main window";
        return { false, nullptr };
    }
    int pointer = -1;   // the mouse
    if( pointer_ != QLatin1String( "mouse" ) ) {
        bool ok = false;
        pointer = pointer_.toInt( &ok );
        if( !ok || pointer < 0 ) {
            qWarning() << "piano-roll-key: pointer must be 'mouse' or a touch id:"
                       << pointer_;
            return { false, nullptr };
        }
    }
    auto drive = [&]( const QString &phase ) -> bool {
        // The reference time `assert-audio-onset afterMidiIn` measures from:
        // the instant the press is delivered.
        if( phase == QLatin1String( "press" ) || phase == QLatin1String( "move" ) )
            smidiin::setLastInjectedHostNs( audio::MidiOutScheduler::hostNowNs() );
        QString why;
        if( !win->pianoRollKey( clip_, phase, key_, pointer, &why ) ) {
            qWarning().noquote() << "piano-roll-key:" << phase << "refused -" << why;
            return false;
        }
        return true;
    };
    if( phase_ == QLatin1String( "tap" ) ) {
        if( !drive( QStringLiteral( "press" ) ) ) return { false, nullptr };
        // Pace on the ONE steady clock and pump the event loop meanwhile, as
        // virtual-key's durationMs does: the hold's own timers and the live
        // lane's demand tick only run when events are processed.
        const qint64 until = audio::MidiOutScheduler::hostNowNs()
                             + (qint64) durationMs_ * 1000000LL;
        while( audio::MidiOutScheduler::hostNowNs() < until ) {
            QApplication::processEvents( QEventLoop::AllEvents, 5 );
            QThread::msleep( 1 );
        }
        if( !drive( QStringLiteral( "release" ) ) ) return { false, nullptr };
        return { true, nullptr };
    }
    if( !drive( phase_ ) ) return { false, nullptr };
    return { true, nullptr };
}

void SPianoRollKeyAction::writeXml( QDomElement &elem ) const
{
    if( !clip_.isEmpty() ) elem.setAttribute( "clip", clip_ );
    elem.setAttribute( "phase", phase_ );
    elem.setAttribute( "key", key_ );
    elem.setAttribute( "pointer", pointer_ );
    if( durationMs_ > 0 ) elem.setAttribute( "durationMs", durationMs_ );
}

bool SPianoRollKeyAction::readXml( const QDomElement &elem, int )
{
    clip_       = elem.attribute( "clip" );
    phase_      = elem.attribute( "phase", "press" );
    key_        = elem.attribute( "key", "60" ).toInt();
    pointer_    = elem.attribute( "pointer", "mouse" );
    durationMs_ = elem.attribute( "durationMs", "0" ).toInt();
    static const QStringList kPhases = {
        QStringLiteral( "press" ), QStringLiteral( "move" ),
        QStringLiteral( "release" ), QStringLiteral( "tap" ),
        QStringLiteral( "focus-out" ), QStringLiteral( "close-editor" )
    };
    if( !kPhases.contains( phase_ ) ) {
        qWarning() << "piano-roll-key: unknown phase:" << phase_
                   << "- expected one of" << kPhases.join( QLatin1Char( ',' ) );
        return false;
    }
    if( key_ < 0 || key_ > 127 ) {
        qWarning() << "piano-roll-key: key must be 0..127:" << key_;
        return false;
    }
    return true;
}

// ----------------------------------------------------------- assert-audition

SApplyResult SAssertAuditionAction::apply( SProject * )
{
    SKeyAudition *a = SApplication::app().keyAudition();
    if( !a ) {
        qWarning() << "assert-audition: no audition";
        return { false, nullptr };
    }
    const QString desc = a->describe();
    if( ( !contains_.isEmpty() && !desc.contains( contains_ ) )
        || ( !absent_.isEmpty() && desc.contains( absent_ ) ) ) {
        qWarning().noquote() << "assert-audition FAILED: seam is"
                             << ( "\"" + desc + "\"" ) << "- contains"
                             << ( "\"" + contains_ + "\"" ) << "absent"
                             << ( "\"" + absent_ + "\"" );
        return { false, nullptr };
    }
    qDebug().noquote() << "assert-audition: OK -" << ( "\"" + desc + "\"" );
    return { true, nullptr };
}

void SAssertAuditionAction::writeXml( QDomElement &elem ) const
{
    if( !contains_.isEmpty() ) elem.setAttribute( "contains", contains_ );
    if( !absent_.isEmpty() )   elem.setAttribute( "absent", absent_ );
}

bool SAssertAuditionAction::readXml( const QDomElement &elem, int )
{
    contains_ = elem.attribute( "contains" );
    absent_   = elem.attribute( "absent" );
    if( contains_.isEmpty() && absent_.isEmpty() ) {
        qWarning() << "assert-audition: give contains= or absent=";
        return false;
    }
    return true;
}

// -------------------------------------------------------- assert-track-head

SApplyResult SAssertTrackHeadAction::apply( SProject * )
{
    SMainWindow *win = mainWindow();
    if( !win ) {
        qWarning() << "assert-track-head: no main window";
        return { false, nullptr };
    }
    const QString desc = win->describeTrackHead( trackPath_, headHeight_, live_ );
    if( desc.isEmpty() ) {
        qWarning() << "assert-track-head FAILED: no head for track"
                   << trackPath_;
        return { false, nullptr };
    }
    // A live head is at its lane's height, not headHeight_ (QBX-170).
    const QString which = live_ ? QStringLiteral( "the arranger's live head" )
                                : QStringLiteral( "head at height %1" ).arg( headHeight_ );
    if( !contains_.isEmpty() && !desc.contains( contains_ ) ) {
        qWarning().noquote() << "assert-track-head FAILED:" << which
                   << "reports" << desc << "which lacks" << contains_;
        return { false, nullptr };
    }
    if( !absent_.isEmpty() && desc.contains( absent_ ) ) {
        qWarning().noquote() << "assert-track-head FAILED:" << which
                   << "reports" << desc << "which unexpectedly contains"
                   << absent_;
        return { false, nullptr };
    }
    // Coverage of the head's paint path, including the automation button's
    // per-mode colour (proposal 37 P6). Never an oracle.
    if( !grabPng_.isEmpty() ) {
        if( grabPng_.contains( '/' ) || grabPng_.contains( '\\' )
            || grabPng_.contains( ".." ) ) {
            qWarning() << "assert-track-head: grabPng contains path separators:"
                       << grabPng_;
            return { false, nullptr };
        }
        SApplication &app = SApplication::app();
        if( app.testOutputDir().isEmpty() || !app.ensureOutputDirExists() ) {
            qWarning() << "assert-track-head FAILED: no usable test output"
                          " directory";
            return { false, nullptr };
        }
        const QString out = QDir( app.testOutputDir() ).filePath( grabPng_ );
        if( !win->grabTrackHead( out, trackPath_, headHeight_, grabWidth_,
                                 grabHeight_ ) ) {
            qWarning() << "assert-track-head FAILED: could not grab the head"
                          " into" << out;
            return { false, nullptr };
        }
    }
    return { true, nullptr };
}

void SAssertTrackHeadAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", trackPath_ );
    elem.setAttribute( "headHeight", headHeight_ );
    elem.setAttribute( "contains", contains_ );
    elem.setAttribute( "absent", absent_ );
    if( live_ ) elem.setAttribute( "live", "1" );
    if( !grabPng_.isEmpty() ) {
        elem.setAttribute( "grabPng", grabPng_ );
        if( grabWidth_ > 0 )  elem.setAttribute( "grabWidth", grabWidth_ );
        if( grabHeight_ > 0 ) elem.setAttribute( "grabHeight", grabHeight_ );
    }
}

bool SAssertTrackHeadAction::readXml( const QDomElement &elem, int )
{
    trackPath_  = elem.attribute( "trackPath", "0" );
    headHeight_ = elem.attribute( "headHeight", "160" ).toInt();
    contains_   = elem.attribute( "contains" );
    absent_     = elem.attribute( "absent" );
    grabPng_    = elem.attribute( "grabPng", "" );
    grabWidth_  = elem.attribute( "grabWidth", "0" ).toInt();
    grabHeight_ = elem.attribute( "grabHeight", "0" ).toInt();
    live_       = elem.attribute( "live", "0" ) == QLatin1String( "1" );
    // A grab paints a FRESH head at headHeight; with live="1" that would be a
    // picture of a different widget than the one described. Refused.
    if( live_ && !grabPng_.isEmpty() ) {
        qWarning() << "assert-track-head: live=\"1\" cannot be combined with"
                      " grabPng (the grab paints a fresh head)";
        return false;
    }
    return true;
}

// --------------------------------------------------- assert-button-contrast

namespace {

// WCAG 2.x relative luminance and contrast ratio. The ORACLE lives here, in
// the test kit, and not beside the colours it judges.
double wcagChannel( int c )
{
    const double s = c / 255.0;
    return s <= 0.04045 ? s / 12.92 : std::pow( ( s + 0.055 ) / 1.055, 2.4 );
}

double wcagContrast( const QColor &a, const QColor &b )
{
    auto lum = []( const QColor &c ) {
        return 0.2126 * wcagChannel( c.red() ) + 0.7152 * wcagChannel( c.green() )
             + 0.0722 * wcagChannel( c.blue() );
    };
    double x = lum( a ), y = lum( b );
    if( x < y ) std::swap( x, y );
    return ( x + 0.05 ) / ( y + 0.05 );
}

} // namespace

namespace {

// The `ink=` field of a describe() string -- the head's or, since QBX-395,
// a mixer strip's. Empty when there is none. ink= is the LAST field; stop at a
// later one should a field ever follow.
QString inkField( const QString &desc )
{
    const int at = desc.indexOf( QStringLiteral( "|ink=" ) );
    if( at < 0 ) return QString();
    QString ink = desc.mid( at + 5 );
    if( const int bar = ink.indexOf( QLatin1Char( '|' ) ); bar >= 0 ) ink.truncate( bar );
    return ink;
}

// "M.rest:#3a3a3a/#d0d0d0" -> key "M.rest", face, letter.
QMap<QString, QPair<QString, QString>> inkEntries( const QString &ink )
{
    QMap<QString, QPair<QString, QString>> entries;
    for( const QString &e : ink.split( QLatin1Char( ',' ), Qt::SkipEmptyParts ) ) {
        const int colon = e.indexOf( QLatin1Char( ':' ) );
        const int slash = e.indexOf( QLatin1Char( '/' ), colon );
        if( colon < 0 || slash < 0 ) continue;
        entries.insert( e.left( colon ),
                        { e.mid( colon + 1, slash - colon - 1 ), e.mid( slash + 1 ) } );
    }
    return entries;
}

} // namespace

SApplyResult SAssertButtonContrastAction::apply( SProject * )
{
    SMainWindow *win = mainWindow();
    if( !win ) {
        qWarning() << "assert-button-contrast: no main window";
        return { false, nullptr };
    }
    // QBX-395: `mixerTrack` judges that mixer strip's M/S/R instead of the
    // head -- the strip's own describe(), whose ink= is read off its buttons'
    // sheets exactly as the head's is.
    const bool mixer = !mixerTrack_.isEmpty();
    const QString what = mixer ? QStringLiteral( "mixer strip " ) + mixerTrack_
                               : QStringLiteral( "the head for track " ) + trackPath_;
    const QString headDesc = win->describeTrackHead( trackPath_, headHeight_, false );
    const QString desc = mixer ? win->describeMixerStrip( mixerTrack_, arrangement_ )
                               : headDesc;
    const QString ink = inkField( desc );
    if( ink.isEmpty() ) {
        qWarning().noquote() << "assert-button-contrast FAILED:" << what
                             << "reports no ink= field:" << desc;
        return { false, nullptr };
    }
    const QMap<QString, QPair<QString, QString>> entries = inkEntries( ink );

    QStringList bad, report;
    for( const QString &raw : buttons_.split( QLatin1Char( ',' ), Qt::SkipEmptyParts ) ) {
        const QString tag = raw.trimmed();
        if( !entries.contains( tag + QStringLiteral( ".rest" ) ) ) {
            bad << tag + QStringLiteral( ": not reported" );
            continue;
        }
        for( const char *state : { "rest", "on" } ) {
            const QString key = tag + QLatin1Char( '.' ) + QLatin1String( state );
            if( !entries.contains( key ) ) continue;    // no :checked rule
            const QColor face( entries[key].first ), letter( entries[key].second );
            if( !face.isValid() || !letter.isValid() ) {
                bad << QStringLiteral( "%1: %2/%3 is not an explicit face and letter" )
                           .arg( key, entries[key].first, entries[key].second );
                continue;
            }
            const double cr = wcagContrast( face, letter );
            report << QStringLiteral( "%1=%2" ).arg( key ).arg( cr, 0, 'f', 2 );
            if( cr < min_ )
                bad << QStringLiteral( "%1: %2 on %3 is %4:1, below %5:1" )
                           .arg( key, letter.name(), face.name() )
                           .arg( cr, 0, 'f', 2 ).arg( min_ );
        }
    }
    // QBX-395: `sameAsHead` -- every listed button's rest AND on pair must be
    // the head's for the lane at `trackPath`, entry for entry, both read back
    // off the buttons' own sheets. Neither side is asked of the colour table,
    // so a mount holding its own copy of the colours fails here the moment the
    // table moves on.
    if( mixer && sameAsHead_ ) {
        const QString headInk = inkField( headDesc );
        const QMap<QString, QPair<QString, QString>> head = inkEntries( headInk );
        if( headInk.isEmpty() )
            bad << QStringLiteral( "the head for track %1 reports no ink= field" )
                       .arg( trackPath_ );
        for( const QString &raw : buttons_.split( QLatin1Char( ',' ), Qt::SkipEmptyParts ) ) {
            const QString tag = raw.trimmed();
            for( const char *state : { "rest", "on" } ) {
                const QString key = tag + QLatin1Char( '.' ) + QLatin1String( state );
                if( entries.value( key ) != head.value( key ) )
                    bad << QStringLiteral( "%1: mixer %2/%3, head %4/%5" )
                               .arg( key,
                                     entries.contains( key ) ? entries[key].first : QStringLiteral( "-" ),
                                     entries.contains( key ) ? entries[key].second : QStringLiteral( "-" ),
                                     head.contains( key ) ? head[key].first : QStringLiteral( "-" ),
                                     head.contains( key ) ? head[key].second : QStringLiteral( "-" ) );
            }
        }
    }
    qInfo().noquote() << "assert-button-contrast:" << what
                      << report.join( QLatin1Char( ' ' ) );
    if( !bad.isEmpty() ) {
        qWarning().noquote() << "assert-button-contrast FAILED:" << bad.join( QStringLiteral( "; " ) )
                             << "(ink=" + ink + ")";
        return { false, nullptr };
    }
    if( !contains_.isEmpty() && !ink.contains( contains_ ) ) {
        qWarning().noquote() << "assert-button-contrast FAILED: ink=" + ink
                             << "lacks" << contains_;
        return { false, nullptr };
    }
    if( !absent_.isEmpty() && ink.contains( absent_ ) ) {
        qWarning().noquote() << "assert-button-contrast FAILED: ink=" + ink
                             << "unexpectedly contains" << absent_;
        return { false, nullptr };
    }
    return { true, nullptr };
}

void SAssertButtonContrastAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", trackPath_ );
    elem.setAttribute( "headHeight", headHeight_ );
    elem.setAttribute( "buttons", buttons_ );
    elem.setAttribute( "min", QString::number( min_ ) );
    elem.setAttribute( "contains", contains_ );
    elem.setAttribute( "absent", absent_ );
    elem.setAttribute( "mixerTrack", mixerTrack_ );
    elem.setAttribute( "arrangement", arrangement_ );
    elem.setAttribute( "sameAsHead", sameAsHead_ ? "1" : "0" );
}

bool SAssertButtonContrastAction::readXml( const QDomElement &elem, int )
{
    trackPath_  = elem.attribute( "trackPath", "0" );
    headHeight_ = elem.attribute( "headHeight", "160" ).toInt();
    mixerTrack_  = elem.attribute( "mixerTrack" );
    arrangement_ = elem.attribute( "arrangement" );
    sameAsHead_  = elem.attribute( "sameAsHead", "0" ) == QLatin1String( "1" );
    if( sameAsHead_ && mixerTrack_.isEmpty() ) {
        qWarning() << "assert-button-contrast: sameAsHead needs mixerTrack";
        return false;
    }
    // A mixer strip carries M, S and R only.
    buttons_    = elem.attribute( "buttons", mixerTrack_.isEmpty()
                                                 ? QStringLiteral( "M,S,R,T,G,I,A" )
                                                 : QStringLiteral( "M,S,R" ) );
    bool ok = false;
    min_ = elem.attribute( "min", "4.5" ).toDouble( &ok );   // C locale
    if( !ok || min_ < 1.0 ) {
        qWarning() << "assert-button-contrast: min must be a ratio >= 1, got"
                   << elem.attribute( "min" );
        return false;
    }
    contains_   = elem.attribute( "contains" );
    absent_     = elem.attribute( "absent" );
    return true;
}

// --------------------------------------------------------------- registry

static const bool s_reg_virtualkey =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "virtual-key" ),
          [] { return new SVirtualKeyAction; } ),
      true );

static const bool s_reg_dragnote =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "drag-note" ),
          [] { return new SDragNoteAction; } ),
      true );

static const bool s_reg_drawcc =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "draw-cc" ),
          [] { return new SDrawCcAction; } ),
      true );

static const bool s_reg_eventeditorkey =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "event-editor-key" ),
          [] { return new SEventEditorKeyAction; } ),
      true );

static const bool s_reg_eventeditordoubleclick =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "event-editor-double-click" ),
          [] { return new SEventEditorDoubleClickAction; } ),
      true );

static const bool s_reg_scrolleventeditortime =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "scroll-event-editor-time" ),
          [] { return new SScrollEventEditorTimeAction; } ),
      true );

static const bool s_reg_dragnotepastedge =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "drag-note-past-edge" ),
          [] { return new SDragNotePastEdgeAction; } ),
      true );

static const bool s_reg_scrolleventeditorkeys =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "scroll-event-editor-keys" ),
          [] { return new SScrollEventEditorKeysAction; } ),
      true );

static const bool s_reg_asserteventeditor =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "assert-event-editor" ),
          [] { return new SAssertEventEditorAction; } ),
      true );

static const bool s_reg_assertpianorollplayhead =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "assert-piano-roll-playhead" ),
          [] { return new SAssertPianoRollPlayheadAction; } ),
      true );

static const bool s_reg_assertpianorollkeys =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "assert-piano-roll-keys" ),
          [] { return new SAssertPianoRollKeysAction; } ),
      true );

static const bool s_reg_pianorollkey =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "piano-roll-key" ),
          [] { return new SPianoRollKeyAction; } ),
      true );

static const bool s_reg_assertaudition =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "assert-audition" ),
          [] { return new SAssertAuditionAction; } ),
      true );

static const bool s_reg_asserttrackhead =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "assert-track-head" ),
          [] { return new SAssertTrackHeadAction; } ),
      true );

static const bool s_reg_assertbuttoncontrast =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "assert-button-contrast" ),
          [] { return new SAssertButtonContrastAction; } ),
      true );
