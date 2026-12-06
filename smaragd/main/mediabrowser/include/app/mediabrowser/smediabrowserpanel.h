// app/mediabrowser/smediabrowserpanel.h — the Media Browser dock's one widget.
//
// Proposal 38 gate 2 (§B.4, §B.5). Source combo, media-type checkbox menu,
// editable path with an "up" button, a debounced search box with a recurse
// checkbox, a tree that is BOTH the browse tree and the flat search result
// list, an inline error banner with Retry, and a footer carrying the counts,
// the truncation and the busy flag.
//
// Read main/mediabrowser/CONTRACT.md before changing anything here. Three
// things in particular:
//
//   * SUPERSESSION IS BY REQUEST ID (app/media inv. 2). The panel keeps the id
//     of the request it is DISPLAYING and drops any batch whose id is not one
//     it is waiting for. A late result from a superseded search therefore
//     cannot repaint over a newer one BY CONSTRUCTION — never by a cancel
//     winning a race.
//   * NOTHING IS CONTACTED AT CONSTRUCTION. A source is registered (which does
//     no I/O) and remembered, and it is OPENED when it is SELECTED — by the
//     combo, by a test verb, or by the dock first becoming visible. A dock
//     restored with media/lastSourceId pointing at a dead server costs a
//     banner at the next click, never a hang at launch (§B.4).
//   * THE PANEL IS BUILT OFF SCREEN AND NEVER SHOWN under `--test-case`
//     (trap T10), so every test verb pushes it its state explicitly and
//     describe() is the oracle. Nothing here may depend on having been painted.

#ifndef SMEDIABROWSERPANEL_H
#define SMEDIABROWSERPANEL_H

// SMediaEntry by VALUE, not forward-declared: the batch slot takes a
// QVector<SMediaEntry> and moc has to see the complete type to build the
// argument metatype for it.
#include "app/media/smediaref.h"

#include <QHash>
#include <QSet>
#include <QVariant>
#include <QString>
#include <QStringList>
#include <QTreeWidget>
#include <QVector>
#include <QWidget>

#include <functional>
#include <vector>

class QCheckBox;
class QComboBox;
class QFrame;
class QLabel;
class QLineEdit;
class QMenu;
class QMimeData;
class QPushButton;
class QTimer;
class QToolButton;
class QTreeWidgetItem;

class SDelayedLocalSource;
class SLocalMediaSource;
class SMediaSource;
class SMediaBrowserPanel;

// ONE ROW, as a context menu sees it (QBX-370; CONTRACT item 13). Copied out of
// the tree item when the menu is built, so a handler that re-lists the panel
// (and so deletes the item) still holds what it acted on.
struct SMediaBrowserRow
{
    QString sourceId;   // the source the row came from ("local", "vault", ...)
    QString path;       // the source's own path for the row
    QString name;       // as the row shows it
    bool    isDir = false;
};

// A CONTEXT-MENU PROVIDER: adds whatever items it has for `row` to `menu`, or
// nothing. Registered by whoever owns the behaviour (the shell, for the vault
// trash), so this module learns no source's verbs. `panel` is the dialog
// parent, the scripted answer (scriptedAnswer()) and the reload() to call
// after an act that changes the listing. Every item's handler must run on its
// QAction's triggered() -- the headless seam triggers exactly that.
using SMediaBrowserMenuProvider =
    std::function<void( QMenu *menu, const SMediaBrowserRow &row,
                        SMediaBrowserPanel *panel )>;

// A DROP PROVIDER (QBX-373, CONTRACT item 14): files dragged in from OUTSIDE
// the product (an OS drop: `QMimeData::urls()`) onto the dock's tree. Asked
// with `commit` false while the drag hovers (true: it would take this drop),
// then with `commit` true at the drop (true: it took it). Registered by whoever
// owns the behaviour -- the shell, for a zip dropped on the Vault source
// (import-into-vault) -- so this module learns no source's verbs, exactly as
// with the row menu. A handler that asks a question takes scriptedAnswer()
// (null = ask the user) and calls reload() when it changed the listing.
using SMediaBrowserDropProvider =
    std::function<bool( const QMimeData *mime, SMediaBrowserPanel *panel, bool commit )>;

