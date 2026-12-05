#ifndef SSELFCONTAINED_H
#define SSELFCONTAINED_H

#include <QList>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QVector>

#include "app/actions/saction.h"
#include "app/model/svaultref.h"
#include "app/objects/sampler/ssamplerprogram.h"

class SExternFile;
class SProject;

/**
 * SELF-CONTAINED, EXPORT AND BUNDLE IMPORT (plan 59 V3, QBX-360; §3.8, inv. 7).
 *
 * A project is SELF-CONTAINED when it references no vault item, no file
 * outside its folder and no sampler layer source outside its folder
 * (SProject::externalMediaPaths() is empty). Three verbs move media
 * references, and they live in the shell because only the shell sees all
 * three kinds of holder: the extern files (model), the sampler programs
 * (objects/sampler) and the vault (SVaultIndex); the copy rules are the media
 * browser's (smediadrop::materialiseIntoDir, plan 38 §B.6).
 *
 *   make-self-contained       copies every outside item into <project>/media/
 *                             and rewrites the references to the copies, in
 *                             ONE undoable step.
 *   export-bundle path=       writes a folder another user can open: the
 *                             project as `path` and every item it references
 *                             in <folder>/media/. Changes nothing in the
 *                             project.
 *   bundle-media-into-vault   the import of a bundle, "into the vault": the
 *                             items in <project>/media/ go into the vault
 *                             (one it has already is recognised by hash and
 *                             not copied) and the references become vault
 *                             references, in ONE undoable step.
 *   export-sampler-program    nassau-digital DESIGN §10/§12's exported
 *                             program: a program file and an `audio/` folder.
 */
namespace sselfcontained {

// What a pass did, for the report and the gates.
struct Report {
    int copied  = 0;      // distinct files copied into the destination (or reused there)
    int waves   = 0;      // extern files re-pointed
    int layers  = 0;      // sampler layers re-pointed
    int added   = 0;      // bundle-media-into-vault: files copied into the vault
    int present = 0;      // ...and files the vault already had (by hash)
    QStringList missing;  // references with no bytes here (named, never counted)
    QStringList failed;   // copies or rewrites that did not happen, with why
    // `copied=..|waves=..|...`, the log line's tail.
    QString line() const;
};

// THE REFERENCES ONE STEP MOVES, before and after. What the undo of
// make-self-contained and of bundle-media-into-vault puts back: each extern
// file's dictionary key and vault reference, each program's whole state
// (restoreProgramState, byte for byte). The FILES a pass copied stay where
// they are on undo (nothing a pass made is ever deleted; a redo reuses them,
// by their bytes).
struct WaveChange {
    QPointer<SExternFile> wave;
    QString               from, to;
    SVaultRef             before, after;
};
struct ProgramChange {
    QPointer<SSamplerProgram>     program;
    SSamplerProgram::ProgramState before, after;
};
struct Changes {
    QVector<WaveChange>    waves;
    QVector<ProgramChange> programs;
    bool isEmpty() const { return waves.isEmpty() && programs.isEmpty(); }
};

// Move every reference of `c` to its `after` (forward) or `before` state.
// Stops at the first one that will not move and puts back what it moved.
bool applyChanges( SProject *project, const Changes &c, bool forward, QString *why );

}  // namespace sselfcontained

/// `make-self-contained` -- the resources dock's "Make self-contained"
/// button and the testkit's collect-external-media run THIS. Refused on an
/// untitled project (there is no folder to copy into). A placeholder or a
/// layer whose item is not here has no bytes: it is NAMED (`missing`),
/// never counted. Logs `make-self-contained: <Report::line()>`. Its inverse
/// puts every reference back; nothing to do is no step.
class SMakeSelfContainedAction : public SAction
{
public:
    QString name() const override { return QStringLiteral( "make-self-contained" ); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement & ) const override {}
    bool readXml( const QDomElement &, int ) override { return true; }

    // The last apply's report (this process).
    static const sselfcontained::Report &lastReport();
};

/// `export-bundle path=<folder>/<name>.qxp` -- see the namespace comment.
/// A relative `path` is below the test output dir in a test run (else the
/// working directory). REFUSED, writing nothing, when `path` exists (nothing
/// is overwritten) or when an item is missing here (a bundle without it would
/// not open as the project does). Not undoable: it changes no project.
/// Logs `export-bundle: <Report::line()>`.
class SExportBundleAction : public SAction
{
public:
    QString name() const override { return QStringLiteral( "export-bundle" ); }
    QStringList knownAttributes() const override { return { QStringLiteral( "path" ) }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

    explicit SExportBundleAction( const QString &path = QString() ) : path_( path ) {}

private:
    QString path_;
};

/// `bundle-media-into-vault into=<vault folder>` -- see the namespace
/// comment. `into` is a folder of the vault (relative to its root; default:
/// the project folder's own name, as a folder import is named after what was
/// imported, §3.9). Refused without a vault. Logs
/// `bundle-media-into-vault: <Report::line()>`.
class SBundleMediaIntoVaultAction : public SAction
{
public:
    QString name() const override { return QStringLiteral( "bundle-media-into-vault" ); }
    QStringList knownAttributes() const override { return { QStringLiteral( "into" ) }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

    explicit SBundleMediaIntoVaultAction( const QString &into = QString() ) : into_( into ) {}

private:
    QString into_;
};

/// `export-sampler-program trackPath= slotIndex= path=<folder>/<name>.xml` --
/// the program the NassauDigital instance PLAYS (a library instance's base
/// with its overlay applied) as the core writes it, every file layer's
/// source copied into <folder>/audio/ and named `file:audio/<name>`. REFUSED,
/// writing nothing, when `path` exists, when a layer's item is missing here,
/// or when a layer plays a live asset link (`link:`), which the export would
/// have to bake to audio (DESIGN §10; not built). Not undoable. The root is
/// SAction::pathRoot_ (check_pathroot job 2). Logs
/// `export-sampler-program: <Report::line()>`.
class SExportSamplerProgramAction : public SAction
{
public:
    QString name() const override { return QStringLiteral( "export-sampler-program" ); }
    QStringList knownAttributes() const override
    {
        return { QStringLiteral( "trackPath" ), QStringLiteral( "slotIndex" ),
                 QStringLiteral( "path" ) };
    }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString trackPath_ = QStringLiteral( "0" );
    int     slotIndex_ = 0;
    QString path_;
};

#endif
