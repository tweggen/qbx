#include "app/pluginui/spluginnativeeditor.h"
#include "app/pluginui/spluginappeditors.h"

#include "app/model/splacements.h"
#include "app/model/slink.h"
#include "app/model/sobjectpath.h"
#include "app/model/sproject.h"
#include "app/objects/track/spluginchain.h"
#include "app/objects/track/spluginslot.h"
#include "app/objects/track/strack.h"
#include "app/objects/track/ssetpluginparamaction.h"
#include "app/shell/sapplication.h"
#include "app/shell/sautomationrecorder.h"
#include "app/shell/ssettings.h"
#include "tw/core/twlog.h"
#include "tw/plugins/twplugin.h"
#include "tw/plugins/twpluginslotproc.h"

#include <QCloseEvent>
#include <QGuiApplication>
#include <QResizeEvent>
#include <QScreen>
#include <QShowEvent>
#include <QTimer>
#include <QtNumeric>
#include <QVBoxLayout>
#include <QWidget>
#include <QWindow>

#include <algorithm>
#include <map>
#include <QPair>
#include <QStringList>

namespace {

// ~30 Hz, the same cadence SApplication::meterTick runs at and for the same
// reason: it is fast enough that a plugin-initiated resize does not visibly lag,
// and slow enough that draining a queue costs nothing.
constexpr int kPollMs = 33;

// One registry for the whole application, deliberately NOT owned by the FX strip
// (see the header). A QPointer per entry because the dialogs are
// WA_DeleteOnClose: an entry goes null by itself when the user closes a window,
// and nothing has to be unregistered from a destructor.
QHash<SPluginSlot *, QPointer<SPluginNativeEditor> > &registry()
{
    static QHash<SPluginSlot *, QPointer<SPluginNativeEditor> > r;
    return r;
}

// The last size, in Qt's logical units, that each plugin (by pluginKey()) gave
// an answer worth keeping for. QBX-219: a plugin may answer 0x0 on a later
// attach of the SAME instance -- every iPlug2 build on this box does, from its
// second set_parent() on -- and this is what the window falls back to. In
// memory rather than SSettings because it must work for a window that was
// never mapped (a headless open stores no geometry, see shown_).
QHash<QString, QSize> &lastGoodSizes()
{
    static QHash<QString, QSize> s;
    return s;
}

// What a window gets when the plugin has no size to give and nothing better is
// known. Only reachable for a plugin that answers 0x0 on its very FIRST attach
// on a box that has never stored a geometry for it.
constexpr int kNoAnswerWidth  = 640;
constexpr int kNoAnswerHeight = 480;

audio::twPlugin *livePluginOf( SPluginSlot *slot )
{
    if( !slot ) return nullptr;
    const auto &proc = slot->getProcessor();
    // Bus 0's instance is the representative, exactly as SPluginParamEditor
    // reads it. Under DualMono there are N instances and only this one gets an
    // editor; the fan-out to the rest happens because every edit is committed
    // through SSetPluginParamAction, which writes all of them.
    return proc ? proc->plugin() : nullptr;
}

// A native window's handle, tagged for the ABI. Qt gives us a WId; what that
// integer MEANS is per-platform and the enum is how the engine finds out.
audio::twEditorHandle handleOf( QWidget *w )
{
    audio::twEditorHandle h;
    if( !w ) return h;
    const WId id = w->winId();   // forces a native window (WA_NativeWindow)
    if( !id ) return h;

#if defined( Q_OS_WIN )
    h.api = audio::twEditorApi::Win32Hwnd;
#elif defined( Q_OS_MACOS )
    h.api = audio::twEditorApi::MacNSView;
#else
    h.api = audio::twEditorApi::X11Window;
#endif
    h.handle = reinterpret_cast<void *>( id );
    return h;
}

}  // namespace

// --- construction -------------------------------------------------------------

SPluginNativeEditor::SPluginNativeEditor( STrack *track, SPluginSlot *slot,
                                          QWidget *parent )
    // Climb to the durable TOP-LEVEL ancestor rather than owning through
    // whatever transient widget the caller happened to pass (see the header:
    // this is the fix for the window dying on every FX-strip rebuild). A
    // window is its own window(); nullptr's window() is nullptr.
    : QDialog( parent ? parent->window() : nullptr ), track_( track ), slot_( slot )
{
    setAttribute( Qt::WA_DeleteOnClose );
    setWindowTitle( slot_ ? slot_->getDescriptor().name.c_str() : "Plugin" );

    // No margins anywhere: the plugin's window must sit flush in the dialog, or
    // the size it asked for is not the size it gets.
    auto *lay = new QVBoxLayout( this );
    lay->setContentsMargins( 0, 0, 0, 0 );
    lay->setSpacing( 0 );

    container_ = new QWidget( this );
    // The load-bearing attribute. Without it the QWidget is a lightweight
    // Qt-internal rectangle with no platform window, winId() forces one anyway,
    // and the two disagree about geometry in ways that show up as a plugin drawn
    // at the wrong offset.
    container_->setAttribute( Qt::WA_NativeWindow );
    container_->setAttribute( Qt::WA_DontCreateNativeAncestors );
    lay->addWidget( container_ );

    pollTimer_ = new QTimer( this );
    pollTimer_->setInterval( kPollMs );
    connect( pollTimer_, &QTimer::timeout, this, &SPluginNativeEditor::onPoll );

    // The slot dying closes the window. Same rule the generic editor follows
    // (splugineffectstrip.cpp) and the reason remove-plugin does not leave a
    // window addressing freed memory.
    //
    // slotDestroying(), NOT QObject::destroyed() (fixed 2026-08-23, found
    // chasing a SIGSEGV reproduced by opening a native editor and never
    // closing it before project teardown): destroyed() fires from ~QObject(),
    // the BASE class, which runs strictly AFTER ~SPluginSlot()'s body and
    // every member -- proc_, and the live audio::twPlugin instance behind it
    // -- has already been torn down, so close() -> closeEvent() ->
    // editor_->detach() reached a dangling extension pointer. slotDestroying()
    // is emitted first, while the slot and its plugin are still fully alive.
    if( slot_ ) {
        connect( slot_, &SPluginSlot::slotDestroying, this, &QDialog::close );
        // A reload REPLACES every twPlugin instance (plugins/CONTRACT.md inv.
        // 18), so the view we hold points at a controller that is gone. There is
        // nothing to re-attach to in place: close, and let the user reopen.
        connect( slot_, &SPluginSlot::pluginReloaded, this, [this]() {
            TW_LOGI( "pluginui", "native editor closing: its plugin was reloaded" );
            close();
        } );
    }
}

