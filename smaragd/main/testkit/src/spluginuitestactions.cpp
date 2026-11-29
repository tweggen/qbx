#include "app/testkit/spluginuitestactions.h"

#include "app/actions/sactionregistry.h"
#include "app/model/slink.h"
#include "app/model/sproject.h"
#include "app/model/splacements.h"
#include "app/model/sobjectpath.h"
#include "app/objects/mixer/sstdmixer.h"
#include "app/objects/track/strack.h"
#include "app/objects/track/spluginchain.h"
// The slot's own header is the sanctioned route to the engine's
// twPluginSlotMode / twPluginSlotState / twPluginSlotProcessor: testkit has no
// edge to tw/plugins (check_layering.py), and it does not need one — every
// question below is asked of the APP model, which quotes those types in its own
// public API. Including tw/plugins/… directly here is a layering violation even
// though it would compile.
#include "app/objects/track/spluginslot.h"
#include "app/pluginui/splugineffectstrip.h"
#include "app/pluginui/spluginbrowserdialog.h"
#include "app/pluginui/spluginedittoggle.h"
#include "app/pluginui/spluginnativeeditor.h"
// SOpt is where every option KEY is spelled, once (testkit already holds that
// edge for assert-media-options). Restoring the browser's remembered format
// below must name the same key the dialog writes, not a second copy of it.
#include "app/servicesui/soptions.h"
#include "app/shell/sapplication.h"
#include "app/shell/smainwindow.h"
#include "app/shell/ssettings.h"

#include <QApplication>
#include <QCoreApplication>
#include <QEvent>
#include <QLineEdit>
#include <QObject>
#include <QStringList>
#include <QWidget>

#include <QDebug>
#include <QDomDocument>
#include <QDomElement>
#include <memory>

namespace {

// Same lookup as sclicklaneaction.cpp's mainWindow_() — testkit may not
// include app/timeline, and this is the durable top-level widget a throwaway
// strip needs a REAL ancestor chain to, for `open-via-strip` below (see its
// own comment for why a strip parented to nullptr would not reproduce the
// bug it exists to gate).
// Every widget that is SHOWN while it is still a top-level one.
//
// QBX-117. `setVisible(true)` on a widget whose layout has not adopted it yet
// makes it a WINDOW: Qt creates a real platform window on the spot, and the
// addWidget() that follows re-parents the widget and throws that window away.
// The debris is invisible on Windows and X11; on macOS the stray window becomes
// key, carries NSWindowCollectionBehaviorFullScreenPrimary (all Qt gives a plain
// Qt::Window) and AppKit MOVES THE FULL-SCREEN SPACE ONTO IT, dropping a
// full-screened Smaragd out of full screen and exposing the desktop.
//
// It has to be measured WHILE the widgets are built. By the time apply() could
// walk the tree the buttons are ordinary children again and the evidence is
// gone, which is why every after-the-fact assertion would pass over the bug.
class TopLevelShowSpy : public QObject {
public:
    QStringList shown;

protected:
    bool eventFilter( QObject *obj, QEvent *ev ) override
    {
        if( ev->type() == QEvent::Show && obj->isWidgetType() ) {
            QWidget *w = static_cast<QWidget *>( obj );
            // isWindow() is the whole test: a child being shown is ordinary,
            // a PARENTLESS one being shown is the defect.
            if( w->isWindow() )
                shown << QString::fromLatin1( w->metaObject()->className() );
        }
        return false;   // never consume: this observes, it does not interfere
    }
};

SMainWindow *mainWindowForStrip_()
{
    for( QWidget *w : QApplication::topLevelWidgets() )
        if( SMainWindow *win = qobject_cast<SMainWindow *>( w ) ) return win;
    return nullptr;
}

// Index addressing, root-aware (QBX-246): `trackIndex=` counts lanes within
// the root the verb names, so trackIndex and trackPath reach the same place.
// It walked the master unconditionally, which made `trackIndex=` unusable from
// an arrangement tab while `trackPath=` right below already worked there.
STrack *trackAt( SProject *project, const QString &pathRoot_, int index )
{
    if( !project ) return nullptr;
    SStdMixer *mixer =
        dynamic_cast<SStdMixer *>( splacements::rootNamed( project, pathRoot_ ) );
    if( !mixer ) return nullptr;
    if( index < 0 || index >= mixer->getNTracks() ) return nullptr;
    SLink *link = mixer->getTrackAt( index );
    return link ? dynamic_cast<STrack *>( &link->getSObject() ) : nullptr;
}

// A strip built for the assertion and thrown away. Parentless and never shown,
// so no native window is created; its constructor runs the real rebuildUI(),
// which is the thing under test.
std::unique_ptr<SPluginEffectStrip> makeStrip( SProject *project,
                                               const QString &pathRoot_,
                                               int trackIndex )
{
    STrack *track = trackAt( project, pathRoot_, trackIndex );
    if( !track ) return nullptr;
    return std::make_unique<SPluginEffectStrip>( track, nullptr );
}

STrack *trackAtPath( SProject *project, const QString &pathRoot_,
                     const QString &trackPath )
{
    // The path text may carry its own root qualifier ("Drums:0"); an
    // explicit pathRoot_ is the fallback for the bare spelling.
    const strackpath::QualifiedPath q_ = strackpath::parseQualified( trackPath );
    SObject *root = splacements::rootNamed(
        project, q_.root.isEmpty() ? pathRoot_ : q_.root );
    SObject *lane = splacements::laneAt( root, q_.idx );
    return dynamic_cast<STrack *>( lane );
}

const char *slotModeName( audio::twPluginSlotMode m )
{
    switch( m ) {
        case audio::twPluginSlotMode::Transparent: return "Transparent";
        case audio::twPluginSlotMode::Direct:      return "Direct";
        case audio::twPluginSlotMode::DualMono:    return "DualMono";
        case audio::twPluginSlotMode::MonoFold:    return "MonoFold";
        case audio::twPluginSlotMode::DirectGen:   return "DirectGen";
        case audio::twPluginSlotMode::MonoSpread:  return "MonoSpread";
        case audio::twPluginSlotMode::GenFold:     return "GenFold";
        case audio::twPluginSlotMode::WideGen:     return "WideGen";
    }
    return "Transparent";
}

const char *slotStateName( audio::twPluginSlotState st )
{
    switch( st ) {
        case audio::twPluginSlotState::Active:      return "Active";
        case audio::twPluginSlotState::Missing:     return "Missing";
        case audio::twPluginSlotState::Unsupported: return "Unsupported";
    }
    return "Active";
}

// Path-addressed variant: the only way to reach a track nested in a folder.
std::unique_ptr<SPluginEffectStrip> makeStripAt( SProject *project,
                                                 const QString &pathRoot_,
                                                 const QString &trackPath )
{
    // The path text may carry its own root qualifier ("Drums:0"); an
    // explicit pathRoot_ is the fallback for the bare spelling.
    const strackpath::QualifiedPath q_ = strackpath::parseQualified( trackPath );
    SObject *root = splacements::rootNamed(
        project, q_.root.isEmpty() ? pathRoot_ : q_.root );
    SObject *lane = splacements::laneAt( root, q_.idx );
    STrack *track = dynamic_cast<STrack *>( lane );
    if( !track ) return nullptr;
    return std::make_unique<SPluginEffectStrip>( track, nullptr );
}

}  // namespace