// A compact byte-size spelling: at most 3 significant digits, plus an
// optional decimal (1000-based, §k) k/M/G unit-prefix suffix — never "B", and
// never a prefix letter under 1000 bytes. `bytes < 0` (the panel's own
// "unknown", e.g. a directory row) is the empty string, matching the size
// column's existing convention. Free so `mediabrowser_size_test` can gate it
// without building the whole panel widget.
QString mediaBrowserFormatSize( qint64 bytes );

// The tree, subclassed for ONE reason: QTreeWidget::startDrag is protected and
// builds its own item MIME, and this dock must emit exactly the payload the
// arranger's drop handler already understands ("file:<abspath>",
// application/x-smaragd-resource — §A.1). No Q_OBJECT: it declares no signal
// and no slot, so it needs no meta-object of its own.
class SMediaBrowserTree : public QTreeWidget
{
public:
    SMediaBrowserTree( SMediaBrowserPanel *owner, QWidget *parent );

protected:
    void startDrag( Qt::DropActions supportedActions ) override;
    // QBX-373: an OS drop is offered to the panel's drop providers (item 14);
    // nothing else is accepted, so a row dragged out of this tree and back
    // onto it is still refused.
    void dragEnterEvent( QDragEnterEvent *e ) override;
    void dragMoveEvent( QDragMoveEvent *e ) override;
    void dropEvent( QDropEvent *e ) override;

private:
    SMediaBrowserPanel *owner_ = nullptr;
};

class SMediaBrowserPanel : public QWidget
{
    Q_OBJECT

public:
    explicit SMediaBrowserPanel( QWidget *parent = nullptr );
    ~SMediaBrowserPanel() override;

    // --- the test/shell entry points (all of them push state EXPLICITLY) ---
    //
    // Every one of these is what the matching verb drives, and every one of
    // them goes through the same code path the widget's own signal would: a
    // verb that wrote the panel's fields directly would pass while the control
    // was broken (testkit CONTRACT inv. 5).

    /// Select a source by id and OPEN it. False when no such source is
    /// registered — which is the "unreachable source" path, banner included.
    bool selectSource( const QString &sourceId );
    /// Set the browse root. Leaves search mode if it was active.
    bool setBrowsePath( const QString &path );
    /// Expand the directory row named `name` (the REAL itemExpanded path, so
    /// the lazy listDirectory that a user's click issues is what runs).
    bool expandRowNamed( const QString &name );
    /// Double-click the row named `name` (the REAL itemDoubleClicked slot).
    /// A directory row NAVIGATES into it; a file row is a no-op, because a
    /// file is placed by dragging it, and that is what makes this the same
    /// gesture whether the row was reached by browsing or by expanding.
    bool activateRowNamed( const QString &name );
    /// Enter search mode (or, with an empty needle, return to browse at the
    /// same path). `viaDebounce` types into the real line edit and lets the
    /// 250 ms timer fire; otherwise the debounce is flushed at once, which is
    /// what keeps a case deterministic.
    bool setSearch( const QString &needle, bool recursive, bool viaDebounce );
    /// "audio", "archives", "audio,archives", "" — the checkbox menu's
    /// state (QBX-373 added "archives"; "midi" has no menu entry).
    bool setCategories( const QString &spelling );
    /// The id of the source the dock shows ("local", "vault", ...).
    QString currentSourceId() const { return sourceId_; }

    /// The MIME a drag out of `row` (depth-first index, matching describe())
    /// or of the first row named `name` would carry. NULL for an out-of-range
    /// row, an unknown name, a browse-only row, and a FOLDER row of a source
    /// that needs a fetch. A folder row carries folderMime() only (item 15,
    /// QBX-388). Ownership passes to the caller.
    QMimeData *createDragMime( int row, const QString &name ) const;

    /// THE FOLDER DRAG (QBX-388, CONTRACT item 15). A folder row's drag
    /// carries ONLY this MIME type, never `application/x-smaragd-resource`
    /// and never URLs, so no target that places FILES (the arranger, the
    /// asset store, the tree's own drop) accepts it: only a target that
    /// asks for folders does (the sampler editor builds a drum kit from it).
    /// Its data is the payload a FILE row of the same source would carry --
    /// the source's own (the vault's `vaultitem:<vault-relative folder>`), else
    /// `file:<absolute path>` -- read back by the shell
    /// (sarchivedrop::foldersOf), which knows the vault.
    static QString folderMime();

