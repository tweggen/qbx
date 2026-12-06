#ifndef SEXTERNMEDIATESTACTIONS_H
#define SEXTERNMEDIATESTACTIONS_H

#include "app/actions/saction.h"

#include <QString>

// Headless coverage for the MISSING-SAMPLE PLACEHOLDER and for
// "Collect external media".
//
// Both features are about what a project REFERENCES rather than about what it
// sounds like, so the oracle is the project's own extern-file dictionary. That
// is deliberate and it is the only honest oracle available: a missing sample is
// SILENT, and so is a track that was dropped for having one — an audio
// assertion cannot tell the fix from the bug it replaces.

// assert-extern-files — the shape of SProject::externFiles().
//
//   count    = total extern files the project holds (-1 = do not check)
//   missing  = how many of them are MISSING placeholders    (-1 = skip)
//   external = how many live OUTSIDE the project file's own folder tree
//              (SProject::externalMediaPaths(); -1 = skip). Always 0 for an
//              untitled project — there is nothing to be outside OF.
//
// `missing` is what gates the placeholder: before it, an unreachable sample
// left NO extern file at all (and took its clips with it), so "count=N,
// missing=M" fails in both directions — a build that drops the file fails the
// count, and one that loads it for real fails `missing`.
class SAssertExternFilesAction : public SAction {
public:
    QString name() const override
    { return QStringLiteral( "assert-extern-files" ); }
    QStringList knownAttributes() const override
    { return { "count", "missing", "external" }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    int count_    = -1;
    int missing_  = -1;
    int external_ = -1;
};

/**
 * `assert-unused-recordings` — what the Unused recordings dock would list
 * (plan 53 §6.3, P6).
 *
 * It reads `srecfiles::scanUnused`, THE SAME function the dock renders and
 * `cleanup-takes files="1"` would act on. Deliberately not the widget: a
 * scripted run has no dock, and asserting the SCAN is the stronger claim
 * anyway — the dock is a list view over it, and a second implementation of
 * the question is what would let the display and the sweep disagree about
 * which files are orphans.
 *
 *   count    how many entries the scan returns   (-1 = not checked)
 *   contains a substring of some entry's path or reason
 *   absent   a substring NO entry may carry
 *
 * THE DELETION IS NOT REACHABLE FROM HERE, on purpose: `files="1"` moves
 * files to the OS trash, and doing that inside a `-j4` suite is not something
 * a case may do. This verb gates the LIST; the deletion is hand-verified and
 * the PR says so.
 */
class SAssertUnusedRecordingsAction : public SAction {
public:
    QString name() const override
    { return QStringLiteral( "assert-unused-recordings" ); }
    QStringList knownAttributes() const override
    { return { "count", "contains", "absent" }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    int     count_ = -1;
    QString contains_;
    QString absent_;
};

/**
 * assert-unused-files — the Unused files list (QBX-374, shell CONTRACT inv.
 * 90): substring and count checks against `sunusedfiles::describe()`
 * (`recordings=N|media=M|r0=<name> — <why>|...|m0=<name> — <why>|...`), the
 * string built from `sunusedfiles::scan()`, which is the ONE call the dock
 * renders. With `dock="1"` the string is the LIVE dock's instead,
 * `SMainWindow::describeUnusedFilesDock()` (`dock=<title>|menu=<View menu
 * entry>|recordings=N|media=M|skipped=K|row0=...`), refreshed first: the
 * title, the menu label, the headings and the rows as a user sees them.
 *
 *   recordings  the recordings group's count (the scan's, without the
 *               session's skipped lanes)                    (-1 = not checked)
 *   media       the media-folder group's count              (-1 = not checked)
 *   contains    a substring the string must hold
 *   absent      a substring it must not hold
 *   dock        "0" (the scan) or "1" (the live dock)
 */
class SAssertUnusedFilesAction : public SAction {
public:
    QString name() const override
    { return QStringLiteral( "assert-unused-files" ); }
    QStringList knownAttributes() const override
    { return { "recordings", "media", "contains", "absent", "dock" }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    int     recordings_ = -1;
    int     media_      = -1;
    QString contains_;
    QString absent_;
    bool    dock_ = false;
};

/**
 * assert-file-list — the project's file list (QBX-377, shell CONTRACT inv.
 * 91): the LIVE resources dock's SExternFileList, read through
 * `SMainWindow::describeExternFileList()` (`files=N|assets=A|media=M|
 * unused=U|scans=S|row0=<name> — <type> — <refs>[ — unused]|...`). The
 * first call binds the list to the run's project; each call re-reads the
 * media folder only if a trigger marked it stale since.
 *
 *   files      extern-file (clip) rows                     (-1 = not checked)
 *   assets     asset rows                                  (-1 = not checked)
 *   media      media-folder rows (files no clip row shows) (-1 = not checked)
 *   unused     rows SHOWN as unused (italic)               (-1 = not checked)
 *   scansSinceLast  reads of the media folder since the previous
 *              assert-file-list's                          (-1 = not checked)
 *   contains   a substring the string must hold
 *   absent     a substring it must not hold
 */
class SAssertFileListAction : public SAction {
public:
    QString name() const override
    { return QStringLiteral( "assert-file-list" ); }
    QStringList knownAttributes() const override
    { return { "files", "assets", "media", "unused", "scansSinceLast",
               "contains", "absent" }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    int     files_  = -1;
    int     assets_ = -1;
    int     media_  = -1;
    int     unused_ = -1;
    int     scansSinceLast_ = -1;
    QString contains_;
    QString absent_;
};

// collect-external-media — run the SAME pass the resources dock's button runs
// (make-self-contained, plan 59 V3: SMakeSelfContainedAction), with the
// confirmation dialog and the report replaced by attribute assertions. Its
// inverse is the pass's: undoable since QBX-360.
//
//   expectCopied  = files copied into <projectdir>/media/       (-1 = skip)
//   expectMissing = placeholders skipped (nothing to copy)      (-1 = skip)
//   expectFailed  = copies that did not happen                  (-1 = skip)
class SCollectExternalMediaAction : public SAction {
public:
    QString name() const override
    { return QStringLiteral( "collect-external-media" ); }
    QStringList knownAttributes() const override
    { return { "expectCopied", "expectMissing", "expectFailed" }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    int expectCopied_  = -1;
    int expectMissing_ = -1;
    int expectFailed_  = -1;
};

#endif // SEXTERNMEDIATESTACTIONS_H