SApplyResult SAssertPluginStripAction::apply( SProject *project )
{
    // The spy goes on BEFORE the strip exists: the rows, and the buttons this
    // gates, are built inside SPluginEffectStrip's own constructor.
    TopLevelShowSpy spy;
    if( strayWindows_ >= 0 ) qApp->installEventFilter( &spy );
    auto strip = trackPath_.isEmpty() ? makeStrip( project, pathRoot_, trackIndex_ )
                                      : makeStripAt( project, pathRoot_, trackPath_ );
    if( strayWindows_ >= 0 ) qApp->removeEventFilter( &spy );

    if( strayWindows_ >= 0 && spy.shown.size() != strayWindows_ ) {
        qWarning() << "assert-plugin-strip FAILED: building the strip showed"
                   << spy.shown.size() << "top-level widget(s), expected"
                   << strayWindows_ << "--" << spy.shown.join( ", " );
        return { false, nullptr };
    }

    if( !strip ) {
        qWarning() << "assert-plugin-strip: no track"
                   << ( trackPath_.isEmpty() ? QString::number( trackIndex_ )
                                             : trackPath_ );
        return { false, nullptr };
    }

    // COMPACT IS APPLIED AFTER THE BUILD, which is what the MIXER does too
    // (SMixerStrip's ctor constructs the strip and then calls setCompact), so
    // the rebuild this triggers is the production one.
    if( compact_ >= 0 ) strip->setCompact( compact_ != 0 );

    if( slotCount_ >= 0 && strip->slotRowCount() != slotCount_ ) {
        qWarning() << "assert-plugin-strip FAILED: strip rendered"
                   << strip->slotRowCount() << "rows, expected" << slotCount_;
        return { false, nullptr };
    }

    if( maxRowWidth_ >= 0 ) {
        for( int i = 0; i < strip->slotRowCount(); ++i ) {
            const int w = strip->rowMinimumWidth( i );
            if( w > maxRowWidth_ ) {
                qWarning() << "assert-plugin-strip FAILED: row" << i
                           << "demands a minimum width of" << w
                           << "px, at most" << maxRowWidth_
                           << "px fits the column";
                return { false, nullptr };
            }
        }
    }

    if( slotIndex_ >= 0 && ( !contains_.isEmpty() || !absent_.isEmpty() ) ) {
        const QString desc = strip->describeSlot( slotIndex_ );
        if( desc.isEmpty() ) {
            qWarning() << "assert-plugin-strip FAILED: no row" << slotIndex_;
            return { false, nullptr };
        }
        if( !contains_.isEmpty() && !desc.contains( contains_ ) ) {
            qWarning() << "assert-plugin-strip FAILED: row" << slotIndex_
                       << "does not contain" << contains_ << "; it is" << desc;
            return { false, nullptr };
        }
        if( !absent_.isEmpty() && desc.contains( absent_ ) ) {
            qWarning() << "assert-plugin-strip FAILED: row" << slotIndex_
                       << "unexpectedly contains" << absent_ << "; it is" << desc;
            return { false, nullptr };
        }
    }

    return { true, nullptr };   // an assertion has nothing to undo
}

void SAssertPluginStripAction::writeXml( QDomElement &elem ) const
{
    if( !trackPath_.isEmpty() ) elem.setAttribute( "trackPath", trackPath_ );
    elem.setAttribute( "trackIndex", trackIndex_ );
    elem.setAttribute( "slotCount", slotCount_ );
    elem.setAttribute( "slotIndex", slotIndex_ );
    elem.setAttribute( "contains", contains_ );
    elem.setAttribute( "absent", absent_ );
    elem.setAttribute( "strayWindows", strayWindows_ );
    elem.setAttribute( "compact", compact_ );
    elem.setAttribute( "maxRowWidth", maxRowWidth_ );
}

bool SAssertPluginStripAction::readXml( const QDomElement &elem, int /*version*/ )
{
    trackPath_  = elem.attribute( "trackPath" );
    trackIndex_ = elem.attribute( "trackIndex", "0" ).toInt();
    slotCount_  = elem.attribute( "slotCount", "-1" ).toInt();
    slotIndex_  = elem.attribute( "slotIndex", "-1" ).toInt();
    contains_   = elem.attribute( "contains" );
    absent_     = elem.attribute( "absent" );
    strayWindows_ = elem.attribute( "strayWindows", "-1" ).toInt();
    compact_      = elem.attribute( "compact", "-1" ).toInt();
    maxRowWidth_  = elem.attribute( "maxRowWidth", "-1" ).toInt();
    return true;
}

SApplyResult SPluginEditorSetParamAction::apply( SProject *project )
{
    auto strip = trackPath_.isEmpty() ? makeStrip( project, pathRoot_, trackIndex_ )
                                      : makeStripAt( project, pathRoot_, trackPath_ );
    if( !strip ) {
        qWarning() << "plugin-editor-set-param: no track"
                   << ( trackPath_.isEmpty() ? QString::number( trackIndex_ )
                                             : trackPath_ );
        return { false, nullptr };
    }

    // editorSetParam() opens (unshown) the very editor a double-click opens and
    // moves the slider, which submits a set-plugin-param action of its own. That
    // nested action is what lands on the undo stack — this verb is not undoable
    // itself, so `<undo count="1"/>` after it undoes the parameter edit.
    const bool reached =
        gesture_ == QLatin1String( "double-click" )
            ? strip->editorDoubleClickParam( slotIndex_, paramId_ )
            : strip->editorSetParam( slotIndex_, paramId_, value_ );
    if( !reached ) {
        qWarning() << "plugin-editor-set-param FAILED: slot" << slotIndex_
                   << "has no editable parameter id" << paramId_
                   << "(gesture" << gesture_ << ")";
        return { false, nullptr };
    }

    if( !expectValueText_.isEmpty() ) {
        const QString shown = strip->editorValueText( slotIndex_, expectValueRow_ );
        if( shown != expectValueText_ ) {
            qWarning() << "plugin-editor-set-param FAILED: value label row"
                       << expectValueRow_ << "shows" << shown << "expected"
                       << expectValueText_;
            return { false, nullptr };
        }
    }

    return { true, nullptr };
}

void SPluginEditorSetParamAction::writeXml( QDomElement &elem ) const
{
    if( !trackPath_.isEmpty() ) elem.setAttribute( "trackPath", trackPath_ );
    elem.setAttribute( "trackIndex", trackIndex_ );
    elem.setAttribute( "slotIndex", slotIndex_ );
    elem.setAttribute( "paramId", (qulonglong) paramId_ );
    elem.setAttribute( "value", QString::number( value_, 'g', 17 ) );
    elem.setAttribute( "gesture", gesture_ );
    if( !expectValueText_.isEmpty() ) {
        elem.setAttribute( "expectValueText", expectValueText_ );
        elem.setAttribute( "expectValueRow", expectValueRow_ );
    }
}

bool SPluginEditorSetParamAction::readXml( const QDomElement &elem,
                                          int /*version*/ )
{
    trackPath_  = elem.attribute( "trackPath" );
    trackIndex_ = elem.attribute( "trackIndex", "0" ).toInt();
    slotIndex_  = elem.attribute( "slotIndex", "0" ).toInt();
    paramId_    = (std::uint32_t) elem.attribute( "paramId", "0" ).toUInt();
    value_      = elem.attribute( "value", "0" ).toDouble();
    gesture_    = elem.attribute( "gesture", "drag" );
    expectValueText_ = elem.attribute( "expectValueText" );
    expectValueRow_  = elem.attribute( "expectValueRow", "0" ).toInt();
    return true;
}

// --- assert-instrument-slot (proposal 37 P3b) ------------------------------

