
#include <QContextMenuEvent>
#include "app/model/suifonts.h"
#include <QDebug>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QMenu>
#include <QMimeData>
#include <QPixmap>
#include <QPainter>
#include <QFontMetrics>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QShowEvent>
#include <QTimer>

#include "app/model/sobject.h"
#include "app/model/sexternfile.h"
#include "app/model/sexternfilelist.h"
#include "app/model/sproject.h"
#include "app/model/sunusedfiles.h"
#include "tw/core/twlog.h"

void SExternFileList::externFileAdded( const SExternFile &ef )
{
    QString fileName = ef.getFileName();
    SExternFileItem *oldEFI = itemDict_.value( fileName );
    if( oldEFI ) {
        qWarning() << QString("SExternFileList::externFileAdded(): Invoked although file was "
                  "present: \"%1\".\n").arg(fileName);
        return;
    }    
    SExternFileItem *fi = new SExternFileItem( this, ef );
    QObject::connect( &ef, SIGNAL( nRefsChanged() ), 
                      this, SLOT( externFileRefChanged() ) );
    itemDict_.insert( fileName, fi );
    // ONE FILE, ONE ROW (QBX-377): a media file a clip now uses is shown by
    // its extern-file row from here on, so its media row goes at once rather
    // than at the next read of the folder.
    if( !mediaItemDict_.isEmpty() )
        delete mediaItemDict_.take( sunusedfiles::keyOf( fileName ) );
    scheduleMediaRefresh();
}

void SExternFileList::externFileRemoved( const QString fileName )
{
    SExternFileItem *oldEFI = itemDict_.take( fileName );
    if( !oldEFI ) {
        qWarning() << QString( "SExternFileList::externFileRemoved(): Invoked although file was "
                  "not found. \"%1\".\n" ).arg( fileName );
        return;
    }
    QObject::disconnect( &(oldEFI->getExternFile()), SIGNAL( nRefsChanged() ), 
                      this, SLOT( externFileRefChanged() ) );
    delete oldEFI;
    // A media file no clip uses any more is shown by a media row again.
    scheduleMediaRefresh();
}

void SExternFileList::assetAdded( const QString &name, SObject &body )
{
    if( assetItemDict_.contains( name ) ) {
        qWarning() << QString( "SExternFileList::assetAdded(): asset already "
                               "present: \"%1\"." ).arg( name );
        return;
    }
    QTreeWidgetItem *item = new QTreeWidgetItem( this );
    item->setText( 0, name );
    item->setText( 1, "Asset" );
    item->setText( 2, QString::number( body.getNReferences() ) );
    assetItemDict_.insert( name, item );
    assetNameByBody_.insert( &body, name );
    QObject::connect( &body, SIGNAL( nRefsChanged() ),
                      this, SLOT( assetRefChanged() ) );
}

void SExternFileList::assetRemoved( const QString &name )
{
    QTreeWidgetItem *item = assetItemDict_.take( name );
    if( !item ) return;
    // Drop the body->name reverse entry and its ref-count signal connection.
    for( auto it = assetNameByBody_.begin(); it != assetNameByBody_.end(); ++it ) {
        if( it.value() == name ) {
            QObject::disconnect( it.key(), SIGNAL( nRefsChanged() ),
                                 this, SLOT( assetRefChanged() ) );
            assetNameByBody_.erase( it );
            break;
        }
    }
    delete item;
}

void SExternFileList::assetRefChanged()
{
    SObject *body = (SObject *) sender();
    QString name = assetNameByBody_.value( body );
    if( name.isEmpty() ) return;
    QTreeWidgetItem *item = assetItemDict_.value( name );
    if( item ) item->setText( 2, QString::number( body->getNReferences() ) );
}

void SExternFileList::externFileRefChanged()
{
    SExternFile *snd = (SExternFile *) sender();
    QString fileName = snd->getFileName();
    SExternFileItem *oldEFI = itemDict_.value( fileName );
    if( !oldEFI ) {
        qWarning() << QString( "SExternFileList::externFileRefChanged(): Invoked although file was "
                  "not found. \"%1\".\n" ).arg( fileName );
        return;
    }
    {
        QString s;
        s.setNum( snd->getNReferences(), 10 );
        oldEFI->setText( 2, s );
    }
}