    /// TAG the first FILE row named `name` (plan 59 V5, QBX-362): the
    /// source's setTags(), which for the vault writes that item's sidecar and
    /// nothing else. Returns "" or why it refused: no such file row, or a
    /// source without CanTag. The seam the tag-editing UI will call.
    QString tagRowNamed( const QString &name, const QStringList &tags );

    /// Expand the directory row at depth-first index `row` (describe()'s
    /// order), as expandRowNamed() does -- for a row whose name a case cannot
    /// know in advance (the Trash folder's date folders, QBX-370).
    bool expandRowAt( int row );

    // --- the row context menu (QBX-370, CONTRACT item 13) ---
    //
    // A right-click on a row builds a QMenu from every registered provider,
    // in registration order; with no item from any provider no menu opens.

    /// Append a provider. Providers are asked in the order they were added.
    void addRowMenuProvider( const SMediaBrowserMenuProvider &provider );
    /// The labels the menu for the row (depth-first index `row`, or the first
    /// row named `name`, which wins) would show, '&' removed, a greyed one
    /// suffixed " [disabled]". Empty for no such row or no item.
    QStringList rowMenuItems( int row, const QString &name );
    /// THE HEADLESS SEAM: build the menu the right-click builds for the row
    /// and TRIGGER the item whose label (without '&') starts with `item`.
    /// `answer` stands in for the user at a confirmation the handler asks
    /// (null: the real question, which a --test-case run answers NO); `text`
    /// stands in for what the user types into a text dialog the handler
    /// opens and confirms with OK (null: the real dialog, which a
    /// --test-case run cancels; QBX-372). "" when it was triggered, else why
    /// not: no such row, no such item, or a greyed one -- refused exactly as
    /// a click on it would be.
    QString triggerRowMenuItem( int row, const QString &name, const QString &item,
                                const bool *answer, const QString *text = nullptr );
    /// The answer a seam supplied for the handler running now; null when a
    /// user is asking (the real dialog asks).
    const bool *scriptedAnswer() const { return scriptedAnswer_; }
    /// The text a seam supplied for the handler running now (typed, then OK);
    /// null when a user is asked (the real dialog opens). QBX-372.
    const QString *scriptedText() const { return scriptedText_; }
    // --- OS drops onto the tree (QBX-373, CONTRACT item 14) ---

    /// Append a drop provider. Asked in the order they were added; the first
    /// that takes the drop has it.
    void addDropProvider( const SMediaBrowserDropProvider &provider );
    /// Would any provider take `mime`? (What dragEnter/dragMove accept by.)
    bool acceptsDrop( const QMimeData *mime );
    /// THE HEADLESS SEAM: drop the local files `paths` from outside onto the
    /// tree, as the REAL three events (DragEnter, DragMove, Drop) on its
    /// viewport carrying `QMimeData::setUrls()`, `answer` standing in for the
    /// user at a question the handler asks (null: the real question, which a
    /// --test-case run answers NO). "" when a provider took it, else why not.
    QString dropFiles( const QStringList &paths, const bool *answer );

    /// Re-list the current path (or search), re-expanding the directory rows
    /// that were expanded, as their listings arrive. What a menu act that
    /// changed the source's contents calls.
    void reload();

    /// One line of state plus one `name,size,dir` triple per row. THE oracle:
    /// see CONTRACT.md for the exact format, which `assert-media-browser`
    /// matches against.
    QString describe() const;

    /// True while any request this panel is displaying is still running — the
    /// root listing/search, a lazy expand, or a search still inside its
    /// debounce window. A test verb waits on this rather than sleeping.
    bool isBusy() const;

protected:
    // The first time the dock is actually shown is the first time a source may
    // be contacted (§B.4). A headless run never shows it, which is exactly
    // what keeps the qxa cases from opening anything a verb did not ask for.
    void showEvent( QShowEvent *event ) override;

private slots:
    void onSourceComboActivated( int index );
    void onRegistryChanged();
    void onPathEdited();
    void onUpClicked();
    void onSearchTextChanged();
    void onDebounceFired();
    void onRecursiveToggled( bool on );
    void onFilterMenuChanged();
    void onItemExpanded( QTreeWidgetItem *item );
    void onItemDoubleClicked( QTreeWidgetItem *item, int column );
    void onRetryClicked();
    void onContextMenuRequested( const QPoint &pos );