SApplyResult SAssertInstrumentSlotAction::apply( SProject *project )
{
    STrack *track = trackPath_.isEmpty() ? trackAt( project, pathRoot_, trackIndex_ )
                                         : trackAtPath( project, pathRoot_, trackPath_ );
    if( !track ) {
        qWarning() << "assert-instrument-slot: no track"
                   << ( trackPath_.isEmpty() ? QString::number( trackIndex_ )
                                             : trackPath_ );
        return { false, nullptr };
    }

    SPluginSlot *slot = track->instrumentSlot();
    if( present_ == 0 ) {
        if( slot ) {
            qWarning() << "assert-instrument-slot FAILED: expected NO instrument,"
                       << "found" << QString::fromStdString( slot->getDescriptor().uid );
            return { false, nullptr };
        }
        return { true, nullptr };
    }
    if( !slot ) {
        qWarning() << "assert-instrument-slot FAILED: slot 0 of the track is not"
                      " an instrument (or the chain is empty)";
        return { false, nullptr };
    }

    const audio::twPluginDescriptor &d = slot->getDescriptor();
    if( !uid_.isEmpty() && QString::fromStdString( d.uid ) != uid_ ) {
        qWarning() << "assert-instrument-slot FAILED: uid is"
                   << QString::fromStdString( d.uid ) << "expected" << uid_;
        return { false, nullptr };
    }
    if( !format_.isEmpty() && QString::fromStdString( d.format ) != format_ ) {
        qWarning() << "assert-instrument-slot FAILED: format is"
                   << QString::fromStdString( d.format ) << "expected" << format_;
        return { false, nullptr };
    }
    if( !mode_.isEmpty() ) {
        const QString have = QLatin1String( slotModeName( slot->getSlotMode() ) );
        if( have != mode_ ) {
            qWarning() << "assert-instrument-slot FAILED: mode is" << have
                       << "expected" << mode_;
            return { false, nullptr };
        }
    }
    if( !state_.isEmpty() ) {
        const QString have = QLatin1String( slotStateName( slot->getSlotState() ) );
        if( have != state_ ) {
            qWarning() << "assert-instrument-slot FAILED: state is" << have
                       << "expected" << state_;
            return { false, nullptr };
        }
    }
    if( minTailFrames_ >= 0 || maxTailFrames_ >= 0 ) {
        const long long tail = (long long) slot->tailFrames();
        if( minTailFrames_ >= 0 && tail < minTailFrames_ ) {
            qWarning() << "assert-instrument-slot FAILED: tailFrames" << tail
                       << "<" << minTailFrames_;
            return { false, nullptr };
        }
        if( maxTailFrames_ >= 0 && tail > maxTailFrames_ ) {
            qWarning() << "assert-instrument-slot FAILED: tailFrames" << tail
                       << ">" << maxTailFrames_;
            return { false, nullptr };
        }
    }
    if( hasFeed_ >= 0 ) {
        const std::shared_ptr<audio::twPluginSlotProcessor> &proc = slot->getProcessor();
        const bool have = proc && proc->hasEventSource();
        if( have != ( hasFeed_ != 0 ) ) {
            qWarning() << "assert-instrument-slot FAILED: hasFeed is" << have
                       << "expected" << ( hasFeed_ != 0 );
            return { false, nullptr };
        }
    }
    return { true, nullptr };   // an assertion has nothing to undo
}

void SAssertInstrumentSlotAction::writeXml( QDomElement &elem ) const
{
    if( !trackPath_.isEmpty() ) elem.setAttribute( "trackPath", trackPath_ );
    elem.setAttribute( "trackIndex", trackIndex_ );
    elem.setAttribute( "present", present_ );
    if( !uid_.isEmpty() )    elem.setAttribute( "uid", uid_ );
    if( !format_.isEmpty() ) elem.setAttribute( "format", format_ );
    if( !mode_.isEmpty() )   elem.setAttribute( "mode", mode_ );
    if( !state_.isEmpty() )  elem.setAttribute( "state", state_ );
    if( minTailFrames_ >= 0 )
        elem.setAttribute( "minTailFrames", QString::number( minTailFrames_ ) );
    if( maxTailFrames_ >= 0 )
        elem.setAttribute( "maxTailFrames", QString::number( maxTailFrames_ ) );
    if( hasFeed_ >= 0 ) elem.setAttribute( "hasFeed", hasFeed_ );
}

bool SAssertInstrumentSlotAction::readXml( const QDomElement &elem, int /*version*/ )
{
    trackPath_  = elem.attribute( "trackPath" );
    trackIndex_ = elem.attribute( "trackIndex", "0" ).toInt();
    present_    = elem.attribute( "present", "1" ).toInt();
    uid_        = elem.attribute( "uid" );
    format_     = elem.attribute( "format" );
    mode_       = elem.attribute( "mode" );
    state_      = elem.attribute( "state" );
    minTailFrames_ = elem.attribute( "minTailFrames", "-1" ).toLongLong();
    maxTailFrames_ = elem.attribute( "maxTailFrames", "-1" ).toLongLong();
    hasFeed_    = elem.attribute( "hasFeed", "-1" ).toInt();
    return true;
}

SApplyResult SAssertPluginEditorKindAction::apply( SProject *project )
{
    auto strip = trackPath_.isEmpty() ? makeStrip( project, pathRoot_, trackIndex_ )
                                      : makeStripAt( project, pathRoot_, trackPath_ );
    if( !strip ) {
        qWarning() << "assert-plugin-editor-kind: no track"
                   << ( trackPath_.isEmpty() ? QString::number( trackIndex_ )
                                             : trackPath_ );
        return { false, nullptr };
    }

    // `app` (QBX-279): an instrument whose editor is a window of the app's
    // own, registered in pluginui's app-editor registry (NassauDigital).
    if( expect_ != QLatin1String( "native" ) &&
        expect_ != QLatin1String( "generic" ) &&
        expect_ != QLatin1String( "app" ) &&
        expect_ != QLatin1String( "none" ) ) {
        qWarning() << "assert-plugin-editor-kind: expect must be one of "
                      "native|generic|app|none, got" << expect_;
        return { false, nullptr };
    }

    const QString kind = strip->editorKindFor( slotIndex_ );
    if( kind != expect_ ) {
        qWarning() << "assert-plugin-editor-kind FAILED: slot" << slotIndex_
                   << "would open" << kind << "expected" << expect_;
        return { false, nullptr };
    }
    return { true, nullptr };
}

void SAssertPluginEditorKindAction::writeXml( QDomElement &elem ) const
{
    if( !trackPath_.isEmpty() ) elem.setAttribute( "trackPath", trackPath_ );
    elem.setAttribute( "trackIndex", trackIndex_ );
    elem.setAttribute( "slotIndex", slotIndex_ );
    elem.setAttribute( "expect", expect_ );
}

bool SAssertPluginEditorKindAction::readXml( const QDomElement &elem, int )
{
    trackPath_  = elem.attribute( "trackPath" );
    trackIndex_ = elem.attribute( "trackIndex", "0" ).toInt();
    slotIndex_  = elem.attribute( "slotIndex", "0" ).toInt();
    expect_     = elem.attribute( "expect" );
    // Deliberately NOT rejected here when empty. readXml must accept whatever
    // writeXml produced, including a default-constructed action -- that round
    // trip is itself a gate (action_roundtrip_test). A missing or misspelt
    // `expect` is a SCRIPT error, so it is caught in apply() where it can be
    // reported against the three legal values instead of as a parse failure.
    return true;
}

