#ifndef SVAULTREFTESTACTIONS_H
#define SVAULTREFTESTACTIONS_H

#include <QMap>
#include <QString>
#include <QStringList>

#include "app/actions/saction.h"

/// `assert-vault-refs` (plan 59 V2, QBX-359) -- the vault references of the
/// current project, read from the model: describe() is
/// `missing=<n>|missingList=<hash>@<where>;…|vaultWaves=<n>|placeholders=<n>|
/// waves=<name>:<hash>:<hint>:<missing 0/1>;…|find=<find-missing's last result>`
/// (the lists sorted). `missing` (SProject::missingVaultRefs()),
/// `vaultWaves` (extern files holding a vault reference) and `placeholders`
/// (those of them that are missing) match exactly; `contains` / `absent` are
/// substrings. At least one check is required.
class SAssertVaultRefsAction : public SAction
{
public:
    QString name() const override { return QStringLiteral( "assert-vault-refs" ); }
    QStringList knownAttributes() const override
    {
        return { QStringLiteral( "missing" ), QStringLiteral( "vaultWaves" ),
                 QStringLiteral( "placeholders" ), QStringLiteral( "contains" ),
                 QStringLiteral( "absent" ) };
    }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

    static QString describe( SProject *project );

private:
    QMap<QString, QString> want_;
};

/// `assert-file-matches actual= expected= pattern= count=` (plan 59 V2) --
/// the matches of `pattern` (a QRegularExpression, `.` matching newlines,
/// non-overlapping) in `actual`, as a sorted list, must equal those in
/// `expected` byte for byte; `count` (>= 0) also fixes how many there are,
/// and without `expected` only the count is checked. Paths as
/// assert-file-contains's (the working directory). It exists because a whole
/// .qxp is never byte-identical across a load: object ids are addresses and
/// the order of objects follows the loader, so "saved back verbatim" is gated
/// on the ELEMENTS that must be: a <vaultref>, a `filename`, a program text.
class SAssertFileMatchesAction : public SAction
{
public:
    QString name() const override { return QStringLiteral( "assert-file-matches" ); }
    QStringList knownAttributes() const override
    {
        return { QStringLiteral( "actual" ), QStringLiteral( "expected" ),
                 QStringLiteral( "pattern" ), QStringLiteral( "count" ) };
    }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString actual_;
    QString expected_;
    QString pattern_;
    int     count_ = -1;
};

/// `missing-samples-dialog [find= into=] [rows= findable= findEnabled=
/// contains= absent= detailsContains= detailsAbsent=]` (QBX-368) -- builds
/// the load's "Samples not found" dialog (SMissingSamplesDialog, never shown)
/// over the current project, as the main window does after a load. With
/// `find` (';'-separated folders, a relative one below the test output dir,
/// as find-missing's) it answers the folder picker with them, ticks "Add
/// found files to the vault" when `into` names a vault folder, and CLICKS
/// Find missing... -- the button's own clicked signal. Then it asserts on
/// the dialog's list as shown (SMissingSamplesDialog::describe():
/// `rows=N|findable=M|list=<"name" -- where (kind)>;...|status=...`) and on
/// its Details text. `findEnabled` (0/1) is the button's state BEFORE the
/// click.
class SMissingSamplesDialogAction : public SAction
{
public:
    QString name() const override { return QStringLiteral( "missing-samples-dialog" ); }
    QStringList knownAttributes() const override
    {
        return { QStringLiteral( "find" ), QStringLiteral( "into" ),
                 QStringLiteral( "rows" ), QStringLiteral( "findable" ),
                 QStringLiteral( "findEnabled" ), QStringLiteral( "contains" ),
                 QStringLiteral( "absent" ), QStringLiteral( "detailsContains" ),
                 QStringLiteral( "detailsAbsent" ) };
    }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QMap<QString, QString> want_;
};

#endif // SVAULTREFTESTACTIONS_H