void SExternFileList::startDrag(Qt::DropActions /*supportedActions*/)
{
    QTreeWidgetItem *item = currentItem();
    if (!item) return;

    QString mimePayload;

    // Check if this is an asset item.
    if (assetItemDict_.values().contains(item)) {
        // Find the asset name by searching assetItemDict_.
        for (auto it = assetItemDict_.begin(); it != assetItemDict_.end(); ++it) {
            if (it.value() == item) {
                mimePayload = QStringLiteral("asset:") + it.key();
                break;
            }
        }
    } else if (itemDict_.values().contains(dynamic_cast<SExternFileItem*>(item))) {
        // It's a file item.
        SExternFileItem *fileItem = dynamic_cast<SExternFileItem*>(item);
        if (fileItem) {
            mimePayload = QStringLiteral("file:") + fileItem->getExternFile().getFileName();
        }
    }

    if (mimePayload.isEmpty()) return;

    QMimeData *mimeData = new QMimeData;
    mimeData->setData(QStringLiteral("application/x-smaragd-resource"), mimePayload.toUtf8());

    QDrag *drag = new QDrag(this);
    drag->setMimeData(mimeData);

    // Give the drag a visible ghost so something follows the cursor. (Qt's
    // default item-view drag renders the row, but we build our own QDrag.)
    {
        QString label = item->text(0);
        QFontMetrics fm(font());
        int w = fm.horizontalAdvance(label) + 16;
        int h = fm.height() + 8;
        QPixmap pm(w, h);
        pm.fill(QColor(60, 60, 90, 220));
        QPainter pp(&pm);
        pp.setPen(Qt::white);
        pp.drawRect(0, 0, w - 1, h - 1);
        pp.drawText(pm.rect(), Qt::AlignCenter, label);
        pp.end();
        drag->setPixmap(pm);
        drag->setHotSpot(QPoint(w / 2, h / 2));
    }

    drag->exec(Qt::CopyAction);
}

void SExternFileList::contextMenuEvent( QContextMenuEvent *event )
{
    // Deliberately a menu on the WIDGET, not on a row: the item acts on the
    // project directory as a whole, so a right-click into the empty area below
    // the last row has to offer it too.
    //
    // It said "Cleanup..." and opened a dialog that deleted files permanently
    // (QBX-197). It now opens the Unused files dock (named "Unused
    // recordings" until QBX-374 widened it to the media folder), so the item
    // is named after what the user gets: a LIST. Nothing on this path removes
    // anything.
    QMenu menu( this );
    QAction *unusedAction = menu.addAction( tr( "Unused files..." ) );

    // A FILE ROW adds "Add to vault..." (plan 59 V4, QBX-361): the clip's
    // file, when it is a file here referenced by path -- a vault reference is
    // in the vault already, and a missing file has no bytes to add.
    QAction *vaultAction = nullptr;
    QString  vaultPath;
    SExternFileItem *row = dynamic_cast<SExternFileItem *>(
        itemAt( viewport()->mapFromGlobal( event->globalPos() ) ) );
    if( row && itemDict_.values().contains( row ) ) {
        const SExternFile &f = row->getExternFile();
        if( !f.vaultRef().isValid() && !f.isMissing() ) {
            vaultPath = f.getFileName();
            menu.addSeparator();
            vaultAction = menu.addAction( tr( "Add to vault..." ) );
        }
    }

    QAction *chosen = menu.exec( event->globalPos() );
    if( chosen && chosen == unusedAction ) {
        emit unusedRecordingsRequested();
    } else if( chosen && chosen == vaultAction ) {
        emit addToVaultRequested( vaultPath );
    }
}

SExternFileItem::SExternFileItem( SExternFileList *parent, const SExternFile &ef )
    : QTreeWidgetItem( parent ),
      externFile_( ef )
{
    qWarning( "Create new item.\n" );
    setText( 0, externFile_.getFileName() );
    setText( 1, externFile_.metaObject()->className() );
    {
        QString s;
        s.setNum( externFile_.getNReferences(), 10 );
        setText( 2, s );
    }
}

SExternFileList::~SExternFileList()
{
    disconnectSignals();
}