SApplyResult SPluginNativeEditorAction::apply( SProject *project )
{
    STrack *track = trackPath_.isEmpty() ? trackAt( project, pathRoot_, trackIndex_ )
                                         : trackAtPath( project, pathRoot_, trackPath_ );
    if( !track ) {
        qWarning() << "plugin-native-editor: no track"
                   << ( trackPath_.isEmpty() ? QString::number( trackIndex_ )
                                             : trackPath_ );
        return { false, nullptr };
    }
    SPluginChain *chain = track->getPluginChain();
    SPluginSlot  *slot  = chain ? chain->getSlotAt( slotIndex_ ) : nullptr;
    if( !slot ) {
        qWarning() << "plugin-native-editor: no slot" << slotIndex_;
        return { false, nullptr };
    }

    if( action_ == QLatin1String( "open" ) ) {
        // showWindow = false: see the header. The attach is real; only the
        // mapping of our container onto the screen is skipped.
        SPluginNativeEditor::openFor( track, slot, nullptr, /*showWindow=*/false );
    } else if( action_ == QLatin1String( "open-via-strip" ) ) {
        // The headless repro for the 2026-08-23 parenting fix: reproduce
        // SPluginEffectStrip::openParamEditor()'s own call EXACTLY — the
        // dialog's parentForPosition is a real strip, not nullptr — then tear
        // the strip down the way STrackDetailPanel::rebuildUI() tears the real
        // one down on every track switch (`delete pluginStrip_`). Before the
        // fix this left the editor destroyed as the strip's Qt child;
        // expectOpen="1" afterwards asserts it no longer does.
        //
        // The strip is parented to the REAL main window, not nullptr: in
        // production a strip is a descendant of STrackDetailPanel, itself
        // ultimately parented under SMainWindow, so `strip->window()`
        // resolves PAST it. A parentless strip IS its own window() (a
        // top-level widget's window() is itself) — passing nullptr here would
        // make the fix's `parentForPosition->window()` climb land right back
        // on the strip, and the very construction meant to prove the fix
        // would instead silently test the pre-fix shape. Found the hard way:
        // this mode failed with the strip parented to nullptr even AFTER the
        // fix landed, for exactly that reason.
        SMainWindow *host = mainWindowForStrip_();
        if( !host ) {
            qWarning() << "plugin-native-editor open-via-strip: no main window"
                          " to parent the throwaway strip to";
            return { false, nullptr };
        }
        auto strip = std::make_unique<SPluginEffectStrip>( track, host );
        SPluginNativeEditor::openFor( track, slot, strip.get(), /*showWindow=*/false );
        strip.reset();
    } else if( action_ == QLatin1String( "assert" ) ) {
        // Opens and closes nothing; the expectOpen check below is the whole
        // verb. It exists so a case can say "and NOTHING opened" about a step
        // that was supposed to be inert.
    } else if( action_ == QLatin1String( "restore" ) ) {
        // Proposal 33 D2. Drives the real post-load walk, which is a NO-OP
        // under --test-case: a qxa run uses the real platform plugin, so a
        // restored editor would put a plugin window on the developer's screen
        // mid-suite. `expectOpen="0"` is what asserts the guard held.
        SPluginNativeEditor::restoreOpenEditors( project, nullptr );
    } else if( action_ == QLatin1String( "close" ) ) {
        SPluginNativeEditor::closeFor( slot );
        // The dialogs are WA_DeleteOnClose, so close() only POSTS the deletion.
        // Draining exactly that event here is what makes the check below mean
        // "it is gone" rather than "it has been asked to go".
        QCoreApplication::sendPostedEvents( nullptr, QEvent::DeferredDelete );
    } else {
        qWarning() << "plugin-native-editor: action must be "
                      "open|open-via-strip|close|assert|restore, got" << action_;
        return { false, nullptr };
    }

    const bool open = SPluginNativeEditor::isOpenFor( slot );
    if( open != ( expectOpen_ != 0 ) ) {
        qWarning() << "plugin-native-editor FAILED: after" << action_
                   << "the slot's native editor is" << ( open ? "open" : "closed" )
                   << "expected" << ( expectOpen_ ? "open" : "closed" );
        return { false, nullptr };
    }

    // QBX-119. See the header for why this is a floor and not an equality.
    if( !minContainerAtLeast_.isEmpty() ) {
        const QStringList wh = minContainerAtLeast_.split( QLatin1Char( 'x' ) );
        bool okW = false, okH = false;
        const int wantW = wh.size() == 2 ? wh[0].toInt( &okW ) : 0;
        const int wantH = wh.size() == 2 ? wh[1].toInt( &okH ) : 0;
        if( !okW || !okH ) {
            qWarning() << "plugin-native-editor: minContainerAtLeast must read "
                          "\"WxH\", got" << minContainerAtLeast_;
            return { false, nullptr };
        }
        const QSize got = SPluginNativeEditor::containerMinimumSizeFor( slot );
        if( !got.isValid() ) {
            qWarning() << "plugin-native-editor FAILED: minContainerAtLeast asks "
                          "about a container, and no editor is open for slot"
                       << slotIndex_;
            return { false, nullptr };
        }
        if( got.width() < wantW || got.height() < wantH ) {
            qWarning() << "plugin-native-editor FAILED: the native container may "
                          "be squeezed to" << got.width() << "x" << got.height()
                       << "- at least" << wantW << "x" << wantH << "was required."
                       << "A container that may reach 0 in either extent is a "
                          "window the user can drag until the plugin is told a "
                          "size of 0x0 (QBX-119).";
            return { false, nullptr };
        }
    }

    // QBX-219. A floor for the same reason minContainerAtLeast is one (the
    // conversion divides by the device pixel ratio on Windows and X11).
    if( !windowSizeAtLeast_.isEmpty() ) {
        const QStringList wh = windowSizeAtLeast_.split( QLatin1Char( 'x' ) );
        bool okW = false, okH = false;
        const int wantW = wh.size() == 2 ? wh[0].toInt( &okW ) : 0;
        const int wantH = wh.size() == 2 ? wh[1].toInt( &okH ) : 0;
        if( !okW || !okH ) {
            qWarning() << "plugin-native-editor: windowSizeAtLeast must read "
                          "\"WxH\", got" << windowSizeAtLeast_;
            return { false, nullptr };
        }
        const QSize got = SPluginNativeEditor::windowSizeFor( slot );
        if( !got.isValid() ) {
            qWarning() << "plugin-native-editor FAILED: windowSizeAtLeast asks "
                          "about a window, and no editor is open for slot"
                       << slotIndex_;
            return { false, nullptr };
        }
        if( got.width() < wantW || got.height() < wantH ) {
            qWarning() << "plugin-native-editor FAILED: the editor window would "
                          "come up at" << got.width() << "x" << got.height()
                       << "- at least" << wantW << "x" << wantH << "was required."
                       << "A window sized from a plugin's 0x0 answer opens with "
                          "no area at all, which the user sees as the editor "
                          "never opening (QBX-219).";
            return { false, nullptr };
        }
    }
    return { true, nullptr };
}

void SPluginNativeEditorAction::writeXml( QDomElement &elem ) const
{
    if( !trackPath_.isEmpty() ) elem.setAttribute( "trackPath", trackPath_ );
    elem.setAttribute( "trackIndex", trackIndex_ );
    elem.setAttribute( "slotIndex", slotIndex_ );
    elem.setAttribute( "action", action_ );
    elem.setAttribute( "expectOpen", expectOpen_ );
    if( !minContainerAtLeast_.isEmpty() )
        elem.setAttribute( "minContainerAtLeast", minContainerAtLeast_ );
    if( !windowSizeAtLeast_.isEmpty() )
        elem.setAttribute( "windowSizeAtLeast", windowSizeAtLeast_ );
}

