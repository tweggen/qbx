#include "app/samplerui/ssamplereditor.h"

#include "app/actions/saction.h"
#include "app/actions/sactionhistory.h"
#include "app/actions/sactionregistry.h"
#include "app/actions/scompositeaction.h"
#include "app/media/smediadrop.h"
#include "app/media/smediatypes.h"
#include "app/model/sfilepathref.h"
#include "app/model/splacements.h"
#include "app/model/sproject.h"
#include "app/objects/track/spluginchain.h"
#include "app/objects/track/spluginslot.h"
#include "app/objects/track/strack.h"
#include "app/pluginui/spluginappeditors.h"
#include "app/samplerui/ssampleredges.h"
#include "app/samplerui/ssamplerviews.h"
#include "app/samplerui/ssamplerxmlpane.h"
#include "app/samplerui/ssamplerzones.h"
#include "app/shell/sapplication.h"
#include "app/shell/sarchivedrop.h"
#include "app/shell/sdrumkitui.h"
#include "app/shell/smidiinputhub.h"
#include "app/shell/ssamplerwiring.h"
#include "app/shell/svaultentry.h"
#include "app/shell/svaultentryui.h"

#include "tw/core/twlog.h"
#include "tw/sampler/twsamplerprogrammodel.h"

#include <QAction>
#include <QApplication>
#include <QButtonGroup>
#include <QCloseEvent>
#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QDial>
#include <QDir>
#include <QDomDocument>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QHBoxLayout>
#include <QHash>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QMenu>
#include <QMimeData>
#include <QUrl>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QStackedWidget>
#include <QTimer>
#include <QUndoStack>
#include <QVBoxLayout>

#include <algorithm>
#include <memory>

#include <QFileInfo>
#include <QSet>

namespace {

// MODULE-LEVEL, keyed by slot: the window outlives any strip (the native
// editor's registry, spluginnativeeditor.cpp, for the same reason).
QHash<SPluginSlot *, QPointer<SSamplerEditor>> &registry()
{
    static QHash<SPluginSlot *, QPointer<SSamplerEditor>> r;
    return r;
}

const SSamplerEditor::View kViews[4] = { SSamplerEditor::View::Key, SSamplerEditor::View::Pad,
                                         SSamplerEditor::View::Map, SSamplerEditor::View::Zone };

QString sizeText( const QSize &s )
{
    return QStringLiteral( "%1x%2" ).arg( s.width() ).arg( s.height() );
}

bool isFixed( const QWidget *w )
{
    return w && w->minimumSize() == w->maximumSize() && w->minimumSize().isValid();
}

QString idList( const QVector<std::uint32_t> &ids )
{
    QStringList parts;
    for( std::uint32_t id : ids ) parts << QString::number( id );
    return parts.join( QLatin1Char( ';' ) );
}

// A verb element built from its tag and attributes (the drop's verbs: a path
// with a quote in it must not be spliced into XML text).
QDomElement verbElement( QDomDocument &doc, const QString &tag,
                         const QList<QPair<QString, QString>> &attrs )
{
    QDomElement e = doc.createElement( tag );
    for( const auto &a : attrs ) e.setAttribute( a.first, a.second );
    return e;
}

}  // namespace

// ---------------------------------------------------------------- the registry

namespace {

// The static initializer that puts this window behind the FX strip's edit
// action (pluginui CONTRACT, spluginappeditors.h). Legal in an OBJECT library
// (docs/ARCHITECTURE.md, "OBJECT is load-bearing"): every object file is linked.
const bool s_registered = [] {
    spluginappeditors::Entry e;
    e.open = []( STrack *track, SPluginSlot *slot, QWidget *parent, bool show ) {
        return SSamplerEditor::openFor( track, slot, parent, show ) != nullptr;
    };
    e.isOpen = []( SPluginSlot *slot ) { return SSamplerEditor::isOpenFor( slot ); };
    e.close  = []( SPluginSlot *slot ) { SSamplerEditor::closeFor( slot ); };
    e.window = []( SPluginSlot *slot ) -> QWidget * { return SSamplerEditor::editorFor( slot ); };
    spluginappeditors::registerEditor( ssamplerwiring::nassauDigitalUid(), e );
    return true;
}();

}  // namespace

SSamplerEditor *SSamplerEditor::openFor( STrack *track, SPluginSlot *slot,
                                         QWidget *parentForPosition, bool showWindow )
{
    if( !track || !slot || !ssamplerwiring::slotHostsNassauDigital( slot ) ) return nullptr;
    SSamplerEditor *w = registry().value( slot ).data();
    if( !w ) {
        w = new SSamplerEditor( track, slot,
                                parentForPosition ? parentForPosition->window() : nullptr );
        registry().insert( slot, w );
        // The flag travels in the project (the native editor's rule, pluginui
        // CONTRACT): set BEFORE any show, so a headless open is right too.
        slot->setEditorOpen( true );
    }
    if( showWindow ) {
        w->show();
        w->raise();
        w->activateWindow();
    }
    return w;
}

SSamplerEditor *SSamplerEditor::editorFor( SPluginSlot *slot )
{
    return registry().value( slot ).data();
}

bool SSamplerEditor::isOpenFor( SPluginSlot *slot ) { return editorFor( slot ) != nullptr; }

void SSamplerEditor::closeFor( SPluginSlot *slot )
{
    if( SSamplerEditor *w = editorFor( slot ) ) w->close();
}

// ---------------------------------------------------------------- the window

QSize SSamplerEditor::keyViewSize() { return QSize( 128 * SSamplerKeyView::kKeyWidth, 144 ); }
QSize SSamplerEditor::padViewSize()
{
    return QSize( SSamplerPadView::kGap + 4 * ( SSamplerPadView::kCell + SSamplerPadView::kGap ),
                  SSamplerPadView::kGridTop + 4 * ( SSamplerPadView::kCell + SSamplerPadView::kGap ) );
}
QSize SSamplerEditor::mapViewSize()
{
    return QSize( SSamplerMapView::kLeft + 128 * SSamplerMapView::kKeyW + 8,
                  SSamplerMapView::kTop + 128 * SSamplerMapView::kVelH + 24 );
}
QSize SSamplerEditor::zoneViewSize() { return QSize( 760, 400 ); }

QString SSamplerEditor::viewName( View v ) { return SSamplerProgram::viewText( v ); }

// A TOOL window, not a plain Qt::Window (QBX-289). On macOS an owned plain
// window is NOT kept above its owner and does not join a full-screen Space, so
// a click in the main window (the asset list a drop starts from) buried the
// editor behind it. Qt::Tool is an NSPanel there: it floats above the app's
// windows, joins the Space, and hides while the app is inactive. On Windows
// and X11 an owned tool window stays above its owner, as the plain one did.
SSamplerEditor::SSamplerEditor( STrack *track, SPluginSlot *slot, QWidget *parent )
    : QWidget( parent, Qt::Tool ), track_( track ), slot_( slot )
{
    setAttribute( Qt::WA_DeleteOnClose );
    setObjectName( QStringLiteral( "samplerEditor" ) );
    // A zip dropped on the editor's own body, beside the views, builds a kit
    // too (QBX-376, objects/sampler CONTRACT 43).
    setAcceptDrops( true );

    auto *outer = new QVBoxLayout( this );
    outer->setContentsMargins( 8, 8, 8, 8 );
    outer->setSpacing( 6 );
    // The window takes the size its fixed view and the pane need, and nothing
    // else: DESIGN §7's views are fixed-size.
    outer->setSizeConstraint( QLayout::SetFixedSize );

    auto *bar = new QHBoxLayout;
    viewButtons_ = new QButtonGroup( this );
    viewButtons_->setExclusive( true );
    const char *const labels[4] = { QT_TR_NOOP( "Key" ), QT_TR_NOOP( "Pad" ), QT_TR_NOOP( "Map" ),
                                    QT_TR_NOOP( "Zone" ) };
    for( int i = 0; i < 4; ++i ) {
        auto *b = new QPushButton( tr( labels[i] ), this );
        b->setCheckable( true );
        b->setObjectName( QStringLiteral( "view-%1" ).arg( viewName( kViews[i] ) ) );
        viewButtons_->addButton( b, i );
        viewButton_[i] = b;
        bar->addWidget( b );
        connect( b, &QPushButton::clicked, this, [this, i]() {
            if( view() == kViews[i] && program() ) {
                showView_( kViews[i] );
                return;
            }
            QString why;
            if( !submitVerbXml( QStringLiteral( "<set-sampler-view view=\"%1\"/>" )
                                    .arg( viewName( kViews[i] ) ),
                                0, &why ) ) {
                setStatus( why );
                refresh();   // put the buttons back on the view that IS shown
            }
        } );
    }
    // ADDING AND DELETING ZONES (proposal 57 Z1, QBX-331): in the top bar, not
    // in Key, Pad or Map, which display and select only (invariant 7).
    zoneNew_ = new QPushButton( tr( "New zone" ), this );
    zoneNew_->setObjectName( QStringLiteral( "zone-new" ) );
    zoneDelete_ = new QPushButton( tr( "Delete zone" ), this );
    zoneDelete_->setObjectName( QStringLiteral( "zone-delete" ) );
    bar->addSpacing( 12 );
    bar->addWidget( zoneNew_ );
    bar->addWidget( zoneDelete_ );
    connect( zoneNew_, &QPushButton::clicked, this, [this]() { runZoneEdit_( true ); } );
    connect( zoneDelete_, &QPushButton::clicked, this, [this]() { runZoneEdit_( false ); } );
    // A DRUM KIT FROM A FOLDER (QBX-351 stage 3): the whole program at once,
    // so it sits apart from the zone buttons. Generic words only (the legal
    // rule of 2026-12-03); the program is named after the user's folder.
    drumKit_ = new QPushButton( tr( "Build drum kit from folder…" ), this );
    drumKit_->setObjectName( QStringLiteral( "drum-kit" ) );
    // A zip archive of one-shots too (QBX-351 stage 4): the chooser asks
    // which, a folder or a zip, first.
    drumKit_->setToolTip( tr( "Map a folder of one-shots onto the drum keys (or a zip archive of "
                              "them). It replaces this instrument's program; Undo puts it back." ) );
    bar->addSpacing( 12 );
    bar->addWidget( drumKit_ );
    connect( drumKit_, &QPushButton::clicked, this,
             [this]() { lastDrumKitOk_ = buildDrumKitFromFolder(); } );
    bar->addStretch( 1 );
    outer->addLayout( bar );

    // DELETE / BACKSPACE: a window-wide action, enabled with the button. The
    // XML pane keeps both keys while it has the focus: QPlainTextEdit accepts
    // their ShortcutOverride, so the action does not fire there (invariant 18).
    deleteKey_ = new QAction( tr( "Delete zone" ), this );
    deleteKey_->setObjectName( QStringLiteral( "zone-delete-key" ) );
    deleteKey_->setShortcuts( { QKeySequence( Qt::Key_Delete ), QKeySequence( Qt::Key_Backspace ) } );
    deleteKey_->setShortcutContext( Qt::WindowShortcut );
    addAction( deleteKey_ );
    connect( deleteKey_, &QAction::triggered, this, [this]() { runZoneEdit_( false ); } );

    // THE RIGHT-CLICK ZONE MENU (proposal 57 Z2): one menu, filled by
    // buildZoneMenu() on every right-click and shown with popup(). It closes
    // when it hides (a real popup) or when an item is chosen.
    zoneMenu_ = new QMenu( this );
    zoneMenu_->setObjectName( QStringLiteral( "zoneMenu" ) );
    connect( zoneMenu_, &QMenu::aboutToHide, this, [this]() { menuOpen_ = false; } );

    stack_    = new QStackedWidget( this );
    keyView_  = new SSamplerKeyView( this, stack_ );
    padView_  = new SSamplerPadView( this, stack_ );
    mapView_  = new SSamplerMapView( this, stack_ );
    zoneView_ = new SSamplerZoneView( this, stack_ );
    stack_->addWidget( keyView_ );
    stack_->addWidget( padView_ );
    stack_->addWidget( mapView_ );
    stack_->addWidget( zoneView_ );
    outer->addWidget( stack_, 0, Qt::AlignLeft );
    // A click on a view takes the focus (a plain QWidget takes none), so a
    // zone clicked after typing in the XML pane moves the focus out of the
    // pane and Delete then deletes zones, not characters.
    for( QWidget *v : { (QWidget *) keyView_, (QWidget *) padView_, (QWidget *) mapView_,
                        (QWidget *) zoneView_ } )
        v->setFocusPolicy( Qt::ClickFocus );

    xmlPane_ = new SSamplerXmlPane( this, this );
    outer->addWidget( xmlPane_ );

    status_ = new QLabel( this );
    status_->setObjectName( QStringLiteral( "status" ) );
    status_->setWordWrap( true );
    outer->addWidget( status_ );

    // The slot going away takes the window with it (slotDestroying, not
    // destroyed(): the native editor's reason, spluginslot.h).
    connect( slot, &SPluginSlot::slotDestroying, this, &QWidget::close );

    tapTimer_ = new QTimer( this );
    tapTimer_->setInterval( 10 );
    connect( tapTimer_, &QTimer::timeout, this, [this]() { pollTap(); } );
    connect( &SApplication::app(), &SApplication::liveLanesMayHaveChanged, this,
             &SSamplerEditor::syncTap );

    project_ = SApplication::app().getCurrentProject();
    if( project_ )
        connect( project_, &SProject::arrangementChanged, this, &SSamplerEditor::refresh );

    refresh();
}