SPluginNativeEditor::~SPluginNativeEditor()
{
    // ORDER IS THE CONTRACT (twplugineditor.h): stop polling, detach, destroy the
    // editor — and all of it before the plugin can be torn down. The plugin logs
    // an error if an editor outlives it, which is how a violation of this would
    // announce itself rather than becoming a rare crash.
    if( pollTimer_ ) pollTimer_->stop();
    if( editor_ ) {
        editor_->detach();
        editor_.reset();
    }
    registry().remove( slot_ );
}

// --- statics --------------------------------------------------------------

bool SPluginNativeEditor::isAvailableFor( SPluginSlot *slot )
{
    audio::twPlugin *p = livePluginOf( slot );
    return p && p->supportsNativeEditor();
}

bool SPluginNativeEditor::isOpenFor( SPluginSlot *slot )
{
    return registry().value( slot ).data() != nullptr;
}

QWidget *SPluginNativeEditor::windowFor( SPluginSlot *slot )
{
    return registry().value( slot ).data();
}

bool SPluginNativeEditor::isFloatingFor( SPluginSlot *slot )
{
    SPluginNativeEditor *w = registry().value( slot ).data();
    return w && w->isFloating();
}

void SPluginNativeEditor::closeFor( SPluginSlot *slot )
{
    if( SPluginNativeEditor *w = registry().value( slot ).data() )
        w->close();
}

QSize SPluginNativeEditor::containerMinimumSizeFor( SPluginSlot *slot )
{
    SPluginNativeEditor *w = registry().value( slot ).data();
    if( !w || !w->container_ ) return QSize();
    // minimumSize(), not minimumSizeHint(): the hint is what the widget would
    // LIKE, and what QBX-119 turns on is what the layout will actually let the
    // user do. setFixedSize() sets this too, so a non-resizable editor answers
    // its one legal size here rather than nothing.
    return w->container_->minimumSize();
}

namespace {

// Every track in the project, depth first. A folder's children are tracks in
// their own right and can hold plugins of their own.
void collectTracks( SObject *node, QList<STrack *> &out )
{
    if( !node ) return;
    for( SLink *lk : node->childLinks() ) {
        if( !lk ) continue;
        if( STrack *t = dynamic_cast<STrack *>( &lk->getSObject() ) ) {
            out.append( t );
            collectTracks( t, out );   // folders nest
        }
    }
}

// The divisor between the plugin's geometry units and Qt's logical geometry.
//
// ONE on macOS, and that is the whole fix: VST3 (iplugview.h:98-100) and CLAP
// (gui.h) both state cocoa geometry in LOGICAL units, which are already the
// units QWidget geometry is in, so there is nothing to convert. Windows and X11
// state theirs in physical pixels, so those divide by the device pixel ratio.
//
// A dpr of zero is not a scale; it is a widget that has no window yet. Treat it
// as 1 rather than dividing by it.
qreal pluginToHostScale( qreal dpr )
{
#if defined( Q_OS_MACOS )
    Q_UNUSED( dpr );
    return 1.0;
#else
    return dpr > 0.0 ? dpr : 1.0;
#endif
}

}  // namespace

// See the header for why this is public and static.
QRect SPluginNativeEditor::clampOntoAScreen( const QRect &want )
{
    if( want.width() <= 0 || want.height() <= 0 ) return QRect();

    // The screen the window's own centre lands on, which is the one the user
    // last had it on. screenAt() answers null for a point on no screen at all -
    // exactly the unplugged case - and the primary is then the honest fallback.
    const QScreen *scr = QGuiApplication::screenAt( want.center() );
    if( !scr ) scr = QGuiApplication::primaryScreen();
    if( !scr ) return want;   // no screens at all: nothing to clamp against

    const QRect avail = scr->availableGeometry();
    QRect       r     = want;

    // Never grow a window past the screen; a plugin that asked for 1600x1200 on
    // a 1366x768 laptop is better clipped by us than by the window manager.
    r.setWidth( qMin( r.width(), avail.width() ) );
    r.setHeight( qMin( r.height(), avail.height() ) );

    if( r.right() > avail.right() )   r.moveRight( avail.right() );
    if( r.bottom() > avail.bottom() ) r.moveBottom( avail.bottom() );
    if( r.left() < avail.left() )     r.moveLeft( avail.left() );
    if( r.top() < avail.top() )       r.moveTop( avail.top() );
    return r;
}

// See the header for why these two are public and static, and why macOS is an
// identity rather than a scale.
QSize SPluginNativeEditor::hostSizeFor( audio::twEditorSize native, qreal dpr )
{
    const qreal s = pluginToHostScale( dpr );
    return QSize( qRound( native.width / s ), qRound( native.height / s ) );
}

