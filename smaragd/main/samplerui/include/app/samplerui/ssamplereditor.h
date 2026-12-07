#ifndef SSAMPLEREDITOR_H
#define SSAMPLEREDITOR_H

// ssamplereditor.h — NassauDigital's editor window (proposal 56 §4.11, Q7;
// nassau-digital DESIGN §7, §9.3; QBX-279). The contract is
// samplerui/CONTRACT.md.
//
// ONE WINDOW PER INSTANCE, NOT A DOCK. Opened from the FX strip's edit action
// through pluginui's app-editor registry (spluginappeditors.h), which this
// module registers into from a static initializer. Like the native plugin
// window it is keyed by SLOT in a module-level registry and holds the TRACK
// and the SLOT, never a cached path: every submit derives trackPath (qualified
// by the root that holds the track) and slotIndex afresh, because both are
// positions that move under a window that outlives the strip. The slot's
// `editorOpen` flag says whether it is open, so a project saved with it open
// opens with it open.
//
// FOUR VIEWS AT FIXED SIZES (DESIGN §7): Key (a keyboard with the zones drawn
// on it), Pad (a 4×4 grid and a six-bank switcher), Map (key × velocity, every
// zone a rectangle, velocity gaps marked) and Zone (the selected zones' knob
// rows). Key, Pad and Map DISPLAY AND SELECT ONLY (the author, 2026-11-03);
// edits go through the Zone view's knobs, the XML pane and drag and drop. A
// view switch submits `set-sampler-view`, so it is undoable and saved with
// the instance.
//
// HAND SELECTION (A12; the author's answers of 2026-11-03): while the window
// is open it holds its OWN sink of the track's device MIDI input port (a
// second private ring on SMidiInputHub's fan-out; the engine's live source and
// the shell's key taps keep theirs). A key held selects the zones covering it,
// several held together select all of theirs; the selection stays after the
// keys are released until another key is held. It sets the selection DIRECTLY
// (SSamplerProgram::setSelection), like a device note's pad selection: not an
// undo step, not saved.
//
// THE XML COMMAND PANE (A5, DESIGN §9.3): one verb element, completed from the
// verbs' declared attributes (SAction::knownAttributes()); `trackPath` and
// `slotIndex` are implied; Apply submits ONE action, so one undo step.
//
// DRAG AND DROP of `application/x-smaragd-resource` (`file:` and `asset:`) onto
// a key, a pad or a zone; see dropResource().
//
// ADDING AND DELETING ZONES (proposal 57 Z1, QBX-331): the top bar's New zone
// and Delete zone buttons and the window's Delete/Backspace action. A new
// zone's keys come from ONE function, newZoneRange(); each edit is ONE submit
// (a composite), so one undo step. The XML pane keeps Delete and Backspace
// while it has the focus (it accepts their ShortcutOverride).
//
// THE RIGHT-CLICK ZONE MENU (proposal 57 Z2, QBX-338) on the Key, Map and Zone
// views (not Pad): ONE builder, buildZoneMenu(), shown with popup(). Its New
// zone item asks newZoneRange( the clicked key ), so its label and its result
// cannot disagree; a right-click on a zone that is not selected selects it
// first (select-zones, as a click). This, the top bar and the zone edge drag
// below are the only places Key and Map write (samplerui CONTRACT invariant 7).
//
// THE ZONE EDGE DRAG (QBX-379, absorbing QBX-280; samplerui CONTRACT item 20):
// the Key view's zone edges and root marker and the Map view's key and
// velocity edges drag; each drag is ONE set-zone on release, previewed
// locally, Escape cancels. See ssampleredges.h for the rules.
//
// Every seam below exists so a headless case can drive the REAL widget and
// read back what it shows (the arranger-menu precedent): nothing here is ever
// asserted through geometry or a grab.

#include <QEvent>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QWidget>

#include <cstdint>

#include "app/objects/sampler/ssamplerprogram.h"
#include "app/objects/track/spluginslot.h"
#include "app/objects/track/strack.h"
#include "tw/devices/midi_in_fanout.h"

