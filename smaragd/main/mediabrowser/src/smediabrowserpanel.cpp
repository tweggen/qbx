#include "app/mediabrowser/smediabrowserpanel.h"
#include "app/model/suifonts.h"

#include "app/media/sdelayedlocalsource.h"
#include "app/media/slocalmediasource.h"
#include "app/media/smediacache.h"
#include "app/media/smediaref.h"
#include "app/media/smediaregistry.h"
#include "app/media/smediasource.h"
#include "app/media/smediatypes.h"
#include "app/servicesui/soptions.h"
#include "app/shell/ssettings.h"

#include "tw/core/twlog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QApplication>
#include <QDir>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFileInfo>
#include <QFontMetrics>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMimeData>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>

#include <memory>

namespace {

// Item data roles. The entry is carried ON the item so describe(), the drag
// and the lazy expand all read ONE copy of it — a parallel row vector would be
// a second model to keep in step with the tree the user actually sees.
constexpr int kRolePath   = Qt::UserRole + 1;   // source-relative path
constexpr int kRoleIsDir  = Qt::UserRole + 2;
constexpr int kRoleSize   = Qt::UserRole + 3;
constexpr int kRoleLoaded = Qt::UserRole + 4;   // a dir whose children arrived

// The debounce the design names (§B.4). 250 ms is long enough that typing
// "kick" issues one walk rather than four, and short enough to feel live.
constexpr int kSearchDebounceMs = 250;

}   // namespace

// Decimal (1000-based) k/M/G, at most 3 significant digits, no "B" and no
// prefix letter under 1000 bytes (task §k; no existing convention to match —
// SExternFileList uses QLocale::formattedDataSize() (so did SCleanupDialog,
// retired in QBX-197),
// which is binary/locale-dependent and spells out "bytes"/"KiB"/etc., not the
// fixed-width form asked for here). `v` is reduced by repeated /1000 into
// [1,1000) and the decimal count follows its own digit width (2/1/0) — but
// ROUNDING a boundary value can itself carry the result across a width it was
// not computed for, in two different ways, so both are re-checked against
// what was actually printed rather than trusted from `v` alone:
//   * across a UNIT boundary — 999.6k must print "1.00M", not "1000k";
//   * across a DECIMALS boundary within the same unit — 9.999k rounds to
//     "10.00" at 2 decimals, which is 4 significant digits; it must reprint
//     at 1 decimal as "10.0k".
// Each loop iteration below can only move `unit` up (capped at G) or move
// `decimals` down one step of {2,1,0}, so it always terminates.
QString mediaBrowserFormatSize( qint64 bytes )
{
    if( bytes < 0 ) return QString();
    if( bytes < 1000 ) return QString::number( bytes );

    static const char *kUnits[] = { "k", "M", "G" };
    double v = (double) bytes;
    int unit = -1;
    while( v >= 1000.0 && unit < 2 ) {
        v /= 1000.0;
        ++unit;
    }

    for( ;; ) {
        const int decimals = ( v < 10.0 ) ? 2 : ( v < 100.0 ? 1 : 0 );
        const QString s = QString::number( v, 'f', decimals );
        const double rounded = s.toDouble();
        if( rounded >= 1000.0 && unit < 2 ) {
            v = rounded / 1000.0;
            ++unit;
            continue;
        }
        const int neededDecimals = ( rounded < 10.0 ) ? 2 : ( rounded < 100.0 ? 1 : 0 );
        if( neededDecimals != decimals ) {
            v = rounded;
            continue;
        }
        return s + QString::fromLatin1( kUnits[unit] );
    }
}

// --------------------------------------------------------------------------
// SMediaBrowserTree
// --------------------------------------------------------------------------

SMediaBrowserTree::SMediaBrowserTree( SMediaBrowserPanel *owner, QWidget *parent )
    : QTreeWidget( parent ), owner_( owner )
{
}

// OS drops (QBX-373, item 14): only what a drop provider takes.
void SMediaBrowserTree::dragEnterEvent( QDragEnterEvent *e )
{
    if( owner_ && owner_->acceptsDrop( e->mimeData() ) ) e->acceptProposedAction();
    else e->ignore();
}

void SMediaBrowserTree::dragMoveEvent( QDragMoveEvent *e )
{
    if( owner_ && owner_->acceptsDrop( e->mimeData() ) ) e->acceptProposedAction();
    else e->ignore();
}

void SMediaBrowserTree::dropEvent( QDropEvent *e )
{
    if( !owner_ || !owner_->acceptsDrop( e->mimeData() ) ) { e->ignore(); return; }
    e->acceptProposedAction();
    owner_->takeDrop( e->mimeData() );
}

void SMediaBrowserTree::startDrag( Qt::DropActions /*supportedActions*/ )
{
    // ONE payload spelling, and it is the resources dock's (§A.1): that is the
    // whole reason gate 2 needs no timeline change at all.
    const QTreeWidgetItem *item = currentItem();
    if( !item || !owner_ ) return;
    QMimeData *mime = owner_->mimeForItem( item );
    if( !mime ) return;    // a browse-only row, or a folder with no local path

    QDrag *drag = new QDrag( this );
    drag->setMimeData( mime );

    // The ghost pixmap, lifted from SExternFileList::startDrag so the two docks
    // look the same in the hand.
    const QString  label = item->text( 0 );
    QFontMetrics   fm( font() );
    const int w = fm.horizontalAdvance( label ) + 16;
    const int h = fm.height() + 8;
    QPixmap pm( w, h );
    pm.fill( QColor( 60, 60, 90, 220 ) );
    {
        QPainter pp( &pm );
        pp.setPen( Qt::white );
        pp.drawRect( 0, 0, w - 1, h - 1 );
        pp.drawText( pm.rect(), Qt::AlignCenter, label );
    }
    drag->setPixmap( pm );
    drag->setHotSpot( QPoint( w / 2, h / 2 ) );

    drag->exec( Qt::CopyAction );
}

// --------------------------------------------------------------------------
// construction
// --------------------------------------------------------------------------

SMediaBrowserPanel::SMediaBrowserPanel( QWidget *parent )
    : QWidget( parent )
{
    buildUi();
    registerBuiltinSources();
    reloadSourceCombo();
    restoreState();
    updateFooter();
}