audio::twEditorSize SPluginNativeEditor::nativeSizeFor( QSize host, qreal dpr )
{
    const qreal s = pluginToHostScale( dpr );
    return audio::twEditorSize{ qRound( host.width() * s ),
                                qRound( host.height() * s ) };
}

// See the header for why a rejected scale is silence rather than 1.0.
// See the header for why these two are public and static.
QRect SPluginNativeEditor::restoredGeometry( const QRect &stored, bool resizable,
                                             const QSize &current )
{
    if( !stored.isValid() ) return QRect();
    // POSITION ALWAYS; SIZE ONLY IF THE PLUGIN CAN BE RESIZED. A fixed-size
    // editor has one correct size -- the one it just told us in attachPlugin()
    // -- and forcing a remembered one on it would clip its own drawing,
    // silently, for the rest of the session. Every VST3 installed on this box
    // reports canResize=no, so this is the common path rather than the exotic
    // one. The clamp sees the size the window will REALLY have, so a fixed-size
    // window is kept on screen at its own size, not at a remembered one.
    const QSize sz = ( resizable || !current.isValid() || current.isEmpty() )
                         ? stored.size() : current;
    return clampOntoAScreen( QRect( stored.topLeft(), sz ) );
}

QSize SPluginNativeEditor::sizeWithoutAnAnswer( const QSize &lastGood,
                                                const QSize &stored )
{
    if( lastGood.isValid() && !lastGood.isEmpty() ) return lastGood;
    if( stored.isValid() && !stored.isEmpty() )     return stored;
    return QSize( kNoAnswerWidth, kNoAnswerHeight );
}

QSize SPluginNativeEditor::windowSizeFor( SPluginSlot *slot )
{
    SPluginNativeEditor *w = registry().value( slot ).data();
    if( !w ) return QSize();
    // QWidget's own first-show rule (QWidgetPrivate::setVisible, Qt 6.11): a
    // window nothing has resized is adjustSize()d from its hint; one that has
    // been resized keeps its size.
    return w->testAttribute( Qt::WA_Resized ) ? w->size() : w->sizeHint();
}

bool SPluginNativeEditor::isSendableScale( qreal scale )
{
    // qIsFinite rejects both NaN and the infinities. A NaN would otherwise pass
    // every comparison-based guard written the obvious way round: `scale > 0.0`
    // is false for NaN, but so is `scale <= 0.0`, and a guard spelled as the
    // negation of the second lets it straight through.
    return qIsFinite( scale ) && scale > 0.0;
}

QString SPluginNativeEditor::pluginKey() const
{
    if( !slot_ ) return QString();
    const audio::twPluginDescriptor &d = slot_->getDescriptor();
    if( d.uid.empty() ) return QString();
    return QString::fromStdString( d.format ) + QStringLiteral( ":" ) +
           QString::fromStdString( d.uid );
}

void SPluginNativeEditor::restoreGeometryFromSettings()
{
    if( floating_ ) return;   // the plugin owns that window, not us
    const QString key = pluginKey();
    if( key.isEmpty() ) return;

    const QRect stored = SSettings::instance().pluginEditorGeometry( key );
    if( !stored.isValid() ) return;

    const QRect r = restoredGeometry( stored, editor_ && editor_->caps().resizable,
                                      size() );
    if( !r.isValid() ) return;

    // ALWAYS setGeometry(), NEVER move() (QBX-219). What saveGeometryToSettings()
    // stores is geometry(), the CLIENT rectangle; move() positions the FRAME.
    // Restoring a client position as a frame position put the window one title
    // bar lower -- 31 px on this box -- on every open, and every close saved the
    // lower position, so a fixed-size editor walked down the screen one reopen
    // at a time. setGeometry() takes the client rectangle, which is what was
    // stored. Which SIZE goes with it is restoredGeometry()'s rule.
    applyingResize_ = true;
    setGeometry( r );
    applyingResize_ = false;
}

void SPluginNativeEditor::saveGeometryToSettings() const
{
    // Only a window that was really on screen has a geometry worth keeping. A
    // headless open (showWindow = false) and a floating editor both have none,
    // and storing theirs would overwrite the user's real position.
    if( !shown_ || floating_ ) return;
    const QString key = pluginKey();
    if( key.isEmpty() ) return;
    SSettings::instance().setPluginEditorGeometry( key, geometry() );
}

namespace {

// EVERY ROOT'S TRACKS, each root once (QBX-244). A window left open on a
// track is a setting the file carries whichever root holds the track -- the
// master, an arrangement, or an asset fragment that holds lanes of its own --
// so the walk enumerates every root rootNamed() can resolve, in its order.
// The master was the only root until QBX-231 added the arrangements; the
// asset fragments were still missing.
QList<QPair<STrack *, SPluginSlot *>> restorableSlots( SProject *project )
{
    QList<QPair<STrack *, SPluginSlot *>> out;
    if( !project ) return out;

    QList<SObject *> roots;
    // check_root_resolution: master -- the walk enumerates EVERY root, and the master is the first of them
    roots.append( splacements::rootContainer( project ) );
    QList<QString> names = project->arrangementNames();
    QList<QString> assets = project->assetNames();
    std::sort( assets.begin(), assets.end() );   // a QHash's keys: fix the order
    names += assets;
    for( const QString &name : names ) {
        SObject *root = splacements::rootNamed( project, name );
        if( root && !roots.contains( root ) ) roots.append( root );
    }

    QList<STrack *> tracks;
    for( SObject *root : roots ) collectTracks( root, tracks );

    for( STrack *t : tracks ) {
        SPluginChain *chain = t ? t->getPluginChain() : nullptr;
        if( !chain ) continue;
        for( int i = 0; i < chain->getSlotCount(); ++i ) {
            SPluginSlot *slot = chain->getSlotAt( i );
            if( slot && slot->getEditorOpen() ) out.append( { t, slot } );
        }
    }
    return out;
}

}  // namespace

