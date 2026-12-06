
#ifndef _SEXTERN_FILE_LIST_H
#define _SEXTERN_FILE_LIST_H

#include <qobject.h>
#include <QTreeWidget>
#include <qhash.h>

#include <functional>

#include "app/model/sobject.h"
#include "app/model/sproject.h"
#include "app/model/sexternfile.h"

class SExternFileList;
class QContextMenuEvent;
class QDragEnterEvent;
class QDragMoveEvent;
class QDropEvent;
class QMimeData;
class QShowEvent;
class QTimer;

class SExternFileItem
    : public QTreeWidgetItem
{
public:
    SExternFileItem( SExternFileList *parent, const SExternFile & );
    const SExternFile &getExternFile() const { return externFile_; };
private:
    const SExternFile &externFile_;
};

class SExternFileList
    : public QTreeWidget
{
    Q_OBJECT
public:
    SExternFileList( QWidget *parent, SProject *project );
    virtual ~SExternFileList();

    void setProject( SProject *project );

    // A DROP ONTO THE LIST (QBX-373; shell CONTRACT inv. 89). This widget
    // lives in app/model, which may include no other app module, so it knows
    // no archive, no verb and no project folder: the shell installs the hook
    // that decides. Asked with `commit` false while a drag hovers (true: it
    // would take this drop), then with `commit` true at the drop (true: it
    // took it). With no hook the list takes no drop, as before.
    using DropHook = std::function<bool( const QMimeData *mime, bool commit )>;
    void setDropHook( DropHook hook ) { dropHook_ = std::move( hook ); }

    SProject *project() const { return project_; }

    // THE PROJECT'S MEDIA FOLDER, USED AND UNUSED (QBX-377; model CONTRACT
    // "The unused-files scan", shell CONTRACT inv. 91). Beside the rows for
    // the files clips use and the assets, the list shows every file below
    // `<project>/media/` -- read by sunusedfiles::mediaFiles(), the ONE walk
    // the Unused files dock's media group is also read from -- and marks the
    // ones nothing references (italic, dimmed, "Unused", a tooltip saying
    // why). A media file a clip uses already has its extern-file row; it is
    // shown there, never twice, and marked there when nothing places it.
    //
    // WHEN IT IS READ: the walk costs a directory listing plus a reference
    // walk of the project, so it is never run per signal. Anything that can
    // change the answer only MARKS the media rows stale -- every applied
    // action, undo and redo (SProject::arrangementChanged, the action
    // chokepoint), a load (SProject::loaded), binding a project, a drop the
    // list took, the application becoming active again (files changed behind
    // its back), and the shell's Save As (the media folder moved) -- and one
    // coalescing timer re-reads it, and only while the list is VISIBLE; a
    // hidden list re-reads when it is shown.
    void scheduleMediaRefresh();
    // Re-read now if a trigger marked the media rows stale and nothing has
    // read them since: what the timer does, minus the timer and the
    // visibility test. For the seam, which runs with the list never shown.
    void flushMediaRefresh();

    /**
     * `files=N|assets=A|media=M|unused=U|scans=S|row0=<name> — <type> —
     * <refs>[ — unused]|...`, rows in display order. `files` counts the
     * extern-file rows, `media` the media-folder rows, `unused` the rows
     * shown as unused (read from the row's own font: what the user sees),
     * `scans` how often the media folder has been read since this list was
     * built. Fields are only ever APPENDED.
     */
    QString describe() const;

signals:
    // The user picked "Unused files..." from the context menu. This widget
    // lives in app/model, which may include NO other app module
    // (tools/check_layering.py, APP_DEPS['model'] == set()), so it cannot open
    // anything itself — the shell, which owns the docks, does that.
    //
    // It was `cleanupRequested()` and it opened SCleanupDialog, which deleted
    // permanently on its own looser copy of the recorder's naming (QBX-197).
    // The name changed with the destination: this asks to SEE the list, and
    // removing anything from it is a separate, confirmed, undoable gesture.
    void unusedRecordingsRequested();

    // "Add to vault..." on a file row (plan 59 V4, QBX-361; shell CONTRACT
    // inv. 87): the clip's file, by its local path. Announced only, for the
    // same reason as above: the shell asks where, and acts.
    void addToVaultRequested( const QString &localPath );

protected:
    void startDrag(Qt::DropActions supportedActions) override;
    void contextMenuEvent( QContextMenuEvent * ) override;
    void dragEnterEvent( QDragEnterEvent *e ) override;
    void dragMoveEvent( QDragMoveEvent *e ) override;
    void dropEvent( QDropEvent *e ) override;
    void showEvent( QShowEvent *e ) override;

private:
    void connectSignals();
    void populate();
    void disconnectSignals();

private slots:
    void externFileRemoved( const QString );
    void externFileAdded( const SExternFile & );
    void externFileRefChanged();

    // Live assets (proposal 05 feature (b)) are listed alongside sample files.
    // An asset body is a plain SObject (not an SExternFile), so it gets its own
    // rows keyed by asset name.
    void assetAdded( const QString &name, SObject &body );
    void assetRemoved( const QString &name );
    void assetRefChanged();

    void mediaRefreshTimeout_();
    void projectDestroyed_();

private:
    void refreshMedia_();
    // One spelling of the mark: font, colour and tooltip from one flag.
    void setUnusedMark_( QTreeWidgetItem *item, bool unused );

    DropHook dropHook_;
    SProject *project_;
    // This is ugly, but I don't know a better solution. We keep a second dict here
    // for the items, though they must also be kept inside the list...
    QHash<QString,SExternFileItem*> itemDict_;
    QHash<QString,QTreeWidgetItem*> assetItemDict_;   // asset name -> row
    QHash<SObject*,QString> assetNameByBody_;          // body -> asset name (refs)
    // Media-folder rows a clip's extern-file row does not already show,
    // keyed by sunusedfiles::keyOf( path ) (QBX-377).
    QHash<QString,QTreeWidgetItem*> mediaItemDict_;
    QTimer *mediaRefreshTimer_ = nullptr;
    bool mediaStale_ = false;
    int  mediaScans_ = 0;
};

#endif
