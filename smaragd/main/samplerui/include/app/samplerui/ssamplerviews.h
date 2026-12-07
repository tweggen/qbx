#ifndef SSAMPLERVIEWS_H
#define SSAMPLERVIEWS_H

// ssamplerviews.h — the editor's four views (proposal 56 §4.11; nassau-digital
// DESIGN §7; QBX-279). Each is a FIXED-SIZE widget (setFixedSize in its
// constructor, the size SSamplerEditor::*ViewSize() names) painting from
// ssamplerzones over the instance's program, in the application palette (the
// app theme sets it). Key, Pad and Map display and select; the Zone view's
// knobs are the editing surface (the author, 2026-11-03) -- except the zone
// edges, which the Key and Map views drag (the author, 2026-12-06; below).
//
// Every view takes a drop of `application/x-smaragd-resource` and resolves the
// position to a key, a pad's key or a zone with ITS OWN hit test, then hands it
// to SSamplerEditor::dropOn().
//
// A RIGHT-CLICK on the Key, Map or Zone view opens the editor's zone menu
// (proposal 57 Z2, QBX-338): the view resolves the click with its own hit
// test (menuTargetAt) and hands it to SSamplerEditor::openZoneMenu(). The Pad
// view has none (the author, 2026-11-30).
//
// THE ZONE EDGE DRAG (QBX-379, absorbing QBX-280; samplerui CONTRACT item 20):
// a left press on a zone's edge -- the Key view's low and high edges and root
// marker, the Map view's key and velocity edges (ssampleredges) -- starts a
// drag instead of a selection. The drag previews LOCALLY and submits ONE
// set-zone on release, so one undo step; Escape cancels it. A press on an
// edge that never moves Qt's start-drag distance is a CLICK, and selects what
// a plain click at the press point selects.

#include <QPoint>
#include <QString>
#include <QVector>
#include <QWidget>

#include <cstdint>

#include "app/objects/sampler/ssamplerprogram.h"
#include "app/samplerui/ssampleredges.h"

class QButtonGroup;
class QDial;
class QLabel;
class QPushButton;
class SSamplerEditor;

// What every view shares: the editor, the drop handling, the last drop's
// outcome (for the seam).
class SSamplerViewBase : public QWidget {
    Q_OBJECT
public:
    explicit SSamplerViewBase( SSamplerEditor *editor, QWidget *parent = nullptr );
    virtual void refreshFromModel() { update(); }

    bool    lastDropSubmitted() const { return lastDropOk_; }
    QString lastDropWhy() const { return lastDropWhy_; }

    // --- THE ZONE EDGE DRAG (QBX-379; samplerui CONTRACT item 20) ----------
    // A drag from its press to its release (or Escape). `started` once the
    // pointer has moved Qt's start-drag distance from the press: before that
    // the press is a click. `to` is the local preview; nothing is submitted
    // until the release. `why` is the refusal the release would give.
    struct EdgeDrag {
        bool                 active  = false;
        bool                 started = false;
        std::uint32_t        zone    = 0;
        ssampleredges::Edge  edge    = ssampleredges::Edge::None;
        int                  from    = 0;
        int                  to      = 0;
        QPoint               press;
        QPoint               last;
        QString              why;
    };
    const EdgeDrag &edgeDrag() const { return drag_; }
    // The surface this view's edges are dragged on (Key, Map); false: none
    // (Pad, Zone).
    virtual bool edgeSurface( ssampleredges::Surface * ) const { return false; }
    // "<zone>:<edge>:<from>><to>:<armed|dragging|refused>", "" with no drag.
    QString describeDrag() const;
    // The pointer shape this view shows: arrow | hsize | vsize | other.
    QString cursorName() const;
    // `z` as the drag in progress previews it (unchanged for any other zone).
    ssamplerzones::ZoneInfo previewOf( const ssamplerzones::ZoneInfo &z ) const;