class QAction;
class QButtonGroup;
class QDragEnterEvent;
class QDragMoveEvent;
class QDropEvent;
class QLabel;
class QMenu;
class QMimeData;
class QPlainTextEdit;
class QPushButton;
class QStackedWidget;
class QTimer;
class SAction;
class SPluginSlot;
class SProject;
class STrack;
class SSamplerKeyView;
class SSamplerMapView;
class SSamplerPadView;
class SSamplerViewBase;
class SSamplerZoneView;
class SSamplerXmlPane;

class SSamplerEditor : public QWidget {
    Q_OBJECT

public:
    using View = SSamplerProgram::View;

    // Open (or raise) the editor of `slot`. `parentForPosition`'s window()
    // owns it (the main window: a strip is deleted on every track switch).
    // Null when the slot does not host NassauDigital.
    static SSamplerEditor *openFor( STrack *track, SPluginSlot *slot,
                                    QWidget *parentForPosition, bool showWindow );
    static SSamplerEditor *editorFor( SPluginSlot *slot );
    static bool isOpenFor( SPluginSlot *slot );
    static void closeFor( SPluginSlot *slot );

    ~SSamplerEditor() override;

    // --- what the window is looking at -------------------------------------
    SPluginSlot     *slot() const { return slot_.data(); }
    STrack          *track() const { return currentTrack(); }
    // The track that holds the slot now (QBX-225); see the .cpp.
    STrack          *currentTrack() const;
    // The instance's program object, or null when it has none yet.
    SSamplerProgram *program() const;
    // The view shown: the program's, else the per-user default for a new
    // instance (ssamplerwiring::newInstanceView).
    View             view() const;
    // Derived at every call, never cached (see the header comment).
    QString currentTrackPath() const;
    int     currentSlotIndex() const;

    // Submit `xml` (one verb element) with the address implied, as the XML
    // pane and every gesture of this window do. `gesture` stamps the action
    // (a knob drag). True when the action was applied; false and `why` when it
    // could not be built or was refused.
    bool submitVerbXml( const QString &xml, quint64 gesture, QString *why );

    // --- adding and deleting zones (proposal 57 Z1, QBX-331) ----------------
    // A new zone's keys, THE ONE RANGE RULE every entry point uses
    // (samplerui CONTRACT invariant 16), in order:
    //   1. the keys HELD on the tap: lowest..highest           rule "held"
    //   2. else the LAST CHORD (chord_, kept after release)    rule "chord"
    //   3. else `clickedKey` (a right-click, Z2; -1 = none)     rule "click"
    //   4. else the program's LAST KEY PLAYED                  rule "last"
    //   5. else refused: `why` says what to do.
    struct ZoneRange {
        int     lo = -1;
        int     hi = -1;
        QString rule;
        QString why;
        bool ok() const { return lo >= 0; }
    };
    ZoneRange newZoneRange( int clickedKey ) const;
    // The zones Delete removes: every selected zone that exists, in selection
    // order. Empty, with `why`, when there is none.
    QVector<std::uint32_t> zonesToDelete( QString *why ) const;
    // The two edits, as the buttons and the key run them: ONE submit each.
    // False and `why` on a refusal.
    bool newZone( int clickedKey, QString *why );
    bool deleteZones( QString *why );

    // --- the right-click zone menu (proposal 57 Z2, QBX-338) ---------------
    // THE RIGHT-CLICK, as the Key, Map and Zone views run it from their
    // contextMenuEvent with what their own hit test found: `key` the clicked
    // key (-1: none, the Zone view or outside the Map grid), `vel` the
    // clicked velocity (Map only), `pointed` the zones under the click (what a
    // left click there would select). Selects `pointed` first when one of
    // them is not selected (select-zones mode="replace", its own undo step);
    // then buildZoneMenu() and popup() at `globalPos`.
    void openZoneMenu( View view, int key, int vel, const QVector<std::uint32_t> &pointed,
                       const QPoint &globalPos );
    // THE ONE BUILDER: the menu's two items, wired to newZone( key ) and
    // deleteZones(), labelled and greyed from the functions they call.
    QMenu *buildZoneMenu( View view, int key, int vel );