SMediaBrowserPanel::~SMediaBrowserPanel()
{
    cancelAll();
}

void SMediaBrowserPanel::buildUi()
{
    // The sizing policy is SExternFileList's, verbatim and for its reason: a
    // QTreeWidget is Expanding by default, so without a cap QMainWindow hands
    // this dock all the resize space and pins the arranger at its minimum.
    setSizePolicy( QSizePolicy::Preferred, QSizePolicy::Expanding );
    setMinimumWidth( 200 );
    setMaximumWidth( 360 );
    setMinimumHeight( 100 );

    QVBoxLayout *root = new QVBoxLayout( this );
    root->setContentsMargins( 4, 4, 4, 4 );
    root->setSpacing( 3 );

    // Row 1: source + media type.
    QHBoxLayout *row1 = new QHBoxLayout;
    row1->setSpacing( 3 );
    sourceCombo_ = new QComboBox( this );
    sourceCombo_->setToolTip( tr( "Media source" ) );
    row1->addWidget( sourceCombo_, 1 );

    filterButton_ = new QToolButton( this );
    filterButton_->setText( tr( "Media type" ) );
    filterButton_->setPopupMode( QToolButton::InstantPopup );
    filterMenu_ = new QMenu( filterButton_ );
    // One entry per CATEGORY, so the control is multi-category by shape — the
    // requester asked for a checkbox list. The MVP registers only Audio, so
    // the menu shows one entry (§B.3).
    QAction *audio = filterMenu_->addAction( tr( "Audio" ) );
    audio->setCheckable( true );
    audio->setData( (int) smedia::Audio );
    // QBX-373 (the author's decision of 2026-12-06): archives are media too,
    // read through this same filter; a zip row then offers what the row menu
    // has for it (item 12).
    QAction *archives = filterMenu_->addAction( tr( "Archives" ) );
    archives->setCheckable( true );
    archives->setData( (int) smedia::Archive );
    filterButton_->setMenu( filterMenu_ );
    row1->addWidget( filterButton_ );
    root->addLayout( row1 );

    // Row 2: up + path.
    QHBoxLayout *row2 = new QHBoxLayout;
    row2->setSpacing( 3 );
    upButton_ = new QToolButton( this );
    upButton_->setText( QStringLiteral( "Up" ) );
    upButton_->setToolTip( tr( "Up one level" ) );
    row2->addWidget( upButton_ );
    pathEdit_ = new QLineEdit( this );
    pathEdit_->setPlaceholderText( tr( "path" ) );
    row2->addWidget( pathEdit_, 1 );
    root->addLayout( row2 );

    // Row 3: search + recurse.
    QHBoxLayout *row3 = new QHBoxLayout;
    row3->setSpacing( 3 );
    searchEdit_ = new QLineEdit( this );
    searchEdit_->setPlaceholderText( tr( "search..." ) );
    searchEdit_->setClearButtonEnabled( true );
    row3->addWidget( searchEdit_, 1 );
    recursiveBox_ = new QCheckBox( tr( "recurse" ), this );
    row3->addWidget( recursiveBox_ );
    root->addLayout( row3 );

    // The inline banner (§B.4): an unreachable source names its error HERE,
    // with Retry, rather than in a modal nobody asked for.
    banner_ = new QFrame( this );
    banner_->setFrameShape( QFrame::StyledPanel );
    QHBoxLayout *bl = new QHBoxLayout( banner_ );
    bl->setContentsMargins( 4, 2, 4, 2 );
    bannerLabel_ = new QLabel( banner_ );
    bannerLabel_->setWordWrap( true );
    bl->addWidget( bannerLabel_, 1 );
    bannerRetry_ = new QPushButton( tr( "Retry" ), banner_ );
    bl->addWidget( bannerRetry_ );
    banner_->hide();
    root->addWidget( banner_ );

    tree_ = new SMediaBrowserTree( this, this );
    // THE TREE FONT (QBX-102): the same font the Extern file list uses, i.e.
    // the dock-title font.
    tree_->setFont( suifonts::treeFont() );
    tree_->setColumnCount( 1 );
    tree_->setHeaderLabels( { tr( "Name" ) } );
    // One column now (AC-d1): the size that used to live beside it is a
    // tooltip instead (see makeItem()) — a narrow dock has no room to spare
    // on a "12.3M" that is rarely what the user is scanning for, and with
    // only one column there is no stretch/resize split to maintain between
    // it and a Size column.
    tree_->header()->setStretchLastSection( true );
    // Roughly two 'M's per level: Qt's default indent is wide enough that a
    // sample library's directory nesting pushes the name off the right edge
    // of a narrow dock well before the tree runs out of depth.
    tree_->setIndentation( 2 * tree_->fontMetrics().horizontalAdvance( 'M' ) );
    tree_->setDragEnabled( true );
    tree_->setDragDropMode( QAbstractItemView::DragOnly );
    // ...and yet it takes an OS DROP (QBX-373, item 14): DragOnly clears the
    // viewport's flag, and the viewport is the widget a drop is delivered to.
    // Which drops it takes is the drop providers' answer (acceptsDrop()).
    tree_->viewport()->setAcceptDrops( true );
    tree_->setSelectionMode( QAbstractItemView::SingleSelection );
    tree_->setUniformRowHeights( true );
    // Double-click NAVIGATES into a directory (onItemDoubleClicked), so it
    // must not ALSO toggle the expander: the tree is repopulated by the
    // navigation, and the toggle would issue a lazy listDirectory for a row
    // that is about to be deleted. The triangle still expands in place.
    tree_->setExpandsOnDoubleClick( false );
    // A right-click asks the registered providers for the row's items
    // (QBX-370, CONTRACT item 13); the panel itself adds none.
    tree_->setContextMenuPolicy( Qt::CustomContextMenu );
    root->addWidget( tree_, 1 );

    footer_ = new QLabel( this );
    footer_->setTextInteractionFlags( Qt::TextSelectableByMouse );
    root->addWidget( footer_ );

    debounce_ = new QTimer( this );
    debounce_->setSingleShot( true );
    debounce_->setInterval( kSearchDebounceMs );

    connect( sourceCombo_, QOverload<int>::of( &QComboBox::activated ),
             this, &SMediaBrowserPanel::onSourceComboActivated );
    connect( &SMediaRegistry::instance(), &SMediaRegistry::sourcesChanged,
             this, &SMediaBrowserPanel::onRegistryChanged );
    connect( pathEdit_, &QLineEdit::returnPressed,
             this, &SMediaBrowserPanel::onPathEdited );
    connect( upButton_, &QToolButton::clicked,
             this, &SMediaBrowserPanel::onUpClicked );
    connect( searchEdit_, &QLineEdit::textChanged,
             this, &SMediaBrowserPanel::onSearchTextChanged );
    connect( debounce_, &QTimer::timeout,
             this, &SMediaBrowserPanel::onDebounceFired );
    connect( recursiveBox_, &QCheckBox::toggled,
             this, &SMediaBrowserPanel::onRecursiveToggled );
    connect( filterMenu_, &QMenu::triggered,
             this, [this]( QAction * ) { onFilterMenuChanged(); } );
    connect( tree_, &QTreeWidget::itemExpanded,
             this, &SMediaBrowserPanel::onItemExpanded );
    connect( tree_, &QTreeWidget::itemDoubleClicked,
             this, &SMediaBrowserPanel::onItemDoubleClicked );
    connect( bannerRetry_, &QPushButton::clicked,
             this, &SMediaBrowserPanel::onRetryClicked );
    connect( tree_, &QWidget::customContextMenuRequested,
             this, &SMediaBrowserPanel::onContextMenuRequested );
}