    // --- THE SOUND DRAG (QBX-393; objects/sampler CONTRACT 48) -------------
    // A press on a key (Key view) or a pad (Pad view) that a zone covers ARMS
    // a drag of that SOUND; nothing is submitted. Once the pointer has moved
    // Qt's start-drag distance it has STARTED, and the key under it is the
    // target; released there, ONE `exchange-zone-keys fromKey toKey`, so one
    // undo step (ssamplerexchange::plan decides exchange, move or refusal --
    // the same function the drag previews, so the two never disagree).
    // Released before it started, the press was a CLICK and does what a plain
    // click does (Key: select-zones; Pad: set-sampler-view). Escape cancels.
    // It is a gesture INSIDE the view, never a QDrag: it carries no MIME data
    // and so can never be read as a file drop, and a file drop never reaches
    // it.
    struct SoundDrag {
        bool    active  = false;
        bool    started = false;
        int     fromKey = -1;
        int     toKey   = -1;   // -1: no target under the pointer
        QPoint  press;
        QPoint  last;
        QString why;            // the refusal a release would give
    };
    const SoundDrag &soundDrag() const { return sound_; }
    // "<view>:<from>><to>:<armed|dragging|refused>", "" with no sound drag.
    QString describeSoundDrag() const;

protected:
    void mouseMoveEvent( QMouseEvent *e ) override;
    void mouseReleaseEvent( QMouseEvent *e ) override;
    void keyPressEvent( QKeyEvent *e ) override;
    bool event( QEvent *e ) override;
    // A press at `pos` on an edge: start a drag (true). False: no edge there.
    bool beginEdgeDrag( const QPoint &pos );
    // What a plain left click at `pos` does (Key, Map: select-zones; Pad:
    // set-sampler-view).
    virtual void clickAt( const QPoint & ) {}
    // A press at `pos` on a sound (a key a zone covers): arm a sound drag
    // (true). False: no sound there (the caller clicks at once, as before).
    bool beginSoundDrag( const QPoint &pos );
    // The key a sound drag at `pos` is over (Key: the key; Pad: the pad's
    // key), -1 for none; `why` is set when the target exists but takes no
    // sound (a pad with no key). Default: this view has no sound drag.
    virtual int soundKeyAt( const QPoint &, QString * ) const { return -1; }
    virtual QString soundViewName() const { return QString(); }
    void dragEnterEvent( QDragEnterEvent *e ) override;
    void dragMoveEvent( QDragMoveEvent *e ) override;
    void dropEvent( QDropEvent *e ) override;
    void contextMenuEvent( QContextMenuEvent *e ) override;
    // Resolve a drop position: a key (>= 0) or a zone id; false = nothing there.
    virtual bool dropTargetAt( const QPoint &pos, int *key, std::uint32_t *zone ) const = 0;
    // Resolve a right-click: the view, the clicked key (-1: none) and
    // velocity (-1: none), and the zones under it (what a left click there
    // selects). False: this view has no zone menu (the default: Pad).
    virtual bool menuTargetAt( const QPoint &, SSamplerProgram::View *, int *, int *,
                               QVector<std::uint32_t> * ) const
    { return false; }

    SSamplerEditor *editor_;
    bool            lastDropOk_ = false;
    QString         lastDropWhy_;

private:
    void cancelEdgeDrag_();
    void cancelSoundDrag_();
    void moveSoundDrag_( const QPoint &pos );
    void releaseSoundDrag_( const QPoint &pos );
    void hoverCursor_( const QPoint &pos );
    void showDragWhy_( const QString &why );
    EdgeDrag  drag_;
    SoundDrag sound_;
    QString  shownWhy_;   // the refusal this drag put on the status line
};

// KEY: the keyboard, 128 keys, the zones drawn as bars above it (selected
// ones in the highlight colour), the held keys marked. A click selects the
// zones covering the key (select-zones); a press on a bar's edge or its root
// marker drags it (QBX-379); a press elsewhere on a key a zone covers drags
// the SOUND onto another key (QBX-393).
class SSamplerKeyView : public SSamplerViewBase {
    Q_OBJECT
public:
    explicit SSamplerKeyView( SSamplerEditor *editor, QWidget *parent = nullptr );
    static constexpr int kKeyWidth   = 7;
    static constexpr int kZoneTop    = 18;   // under the octave labels
    static constexpr int kZoneRow    = 9;
    static constexpr int kZoneRows   = 6;
    static constexpr int kKeysTop    = 76;
    // The centre of `key` on the keyboard, in this widget's coordinates.
    static QPoint keyCentre( int key );
    static int    keyAt( const QPoint &pos );
    bool edgeSurface( ssampleredges::Surface *s ) const override;

protected:
    void paintEvent( QPaintEvent *e ) override;
    void mousePressEvent( QMouseEvent *e ) override;
    void clickAt( const QPoint &pos ) override;
    int  soundKeyAt( const QPoint &pos, QString *why ) const override;
    QString soundViewName() const override { return QStringLiteral( "key" ); }
    bool dropTargetAt( const QPoint &pos, int *key, std::uint32_t *zone ) const override;
    bool menuTargetAt( const QPoint &pos, SSamplerProgram::View *view, int *key, int *vel,
                       QVector<std::uint32_t> *pointed ) const override;
};