void SExternFileList::disconnectSignals()
{
    if( project_ ) {
        QObject::disconnect( project_, nullptr, this, nullptr );
    }

    // The per-row nRefsChanged connections are made per SExternFile/asset body
    // in externFileAdded()/assetAdded(), NOT via project_, so the disconnect
    // above does not reach them. Dropping the project without dropping these
    // left every file still emitting into a list whose itemDict_ had just been
    // cleared: during project teardown each ~SLink's removeRef() then landed in
    // externFileRefChanged(), which logged "file not found" and dereferenced an
    // object that was already being destroyed.
    for( auto it = itemDict_.constBegin(); it != itemDict_.constEnd(); ++it ) {
        if( !it.value() ) continue;
        QObject::disconnect( &(it.value()->getExternFile()), SIGNAL( nRefsChanged() ),
                             this, SLOT( externFileRefChanged() ) );
    }
    for( auto it = assetNameByBody_.constBegin(); it != assetNameByBody_.constEnd(); ++it ) {
        QObject::disconnect( it.key(), SIGNAL( nRefsChanged() ),
                             this, SLOT( assetRefChanged() ) );
    }
}

void SExternFileList::populate()
{
    if( !project_ ) return;
    // Back-fill rows for files/assets that already exist on the project. During a
    // project load the files are added (and externFileAdded/assetAdded emitted)
    // BEFORE this list is attached and connectSignals() runs, so those signals are
    // lost. Here we reuse the very same row-building slots for the already-present
    // entries, keeping the item dicts and per-file nRefsChanged connections
    // consistent. Called from setProject() before connectSignals(), so there is no
    // double-add. Any files added later still arrive via the live signal.
    const QHash<QString,SExternFile*> &files = project_->externFiles();
    for( auto it = files.constBegin(); it != files.constEnd(); ++it ) {
        if( it.value() ) externFileAdded( *it.value() );
    }
    const QHash<QString,SObject*> &assets = project_->assets();
    for( auto it = assets.constBegin(); it != assets.constEnd(); ++it ) {
        if( it.value() ) assetAdded( it.key(), *it.value() );
    }
}

void SExternFileList::connectSignals()
{
    if( !project_ ) return;

    QObject::connect( project_, SIGNAL( externFileAdded( const SExternFile & ) ),
                      this, SLOT( externFileAdded( const SExternFile & ) ) );
    QObject::connect( project_, SIGNAL( externFileRemoved( const QString ) ),
                      this, SLOT( externFileRemoved( const QString ) ) );
    QObject::connect( project_, SIGNAL( assetAdded( const QString &, SObject & ) ),
                      this, SLOT( assetAdded( const QString &, SObject & ) ) );
    QObject::connect( project_, SIGNAL( assetRemoved( const QString & ) ),
                      this, SLOT( assetRemoved( const QString & ) ) );
    // The media rows' triggers (QBX-377): every applied action, undo and redo
    // ends in arrangementChanged (SActionHistory's chokepoint); a load in
    // loaded(). They only mark the rows stale (scheduleMediaRefresh).
    QObject::connect( project_, &SProject::arrangementChanged,
                      this, &SExternFileList::scheduleMediaRefresh );
    QObject::connect( project_, &SProject::loaded,
                      this, &SExternFileList::scheduleMediaRefresh );
    QObject::connect( project_, &QObject::destroyed,
                      this, &SExternFileList::projectDestroyed_ );
}

void SExternFileList::setProject( SProject *project )
{
    disconnectSignals();
    clear();
    itemDict_.clear();
    assetItemDict_.clear();
    assetNameByBody_.clear();
    mediaItemDict_.clear();   // their items went with clear()
    mediaStale_ = false;

    project_ = project;
    if( project_ ) {
        populate();
        connectSignals();
        scheduleMediaRefresh();
    }
}