QStringList SPluginNativeEditor::restorePlan( SProject *project )
{
    QStringList out;
    for( const auto &ts : restorableSlots( project ) ) {
        SPluginChain *chain = ts.first->getPluginChain();
        int idx = -1;
        for( int i = 0; chain && i < chain->getSlotCount(); ++i )
            if( chain->getSlotAt( i ) == ts.second ) { idx = i; break; }
        out << splacements::specOf( project, ts.first ) + QLatin1Char( '/' )
                   + QString::number( idx );
    }
    return out;
}

void SPluginNativeEditor::restoreOpenEditors( SProject *project,
                                              QWidget *parentForPosition )
{
    if( !project ) return;
    // See the header: a qxa run uses the real platform plugin, so this would put
    // plugin windows on the developer's screen mid-suite. restorePlan() is the
    // headless view of the same walk.
    if( SApplication::app().isTestCaseMode() ) return;

    for( const auto &ts : restorableSlots( project ) ) {
        STrack *t = ts.first;
        SPluginSlot *slot = ts.second;
        // An app-side editor (QBX-279) restores through its own entry.
        if( spluginappeditors::hasEditorFor( slot ) ) {
            spluginappeditors::openFor( t, slot, parentForPosition, true );
            continue;
        }
        // openFor() re-asserts the flag on success. On FAILURE it is left
        // exactly as the file had it, on purpose: the plugin may be missing
        // on this machine and back on the next one, and silently clearing
        // the flag would lose the user's setting to a temporary condition.
        SPluginNativeEditor::openFor( t, slot, parentForPosition );
    }
}

SPluginNativeEditor *SPluginNativeEditor::openFor( STrack *track, SPluginSlot *slot,
                                                   QWidget *parentForPosition,
                                                   bool showWindow )
{
    if( !track || !slot ) return nullptr;

    // Already open: raise it rather than making a second one. Two views on one
    // instance is a lifetime problem the backend refuses anyway. Nothing to
    // re-point here — the address is derived at every commit.
    if( SPluginNativeEditor *existing = registry().value( slot ).data() ) {
        // A floating editor's window is the PLUGIN's, so there is nothing here
        // to raise; showing this one would put an empty rectangle beside it.
        //
        // ...and a HEADLESS re-open (showWindow = false) shows nothing either,
        // exactly as the first open did not (QBX-194). This branch used to
        // show() regardless, so a second headless open mapped the window: that
        // set shown_, and the close then stored a geometry no user chose into
        // the per-user INI -- qxa.plugin_native_editor_survives_strip wrote
        // `pluginui/editorGeometry/clap:tw.test.clap.gui` on every run, into
        // the developer's real smaragd.ini, and on a non-offscreen platform it
        // put the window on their desktop mid-suite.
        if( showWindow && !existing->isFloating() ) {
            existing->show();
            existing->raise();
            existing->activateWindow();
        }
        return existing;
    }

    if( !isAvailableFor( slot ) ) return nullptr;

    auto *w = new SPluginNativeEditor( track, slot, parentForPosition );
    if( !w->attachPlugin() ) {
        // Not a failure the user should see as an error: the generic editor is a
        // complete fallback and the caller opens it next.
        delete w;
        return nullptr;
    }

    registry().insert( slot, w );

    // D2: the flag travels in the project, so a save from here on says the
    // editor was open. Set BEFORE the show, so it is right even when the window
    // is opened headlessly and never mapped at all.
    slot->setEditorOpen( true );

    // ...and the geometry comes from SSettings, per user, clamped. After the
    // attach, because attachPlugin() has just sized the container to what the
    // plugin asked for, and this is allowed to override the position on top of
    // that.
    w->restoreGeometryFromSettings();

    // A floating editor has no content of ours to show; the plugin has already
    // put its own window on screen. This object stays alive, unshown, as the
    // poll pump and the registry entry.
    if( showWindow && !w->isFloating() ) {
        w->show();   // shown_ is set by showEvent(), which is also true for the
                     // already-open branch above
        w->raise();
    }
    return w;
}

// --- attach -------------------------------------------------------------------

