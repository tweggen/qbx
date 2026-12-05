#ifndef _SMISSINGSAMPLESDIALOG_H
#define _SMISSINGSAMPLESDIALOG_H

#include <QDialog>
#include <QPointer>
#include <QStringList>

class QCheckBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QTreeWidget;
class SProject;

/**
 * THE LOAD'S ONE "SAMPLES NOT FOUND" DIALOG, WITH "FIND MISSING..." (plan 59
 * §3.7, QBX-368; the author's decisions of 2026-12-05).
 *
 * 1. ONE ROW PER MISSING ITEM, clips and sampler layers alike, vault items and
 *    files referenced by their path alike (smissingsamples::rows). A row names
 *    the item by NAME and by where it was (a vault item's hint, a file's
 *    path) and what uses it; the HASH and the reason are detail only (the
 *    row's tooltip and the Details text).
 * 2. FIND MISSING... asks for one or more folders and searches them BY HASH
 *    for the missing vault items (smissingsamples::findAndRelink: only files
 *    of a wanted size are read; a name is never used). Ticked, "Add found
 *    files to the vault" copies each find into the vault folder named beside
 *    it. Every find RE-LINKS LIVE, without a reload: its clips and sampler
 *    layers play it at once, and its row leaves the list. Not an undo step.
 *    A file referenced by its path cannot be looked for (it has no recorded
 *    contents to compare), and the text says so.
 * 3. HEADLESS-SAFE. Nothing here opens by itself: the main window exec()s it
 *    only outside a test run. The seams the testkit drives are the dialog's
 *    own widgets: the list it shows (describe()), the button's clicked signal
 *    (clickFindMissing()), with the folder picker answered by
 *    setScriptedFolders() -- the only thing a script cannot click.
 */
class SMissingSamplesDialog : public QDialog {
    Q_OBJECT

public:
    SMissingSamplesDialog( SProject *project, QWidget *parent = nullptr );

    /// The rows as shown, and the status line:
    /// `rows=N|findable=M|list=<label>;<label>...|status=<text>`. Each label
    /// is the row's visible text, `"<name>" -- <where> (<kind>)`.
    QString describe() const;
    /// The Details text (it carries the hashes and the reasons).
    QString detailsText() const;
    int rowCount() const;

    /// Answer the folder picker with `folders` (absolute) instead of opening
    /// it. An empty list is a cancelled picker.
    void setScriptedFolders( const QStringList &folders );
    /// Tick (or clear) "Add found files to the vault" and name its folder.
    void setAddToVault( bool on, const QString &folder );
    /// Click Find missing... as a user would; false when it is disabled.
    bool clickFindMissing();

private slots:
    void onFindMissing_();

private:
    void refresh_();
    QStringList pickFolders_();

    QPointer<SProject> project_;
    QLabel         *summary_     = nullptr;
    QTreeWidget    *list_        = nullptr;
    QPlainTextEdit *details_     = nullptr;
    QPushButton    *find_        = nullptr;
    QCheckBox      *addToVault_  = nullptr;
    QLineEdit      *vaultFolder_ = nullptr;
    QLabel         *status_      = nullptr;
    int             findable_    = 0;    // rows Find missing can look for
    bool            scripted_    = false;
    QStringList     scriptedFolders_;
};

#endif // _SMISSINGSAMPLESDIALOG_H