SSamplerEditor::~SSamplerEditor()
{
    releaseTap_();
    for( auto it = registry().begin(); it != registry().end(); ) {
        if( it.value().isNull() || it.value().data() == this ) it = registry().erase( it );
        else ++it;
    }
}

void SSamplerEditor::closeEvent( QCloseEvent *e )
{
    // CLOSED MEANS DEAD, before the deferred delete: WA_DeleteOnClose deletes
    // through deleteLater, and a test-case run may never deliver it, so a
    // closed window that still heard arrangementChanged would re-acquire its
    // tap in refresh() and go on selecting zones from the keys (measured: it
    // did, until this flag).
    closed_ = true;
    menuOpen_ = false;
    if( zoneMenu_ ) zoneMenu_->hide();
    if( project_ ) disconnect( project_, nullptr, this, nullptr );
    if( boundProgram_ ) disconnect( boundProgram_, nullptr, this, nullptr );
    disconnect( &SApplication::app(), nullptr, this, nullptr );
    releaseTap_();
    if( slot_ ) slot_->setEditorOpen( false );
    // Out of the registry NOW: WA_DeleteOnClose deletes later (deleteLater),
    // and a window on its way out is not open.
    for( auto it = registry().begin(); it != registry().end(); ) {
        if( it.value().data() == this ) it = registry().erase( it );
        else ++it;
    }
    QWidget::closeEvent( e );
}

SSamplerProgram *SSamplerEditor::program() const
{
    return ssamplerwiring::programOf( slot_.data() );
}

SSamplerEditor::View SSamplerEditor::view() const
{
    if( SSamplerProgram *p = program() ) return p->view();
    return static_cast<View>( ssamplerwiring::newInstanceView() );
}

// The track holding the slot NOW (QBX-225): a move-plugin takes an instrument
// to another track with this window open, and the track it was opened on is
// then only the fallback, for a slot that is in no chain at the moment.
STrack *SSamplerEditor::currentTrack() const
{
    if( slot_ )
        if( STrack *t = slot_->ownerTrack() ) return t;
    return track_.data();
}

QString SSamplerEditor::currentTrackPath() const
{
    SProject *project = SApplication::app().getCurrentProject();
    if( !currentTrack() || !project ) return QString();
    // Qualified by the root that holds the track (QBX-231/246): empty when the
    // track has left the project.
    return splacements::specOf( project, currentTrack() );
}

int SSamplerEditor::currentSlotIndex() const
{
    if( !currentTrack() || !slot_ ) return -1;
    SPluginChain *chain = currentTrack()->getPluginChain();
    if( !chain ) return -1;
    for( int i = 0; i < chain->getSlotCount(); ++i )
        if( chain->getSlotAt( i ) == slot_.data() ) return i;
    return -1;
}

void SSamplerEditor::bindProgram_()
{
    SSamplerProgram *p = program();
    if( p == boundProgram_.data() ) return;
    if( boundProgram_ ) disconnect( boundProgram_, nullptr, this, nullptr );
    boundProgram_ = p;
    if( p ) {
        connect( p, &SSamplerProgram::programChanged, this, &SSamplerEditor::refresh );
        connect( p, &SSamplerProgram::selectionChanged, this, &SSamplerEditor::refresh );
        connect( p, &SSamplerProgram::viewChanged, this, &SSamplerEditor::refresh );
    }
}

QWidget *SSamplerEditor::pageFor_( View v ) const
{
    switch( v ) {
    case View::Key:  return keyView_;
    case View::Pad:  return padView_;
    case View::Map:  return mapView_;
    case View::Zone: return zoneView_;
    }
    return keyView_;
}

void SSamplerEditor::showView_( View v )
{
    QWidget *page = pageFor_( v );
    stack_->setCurrentWidget( page );
    // The stack takes the CURRENT page's fixed size, so the window is exactly
    // as large as the view shown (a QStackedWidget would otherwise size to its
    // largest page).
    stack_->setFixedSize( page->size() );
    for( int i = 0; i < 4; ++i )
        if( kViews[i] == v ) viewButton_[i]->setChecked( true );
}

void SSamplerEditor::refresh()
{
    if( closed_ ) return;
    bindProgram_();
    showView_( view() );
    keyView_->refreshFromModel();
    padView_->refreshFromModel();
    mapView_->refreshFromModel();
    zoneView_->refreshFromModel();
    QString name = currentTrack() ? currentTrack()->getSName() : QString();
    const QString inst = slot_ ? QString::fromStdString( slot_->getDescriptor().name ) : QString();
    setWindowTitle( name.isEmpty() ? inst : QStringLiteral( "%1 - %2" ).arg( name, inst ) );
    syncTap();
    updateZoneButtons_();
}

QVector<std::uint32_t> SSamplerEditor::selectedZones() const
{
    SSamplerProgram *p = program();
    return p ? p->selectedZones() : QVector<std::uint32_t>();
}

QString SSamplerEditor::statusText() const { return status_ ? status_->text() : QString(); }

void SSamplerEditor::setStatus( const QString &text )
{
    if( status_ ) status_->setText( text );
}

// ---------------------------------------------------------------- submitting

namespace {

// Build ONE verb from its element, with the instrument's address implied when
// the element leaves it out. Null + `why` on a refusal.
SAction *buildVerb( QDomElement elem, const QString &trackPath, int slotIndex, QString *why )
{
    auto fail = [why]( const QString &w ) -> SAction * {
        if( why ) *why = w;
        return nullptr;
    };
    const QString verb = elem.tagName();
    if( !SSamplerXmlPane::verbs().contains( verb ) )
        return fail( QCoreApplication::translate( "SSamplerEditor",
                                                  "<%1> is not a verb of this instrument" )
                         .arg( verb ) );
    std::unique_ptr<SAction> act( SActionRegistry::instance().create( verb ) );
    if( !act ) return fail( QStringLiteral( "<%1> is not registered" ).arg( verb ) );
    const QStringList known = act->knownAttributes();
    const QDomNamedNodeMap attrs = elem.attributes();
    for( int i = 0; i < attrs.count(); ++i ) {
        const QString a = attrs.item( i ).nodeName();
        if( !known.isEmpty() && !known.contains( a ) )
            return fail( QCoreApplication::translate( "SSamplerEditor",
                                                      "<%1> has no attribute \"%2\"" )
                             .arg( verb, a ) );
    }
    if( trackPath.isEmpty() || slotIndex < 0 )
        return fail( QCoreApplication::translate( "SSamplerEditor",
                                                  "the instrument is no longer in the project" ) );
    // DESIGN §9.3: inside the instrument's own editor the pair is implied.
    if( !elem.hasAttribute( QStringLiteral( "trackPath" ) ) )
        elem.setAttribute( QStringLiteral( "trackPath" ), trackPath );
    if( !elem.hasAttribute( QStringLiteral( "slotIndex" ) ) )
        elem.setAttribute( QStringLiteral( "slotIndex" ), QString::number( slotIndex ) );
    if( !act->readXml( elem, 1 ) )
        return fail( QCoreApplication::translate( "SSamplerEditor", "<%1> could not be read" )
                         .arg( verb ) );
    return act.release();
}

// Submit `act` (owned by the history from here on); true when it was applied.
bool submitCounted( SAction *act, const QString &verb, QString *why )
{
    SApplication &app = SApplication::app();
    SActionHistory *h = app.actionHistory();
    const int before = h ? h->rejectedCount() : 0;
    {
        // THE EDITOR SAYS IT, on its own status line (QBX-176): the history
        // logs and records the refusal but does not also put it on the main
        // window's status bar, which may be behind this window.
        SActionHistory::CallerReports ownReport( h );
        app.submitAction( act );
    }
    const int after = h ? h->rejectedCount() : 0;
    if( after != before ) {
        // The action's own plain reason when it gave one (QBX-176).
        const QString reason = h ? h->lastRefusal().reason : QString();
        if( why )
            *why = reason.isEmpty()
                ? QCoreApplication::translate( "SSamplerEditor",
                                               "<%1> was refused (the log says why)" )
                      .arg( verb )
                : QCoreApplication::translate( "SSamplerEditor",
                                               "<%1> was refused: %2" )
                      .arg( verb, reason );
        return false;
    }
    return true;
}

}  // namespace

