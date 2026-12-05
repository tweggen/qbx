
#ifndef _SEXTERN_FILE_LIST_H
#define _SEXTERN_FILE_LIST_H

#include <qobject.h>
#include <QTreeWidget>
#include <qhash.h>

#include "app/model/sobject.h"
#include "app/model/sproject.h"
#include "app/model/sexternfile.h"

class SExternFileList;
class QContextMenuEvent;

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

signals:
    // The user picked "Unused recordings..." from the context menu. This widget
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

private:
    SProject *project_;
    // This is ugly, but I don't know a better solution. We keep a second dict here
    // for the items, though they must also be kept inside the list...
    QHash<QString,SExternFileItem*> itemDict_;
    QHash<QString,QTreeWidgetItem*> assetItemDict_;   // asset name -> row
    QHash<SObject*,QString> assetNameByBody_;          // body -> asset name (refs)
};

#endif
