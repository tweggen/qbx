#ifndef SMISSINGSAMPLES_H
#define SMISSINGSAMPLES_H

#include <QList>
#include <QString>
#include <QStringList>

class SProject;

/**
 * WHAT THE LOAD'S "SAMPLES NOT FOUND" DIALOG LISTS, AND ITS "FIND MISSING"
 * (plan 59 §3.7, QBX-368; shell CONTRACT inv. 82).
 *
 * The dialog (SMissingSamplesDialog) and the `find-missing` verb are two
 * callers of the one engine here, so a script and a button press do the same
 * thing.
 *
 * rows(): one row per missing ITEM of the current document --
 *   - every vault reference that did not resolve (SProject::missingVaultRefs:
 *     a clip's placeholder and a sampler layer's `vault:` src), and
 *   - every file referenced by its PATH that is not there
 *     (SProject::missingFiles that are not a vault item's line: a clip's
 *     placeholder and a sampler layer's `file:` src).
 * A row names the item by NAME and by where it was (a vault item's hint, a
 * file's path); the hash and the reason are DETAIL only.
 *
 * findAndRelink(): searches folders for files whose BYTES are one of the
 * missing vault items (only files of a wanted size are hashed), may copy each
 * find into a vault folder, and RE-LINKS LIVE, without a reload: the clip
 * placeholder becomes the wave of the found file
 * (SProject::relinkMissingExternFile), and each sampler layer on the item
 * resolves again and decodes (SSamplerProgram::relinkVaultItemEverywhere).
 * Only a vault item can be found: a file referenced by its path has no
 * recorded contents to compare, and a name is never used to resolve (plan 59
 * inv. 1). A re-link is NOT an undo step and does not modify the project:
 * what is saved does not change, as when a load resolves the reference.
 */
namespace smissingsamples {

struct Row {
    QString kind;       // "clip" or "sampler layer"
    QString name;       // the file name (a vault item's recorded name)
    QString location;   // a vault item's hint (a path in the vault), a file's path
    QString hash;       // a vault item's identity; "" for a file referenced by path
    QString why;        // why it did not resolve (detail)

    // Only a vault item can be looked for: it has an identity to compare.
    bool findable() const { return !hash.isEmpty(); }
    // `"kick.wav" -- Drums/kick.wav (clip)`: name and where, never the hash.
    QString label() const;
    // The label, then the hash (or the path searched) and why: the detail.
    QString detail() const;
};

QList<Row> rows( SProject *project );

struct FindResult {
    int         wanted   = 0;   // missing vault items looked for
    int         hashed   = 0;   // files read (only files of a wanted size)
    int         found    = 0;   // items found
    int         relinked = 0;   // items re-linked live (a clip, a layer or both)
    QStringList added;          // vault paths the finds were copied to
    QStringList list;           // `<hash>><path relative to the base>`, sorted
    QStringList failures;       // what could not be added or re-linked, and why
    bool        ok = true;

    // `wanted=..|hashed=..|found=..|added=..|list=..|relinked=..`
    QString describe() const;
};

// `folders` are absolute. `intoVault` empty: nothing is added to the vault;
// else a folder of the vault the finds are copied into (never moved, nothing
// overwritten). `listBase` is what the `list` paths are relative to.
FindResult findAndRelink( SProject *project, const QStringList &folders,
                          const QString &intoVault, const QString &listBase );

}  // namespace smissingsamples

#endif