    // --- THE SEAMS (samplerui/CONTRACT.md; the testkit's sampler-editor and
    // assert-sampler-editor verbs) ------------------------------------------
    // One line, `|`-separated fields, APPENDED to and never inserted into:
    //   open=1|view=<v>|page=<v>|pageSize=<W>x<H>|pageFixed=<0|1>|
    //   sizes=key:<W>x<H>,pad:…,map:…,zone:…|fixedAll=<0|1>|program=<0|1>|
    //   bank=<b>|pad=<p>|padKeys=<16 keys or ->|selected=<ids ;>|
    //   held=<keys ;>|tap=<0|1>|zones=<id:kLo-kHi/vLo-vHi;…>|
    //   gaps=<id:lo-hi,…;…>|zoneShown=<id|->|knobs=<id=value,…>|
    //   completions=<a,b,…>|xml=<pane text>|xmlStatus=<text>|undoIndex=<n>|
    //   title=<window title>|status=<text>|windowType=<tool|window>|
    //   newZone=<lo-hi:held|chord|click|last | refused:reason>|
    //   deleteZones=<ids ; | refused:reason>|
    //   buttons=zone-new:<0|1>:<tooltip>;zone-delete:<0|1>:<tooltip>|
    //   deleteKey=<0|1>|
    //   menu=<item:0|1:label;…, empty while no zone menu is open> (Z2)|
    //   drumKit=<0|1 enabled>:<tooltip> (QBX-351 stage 3)|
    //   drag=<view>:<zone>:<edge>:<from>><to>:<armed|dragging|refused>, empty
    //   with no drag in progress|cursor=<arrow|hsize|vsize|other>, the pointer
    //   shape of the view shown (QBX-379)|
    //   soundDrag=<key|pad>:<fromKey>><toKey>:<armed|dragging|refused>, the
    //   sound drag in progress on the view shown, empty with none; toKey -1
    //   with no target under the pointer (QBX-393)
    QString describe() const;