SExternFileList::SExternFileList( QWidget *parent, SProject *project )
    : QTreeWidget( parent ),
      project_( nullptr )
{
    setColumnCount(3);
    // THE TREE FONT (app/model/suifonts.h, QBX-102): the font this dock's own
    // TITLE is drawn in, so the list reads at the size of its heading.
    setFont( suifonts::treeFont() );
    // The extern-file list is a bounded side panel, not the primary content: cap its
    // width and give it a non-greedy horizontal policy so it cannot starve the
    // Expanding central mixer view. Without this, QMainWindow hands all resize space
    // to this dock (a QTreeWidget is Expanding by default) and the mixer stays pinned
    // at its minimum; a bad, oversized dock width persisted from a previous session is
    // also clamped here. Keeps a usable min so it never collapses either.
    setSizePolicy( QSizePolicy::Preferred, QSizePolicy::Expanding );
    setMinimumWidth(200);
    setMaximumWidth(360);
    setMinimumHeight(100);
    QStringList headers = { "File name", "Type", "Refs" };
    setHeaderLabels(headers);
    setDragEnabled(true);
    setDragDropMode(QAbstractItemView::DragOnly);
    // ...and yet the viewport takes a DROP (QBX-373): DragOnly cleared its
    // flag, and the viewport is the widget a drop is delivered to. WHICH drops
    // it takes is the shell's hook's answer (setDropHook); without one, none.
    viewport()->setAcceptDrops(true);
    setSelectionMode(QAbstractItemView::SingleSelection);

    // The media rows' one reader (QBX-377): a single-shot timer every trigger
    // restarts, so a burst of changes costs one read of the folder.
    mediaRefreshTimer_ = new QTimer( this );
    mediaRefreshTimer_->setSingleShot( true );
    mediaRefreshTimer_->setInterval( 250 );
    connect( mediaRefreshTimer_, &QTimer::timeout,
             this, &SExternFileList::mediaRefreshTimeout_ );
    // Files copied into media/ from outside the product announce nothing:
    // coming back to the application re-reads the folder.
    connect( qApp, &QGuiApplication::applicationStateChanged, this,
             [this]( Qt::ApplicationState st ) {
                 if( st == Qt::ApplicationActive ) scheduleMediaRefresh();
             } );

    if( project ) {
        setProject( project );
    }
}

// QBX-373: only what the shell's hook takes (a zip, into the project). Our own
// rows dragged back onto the list are refused by the same question.
void SExternFileList::dragEnterEvent( QDragEnterEvent *e )
{
    if( dropHook_ && dropHook_( e->mimeData(), false ) ) e->acceptProposedAction();
    else e->ignore();
}

void SExternFileList::dragMoveEvent( QDragMoveEvent *e )
{
    if( dropHook_ && dropHook_( e->mimeData(), false ) ) e->acceptProposedAction();
    else e->ignore();
}

void SExternFileList::dropEvent( QDropEvent *e )
{
    if( !dropHook_ || !dropHook_( e->mimeData(), false ) ) { e->ignore(); return; }
    e->acceptProposedAction();
    // The hook extracts into media/ and submits nothing (shell inv. 89), so
    // no action marks the media rows stale: the drop itself does (QBX-377).
    if( dropHook_( e->mimeData(), true ) ) scheduleMediaRefresh();
}

// --- the media folder's rows (QBX-377) -------------------------------------

void SExternFileList::scheduleMediaRefresh()
{
    if( !project_ ) return;
    mediaStale_ = true;
    // Restarted by every trigger: a burst of actions (a fader drag is one
    // action per step) costs ONE read, after it settles.
    if( mediaRefreshTimer_ ) mediaRefreshTimer_->start();
}

void SExternFileList::flushMediaRefresh()
{
    if( mediaStale_ ) refreshMedia_();
}

void SExternFileList::mediaRefreshTimeout_()
{
    // A hidden list (its dock closed, or a background tab) reads nothing; it
    // stays stale and reads when it is shown.
    if( !mediaStale_ || !isVisible() ) return;
    refreshMedia_();
}

void SExternFileList::showEvent( QShowEvent *e )
{
    QTreeWidget::showEvent( e );
    if( mediaStale_ ) refreshMedia_();
}

void SExternFileList::setUnusedMark_( QTreeWidgetItem *item, bool unused )
{
    if( !item ) return;
    QFont f = font();
    f.setItalic( true );
    const QBrush dim = palette().brush( QPalette::Disabled, QPalette::Text );
    for( int c = 0; c < columnCount(); ++c ) {
        item->setData( c, Qt::FontRole, unused ? QVariant( f ) : QVariant() );
        item->setData( c, Qt::ForegroundRole, unused ? QVariant( dim ) : QVariant() );
    }
    item->setToolTip( 0, unused ? tr( "Unused: nothing in the project uses this file. "
                                      "It stays in the project folder until you remove it; "
                                      "\"Unused files...\" lists it too." )
                                : QString() );
}