void SMediaBrowserPanel::registerBuiltinSources()
{
    // Registering is NOT contacting: SLocalMediaSource's constructor does no
    // I/O, and nothing is listed until a source is SELECTED (§B.4). The panel
    // OWNS this one; the registry deliberately owns none of its sources.
    if( SMediaRegistry::instance().source( QStringLiteral( "local" ) ) ) return;
    localSource_ = new SLocalMediaSource( this );
    SMediaRegistry::instance().registerSource( localSource_ );

    // The gate-3 test provider, and ONLY under SMARAGD_MEDIA_TEST_SOURCE=1: a
    // user must never find "Delayed local (test)" in the source combo. It is
    // what makes the deferred `media:` branch gateable with no network — the
    // same instinct as twtestclap.
    if( SDelayedLocalSource::isEnabled()
        && !SMediaRegistry::instance().source(
               SDelayedLocalSource::sourceIdString() ) ) {
        delayedSource_ = new SDelayedLocalSource( this );
        SMediaRegistry::instance().registerSource( delayedSource_ );
    }
}

void SMediaBrowserPanel::reloadSourceCombo()
{
    const QString want = sourceId_.isEmpty()
        ? SSettings::instance()
              .value( SOpt::MediaLastSourceId,
                      SOpt::def( SOpt::MediaLastSourceId ) ).toString()
        : sourceId_;

    QSignalBlocker block( sourceCombo_ );
    sourceCombo_->clear();
    for( const QString &id : SMediaRegistry::instance().sourceIds() ) {
        SMediaSource *s = SMediaRegistry::instance().source( id );
        sourceCombo_->addItem( s ? s->displayName() : id, id );
    }
    const int idx = sourceCombo_->findData( want );
    if( idx >= 0 ) sourceCombo_->setCurrentIndex( idx );
}

void SMediaBrowserPanel::restoreState()
{
    SSettings &st = SSettings::instance();
    sourceId_ = st.value( SOpt::MediaLastSourceId,
                          SOpt::def( SOpt::MediaLastSourceId ) ).toString();
    categoryMask_ = st.value( SOpt::MediaCategoryMask,
                              SOpt::def( SOpt::MediaCategoryMask ) ).toInt();
    recursive_ = st.value( SOpt::MediaSearchRecursive,
                           SOpt::def( SOpt::MediaSearchRecursive ) ).toBool();
    path_ = st.value( QString( SOpt::MediaLastPath ) + '/' + sourceId_,
                      QString() ).toString();
    if( path_.isEmpty() ) path_ = defaultPathForSource( sourceId_ );

    QSignalBlocker b1( recursiveBox_ );
    recursiveBox_->setChecked( recursive_ );
    pathEdit_->setText( path_ );
    for( QAction *a : filterMenu_->actions() )
        a->setChecked( ( categoryMask_ & a->data().toInt() ) != 0 );

    const int idx = sourceCombo_->findData( sourceId_ );
    if( idx >= 0 ) {
        QSignalBlocker b2( sourceCombo_ );
        sourceCombo_->setCurrentIndex( idx );
    }
}

QString SMediaBrowserPanel::defaultPathForSource( const QString &sourceId ) const
{
    if( sourceId != QStringLiteral( "local" ) ) return QString();
    // §B.4's first-run rule: the last Insert-sample directory is the one place
    // the app already remembers where THIS user keeps audio, so it beats a
    // generic Music folder; Music beats home; home always exists.
    const QString last = SSettings::instance().lastDir( QStringLiteral( "sample" ) );
    if( !last.isEmpty() && QFileInfo( last ).isDir() )
        return QDir::fromNativeSeparators( last );
    const QString music =
        QStandardPaths::writableLocation( QStandardPaths::MusicLocation );
    if( !music.isEmpty() && QFileInfo( music ).isDir() )
        return QDir::fromNativeSeparators( music );
    return QDir::fromNativeSeparators( QDir::homePath() );
}

void SMediaBrowserPanel::showEvent( QShowEvent *event )
{
    QWidget::showEvent( event );
    // FIRST SHOW is the first legal moment to contact anything. A headless run
    // never shows the dock, which is what keeps a qxa case from opening a
    // source no verb asked for.
    if( !opened_ ) openCurrentSource();
}

// --------------------------------------------------------------------------
// source / request plumbing
// --------------------------------------------------------------------------

