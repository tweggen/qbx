#ifndef SROAMINGPREFSTESTACTIONS_H
#define SROAMINGPREFSTESTACTIONS_H

#include <QMap>
#include <QString>
#include <QStringList>

#include "app/actions/saction.h"

/**
 * ROAMING PREFERENCES' seams (plan 59 V6, QBX-358). None is undoable: a
 * preference is not an edit to the arrangement (set-option's convention).
 *
 * What only separate starts can show -- first use copying once, a second
 * start not overwriting the vault with the INI, a second machine binding a
 * vault that already has group files -- is `qxa.vault_prefs_xproc`
 * (tests/run_vault_prefs_xproc.cmake), over tests/cases/vault_prefs_xproc/.
 */

/// `assert-option` -- one key as SSettings::value() answers it, and WHERE the
/// answer came from: `source` = vault | ini | default, read through
/// SSettings::sourceOf(), the same lookup value() makes. `value` compares
/// value( key, SOpt::def( key ) ).toString() (a list is joined with `,`).
/// At least one of the two is required.
class SAssertOptionAction : public SAction
{
public:
    QString name() const override { return QStringLiteral( "assert-option" ); }
    QStringList knownAttributes() const override
    { return { QStringLiteral( "key" ), QStringLiteral( "value" ),
               QStringLiteral( "source" ) }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString key_;
    bool    hasValue_ = false;
    QString value_;
    QString source_;
};

/// `assert-roaming-prefs` -- match SSettings::describeRoaming() (the
/// SRoamingPrefs dump). Each named attribute matches its own `|`-separated
/// FIELD exactly: `bound`, `migrated`, `migrationWrites`, `groupWrites`,
/// `conflictReports`, `conflicts` (`;`-joined file names, sorted), `files`
/// (the group stems with a file, `,`-joined), `unreadable`, `refused`.
/// `root` is resolved against the case's output directory when relative.
/// `contains` / `absent` are substrings of the whole dump. At least one.
class SAssertRoamingPrefsAction : public SAction
{
public:
    QString name() const override { return QStringLiteral( "assert-roaming-prefs" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QMap<QString, QString> want_;
};

/// `vault-sync-deliver` -- what a sync tool does while qbx runs: replaces
/// `<vault>/<to>` with the bytes of `from` (relative = under the case's
/// output directory), whole, through QSaveFile. Refused with no open vault,
/// and when `to` is absolute or climbs out of the vault.
class SVaultSyncDeliverAction : public SAction
{
public:
    QString name() const override { return QStringLiteral( "vault-sync-deliver" ); }
    QStringList knownAttributes() const override
    { return { QStringLiteral( "from" ), QStringLiteral( "to" ) }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString from_;
    QString to_;
};

#endif