bool SSamplerEditor::submitVerbXml( const QString &xml, quint64 gesture, QString *why )
{
    QDomDocument doc;
    // Both spellings, as action_roundtrip_test.cpp: Qt 6.4 (Ubuntu 24.04) has
    // no ParseResult and 6.5+ deprecates the out-parameters.
#if QT_VERSION >= QT_VERSION_CHECK( 6, 5, 0 )
    const QDomDocument::ParseResult parsed = doc.setContent( xml.trimmed() );
    const bool    parseOk   = bool( parsed );
    const QString parseErr  = parsed.errorMessage;
    const qint64  parseLine = parsed.errorLine;
    const qint64  parseCol  = parsed.errorColumn;
#else
    QString    parseErr;
    int        parseLine = 0, parseCol = 0;
    const bool parseOk = doc.setContent( xml.trimmed(), &parseErr, &parseLine, &parseCol );
#endif
    if( !parseOk ) {
        if( why )
            *why = tr( "Not one XML element: %1 (line %2, column %3)" )
                       .arg( parseErr )
                       .arg( parseLine )
                       .arg( parseCol );
        return false;
    }
    QDomElement elem = doc.documentElement();
    SAction *act = buildVerb( elem, currentTrackPath(), currentSlotIndex(), why );
    if( !act ) return false;
    act->setGesture( gesture );
    return submitCounted( act, elem.tagName(), why );
}

// THE DROP RULE (QBX-279; the simplest reading of DESIGN §9.3's "drag and drop
// onto a key, a pad or a zone", built to mirror §7's pad landing):
//   * a zone (the Zone view's, a Map rectangle): its layer 1 takes the source
//     (set-layer src); a zone with no layer gets one (add-layer);
//   * a key, or a pad's key: the ONE zone covering it is the target, as above;
//     no zone: a new zone over the FREE keys of that key's octave around it
//     (dropZoneRange, QBX-378), rooted on the key, with the source as its
//     layer; more than one zone: REFUSED with a reason (drop on a zone instead).
// `file:<path>` comes into the project first (bringIntoProject, below) and
// the layer names it project-relative; `asset:<name>` links the asset
// (proposal 56 §4.7), which only set-layer can do, so a new zone or layer for
// an asset is ONE composite: the add with an explicit id from nextId (QBX-265)
// and the set-layer naming the layer id that follows it. `media:` (a remote
// item) is refused: the media cache's fetch-then-place hook is not reachable
// from this module.
bool SSamplerEditor::dropOn( const QString &payload, int key, std::uint32_t zoneId, QString *why )
{
    auto fail = [why]( const QString &w ) {
        if( why ) *why = w;
        return false;
    };
    QString src;
    bool asset = false;
    if( payload.startsWith( QLatin1String( "file:" ) ) && payload.size() > 5 ) {
        src = payload;
    } else if( payload.startsWith( QLatin1String( "asset:" ) ) && payload.size() > 6 ) {
        src   = payload;
        asset = true;
    } else if( payload.startsWith( QLatin1String( "media:" ) ) ) {
        return fail( tr( "A remote media item cannot be dropped here yet: drop it on a track "
                         "first, or download it." ) );
    } else {
        return fail( tr( "Only files and assets can be dropped here." ) );
    }

    const audio::twSamplerProgramModel emptyModel;
    SSamplerProgram *prog = program();
    const audio::twSamplerProgramModel &m = prog ? prog->model() : emptyModel;

    if( !zoneId ) {
        if( key < 0 || key > 127 ) return fail( tr( "Nothing to drop on there." ) );
        const std::vector<std::uint32_t> covering = m.zonesCoveringKey( key );
        if( covering.size() > 1 ) {
            QStringList ids;
            for( std::uint32_t id : covering ) ids << QString::number( id );
            return fail( tr( "Key %1 is covered by zones %2: drop on one zone instead (Zone or "
                             "Map view)." )
                             .arg( ssamplerzones::keyName( key ), ids.join( QStringLiteral( ", " ) ) ) );
        }
        if( covering.size() == 1 ) zoneId = covering.front();
    }

    // A FILE COMES INTO THE PROJECT (QBX-378 for an OS drop, QBX-380 for a
    // media-browser `file:` row too; objects/sampler CONTRACT 44 and 46), now
    // that the target takes it, by the ONE rule every drop of a file from disk
    // follows (smediadrop::bringIntoProject, shell inv. 92): inside the
    // project folder it is used in place; anywhere else it is copied into
    // <project>/media/ by plan 38's copy rules ("name (2).ext" on a clash,
    // never an overwrite, the same bytes reused); either way the layer names
    // it relative to the project file. An untitled project has no folder:
    // the layer names the file where it lies, absolute, and the status line
    // says so.
    QString said;
    if( !asset ) {
        SProject *project = SApplication::app().getCurrentProject();
        const QString projectFile = project ? project->projectFilePath() : QString();
        const smediadrop::DroppedFile f = smediadrop::bringIntoProject( src.mid( 5 ), project );
        const QString name = QFileInfo( src.mid( 5 ) ).fileName();   // the dropped file's
        switch( f.how ) {
        case smediadrop::DroppedFile::Failed:
            return fail( tr( "“%1” could not be copied into the project: %2" ).arg( name, f.why ) );
        case smediadrop::DroppedFile::Untitled:
            src  = QStringLiteral( "file:" ) + f.path;
            said = tr( "The project is unsaved, so “%1” was not copied into it: the layer uses it "
                       "where it lies. Save the project and drop it again to copy it in." )
                       .arg( name );
            qWarning().noquote() << "sampler editor: drop on an untitled project:" << f.path;
            break;
        case smediadrop::DroppedFile::InPlace:
            src  = QStringLiteral( "file:" ) + SFilePathRef::toStored( f.path, projectFile );
            said = tr( "“%1” is in the project folder already: the layer uses it in place as %2." )
                       .arg( name, src.mid( 5 ) );
            qInfo().noquote() << "sampler editor: drop used in place:" << f.path;
            break;
        case smediadrop::DroppedFile::Copied:
            src  = QStringLiteral( "file:" ) + SFilePathRef::toStored( f.path, projectFile );
            said = tr( "Copied “%1” into the project as %2." ).arg( name, src.mid( 5 ) );
            qInfo().noquote() << "sampler editor: drop copied" << payload.mid( 5 ) << "to" << f.path;
            break;
        }
    }

    const QString trackPath = currentTrackPath();
    const int     slotIndex = currentSlotIndex();
    QDomDocument doc;
    QList<SAction *> verbs;
    auto add = [&]( const QDomElement &e ) -> bool {
        SAction *a = buildVerb( e, trackPath, slotIndex, why );
        if( !a ) return false;
        verbs.append( a );
        return true;
    };
    auto cleanup = [&]() { qDeleteAll( verbs ); verbs.clear(); };

    const QString k = QString::number( key );
    // The id the composite's add hands out, so its set-layer can name the new
    // layer: the program's nextId, or on a LIBRARY instance the overlay's next
    // id (QBX-282: an overlay add takes its ids from the overlay range, and
    // add-zone takes an explicit id there only when it is exactly this one).
    const std::uint32_t nextId = ( prog && prog->isLibrary() ) ? prog->library()->nextOverlayId() : m.nextId();
    const QString next = QString::number( nextId );
    if( !zoneId ) {
        // A new zone over the free keys of the octave around the key, rooted
        // on the key (QBX-378).
        const ZoneRange r = dropZoneRange( key );
        QDomElement z = verbElement( doc, QStringLiteral( "add-zone" ),
                                     { { QStringLiteral( "keyLo" ), QString::number( r.lo ) },
                                       { QStringLiteral( "keyHi" ), QString::number( r.hi ) },
                                       { QStringLiteral( "rootKey" ), k } } );
        if( asset ) z.setAttribute( QStringLiteral( "id" ), next );
        QDomElement layer = doc.createElement( QStringLiteral( "layer" ) );
        if( !asset ) layer.setAttribute( QStringLiteral( "src" ), src );
        z.appendChild( layer );
        if( !add( z ) ) { cleanup(); return false; }
        if( asset &&
            !add( verbElement( doc, QStringLiteral( "set-layer" ),
                               { { QStringLiteral( "layer" ), QString::number( nextId + 1 ) },
                                 { QStringLiteral( "src" ), src } } ) ) ) {
            cleanup();
            return false;
        }
    } else {
        const std::vector<std::uint32_t> layers = m.layerIds( zoneId );
        if( !layers.empty() ) {
            if( !add( verbElement( doc, QStringLiteral( "set-layer" ),
                                   { { QStringLiteral( "layer" ), QString::number( layers.front() ) },
                                     { QStringLiteral( "src" ), src } } ) ) ) {
                cleanup();
                return false;
            }
        } else {
            QDomElement l = verbElement( doc, QStringLiteral( "add-layer" ),
                                         { { QStringLiteral( "zone" ), QString::number( zoneId ) } } );
            if( !asset ) l.setAttribute( QStringLiteral( "src" ), src );
            if( !add( l ) ) { cleanup(); return false; }
            if( asset && !add( verbElement( doc, QStringLiteral( "set-layer" ),
                                            { { QStringLiteral( "layer" ), next },
                                              { QStringLiteral( "src" ), src } } ) ) ) {
                cleanup();
                return false;
            }
        }
    }
    const bool ok = verbs.size() == 1
                        ? submitCounted( verbs.front(), verbs.front()->name(), why )
                        : submitCounted( new SCompositeAction( verbs ), QStringLiteral( "drop" ), why );
    if( ok && !said.isEmpty() ) setStatus( said );
    return ok;
}

SSamplerEditor::ZoneRange SSamplerEditor::dropZoneRange( int key ) const
{
    ZoneRange r;
    if( key < 0 || key > 127 ) return r;
    const audio::twSamplerProgramModel emptyModel;
    SSamplerProgram *prog = program();
    const audio::twSamplerProgramModel &m = prog ? prog->model() : emptyModel;
    // The octave C..B holding the key (MIDI octave = key / 12; the top one
    // ends at 127).
    const int base = key - key % 12;
    const int top  = std::min( base + 11, 127 );
    auto free = [&m]( int k ) { return m.zonesCoveringKey( k ).empty(); };
    r.lo = r.hi = key;
    while( r.lo - 1 >= base && free( r.lo - 1 ) ) --r.lo;
    while( r.hi + 1 <= top && free( r.hi + 1 ) ) ++r.hi;
    r.rule = QStringLiteral( "drop" );
    return r;
}