bool SPluginNativeEditor::attachPlugin()
{
    audio::twPlugin *p = livePluginOf( slot_ );
    if( !p ) return false;

    // QBX-435: the state the pages were frozen from, taken before the plugin's
    // GUI exists - a mark can only come from that GUI.
    if( slot_ ) slot_->captureStateBaselineAtOpen();

    editor_ = p->createEditor();
    if( !editor_ ) return false;

    const audio::twEditorCaps caps = editor_->caps();

    // A plugin that needs a run loop we do not provide would open a window that
    // never repaints — worse than no window at all, because it looks like the
    // app hung. Refuse and fall back. (X11 only; M8.)
    if( caps.needsRunLoop ) {
        TW_LOGW( "pluginui",
                 "native editor declined: the plugin needs an X11 run loop, which "
                 "is not implemented yet (proposal 33 M8). Falling back to sliders." );
        editor_.reset();
        return false;
    }

    // Tell the plugin the monitor scale BEFORE attaching, so its first paint is
    // at the right size rather than being corrected afterwards -- but only when
    // there is a scale to tell it. NOTHING HAS BEEN MAPPED AT THIS POINT: this
    // runs from openFor() before show(), so devicePixelRatioF() can still answer
    // 0, and 0 is not a scale (QBX-119; isSendableScale()).
    if( caps.scalable ) {
        const qreal scale = devicePixelRatioF();
        if( isSendableScale( scale ) )
            editor_->setScale( scale );
        else
            TW_LOGW( "pluginui",
                     "native editor: not sending a scale of %f -- this window has "
                     "none yet, and the plugin's own default beats a made-up one",
                     (double)scale );
    }

    const audio::twEditorHandle h = handleOf( container_ );
    if( h.valid() && editor_->attach( h ) ) {
        resizeToPlugin( editor_->size() );
        pollTimer_->start();
        return true;
    }

    // D1: OFFER THE FLOATING FORM WHEN EMBEDDING FAILS, before giving up on the
    // plugin's own interface altogether. CLAP is the only format that has one —
    // gui.h names it as "sometimes the only option due to technical
    // limitations" — and a plugin that declares it usually means it. The
    // transient parent is the APPLICATION window rather than this dialog:
    // ours is never shown, and a plugin window kept above an invisible parent
    // is a plugin window with nothing keeping it above the app.
    if( editor_->caps().floating ) {
        QWidget *top = parentWidget() ? parentWidget()->window() : nullptr;
        if( editor_->attachFloating( handleOf( top ) ) ) {
            floating_ = true;
            TW_LOGI( "pluginui",
                     "native editor: embedding refused, using the plugin's own "
                     "floating window" );
            pollTimer_->start();
            return true;
        }
    }

    editor_.reset();
    return false;
}

// --- geometry -----------------------------------------------------------------

void SPluginNativeEditor::resizeToPlugin( audio::twEditorSize native )
{
    // Nothing of ours has that size: the plugin owns its floating window and
    // sizes it itself. Resizing this hidden dialog would be a no-op with a
    // layout pass attached.
    if( floating_ ) return;

    // A PLUGIN WITH NO SIZE TO GIVE DOES NOT GET A 0x0 WINDOW (QBX-219). This
    // used to be a bare `return`, which is harmless for a window that already
    // has a size -- a later resize request that says nothing changes nothing,
    // and that is still what happens -- and fatal for the FIRST sizing of a new
    // window: the container was never fixed, its minimum stayed 0x0, the layout
    // hint was 0x0 (see the QBX-119 note below for why the minimum IS the hint)
    // and show() mapped a window of no area at all. The user saw nothing open.
    //
    // Measured on NassauAnalogue and NassauEQ, CLAP and VST3 alike: get_size()
    // / getSize() answer 944x714 on the first attach of an instance and 0x0 on
    // every attach after it, from the moment the plugin is given its parent.
    // That is a plugin bug (iPlug2), and a host cannot make the plugin answer;
    // what it can do is not believe the answer. The plugin's own view is
    // created at ITS size whatever it reports, so a container of the last good
    // size shows it whole.
    QSize want;
    if( native.valid() ) {
        want = hostSizeFor( native, devicePixelRatioF() );
        const QString key = pluginKey();
        if( !key.isEmpty() && want.width() > 0 && want.height() > 0 )
            lastGoodSizes().insert( key, want );
    } else {
        if( sized_ ) return;
        const QString key = pluginKey();
        const QRect stored = key.isEmpty() ? QRect()
                                           : SSettings::instance().pluginEditorGeometry( key );
        want = sizeWithoutAnAnswer( lastGoodSizes().value( key ), stored.size() );
        TW_LOGW( "pluginui",
                 "native editor '%s' reported a size of %dx%d; using %dx%d (the last "
                 "size it gave, or the remembered window) rather than a window of no "
                 "area",
                 key.toUtf8().constData(), native.width, native.height,
                 want.width(), want.height() );
    }
    sized_ = true;

    // THE ONE CONVERSION (the hostSizeFor() above), and it happens exactly here
    // and in resizeEvent() below. twEditorSize is the PLUGIN'S OWN units (twplugineditor.h): physical
    // pixels on Windows and X11, logical points on macOS. Qt widget geometry is
    // logical, so the first two divide by the device pixel ratio and macOS does
    // not convert at all.
    //
    // Both halves of that have bitten. Skipping the division on Windows/X11 is a
    // no-op at 100% and a window the wrong size on every scaled display, which
    // never reproduces on the developer's own monitor. DOING it on macOS — where
    // the plugin was already speaking Qt's units — is what shipped, and it made
    // every native editor on a Retina Mac exactly half size with the plugin's
    // GUI cropped inside it.
    applyingResize_ = true;

    // SIZE FIRST WITH THE BOUNDS PINNED, THEN RELAX THEM. THE ORDER IS THE FIX
    // FOR QBX-119, and it used to be the other way round.
    //
    // container_ is a bare QWidget, so its sizeHint() is (-1, -1): it has no
    // opinion about how big it ought to be. QWidgetItem::sizeHint() therefore
    // falls back to the widget's MINIMUM -- and the old code relaxed that
    // minimum to (0, 0) for a resizable plugin BEFORE calling adjustSize(). So
    // the layout's size hint was 0x0 and adjustSize() SHRANK THE WINDOW TO
    // NOTHING the moment a plugin said it could be resized. The plugin was then
    // handed a view with no area; an iPlug2/Skia editor turns that into a
    // CAMetalLayer drawable of 0x0 ("ignoring invalid setDrawableSize
    // width=0.000000 height=0.000000", verbatim in the ticket's log),
    // nextDrawable answers nil, and it dereferences the null SkCanvas that
    // follows -- the EXC_BAD_ACCESS inside SkCanvas::restoreToCount this ticket
    // was filed for.
    //
    // With setFixedSize() still in force adjustSize() has min == max == want to
    // read, which is a real hint, and the window comes up at the size the plugin
    // asked for. Only then may the bounds be widened, and the floor they are
    // widened to is the PLUGIN's own (minimumContainerSize()), never zero -- so
    // the user can drag but cannot drag the plugin down to nothing.
    //
    // Setting the size explicitly instead (container_->resize(); resize()) does
    // NOT work, and was measured not working: the dialog is still at its default
    // 640x480 at this point, a hidden top-level loses that resize to the next
    // layout pass, and the container came back stretched to 640x480 -- which
    // resizeEvent then forwarded to the plugin as a user resize.
    container_->setFixedSize( want );
    adjustSize();

    // Fixed only while the plugin says it cannot resize -- which is the common
    // path, every VST3 installed on this box reports canResize=no -- otherwise
    // the user is allowed to drag and resizeEvent negotiates.
    if( editor_ && editor_->caps().resizable ) {
        container_->setMinimumSize( minimumContainerSize() );
        container_->setMaximumSize( QWIDGETSIZE_MAX, QWIDGETSIZE_MAX );
    }

    applyingResize_ = false;
}

