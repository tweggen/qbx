#ifndef SARCHIVEDROP_H
#define SARCHIVEDROP_H

// sarchivedrop.h — A ZIP DROPPED INTO THE PROJECT (QBX-373; shell CONTRACT
// inv. 89).
//
// The author's decisions: zips are read through the same interface as other
// media (2026-12-06), and the DESTINATION FOLLOWS WHERE THE USER IMPORTS TO
// (2026-12-05). A zip dropped on the ASSET STORE (the resources dock,
// SExternFileList) is imported into the PROJECT: extracted, by the one
// decompressor, into <project>/media/<archive name>/ -- the folder
// map-drum-folder extracts the same zip into (smediadrop::
// archiveFolderInProject), so a kit built from it later reuses every file.
// A zip dropped on the media browser while it shows the VAULT is
// import-into-vault instead (svaultentrybrowsermenu, mediabrowser item 14).
//
// The verb is `import-into-project path=<zip>`, so a script and a drop run the
// same code. It changes no project (nothing is placed and no reference is
// written: the files are the project's to use, and until something uses
// them they are what "Unused files" lists), so it is NOT an undo step and
// does not modify the project. Nothing is ever overwritten: the decompressor
// places each entry by the copy rules (never an overwrite, "name (2).ext" on
// a clash, the same bytes reused).

#include "app/actions/saction.h"

#include <QString>
#include <QStringList>

class QMimeData;
class QWidget;

/// `import-into-project path=<zip>` -- extract a zip archive into
/// <project dir>/media/<archive name>/. REFUSED: no path, not a .zip, not a
/// file, an untitled project (no folder), an archive that cannot be read, an
/// archive of which nothing could be extracted. Not undoable.
class SImportIntoProjectAction : public SAction
{
public:
    SImportIntoProjectAction() = default;
    explicit SImportIntoProjectAction( const QString &path ) : path_( path ) {}

    QString name() const override { return QStringLiteral( "import-into-project" ); }
    QStringList knownAttributes() const override { return { QStringLiteral( "path" ) }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

    struct Result {
        bool        ok = false;
        QString     error;
        QString     into;       // project-relative ("media/My Kit")
        int         files = 0;
        int         reused = 0;
        QStringList refused;    // "<entry>: <why>"
        QStringList skipped;
        QString line() const;   // files=.. refused=.. skipped=.. reused=.. into=..
    };
    // Of the last apply in this process (for the drop's report).
    static const Result &lastResult();

private:
    QString path_;
};

namespace sarchivedrop {

// The local .zip files a drop carries, in its order: an OS drop's file URLs
// and the product's own `file:` payload (a zip row of the media browser), so a
// zip picked in the browser and one dropped from outside are one thing.
QStringList zipsOf( const QMimeData *mime );

// THE FOLDERS a drop carries (QBX-388; objects/sampler CONTRACT 47), in its
// order, absolute and cleaned: an OS drop's local DIRECTORY URLs, and a
// media-browser FOLDER row (SMediaBrowserPanel::folderMime(), mediabrowser
// item 15): `file:<path>` as it is, the vault's `vaultitem:<folder>` resolved
// against the open vault (sdrumkitui::vaultFolder: inside the vault, not
// hidden, not the trash, a folder). A payload that names no folder is not one.
QStringList foldersOf( const QMimeData *mime );

// The local FILES (not folders) of an OS drop's URLs, in its order: what a
// folder drop refuses beside it.
QStringList filesOf( const QMimeData *mime );

// THE ASSET STORE'S DROP HOOK (SExternFileList::setDropHook): takes a drop
// that carries at least one zip (`commit` false: would take it); at the drop,
// imports each zip into the project, in order, and tells the user what
// happened on `window`'s status bar (a refusal also in a warning box, except
// in a --test-case run). Any other file in the drop is left alone.
bool dropOnProject( QWidget *window, const QMimeData *mime, bool commit );

// The last thing dropOnProject() told the user ("" = nothing yet).
QString lastMessage();

}  // namespace sarchivedrop

#endif