// ---------------------------------------------------------------- new / delete

// THE ONE RANGE RULE (proposal 57 §2.1, samplerui CONTRACT invariant 16; the
// author's answers of 2026-11-29 and 2026-11-30): the hands choose. Every
// New-zone entry point (the button, Z2's menu and its label) asks this.
SSamplerEditor::ZoneRange SSamplerEditor::newZoneRange( int clickedKey ) const
{
    ZoneRange r;
    auto span = [&r]( const QList<int> &keys, const char *rule ) {
        r.lo   = *std::min_element( keys.begin(), keys.end() );
        r.hi   = *std::max_element( keys.begin(), keys.end() );
        r.rule = QString::fromLatin1( rule );
    };
    SSamplerProgram *p = program();
    if( !held_.isEmpty() ) {
        // The HELD keys, not the chord: a key let go while others stay down is
        // still in the chord.
        span( held_.values(), "held" );
    } else if( !chord_.isEmpty() ) {
        // The last chord, kept after the keys are released (2026-11-30).
        span( QList<int>( chord_.begin(), chord_.end() ), "chord" );
    } else if( clickedKey >= 0 && clickedKey <= 127 ) {
        span( { clickedKey }, "click" );
    } else if( p && p->lastKey() >= 0 ) {
        span( { p->lastKey() }, "last" );
    } else {
        r.why = tr( "Hold the keys the new zone should cover, or play one key." );
    }
    return r;
}

QVector<std::uint32_t> SSamplerEditor::zonesToDelete( QString *why ) const
{
    // The ids that EXIST, in selection order: the raw list keeps removed ids
    // (for their undo), and remove-zone refuses an unknown one.
    const QVector<std::uint32_t> ids = selectedZones();
    if( ids.isEmpty() && why )
        *why = tr( "Select the zones to delete first (click them, or hold their keys)." );
    return ids;
}

// NEW ZONE (proposal 57 §2.2): ONE composite, add-zone with one empty layer and
// an explicit id, then select-zones on that id, so one undo removes the zone
// and gives back the previous selection. Velocity 1..127 (the author,
// 2026-11-30): a velocity-0 note-on is a note-off, so 0 never plays.
bool SSamplerEditor::newZone( int clickedKey, QString *why )
{
    const ZoneRange r = newZoneRange( clickedKey );
    if( !r.ok() ) {
        if( why ) *why = r.why;
        return false;
    }
    const audio::twSamplerProgramModel emptyModel;
    SSamplerProgram *prog = program();
    const audio::twSamplerProgramModel &m = prog ? prog->model() : emptyModel;
    // The id the add takes, as the drop predicts it (QBX-265, QBX-282): the
    // program's nextId, or on a library instance the overlay's next id.
    const std::uint32_t id = ( prog && prog->isLibrary() ) ? prog->library()->nextOverlayId() : m.nextId();

    QStringList overlaps;
    for( const ssamplerzones::ZoneInfo &z : ssamplerzones::zones( m ) )
        if( z.keyLo <= r.hi && r.lo <= z.keyHi ) overlaps << QString::number( z.id );

    const QString trackPath = currentTrackPath();
    const int     slotIndex = currentSlotIndex();
    QDomDocument doc;
    QDomElement add = verbElement( doc, QStringLiteral( "add-zone" ),
                                   { { QStringLiteral( "id" ), QString::number( id ) },
                                     { QStringLiteral( "keyLo" ), QString::number( r.lo ) },
                                     { QStringLiteral( "keyHi" ), QString::number( r.hi ) },
                                     { QStringLiteral( "rootKey" ), QString::number( r.lo ) },
                                     { QStringLiteral( "velLo" ), QStringLiteral( "1" ) },
                                     { QStringLiteral( "velHi" ), QStringLiteral( "127" ) } } );
    add.appendChild( doc.createElement( QStringLiteral( "layer" ) ) );
    SAction *addAct = buildVerb( add, trackPath, slotIndex, why );
    if( !addAct ) return false;
    SAction *selAct = buildVerb( verbElement( doc, QStringLiteral( "select-zones" ),
                                              { { QStringLiteral( "mode" ), QStringLiteral( "replace" ) },
                                                { QStringLiteral( "zones" ), QString::number( id ) } } ),
                                 trackPath, slotIndex, why );
    if( !selAct ) {
        delete addAct;
        return false;
    }
    auto *comp = new SCompositeAction( { addAct, selAct } );
    if( !submitCounted( comp, QStringLiteral( "new zone" ), why ) ) return false;

    const QString range = r.lo == r.hi ? ssamplerzones::keyName( r.lo )
                                       : QStringLiteral( "%1–%2" ).arg( ssamplerzones::keyName( r.lo ),
                                                                             ssamplerzones::keyName( r.hi ) );
    QString text = tr( "New zone %1 over %2." ).arg( id ).arg( range );
    if( overlaps.size() == 1 )
        text += QLatin1Char( ' ' ) + tr( "It overlaps zone %1." ).arg( overlaps.front() );
    else if( overlaps.size() > 1 )
        text += QLatin1Char( ' ' ) + tr( "It overlaps zones %1." ).arg( overlaps.join( QStringLiteral( ", " ) ) );
    setStatus( text );
    return true;
}

// DELETE ZONES (proposal 57 §2.3): one remove-zone per selected zone, in ONE
// submit, and nothing else: a removed zone drops out of the selection by
// itself and comes back with the undo (objects/sampler). No prompt (the
// author).
bool SSamplerEditor::deleteZones( QString *why )
{
    const QVector<std::uint32_t> ids = zonesToDelete( why );
    if( ids.isEmpty() ) return false;
    const QString trackPath = currentTrackPath();
    const int     slotIndex = currentSlotIndex();
    QDomDocument doc;
    QList<SAction *> verbs;
    for( std::uint32_t id : ids ) {
        SAction *a = buildVerb( verbElement( doc, QStringLiteral( "remove-zone" ),
                                             { { QStringLiteral( "zone" ), QString::number( id ) } } ),
                                trackPath, slotIndex, why );
        if( !a ) {
            qDeleteAll( verbs );
            return false;
        }
        verbs.append( a );
    }
    const bool ok = verbs.size() == 1
                        ? submitCounted( verbs.front(), verbs.front()->name(), why )
                        : submitCounted( new SCompositeAction( verbs ), QStringLiteral( "delete zones" ), why );
    if( !ok ) return false;
    const QString undo = QKeySequence( QKeySequence::Undo ).toString( QKeySequence::NativeText );
    if( ids.size() == 1 )
        setStatus( tr( "Deleted zone %1. %2 restores it." ).arg( ids.front() ).arg( undo ) );
    else
        setStatus( tr( "Deleted %1 zones (%2). %3 restores them." )
                       .arg( ids.size() )
                       .arg( idList( ids ).replace( QLatin1Char( ';' ), QStringLiteral( ", " ) ) )
                       .arg( undo ) );
    return true;
}

void SSamplerEditor::runZoneEdit_( bool create )
{
    QString why;
    lastZoneEditOk_ = create ? newZone( -1, &why ) : deleteZones( &why );
    if( !lastZoneEditOk_ ) setStatus( why );
}

// Each button is enabled exactly when its edit would not refuse, and its
// tooltip carries the reason while it is greyed (proposal 57 §2.4).
void SSamplerEditor::updateZoneButtons_()
{
    if( !zoneNew_ || !zoneDelete_ || !deleteKey_ ) return;
    const ZoneRange r = newZoneRange( -1 );
    QString newTip;
    if( r.ok() )
        newTip = r.lo == r.hi
                     ? tr( "New zone on %1" ).arg( ssamplerzones::keyName( r.lo ) )
                     : tr( "New zone over %1–%2" ).arg( ssamplerzones::keyName( r.lo ),
                                                            ssamplerzones::keyName( r.hi ) );
    else
        newTip = r.why;
    if( zoneNew_->isEnabled() != r.ok() ) zoneNew_->setEnabled( r.ok() );
    if( zoneNew_->toolTip() != newTip ) zoneNew_->setToolTip( newTip );

    QString why;
    const QVector<std::uint32_t> ids = zonesToDelete( &why );
    const bool canDelete = !ids.isEmpty();
    const QString delTip = !canDelete ? why
                         : ids.size() == 1 ? tr( "Delete zone %1" ).arg( ids.front() )
                                           : tr( "Delete %1 zones" ).arg( ids.size() );
    if( zoneDelete_->isEnabled() != canDelete ) zoneDelete_->setEnabled( canDelete );
    if( zoneDelete_->toolTip() != delTip ) zoneDelete_->setToolTip( delTip );
    if( deleteKey_->isEnabled() != canDelete ) deleteKey_->setEnabled( canDelete );
    updateZoneMenu_();
}

// ---------------------------------------------------------------- the zone menu

// THE RIGHT-CLICK (proposal 57 Z2, samplerui CONTRACT invariant 7): what the
// Key, Map and Zone views run from their contextMenuEvent. A right-click on a
// zone that is not selected SELECTS IT FIRST, with the select-zones a left
// click there would submit (its own undo step), so the menu's Delete deletes
// what the user pointed at (the author, 2026-11-30, plan 57 §7 q2); on zones
// already selected, or on no zone, the selection is kept.
void SSamplerEditor::openZoneMenu( View view, int key, int vel,
                                   const QVector<std::uint32_t> &pointed, const QPoint &globalPos )
{
    const QVector<std::uint32_t> sel = selectedZones();
    bool allSelected = true;
    for( std::uint32_t id : pointed )
        if( !sel.contains( id ) ) allSelected = false;
    if( !pointed.isEmpty() && !allSelected ) {
        QString why;
        if( !submitVerbXml( QStringLiteral( "<select-zones zones=\"%1\" mode=\"replace\"/>" )
                                .arg( idList( pointed ) ),
                            0, &why ) )
            setStatus( why );
    }
    QMenu *menu = buildZoneMenu( view, key, vel );
    if( menu && !suppressPopup_ ) menu->popup( globalPos );
}