// The plugin's own floor, asked for in the one direction the resize-constraint
// protocol answers reliably: propose the smallest size that exists and take
// whatever comes back. A plugin with a real minimum rounds 1x1 up to it; one
// that does not implement the constraint echoes 1x1, which is already positive
// and already enough.
QSize SPluginNativeEditor::minimumContainerSize() const
{
    if( !editor_ ) return QSize( 1, 1 );

    audio::twEditorSize floor_ = editor_->constrain( audio::twEditorSize{ 1, 1 } );
    if( !floor_.valid() ) floor_ = audio::twEditorSize{ 1, 1 };

    const QSize s = hostSizeFor( floor_, devicePixelRatioF() );
    // hostSizeFor() DIVIDES on Windows and X11, so a 1x1 plugin floor rounds to
    // 0x0 there and would reintroduce exactly the zero this function exists to
    // forbid. The floor of the floor is 1.
    return QSize( qMax( 1, s.width() ), qMax( 1, s.height() ) );
}

void SPluginNativeEditor::showEvent( QShowEvent *e )
{
    // The one place "this window was really mapped" is true by construction.
    shown_ = true;
    QDialog::showEvent( e );
}

void SPluginNativeEditor::resizeEvent( QResizeEvent *e )
{
    QDialog::resizeEvent( e );
    if( applyingResize_ || !editor_ ) return;
    if( !editor_->caps().resizable ) return;

    // ONLY A WINDOW THE USER CAN ACTUALLY HAVE DRAGGED NEGOTIATES A SIZE.
    //
    // This handler exists for ONE caller: the user pulling the window's edges.
    // A resize the PLUGIN asked for arrives through poll()'s fb.resized and goes
    // to resizeToPlugin() instead, so nothing is lost by ignoring the rest --
    // and the rest is not harmless. A never-mapped dialog (the headless open, the
    // path every qxa case takes) still gets layout-driven resize events carrying
    // Qt's default 640x480 top-level geometry, delivered after applyingResize_
    // has gone back to false, because the layout is never reconciled against a
    // window that was never shown. Measured: with the container's minimum lifted
    // off zero, that event started telling tw.test.clap.gui it was 640x480 -- a
    // size nobody asked for, which the fixture duly reported back as a user
    // gesture and which turned the Gain its own GUI had just set back down.
    if( !shown_ ) return;

    // The inverse of resizeToPlugin()'s conversion, and it MUST be the inverse:
    // a round trip that does not land back where it started makes the plugin and
    // the container argue about the size, one poll at a time.
    audio::twEditorSize want = nativeSizeFor(
        QSize( container_->width(), container_->height() ), devicePixelRatioF() );

    // A NON-POSITIVE SIZE IS NEVER SENT (QBX-119). The container's minimum is
    // positive now, so arriving here with a zero extent means something other
    // than the user's drag produced it -- a layout pass during teardown, or a
    // dpr division that rounded a 1 down to 0 on Windows/X11. Either way the
    // plugin has no use for the number and at least one real plugin dies on it,
    // so the honest act is to DROP the resize rather than clamp it to a size the
    // user never asked for: clamping would fight the layout every 33 ms.
    if( !want.valid() ) {
        TW_LOGW( "pluginui",
                 "native editor: dropping a resize to %dx%d -- a plugin is never "
                 "told a non-positive size", want.width, want.height );
        return;
    }

    // Ask before telling: a plugin may only accept certain sizes, and onSize()
    // with one it refused is how a GUI ends up clipped.
    want = editor_->constrain( want );

    // ...AND THE ANSWER IS CHECKED TOO. constrain() is the PLUGIN's arithmetic,
    // returned verbatim by both backends (twvst3editor.cc, twclapeditor.cc), so
    // a plugin that rounds down to 0 puts us straight back where the guard above
    // started.
    if( !want.valid() ) {
        TW_LOGW( "pluginui",
                 "native editor: the plugin constrained a resize to %dx%d; "
                 "dropping it rather than forwarding a non-positive size",
                 want.width, want.height );
        return;
    }

    // AND A PLUGIN IS NEVER TOLD A SIZE IT ALREADY HAS. Every layout pass
    // delivers a resizeEvent, and most of them carry the size the plugin itself
    // just asked for, so forwarding one re-enters the plugin's GUI for nothing.
    // It is not merely wasteful: a plugin is entitled to read onSize() /
    // set_size() as something the USER did. tw.test.clap.gui queues a parameter
    // edit from it, which is how this was found -- an echoed resize turned the
    // Gain that the fixture's own GUI had just set straight back down again.
    const audio::twEditorSize have = editor_->size();
    if( want.width == have.width && want.height == have.height ) return;

    editor_->setSize( want );
}

