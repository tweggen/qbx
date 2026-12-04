#ifndef SVAULTINDEXTESTACTIONS_H
#define SVAULTINDEXTESTACTIONS_H

#include <QMap>
#include <QString>
#include <QStringList>

#include "app/actions/saction.h"

/**
 * The VAULT INDEX's seams (plan 59 V1, QBX-357). None is undoable: the index
 * is per-machine derived data, and a sidecar is the user's metadata about a
 * file, not an edit to the arrangement.
 *
 * What one process cannot show -- that a second start rehashes only what
 * changed, that the index file holds the hashes an independent SHA-256
 * computes, that a scan leaves nothing in the vault -- is gated by
 * `qxa.vault_index_xproc` (tests/run_vault_index_xproc.cmake).
 */

/// `rescan-vault` -- SVaultIndex::rescan() now, then (`wait`="1") pump the
/// event loop until no hash is queued, up to `timeoutMs`="60000". Fails when
/// no index is active (no vault), or when the wait times out.
class SRescanVaultAction : public SAction
{
public:
    QString name() const override { return QStringLiteral( "rescan-vault" ); }
    QStringList knownAttributes() const override
    { return { QStringLiteral( "wait" ), QStringLiteral( "timeoutMs" ),
               QStringLiteral( "holdHashing" ) }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    bool wait_ = true;
    int  timeoutMs_ = 60000;
    // "" = leave as is; "1" holds the background hasher (needs wait="0"), "0"
    // releases it (SVaultIndex::setHashingHeld, plan 59 V2).
    QString holdHashing_;
};

/// `assert-vault-index` -- match SVaultIndex. Paths are RELATIVE to the vault
/// root. Per path (`path`): `hash` (exact; "" = not hashed), `indexed` (0|1),
/// `sameAs` (another path with the same, non-empty hash), `tags` (comma list,
/// sorted). Per hash (`hash` without `path`): `paths` (';'-joined, sorted),
/// `tags`. Fields of describe() matched exactly: `active`, `files`, `hashed`,
/// `pending`, `items`, `duplicates`, `conflicts`, `sidecars`, `orphanSidecars`,
/// `repaired`, `rehashes`, `sidecarWrites`, `indexOutsideVault`. `contains` /
/// `absent`: substrings of describe(). `idle`="1" first waits for the index to
/// go idle; `timeoutMs`="0" re-checks until everything holds or it elapses
/// (the watcher). At least one check is required.
class SAssertVaultIndexAction : public SAction
{
public:
    QString name() const override { return QStringLiteral( "assert-vault-index" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QStringList check_() const;
    QMap<QString, QString> want_;
};

/// `tag-vault-item path= tags= note=` -- the user tags an item: the one call
/// that writes a sidecar (SVaultIndex::writeSidecar). Fails when it refuses.
class STagVaultItemAction : public SAction
{
public:
    QString name() const override { return QStringLiteral( "tag-vault-item" ); }
    QStringList knownAttributes() const override
    { return { QStringLiteral( "path" ), QStringLiteral( "tags" ),
               QStringLiteral( "note" ) }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString path_;
    QString tags_;
    QString note_;
};

/// `test-file-op op=rename|copy|remove|append path= to= text=` -- what a file
/// manager or a sync tool does to a file OUTSIDE qbx, so a case can stage it.
/// Relative paths are below the case's --test-output-dir; a path that climbs
/// out of it is refused.
class STestFileOpAction : public SAction
{
public:
    QString name() const override { return QStringLiteral( "test-file-op" ); }
    QStringList knownAttributes() const override
    { return { QStringLiteral( "op" ), QStringLiteral( "path" ),
               QStringLiteral( "to" ), QStringLiteral( "text" ) }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString op_;
    QString path_;
    QString to_;
    QString text_;
};

#endif // SVAULTINDEXTESTACTIONS_H