void SMediaBrowserPanel::openCurrentSource()
{
    cancelAll();
    if( source_ ) {
        disconnect( source_, nullptr, this, nullptr );
        source_ = nullptr;
    }

    source_ = SMediaRegistry::instance().source( sourceId_ );
    if( !source_ ) {
        opened_ = false;
        tree_->clear();
        showBanner( tr( "Source \"%1\" is not available." ).arg( sourceId_ ) );
        updateFooter();
        return;
    }
    opened_ = true;

    connect( source_, &SMediaSource::entriesReady,
             this, &SMediaBrowserPanel::onEntriesReady, Qt::UniqueConnection );
    connect( source_, &SMediaSource::requestFailed,
             this, &SMediaBrowserPanel::onRequestFailed, Qt::UniqueConnection );
    connect( source_, &QObject::destroyed, this, [this]( QObject * ) {
        source_ = nullptr;
        opened_ = false;
    } );

    source_->setSuffixFilter( smedia::suffixesFor( categoryMask_ ) );
    if( path_.isEmpty() ) path_ = defaultPathForSource( sourceId_ );
    pathEdit_->setText( path_ );
    refreshRoot();
}

void SMediaBrowserPanel::cancelAll()
{
    if( source_ ) {
        if( rootRequest_ ) source_->cancel( rootRequest_ );
        for( auto it = expandRequests_.constBegin();
             it != expandRequests_.constEnd(); ++it )
            source_->cancel( it.key() );
    }
    rootRequest_ = 0;
    expandRequests_.clear();
}

void SMediaBrowserPanel::refreshRoot()
{
    if( !source_ ) return;

    // SUPERSEDE, do not race: the old request's id stops being the one we are
    // displaying the instant the new one is issued, so a batch still in flight
    // for it is dropped by onEntriesReady whatever the timing. The cancel is
    // a courtesy that saves the walk, not the correctness property.
    cancelAll();
    tree_->clear();
    reexpand_.clear();
    truncated_ = 0;
    error_.clear();
    hideBanner();

    if( mode_ == Search && !needle_.isEmpty() ) {
        // The search carries its OWN suffix list: a request is a snapshot of
        // the whole query, so a filter change mid-walk cannot make the result
        // disagree with the request that asked for it (app/media CONTRACT).
        rootRequest_ = source_->search( path_, needle_, recursive_,
                                        smedia::suffixesFor( categoryMask_ ) );
    } else {
        mode_ = Browse;
        rootRequest_ = source_->listDirectory( path_ );
    }
    updateFooter();
}

void SMediaBrowserPanel::onEntriesReady( int requestId,
                                         const QVector<SMediaEntry> &batch,
                                         bool final, int truncatedCount )
{
    if( requestId == rootRequest_ ) {
        appendEntries( nullptr, batch );
        if( final ) {
            rootRequest_ = 0;
            truncated_   = truncatedCount;
            if( truncatedCount > 0 )
                TW_LOGW( "media", "browser: listing truncated, at least %d "
                                  "entries not shown", truncatedCount );
        }
        updateFooter();
        return;
    }

    auto it = expandRequests_.find( requestId );
    if( it != expandRequests_.end() ) {
        QTreeWidgetItem *parent = it.value();
        if( parent ) {
            appendEntries( parent, batch );
            if( final ) parent->setData( 0, kRoleLoaded, true );
        }
        if( final ) expandRequests_.erase( it );
        updateFooter();
        return;
    }

    // Not one of ours: a batch from a SUPERSEDED request. Dropped by ID
    // (inv. 2) — this is the line that stops a stale walk repainting over a
    // newer one, and it must never become a "cancelled?" flag test.
}

void SMediaBrowserPanel::onRequestFailed( int requestId, const QString &message )
{
    if( requestId == rootRequest_ ) {
        rootRequest_ = 0;
        error_       = message;
        showBanner( message );
        updateFooter();
        return;
    }
    auto it = expandRequests_.find( requestId );
    if( it != expandRequests_.end() ) {
        if( it.value() ) {
            it.value()->setData( 0, kRoleLoaded, true );
            // Drop the "expander" placeholder: a dir that cannot be listed must
            // not keep offering to be expanded forever.
            while( it.value()->childCount() > 0 )
                delete it.value()->takeChild( 0 );
        }
        expandRequests_.erase( it );
        error_ = message;
        showBanner( message );
        updateFooter();
    }
}

// --------------------------------------------------------------------------
// rows
// --------------------------------------------------------------------------

QTreeWidgetItem *SMediaBrowserPanel::makeItem( const SMediaEntry &entry ) const
{
    QTreeWidgetItem *item = new QTreeWidgetItem;
    item->setText( 0, entry.name );
    // Size is no longer a column (AC-d1); a FILE row gets it as a tooltip
    // instead, in the same mediaBrowserFormatSize() spelling the column used
    // to show. A directory's size is unknown (entry.sizeBytes < 0) and gets
    // no tooltip at all, rather than a misleading "-1" or an empty one that
    // still pops up.
    //
    // A source that keeps TAGS (CanTag; the vault, QBX-372) adds the file's
    // tags as a second line, so the user reads them where the size is. Asked
    // of the source (tagsOf(), synchronous: the vault answers from its
    // in-memory index), so a re-list after a tag edit shows the new ones.
    if( !entry.isDir ) {
        QStringList tip;
        if( entry.sizeBytes >= 0 )
            tip << tr( "Size: %1" ).arg( mediaBrowserFormatSize( entry.sizeBytes ) );
        if( source_ && ( source_->caps() & SMediaSource::CanTag ) ) {
            const QStringList tags = source_->tagsOf( entry.ref.path );
            if( !tags.isEmpty() )
                tip << tr( "Tags: %1" ).arg( tags.join( QStringLiteral( ", " ) ) );
        }
        if( !tip.isEmpty() ) item->setToolTip( 0, tip.join( QLatin1Char( '\n' ) ) );
    }
    item->setData( 0, kRolePath, entry.ref.path );
    item->setData( 0, kRoleIsDir, entry.isDir );
    item->setData( 0, kRoleSize, (qlonglong) entry.sizeBytes );
    item->setData( 0, kRoleLoaded, false );
    if( entry.isDir ) {
        // A placeholder child so the expander appears; the real children arrive
        // on the first expand (lazy listDirectory, §B.4).
        item->addChild( new QTreeWidgetItem( QStringList{ QStringLiteral( "..." ) } ) );
        // A folder drags as a FOLDER (QBX-388, item 15: mimeForItem), unless
        // the source cannot drag it (the vault's Trash) or it has no local
        // path (a source that needs a fetch).
        if( ( source_ && !source_->canDrag( entry.ref.path ) )
            || ( source_ && source_->dragPayload( entry.ref.path ).isEmpty()
                 && ( source_->caps() & SMediaSource::NeedsFetch ) ) )
            item->setFlags( item->flags() & ~Qt::ItemIsDragEnabled );
    } else if( source_ && !source_->canDrag( entry.ref.path ) ) {
        // A BROWSE-ONLY file (QBX-370: the vault's Trash): no drag flag, and
        // mimeForItem() builds nothing for it either.
        item->setFlags( item->flags() & ~Qt::ItemIsDragEnabled );
    }
    return item;
}