    // Click a view button: "key" | "pad" | "map" | "zone".
    bool clickView( const QString &view );
    // Click a bank button (0..5) / a pad cell (0..15) of the Pad view.
    bool clickBank( int bank );
    bool clickPad( int pad );
    // A REAL mouse press on the Key view at `key`, on the Map view at
    // (`key`, `vel`): both select (select-zones) and nothing else.
    bool clickKey( int key );
    bool clickMap( int key, int vel );
    // A knob of the Zone view, by id ("zone.cutoff", "layer1.level"):
    // press, move to `value` (in the parameter's units), release — the
    // QAbstractSlider's own press/release (setSliderDown), so the gesture
    // token is minted and dropped by the production slots.
    bool knobPress( const QString &id );
    bool knobSet( const QString &id, double value );
    bool knobRelease( const QString &id );
    // The XML pane: put `text` in the editor with the cursor at `cursor`
    // (-1 = the end) and run the completion the typing runs; accept one of the
    // offered completions; press Apply.
    bool xmlType( const QString &text, int cursor );
    bool xmlAcceptCompletion( const QString &choice );
    bool xmlApply();
    // Drop `payload` (`file:<path>` | `asset:<name>` | `media:<uri>`) on
    // `target`: "key:<k>" (Key view), "pad:<p>" (Pad view, visible bank),
    // "zone" (the zone the Zone view shows), "map:<k>:<v>" (a zone rectangle
    // of the Map view). A real DragEnter, DragMove and Drop at the target's position in the
    // view, so the view's own hit test is on the path. False when nothing
    // was submitted (refused, or not accepted).
    bool dropResource( const QString &payload, const QString &target );
    // Local files dropped from OUTSIDE the product (QMimeData::setUrls) at
    // `at`: a target dropResource() names, or "editor" (the editor's own
    // body, beside the views). The real DragEnter, DragMove and Drop. ""
    // when the drop was taken, else why not (QBX-376).
    QString dropFiles( const QStringList &paths, const QString &at );
    // The same three events for any MIME data (QBX-388: a media-browser
    // row's own drag, SMediaBrowserPanel::createDragMime). "" when taken,
    // else why not.
    QString dropMime( const QMimeData &mime, const QString &at );
    // Drain the hand-selection tap now (what the poll does). Returns how many
    // messages it took.
    int  pollTap();
    // Click the top bar's New zone / Delete zone button (QPushButton::click,
    // which does nothing on a greyed button). True when the click submitted.
    bool clickZoneNew();
    bool clickZoneDelete();
    // Press `key` ("Delete" | "Backspace" | "Escape", QBX-379) with the focus on `focus` ("view":
    // the view shown | "xml": the XML pane's text). AS QT DOES: a
    // ShortcutOverride to the focus widget first (it travels up to the
    // window); only when nobody accepted it does a matching enabled window
    // QAction fire, else the key press goes to the focus widget. False for an
    // unknown key or focus.
    bool pressKey( const QString &key, const QString &focus );
    // A RIGHT-CLICK on the view shown (proposal 57 Z2): a real
    // QContextMenuEvent at `key` (Key view), (`key`, `vel`) (Map view), the
    // view's corner (Zone view) or pad `pad`'s cell (Pad view), so the view's
    // own hit test and handler run; only popup() is skipped. True when a zone
    // menu opened (false: a view not shown, the Pad view, a bad target).
    bool rightClick( const QString &view, int key, int vel, int pad );
    // THE ZONE EDGE DRAG (QBX-379; samplerui CONTRACT item 20), REAL mouse
    // events on the view SHOWN, so its own hit test and handlers run:
    //   dragPress    a left press at the point ssampleredges::grabPoint names
    //                for `edge` ("low" | "high" | "root" | "vlo" | "vhi") of
    //                `zone` on `view` ("key" | "map"); the button stays down.
    //                True when the press armed a drag (on WHICH zone and edge
    //                the view's hit test decides: describe()'s drag=);
    //   dragMove     a move, the button held, to where the armed edge reads
    //                `to` (the press point plus (to - from) steps), or by
    //                (`dx`, `dy`) pixels from the press point;
    //   dragRelease  the left release at the last point;
    //   hover        a move with no button at `edge` of `zone` (zone != 0) or
    //                over `key` (and `vel`, Map); describe()'s cursor= reads
    //                the shape it left.
    // Each is false on a view not shown, and the moves and the release with
    // no drag in progress.
    bool dragPress( const QString &view, std::uint32_t zone, const QString &edge );
    bool dragMove( int to );
    bool dragMoveBy( int dx, int dy );
    bool dragRelease();
    bool hover( const QString &view, std::uint32_t zone, const QString &edge, int key, int vel );
    // THE SOUND DRAG (QBX-393; objects/sampler CONTRACT 48), REAL mouse
    // events on the view SHOWN, so its own hit test and handlers run:
    //   soundPress    a left press, the button kept down, on `at` of `view`:
    //                 the centre of key `at` on the Key view's keyboard, or
    //                 of pad cell `at` (0..15, the bank shown) on the Pad
    //                 view. True when it armed a sound drag (a key or pad a
    //                 zone covers): describe()'s soundDrag=;
    //   soundMove     a move, the button held, to the centre of key / pad
    //                 cell `at` of the view the drag is on;
    //   soundMoveBy   a move by (`dx`, `dy`) pixels from the press point;
    //   soundRelease  the left release at the last point.
    // False on a view not shown, and the moves and the release with no sound
    // drag in progress.
    bool soundPress( const QString &view, int at );
    bool soundMove( int at );
    bool soundMoveBy( int dx, int dy );
    bool soundRelease();
    // Trigger the open zone menu's item whose label starts with `item`. A
    // GREYED item is refused here, as a menu refuses it (QAction::trigger
    // would not). True when an item was triggered; the menu then closes.
    bool triggerMenuItem( const QString &item );
    // Click the top bar's "Build drum kit from folder…" button (QBX-351
    // stage 3; objects/sampler CONTRACT invariant 40): the real
    // QPushButton::click, so the folder chooser and the replace question run
    // as for a user (their answers queued by `drum-kit-queue`). True when a
    // kit was built.
    bool clickDrumKit();
    // What that button runs: choose a folder, then sdrumkitui::buildOnInstance
    // on THIS instance (asks before replacing a program that plays a zone,
    // ONE submit, shows the report). The outcome is the status line.
    bool buildDrumKitFromFolder();
    // The flow after the chooser: sdrumkitui::buildOnInstance on THIS
    // instance for `path` (a folder or a zip); the outcome is the status line.
    bool buildDrumKitFrom( const QString &path );