    void onEntriesReady( int requestId, const QVector<SMediaEntry> &batch,
                         bool final, int truncatedCount );
    void onRequestFailed( int requestId, const QString &message );

private:
    friend class SMediaBrowserTree;

    enum Mode { Browse, Search };

    void buildUi();
    void registerBuiltinSources();
    void reloadSourceCombo();
    void restoreState();

    /// Resolve sourceId_ through the registry and issue the first request.
    /// The ONLY place a source is contacted.
    void openCurrentSource();
    /// Cancel everything in flight, clear the tree, and issue the request the
    /// current mode/path/needle describe.
    void refreshRoot();
    void cancelAll();

    void appendEntries( QTreeWidgetItem *parent,
                        const QVector<SMediaEntry> &batch );
    QTreeWidgetItem *makeItem( const SMediaEntry &entry ) const;
    void collectRows( QTreeWidgetItem *parent, QVector<QTreeWidgetItem *> &out ) const;
    QVector<QTreeWidgetItem *> visibleRows() const;

    QMimeData *mimeForItem( const QTreeWidgetItem *item ) const;

    /// The row at depth-first index `row`, or the first named `name` (wins).
    QTreeWidgetItem *rowItem( int row, const QString &name ) const;
    /// The menu every provider builds for `item`; null when none adds an item.
    /// The caller owns it.
    QMenu *buildRowMenu( const QTreeWidgetItem *item, QWidget *parent );

    void showBanner( const QString &message );
    void hideBanner();
    void updateFooter();
    void persist( const QString &key, const QVariant &value );
    QString defaultPathForSource( const QString &sourceId ) const;

    // --- widgets ---
    QComboBox   *sourceCombo_   = nullptr;
    QToolButton *filterButton_  = nullptr;
    QMenu       *filterMenu_    = nullptr;
    QToolButton *upButton_      = nullptr;
    QLineEdit   *pathEdit_      = nullptr;
    QLineEdit   *searchEdit_    = nullptr;
    QCheckBox   *recursiveBox_  = nullptr;
    SMediaBrowserTree *tree_    = nullptr;
    QLabel      *footer_        = nullptr;
    QFrame      *banner_        = nullptr;
    QLabel      *bannerLabel_   = nullptr;
    QPushButton *bannerRetry_   = nullptr;
    QTimer      *debounce_      = nullptr;

    // --- state ---
    QString  sourceId_;
    QString  path_;
    QString  needle_;
    int      categoryMask_ = 1;      // smedia::Audio
    bool     recursive_    = false;
    Mode     mode_         = Browse;
    bool     opened_       = false;  // has the current source been contacted?

    SMediaSource      *source_      = nullptr;   // not owned (the registry's)
    SLocalMediaSource *localSource_ = nullptr;   // owned by THIS panel
    // The gate-3 test provider, present ONLY under SMARAGD_MEDIA_TEST_SOURCE=1.
    // Also owned by this panel.
    SDelayedLocalSource *delayedSource_ = nullptr;

    // Supersession (inv. 2): the id of the ROOT request being displayed, and
    // the pending lazy expands. A batch tagged with anything else is dropped.
    int rootRequest_ = 0;
    QHash<int, QTreeWidgetItem *> expandRequests_;

    int     truncated_ = 0;
    QString error_;

    // The row context menu (QBX-370).
    std::vector<SMediaBrowserMenuProvider> menuProviders_;
    // OS drops (QBX-373, item 14).
    std::vector<SMediaBrowserDropProvider> dropProviders_;
    bool takeDrop( const QMimeData *mime );
    const bool *scriptedAnswer_ = nullptr;
    const QString *scriptedText_ = nullptr;
    // Directory paths reload() re-expands as their rows arrive.
    QSet<QString> reexpand_;
};

#endif // SMEDIABROWSERPANEL_H