void SMediaBrowserPanel::appendEntries( QTreeWidgetItem *parent,
                                        const QVector<SMediaEntry> &batch )
{
    if( batch.isEmpty() ) return;
    // FEED THE CACHE WHAT THE LISTING KNEW (§B.6). A `media:` drag payload
    // carries an SMediaRef and nothing else — that is what keeps the arranger's
    // new branch five lines long — so the browser is the only thing in the
    // process that ever holds an entry's etag / mtime / size, and the content
    // key needs all three to be able to notice that a remote file CHANGED.
    for( const SMediaEntry &e : batch ) SMediaCache::instance().noteEntry( e );
    if( parent ) {
        // Drop the placeholder on the first real child.
        if( parent->childCount() == 1
            && !parent->child( 0 )->data( 0, kRolePath ).isValid() )
            delete parent->takeChild( 0 );
        for( const SMediaEntry &e : batch ) parent->addChild( makeItem( e ) );
    } else {
        for( const SMediaEntry &e : batch )
            tree_->addTopLevelItem( makeItem( e ) );
    }
    // reload() asked for these directories to come back expanded: expand
    // each as its row arrives, through the same lazy listDirectory a click on
    // the triangle issues (its own children may be in reexpand_ too).
    if( reexpand_.isEmpty() ) return;
    const int n = parent ? parent->childCount() : tree_->topLevelItemCount();
    for( int i = 0; i < n; ++i ) {
        QTreeWidgetItem *c = parent ? parent->child( i ) : tree_->topLevelItem( i );
        if( !c->data( 0, kRoleIsDir ).toBool() ) continue;
        if( !reexpand_.remove( c->data( 0, kRolePath ).toString() ) ) continue;
        c->setExpanded( true );
        onItemExpanded( c );
    }
}

void SMediaBrowserPanel::collectRows( QTreeWidgetItem *parent,
                                      QVector<QTreeWidgetItem *> &out ) const
{
    const int n = parent ? parent->childCount() : tree_->topLevelItemCount();
    for( int i = 0; i < n; ++i ) {
        QTreeWidgetItem *child =
            parent ? parent->child( i ) : tree_->topLevelItem( i );
        if( !child->data( 0, kRolePath ).isValid() ) continue;   // placeholder
        out.append( child );
        collectRows( child, out );
    }
}

QVector<QTreeWidgetItem *> SMediaBrowserPanel::visibleRows() const
{
    QVector<QTreeWidgetItem *> rows;
    collectRows( nullptr, rows );
    return rows;
}

// --------------------------------------------------------------------------
// the drag payload
// --------------------------------------------------------------------------

QString SMediaBrowserPanel::folderMime()
{
    return QStringLiteral( "application/x-smaragd-folder" );
}

QMimeData *SMediaBrowserPanel::mimeForItem( const QTreeWidgetItem *item ) const
{
    if( !item ) return nullptr;
    const QString path = item->data( 0, kRolePath ).toString();
    if( path.isEmpty() ) return nullptr;
    // A BROWSE-ONLY row (the source says so, QBX-370) carries NO payload:
    // not the source's own and not the capability rule's `file:` either.
    if( source_ && !source_->canDrag( path ) ) return nullptr;

    // A FOLDER (QBX-388, item 15): its OWN MIME type and nothing else, so only
    // a target that asks for folders takes it (the sampler editor's drum
    // kit); every file-placing target refuses it at the enter. The data is
    // what a file row of this source carries: the source's own payload (the
    // vault's `vaultitem:<folder>`), else `file:<path>`. A folder of a source
    // that needs a fetch (WebDAV) has no local path: not draggable.
    if( item->data( 0, kRoleIsDir ).toBool() ) {
        const QString own = source_ ? source_->dragPayload( path ) : QString();
        QString payload = own;
        if( payload.isEmpty() ) {
            if( source_ && ( source_->caps() & SMediaSource::NeedsFetch ) ) return nullptr;
            payload = QStringLiteral( "file:" ) + path;
        }
        QMimeData *folder = new QMimeData;
        folder->setData( folderMime(), payload.toUtf8() );
        return folder;
    }

    // TWO PAYLOADS, ONE PLACEMENT PATH (§B.5).
    //
    // A LOCAL row emits "file:<absolute path>" — the payload
    // SMVActualView::dropEvent has always accepted, which is why gate 2 needed
    // no timeline change at all (§A.1).
    //
    // Any OTHER source emits "media:<uri>", and the arranger's one new branch
    // hands it to smediadrop::placeWhenLocal. The decision is by CAPABILITY
    // rather than by the id "local", so a second local-shaped provider does not
    // have to be added to a list here: a source that does NOT report NeedsFetch
    // is already on this file system and its path is directly placeable, which
    // is exactly what the `file:` branch wants.
    QMimeData *mime = new QMimeData;
    // A source that names its OWN payload (plan 59 V5: the vault's
    // `vaultitem:<path>`, which places a reference) is asked first; "" keeps
    // the capability rule below.
    const QString own = source_ ? source_->dragPayload( path ) : QString();
    if( !own.isEmpty() ) {
        mime->setData( QStringLiteral( "application/x-smaragd-resource" ),
                       own.toUtf8() );
        return mime;
    }
    const bool needsFetch =
        source_ && ( source_->caps() & SMediaSource::NeedsFetch );
    if( needsFetch ) {
        const SMediaRef ref( sourceId_, path );
        mime->setData( QStringLiteral( "application/x-smaragd-resource" ),
                       ( QStringLiteral( "media:" ) + ref.toUri() ).toUtf8() );
    } else {
        mime->setData( QStringLiteral( "application/x-smaragd-resource" ),
                       ( QStringLiteral( "file:" ) + path ).toUtf8() );
    }
    return mime;
}