void SExternFileList::refreshMedia_()
{
    mediaStale_ = false;
    if( mediaRefreshTimer_ ) mediaRefreshTimer_->stop();
    if( !project_ ) return;

    // THE ONE WALK (sunusedfiles::mediaFiles), the Unused files dock's media
    // group read from the same list: never a second scan.
    QElapsedTimer took;
    took.start();
    const QList<sunusedfiles::MediaFile> files = sunusedfiles::mediaFiles( project_ );
    ++mediaScans_;

    QHash<QString,SExternFileItem *> externByKey;
    for( auto it = itemDict_.constBegin(); it != itemDict_.constEnd(); ++it ) {
        if( !it.value() ) continue;
        externByKey.insert( sunusedfiles::keyOf( it.key() ), it.value() );
        setUnusedMark_( it.value(), false );
    }

    QStringList keys;          // the media rows, in the walk's (path) order
    QSet<QString> seen;
    bool added = false;
    int unused = 0;
    for( const sunusedfiles::MediaFile &f : files ) {
        const QString &key = f.key;
        if( !f.used ) ++unused;
        // A file a clip uses is its extern-file row's: marked there.
        if( SExternFileItem *row = externByKey.value( key ) ) {
            setUnusedMark_( row, !f.used );
            continue;
        }
        QTreeWidgetItem *row = mediaItemDict_.value( key );
        if( !row ) {
            row = new QTreeWidgetItem();
            mediaItemDict_.insert( key, row );
            added = true;
        }
        row->setData( 0, Qt::UserRole, f.path );
        row->setText( 0, sunusedfiles::shownName( project_, f.path ) );
        row->setText( 1, f.used ? tr( "Media" ) : tr( "Unused" ) );
        row->setText( 2, f.used ? QString() : QStringLiteral( "0" ) );
        setUnusedMark_( row, !f.used );
        if( f.used ) row->setToolTip( 0, f.path );
        keys << key;
        seen.insert( key );
    }
    for( auto it = mediaItemDict_.begin(); it != mediaItemDict_.end(); ) {
        if( seen.contains( it.key() ) ) { ++it; continue; }
        delete it.value();
        it = mediaItemDict_.erase( it );
    }
    // THE MEDIA ROWS ARE THE TAIL, in path order, after the clip and asset
    // rows: a new media row, or a clip row added since (it is appended),
    // puts them back there.
    bool inOrder = !added;
    const int first = topLevelItemCount() - (int) keys.size();
    for( int i = 0; inOrder && i < keys.size(); ++i )
        inOrder = first >= 0 && topLevelItem( first + i ) == mediaItemDict_.value( keys[i] );
    if( !inOrder ) {
        for( const QString &key : keys ) {
            QTreeWidgetItem *row = mediaItemDict_.value( key );
            const int at = indexOfTopLevelItem( row );
            if( at >= 0 ) takeTopLevelItem( at );
        }
        for( const QString &key : keys ) addTopLevelItem( mediaItemDict_.value( key ) );
    }
    TW_LOGD( "ui.resources", "file list: media folder read, %d file(s), %d unused, %lld ms",
             (int) files.size(), unused, (long long) took.elapsed() );
}

QString SExternFileList::describe() const
{
    int unused = 0;
    QStringList rows;
    for( int i = 0; i < topLevelItemCount(); ++i ) {
        const QTreeWidgetItem *it = topLevelItem( i );
        // WHAT IS SHOWN: the mark is read from the row's own font.
        const bool marked = it->data( 0, Qt::FontRole ).value<QFont>().italic();
        if( marked ) ++unused;
        QString row = QStringLiteral( "row%1=%2 — %3 — %4" )
                          .arg( i ).arg( it->text( 0 ), it->text( 1 ), it->text( 2 ) );
        if( marked ) row += QStringLiteral( " — unused" );
        rows << row;
    }
    QStringList parts;
    parts << QStringLiteral( "files=%1" ).arg( itemDict_.size() )
          << QStringLiteral( "assets=%1" ).arg( assetItemDict_.size() )
          << QStringLiteral( "media=%1" ).arg( mediaItemDict_.size() )
          << QStringLiteral( "unused=%1" ).arg( unused )
          << QStringLiteral( "scans=%1" ).arg( mediaScans_ );
    return ( parts + rows ).join( QLatin1Char( '|' ) );
}

void SExternFileList::projectDestroyed_()
{
    // A project deleted while this list still shows it (a scripted run binds
    // the live list through the seam and never unbinds it): every extern
    // file and asset body is gone by now, and Qt dropped their connections
    // with them, so nothing here may touch one. Forget the rows.
    project_ = nullptr;
    mediaStale_ = false;
    if( mediaRefreshTimer_ ) mediaRefreshTimer_->stop();
    clear();
    itemDict_.clear();
    assetItemDict_.clear();
    assetNameByBody_.clear();
    mediaItemDict_.clear();
}