// THE ONE BUILDER (proposal 57 §2.4). The clicked key is what the view's hit
// test found: a key on the Key and Map views, none (-1) on the Zone view, so
// New zone answers there without a click (rule 3 of invariant 16); both
// items call the functions the top bar calls, and updateZoneMenu_() labels and
// greys them from the same functions, so a label cannot name a range its item
// would not make (invariant 16).
QMenu *SSamplerEditor::buildZoneMenu( View view, int key, int vel )
{
    Q_UNUSED( vel );   // decides only what the click points at (openZoneMenu)
    if( view == View::Pad ) return nullptr;   // no menu there (the author, §7 q3)
    zoneMenu_->clear();
    menuKey_    = key;
    menuNew_    = zoneMenu_->addAction( tr( "New zone" ) );
    menuNew_->setObjectName( QStringLiteral( "zone-new" ) );
    menuDelete_ = zoneMenu_->addAction( tr( "Delete zone" ) );
    menuDelete_->setObjectName( QStringLiteral( "zone-delete" ) );
    connect( menuNew_, &QAction::triggered, this, [this]() {
        QString why;
        lastZoneEditOk_ = newZone( menuKey_, &why );
        if( !lastZoneEditOk_ ) setStatus( why );
    } );
    connect( menuDelete_, &QAction::triggered, this, [this]() { runZoneEdit_( false ); } );
    // Plan 59 V4 (QBX-361): the selected zones' files into the vault.
    zoneMenu_->addSeparator();
    QStringList names;
    const bool any = !vaultLayers_( &names ).isEmpty();
    menuVault_ = zoneMenu_->addAction( any ? tr( "Add to vault..." )
                                           : tr( "Add to vault — no selected zone plays a file "
                                                 "by path" ) );
    menuVault_->setObjectName( QStringLiteral( "zone-add-to-vault" ) );
    menuVault_->setEnabled( any );
    connect( menuVault_, &QAction::triggered, this, [this]() { addZonesToVault_(); } );
    menuOpen_ = true;
    updateZoneMenu_();
    return zoneMenu_;
}

QList<int> SSamplerEditor::vaultLayers_( QStringList *names ) const
{
    QList<int> ids;
    SSamplerProgram *prog = program();
    if( !prog || !prog->isReadable() ) return ids;
    QSet<std::uint32_t> layers;
    const audio::twSamplerProgramModel &m = prog->model();
    for( std::uint32_t z : selectedZones() )
        for( std::uint32_t l : m.layerIds( z ) ) layers.insert( l );
    QSet<QString> files;
    for( const SSamplerProgram::FileSource &f : prog->fileSources() ) {
        if( !layers.contains( f.layer ) || f.vault || f.path.isEmpty() ) continue;
        if( files.contains( f.path ) ) continue;   // one file once
        files.insert( f.path );
        ids << (int)f.layer;
        if( names ) *names << QFileInfo( f.path ).fileName();
    }
    return ids;
}

void SSamplerEditor::addZonesToVault_()
{
    QStringList names;
    const QList<int> ids = vaultLayers_( &names );
    if( ids.isEmpty() ) return;
    QString into;
    bool reference = true;
    if( !svaultentryui::askAddToVault( this, names, true, &into, &reference ) ) return;
    QStringList idText;
    for( int id : ids ) idText << QString::number( id );
    QDomDocument doc;
    QDomElement e = doc.createElement( QStringLiteral( "add-to-vault" ) );
    e.setAttribute( QStringLiteral( "trackPath" ), currentTrackPath() );
    e.setAttribute( QStringLiteral( "slotIndex" ), currentSlotIndex() );
    e.setAttribute( QStringLiteral( "layer" ), idText.join( QLatin1Char( ',' ) ) );
    e.setAttribute( QStringLiteral( "into" ), into );
    e.setAttribute( QStringLiteral( "reference" ), reference ? "1" : "0" );
    std::unique_ptr<SAction> act( SActionRegistry::instance().create( e.tagName() ) );
    if( !act || !act->readXml( e, 1 ) ) return;
    QString why;
    if( !submitCounted( act.release(), e.tagName(), &why ) ) setStatus( why );
    svaultentryui::reportAdded( this, names.size() == 1 ? names.first()
                                                        : tr( "%n file(s)", "", names.size() ) );
}

// The items' labels and greying, re-read while the menu is open (every refresh
// and tap poll), so a key played with the menu open re-labels New zone with
// the range it would now make. A greyed item carries its reason.
void SSamplerEditor::updateZoneMenu_()
{
    if( !menuOpen_ || !menuNew_ || !menuDelete_ ) return;
    const ZoneRange r = newZoneRange( menuKey_ );
    const QString newLabel =
        !r.ok()          ? tr( "New zone — %1" ).arg( r.why )
        : r.lo == r.hi   ? tr( "New zone %1" ).arg( ssamplerzones::keyName( r.lo ) )
                         : tr( "New zone %1–%2" ).arg( ssamplerzones::keyName( r.lo ),
                                                           ssamplerzones::keyName( r.hi ) );
    if( menuNew_->isEnabled() != r.ok() ) menuNew_->setEnabled( r.ok() );
    if( menuNew_->text() != newLabel ) menuNew_->setText( newLabel );

    QString why;
    const QVector<std::uint32_t> ids = zonesToDelete( &why );
    const QString delLabel = ids.isEmpty()     ? tr( "Delete zone — %1" ).arg( why )
                             : ids.size() == 1 ? tr( "Delete zone %1" ).arg( ids.front() )
                                               : tr( "Delete %1 zones" ).arg( ids.size() );
    if( menuDelete_->isEnabled() != !ids.isEmpty() ) menuDelete_->setEnabled( !ids.isEmpty() );
    if( menuDelete_->text() != delLabel ) menuDelete_->setText( delLabel );
}

// ---------------------------------------------------------------- the tap

void SSamplerEditor::releaseTap_()
{
    if( fanout_ && sink_ ) fanout_->release( sink_ );
    fanout_ = nullptr;
    sink_   = nullptr;
    tapPort_.clear();
    tapChannel_ = -1;
    held_.clear();
    chord_.clear();
    if( tapTimer_ ) tapTimer_->stop();
}

void SSamplerEditor::syncTap()
{
    // Wanted: the track's MIDI input port, while the window is open (the
    // window exists only while it is).
    QString port;
    int channel = -1;
    if( closed_ ) return;
    if( currentTrack() && currentTrack()->hasMidiTrackInput() ) {
        port    = currentTrack()->trackInputMidiPort();
        channel = currentTrack()->trackInputMidiChannel();
    }
    if( sink_ && port == tapPort_ && channel == tapChannel_ ) return;
    releaseTap_();
    if( port.isEmpty() ) return;
    SMidiInputHub *hub = SApplication::app().midiInputHub();
    audio::MidiInFanout *fan = hub ? hub->fanoutFor( port ) : nullptr;
    if( !fan ) return;
    const std::uint16_t mask = channel < 0 ? (std::uint16_t) 0xFFFF
                                           : (std::uint16_t)( 1u << channel );
    sink_ = fan->acquire( mask, "NassauDigital editor tap" );
    if( !sink_ ) {
        TW_LOGW( "samplerui", "[SAMPLER] no free MIDI input sink on port '%s' for the editor's "
                              "hand selection",
                 port.toStdString().c_str() );
        return;
    }
    fanout_     = fan;
    tapPort_    = port;
    tapChannel_ = channel;
    tapTimer_->start();
}

int SSamplerEditor::pollTap()
{
    if( !sink_ ) return 0;
    int n = 0;
    bool changed = false;
    audio::MidiInMessage msg;
    while( sink_->pop( msg ) ) {
        ++n;
        const int st = msg.status();
        if( msg.size < 3 ) continue;
        const int key = msg.bytes[1] & 0x7F;
        const int vel = msg.bytes[2] & 0x7F;
        if( st == 0x90 && vel > 0 ) {
            // A key pressed with none held starts a new chord: the selection
            // the last one left goes (the author: it stays until another key
            // is held).
            if( held_.isEmpty() ) chord_.clear();
            held_.insert( key );
            if( !chord_.contains( key ) ) chord_.append( key );
            changed = true;
        } else if( st == 0x80 || ( st == 0x90 && vel == 0 ) ) {
            if( held_.remove( key ) ) changed = true;
        }
    }
    if( changed ) applyHandSelection_();
    // The held keys and the chord decide New zone's range (newZoneRange).
    updateZoneButtons_();
    return n;
}

void SSamplerEditor::applyHandSelection_()
{
    keyView_->update();
    padView_->update();
    if( chord_.isEmpty() ) return;
    SSamplerProgram *p = program();
    if( !p ) return;
    // Every zone covering a key of the chord, in the order the keys came:
    // set DIRECTLY, not as select-zones (the author, 2026-11-03: hand
    // selection is not an undo step, like a device note's pad selection).
    QVector<std::uint32_t> ids;
    for( int key : chord_ )
        for( std::uint32_t id : p->model().zonesCoveringKey( key ) )
            if( !ids.contains( id ) ) ids.append( id );
    if( ids != p->rawSelection() ) p->setSelection( ids );
}

// ---------------------------------------------------------------- the seams