QTreeWidgetItem *SMediaBrowserPanel::rowItem( int row, const QString &name ) const
{
    const QVector<QTreeWidgetItem *> rows = visibleRows();
    if( !name.isEmpty() ) {
        for( QTreeWidgetItem *r : rows )
            if( r->text( 0 ) == name ) return r;
        return nullptr;
    }
    if( row >= 0 && row < rows.size() ) return rows.at( row );
    return nullptr;
}

QMimeData *SMediaBrowserPanel::createDragMime( int row, const QString &name ) const
{
    return mimeForItem( rowItem( row, name ) );
}

// --------------------------------------------------------------------------
// the row context menu (QBX-370, CONTRACT item 13)
// --------------------------------------------------------------------------

void SMediaBrowserPanel::addRowMenuProvider( const SMediaBrowserMenuProvider &provider )
{
    if( provider ) menuProviders_.push_back( provider );
}

QMenu *SMediaBrowserPanel::buildRowMenu( const QTreeWidgetItem *item, QWidget *parent )
{
    if( !item || menuProviders_.empty() ) return nullptr;
    const QString path = item->data( 0, kRolePath ).toString();
    if( path.isEmpty() ) return nullptr;   // the expander placeholder
    SMediaBrowserRow row;
    row.sourceId = sourceId_;
    row.path     = path;
    row.name     = item->text( 0 );
    row.isDir    = item->data( 0, kRoleIsDir ).toBool();
    QMenu *menu = new QMenu( parent );
    for( const SMediaBrowserMenuProvider &p : menuProviders_ ) p( menu, row, this );
    if( menu->actions().isEmpty() ) {
        delete menu;
        return nullptr;
    }
    return menu;
}

void SMediaBrowserPanel::onContextMenuRequested( const QPoint &pos )
{
    QTreeWidgetItem *item = tree_->itemAt( pos );
    if( !item ) return;
    tree_->setCurrentItem( item );
    std::unique_ptr<QMenu> menu( buildRowMenu( item, this ) );
    if( !menu ) return;
    // The handlers run inside exec(), on the QAction's triggered() -- the
    // same signal triggerRowMenuItem() fires.
    menu->exec( tree_->viewport()->mapToGlobal( pos ) );
}

namespace {
QString plainLabel( const QAction *a )
{
    QString t = a->text();
    t.remove( QLatin1Char( '&' ) );
    return t;
}
}   // namespace

QStringList SMediaBrowserPanel::rowMenuItems( int row, const QString &name )
{
    std::unique_ptr<QMenu> menu( buildRowMenu( rowItem( row, name ), nullptr ) );
    QStringList out;
    if( !menu ) return out;
    for( const QAction *a : menu->actions() ) {
        if( a->isSeparator() ) continue;
        out << plainLabel( a ) + ( a->isEnabled() ? QString()
                                                  : QStringLiteral( " [disabled]" ) );
    }
    return out;
}

QString SMediaBrowserPanel::triggerRowMenuItem( int row, const QString &name,
                                                const QString &item,
                                                const bool *answer,
                                                const QString *text )
{
    QTreeWidgetItem *it = rowItem( row, name );
    if( !it ) return tr( "No row %1." ).arg( name.isEmpty() ? QString::number( row ) : name );
    std::unique_ptr<QMenu> menu( buildRowMenu( it, this ) );
    if( !menu ) return tr( "The row \"%1\" has no context menu." ).arg( it->text( 0 ) );
    for( QAction *a : menu->actions() ) {
        if( a->isSeparator() || !plainLabel( a ).startsWith( item ) ) continue;
        if( !a->isEnabled() )
            return tr( "\"%1\" is greyed out." ).arg( plainLabel( a ) );
        // The answer (and the text) stand in for the user only while THIS
        // handler runs.
        scriptedAnswer_ = answer;
        scriptedText_   = text;
        a->trigger();
        scriptedAnswer_ = nullptr;
        scriptedText_   = nullptr;
        return QString();
    }
    return tr( "The menu of \"%1\" has no item \"%2\"." ).arg( it->text( 0 ), item );
}

void SMediaBrowserPanel::addDropProvider( const SMediaBrowserDropProvider &provider )
{
    if( provider ) dropProviders_.push_back( provider );
}

bool SMediaBrowserPanel::acceptsDrop( const QMimeData *mime )
{
    if( !mime || !mime->hasUrls() ) return false;   // from OUTSIDE only
    for( const SMediaBrowserDropProvider &p : dropProviders_ )
        if( p( mime, this, false ) ) return true;
    return false;
}

bool SMediaBrowserPanel::takeDrop( const QMimeData *mime )
{
    if( !mime || !mime->hasUrls() ) return false;
    for( const SMediaBrowserDropProvider &p : dropProviders_ )
        if( p( mime, this, false ) ) return p( mime, this, true );
    return false;
}

QString SMediaBrowserPanel::dropFiles( const QStringList &paths, const bool *answer )
{
    QList<QUrl> urls;
    for( const QString &p : paths ) urls << QUrl::fromLocalFile( QFileInfo( p ).absoluteFilePath() );
    QMimeData mime;
    mime.setUrls( urls );
    QWidget *target = tree_->viewport();
    // The window is never shown headless: give the viewport a size to drop in.
    if( target->width() < 32 || target->height() < 32 )
        tree_->resize( qMax( tree_->width(), 200 ), qMax( tree_->height(), 200 ) );
    const QPoint at( qMax( 1, target->width() / 2 ), qMax( 1, target->height() / 2 ) );
    // Three events, as SMainWindow::mediaBrowserDrag sends them: Qt discards
    // a Drop no DragEnter established a target for.
    QDragEnterEvent enter( at, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier );
    QApplication::sendEvent( target, &enter );
    if( !enter.isAccepted() )
        return tr( "The %1 source takes no such drop." ).arg( sourceId_ );
    QDragMoveEvent move( at, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier );
    QApplication::sendEvent( target, &move );
    QDropEvent drop( QPointF( at ), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier );
    scriptedAnswer_ = answer;
    QApplication::sendEvent( target, &drop );
    scriptedAnswer_ = nullptr;
    if( !drop.isAccepted() ) return tr( "The drop was refused." );
    return QString();
}