    // A ZIP DROPPED ANYWHERE IN THE EDITOR (QBX-376, objects/sampler
    // CONTRACT 43): does the drag carry a zip (sarchivedrop::zipsOf)? And the
    // drop: false when it carries none (the caller's own rule applies);
    // otherwise true, the drop accepted and a drum kit built from the zip
    // through buildDrumKitFrom(), the key it landed on ignored -- or, with
    // more than one zip, refused (not accepted) with the reason. `built` and
    // `why` say the outcome.
    static bool carriesZip( const QMimeData *mime );
    // A FOLDER DROPPED ON THE EDITOR (QBX-388, objects/sampler CONTRACT 47;
    // samplerui item 21): does the drag carry a folder (sarchivedrop::
    // foldersOf: an OS drop's local folder, a media-browser folder row --
    // local or the VAULT's)? A folder or a zip is a KIT drop (carriesKit).
    static bool carriesFolder( const QMimeData *mime );
    static bool carriesKit( const QMimeData *mime );
    // THE KIT DROP: false when the drag carries neither a folder nor a zip
    // (the caller's own rule applies); otherwise true, and either a drum kit
    // built from the ONE folder or the ONE zip through buildDrumKitFrom(),
    // the key it landed on ignored, or the drop REFUSED (not accepted) with
    // the reason: several folders, a folder with files or a zip, several
    // zips, a zip with audio files. `built` and `why` say the outcome.
    bool kitDrop( QDropEvent *e, bool *built, QString *why );

    // AUDIO FILES DROPPED FROM OUTSIDE (QBX-378, objects/sampler CONTRACT 44;
    // samplerui item 19): the local audio files (smedia::kAudio) an OS drop
    // carries, in its order; never a resource drag's. A view takes the drag
    // when it carries one and no zip (a zip is the body's, CONTRACT 43).
    static QStringList outsideAudioOf( const QMimeData *mime );
    static bool        carriesOutsideAudio( const QMimeData *mime );
    // The drop on a target the view resolved: exactly ONE audio file, else
    // refused with the reason; then the drop rule (dropOn) with the file
    // COPIED into the project (plan 38's copy rules) once the target is
    // known to take it.
    bool outsideAudioDrop( const QMimeData *mime, int key, std::uint32_t zoneId, QString *why );
    // THE NEW-ZONE RANGE OF A DROP on a key no zone covers (QBX-378): the run
    // of FREE keys around `key` inside its octave (C..B, key/12), stopping
    // before any key a zone covers; rootKey is `key`.
    ZoneRange dropZoneRange( int key ) const;

    // --- for the views --------------------------------------------------------
    QSet<int>     heldKeys() const { return held_; }
    QVector<std::uint32_t> selectedZones() const;
    QString       statusText() const;
    void          setStatus( const QString &text );
    // The drop rule (dropResource), as the views call it with a resolved
    // target: `key` >= 0 for a key or a pad's key, else `zoneId` != 0.
    // A `file:` source -- an OS drop's (QBX-378) or a media-browser row's
    // (QBX-380) -- comes into the project (smediadrop::bringIntoProject:
    // copied, or in place when inside the project folder) after the target
    // is resolved, so a refused drop copies nothing.
    bool          dropOn( const QString &payload, int key, std::uint32_t zoneId,
                          QString *why );