// --- the poll -----------------------------------------------------------------

void SPluginNativeEditor::onPoll()
{
    if( !editor_ ) return;

    audio::twEditorFeedback fb = editor_->poll();

    // Coalesce WITHIN the batch, per parameter (proposal 33 §4.2). poll() may
    // report several moves of one knob — a drag moves it more than once inside
    // 33 ms — and submitting an action per reported edit would put several on
    // the undo stack per tick. The value that matters is the last one; the
    // intermediates have already reached the DSP inside poll(), which is what
    // keeps the drag sounding continuous.
    std::map<std::uint32_t, double> lastOf;
    // ...and the value the parameter held before the FIRST of them, which is
    // the only correct baseline for the undo entry. It cannot be read back
    // afterwards: poll() has already moved the plugin (twplugineditor.h,
    // twEditorParamEdit::previousValue).
    std::map<std::uint32_t, double> firstPrevOf;
    bool sawGestureEnd = false;
    for( const auto &e : fb.edits ) {
        if( e.phase == audio::twEditorGesture::Change ) {
            if( lastOf.find( e.paramId ) == lastOf.end() )
                firstPrevOf[e.paramId] = e.previousValue;
            lastOf[e.paramId] = e.value;
        }
        if( e.phase == audio::twEditorGesture::End )    sawGestureEnd = true;
    }
    for( const auto &kv : lastOf )
        applyEdit( kv.first, kv.second, firstPrevOf[kv.first], sawGestureEnd );

    if( sawGestureEnd && lastOf.empty() ) {
        // An End with no value of its own still ends a recording gesture.
        SApplication::app().automationRecorder().releaseControl();
    }

    if( fb.resized ) resizeToPlugin( fb.newSize );

    // The plugin says state it saves changed and no parameter did (VST3
    // setDirty, CLAP mark_dirty): the project is modified, with no undo step -
    // the plugin owns that state, and there is nothing for the host to put
    // back (QBX-313, thinktank convention plugin-ui-state-marks-modified). Before
    // the close below, which returns: a mark made just before a plugin closed
    // its own window is still a change.
    //
    // ...AND THE SLOT IS TOLD, which may RE-FREEZE the insert and everything
    // above it (QBX-435). The change may be audible - a preset picked in the
    // plugin's own browser - and pages frozen before it would keep the old
    // sound. Not on every mark (convention plugin-state-mark-debounced-and-
    // compared): the mark opens or extends the slot's window, and when it
    // closes the slot compares the plugin's state with the frozen one. The
    // modified mark above never waits for it.
    if( fb.stateDirty ) {
        TW_LOGI( "pluginui", "native editor: plugin marked its state dirty; "
                 "project modified, state compare scheduled" );
        SApplication::app().markProjectModified();
        if( slot_ )
            slot_->notePluginStateMark( SSettings::instance().pluginStateMarkDebounceMs() );
    }

    // The plugin says its parameter VALUES changed under us (VST3
    // restartComponent(kParamValuesChanged), CLAP params.rescan(VALUES)): a
    // preset it loaded itself, possibly audible (QBX-450). The backend never
    // raises it for a report answering our own activation, reset, restart or
    // state load. Same window and compare as a mark (the author, 2026-12-19),
    // so routine traffic re-freezes nothing. NOT an immediate project-modified
    // mark, unlike stateDirty above - JUCE sends this on every default change
    // report: the SLOT marks the project modified when its compare finds a
    // real difference (QBX-479), so the mark survives this window closing.
    if( fb.paramValuesChanged ) {
        TW_LOGI( "pluginui", "native editor: plugin reported its parameter values "
                 "changed; state compare scheduled" );
        if( slot_ )
            slot_->notePluginValuesChanged( SSettings::instance().pluginStateMarkDebounceMs() );
    }

    if( fb.closeRequested ) {
        close();
        return;
    }

    if( fb.restartRequested && slot_ ) handleRestart();
}

// A RESTART IS ONLY WORTH ACTING ON WHEN SOMETHING ACTUALLY CHANGED, and this
// guard is not defensive tidiness -- without it, playback never starts.
//
// The measured chain, on an iPlug2-built plugin with its window open: a page
// arrives out of order, twPluginSlotProcessor resets the instance, the plugin
// re-reports its latency from OnReset() -- which both SDK backends turn into a
// restart request UNCONDITIONALLY, whether or not the number moved -- this poll
// sees it, and acting on it staled the whole render path above the slot, every
// page was re-frozen out of order, and the reset happened again.
//
// SINCE PROPOSAL 60 M3 (D7) THE GUARD IS THE SLOT'S: SPluginSlot::pollLatency()
// compares the plugin's latency and parameter count with the slot's CACHE and
// acts only on a difference. This window just hands its report over (`force`:
// guiDrain() / twVst3Editor::poll() drained the flag this report came from, so
// the slot would not see it otherwise). The slot's own timer watches every slot
// the same way with no window open.
void SPluginNativeEditor::handleRestart()
{
    TW_LOGD( "pluginui", "native editor: plugin reported a restart; "
             "the slot's latency guard looks" );
    slot_->pollLatency( true );
}

// --- the model address, derived ------------------------------------------------
//
// Both of these are the strip's own logic, and deliberately so: an edit from a
// native window must address the model exactly as the same edit from the strip
// would. Neither result is stored.

