#ifndef SVAULTREFACTIONS_H
#define SVAULTREFACTIONS_H

#include <QList>
#include <QString>
#include <QStringList>

#include "app/actions/saction.h"
#include "tw/core/twtypes.h"

/**
 * The vault REFERENCE verbs (plan 59 V2, QBX-359). They live in the shell
 * because the index (SVaultIndex) does: the model, the wave and the sampler
 * slices see a vault reference only through svaultref's resolver.
 */

/// `place-vault-item (hash= | path=) trackPath= (timePos= | slotIndex= layer=)`
/// -- a NEW placement from the vault (§3.6). The item is named by its hash,
/// or by its path inside the vault as a browser shows it (the index gives the
/// hash, hashing the file now if it must); what is written is always the
/// hash. It is resolved through the index to a LOCAL path (refused, with the
/// reason, when it does not resolve) and then:
///   - as a CLIP (no `layer`): add-sample over that local path (§3.7),
///     stamped with the reference, so the wave is saved as a <vaultref>. Its
///     inverse is add-sample's (remove-sample), whose own inverse carries the
///     reference again;
///   - on a SAMPLER LAYER (`layer` > 0, on the NassauDigital in `slotIndex`):
///     set-layer src="vault:<hash>", with set-layer's inverse.
/// `trackPath` is root-qualified as add-sample's; the root is
/// SAction::pathRoot_ (check_pathroot job 2).
///
/// `copy`="1" (plan 59 V5, QBX-362; §8.3): a COPY into the project instead of
/// a reference -- what a drag from the media browser's Vault source places
/// with Alt held. The item is resolved the same way, copied to
/// `<project dir>/media/` (smediadrop::materialiseIntoProject: the media
/// browser's naming, never overwriting, the same bytes reused), and placed by
/// a PLAIN add-sample over the copy: no reference, no path into the vault.
/// Clips only (refused with `layer`), and refused while the project has never
/// been saved -- there is no project folder to copy into, and placing the
/// vault's own path instead would write an outside path (D6). Undo removes
/// the clip and leaves the copied file, as a `media:` drop does (plan 38
/// §B.6).
class SPlaceVaultItemAction : public SAction
{
public:
    SPlaceVaultItemAction() = default;
    // A drag from the Vault source: the item by its vault path (what the
    // browser shows), a CLIP at `timePos`, referenced or (`copy`) copied.
    SPlaceVaultItemAction( const QString &path, const QList<int> &trackPath,
                           offset_t timePos, bool copy )
        : path_( path ), trackPath_( trackPath ), timePos_( timePos ),
          copy_( copy ) {}

    QString name() const override { return QStringLiteral( "place-vault-item" ); }
    QStringList knownAttributes() const override
    {
        return { QStringLiteral( "hash" ), QStringLiteral( "path" ),
                 QStringLiteral( "trackPath" ), QStringLiteral( "timePos" ),
                 QStringLiteral( "slotIndex" ), QStringLiteral( "layer" ),
                 QStringLiteral( "copy" ) };
    }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString    hash_;
    QString    path_;        // inside the vault; the index gives the hash
    QList<int> trackPath_ = { 0 };
    offset_t   timePos_   = 0;
    int        slotIndex_ = 0;
    int        layer_     = 0;    // > 0: a sampler layer, not a clip
    bool       copy_      = false;   // a project copy, not a reference
};

/// `find-missing folders= into=` -- "Find missing" (§3.7): search the folders
/// (';'-separated; a relative one is below the test output dir in a test run,
/// else the working directory) for files whose BYTES are one of the current
/// project's unresolved vault references (SProject::missingVaultRefs()). With
/// `into` (a folder of the vault) each found file is COPIED into the vault
/// there (never moved, nothing overwritten), and the index rescanned. Every
/// find RE-LINKS LIVE (QBX-368): the clip placeholder and each sampler layer
/// on it play the found file now, without a reload. The engine is
/// smissingsamples::findAndRelink, which the "Samples not found" dialog's
/// Find missing button runs too. Not undoable, and no modification: what is
/// saved does not change. The result is logged and kept for assert-vault-refs
/// (lastResult()).
class SFindMissingAction : public SAction
{
public:
    QString name() const override { return QStringLiteral( "find-missing" ); }
    QStringList knownAttributes() const override
    { return { QStringLiteral( "folders" ), QStringLiteral( "into" ) }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

    // `wanted=..|hashed=..|found=..|added=..|list=<hash>><path>;...|relinked=..`,
    // of the last run in this process.
    static QString lastResult();

private:
    QString folders_;
    QString into_;
};

#endif