QString SSamplerEditor::describe() const
{
    SSamplerProgram *p = program();
    const View v = view();
    QWidget *cur = stack_->currentWidget();
    View page = View::Key;
    for( View c : kViews )
        if( pageFor_( c ) == cur ) page = c;

    QStringList sizes;
    bool fixedAll = true;
    for( View c : kViews ) {
        QWidget *w = pageFor_( c );
        sizes << QStringLiteral( "%1:%2" ).arg( viewName( c ), sizeText( w->minimumSize() ) );
        fixedAll = fixedAll && isFixed( w );
    }

    const audio::twSamplerProgramModel emptyModel;
    const audio::twSamplerProgramModel &m = p ? p->model() : emptyModel;
    const int bank = p ? p->padBank() : 0;
    QStringList padKeys;
    for( int pad = 0; pad < SSamplerProgram::kPadsPerBank; ++pad ) {
        const int k = m.padKey( SSamplerProgram::padNumberOf( bank, pad ) );
        padKeys << ( k < 0 ? QStringLiteral( "-" ) : QString::number( k ) );
    }
    QList<int> held = held_.values();
    std::sort( held.begin(), held.end() );
    QStringList heldText;
    for( int k : held ) heldText << QString::number( k );

    QStringList zones, gaps;
    for( const ssamplerzones::ZoneInfo &z : ssamplerzones::zones( m ) ) {
        zones << QStringLiteral( "%1:%2-%3/%4-%5" )
                     .arg( z.id ).arg( z.keyLo ).arg( z.keyHi ).arg( z.velLo ).arg( z.velHi );
        if( !z.gaps.isEmpty() ) {
            QStringList g;
            for( const auto &r : z.gaps ) g << QStringLiteral( "%1-%2" ).arg( r.first ).arg( r.second );
            gaps << QStringLiteral( "%1:%2" ).arg( z.id ).arg( g.join( QLatin1Char( ',' ) ) );
        }
    }

    SActionHistory *h = SApplication::app().actionHistory();
    const int undoIndex = ( h && h->undoStack() ) ? h->undoStack()->index() : -1;

    QStringList menuItems;
    if( menuOpen_ )
        for( QAction *a : zoneMenu_->actions() )
            if( !a->isSeparator() )
                menuItems << QStringLiteral( "%1:%2:%3" )
                                 .arg( a->objectName() )
                                 .arg( a->isEnabled() ? 1 : 0 )
                                 .arg( a->text() );

    SSamplerViewBase *shown = shownView_();
    const QString dragDesc = shown ? shown->describeDrag() : QString();
    const QString dragText = dragDesc.isEmpty() ? QString() : viewName( page ) + QLatin1Char( ':' ) + dragDesc;

    const ZoneRange newRange = newZoneRange( -1 );
    QString delWhy;
    const QVector<std::uint32_t> delIds = zonesToDelete( &delWhy );

    return QStringLiteral( "open=1" )
        + QStringLiteral( "|view=" ) + viewName( v )
        + QStringLiteral( "|page=" ) + viewName( page )
        + QStringLiteral( "|pageSize=" ) + sizeText( stack_->minimumSize() )
        + QStringLiteral( "|pageFixed=%1" ).arg( isFixed( stack_ ) && isFixed( cur ) &&
                                                 stack_->minimumSize() == cur->minimumSize()
                                                     ? 1 : 0 )
        + QStringLiteral( "|sizes=" ) + sizes.join( QLatin1Char( ',' ) )
        + QStringLiteral( "|fixedAll=%1" ).arg( fixedAll ? 1 : 0 )
        + QStringLiteral( "|program=%1" ).arg( p ? 1 : 0 )
        + QStringLiteral( "|bank=%1" ).arg( bank )
        + QStringLiteral( "|pad=%1" ).arg( p ? p->pad() : 0 )
        + QStringLiteral( "|padKeys=" ) + padKeys.join( QLatin1Char( ',' ) )
        + QStringLiteral( "|selected=" ) + idList( selectedZones() )
        + QStringLiteral( "|held=" ) + heldText.join( QLatin1Char( ';' ) )
        + QStringLiteral( "|tap=%1" ).arg( sink_ ? 1 : 0 )
        + QStringLiteral( "|zones=" ) + zones.join( QLatin1Char( ';' ) )
        + QStringLiteral( "|gaps=" ) + gaps.join( QLatin1Char( ';' ) )
        + QStringLiteral( "|zoneShown=" )
        + ( zoneView_->shownZone() ? QString::number( zoneView_->shownZone() ) : QStringLiteral( "-" ) )
        + QStringLiteral( "|knobs=" ) + zoneView_->describeKnobs()
        + QStringLiteral( "|completions=" ) + xmlPane_->offered().join( QLatin1Char( ',' ) )
        + QStringLiteral( "|xml=" ) + xmlPane_->text()
        + QStringLiteral( "|xmlStatus=" ) + xmlPane_->status()
        + QStringLiteral( "|undoIndex=%1" ).arg( undoIndex )
        + QStringLiteral( "|title=" ) + windowTitle()
        + QStringLiteral( "|status=" ) + statusText()
        + QStringLiteral( "|windowType=" )
        + ( windowType() == Qt::Tool ? QStringLiteral( "tool" ) : QStringLiteral( "window" ) )
        // Proposal 57 Z1 (QBX-331), appended: what New zone and Delete would do,
        // from the functions the edits call, and the widgets' own state.
        + QStringLiteral( "|newZone=" )
        + ( newRange.ok() ? QStringLiteral( "%1-%2:%3" ).arg( newRange.lo ).arg( newRange.hi ).arg( newRange.rule )
                          : QStringLiteral( "refused:" ) + newRange.why )
        + QStringLiteral( "|deleteZones=" )
        + ( delIds.isEmpty() ? QStringLiteral( "refused:" ) + delWhy : idList( delIds ) )
        + QStringLiteral( "|buttons=zone-new:%1:%2;zone-delete:%3:%4" )
              .arg( zoneNew_->isEnabled() ? 1 : 0 )
              .arg( zoneNew_->toolTip() )
              .arg( zoneDelete_->isEnabled() ? 1 : 0 )
              .arg( zoneDelete_->toolTip() )
        + QStringLiteral( "|deleteKey=%1" ).arg( deleteKey_->isEnabled() ? 1 : 0 )
        // Proposal 57 Z2 (QBX-338), appended: the open zone menu as a user
        // sees it, item:enabled:label; empty while none is open.
        + QStringLiteral( "|menu=" ) + menuItems.join( QLatin1Char( ';' ) )
        // QBX-351 stage 3, appended: the drum-kit button's own state.
        + QStringLiteral( "|drumKit=%1:%2" )
              .arg( drumKit_->isEnabled() ? 1 : 0 )
              .arg( drumKit_->toolTip() )
        // QBX-379, appended: the zone edge drag in progress on the view shown
        // and the pointer shape that view shows.
        + QStringLiteral( "|drag=" ) + dragText
        + QStringLiteral( "|cursor=" ) + ( shown ? shown->cursorName() : QStringLiteral( "arrow" ) )
        // QBX-393, appended: the sound drag in progress on the view shown.
        + QStringLiteral( "|soundDrag=" ) + ( shown ? shown->describeSoundDrag() : QString() );
}

// ---------------------------------------------------------------- a drum kit

// "Build drum kit from folder…" (QBX-351 stage 3, objects/sampler CONTRACT
// invariant 40): the ONE flow (sdrumkitui) the media browser's folder menu
// runs too, aimed at THIS instance, addressed afresh (invariant 2).
bool SSamplerEditor::buildDrumKitFromFolder()
{
    QString refused;
    const QString folder = sdrumkitui::chooseFolder( this, &refused );
    if( folder.isEmpty() ) {
        // Cancelled: nothing changes, nothing said. Refused (QBX-388: "From
        // the vault…" with no vault, or a pick outside it): said.
        if( !refused.isEmpty() ) setStatus( refused );
        return false;
    }
    return buildDrumKitFrom( folder );
}

bool SSamplerEditor::buildDrumKitFrom( const QString &path )
{
    const sdrumkitui::Outcome o =
        sdrumkitui::buildOnInstance( this, currentTrackPath(), currentSlotIndex(), path );
    setStatus( sdrumkitui::lastMessage() );
    return o.ok;
}

// ------------------------------------------------------------- a zip dropped

// QBX-376 (objects/sampler CONTRACT 43; the author's decision of 2026-12-06):
// a zip dropped ANYWHERE in the editor builds a drum kit on this instance,
// through the flow the top bar's button runs after its chooser. What counts as
// a zip drop is the asset store's own reading (sarchivedrop::zipsOf: an OS
// drop's .zip URLs and a zip row's `file:` payload).
bool SSamplerEditor::carriesZip( const QMimeData *mime )
{
    return !sarchivedrop::zipsOf( mime ).isEmpty();
}

bool SSamplerEditor::carriesFolder( const QMimeData *mime )
{
    return !sarchivedrop::foldersOf( mime ).isEmpty();
}

bool SSamplerEditor::carriesKit( const QMimeData *mime )
{
    return carriesZip( mime ) || carriesFolder( mime );
}

// QBX-388 (objects/sampler CONTRACT 47): a FOLDER dropped anywhere in the
// editor builds a kit on this instance as a zip does, from every source a
// folder comes from -- an OS file manager, a local media-browser row, a VAULT
// row (a vault folder maps as `vault:` references, invariant 41). One kit
// source per drop: anything beside the folder is refused, nothing asked.
bool SSamplerEditor::kitDrop( QDropEvent *e, bool *built, QString *why )
{
    const QStringList folders = sarchivedrop::foldersOf( e->mimeData() );
    const QStringList zips    = sarchivedrop::zipsOf( e->mimeData() );
    if( folders.isEmpty() && zips.isEmpty() ) return false;
    *built = false;
    auto refuse = [this, why]( const QString &text ) {
        *why = text;
        qWarning().noquote() << "sampler editor: kit drop refused:" << text;
        setStatus( text );
        return true;
    };
    auto namesOf = []( const QStringList &paths ) {
        QStringList names;
        for( const QString &p : paths ) names << QFileInfo( p ).fileName();
        return names.join( QStringLiteral( ", " ) );
    };
    if( !folders.isEmpty() ) {
        if( folders.size() > 1 )
            return refuse( tr( "Drop one folder: a drum kit is built from one folder, and this drop "
                               "holds %1 (%2)." )
                               .arg( folders.size() )
                               .arg( namesOf( folders ) ) );
        // A folder with files or a zip beside it (an OS drop): which one the
        // kit is, nobody can say without asking.
        const QStringList files = sarchivedrop::filesOf( e->mimeData() );
        if( !files.isEmpty() )
            return refuse( tr( "A folder and files in one drop (%1, %2): drop the folder alone to "
                               "build a drum kit from it." )
                               .arg( QFileInfo( folders.front() ).fileName(), namesOf( files ) ) );
        e->acceptProposedAction();
        qInfo().noquote() << "sampler editor: folder dropped:" << folders.front();
        *built = buildDrumKitFrom( folders.front() );   // the key it landed on is ignored
        *why   = statusText();
        return true;
    }
    // A zip and audio files in one drop (QBX-378): neither a kit nor a layer
    // is what the user meant without asking, so it is REFUSED, nothing asked.
    const QStringList audio = outsideAudioOf( e->mimeData() );
    if( !audio.isEmpty() )
        return refuse( tr( "A zip and audio files in one drop (%1): drop the zip alone to build a "
                           "drum kit, or one audio file on a key, pad or zone." )
                           .arg( namesOf( zips + audio ) ) );
    if( zips.size() > 1 )
        return refuse( tr( "Drop one zip: a drum kit is built from one archive, and this drop holds "
                           "%1 (%2)." )
                           .arg( zips.size() )
                           .arg( namesOf( zips ) ) );
    e->acceptProposedAction();
    qInfo().noquote() << "sampler editor: zip dropped:" << zips.front();
    *built = buildDrumKitFrom( zips.front() );   // the key it landed on is ignored
    *why   = statusText();
    return true;
}

// ------------------------------------------------ audio dropped from outside

// QBX-378 (objects/sampler CONTRACT 44; the author's decision of 2026-12-06):
// an audio file dropped from OUTSIDE lands by the view it is over -- the drop
// rule (dropOn), its file copied into the project. A resource drag (the
// product's own rows) is never read as one.
QStringList SSamplerEditor::outsideAudioOf( const QMimeData *mime )
{
    QStringList out;
    if( !mime || mime->hasFormat( QStringLiteral( "application/x-smaragd-resource" ) ) ) return out;
    for( const QUrl &u : mime->urls() ) {
        if( !u.isLocalFile() ) continue;
        const QString path = u.toLocalFile();
        if( smedia::suffixAccepted( path, smedia::kAudio ) && !out.contains( path ) ) out << path;
    }
    return out;
}