bool SPluginNativeEditorAction::readXml( const QDomElement &elem, int )
{
    trackPath_  = elem.attribute( "trackPath" );
    trackIndex_ = elem.attribute( "trackIndex", "0" ).toInt();
    slotIndex_  = elem.attribute( "slotIndex", "0" ).toInt();
    action_     = elem.attribute( "action", "open" );
    expectOpen_ = elem.attribute( "expectOpen", "1" ).toInt();
    minContainerAtLeast_ = elem.attribute( "minContainerAtLeast" );
    windowSizeAtLeast_   = elem.attribute( "windowSizeAtLeast" );
    return true;
}

static const bool s_reg_pluginnativeeditor =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "plugin-native-editor" ),
          [] { return new SPluginNativeEditorAction; } ),
      true );

// --- assert-editor-restore-plan (QBX-244) ----------------------------------

SApplyResult SAssertEditorRestorePlanAction::apply( SProject *project )
{
    const QStringList plan = SPluginNativeEditor::restorePlan( project );
    const QString desc = plan.join( QLatin1Char( ';' ) );
    // Logged always, so a case can read the plan it is about to pin.
    qWarning().noquote() << "assert-editor-restore-plan: plan" << desc;
    if( count_ >= 0 && plan.size() != count_ ) {
        qWarning().noquote() << "assert-editor-restore-plan FAILED: expected"
                             << count_ << "entries, got" << plan.size()
                             << "(" << desc << ")";
        return { false, nullptr };
    }
    if( !contains_.isEmpty() && !desc.contains( contains_ ) ) {
        qWarning().noquote() << "assert-editor-restore-plan FAILED: plan" << desc
                             << "lacks" << contains_;
        return { false, nullptr };
    }
    if( !absent_.isEmpty() && desc.contains( absent_ ) ) {
        qWarning().noquote() << "assert-editor-restore-plan FAILED: plan" << desc
                             << "unexpectedly contains" << absent_;
        return { false, nullptr };
    }
    return { true, nullptr };
}

void SAssertEditorRestorePlanAction::writeXml( QDomElement &elem ) const
{
    if( !contains_.isEmpty() ) elem.setAttribute( "contains", contains_ );
    if( !absent_.isEmpty() )   elem.setAttribute( "absent", absent_ );
    elem.setAttribute( "count", count_ );
}

bool SAssertEditorRestorePlanAction::readXml( const QDomElement &elem, int )
{
    contains_ = elem.attribute( "contains" );
    absent_   = elem.attribute( "absent" );
    count_    = elem.attribute( "count", "-1" ).toInt();
    return true;
}

static const bool s_reg_asserteditorrestoreplan =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "assert-editor-restore-plan" ),
          [] { return new SAssertEditorRestorePlanAction; } ),
      true );

// --- plugin-generic-editor -------------------------------------------------

SApplyResult SPluginGenericEditorAction::apply( SProject *project )
{
    STrack *track = trackPath_.isEmpty() ? trackAt( project, pathRoot_, trackIndex_ )
                                         : trackAtPath( project, pathRoot_, trackPath_ );
    if( !track ) {
        qWarning() << "plugin-generic-editor: no track"
                   << ( trackPath_.isEmpty() ? QString::number( trackIndex_ )
                                             : trackPath_ );
        return { false, nullptr };
    }
    SPluginChain *chain = track->getPluginChain();
    SPluginSlot  *slot  = chain ? chain->getSlotAt( slotIndex_ ) : nullptr;
    if( !slot ) {
        qWarning() << "plugin-generic-editor: no slot" << slotIndex_;
        return { false, nullptr };
    }

    if( action_ == QLatin1String( "open-via-strip" ) ) {
        // Same caveat as plugin-native-editor's own "open-via-strip": the
        // throwaway strip must be parented to the REAL main window, or its
        // own window() resolves to itself and the fix's
        // `parentForPosition->window()` climb (inside ensureParamEditor(),
        // via `window()` on the strip) lands right back on the strip.
        SMainWindow *host = mainWindowForStrip_();
        if( !host ) {
            qWarning() << "plugin-generic-editor open-via-strip: no main"
                          " window to parent the throwaway strip to";
            return { false, nullptr };
        }
        auto strip = std::make_unique<SPluginEffectStrip>( track, host );
        strip->ensureGenericEditorForTest( slotIndex_ );
        strip.reset();
    } else if( action_ == QLatin1String( "assert" ) ) {
        // Opens and closes nothing.
    } else if( action_ == QLatin1String( "close" ) ) {
        SPluginEffectStrip::closeGenericEditorFor( slot );
        // WA_DeleteOnClose only POSTS the deletion; drain it so the check
        // below means "it is gone", not "it has been asked to go".
        QCoreApplication::sendPostedEvents( nullptr, QEvent::DeferredDelete );
    } else {
        qWarning() << "plugin-generic-editor: action must be "
                      "open-via-strip|close|assert, got" << action_;
        return { false, nullptr };
    }

    const bool open = SPluginEffectStrip::isGenericEditorOpenFor( slot );
    if( open != ( expectOpen_ != 0 ) ) {
        qWarning() << "plugin-generic-editor FAILED: after" << action_
                   << "the slot's generic editor is" << ( open ? "open" : "closed" )
                   << "expected" << ( expectOpen_ ? "open" : "closed" );
        return { false, nullptr };
    }
    return { true, nullptr };
}

void SPluginGenericEditorAction::writeXml( QDomElement &elem ) const
{
    if( !trackPath_.isEmpty() ) elem.setAttribute( "trackPath", trackPath_ );
    elem.setAttribute( "trackIndex", trackIndex_ );
    elem.setAttribute( "slotIndex", slotIndex_ );
    elem.setAttribute( "action", action_ );
    elem.setAttribute( "expectOpen", expectOpen_ );
}

bool SPluginGenericEditorAction::readXml( const QDomElement &elem, int )
{
    trackPath_  = elem.attribute( "trackPath" );
    trackIndex_ = elem.attribute( "trackIndex", "0" ).toInt();
    slotIndex_  = elem.attribute( "slotIndex", "0" ).toInt();
    action_     = elem.attribute( "action", "open-via-strip" );
    expectOpen_ = elem.attribute( "expectOpen", "1" ).toInt();
    return true;
}

static const bool s_reg_plugingenericeditor =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "plugin-generic-editor" ),
          [] { return new SPluginGenericEditorAction; } ),
      true );

static const bool s_reg_assertplugineditorkind =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "assert-plugin-editor-kind" ),
          [] { return new SAssertPluginEditorKindAction; } ),
      true );

static const bool s_reg_assertinstrumentslot =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "assert-instrument-slot" ),
          [] { return new SAssertInstrumentSlotAction; } ),
      true );

static const bool s_reg_assertpluginstrip =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "assert-plugin-strip" ),
          [] { return new SAssertPluginStripAction; } ),
      true );

static const bool s_reg_plugineditorsetparam =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "plugin-editor-set-param" ),
          [] { return new SPluginEditorSetParamAction; } ),
      true );

// --------------------------------------------------------------------------
// assert-plugin-browser (QBX-78)
// --------------------------------------------------------------------------

