#ifndef _SEVENTEDITORDOCK_H_
#define _SEVENTEDITORDOCK_H_

#include <QList>
#include <QString>
#include <QWidget>

class QAction;
class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class QKeyEvent;
class QResizeEvent;
class QScrollBar;
class QShowEvent;
class QVBoxLayout;

class SEventEditorView;
class SEventTimeAxis;
class SEventTimeRuler;
class SPianoRollView;

/**
 * SEventEditorDock - the event editor's widget (proposal 37 6.2). The fifth
 * QDockWidget, bottom, tabified with the Log; the dock itself is created in
 * SMainWindow's constructor, like every other one (shell/CONTRACT invariant 4:
 * restoreWindowLayout() can only restore docks that already exist).
 *
 * It is a SELECTION FOLLOWER, the exact SClipPropertiesPanel shape (timeline
 * invariants 8 and 9):
 *   - refresh() re-reads SApplication::getCurrentSelectionPaths() and
 *     re-resolves path -> link -> event clip from scratch; nothing here ever
 *     holds an SLink*;
 *   - it hangs off SProject::arrangementChanged, which every committed action
 *     ends in - INCLUDING the editor's own edits, so refresh() has to survive
 *     being called by its own commit (updating_ + blocked signals + no
 *     setFocus from the refresh path).
 *
 * It owns the toolbar, the ruler and the shared time axis; the VIEW comes from
 * the kind registry and knows nothing about any of them. That is what makes a
 * tracker grid or a score view a pure addition later.
 */
class SEventEditorDock : public QWidget
{
    Q_OBJECT
public:
    explicit SEventEditorDock( QWidget *parent = nullptr );
    ~SEventEditorDock() override;

    /** The shared axis. The shell links it to the arranger's zoom/scroll. */
    SEventTimeAxis *timeAxis() const { return axis_; }

    /** The current view, or null before a kind is chosen. */
    SEventEditorView *view() const { return view_; }
    /** The current view iff it is the piano roll (what `drag-note` drives). */
    SPianoRollView *pianoRoll() const;

    /** Switch editor kind. A no-op for an unknown key. */
    void setKind( const QString &kind );
    /// QBX-434: the dock is closing or hidden - the view lets go of every
    /// auditioned key (SMainWindow calls it from the dock's visibility).
    void releaseAudition( const char *why );
    QString kind() const { return kind_; }

    /** The clip the editor is bound to; empty when it shows nothing. */
    const QList<int> &clipPath() const { return clipPath_; }
    /** ...and the ROOT that path is inside (empty = the master). QBX-244. */
    const QString &clipRoot() const { return clipRoot_; }

    /**
     * The test face (`assert-event-editor`). Delegates to the view, so the
     * string is the view's describe() verbatim; with no view at all it reports
     * the empty form, which is what an audio-clip selection produces.
     * The LAST field is `|clip=<spec>`, the bound clip's ROOT-QUALIFIED
     * address (`Drums:0,0`, a bare `0,0` in the master, empty when unbound) --
     * appended, never inserted, so every older `contains=` still matches.
     */
    QString describe() const;

    /**
     * Bind to an explicit clip instead of the selection: the double-click's
     * route (SMainWindow::showEventEditor) and the testkit's
     * (`assert-event-editor clip=`). An empty spec means "follow the
     * selection", i.e. refresh().
     *
     * ROOT-QUALIFIED (QBX-244): `Drums:0,0` is the clip at {0,0} in the
     * arrangement Drums, a bare `0,0` the master's -- parsed with
     * strackpath::parseQualified, never stringToPath. It took a bare index
     * path until then, so an event clip inside an arrangement could not be
     * opened in the editor at all.
     */
    void bindClip( const QString &clipSpec );

    /**
     * TEST ENTRY POINT for the horizontal scroll bar (QBX-216): drives the
     * REAL QScrollBar's setValue() to "start", "end" or a pixel value, so
     * its valueChanged connection is what moves the axis. False when no clip
     * is bound (the bar is hidden then) or `to` does not parse.
     */
    bool tkScrollTime( const QString &to );

