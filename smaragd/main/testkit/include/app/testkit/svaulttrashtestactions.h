#ifndef SVAULTTRASHTESTACTIONS_H
#define SVAULTTRASHTESTACTIONS_H

#include <QMap>
#include <QString>
#include <QStringList>

#include "app/actions/saction.h"

/// `vault-trash-gesture op=delete|empty path= answer=yes|no expect=` (plan 59
/// V7, QBX-363) -- the user's delete (or empty) as SVaultTrashDialog runs it:
/// the known users gathered, the warning built, the question asked, and only
/// on a YES the move (or the emptying). Without `answer` the REAL question is
/// asked, which under --test-case answers NO: the gate on "a headless delete
/// changes nothing". `expect` = "" | declined | done | refused; without it a
/// refusal fails the verb and the other two pass.
class SVaultTrashGestureAction : public SAction
{
public:
    QString name() const override { return QStringLiteral( "vault-trash-gesture" ); }
    QStringList knownAttributes() const override
    {
        return { QStringLiteral( "op" ), QStringLiteral( "path" ),
                 QStringLiteral( "answer" ), QStringLiteral( "expect" ) };
    }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString op_;
    QString path_;
    QString answer_;
    QString expect_;
};

/// `assert-vault-trash` -- svaulttrash::describe(): `entries` (exact count),
/// `moves`, `restores`, `emptied`, `refusals` (exact, per process), `gesture`
/// (the last confirmation's outcome), `contains` / `absent` (substrings of the
/// whole dump, warning and known users included; `;`-separated, every one
/// must hold). At least one check.
class SAssertVaultTrashAction : public SAction
{
public:
    QString name() const override { return QStringLiteral( "assert-vault-trash" ); }
    QStringList knownAttributes() const override
    {
        return { QStringLiteral( "entries" ), QStringLiteral( "moves" ),
                 QStringLiteral( "restores" ), QStringLiteral( "emptied" ),
                 QStringLiteral( "refusals" ), QStringLiteral( "gesture" ),
                 QStringLiteral( "contains" ), QStringLiteral( "absent" ) };
    }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QMap<QString, QString> want_;
};

/// `set-recent-projects paths=` -- File > Open Recent's list, replaced:
/// `;`-separated, newest first; a relative path is against the working
/// directory, as save-project's. Through SSettings::addRecentProject(), as
/// opening a project does.
class SSetRecentProjectsAction : public SAction
{
public:
    QString name() const override { return QStringLiteral( "set-recent-projects" ); }
    QStringList knownAttributes() const override { return { QStringLiteral( "paths" ) }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString paths_;
};

/// `capture-file-tree dir= name=` -- remembers every file (SHA-256 of its
/// bytes) and folder below `dir` (relative to the test output dir; dot-names
/// included) under `name`, for assert-file-tree.
class SCaptureFileTreeAction : public SAction
{
public:
    QString name() const override { return QStringLiteral( "capture-file-tree" ); }
    QStringList knownAttributes() const override
    { return { QStringLiteral( "dir" ), QStringLiteral( "name" ) }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString dir_;
    QString name_;
};

/// `assert-file-tree dir= equalsCaptured= except=` -- the tree below `dir` is
/// the captured one, byte for byte, folder for folder, except paths starting
/// with one of `except` (`;`-separated, relative to `dir`; a folder is
/// spelled with its trailing `/`). Reports every added, removed and changed
/// path.
class SAssertFileTreeAction : public SAction
{
public:
    QString name() const override { return QStringLiteral( "assert-file-tree" ); }
    QStringList knownAttributes() const override
    {
        return { QStringLiteral( "dir" ), QStringLiteral( "equalsCaptured" ),
                 QStringLiteral( "except" ) };
    }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString dir_;
    QString captured_;
    QString except_;
};

#endif // SVAULTTRASHTESTACTIONS_H
