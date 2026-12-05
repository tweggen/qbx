#ifndef SVAULTENTRY_H
#define SVAULTENTRY_H

#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>

#include "app/actions/saction.h"

class SProject;

/**
 * ENTRY INTO THE VAULT (plan 59 V4, QBX-361; §3.9, D7, D8). Shell CONTRACT
 * inv. 87. Content enters the vault only by an explicit act; these are the
 * acts, and the verbs the UI submits:
 *
 *   add-to-vault           "Add to vault" on a clip's file, a media-browser
 *                          sample or a sampler layer: the file is copied into
 *                          a vault folder the user picks (default Inbox/),
 *                          hashed, its sidecar written; with reference="1"
 *                          the project's references to it become vault
 *                          references, in ONE undoable step.
 *   import-into-vault      a zip archive or a folder, unpacked / copied into
 *                          a NEW vault folder named after it, then hashed and
 *                          indexed. The zip goes through the one decompressor
 *                          (app/media/smediaarchive.h).
 *   convert-outside-media  the self-contained banner's conversion (D7): per
 *                          OLD outside file, "add to vault and reference" or
 *                          "collect into the project", in ONE undoable step.
 *
 * The passes are sselfcontained's (planIntoVault, planIntoProject, finish):
 * the copy rules, the reference moves and their inverse are the ones
 * make-self-contained and bundle-media-into-vault use.
 *
 * A relative `path` is resolved against the working directory, as
 * add-sample's filePath is -- so a script names a file the way it placed it.
 */

/// `add-to-vault (path= | trackPath= slotIndex= layer=) into="Inbox" reference="0"`
/// -- the file at `path` (a clip's file, or a sample the media browser shows),
/// or the files the sampler layers `layer` (ids, comma-separated: the sampler
/// editor's selected zones) of the NassauDigital in `slotIndex` play. Refused
/// without a vault, for a file that cannot be read, and for a layer that
/// plays a vault item already, a live asset link or nothing.
/// The item: the vault's own when it holds these bytes anywhere (by hash,
/// `present`), else a copy into `into` (`added`; "<name> (2).<ext>" on a
/// clash, never an overwrite); its sidecar written (§3.4). With `reference`
/// = "1": every clip and every sampler layer of the project that uses this
/// file by path is re-pointed at the vault item -- a <vaultref>, a
/// `vault:<hash>` src -- in ONE undo step, whose undo puts the old
/// references back byte for byte (the vault copy stays). Without it, or with
/// nothing to rewrite, the project does not change and no undo step is made.
/// Logs `add-to-vault: <vault path> (added|present) <Report::line()>`.
class SAddToVaultAction : public SAction
{
public:
    SAddToVaultAction() = default;
    SAddToVaultAction( const QString &path, const QString &into, bool reference )
        : path_( path ), into_( into ), reference_( reference ) {}

    QString name() const override { return QStringLiteral( "add-to-vault" ); }
    QStringList knownAttributes() const override
    {
        return { QStringLiteral( "path" ), QStringLiteral( "trackPath" ),
                 QStringLiteral( "slotIndex" ), QStringLiteral( "layer" ),
                 QStringLiteral( "into" ), QStringLiteral( "reference" ) };
    }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

    // Layers' files instead of `path` (the root is SAction::pathRoot_).
    void setLayers( const QString &trackPath, int slotIndex, const QList<int> &layers )
    {
        trackPath_ = trackPath;
        slotIndex_ = slotIndex;
        layers_    = layers;
    }
    // The vault path the last apply in this process added or found, "" when
    // it was refused. For the UI's report.
    static QString lastVaultPath();
    static bool    lastWasPresent();

private:
    QString path_;
    QString trackPath_ = QStringLiteral( "0" );
    int     slotIndex_ = 0;
    QList<int> layers_;       // non-empty: the files these sampler layers play
    QString into_      = QStringLiteral( "Inbox" );
    bool    reference_ = false;
};

/// `import-into-vault path=<archive.zip | folder> into=""` -- §3.9's zip or
/// folder import. The destination is ALWAYS A NEW vault folder: `into` (a
/// name at the vault's top; default the archive's or the folder's own name),
/// or "<into> (2)", "(3)", ... when that is taken -- an import never merges
/// into, or writes over, anything the vault holds. A zip is extracted by
/// smediaarchive::extractZip (Deflate64 and encrypted entries REFUSED with
/// the reason, the rest still imported); a folder is copied file by file
/// (hidden files and symbolic links skipped). Then the index rescans and
/// hashes everything before the verb returns. No sidecar is written (§3.4:
/// an import is not a tag or an "Add to vault"). Refused without a vault, for
/// a source that is neither a zip nor a folder, and for a folder inside the
/// vault or holding it. Not undoable: it changes no project (the files stay,
/// as every vault copy does). Logs
/// `import-into-vault: files=.. refused=.. skipped=.. reused=.. into=<vault
/// folder>`, and each refusal with its reason.
class SImportIntoVaultAction : public SAction
{
public:
    SImportIntoVaultAction() = default;
    explicit SImportIntoVaultAction( const QString &path, const QString &into = QString() )
        : path_( path ), into_( into ) {}

    QString name() const override { return QStringLiteral( "import-into-vault" ); }
    QStringList knownAttributes() const override
    { return { QStringLiteral( "path" ), QStringLiteral( "into" ) }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

    struct Result {
        bool        ok = false;
        QString     error;
        QString     into;       // the new vault folder (vault-relative)
        int         files = 0;
        int         reused = 0;
        QStringList refused;    // "<entry>: <why>"
        QStringList skipped;
        QString line() const;
    };
    // Of the last apply in this process (for the UI's report).
    static const Result &lastResult();

private:
    QString path_;
    QString into_;
};

/// `convert-outside-media into="Inbox"` with `<file path= to="vault|project"/>`
/// children -- the self-contained banner's "Convert outside files…" (D7).
/// Each named file must be one of sselfcontained::outsideFiles() (an OLD path
/// outside the project folder, used by a clip or a sampler layer, present on
/// this computer); a file that is not is named and left alone. `vault`: the
/// file becomes a vault item (by hash, or copied into `into`, its sidecar
/// written) and its references vault references, as add-to-vault
/// reference="1"; `project`: it is copied into <project>/media/ and its
/// references re-pointed, as make-self-contained. ALL IN ONE UNDO STEP; the
/// copies stay on undo. Refused on an untitled project, and with a `vault`
/// file and no vault. Logs `convert-outside-media: vault=<n> project=<n>
/// <Report::line()>`.
class SConvertOutsideMediaAction : public SAction
{
public:
    SConvertOutsideMediaAction() = default;
    using Choice = QPair<QString, bool>;   // (path, true = into the vault)
    SConvertOutsideMediaAction( const QList<Choice> &files, const QString &into )
        : files_( files ), into_( into ) {}

    QString name() const override { return QStringLiteral( "convert-outside-media" ); }
    QStringList knownAttributes() const override { return { QStringLiteral( "into" ) }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QList<Choice> files_;
    QString       into_ = QStringLiteral( "Inbox" );
};

#endif
