#ifndef SPROJECTSETTINGSDIALOG_H
#define SPROJECTSETTINGSDIALOG_H

#include <QDialog>
#include <QPointer>
#include <QString>
#include <QVariant>

class QCheckBox;
class QComboBox;
class QDialogButtonBox;
class QDoubleSpinBox;
class QStackedWidget;
class QTreeWidget;
class QWidget;
class SAction;
class SProject;

// FILE -> PROJECT SETTINGS... (QBX-326): the per-SONG twin of SOptionsDialog.
//
// SOptionsDialog edits the per-USER SSettings; this edits the OPEN PROJECT's
// own SProjectProps, which travel with the song. The author's rule
// (2026-11-28/29): a per-song value gets its control here and never on an
// Options page or a clip panel, and a value that already has a toolbar or
// transport control KEEPS it -- both surfaces read the one stored property,
// so neither holds a copy that could drift.
//
// Built like SOptionsDialog: a category tree on the left and one page per
// category on the right, mapped by top-level index and nothing else, with
// OK / Cancel / Apply. Pages, in this order:
//   0 Playback   auto-fade (autoFadeMs), device at project rate
//                (deviceAtProjectRate)
//   1 Recording  record mode (recordMode)
//   2 Timeline   snap to grid (snapToGrid), grid visible (gridVisible),
//                ruler mode (rulerMode)
//
// WRITES ARE UNDOABLE, ONE STEP PER APPLY: Apply submits ONE SCompositeAction
// of undoable set-property children, so a single Ctrl+Z restores every value
// that Apply changed. Only the fields the user CHANGED since the dialog loaded
// (or since the last Apply) are written -- an untouched control writes
// nothing, so opening the dialog and pressing OK cannot overwrite a value the
// toolbar set, nor write a key (recordMode, autoFadeMs, deviceAtProjectRate are
// deliberately not in SProjectProps::defaults()) into a project that never had
// it. An Apply that changed nothing submits nothing and adds no undo step.
//
// The dialog LOADS THE CURRENT VALUE when it is built and again after each
// Apply; it never caches a value across openings.
class SProjectSettingsDialog : public QDialog
{
    Q_OBJECT
public:
    SProjectSettingsDialog( SProject *project, QWidget *parent = nullptr,
                            int initialPage = 0 );
    ~SProjectSettingsDialog() override;

    // The house describe seam (QBX-326): every control's value in the
    // property's own spelling, then the page showing. Fields, APPENDED and
    // never inserted:
    //   autoFadeMs=<n.n>|deviceAtProjectRate=<true|false>|recordMode=<..>
    //   |recordModeShown=<label>|snapToGrid=<true|false>
    //   |gridVisible=<true|false>|rulerMode=<bars|time>|page=<name>
    //   |pages=<name;name;..>|dirty=<field;field;..>
    // `dirty` lists the fields that differ from what was loaded, i.e. what
    // the next Apply would write. Never parsed by production code.
    QString describe() const;

    // TEST SEAM, used only by `set-project-settings`. Sets one control as the
    // user would: `field` is a describe field name and `value` its spelling.
    // Returns an empty string on success, otherwise why it was refused (a
    // value the control does not offer, an out-of-range number), so a case
    // cannot drive the dialog into a state the mouse cannot reach.
    QString setControl( const QString &field, const QString &value );

    // TEST SEAM: click one of the dialog's own buttons ("apply", "ok",
    // "cancel") through the real QDialogButtonBox, so the button wiring is
    // what is exercised. Returns false for any other name.
    bool clickButton( const QString &which );

public slots:
    // Write the changed fields as ONE undoable composite, then reload.
    void apply();

protected:
    void accept() override;

private:
    struct Values {
        double  autoFadeMs = 0.0;
        bool    deviceAtProjectRate = true;
        QString recordMode;
        bool    snapToGrid = true;
        bool    gridVisible = true;
        QString rulerMode;
    };

    QWidget *buildPlaybackPage();
    QWidget *buildRecordingPage();
    QWidget *buildTimelinePage();
    void load();
    Values controls() const;
    QStringList dirtyFields() const;
    QList<SAction *> changedActions() const;

    QPointer<SProject> project_;
    Values loaded_;   // what the controls showed right after the last load

    QTreeWidget      *tree_  = nullptr;
    QStackedWidget   *stack_ = nullptr;
    QDialogButtonBox *buttons_ = nullptr;

    QDoubleSpinBox *autoFadeMs_ = nullptr;
    QCheckBox      *deviceAtProjectRate_ = nullptr;
    QComboBox      *recordMode_ = nullptr;
    QCheckBox      *snapToGrid_ = nullptr;
    QCheckBox      *gridVisible_ = nullptr;
    QComboBox      *rulerMode_ = nullptr;
};

#endif // SPROJECTSETTINGSDIALOG_H