// The track that holds the slot NOW (QBX-225): move-plugin takes a slot to
// another track with this window open, so the track it was opened on is only
// the fallback, for a slot that is in no chain at the moment.
STrack *SPluginNativeEditor::currentTrack() const
{
    if( slot_ )
        if( STrack *t = slot_->ownerTrack() ) return t;
    return track_.data();
}

QString SPluginNativeEditor::currentTrackPath() const
{
    STrack *track = currentTrack();
    if( !track ) return QString();
    SProject *project = SApplication::app().getCurrentProject();
    if( !project ) return QString();
    // Qualified by the root that holds the track, exactly as the strip
    // addresses it (QBX-231): the master-only pathOf() this was answered ""
    // for a track in an arrangement, and every edit from the window was lost.
    // Empty means the track has left the project.
    return splacements::specOf( project, track );
}

int SPluginNativeEditor::currentSlotIndex() const
{
    STrack *track = currentTrack();
    if( !track || !slot_ ) return -1;
    SPluginChain *chain = track->getPluginChain();
    if( !chain ) return -1;
    for( int i = 0; i < chain->getSlotCount(); ++i )
        if( chain->getSlotAt( i ) == slot_.data() ) return i;
    return -1;   // removed from the chain while the window was up
}

void SPluginNativeEditor::applyEdit( std::uint32_t paramId, double value,
                                     double previousValue, bool gestureEnd )
{
    if( !slot_ ) return;

    // ECHO GUARD, and it is not hypothetical. Committing an edit runs
    // SSetPluginParamAction -> twPlugin::setParam(), whose VST3 implementation
    // calls controller_->setParamNormalized() so the plugin's own GUI agrees
    // with the audio. A plugin that reports THAT write back as a performEdit
    // would hand us the same value on the next poll, we would commit it again,
    // and the two would push each other round the loop for as long as the window
    // is open — at 30 Hz, filling the undo stack.
    //
    // Dropping a value identical to the one we last committed breaks the cycle
    // and costs nothing: re-committing a value the model already holds is a
    // no-op with an undo entry attached. A genuine user move to the same value
    // is, by definition, not a change.
    auto it = lastCommitted_.find( paramId );
    if( it != lastCommitted_.end() && it->second == value ) {
        if( gestureEnd ) SApplication::app().automationRecorder().releaseControl();
        return;
    }
    lastCommitted_[paramId] = value;

    // THE AUDIO HAS ALREADY FOLLOWED. twVst3Editor::poll() wrote the mirror and
    // the DSP ring on its way through, so what happens here is purely the MODEL
    // half: undo, and automation recording. That split is why a plugin GUI stays
    // responsive even while the host is busy.

    // 1. A Touch/Latch/Write pass takes the value instead — the punch-in that
    // pluginui/CONTRACT.md inv. 9 records as impossible ("there is no native
    // plugin editor to raise one"). It is possible now, and this is it.
    // THE ADDRESS IS DERIVED HERE, at the moment of the commit, and never
    // cached. Removing a slot above this one renumbers it and moving the track
    // renumbers the path, both while this window is up; a stale pair would
    // commit the knob to a DIFFERENT PLUGIN. Empty/-1 means the track or the
    // slot is gone, and the honest answer is to drop the edit: the model has
    // nowhere to put it, and the window is about to close anyway.
    const QString trackPath = currentTrackPath();
    const int     slotIndex = currentSlotIndex();
    if( trackPath.isEmpty() || slotIndex < 0 ) return;

    SAutomationRecorder::Target t;
    // A qualified owner path names its own root; the recorder's Target
    // carries it (proposal 09 §3) so the pass commits in that arrangement.
    {
        const strackpath::QualifiedPath q_ = strackpath::parseQualified( trackPath );
        t.ownerPath = q_.idx;
        t.pathRoot  = q_.root;
    }
    t.target    = QStringLiteral( "param:%1" ).arg( paramId );
    t.slotIndex = slotIndex;

    SApplication &app = SApplication::app();
    if( app.isPlaying() &&
        app.automationRecorder().writeTick( t, value, app.playheadEditPos() ) ) {
        if( gestureEnd ) app.automationRecorder().releaseControl();
        return;
    }

    // 2. Otherwise the ordinary undoable verb, exactly as the app's own slider
    // submits it. Consecutive edits to one parameter collapse into one undo
    // entry through SSetPluginParamAction::mergeWith().
    // THE BASELINE TRAVELS WITH THE EDIT. Left to itself the action reads
    // getParam(), which poll() already moved to `value` — the inverse would
    // then restore the new value and undo would do nothing at all.
    auto *act = new SSetPluginParamAction( trackPath, slotIndex, paramId, value );
    act->setPreviousValue( previousValue );
    app.submitAction( act );

    if( gestureEnd ) app.automationRecorder().releaseControl();
}

// --- teardown -----------------------------------------------------------------

void SPluginNativeEditor::closeEvent( QCloseEvent *e )
{
    // D2, and in this order: the geometry belongs to the window and must be read
    // while it still has one; the flag belongs to the project.
    saveGeometryToSettings();
    // slot_ is a QPointer and this path is also reached FROM its destruction
    // (the destroyed -> close connection), so it can legitimately be null.
    //
    // A close driven by pluginReloaded clears the flag too. That is deliberate:
    // the window really is gone, and a project that claimed otherwise would
    // re-open an editor the user never asked for on the next load.
    if( slot_ ) slot_->setEditorOpen( false );

    if( pollTimer_ ) pollTimer_->stop();
    if( editor_ ) {
        editor_->detach();
        editor_.reset();
    }
    QDialog::closeEvent( e );
}