    // The window's views' fixed sizes (DESIGN §7: "fixed-size views").
    static QSize keyViewSize();
    static QSize padViewSize();
    static QSize mapViewSize();
    static QSize zoneViewSize();

    static QString viewName( View v );

protected:
    void closeEvent( QCloseEvent *e ) override;
    void dragEnterEvent( QDragEnterEvent *e ) override;
    void dragMoveEvent( QDragMoveEvent *e ) override;
    void dropEvent( QDropEvent *e ) override;

private slots:
    void refresh();
    void syncTap();

private:
    SSamplerEditor( STrack *track, SPluginSlot *slot, QWidget *parent );
    void bindProgram_();
    void showView_( View v );
    void releaseTap_();
    void applyHandSelection_();
    QWidget *pageFor_( View v ) const;
    QWidget *knobById_( const QString &id ) const;
    void updateZoneButtons_();
    void updateZoneMenu_();
    void runZoneEdit_( bool create );
    bool dropTarget_( const QString &target, SSamplerViewBase **view, QPoint *pos ) const;
    SSamplerViewBase *shownView_() const;
    bool sendMouse_( SSamplerViewBase *view, QEvent::Type type, const QPoint &pos,
                     Qt::MouseButtons buttons );

    QPointer<STrack>          track_;
    QPointer<SPluginSlot>     slot_;
    QPointer<SSamplerProgram> boundProgram_;
    QPointer<SProject>        project_;

    QButtonGroup     *viewButtons_ = nullptr;
    QPushButton      *viewButton_[4] = {};
    QStackedWidget   *stack_ = nullptr;
    SSamplerKeyView  *keyView_ = nullptr;
    SSamplerPadView  *padView_ = nullptr;
    SSamplerMapView  *mapView_ = nullptr;
    SSamplerZoneView *zoneView_ = nullptr;
    SSamplerXmlPane  *xmlPane_ = nullptr;
    QLabel           *status_ = nullptr;
    QPushButton      *zoneNew_ = nullptr;
    QPushButton      *zoneDelete_ = nullptr;
    QPushButton      *drumKit_ = nullptr;      // "Build drum kit from folder…"
    bool              lastDrumKitOk_ = false;
    QString           lastBodyDropWhy_;   // the body's last kit drop (dropFiles)
    QAction          *deleteKey_ = nullptr;
    bool              lastZoneEditOk_ = false;   // what the last button/key edit did
    // THE ZONE MENU (Z2): built by buildZoneMenu, open from the build until
    // it is hidden or an item is triggered; its clicked key is kept, so a tap
    // poll while it is open re-labels it from the same newZoneRange( key ).
    QMenu            *zoneMenu_ = nullptr;
    QAction          *menuNew_ = nullptr;
    QAction          *menuDelete_ = nullptr;
    // Plan 59 V4 (QBX-361): "Add to vault..." -- the files the selected
    // zones' layers play (shell CONTRACT inv. 87).
    QAction          *menuVault_ = nullptr;
    // The selected zones' layers that play a file here by path (each file
    // once), and those files' names; what menuVault_ adds.
    QList<int> vaultLayers_( QStringList *names ) const;
    void       addZonesToVault_();
    int               menuKey_ = -1;
    bool              menuOpen_ = false;
    bool              suppressPopup_ = false;   // the rightClick seam: no popup()

    // THE TAP (hand selection): this window's own sink, held while it is open.
    audio::MidiInFanout       *fanout_ = nullptr;
    audio::MidiInFanout::Sink *sink_   = nullptr;
    QString                    tapPort_;
    int                        tapChannel_ = -1;
    QTimer                    *tapTimer_ = nullptr;
    bool                       closed_ = false;
    QSet<int>                  held_;
    QVector<int>               chord_;   // keys held since the last all-up, in order
};

#endif