namespace {

SPluginBrowserDialog::Kind browserKind( const QString &name )
{
    if( name == QLatin1String( "instruments" ) )
        return SPluginBrowserDialog::Kind::Instruments;
    if( name == QLatin1String( "effects" ) )
        return SPluginBrowserDialog::Kind::Effects;
    return SPluginBrowserDialog::Kind::All;
}

// SOpt::PluginBrowserFormat is the USER'S preference, and selecting a format in
// the browser persists it by design. Restoring it is therefore part of the
// verb, not of the case: ~Guard runs on every path out of apply(), including
// the early returns a failed assertion takes. The key is restored to ABSENT
// when it was absent, so a developer who never used the filter does not acquire
// the key from having run the suite.
class BrowserFormatGuard {
public:
    BrowserFormatGuard()
        : had_( SSettings::instance().contains(
              QString::fromLatin1( SOpt::PluginBrowserFormat ) ) ),
          was_( SSettings::instance().pluginBrowserFormat() )
    {
    }
    ~BrowserFormatGuard()
    {
        if( had_ ) SSettings::instance().setPluginBrowserFormat( was_ );
        else       SSettings::instance().remove(
                       QString::fromLatin1( SOpt::PluginBrowserFormat ) );
    }

private:
    bool    had_;
    QString was_;
};

}  // namespace

SApplyResult SAssertPluginBrowserAction::apply( SProject * )
{
    if( contains_.isEmpty() && absent_.isEmpty() ) {
        qWarning() << "assert-plugin-browser: needs a contains= or an absent=";
        return { false, nullptr };
    }

    const BrowserFormatGuard guard;

    // Parentless and NEVER shown: a shown dialog in a qxa run would appear on
    // the developer's screen on Windows, and a modal one would hang the script.
    // The constructor does the whole job under test -- populate, build the
    // Format combo, restore the remembered value, filter.
    auto build = [this]( const QString &spec ) {
        auto dlg = std::make_unique<SPluginBrowserDialog>(
            nullptr, browserKind( kind_ ) );
        if( !spec.isEmpty() ) dlg->setPluginsForTest( spec );
        if( !filter_.isEmpty() ) {
            // The REAL Filter box, so textChanged() drives the production slot
            // rather than this verb re-deciding what a filter means.
            if( QLineEdit *edit = dlg->findChild<QLineEdit *>() )
                edit->setText( filter_ );
        }
        return dlg;
    };

    auto dlg = build( plugins_ );

    if( hasFormat_ ) {
        const QString raw = ( format_ == QLatin1String( "all" ) ) ? QString()
                                                                  : format_;
        const bool ok = dlg->selectFormat( raw );
        if( ok != ( expectSelect_ != 0 ) ) {
            qWarning() << "assert-plugin-browser FAILED: selecting format"
                       << format_ << ( ok ? "succeeded" : "did not succeed" )
                       << "-- expected the opposite; the browser is"
                       << dlg->describeBrowser();
            return { false, nullptr };
        }
    }

    if( reopen_ ) {
        // The round trip: the first dialog persisted whatever was selected, and
        // a SECOND browser must open on it without being told. Built after the
        // first is destroyed, exactly as a user's next "+ Add Effect" does.
        dlg.reset();
        dlg = build( reopenPlugins_.isEmpty() ? plugins_ : reopenPlugins_ );
    }

    const QString desc = dlg->describeBrowser();

    if( hasStored_ ) {
        const QString want = ( stored_ == QLatin1String( "all" ) ) ? QString()
                                                                   : stored_;
        const QString got = SSettings::instance().pluginBrowserFormat();
        if( got != want ) {
            qWarning() << "assert-plugin-browser FAILED: the remembered format"
                       << "is" << ( got.isEmpty() ? QStringLiteral( "(All)" )
                                                  : got )
                       << "-- expected" << stored_ << "; the browser is" << desc;
            return { false, nullptr };
        }
    }

    if( !contains_.isEmpty() && !desc.contains( contains_ ) ) {
        qWarning() << "assert-plugin-browser FAILED: does not contain"
                   << contains_ << "; it is" << desc;
        return { false, nullptr };
    }
    if( !absent_.isEmpty() && desc.contains( absent_ ) ) {
        qWarning() << "assert-plugin-browser FAILED: unexpectedly contains"
                   << absent_ << "; it is" << desc;
        return { false, nullptr };
    }

    return { true, nullptr };   // an assertion has nothing to undo
}

void SAssertPluginBrowserAction::writeXml( QDomElement &elem ) const
{
    if( !plugins_.isEmpty() ) elem.setAttribute( "plugins", plugins_ );
    elem.setAttribute( "kind", kind_ );
    if( !filter_.isEmpty() ) elem.setAttribute( "filter", filter_ );
    if( hasFormat_ ) elem.setAttribute( "format", format_ );
    elem.setAttribute( "expectSelect", expectSelect_ );
    elem.setAttribute( "reopen", reopen_ );
    if( !reopenPlugins_.isEmpty() )
        elem.setAttribute( "reopenPlugins", reopenPlugins_ );
    if( hasStored_ ) elem.setAttribute( "stored", stored_ );
    elem.setAttribute( "contains", contains_ );
    elem.setAttribute( "absent", absent_ );
}

bool SAssertPluginBrowserAction::readXml( const QDomElement &elem, int )
{
    plugins_      = elem.attribute( "plugins" );
    kind_         = elem.attribute( "kind", "all" );
    filter_       = elem.attribute( "filter" );
    hasFormat_    = elem.hasAttribute( "format" );
    format_       = elem.attribute( "format" );
    expectSelect_ = elem.attribute( "expectSelect", "1" ).toInt();
    reopen_       = elem.attribute( "reopen", "0" ).toInt();
    reopenPlugins_ = elem.attribute( "reopenPlugins" );
    hasStored_    = elem.hasAttribute( "stored" );
    stored_       = elem.attribute( "stored" );
    contains_     = elem.attribute( "contains" );
    absent_       = elem.attribute( "absent" );
    return true;
}

static const bool s_reg_assertpluginbrowser =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "assert-plugin-browser" ),
          [] { return new SAssertPluginBrowserAction; } ),
      true );

// --- the Edit toggle's activation history (QBX-208) -------------------------

namespace {

// Write an activation history into spluginedittoggle, relative to NOW, from
// "who@ms,who@ms" (oldest first): who = editor (the slot's open editor
// window), main (the main window), none (another application). ms is the
// offset from the gesture's press, so negative. This is the INPUT the
// focusWindowChanged handler writes in a real session -- nothing else of the
// rule is stood in for. False on a malformed list or an `editor` entry for a
// slot with no open editor.
bool writeActivationHistory_( const QString &spec, SPluginSlot *slot )
{
    if( spec.trimmed().isEmpty() ) return true;
    const std::int64_t now = spluginedittoggle::nowMs();
    for( const QString &part : spec.split( QLatin1Char( ',' ), Qt::SkipEmptyParts ) ) {
        const QStringList kv = part.trimmed().split( QLatin1Char( '@' ) );
        bool ok = false;
        const std::int64_t at = kv.size() == 2 ? kv[ 1 ].toLongLong( &ok ) : 0;
        if( !ok ) {
            qWarning() << "activation: malformed entry" << part << "(want who@ms)";
            return false;
        }
        QWidget *w = nullptr;
        if( kv[ 0 ] == QLatin1String( "editor" ) ) {
            w = SPluginEffectStrip::openEditorWindowFor( slot );
            if( !w ) {
                qWarning() << "activation: `editor` named, but the slot has no open editor";
                return false;
            }
        } else if( kv[ 0 ] == QLatin1String( "main" ) ) {
            w = mainWindowForStrip_();
        } else if( kv[ 0 ] != QLatin1String( "none" ) ) {
            qWarning() << "activation: who must be editor|main|none, got" << kv[ 0 ];
            return false;
        }
        spluginedittoggle::noteActivation( w, now + at );
    }
    return true;
}

SPluginSlot *slotOf_( STrack *track, int slotIndex )
{
    SPluginChain *chain = track ? track->getPluginChain() : nullptr;
    return chain ? chain->getSlotAt( slotIndex ) : nullptr;
}

}  // namespace