// PAD: a 4×4 grid (pad 1 bottom left, as on an MPC) and the bank switcher
// A..F. A pad cell shows its name, its key and how many zones cover the key;
// a pad with no key is drawn empty and takes no click. A click selects the pad
// (set-sampler-view padBank pad); a bank button switches bank. A press on a
// pad whose key a zone covers drags the SOUND onto another pad (QBX-393).
class SSamplerPadView : public SSamplerViewBase {
    Q_OBJECT
public:
    explicit SSamplerPadView( SSamplerEditor *editor, QWidget *parent = nullptr );
    static constexpr int kCell   = 88;
    static constexpr int kGap    = 8;
    static constexpr int kGridTop = 48;
    static QRect cellRect( int pad );
    static int   padAt( const QPoint &pos );
    bool clickBank( int bank );
    void refreshFromModel() override;

protected:
    void paintEvent( QPaintEvent *e ) override;
    void mousePressEvent( QMouseEvent *e ) override;
    void clickAt( const QPoint &pos ) override;
    int  soundKeyAt( const QPoint &pos, QString *why ) const override;
    QString soundViewName() const override { return QStringLiteral( "pad" ); }
    bool dropTargetAt( const QPoint &pos, int *key, std::uint32_t *zone ) const override;

private:
    QButtonGroup *banks_ = nullptr;
    QPushButton  *bankButton_[6] = {};
};

// MAP: key (x) × velocity (y, 127 at the top), every zone a rectangle, the
// selected ones in the highlight colour, each VELOCITY GAP (ssamplerzones)
// hatched across its zone's keys. A press selects the zones whose rectangle
// holds the point (none: an empty selection); a press on a rectangle's key or
// velocity edge drags it (QBX-280, QBX-379).
class SSamplerMapView : public SSamplerViewBase {
    Q_OBJECT
public:
    explicit SSamplerMapView( SSamplerEditor *editor, QWidget *parent = nullptr );
    static constexpr int kLeft   = 32;
    static constexpr int kTop    = 8;
    static constexpr int kKeyW   = 6;
    static constexpr int kVelH   = 3;
    static QPoint pointFor( int key, int vel );
    static bool   cellAt( const QPoint &pos, int *key, int *vel );
    bool edgeSurface( ssampleredges::Surface *s ) const override;

protected:
    void paintEvent( QPaintEvent *e ) override;
    void mousePressEvent( QMouseEvent *e ) override;
    void clickAt( const QPoint &pos ) override;
    bool dropTargetAt( const QPoint &pos, int *key, std::uint32_t *zone ) const override;
    bool menuTargetAt( const QPoint &pos, SSamplerProgram::View *view, int *key, int *vel,
                       QVector<std::uint32_t> *pointed ) const override;
};

// ZONE: the knob rows of the zone the selection names first — Amp, Drive,
// Filter, Envelope, and Layers (level, tune, pan of layers 1..4), plus the
// zone's Choke group beside Amp (QBX-352: 0..127, 0 shown as "Off"; a note in
// group g fades the voices sounding in group g, DESIGN §2/§4.5). A knob spans
// the parameter's range in the core's table; turning it submits set-zone for
// EVERY selected zone (DESIGN §2.1's "the selected zones" scope) or set-layer
// for that layer, absolute. One drag is one undo step: the knob mints a
// gesture token on press and stamps every action until release (QBX-206), and
// the set verbs merge on it.
class SSamplerZoneView : public SSamplerViewBase {
    Q_OBJECT
public:
    explicit SSamplerZoneView( SSamplerEditor *editor, QWidget *parent = nullptr );
    void refreshFromModel() override;

    struct Knob {
        QString       id;        // "zone.cutoff", "layer2.level"
        bool          layer = false;
        int           layerIndex = 0;   // 0..3 for a layer knob
        QString       attr;
        double        lo = 0.0, hi = 1.0;
        bool          integer = false;
        bool          logScale = false;
        QString       zeroText;  // shown for 0 when set ("Off" for zone.choke)
        QDial        *dial  = nullptr;
        QLabel       *value = nullptr;
        quint64       gesture = 0;
    };
    const QVector<Knob> &knobs() const { return knobs_; }
    QDial *dialFor( const QString &id ) const;
    // Set `id` to `value` (parameter units) through the dial.
    bool setKnob( const QString &id, double value );
    std::uint32_t shownZone() const { return shownZone_; }
    QString describeKnobs() const;

protected:
    bool dropTargetAt( const QPoint &pos, int *key, std::uint32_t *zone ) const override;
    bool menuTargetAt( const QPoint &pos, SSamplerProgram::View *view, int *key, int *vel,
                       QVector<std::uint32_t> *pointed ) const override;

private:
    void onDial_( int index );
    int    ticksFor_( const Knob &k, double v ) const;
    double valueFor_( const Knob &k, int ticks ) const;

    QVector<Knob>  knobs_;
    QLabel        *header_ = nullptr;
    std::uint32_t  shownZone_ = 0;
    bool           applying_ = false;
};

#endif