bool SSamplerEditor::carriesOutsideAudio( const QMimeData *mime )
{
    return !outsideAudioOf( mime ).isEmpty() && !carriesKit( mime );
}

bool SSamplerEditor::outsideAudioDrop( const QMimeData *mime, int key, std::uint32_t zoneId,
                                       QString *why )
{
    const QStringList audio = outsideAudioOf( mime );
    auto fail = [this, why]( const QString &w ) {
        if( why ) *why = w;
        setStatus( w );
        return false;
    };
    if( audio.isEmpty() ) return fail( tr( "Only audio files can be dropped here." ) );
    // SEVERAL audio files are REFUSED (QBX-378's choice, the zip rule's
    // shape): one drop lands on one key, pad or zone, and taking the first
    // would silently drop the rest.
    if( audio.size() > 1 ) {
        QStringList names;
        for( const QString &a : audio ) names << QFileInfo( a ).fileName();
        qWarning().noquote() << "sampler editor: several audio files refused:" << names.join( "; " );
        return fail( tr( "Drop one audio file: one drop lands on one key, pad or zone, and this "
                         "drop holds %1 (%2)." )
                         .arg( audio.size() )
                         .arg( names.join( QStringLiteral( ", " ) ) ) );
    }
    qInfo().noquote() << "sampler editor: audio dropped from outside:" << audio.front();
    QString w;
    const bool ok = dropOn( QStringLiteral( "file:" ) + audio.front(), key, zoneId, &w );
    if( !ok ) return fail( w );
    if( why ) why->clear();
    return true;
}

void SSamplerEditor::dragEnterEvent( QDragEnterEvent *e )
{
    if( carriesKit( e->mimeData() ) ) e->acceptProposedAction();
}

void SSamplerEditor::dragMoveEvent( QDragMoveEvent *e )
{
    if( carriesKit( e->mimeData() ) )
        e->acceptProposedAction();
    else
        e->ignore();
}

void SSamplerEditor::dropEvent( QDropEvent *e )
{
    bool built = false;
    lastBodyDropWhy_.clear();
    kitDrop( e, &built, &lastBodyDropWhy_ );
}

bool SSamplerEditor::clickDrumKit()
{
    lastDrumKitOk_ = false;
    drumKit_->click();   // nothing on a greyed button, as for a user
    return lastDrumKitOk_;
}

bool SSamplerEditor::clickView( const QString &v )
{
    for( int i = 0; i < 4; ++i )
        if( viewName( kViews[i] ) == v ) {
            viewButton_[i]->click();
            return true;
        }
    return false;
}

bool SSamplerEditor::clickBank( int bank ) { return padView_->clickBank( bank ); }

bool SSamplerEditor::clickZoneNew()
{
    lastZoneEditOk_ = false;
    zoneNew_->click();   // nothing on a greyed button, as for a user
    return lastZoneEditOk_;
}

bool SSamplerEditor::clickZoneDelete()
{
    lastZoneEditOk_ = false;
    zoneDelete_->click();
    return lastZoneEditOk_;
}

namespace {

// The window QAction a key would trigger when no widget on the way up took the
// ShortcutOverride (spianorollview.cpp's helper, for the same seam).
QAction *shortcutThatWouldWin( QWidget *focus, const QKeySequence &seq )
{
    QWidget *win = focus->window();
    for( QAction *a : win->findChildren<QAction *>() ) {
        if( !a->isEnabled() || !a->shortcuts().contains( seq ) ) continue;
        for( QObject *o : a->associatedObjects() ) {
            QWidget *w = qobject_cast<QWidget *>( o );
            if( !w || w->window() != win || !w->isEnabled() ) continue;
            switch( a->shortcutContext() ) {
            case Qt::WidgetShortcut:
                if( w == focus ) return a;
                break;
            case Qt::WidgetWithChildrenShortcut:
                if( w == focus || w->isAncestorOf( focus ) ) return a;
                break;
            default:   // WindowShortcut, ApplicationShortcut
                return a;
            }
        }
    }
    return nullptr;
}

}  // namespace

bool SSamplerEditor::pressKey( const QString &key, const QString &focus )
{
    int qtKey = 0;
    if( key == QLatin1String( "Delete" ) ) qtKey = Qt::Key_Delete;
    else if( key == QLatin1String( "Backspace" ) ) qtKey = Qt::Key_Backspace;
    else if( key == QLatin1String( "Escape" ) ) qtKey = Qt::Key_Escape;   // cancels a zone edge drag
    else return false;
    QWidget *target = nullptr;
    if( focus == QLatin1String( "view" ) ) target = stack_->currentWidget();
    else if( focus == QLatin1String( "xml" ) )
        target = xmlPane_->findChild<QPlainTextEdit *>( QStringLiteral( "xmlEdit" ) );
    if( !target ) return false;

    // THROUGH THE SHORTCUT MAP, as a real key: the focus widget is offered a
    // ShortcutOverride first (QApplication carries it up to the window); only
    // when nobody accepted it does a matching window shortcut fire, and then
    // the key press is never delivered.
    QKeyEvent over( QEvent::ShortcutOverride, qtKey, Qt::NoModifier );
    over.ignore();
    QApplication::sendEvent( target, &over );
    if( !over.isAccepted() ) {
        if( QAction *a = shortcutThatWouldWin( target, QKeySequence( QKeyCombination( Qt::Key( qtKey ) ) ) ) ) {
            a->trigger();
            return true;
        }
    }
    QKeyEvent press( QEvent::KeyPress, qtKey, Qt::NoModifier );
    QApplication::sendEvent( target, &press );
    QKeyEvent release( QEvent::KeyRelease, qtKey, Qt::NoModifier );
    QApplication::sendEvent( target, &release );
    return true;
}

bool SSamplerEditor::rightClick( const QString &viewText, int key, int vel, int pad )
{
    View v = View::Key;
    if( !SSamplerProgram::viewFromText( viewText, v ) ) return false;
    QWidget *w = pageFor_( v );
    if( stack_->currentWidget() != w ) return false;   // a user clicks what is shown
    QPoint pos;
    switch( v ) {
    case View::Key:
        if( key < 0 || key > 127 ) return false;
        pos = SSamplerKeyView::keyCentre( key );
        break;
    case View::Map:
        if( key < 0 || key > 127 || vel < 0 || vel > 127 ) return false;
        pos = SSamplerMapView::pointFor( key, vel );
        break;
    case View::Pad:
        if( pad < 0 || pad >= SSamplerProgram::kPadsPerBank ) return false;
        pos = SSamplerPadView::cellRect( pad ).center();
        break;
    case View::Zone:
        pos = QPoint( 10, 10 );
        break;
    }
    // A new right-click replaces the menu that was open. The REAL event to the
    // view, so its own hit test and handler run; only popup() is skipped.
    menuOpen_      = false;
    suppressPopup_ = true;
    QContextMenuEvent ev( QContextMenuEvent::Mouse, pos, w->mapToGlobal( pos ) );
    QCoreApplication::sendEvent( w, &ev );
    suppressPopup_ = false;
    return menuOpen_;
}

// ------------------------------------------- the zone edge drag (QBX-379)

SSamplerViewBase *SSamplerEditor::shownView_() const
{
    return qobject_cast<SSamplerViewBase *>( stack_->currentWidget() );
}

bool SSamplerEditor::sendMouse_( SSamplerViewBase *view, QEvent::Type type, const QPoint &pos,
                                 Qt::MouseButtons buttons )
{
    if( !view ) return false;
    const Qt::MouseButton button = ( type == QEvent::MouseMove ) ? Qt::NoButton : Qt::LeftButton;
    QMouseEvent ev( type, QPointF( pos ), view->mapToGlobal( QPointF( pos ) ), button, buttons,
                    Qt::NoModifier );
    QCoreApplication::sendEvent( view, &ev );
    return true;
}

bool SSamplerEditor::dragPress( const QString &viewText, std::uint32_t zone, const QString &edgeText )
{
    View v = View::Key;
    ssampleredges::Edge edge = ssampleredges::Edge::None;
    if( !SSamplerProgram::viewFromText( viewText, v ) || !ssampleredges::edgeFromText( edgeText, &edge ) )
        return false;
    SSamplerViewBase *view = shownView_();
    ssampleredges::Surface surface = ssampleredges::Surface::Key;
    if( !view || view != pageFor_( v ) || !view->edgeSurface( &surface ) ) return false;
    SSamplerProgram *p = program();
    if( !p ) return false;
    QPoint pos;
    if( !ssampleredges::grabPoint( surface, ssamplerzones::zones( p->model() ), zone, edge, &pos ) )
        return false;
    sendMouse_( view, QEvent::MouseButtonPress, pos, Qt::LeftButton );
    return view->edgeDrag().active;
}

bool SSamplerEditor::dragMove( int to )
{
    SSamplerViewBase *view = shownView_();
    ssampleredges::Surface surface = ssampleredges::Surface::Key;
    if( !view || !view->edgeDrag().active || !view->edgeSurface( &surface ) ) return false;
    const SSamplerViewBase::EdgeDrag &d = view->edgeDrag();
    const QPoint pos = d.press + ssampleredges::stepPixels( surface, d.edge ) * ( to - d.from );
    return sendMouse_( view, QEvent::MouseMove, pos, Qt::LeftButton );
}

bool SSamplerEditor::dragMoveBy( int dx, int dy )
{
    SSamplerViewBase *view = shownView_();
    if( !view || !view->edgeDrag().active ) return false;
    return sendMouse_( view, QEvent::MouseMove, view->edgeDrag().press + QPoint( dx, dy ), Qt::LeftButton );
}

bool SSamplerEditor::dragRelease()
{
    SSamplerViewBase *view = shownView_();
    if( !view || !view->edgeDrag().active ) return false;
    return sendMouse_( view, QEvent::MouseButtonRelease, view->edgeDrag().last, Qt::NoButton );
}

bool SSamplerEditor::hover( const QString &viewText, std::uint32_t zone, const QString &edgeText,
                            int key, int vel )
{
    View v = View::Key;
    if( !SSamplerProgram::viewFromText( viewText, v ) ) return false;
    SSamplerViewBase *view = shownView_();
    ssampleredges::Surface surface = ssampleredges::Surface::Key;
    if( !view || view != pageFor_( v ) || !view->edgeSurface( &surface ) ) return false;
    QPoint pos;
    if( zone != 0 ) {
        ssampleredges::Edge edge = ssampleredges::Edge::None;
        SSamplerProgram *p = program();
        if( !p || !ssampleredges::edgeFromText( edgeText, &edge ) ||
            !ssampleredges::grabPoint( surface, ssamplerzones::zones( p->model() ), zone, edge, &pos ) )
            return false;
    } else if( v == View::Key && key >= 0 && key <= 127 ) {
        pos = SSamplerKeyView::keyCentre( key );
    } else if( v == View::Map && key >= 0 && key <= 127 && vel >= 0 && vel <= 127 ) {
        pos = SSamplerMapView::pointFor( key, vel );
    } else {
        return false;
    }
    return sendMouse_( view, QEvent::MouseMove, pos, Qt::NoButton );
}