void SMediaBrowserPanel::reload()
{
    if( !source_ ) return;
    QSet<QString> open;
    for( QTreeWidgetItem *r : visibleRows() )
        if( r->data( 0, kRoleIsDir ).toBool() && r->isExpanded() )
            open.insert( r->data( 0, kRolePath ).toString() );
    refreshRoot();
    reexpand_ = open;
}

QString SMediaBrowserPanel::tagRowNamed( const QString &name,
                                         const QStringList &tags )
{
    if( !source_ || !( source_->caps() & SMediaSource::CanTag ) )
        return tr( "This source keeps no tags." );
    for( QTreeWidgetItem *r : visibleRows() ) {
        if( r->text( 0 ) != name || r->data( 0, kRoleIsDir ).toBool() ) continue;
        return source_->setTags( r->data( 0, kRolePath ).toString(), tags );
    }
    return tr( "No file row named \"%1\"." ).arg( name );
}

// --------------------------------------------------------------------------
// the widget's own signals
// --------------------------------------------------------------------------

void SMediaBrowserPanel::onSourceComboActivated( int index )
{
    const QString id = sourceCombo_->itemData( index ).toString();
    if( id.isEmpty() ) return;
    selectSource( id );
}

void SMediaBrowserPanel::onRegistryChanged()
{
    reloadSourceCombo();
}

void SMediaBrowserPanel::onPathEdited()
{
    setBrowsePath( pathEdit_->text() );
}

void SMediaBrowserPanel::onUpClicked()
{
    if( path_.isEmpty() ) return;
    // A LOCAL source's paths are this file system's, so QDir walks them. Any
    // other source's (the vault's, a WebDAV server's) are its own and go up
    // LEXICALLY: cdUp() would ask the local disk whether "Drums" exists
    // relative to the working directory, which is the wrong file system.
    if( !qobject_cast<SLocalMediaSource *>( source_ ) ) {
        QString p = QDir::fromNativeSeparators( path_ );
        while( p.endsWith( QLatin1Char( '/' ) ) ) p.chop( 1 );
        const int slash = p.lastIndexOf( QLatin1Char( '/' ) );
        const QString up = slash <= 0 ? QStringLiteral( "/" ) : p.left( slash );
        if( up != path_ ) setBrowsePath( up );
        return;
    }
    QDir dir( path_ );
    if( !dir.cdUp() ) return;
    setBrowsePath( dir.absolutePath() );
}

void SMediaBrowserPanel::onSearchTextChanged()
{
    debounce_->start();
}

void SMediaBrowserPanel::onDebounceFired()
{
    needle_ = searchEdit_->text().trimmed();
    mode_   = needle_.isEmpty() ? Browse : Search;
    refreshRoot();
}

void SMediaBrowserPanel::onRecursiveToggled( bool on )
{
    recursive_ = on;
    persist( SOpt::MediaSearchRecursive, on );
    if( mode_ == Search ) refreshRoot();
}

void SMediaBrowserPanel::onFilterMenuChanged()
{
    int mask = 0;
    for( QAction *a : filterMenu_->actions() )
        if( a->isChecked() ) mask |= a->data().toInt();
    categoryMask_ = mask;
    persist( SOpt::MediaCategoryMask, mask );
    if( source_ ) source_->setSuffixFilter( smedia::suffixesFor( mask ) );
    if( opened_ ) refreshRoot();
    updateFooter();
}

void SMediaBrowserPanel::onItemExpanded( QTreeWidgetItem *item )
{
    if( !item || !source_ ) return;
    if( !item->data( 0, kRoleIsDir ).toBool() ) return;
    if( item->data( 0, kRoleLoaded ).toBool() ) return;
    // Already asked for?
    for( auto it = expandRequests_.constBegin();
         it != expandRequests_.constEnd(); ++it )
        if( it.value() == item ) return;

    const int id = source_->listDirectory( item->data( 0, kRolePath ).toString() );
    expandRequests_.insert( id, item );
    updateFooter();
}

void SMediaBrowserPanel::onRetryClicked()
{
    hideBanner();
    if( !source_ ) openCurrentSource();
    else refreshRoot();
}

// --------------------------------------------------------------------------
// the explicit entry points
// --------------------------------------------------------------------------

bool SMediaBrowserPanel::selectSource( const QString &id )
{
    sourceId_ = id;
    persist( SOpt::MediaLastSourceId, id );
    const int idx = sourceCombo_->findData( id );
    if( idx >= 0 ) {
        QSignalBlocker b( sourceCombo_ );
        sourceCombo_->setCurrentIndex( idx );
    }
    path_ = SSettings::instance()
                .value( QString( SOpt::MediaLastPath ) + '/' + id, QString() )
                .toString();
    if( path_.isEmpty() ) path_ = defaultPathForSource( id );
    mode_   = Browse;
    needle_.clear();
    {
        QSignalBlocker b( searchEdit_ );
        searchEdit_->clear();
    }
    openCurrentSource();
    return source_ != nullptr;
}

bool SMediaBrowserPanel::setBrowsePath( const QString &path )
{
    const QString clean = QDir::fromNativeSeparators( QDir::cleanPath( path ) );
    if( clean.isEmpty() ) return false;
    path_ = clean;
    pathEdit_->setText( clean );
    persist( QString( SOpt::MediaLastPath ) + '/' + sourceId_, clean );
    mode_ = Browse;
    needle_.clear();
    {
        QSignalBlocker b( searchEdit_ );
        searchEdit_->clear();
    }
    debounce_->stop();
    if( !source_ ) openCurrentSource();
    else refreshRoot();
    return source_ != nullptr;
}