    /**
     * TEST ENTRY POINT for the CC control (QBX-342): picks `controller` in the
     * REAL CC combo and clicks the REAL "Lane" button, which is how a user
     * shows a controller lane - so a case can reach only the controllers the
     * combo offers. A lane already shown is left alone (the button TOGGLES).
     * False when no piano roll is bound or the combo does not offer
     * `controller`.
     */
    bool tkShowCcLane( int controller );

public slots:
    /** Re-resolve the selection and rebind. Cheap and idempotent. */
    void refresh();

protected:
    /**
     * ACTIVELY re-query the selection whenever this dock actually becomes
     * visible - toggled open from the View menu, raised from a tab group, or
     * shown for the first time - rather than relying only on the reactive
     * arrangementChanged -> refresh() connection SMainWindow wires. That
     * connection is set up once, by SMainWindow::attachEventEditor(); a dock
     * that is merely SHOWN again had no reason to have missed any selection
     * change in between, but this is the defensive half of that argument
     * (SMainWindow::showEventEditor() is the ACTIVE half every production
     * "open" gesture goes through).
     */
    void showEvent( QShowEvent *event ) override;
    void resizeEvent( QResizeEvent *event ) override;

    /**
     * Delete and Backspace belong to the editor while the focus is anywhere
     * inside it (QBX-221): event() accepts their ShortcutOverride so the
     * arranger's window-wide "Remove sample" cannot take them, and
     * keyPressEvent() hands one that a toolbar child did not use to the view.
     */
    bool event( QEvent *ev ) override;
    void keyPressEvent( QKeyEvent *ev ) override;

private slots:
    void onGridChanged( int index );
    void onKindChanged( int index );
    void onLinkToggled( bool on );
    void onQuantizeClicked();
    void onCcLaneClicked();

private:
    void buildUi();
    /**
     * The first EVENT clip in the ACTIVE ROOT's selection, as a root plus an
     * index path inside it; an empty path when there is none.
     */
    void resolveSelectedEventClip( QString &rootOut, QList<int> &pathOut ) const;
    void applyGridToChildren();

    // --- the horizontal scroll bar (QBX-216) --------------------------------
    /** Re-derive the bar's range and value from the axis and the clip. */
    void syncHScroll();
    int  timeViewportWidth() const;
    /** describe()'s scroll fields, appended after the view's own. */
    QString describeHScroll() const;
    QScrollBar *hScroll_ = nullptr;

    SEventTimeAxis  *axis_   = nullptr;
    SEventTimeRuler *ruler_  = nullptr;
    SEventEditorView *view_  = nullptr;
    QVBoxLayout     *viewSlot_ = nullptr;
    QLabel          *placeholder_ = nullptr;

    QComboBox   *gridCombo_  = nullptr;
    QComboBox   *kindCombo_  = nullptr;
    QComboBox   *ccCombo_    = nullptr;
    QPushButton *ccButton_   = nullptr;
    QPushButton *quantize_   = nullptr;
    // "Q" = quantize, scoped to this dock (WidgetWithChildrenShortcut) so it
    // cannot shadow the virtual keyboard's own Q = note-12 binding when THAT
    // dock has focus (svirtualkeyboarddock.cpp) — see buildUi().
    QAction     *actQuantize_ = nullptr;
    QCheckBox   *linkCheck_  = nullptr;

    QString    kind_;
    QString    clipRoot_;   // empty == the master (rootNamed's reading)
    QList<int> clipPath_;
    // Re-entrancy: refresh() runs off arrangementChanged, which the dock's own
    // committed edits emit (timeline invariant 9).
    bool       updating_ = false;
    // keyPressEvent()'s guard while it hands Delete/Backspace to the view.
    bool       forwardingKey_ = false;
};

#endif // _SEVENTEDITORDOCK_H_