// ------------------------------------------------ the sound drag (QBX-393)

namespace {

// Where `at` is on `view`: a key's centre on the Key view's keyboard, a pad
// cell's centre on the Pad view. False for anything else.
bool soundPoint( SSamplerViewBase *view, SSamplerViewBase *keyView, SSamplerViewBase *padView, int at,
                 QPoint *pos )
{
    if( view == keyView && at >= 0 && at <= 127 ) {
        *pos = SSamplerKeyView::keyCentre( at );
        return true;
    }
    if( view == padView && at >= 0 && at < SSamplerProgram::kPadsPerBank ) {
        *pos = SSamplerPadView::cellRect( at ).center();
        return true;
    }
    return false;
}

}  // namespace

bool SSamplerEditor::soundPress( const QString &viewText, int at )
{
    View v = View::Key;
    if( !SSamplerProgram::viewFromText( viewText, v ) ) return false;
    SSamplerViewBase *view = shownView_();
    if( !view || view != pageFor_( v ) ) return false;   // a user presses what is shown
    QPoint pos;
    if( !soundPoint( view, keyView_, padView_, at, &pos ) ) return false;
    sendMouse_( view, QEvent::MouseButtonPress, pos, Qt::LeftButton );
    return view->soundDrag().active;
}

bool SSamplerEditor::soundMove( int at )
{
    SSamplerViewBase *view = shownView_();
    QPoint pos;
    if( !view || !view->soundDrag().active || !soundPoint( view, keyView_, padView_, at, &pos ) )
        return false;
    return sendMouse_( view, QEvent::MouseMove, pos, Qt::LeftButton );
}

bool SSamplerEditor::soundMoveBy( int dx, int dy )
{
    SSamplerViewBase *view = shownView_();
    if( !view || !view->soundDrag().active ) return false;
    return sendMouse_( view, QEvent::MouseMove, view->soundDrag().press + QPoint( dx, dy ), Qt::LeftButton );
}

bool SSamplerEditor::soundRelease()
{
    SSamplerViewBase *view = shownView_();
    if( !view || !view->soundDrag().active ) return false;
    return sendMouse_( view, QEvent::MouseButtonRelease, view->soundDrag().last, Qt::NoButton );
}

bool SSamplerEditor::triggerMenuItem( const QString &item )
{
    if( !menuOpen_ || item.isEmpty() ) return false;
    for( QAction *a : zoneMenu_->actions() ) {
        if( a->isSeparator() || !a->text().startsWith( item ) ) continue;
        // A GREYED ITEM IS NOT CLICKABLE, but QAction::trigger() emits
        // whatever its enabled state: refused here, as the menu refuses it.
        if( !a->isEnabled() ) return false;
        menuOpen_ = false;   // the menu closes as the item is chosen
        a->trigger();
        return true;
    }
    return false;   // the menu does not offer it
}

namespace {

void sendPress( QWidget *w, const QPoint &pos )
{
    QMouseEvent press( QEvent::MouseButtonPress, QPointF( pos ), w->mapToGlobal( QPointF( pos ) ),
                       Qt::LeftButton, Qt::LeftButton, Qt::NoModifier );
    QCoreApplication::sendEvent( w, &press );
    QMouseEvent release( QEvent::MouseButtonRelease, QPointF( pos ),
                         w->mapToGlobal( QPointF( pos ) ), Qt::LeftButton, Qt::NoButton,
                         Qt::NoModifier );
    QCoreApplication::sendEvent( w, &release );
}

}  // namespace

bool SSamplerEditor::clickPad( int pad )
{
    if( pad < 0 || pad >= SSamplerProgram::kPadsPerBank ) return false;
    if( stack_->currentWidget() != padView_ ) return false;   // a user clicks what is shown
    sendPress( padView_, SSamplerPadView::cellRect( pad ).center() );
    return true;
}

bool SSamplerEditor::clickKey( int key )
{
    if( key < 0 || key > 127 || stack_->currentWidget() != keyView_ ) return false;
    sendPress( keyView_, SSamplerKeyView::keyCentre( key ) );
    return true;
}

bool SSamplerEditor::clickMap( int key, int vel )
{
    if( key < 0 || key > 127 || vel < 0 || vel > 127 || stack_->currentWidget() != mapView_ )
        return false;
    sendPress( mapView_, SSamplerMapView::pointFor( key, vel ) );
    return true;
}

QWidget *SSamplerEditor::knobById_( const QString &id ) const
{
    return zoneView_->dialFor( id );
}

bool SSamplerEditor::knobPress( const QString &id )
{
    auto *d = qobject_cast<QAbstractSlider *>( knobById_( id ) );
    if( !d || !d->isEnabled() || stack_->currentWidget() != zoneView_ ) return false;
    d->setSliderDown( true );   // Qt's own spelling of what a press does
    return true;
}

bool SSamplerEditor::knobSet( const QString &id, double value )
{
    if( stack_->currentWidget() != zoneView_ ) return false;
    return zoneView_->setKnob( id, value );
}

bool SSamplerEditor::knobRelease( const QString &id )
{
    auto *d = qobject_cast<QAbstractSlider *>( knobById_( id ) );
    if( !d ) return false;
    d->setSliderDown( false );
    return true;
}

bool SSamplerEditor::xmlType( const QString &text, int cursor )
{
    xmlPane_->typeText( text, cursor );
    return true;
}

bool SSamplerEditor::xmlAcceptCompletion( const QString &choice )
{
    return xmlPane_->acceptCompletion( choice );
}

bool SSamplerEditor::xmlApply()
{
    // Through the button, so the clicked -> apply wiring is on the path.
    auto *b = findChild<QPushButton *>( QStringLiteral( "xmlApply" ) );
    if( !b ) return false;
    b->click();
    return xmlPane_->status() == tr( "Applied." );
}

bool SSamplerEditor::dropTarget_( const QString &target, SSamplerViewBase **viewOut,
                                  QPoint *posOut ) const
{
    SSamplerViewBase *view = nullptr;
    QPoint pos;
    const QStringList t = target.split( QLatin1Char( ':' ) );
    if( t.value( 0 ) == QLatin1String( "key" ) && t.size() == 2 ) {
        view = keyView_;
        pos  = SSamplerKeyView::keyCentre( t[1].toInt() );
    } else if( t.value( 0 ) == QLatin1String( "pad" ) && t.size() == 2 ) {
        view = padView_;
        pos  = SSamplerPadView::cellRect( t[1].toInt() ).center();
    } else if( t.value( 0 ) == QLatin1String( "map" ) && t.size() == 3 ) {
        view = mapView_;
        pos  = SSamplerMapView::pointFor( t[1].toInt(), t[2].toInt() );
    } else if( t.value( 0 ) == QLatin1String( "zone" ) ) {
        view = zoneView_;
        pos  = QPoint( 10, 10 );
    }
    *viewOut = view;
    *posOut  = pos;
    return view != nullptr;
}

bool SSamplerEditor::dropResource( const QString &payload, const QString &target )
{
    SSamplerViewBase *view = nullptr;
    QPoint pos;
    if( !dropTarget_( target, &view, &pos ) ) return false;
    if( stack_->currentWidget() != view ) {
        setStatus( tr( "Drop target is not the view shown." ) );
        return false;
    }
    QMimeData mime;
    mime.setData( QStringLiteral( "application/x-smaragd-resource" ), payload.toUtf8() );
    QDragEnterEvent enter( pos, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier );
    QCoreApplication::sendEvent( view, &enter );
    if( !enter.isAccepted() ) return false;
    // The DragMove too (QBX-376): a move the view ignores refuses the drop,
    // as Qt refuses it then; it starts with the enter's verdict.
    QDragMoveEvent move( pos, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier );
    move.setAccepted( true );
    QCoreApplication::sendEvent( view, &move );
    if( !move.isAccepted() ) {
        setStatus( tr( "Nothing to drop on there." ) );
        return false;
    }
    QDropEvent drop( QPointF( pos ), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier );
    QCoreApplication::sendEvent( view, &drop );
    return view->lastDropSubmitted();
}

QString SSamplerEditor::dropFiles( const QStringList &paths, const QString &at )
{
    QList<QUrl> urls;
    for( const QString &p : paths ) urls << QUrl::fromLocalFile( QFileInfo( p ).absoluteFilePath() );
    QMimeData mime;
    mime.setUrls( urls );
    return dropMime( mime, at );
}

QString SSamplerEditor::dropMime( const QMimeData &mime, const QString &at )
{
    QWidget *target = nullptr;
    SSamplerViewBase *view = nullptr;
    QPoint pos( 1, 1 );
    if( at == QLatin1String( "editor" ) ) {
        target = this;   // the body: sent to the editor itself, beside the views
    } else {
        if( !dropTarget_( at, &view, &pos ) ) return QStringLiteral( "no drop target \"%1\"" ).arg( at );
        if( stack_->currentWidget() != view ) return QStringLiteral( "the drop target is not the view shown" );
        target = view;
    }
    // sendEvent() delivers to a widget whatever it says; Qt delivers a real
    // drag only to one that accepts drops.
    if( !target->acceptDrops() ) return QStringLiteral( "the drop target takes no drops" );
    // The THREE events, as the shell's dropFilesOn sends them; the move starts
    // with the enter's verdict, as Qt carries it over, and a view that ignores
    // the move refuses the drop. Qt delivers the move and the drop to the
    // widget that ACCEPTED the enter: for a zip from outside that is the
    // editor's body, whichever view it is over (measured).
    QDragEnterEvent enter( pos, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier );
    QCoreApplication::sendEvent( target, &enter );
    if( !enter.isAccepted() ) return QStringLiteral( "the editor takes no such drop" );
    QDragMoveEvent move( pos, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier );
    move.setAccepted( true );
    QCoreApplication::sendEvent( target, &move );
    if( !move.isAccepted() ) return QStringLiteral( "the editor refused the drag move" );
    QDropEvent drop( QPointF( pos ), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier );
    QCoreApplication::sendEvent( target, &drop );
    if( !drop.isAccepted() ) {
        const QString why = view ? view->lastDropWhy() : lastBodyDropWhy_;
        return why.isEmpty() ? QStringLiteral( "the editor refused the drop" ) : why;
    }
    return QString();
}