void SMediaBrowserPanel::onItemDoubleClicked( QTreeWidgetItem *item, int /*column*/ )
{
    if( !item ) return;
    // A FILE is a no-op on purpose: dragging is how a file is placed (§B.5),
    // and there is no audition in this MVP (§F). Making double-click place a
    // clip would be a second, invisible placement gesture.
    if( !item->data( 0, kRoleIsDir ).toBool() ) return;

    const QString path = item->data( 0, kRolePath ).toString();
    if( path.isEmpty() ) return;   // a source's root has no row of its own

    // setBrowsePath(), not a local assignment: it is the ONE place the path
    // field, the persisted last-path and the re-listing are kept in step, and
    // it also leaves search mode -- so a search STARTED from here starts here
    // (refreshRoot() passes path_ to source_->search()), which is what makes
    // "recurse" mean "this folder and below" rather than "the whole source".
    setBrowsePath( path );
}

bool SMediaBrowserPanel::activateRowNamed( const QString &name )
{
    for( QTreeWidgetItem *r : visibleRows() ) {
        if( r->text( 0 ) != name ) continue;
        // The REAL SIGNAL, with the REAL row -- not setBrowsePath() with a
        // path the verb assembled itself, and not the slot called directly
        // either: both would pass while the double-click was connected to
        // nothing (testkit CONTRACT inv. 5). Since Qt 5 a signal is a public
        // member function, so this is the same emission the widget makes.
        tree_->itemDoubleClicked( r, 0 );
        return true;
    }
    return false;
}

bool SMediaBrowserPanel::expandRowNamed( const QString &name )
{
    for( QTreeWidgetItem *r : visibleRows() ) {
        if( r->text( 0 ) != name ) continue;
        if( !r->data( 0, kRoleIsDir ).toBool() ) return false;
        // The REAL expand: setExpanded emits itemExpanded, which is the same
        // slot a user's click on the triangle reaches.
        r->setExpanded( true );
        // A row expanded a second time emits nothing, so ask directly.
        onItemExpanded( r );
        return true;
    }
    return false;
}

bool SMediaBrowserPanel::expandRowAt( int row )
{
    QTreeWidgetItem *r = rowItem( row, QString() );
    if( !r || !r->data( 0, kRoleIsDir ).toBool() ) return false;
    r->setExpanded( true );
    onItemExpanded( r );
    return true;
}

bool SMediaBrowserPanel::setSearch( const QString &needle, bool recursive,
                                    bool viaDebounce )
{
    if( recursiveBox_->isChecked() != recursive ) {
        recursiveBox_->setChecked( recursive );   // emits toggled -> persists
    } else {
        recursive_ = recursive;
    }

    searchEdit_->setText( needle );   // starts the debounce, as typing does
    if( !viaDebounce ) {
        debounce_->stop();
        onDebounceFired();
    }
    return true;
}

bool SMediaBrowserPanel::setCategories( const QString &spelling )
{
    const int mask = smedia::categoryMaskFromString( spelling );
    for( QAction *a : filterMenu_->actions() )
        a->setChecked( ( mask & a->data().toInt() ) != 0 );
    onFilterMenuChanged();
    return true;
}

bool SMediaBrowserPanel::isBusy() const
{
    return rootRequest_ != 0 || !expandRequests_.isEmpty()
           || debounce_->isActive();
}

// --------------------------------------------------------------------------
// describe / footer / banner
// --------------------------------------------------------------------------

QString SMediaBrowserPanel::describe() const
{
    const QVector<QTreeWidgetItem *> rows = visibleRows();
    QString out;
    out += QStringLiteral( "mode=%1|source=%2|path=%3|filter=%4|recursive=%5"
                           "|rows=%6|truncated=%7|busy=%8|banner=%9|error=%10" )
               .arg( mode_ == Search ? QStringLiteral( "search" )
                                     : QStringLiteral( "browse" ) )
               .arg( sourceId_ )
               .arg( path_ )
               .arg( smedia::categoryMaskToString( categoryMask_ ) )
               .arg( recursive_ ? 1 : 0 )
               .arg( rows.size() )
               .arg( truncated_ )
               .arg( isBusy() ? 1 : 0 )
               .arg( ( banner_ && !banner_->isHidden() ) ? 1 : 0 )
               .arg( error_ );
    for( QTreeWidgetItem *r : rows ) {
        out += '\n';
        out += QStringLiteral( "%1,%2,%3" )
                   .arg( r->text( 0 ) )
                   .arg( r->data( 0, kRoleSize ).toLongLong() )
                   .arg( r->data( 0, kRoleIsDir ).toBool() ? 1 : 0 );
        // The size moved from a column to a tooltip (AC-d1); appended here,
        // never inserted, so every existing `contains="name,size,dir"`
        // substring match still matches — it is a PREFIX of this longer line.
        // A tooltip of several lines (size, then tags: QBX-372) keeps its
        // row on ONE line here: each line break is spelled " / ".
        const QString tip = r->toolTip( 0 );
        if( !tip.isEmpty() )
            out += QStringLiteral( ",tooltip=%1" )
                       .arg( QString( tip ).replace( QLatin1Char( '\n' ),
                                                     QStringLiteral( " / " ) ) );
    }
    return out;
}

void SMediaBrowserPanel::updateFooter()
{
    if( !footer_ ) return;
    const int n = visibleRows().size();
    QString text;
    if( isBusy() ) {
        text = tr( "%1 items, working..." ).arg( n );
    } else if( truncated_ > 0 ) {
        // A bound is ANNOUNCED, never silent (app/media inv. 4).
        text = tr( "%1 items shown; at least %2 more were not (truncated)" )
                   .arg( n ).arg( truncated_ );
    } else {
        text = tr( "%1 items" ).arg( n );
    }
    footer_->setText( text );
}

void SMediaBrowserPanel::showBanner( const QString &message )
{
    error_ = message;
    if( !banner_ ) return;
    bannerLabel_->setText( message );
    banner_->show();
}

void SMediaBrowserPanel::hideBanner()
{
    error_.clear();
    if( banner_ ) banner_->hide();
}

void SMediaBrowserPanel::persist( const QString &key, const QVariant &value )
{
    SSettings::instance().setValue( key, value );
}
