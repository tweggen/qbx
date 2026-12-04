#ifndef SVAULTTESTACTIONS_H
#define SVAULTTESTACTIONS_H

#include <QMap>
#include <QString>
#include <QStringList>

#include "app/actions/saction.h"

/**
 * The USER VAULT's seams (plan 59 V0, QBX-356). None is undoable: the vault's
 * location is a per-user machine fact, not an edit to the arrangement -- the
 * call set-count-in and set-pre-roll make for their preferences.
 *
 * What a single process cannot show -- that a SECOND START keeps the id byte
 * for byte, that a configured folder missing at startup is not recreated --
 * is gated by `qxa.vault_xproc` (tests/run_vault_xproc.cmake), which runs the
 * cases in tests/cases/vault_xproc/ as separate processes over one vault.
 */

/// `assert-vault` -- match SVault::describe().
///
/// Each named attribute matches its own `|`-separated FIELD exactly:
/// `state` (absent | disabled | unavailable | present), `source` (none | env |
/// settings), `id`, `idValid`, `format`, `configured`, `created`, `idWrites`,
/// `formatWrites`, `asks`, `declined`. `root` is resolved against the case's
/// --test-output-dir when relative and compared cleaned. `proposalName` is the
/// LAST component of the proposal (e.g. "Smaragd Vault"). `contains` /
/// `absent` are substrings of the whole dump. At least one is required.
class SAssertVaultAction : public SAction
{
public:
    QString name() const override { return QStringLiteral( "assert-vault" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QMap<QString, QString> want_;   // attribute -> expected value
};

/// `request-vault` -- "something needs the vault" (plan 59 §8.1), through
/// the REAL entry point later milestones call: SVaultDialog::request(), whose
/// question answers NO headless. `expect` = "" | "0" | "1" checks the return
/// (whether a vault is open afterwards).
class SRequestVaultAction : public SAction
{
public:
    QString name() const override { return QStringLiteral( "request-vault" ); }
    QStringList knownAttributes() const override
    { return { QStringLiteral( "expect" ) }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString expect_;
};

/// `set-vault-path path=<dir>` -- the user's CONFIRMED choice, as the dialog's
/// "Use this folder" hands it to SVault::choose(): creates or adopts the
/// folder and stores `vault/path`. A relative `path` is resolved against the
/// case's --test-output-dir. `path=""` is Options -> Vault -> Forget
/// (SVault::forget()). Refused -- the action fails -- when the vault refuses,
/// e.g. while SMARAGD_VAULT_DIR owns the location.
class SSetVaultPathAction : public SAction
{
public:
    QString name() const override { return QStringLiteral( "set-vault-path" ); }
    QStringList knownAttributes() const override
    { return { QStringLiteral( "path" ) }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString path_;
};

/// `assert-vault-options` -- the Options -> Vault page, built off screen (the
/// assert-mixing-options house pattern), matched against
/// SOptionsDialog::describeVaultPage(). `contains` / `absent` (at least one).
class SAssertVaultOptionsAction : public SAction
{
public:
    QString name() const override
    { return QStringLiteral( "assert-vault-options" ); }
    QStringList knownAttributes() const override
    { return { QStringLiteral( "contains" ), QStringLiteral( "absent" ) }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString contains_;
    QString absent_;
};

/// `vault-options-press button=choose|forget` -- press one of the Vault
/// page's buttons on a REAL, off-screen SOptionsDialog. A greyed button is
/// refused (the action fails), as the mouse would find it dead. `choose`
/// opens the location dialog, which answers NO headless.
class SVaultOptionsPressAction : public SAction
{
public:
    QString name() const override
    { return QStringLiteral( "vault-options-press" ); }
    QStringList knownAttributes() const override
    { return { QStringLiteral( "button" ) }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString button_;
};

#endif // SVAULTTESTACTIONS_H