// --- plugin-row-command ----------------------------------------------------

SApplyResult SPluginRowCommandAction::apply( SProject *project )
{
    STrack *track = trackPath_.isEmpty() ? trackAt( project, pathRoot_, trackIndex_ )
                                         : trackAtPath( project, pathRoot_, trackPath_ );
    if( !track ) {
        qWarning() << "plugin-row-command: no track"
                   << ( trackPath_.isEmpty() ? QString::number( trackIndex_ )
                                             : trackPath_ );
        return { false, nullptr };
    }

    // PARENTED TO THE REAL MAIN WINDOW, with the same caveat
    // plugin-generic-editor's "open-via-strip" records: `edit` opens the
    // generic editor as a child of `strip->window()`, and a PARENTLESS strip
    // IS its own window() -- the dialog would then be a Qt child of a strip
    // this verb is about to destroy, and the registry read that follows would
    // report nothing open for a reason that has nothing to do with the
    // gesture under test.
    SMainWindow *host = mainWindowForStrip_();
    if( !host ) {
        qWarning() << "plugin-row-command: no main window to parent the"
                      " throwaway strip to";
        return { false, nullptr };
    }

    auto strip = std::make_unique<SPluginEffectStrip>( track, host );
    // The MIXER's mount applies compact after construction; so does this.
    strip->setCompact( compact_ != 0 );

    // The history the gesture's press will read (QBX-208), written last so
    // nothing runs between it and the press.
    if( !writeActivationHistory_( activation_, slotOf_( track, slotIndex_ ) ) )
        return { false, nullptr };

    bool ok = false;
    if( gesture_ == QLatin1String( "double-click" ) ) {
        ok = strip->driveRowDoubleClick( slotIndex_ );
    } else if( gesture_ == QLatin1String( "button" ) ) {
        // A real press and release on the row's Edit button: refused on the
        // compact row, which hides it.
        ok = strip->driveEditButton( slotIndex_ );
    } else if( gesture_ == QLatin1String( "menu" ) ) {
        // A context-menu gesture BEGINS with the right-press on the row
        // (QBX-208): that press is what the Edit toggle reads.
        strip->driveRowRightPress( slotIndex_ );
        if( command_.isEmpty() ) {
            qWarning() << "plugin-row-command: gesture=menu needs a command"
                          " (edit|bypass|reload|remove)";
            return { false, nullptr };
        }
        // Through the MENU's own item, not straight into runRowCommand():
        // triggerRowMenuItem() builds the menu the right-click builds, wires
        // it the same way and triggers the named item, so the QAction ->
        // command connection is on the path too. Everything exec() adds (the
        // modal loop, the accept) is what no headless case can reach.
        ok = strip->triggerRowMenuItem( slotIndex_, command_ );
    } else {
        qWarning() << "plugin-row-command: gesture must be menu|double-click|button,"
                      " got" << gesture_;
        return { false, nullptr };
    }

    // AN EDIT MAY HAVE CLOSED A WINDOW (QBX-208's toggle). The native and the
    // generic dialogs are WA_DeleteOnClose, so close() only POSTS the deletion
    // and their registries say "open" until it runs; a --test-case run does
    // not deliver it by itself. Drain exactly that, as plugin-native-editor's
    // own `close` does, so the next verb sees what a user's next click would.
    const bool reachesEdit = gesture_ != QLatin1String( "menu" ) ||
                             command_ == QLatin1String( "edit" );
    if( reachesEdit )
        QCoreApplication::sendPostedEvents( nullptr, QEvent::DeferredDelete );

    // The strip goes before the check, deliberately: everything this verb
    // claims has to outlive it -- the model for bypass/remove/reload, the
    // module-level editor registry for edit (CONTRACT inv. 7).
    strip.reset();

    if( ok != ( expect_ != 0 ) ) {
        qWarning() << "plugin-row-command FAILED:" << gesture_ << command_
                   << "on row" << slotIndex_ << "returned" << ok
                   << "expected" << ( expect_ != 0 );
        return { false, nullptr };
    }
    return { true, nullptr };   // a gesture seam has nothing of its own to undo
}

void SPluginRowCommandAction::writeXml( QDomElement &elem ) const
{
    if( !trackPath_.isEmpty() ) elem.setAttribute( "trackPath", trackPath_ );
    elem.setAttribute( "trackIndex", trackIndex_ );
    elem.setAttribute( "slotIndex", slotIndex_ );
    elem.setAttribute( "command", command_ );
    elem.setAttribute( "gesture", gesture_ );
    elem.setAttribute( "compact", compact_ );
    elem.setAttribute( "expect", expect_ );
    if( !activation_.isEmpty() ) elem.setAttribute( "activation", activation_ );
}

bool SPluginRowCommandAction::readXml( const QDomElement &elem, int /*version*/ )
{
    trackPath_  = elem.attribute( "trackPath" );
    trackIndex_ = elem.attribute( "trackIndex", "0" ).toInt();
    slotIndex_  = elem.attribute( "slotIndex", "0" ).toInt();
    command_    = elem.attribute( "command" );
    gesture_    = elem.attribute( "gesture", "menu" );
    compact_    = elem.attribute( "compact", "1" ).toInt();
    expect_     = elem.attribute( "expect", "1" ).toInt();
    activation_ = elem.attribute( "activation" );
    return true;
}

static const bool s_reg_pluginrowcommand =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "plugin-row-command" ),
          [] { return new SPluginRowCommandAction; } ),
      true );

// --- plugin-strip-drag (QBX-225) ---------------------------------------------

SApplyResult SPluginStripDragAction::apply( SProject *project )
{
    // Each end by its OWN spelling, which is how the strip names a track too
    // (specOf): system lanes included, `$master` and `$send:<name>`.
    auto laneOf = [project]( const QString &spec ) -> STrack * {
        QString root;
        return dynamic_cast<STrack *>(
            project ? splacements::laneBySpec( project, spec, root ) : nullptr );
    };
    STrack *src = laneOf( trackPath_ );
    STrack *dst = destTrack_.isEmpty() ? src : laneOf( destTrack_ );
    if( !src || !dst ) {
        qWarning() << "plugin-strip-drag: no lane at" << ( src ? destTrack_ : trackPath_ );
        return { false, nullptr };
    }
    // Parented to the real main window, as plugin-row-command's strip is.
    SMainWindow *host = mainWindowForStrip_();
    if( !host ) {
        qWarning() << "plugin-strip-drag: no main window to parent the strips to";
        return { false, nullptr };
    }
    auto from = std::make_unique<SPluginEffectStrip>( src, host );
    from->setCompact( compact_ != 0 );
    std::unique_ptr<SPluginEffectStrip> other;
    SPluginEffectStrip *to = from.get();
    if( dst != src ) {
        other = std::make_unique<SPluginEffectStrip>( dst, host );
        other->setCompact( compact_ != 0 );
        to = other.get();
    }

    const bool ok = from->driveRowDrag( slotIndex_, to, destSlot_, copy_ != 0 );
    // The rows a drop rebuilt were deleteLater()'d; deliver that before the
    // strips go, so nothing outlives them by accident.
    QCoreApplication::sendPostedEvents( nullptr, QEvent::DeferredDelete );
    other.reset();
    from.reset();

    if( ok != ( expect_ != 0 ) ) {
        qWarning() << "plugin-strip-drag FAILED: drag of" << trackPath_ << "row" << slotIndex_
                   << "onto" << ( destTrack_.isEmpty() ? trackPath_ : destTrack_ )
                   << "row" << destSlot_ << ( copy_ ? "(copy)" : "(move)")
                   << "was accepted:" << ok << "expected" << ( expect_ != 0 );
        return { false, nullptr };
    }
    return { true, nullptr };   // the verb the drop submitted is its own undo entry
}

void SPluginStripDragAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", trackPath_ );
    elem.setAttribute( "slotIndex", slotIndex_ );
    if( !destTrack_.isEmpty() ) elem.setAttribute( "destTrack", destTrack_ );
    elem.setAttribute( "destSlot", destSlot_ );
    elem.setAttribute( "copy", copy_ );
    elem.setAttribute( "compact", compact_ );
    elem.setAttribute( "expect", expect_ );
}

bool SPluginStripDragAction::readXml( const QDomElement &elem, int /*version*/ )
{
    trackPath_ = elem.attribute( "trackPath" );
    slotIndex_ = elem.attribute( "slotIndex", "0" ).toInt();
    destTrack_ = elem.attribute( "destTrack" );
    destSlot_  = elem.attribute( "destSlot", "-1" ).toInt();
    copy_      = elem.attribute( "copy", "0" ).toInt();
    compact_   = elem.attribute( "compact", "0" ).toInt();
    expect_    = elem.attribute( "expect", "1" ).toInt();
    return !trackPath_.isEmpty();
}

static const bool s_reg_pluginstripdrag =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "plugin-strip-drag" ),
          [] { return new SPluginStripDragAction; } ),
      true );

// --- assert-plugin-edit-toggle (QBX-208) -----------------------------------

SApplyResult SAssertPluginEditToggleAction::apply( SProject *project )
{
    STrack *track = trackPath_.isEmpty() ? trackAt( project, pathRoot_, trackIndex_ )
                                         : trackAtPath( project, pathRoot_, trackPath_ );
    if( !track ) {
        qWarning() << "assert-plugin-edit-toggle: no track";
        return { false, nullptr };
    }
    SMainWindow *host = mainWindowForStrip_();
    if( !host ) {
        qWarning() << "assert-plugin-edit-toggle: no main window";
        return { false, nullptr };
    }
    auto strip = std::make_unique<SPluginEffectStrip>( track, host );
    if( !writeActivationHistory_( activation_, slotOf_( track, slotIndex_ ) ) )
        return { false, nullptr };
    const QString got = strip->describeEditToggle( slotIndex_ );
    if( got.isEmpty() ) {
        qWarning() << "assert-plugin-edit-toggle: no slot" << slotIndex_;
        return { false, nullptr };
    }
    if( !contains_.isEmpty() && !got.contains( contains_ ) ) {
        qWarning() << "assert-plugin-edit-toggle FAILED: expected" << contains_
                   << "in" << got;
        return { false, nullptr };
    }
    if( !absent_.isEmpty() && got.contains( absent_ ) ) {
        qWarning() << "assert-plugin-edit-toggle FAILED:" << absent_
                   << "must be absent from" << got;
        return { false, nullptr };
    }
    qInfo() << "assert-plugin-edit-toggle OK:" << got;
    return { true, nullptr };
}

void SAssertPluginEditToggleAction::writeXml( QDomElement &elem ) const
{
    if( !trackPath_.isEmpty() ) elem.setAttribute( "trackPath", trackPath_ );
    elem.setAttribute( "trackIndex", trackIndex_ );
    elem.setAttribute( "slotIndex", slotIndex_ );
    if( !activation_.isEmpty() ) elem.setAttribute( "activation", activation_ );
    if( !contains_.isEmpty() ) elem.setAttribute( "contains", contains_ );
    if( !absent_.isEmpty() ) elem.setAttribute( "absent", absent_ );
}

bool SAssertPluginEditToggleAction::readXml( const QDomElement &elem, int /*version*/ )
{
    trackPath_  = elem.attribute( "trackPath" );
    trackIndex_ = elem.attribute( "trackIndex", "0" ).toInt();
    slotIndex_  = elem.attribute( "slotIndex", "0" ).toInt();
    activation_ = elem.attribute( "activation" );
    contains_   = elem.attribute( "contains" );
    absent_     = elem.attribute( "absent" );
    return true;
}

static const bool s_reg_assertplugineditoggle =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "assert-plugin-edit-toggle" ),
          [] { return new SAssertPluginEditToggleAction; } ),
      true );

// --- simulate-plugin-scan (QBX-302) -----------------------------------------

SApplyResult SSimulatePluginScanAction::apply( SProject * /*project*/ )
{
    if( origin_ != QLatin1String( "startup" ) && origin_ != QLatin1String( "rescan" ) ) {
        qWarning() << "simulate-plugin-scan: origin must be startup or rescan, not"
                   << origin_;
        return { false, nullptr };
    }
    QList<SApplication::ScannedPluginForTest> found;
    for( const Found &f : found_ ) {
        SApplication::ScannedPluginForTest p;
        p.format = f.format; p.uid = f.uid; p.name = f.name; p.vendor = f.vendor;
        p.path = f.path; p.nIn = f.nIn; p.nOut = f.nOut;
        p.isInstrument = f.isInstrument;
        found.append( p );
    }
    SApplication::app().simulatePluginScanForTest(
        origin_ == QLatin1String( "startup" ), found );
    return { true, nullptr };
}

void SSimulatePluginScanAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "origin", origin_ );
    QDomDocument doc = elem.ownerDocument();
    for( const Found &f : found_ ) {
        QDomElement c = doc.createElement( "plugin" );
        c.setAttribute( "format", f.format );
        c.setAttribute( "uid", f.uid );
        c.setAttribute( "name", f.name );
        c.setAttribute( "vendor", f.vendor );
        c.setAttribute( "path", f.path );
        c.setAttribute( "nIn", f.nIn );
        c.setAttribute( "nOut", f.nOut );
        c.setAttribute( "isInstrument", f.isInstrument ? "true" : "false" );
        elem.appendChild( c );
    }
}

bool SSimulatePluginScanAction::readXml( const QDomElement &elem, int /*version*/ )
{
    origin_ = elem.attribute( "origin", "rescan" );
    found_.clear();
    for( QDomElement c = elem.firstChildElement( "plugin" ); !c.isNull();
         c = c.nextSiblingElement( "plugin" ) ) {
        Found f;
        f.format = c.attribute( "format" );
        f.uid    = c.attribute( "uid" );
        f.name   = c.attribute( "name" );
        f.vendor = c.attribute( "vendor" );
        f.path   = c.attribute( "path" );
        f.nIn    = c.attribute( "nIn", "2" ).toInt();
        f.nOut   = c.attribute( "nOut", "2" ).toInt();
        f.isInstrument = c.attribute( "isInstrument", "false" ) == QLatin1String( "true" );
        if( f.uid.isEmpty() ) return false;
        found_.append( f );
    }
    return true;
}

static const bool s_reg_simulatepluginscan =
    ( SActionRegistry::instance().registerType(
          QStringLiteral( "simulate-plugin-scan" ),
          [] { return new SSimulatePluginScanAction; } ),
      true );
