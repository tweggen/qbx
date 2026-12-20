#include "app/pluginui/splugineffectstrip.h"
#include "app/pluginui/spluginappeditors.h"
#include "app/pluginui/spluginedittoggle.h"
#include "app/model/suifonts.h"
#include "app/objects/track/spluginchain.h"
#include "app/objects/track/spluginslot.h"
#include "app/objects/track/strack.h"
#include "app/pluginui/spluginbrowserdialog.h"
#include "app/pluginui/spluginparamereditor.h"
#include "app/pluginui/spluginnativeeditor.h"
#include "app/shell/sapplication.h"
#include "app/model/sproject.h"
#include "app/model/splacements.h"
#include "app/model/sobjectpath.h"
#include "app/objects/mixer/sstdmixer.h"
#include "app/model/slink.h"
#include "app/objects/track/sinsertpluginaction.h"
#include "app/objects/track/sremovepluginaction.h"
#include "app/objects/track/sreorderpluginaction.h"
#include "app/objects/track/ssetpluginbypassaction.h"
#include "app/objects/mixer/smovepluginactions.h"
#include "tw/core/twlog.h"
#include <QApplication>
#include <QCoreApplication>
#include <QDrag>
#include <QPointer>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QCheckBox>
#include <QDialog>
#include <QEvent>
#include <QPushButton>
#include <QLabel>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QMenu>
#include <QMimeData>
#include <QContextMenuEvent>
#include <QCursor>
#include <QMouseEvent>
#include <QTimer>

namespace {

const char *stateName( audio::twPluginSlotState s )
{
    switch( s ) {
        case audio::twPluginSlotState::Active:      return "Active";
        case audio::twPluginSlotState::Missing:     return "Missing";
        case audio::twPluginSlotState::Unsupported: return "Unsupported";
    }
    return "Active";
}

const char *modeName( audio::twPluginSlotMode m )
{
    switch( m ) {
        case audio::twPluginSlotMode::Transparent: return "Transparent";
        case audio::twPluginSlotMode::Direct:      return "Direct";
        case audio::twPluginSlotMode::DualMono:    return "DualMono";
        case audio::twPluginSlotMode::MonoFold:    return "MonoFold";
        // The generator rows (proposal 37 P3b, design 4.3).
        case audio::twPluginSlotMode::DirectGen:   return "DirectGen";
        case audio::twPluginSlotMode::MonoSpread:  return "MonoSpread";
        case audio::twPluginSlotMode::GenFold:     return "GenFold";
        case audio::twPluginSlotMode::WideGen:     return "WideGen";
    }
    return "Transparent";
}

// The label a row shows. ALWAYS the descriptor the PROJECT FILE carried
// (getDescriptor()), never the resolved one: for a Missing plugin the resolved
// descriptor is the placeholder's, and the whole point of the greyed row is to
// tell the user WHICH plugin is missing (CONTRACT invariant 4).
QString storedName( SPluginSlot *slot )
{
    QString name = QString::fromStdString( slot->getDescriptor().name );
    if( name.isEmpty() ) name = slot->getSName();
    if( name.isEmpty() ) name = QString::fromStdString( slot->getDescriptor().uid );
    return name;
}

QString reasonTooltip( SPluginSlot *slot )
{
    const audio::twPluginDescriptor &d = slot->getDescriptor();
    const QString ident = QStringLiteral( "%1 / %2" )
                              .arg( QString::fromStdString( d.format ),
                                    QString::fromStdString( d.uid ) );
    switch( slot->getSlotState() ) {
        case audio::twPluginSlotState::Missing:
            return SPluginEffectStrip::tr(
                       "Plugin not installed: %1\n"
                       "Vendor: %2\nStored module path: %3\n"
                       "The slot is transparent and its saved settings are kept "
                       "unchanged. Install the plugin, rescan, then press Reload." )
                .arg( ident, QString::fromStdString( d.vendor ),
                      QString::fromStdString( d.path ) );
        case audio::twPluginSlotState::Unsupported:
            return SPluginEffectStrip::tr(
                       "Unsupported channel layout: %1 declares %2 in / %3 out, "
                       "which has no defined mapping onto this track's buses.\n"
                       "The slot is transparent and its saved settings are kept "
                       "unchanged." )
                .arg( ident )
                .arg( d.io.audioInputs )
                .arg( d.io.audioOutputs );
        case audio::twPluginSlotState::Active:
            break;
    }
    return SPluginEffectStrip::tr( "%1\nVendor: %2\nChannel mapping: %3" )
        .arg( ident, QString::fromStdString( d.vendor ),
              QString::fromLatin1( modeName( slot->getSlotMode() ) ) );
}

// The generic parameter editor's window registry (fixed 2026-08-23, mirroring
// SPluginNativeEditor::registry() in spluginnativeeditor.cpp). MODULE-LEVEL,
// deliberately NOT the `editors_` member SPluginEffectStrip used to own: a
// QDialog parented under a strip is a Qt CHILD of it, so
// STrackDetailPanel::rebuildUI()'s `delete pluginStrip_` on every track
// selection change destroyed this editor exactly as it destroyed the native
// one (see main/pluginui/CONTRACT.md, "The native editor window is never
// parented to the FX strip") — the old `editors_` comment claimed a rebuild
// would not orphan it, which was true only of SPluginEffectStrip::rebuildUI()
// (the strip's OWN internal row rebuild, e.g. on reorder-plugin) and silent
// about the STrackDetailPanel one, which is the one that matters.
QHash<SPluginSlot *, QPointer<QDialog> > &genericEditorRegistry()
{
    static QHash<SPluginSlot *, QPointer<QDialog> > r;
    return r;
}

// Is `a` strictly smaller than `b`? THE REQUIREMENT, not a point size: see
// suifonts::denseFont() for why an absolute number cannot be asserted off one
// platform. A QFont carries either a point size or a pixel size and reads -1
// for the other, so the comparison is only meaningful between two fonts that
// state the same one -- which they do here, because denseFont() derives
// whichever treeFont() carries.
bool sIsSmallerFont( const QFont &a, const QFont &b )
{
    if( a.pointSizeF() > 0 && b.pointSizeF() > 0 )
        return a.pointSizeF() < b.pointSizeF();
    if( a.pixelSize() > 0 && b.pixelSize() > 0 )
        return a.pixelSize() < b.pixelSize();
    return false;
}

// Which line of `box` holds `w`: its own index when the widget is a direct
// item, the index of the sub-layout that holds it otherwise, or -1.
int sLineOf( QBoxLayout *box, QWidget *w )
{
    if( !box || !w ) return -1;
    for( int i = 0; i < box->count(); ++i ) {
        QLayoutItem *it = box->itemAt( i );
        if( !it ) continue;
        if( it->widget() == w ) return i;
        if( QLayout *sub = it->layout() ) {
            for( int j = 0; j < sub->count(); ++j )
                if( QLayoutItem *s = sub->itemAt( j ) )
                    if( s->widget() == w ) return i;
        }
    }
    return -1;
}

// Does `below` sit on a LATER line of a VERTICAL row layout than `above`?
// Read from the layout rather than from geometry on purpose: a widget built
// off screen is never mapped, so its children's rectangles are whatever the
// last layout pass left -- a geometry answer can be true of a layout that
// never ran, and this one cannot.
bool sIsOnALaterLine( QBoxLayout *box, QWidget *above, QWidget *below )
{
    if( !box || box->direction() != QBoxLayout::TopToBottom ) return false;
    const int a = sLineOf( box, above );
    const int b = sLineOf( box, below );
    return a >= 0 && b > a;
}

}  // namespace

SPluginEffectStrip::SPluginEffectStrip(STrack *track, QWidget *parent)
    : QWidget(parent), track_(track)
{
    pluginChain_ = track ? track->getPluginChain() : nullptr;

    // The Edit toggle's activation history and gesture snapshots (QBX-208),
    // installed once for the app by whichever strip comes first.
    spluginedittoggle::ensureInstalled();

    setAcceptDrops(true);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    // THE TREE FONT (QBX-115, reversing QBX-102 here): the insert/instrument
    // list reads at the size the media browser and the Extern file list use,
    // in BOTH mounts - the Track Detail dock and the mixer strip. Set
    // EXPLICITLY rather than inherited from the strip, because the dock mount
    // has no such parent.
    setFont(suifonts::treeFont());

    // NO EXPLICIT MINIMUM HEIGHT, deliberately, and no scroll area of its own.
    //
    // This used to be `setMinimumHeight(100)` around a QScrollArea with
    // `setMinimumHeight(80)`, and both were wrong in the same way. Qt's
    // qSmartMinSize() REPLACES a widget's layout-derived minimum with an
    // explicit minimumSize() rather than taking the larger of the two, so a
    // 100 px floor over a row list + an "+ Add Effect" button row (~114 px at
    // the smallest) told the parent the whole strip fitted in 100 px — and the
    // button row was then laid out ON TOP of the list. Reporting what the rows
    // actually need is what lets STrackDetailPanel's scroll area do its job.
    //
    // The inner scroll area went with it: the panel above now scrolls as ONE
    // surface, and a scroll area nested inside a scroll area gives a short dock
    // two scrollbars and an FX list stuck at its own 80 px minimum while the
    // outer viewport has room to spare.
    QVBoxLayout *mainLayout = new QVBoxLayout(this);
    mainLayout->setContentsMargins(0, 0, 0, 0);

    pluginsLayout_ = new QVBoxLayout();
    pluginsLayout_->setContentsMargins(4, 4, 4, 4);
    pluginsLayout_->setSpacing(4);
    mainLayout->addLayout(pluginsLayout_, 1);  // Stretch factor 1

    // The Add buttons: LEFT-ALIGNED, "+ Add Effect" FIRST (QBX-469).
    //
    // They used to sit at the RIGHT end of the row, behind a leading stretch,
    // with "+ Add Instrument" before "+ Add Effect". A plugin row's layout
    // minimum (name, Bypass, Edit, Remove: ~380 px) is the strip's minimum
    // width, so in a Track Detail dock narrower than that the panel's scroll
    // area scrolls horizontally -- and a right-aligned button lives at the
    // far end of a strip wider than the dock, outside the viewport until the
    // user scrolls sideways, which nothing on screen invites. Starting at
    // the left edge, under the row names, the button is in view at any dock
    // width it fits in at all; Effect goes first because it is offered on
    // EVERY track (Add Instrument hides once there is one, and on the
    // master), so it is the one that must never be the button pushed out.
    QHBoxLayout *addLayout = new QHBoxLayout();
    addEffectBtn_ = new QPushButton("+ Add Effect", this);
    addEffectBtn_->setObjectName(QStringLiteral("addEffectBtn"));
    addEffectBtn_->setMaximumWidth(200);
    addLayout->addWidget(addEffectBtn_);
    addInstrumentBtn_ = new QPushButton("+ Add Instrument", this);
    addInstrumentBtn_->setObjectName(QStringLiteral("addInstrumentBtn"));
    addInstrumentBtn_->setMaximumWidth(200);
    addInstrumentBtn_->setToolTip(
        tr("Insert an instrument in slot 0. A track has at most one, and it is "
           "what sounds the track's MIDI clips."));
    addLayout->addWidget(addInstrumentBtn_);
    addLayout->addStretch();
    mainLayout->addLayout(addLayout);

    connect(addEffectBtn_, &QPushButton::clicked, this,
            &SPluginEffectStrip::onAddPluginClicked);
    connect(addInstrumentBtn_, &QPushButton::clicked, this,
            &SPluginEffectStrip::onAddInstrumentClicked);

    // Connect chain signals if it exists
    if (pluginChain_) {
        connect(pluginChain_, &SPluginChain::slotInserted, this, &SPluginEffectStrip::onPluginSlotInserted);
        connect(pluginChain_, &SPluginChain::slotRemoved, this, &SPluginEffectStrip::onPluginSlotRemoved);
        // Reordering used to leave the strip showing the OLD order until
        // something else rebuilt it — the signal existed and nobody listened.
        connect(pluginChain_, &SPluginChain::slotsReordered, this,
                &SPluginEffectStrip::onPluginSlotsReordered);
    }

    // Initial build
    rebuildUI();
}

SPluginEffectStrip::~SPluginEffectStrip() = default;

// The strip's track, as an index-path from the root mixer ("2", "0,1", ...).
//
// This used to scan mixer->getTrackAt(i) over the mixer's DIRECT children only,
// so for a track NESTED inside a folder it found nothing and returned an empty
// string. Every caller here early-returns on empty — add, remove, bypass, edit
// and reorder alike — so the whole FX strip silently did nothing on a grouped
// track: the buttons were enabled, the clicks were accepted, and no action was
// ever submitted. Same defect family as the clip and fader verbs.
QString SPluginEffectStrip::trackPathString() const
{
    SProject *project = SApplication::app().getCurrentProject();
    if (!project) return QString();

    // QUALIFIED by whichever root holds the track (QBX-231). This used to be
    // pathOf( rootContainer() ), the MASTER only: a track in an arrangement
    // -- an asset opened in its own arranger -- resolved to "" there, and
    // every caller below returns early on "", so Add Effect, Remove, Bypass
    // and Edit all did nothing in that arranger's mixer, without a word.
    const QString spec = splacements::specOf(project, track_);
    if (spec.isEmpty() && track_)
        TW_LOGW("pluginui",
                "insert strip: track '%s' is reachable from no root of the "
                "project -- its insert gestures have nothing to address",
                track_->getSName().toUtf8().constData());
    return spec;
}

// PROPOSAL 48 D5a -- see the header.
void SPluginEffectStrip::setCompact( bool compact )
{
    if( compact_ == compact ) return;
    compact_ = compact;
    if( addInstrumentBtn_ ) {
        addInstrumentBtn_->setText( compact_ ? QStringLiteral( "+I" )
                                             : QStringLiteral( "+ Add Instrument" ) );
        addInstrumentBtn_->setToolTip( tr( "Add an instrument" ) );
    }
    if( addEffectBtn_ ) {
        addEffectBtn_->setText( compact_ ? QStringLiteral( "+FX" )
                                         : QStringLiteral( "+ Add Effect" ) );
        addEffectBtn_->setToolTip( tr( "Add an effect" ) );
    }
    rebuildUI();
}

void SPluginEffectStrip::rebuildUI()
{
    // Clear existing widgets
    while (QLayoutItem *item = pluginsLayout_->takeAt(0)) {
        if (QWidget *widget = item->widget()) {
            widget->deleteLater();
        }
        delete item;
    }
    pluginWidgets_.clear();

    // Rebuild from plugin chain
    if (!pluginChain_) {
        return;
    }

    for (int i = 0; i < pluginChain_->getSlotCount(); ++i) {
        SPluginSlot *slot = pluginChain_->getSlotAt(i);
        if (!slot) continue;

        const audio::twPluginSlotState state = slot->getSlotState();
        const bool active = ( state == audio::twPluginSlotState::Active );

        // THE INSTRUMENT ROW COMES FIRST, and looks it (proposal 37 6.1). It is
        // first because it IS slot 0 - the position is the role (design D3) -
        // so this is a derived appearance, never a second ordering.
        const bool isInstrumentRow = slot->isInstrument();

        // Create a container widget for drag support.
        //
        // NO ROW SETS A BACKGROUND, and the instrument row is no exception.
        // It used to carry a pale "background: #efecf8", which is a
        // light-theme guess baked into a widget the theme cannot reach
        // (main/theme/CONTRACT.md names this file as one of the four sites
        // that carry their own setStyleSheet). Under the shipped DARK theme
        // the palette ink is #E6E0DD, so a near-white fill left the plugin
        // name and every control on the row light-grey-on-white and barely
        // readable. Both branches now set only a border and let the palette
        // paint the fill, so a row is readable under whatever theme is
        // active. The instrument is still distinguished FOUR other ways: the
        // accent border colour, the eighth-note prefix on its name, its extra
        // tooltip line, and kind=instrument in describeSlot().
        //
        // The selector is scoped to THIS widget's objectName (an ID selector),
        // never a bare "QWidget { ... }" type selector: Qt Style Sheets match a
        // type selector against every descendant that IS-A that type, so a
        // bare "QWidget { ... }" here would paint every child too - the bypass
        // checkbox, the Edit/Remove buttons, even the name label - because a
        // QPushButton/QCheckBox/QLabel all derive from QWidget.
        QWidget *container = new QWidget();
        container->setObjectName(QStringLiteral("pluginSlotRow"));
        container->setStyleSheet(
            isInstrumentRow
                ? "QWidget#pluginSlotRow { border: 1px solid #6050a0; "
                  "border-radius: 2px; padding: 4px; }"
                : "QWidget#pluginSlotRow { border: 1px solid #ccc; "
                  "border-radius: 2px; padding: 4px; }");
        // EVERY ROW IS DRAGGABLE (QBX-225). The instrument row used to offer
        // no grab, because within its own chain it can only stay in slot 0;
        // since the author's answer of 2026-11-29 it may be MOVED or COPIED
        // onto a track that has no instrument, so it offers the grab too and
        // a drop inside its own chain is refused by reorder-plugin.
        container->setCursor(Qt::OpenHandCursor);
        container->setAcceptDrops(true);

        // THE ROW STACKS IN COMPACT MODE (QBX-201), and keeps its single line
        // in the Track Detail dock. `controls` is where everything but the
        // name goes in both shapes; `outer` is the row's own layout and is
        // the one `bypassBelowName` is read from.
        QBoxLayout  *outer    = nullptr;
        QHBoxLayout *controls = nullptr;
        if (compact_) {
            QVBoxLayout *stack = new QVBoxLayout(container);
            stack->setContentsMargins(0, 0, 0, 0);
            stack->setSpacing(1);
            controls = new QHBoxLayout();
            controls->setContentsMargins(0, 0, 0, 0);
            outer = stack;
        } else {
            controls = new QHBoxLayout(container);
            controls->setContentsMargins(0, 0, 0, 0);
            outer = controls;
        }
        QHBoxLayout *rowLayout = controls;

        // Plugin name — the STORED one, so a missing plugin is identifiable.
        QString labelText = storedName(slot);
        if (isInstrumentRow) {
            labelText = tr("\xE2\x99\xAA ") + labelText;   // an eighth note
        }
        if (state == audio::twPluginSlotState::Missing) {
            labelText += tr(" (missing)");
        } else if (state == audio::twPluginSlotState::Unsupported) {
            labelText += tr(" (unsupported)");
        }
        QLabel *nameLabel = new QLabel(labelText);
        if (!active) {
            // Greyed, and greyed VISIBLY: setEnabled(false) alone is easy to miss
            // against the row's own stylesheet, so the colour is explicit.
            nameLabel->setEnabled(false);
            nameLabel->setStyleSheet("QLabel { color: #888888; border: none; }");
        }
        if (compact_) {
            // ONE STEP SMALLER THAN THE ROW (QBX-201). The strip's own font is
            // the tree font (QBX-115) and the request is for the NAME to be
            // smaller than that inside a mixer column; suifonts::denseFont()
            // derives it rather than naming a size, so it is smaller on every
            // platform and not only on this box.
            nameLabel->setFont(suifonts::denseFont());
            // ...AND IT MUST BE ABLE TO SHRINK. A QLabel's minimum width is
            // its FULL TEXT -- the measurement that cost proposal 48 AC1.7
            // four times over (SMixerStrip's own name label, the QScrollArea
            // floor, the two Add buttons) -- and a plugin name is longer than
            // a 60 px column. Ignored tells qSmartMinSize() to leave the hint
            // out of the minimum, so a long name is clipped and the COLUMN
            // keeps its width; the full name is in the row's tooltip, which
            // is where SMixerStrip puts an elided track name too.
            nameLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
            outer->addWidget(nameLabel);
            outer->addLayout(controls);
        } else {
            rowLayout->addWidget(nameLabel);
        }

        // THE LATENCY BADGE (proposal 21 L5). Shown only when the plugin
        // reports one, so a chain of ordinary effects is unchanged on screen.
        // Since proposal 60 M4 the RENDER compensates it (every sum aligned, the
        // root read ahead), and since M10 the live monitoring lane does too, by
        // delaying the backing -- unless constrain is on, and the tooltip says
        // both.
        const std::uint32_t slotLatency = slot->reportedLatencyFrames();
        if (slotLatency > 0) {
            double rate = 48000.0;
            if (SProject *pr = SApplication::app().getCurrentProject())
                if (pr->getSRate() > 0) rate = pr->getSRate();
            QLabel *lat = new QLabel(
                QStringLiteral("%1 ms").arg(
                    QString::number(1000.0 * (double) slotLatency / rate, 'f', 1)));
            lat->setStyleSheet("QLabel { color: #a06000; border: none; }");
            lat->setToolTip(tr("This plugin reports %1 frames of latency. Playback "
                               "and a render compensate it. Monitored live, the "
                               "backing is delayed by it, so you hear the track "
                               "with the backing; with \"Constrain delay "
                               "compensation\" on, the backing is not delayed and "
                               "what you hear through this plugin is late by this "
                               "much.").arg(slotLatency));
            rowLayout->addWidget(lat);
        }

        QString tooltip = reasonTooltip(slot);
        if (isInstrumentRow) {
            tooltip = tr("Instrument (slot 0): it sounds this track's MIDI clips "
                         "and its children's.\n") + tooltip;
        }
        container->setToolTip(tooltip);
        nameLabel->setToolTip(tooltip);

        // Bypass checkbox. Disabled on a non-Active slot: the placeholder is
        // already transparent, so the control would promise something it cannot
        // do. The stored flag is untouched and re-serialized as it was.
        // THE CHECKMARK ALONE IN COMPACT MODE (QBX-201): the word "Bypass"
        // costs about as much width as a whole mixer column, and on the line
        // under the name there is nothing for it to disambiguate. Its own
        // tooltip says what it is, because the ROW's tooltip (the plugin's
        // identity and channel mapping) does not.
        QCheckBox *bypassCheckbox =
            new QCheckBox(compact_ ? QString() : tr("Bypass"));
        bypassCheckbox->setChecked(slot->getBypass());
        bypassCheckbox->setEnabled(active);
        bypassCheckbox->setToolTip(compact_ ? tr("Bypass this plugin") : tooltip);
        rowLayout->addWidget(bypassCheckbox);

        // Edit (parameters). Double-clicking the row does the same thing; the
        // button exists because a double-click is not discoverable.
        //
        // EVERY BUTTON ON THIS ROW TAKES `container` AS ITS PARENT IN THE
        // CONSTRUCTOR, and that is load-bearing rather than tidy (QBX-117).
        // These three are the only widgets on the row made VISIBLE before the
        // layout has them, and setVisible(true) on a PARENTLESS widget makes it
        // a TOP-LEVEL WINDOW: Qt creates a real platform window there and then,
        // and the addWidget() a line later re-parents the widget and throws
        // that window away. On Windows and X11 the debris is invisible. On
        // macOS it is not -- a plain Qt::Window gets NSWindowCollectionBehavior-
        // FullScreenPrimary and nothing else, the stray window becomes the key
        // window, and AppKit MOVES THE FULL-SCREEN SPACE ONTO IT. Selecting a
        // track that carries a plugin therefore dropped a full-screened Smaragd
        // out of its Space and exposed the desktop. Passing the parent here is
        // what keeps setVisible() a child-widget operation.
        QPushButton *editBtn = new QPushButton(tr("Edit"), container);
        editBtn->setMaximumWidth(70);
        editBtn->setVisible( !compact_ );   // D5a: double-click the row instead
        editBtn->setEnabled(active);
        rowLayout->addWidget(editBtn);

        // Reload, only where it means something.
        QPushButton *reloadBtn = nullptr;
        if (!active) {
            reloadBtn = new QPushButton(tr("Reload"), container);
            reloadBtn->setMaximumWidth(80);
            reloadBtn->setVisible( !compact_ );   // D5a: on the row's context menu
            reloadBtn->setToolTip(tooltip);
            rowLayout->addWidget(reloadBtn);
        }

        // Remove button
        QPushButton *removeBtn = new QPushButton("Remove", container);
        removeBtn->setMaximumWidth(80);
        removeBtn->setVisible( !compact_ );   // D5a: on the row's context menu
        rowLayout->addWidget(removeBtn);

        // Left-align the controls line under the name rather than letting the
        // hidden Edit/Reload/Remove buttons decide where the checkmark sits.
        if (compact_) rowLayout->addStretch();

        pluginsLayout_->addWidget(container);

        // Store widget pointers with index
        PluginWidget pw;
        pw.slotIndex = i;
        pw.slot = slot;
        pw.nameLabel = nameLabel;
        pw.bypassCheckbox = bypassCheckbox;
        pw.editBtn = editBtn;
        pw.reloadBtn = reloadBtn;
        pw.removeBtn = removeBtn;
        pw.container = container;
        pw.tooltip = tooltip;
        pw.rowLayout = outer;
        pluginWidgets_.push_back(pw);

        // Connect signals
        int slotIndex = i;
        connect(bypassCheckbox, &QCheckBox::toggled, this,
                [this, slotIndex](bool checked) { onPluginBypassToggled(slotIndex, checked); });
        connect(removeBtn, &QPushButton::clicked, this,
                [this, slotIndex]() { onRemovePluginClicked(slotIndex); });
        connect(editBtn, &QPushButton::clicked, this,
                [this, slotIndex]() { toggleParamEditor(slotIndex); });
        if (reloadBtn) {
            connect(reloadBtn, &QPushButton::clicked, this,
                    [this, slotIndex]() { onReloadPluginClicked(slotIndex); });
        }

        // Keep the checkbox honest when the flag moves in the MODEL (an undo of
        // set-plugin-bypass, a loaded project). Signals are blocked so syncing
        // the widget never submits another action.
        connect(slot, &SPluginSlot::bypassChanged, bypassCheckbox,
                [bypassCheckbox](bool b) {
                    if (bypassCheckbox->isChecked() == b) return;
                    const bool was = bypassCheckbox->blockSignals(true);
                    bypassCheckbox->setChecked(b);
                    bypassCheckbox->blockSignals(was);
                });

        // A reload can flip Missing -> Active, which changes the label, the
        // tooltip and which buttons exist. Deferred, because this fires from
        // inside the Reload button's own click handler. The CONTEXT is the
        // container, not `this`: the container dies with each rebuild, so the
        // connection dies with it — with `this` as context these would pile up
        // one per rebuild for the lifetime of the strip.
        connect(slot, &SPluginSlot::pluginReloaded, container, [this]() {
            QTimer::singleShot(0, this, [this]() { rebuildUI(); });
        });

        // A REAL latency change (proposal 60 D7): the badge, the row tooltip
        // and the chain total all read the slot's cache, which just moved. A
        // re-report of the same value never emits this. Deferred and
        // container-scoped for the reasons above.
        connect(slot, &SPluginSlot::latencyChanged, container, [this]() {
            QTimer::singleShot(0, this, [this]() { rebuildUI(); });
        });

        // An editor window already open on this slot must learn its NEW index:
        // reorder-plugin moves the slot without touching the dialog, and a stale
        // index would send the next parameter edit to a different plugin.
        if (QDialog *dlg = genericEditorRegistry().value(slot).data()) {
            if (SPluginParamEditor *ed =
                    dlg->findChild<SPluginParamEditor *>(QStringLiteral("paramEditor"))) {
                ed->setSlotIndex(i);
            }
        }

        // Double-click anywhere on the row opens the editor.
        container->installEventFilter(this);
        nameLabel->installEventFilter(this);
    }

    // THE CHAIN TOTAL (proposal 21 L5), below the rows and only when there is
    // one to report. Series inserts, so the delay is a plain sum.
    {
        const std::uint32_t total = chainLatencyFrames();
        if (total > 0) {
            QLabel *foot = new QLabel(tr("Chain latency: %1").arg(chainLatencyText()));
            foot->setObjectName(QStringLiteral("chainLatency"));
            foot->setStyleSheet("QLabel { color: #a06000; border: none; }");
            foot->setToolTip(tr("Reported by the plugins. Playback and a render "
                                "compensate it. Monitoring live through this chain "
                                "delays the backing by it, unless \"Constrain "
                                "delay compensation\" is on, when what you hear "
                                "through the chain is late by it instead."));
            pluginsLayout_->addWidget(foot);
        }
    }

    pluginsLayout_->addStretch();

    // Hidden once the track has one: a second instrument is refused, and an
    // affordance that only ever fails is worse than none.
    if (addInstrumentBtn_) addInstrumentBtn_->setVisible(addInstrumentEnabled());
}

bool SPluginEffectStrip::addInstrumentEnabled() const
{
    // NOT ON A SYSTEM LANE (QBX-468): insert-plugin refuses an instrument on
    // the master (proposal 45 AC5.3 / D6), and refusesSystemLaneVerbs() is
    // the one test that refusal makes -- asked, never a lane list of our own
    // (timeline CONTRACT inv. 70).
    if (track_ && splacements::refusesSystemLaneVerbs(track_)) return false;
    if (!pluginChain_ || pluginChain_->getSlotCount() <= 0) return true;
    SPluginSlot *first = pluginChain_->getSlotAt(0);
    return !(first && first->isInstrument());
}

QString SPluginEffectStrip::describeSlot(int slotIndex) const
{
    if (slotIndex < 0 || slotIndex >= (int) pluginWidgets_.size()) {
        return QString();
    }
    const PluginWidget &pw = pluginWidgets_[slotIndex];
    if (!pw.slot) return QString();
    // trackPath is here because it is the strip's single point of failure and
    // was invisible from outside: EVERY button handler resolves the track
    // through trackPathString() and early-returns when it comes back empty, so
    // a wrong answer disables the whole strip silently rather than misbehaving
    // visibly. It read empty for any track nested in a folder. Asserting the
    // resolved path is what makes that regression catchable.
    return QStringLiteral(
               // `kind` sits between mode and bypass DELIBERATELY: the M5
               // cases assert `name=...|state=...` and
               // `nameEnabled=...|...|reload=...` as contiguous spans, and a
               // field inserted inside either of those would break assertions
               // that are about something else entirely.
               "name=%1|state=%2|mode=%3|kind=%11|bypass=%4|nameEnabled=%5"
               "|bypassEnabled=%6|editEnabled=%7|reload=%8|trackPath=%9|tooltip=%10")
        .arg(pw.nameLabel->text(),
             QString::fromLatin1(stateName(pw.slot->getSlotState())),
             QString::fromLatin1(modeName(pw.slot->getSlotMode())))
        .arg(pw.slot->getBypass() ? 1 : 0)
        .arg(pw.nameLabel->isEnabled() ? 1 : 0)
        .arg(pw.bypassCheckbox->isEnabled() ? 1 : 0)
        .arg(pw.editBtn->isEnabled() ? 1 : 0)
        .arg(pw.reloadBtn ? 1 : 0)
        .arg(trackPathString())
        .arg(pw.tooltip)
        // DERIVED from the descriptor, like everything else about the role.
        .arg(pw.slot->isInstrument() ? QStringLiteral("instrument")
                                     : QStringLiteral("effect"))
        // APPENDED AT THE END on purpose (proposal 21 L5): the M5 cases assert
        // contiguous spans of the fields above, and a field inserted among them
        // would break assertions that are about something else entirely.
        + QStringLiteral("|latency=%1").arg(pw.slot->reportedLatencyFrames())
        // APPENDED AFTER latency=, for the same reason latency= was appended
        // after everything else (proposal 33 D2): the M5 cases assert
        // contiguous spans of the fields above and a field inserted among them
        // would break assertions about something else entirely. Model state,
        // like latency= and unlike every field before it - the flag lives in
        // the project and the row does not draw it.
        + QStringLiteral("|editorOpen=%1").arg(pw.slot->getEditorOpen() ? 1 : 0)
        // APPENDED AFTER editorOpen=, for the third time and the same reason
        // (QBX-201): every field above is asserted as part of a contiguous
        // span by a case that is about something else.
        + QStringLiteral("|compact=%1|nameSmaller=%2|nameFontSet=%3"
                         "|bypassBelowName=%4|bypassText=%5|menu=%6")
              .arg(compact_ ? 1 : 0)
              .arg(sIsSmallerFont(pw.nameLabel->font(), font()) ? 1 : 0)
              .arg(pw.nameLabel->testAttribute(Qt::WA_SetFont) ? 1 : 0)
              .arg(sIsOnALaterLine(pw.rowLayout, pw.nameLabel,
                                   pw.bypassCheckbox) ? 1 : 0)
              .arg(pw.bypassCheckbox->text())
              .arg(describeRowMenu(slotIndex));
}

// THE CHAIN TOTAL (proposal 21 L5). A plain sum: every insert is in series, so
// the delay a chain adds is the sum of what its plugins report. Since proposal
// 60 the frozen graph compensates it (M4-M8), and the LIVE lane does too (M10)
// by delaying the backing by the latest live path: the number is what
// monitoring through this chain costs while delay compensation is not
// constrained -- and, with constrain on, how late the monitored track is.
std::uint32_t SPluginEffectStrip::chainLatencyFrames() const
{
    std::uint32_t total = 0;
    if (!pluginChain_) return total;
    const int n = pluginChain_->getSlotCount();
    for (int i = 0; i < n; ++i)
        if (SPluginSlot *s = pluginChain_->getSlotAt(i))
            total += s->reportedLatencyFrames();
    return total;
}

QString SPluginEffectStrip::chainLatencyText() const
{
    const std::uint32_t total = chainLatencyFrames();
    double rate = 48000.0;
    if (SProject *p = SApplication::app().getCurrentProject())
        if (p->getSRate() > 0) rate = p->getSRate();
    return QStringLiteral("%1 frames (%2 ms)")
        .arg(total)
        .arg(QString::number(1000.0 * (double) total / rate, 'f', 1));
}

bool SPluginEffectStrip::eventFilter(QObject *watched, QEvent *event)
{
    // THE DRAG (QBX-225): a left press on a row, then a move past the
    // platform's drag distance, starts it; drag events arriving at a row are
    // answered here, so the row is known from the widget the event reached
    // and never from geometry.
    switch (event->type()) {
    case QEvent::MouseButtonPress:
    case QEvent::MouseMove:
    case QEvent::DragEnter:
    case QEvent::DragMove:
    case QEvent::Drop: {
        int row = -1;
        for (size_t i = 0; i < pluginWidgets_.size(); ++i)
            if (pluginWidgets_[i].container == watched ||
                pluginWidgets_[i].nameLabel == watched) { row = (int) i; break; }
        if (row < 0) break;
        if (event->type() == QEvent::MouseButtonPress) {
            auto *me = static_cast<QMouseEvent *>(event);
            if (me->button() == Qt::LeftButton) {
                pressRow_ = row;
                pressGlobal_ = me->globalPosition().toPoint();
            }
            break;   // never consumed: the double-click needs its press
        }
        if (event->type() == QEvent::MouseMove) {
            auto *me = static_cast<QMouseEvent *>(event);
            if (pressRow_ < 0 || !(me->buttons() & Qt::LeftButton)) break;
            if ((me->globalPosition().toPoint() - pressGlobal_).manhattanLength()
                < QApplication::startDragDistance()) break;
            startRowDrag_(pressRow_);
            return true;
        }
        handleInsertDrag_(event, row);
        return true;
    }
    default:
        break;
    }
    if (event->type() == QEvent::MouseButtonDblClick) {
        for (size_t i = 0; i < pluginWidgets_.size(); ++i) {
            if (pluginWidgets_[i].container == watched ||
                pluginWidgets_[i].nameLabel == watched) {
                toggleParamEditor((int) i);
                return true;
            }
        }
    }
    return QWidget::eventFilter(watched, event);
}

// --- the row's own context menu (QBX-201) ------------------------------------

int SPluginEffectStrip::rowIndexAt( const QPoint &pos ) const
{
    // childAt() answers with the DEEPEST child under the point -- the name
    // label, the checkbox, one of the buttons -- so the hit has to be walked
    // back up to the row it belongs to, exactly as dropEvent() does.
    QWidget *hit = childAt( pos );
    if( !hit ) return -1;
    for( size_t i = 0; i < pluginWidgets_.size(); ++i ) {
        QWidget *c = pluginWidgets_[ i ].container;
        if( c == hit || c->isAncestorOf( hit ) ) return (int) i;
    }
    return -1;
}

void SPluginEffectStrip::buildRowMenu_( int slotIndex, QMenu &menu ) const
{
    if( slotIndex < 0 || slotIndex >= (int) pluginWidgets_.size() ) return;
    const PluginWidget &pw = pluginWidgets_[ slotIndex ];
    if( !pw.slot ) return;

    const bool active = ( pw.slot->getSlotState() == audio::twPluginSlotState::Active );

    // ENABLEMENT IS THE ROW'S OWN, read off the widgets rather than
    // re-derived from the model: the row already decided what a Missing slot
    // may offer (CONTRACT inv. 4), and a second derivation here could come to
    // a different answer than the checkbox beside it.
    QAction *edit = menu.addAction( tr( "Edit..." ) );
    edit->setObjectName( QStringLiteral( "edit" ) );
    edit->setEnabled( pw.editBtn && pw.editBtn->isEnabled() );

    QAction *bypass = menu.addAction( tr( "Bypass" ) );
    bypass->setObjectName( QStringLiteral( "bypass" ) );
    bypass->setCheckable( true );
    bypass->setChecked( pw.slot->getBypass() );
    bypass->setEnabled( pw.bypassCheckbox && pw.bypassCheckbox->isEnabled() );

    // Only where it means something, exactly as the BUTTON is only built on a
    // non-Active row.
    if( !active ) {
        QAction *reload = menu.addAction( tr( "Reload" ) );
        reload->setObjectName( QStringLiteral( "reload" ) );
        reload->setEnabled( true );
    }

    menu.addSeparator();
    QAction *remove = menu.addAction( tr( "Remove" ) );
    remove->setObjectName( QStringLiteral( "remove" ) );
    remove->setEnabled( true );
}

QString SPluginEffectStrip::describeRowMenu( int slotIndex ) const
{
    // Parentless and never shown. A parentless widget that is SHOWN becomes a
    // top-level window for that instant (QBX-117); this one is built, read and
    // destroyed, so `strayWindows` stays at 0.
    QMenu menu;
    buildRowMenu_( slotIndex, menu );
    QStringList out;
    for( QAction *a : menu.actions() ) {
        if( a->isSeparator() ) continue;
        out << QStringLiteral( "%1=%2%3" )
                   .arg( a->objectName() )
                   .arg( a->isEnabled() ? 1 : 0 )
                   .arg( a->isChecked() ? QStringLiteral( "*" ) : QString() );
    }
    return out.join( QLatin1Char( ',' ) );
}

void SPluginEffectStrip::connectRowMenu_( int slotIndex, QMenu &menu )
{
    // The ITEM calls runRowCommand(), and that is all it calls.
    for( QAction *a : menu.actions() ) {
        if( a->isSeparator() ) continue;
        const QString cmd = a->objectName();
        connect( a, &QAction::triggered, this,
                 [this, slotIndex, cmd]{ runRowCommand( slotIndex, cmd ); } );
    }
}

bool SPluginEffectStrip::triggerRowMenuItem( int slotIndex, const QString &command )
{
    if( slotIndex < 0 || slotIndex >= (int) pluginWidgets_.size() ) return false;
    // Parentless and never shown, like describeRowMenu()'s: built, triggered
    // and destroyed.
    QMenu menu;
    buildRowMenu_( slotIndex, menu );
    connectRowMenu_( slotIndex, menu );
    for( QAction *a : menu.actions() ) {
        if( a->isSeparator() || a->objectName() != command ) continue;
        // A GREYED ITEM IS NOT CLICKABLE, but QAction::trigger() does not
        // know that -- it emits whatever its enabled state. Refusing here is
        // what makes `expect="0"` mean "the user could not have done this".
        if( !a->isEnabled() ) return false;
        a->trigger();
        return true;
    }
    return false;   // the menu does not offer it at all
}

void SPluginEffectStrip::contextMenuEvent( QContextMenuEvent *ev )
{
    const int row = rowIndexAt( ev->pos() );
    if( row < 0 ) {
        // NOT OURS, so it is not accepted: Qt then carries it on up to the
        // mount, which is what keeps the mixer strip's track menu reachable
        // from the strip's empty space and from the Add buttons.
        ev->ignore();
        return;
    }

    QMenu menu( this );
    buildRowMenu_( row, menu );
    connectRowMenu_( row, menu );
    menu.exec( ev->globalPos() );
    // ACCEPTED even when the user dismissed the menu: the gesture was handled
    // here, and letting it propagate would pop the mount's own menu straight
    // afterwards -- in the mixer that is the TRACK menu, whose first item is
    // "Remove track", over a right-click aimed at a plugin.
    ev->accept();
}

bool SPluginEffectStrip::runRowCommand( int slotIndex, const QString &command )
{
    if( slotIndex < 0 || slotIndex >= (int) pluginWidgets_.size() ) return false;
    const PluginWidget &pw = pluginWidgets_[ slotIndex ];
    if( !pw.slot ) return false;
    const bool active = ( pw.slot->getSlotState() == audio::twPluginSlotState::Active );

    if( command == QLatin1String( "edit" ) ) {
        if( !pw.editBtn || !pw.editBtn->isEnabled() ) return false;
        toggleParamEditor( slotIndex );
        return true;
    }
    if( command == QLatin1String( "bypass" ) ) {
        if( !pw.bypassCheckbox || !pw.bypassCheckbox->isEnabled() ) return false;
        // CLICK THE REAL CHECKBOX rather than submitting the action again:
        // the item then takes the control's own path through
        // onPluginBypassToggled(), so a connect() lost there fails this too,
        // and the box the user can see cannot disagree with the menu.
        pw.bypassCheckbox->click();
        return true;
    }
    if( command == QLatin1String( "reload" ) ) {
        if( active ) return false;   // nothing to re-resolve
        onReloadPluginClicked( slotIndex );
        return true;
    }
    if( command == QLatin1String( "remove" ) ) {
        // In EVERY state: remove-plugin is Missing-tolerant, and a slot one
        // cannot delete is the complaint CONTRACT inv. 8 was filed under.
        onRemovePluginClicked( slotIndex );
        return true;
    }
    TW_LOGW( "pluginui",
             "[fx strip] unknown row command '%s' (edit|bypass|reload|remove)",
             command.toUtf8().constData() );
    return false;
}

bool SPluginEffectStrip::driveRowDoubleClick( int slotIndex )
{
    if( slotIndex < 0 || slotIndex >= (int) pluginWidgets_.size() ) return false;
    QWidget *c = pluginWidgets_[ slotIndex ].container;
    if( !c ) return false;
    // A REAL event to the REAL container, so this strip's own event filter is
    // what dispatches it. Nothing is asserted around the filter: remove the
    // installEventFilter() call and this stops opening anything.
    //
    // THE WHOLE SEQUENCE Qt delivers (QBX-208): press, release, double-click,
    // release. The first press is what takes the edit toggle's gesture
    // snapshot (spluginedittoggle.h); a double-click event alone would leave
    // the toggle reading whatever the previous input found in front.
    const QPointF local( 1, 1 );
    const QPointF global = c->mapToGlobal( local );
    QMouseEvent press( QEvent::MouseButtonPress, local, global,
                       Qt::LeftButton, Qt::LeftButton, Qt::NoModifier );
    QCoreApplication::sendEvent( c, &press );
    QMouseEvent release( QEvent::MouseButtonRelease, local, global,
                         Qt::LeftButton, Qt::NoButton, Qt::NoModifier );
    QCoreApplication::sendEvent( c, &release );
    QMouseEvent ev( QEvent::MouseButtonDblClick, local, global,
                    Qt::LeftButton, Qt::LeftButton, Qt::NoModifier );
    QCoreApplication::sendEvent( c, &ev );
    QMouseEvent release2( QEvent::MouseButtonRelease, local, global,
                          Qt::LeftButton, Qt::NoButton, Qt::NoModifier );
    QCoreApplication::sendEvent( c, &release2 );
    return true;
}

bool SPluginEffectStrip::driveEditButton( int slotIndex )
{
    if( slotIndex < 0 || slotIndex >= (int) pluginWidgets_.size() ) return false;
    QPushButton *b = pluginWidgets_[ slotIndex ].editBtn;
    // A HIDDEN button cannot be clicked (the compact row hides it), nor a
    // greyed one; QAbstractButton would take the events either way.
    if( !b || b->isHidden() || !b->isEnabled() ) return false;
    const QPointF local( 1, 1 );
    const QPointF global = b->mapToGlobal( local );
    QMouseEvent press( QEvent::MouseButtonPress, local, global,
                       Qt::LeftButton, Qt::LeftButton, Qt::NoModifier );
    QCoreApplication::sendEvent( b, &press );
    QMouseEvent release( QEvent::MouseButtonRelease, local, global,
                         Qt::LeftButton, Qt::NoButton, Qt::NoModifier );
    QCoreApplication::sendEvent( b, &release );
    return true;
}

bool SPluginEffectStrip::driveRowRightPress( int slotIndex )
{
    if( slotIndex < 0 || slotIndex >= (int) pluginWidgets_.size() ) return false;
    QWidget *c = pluginWidgets_[ slotIndex ].container;
    if( !c ) return false;
    const QPointF local( 1, 1 );
    QMouseEvent press( QEvent::MouseButtonPress, local, c->mapToGlobal( local ),
                       Qt::RightButton, Qt::RightButton, Qt::NoModifier );
    QCoreApplication::sendEvent( c, &press );
    return true;
}

int SPluginEffectStrip::rowMinimumWidth( int slotIndex ) const
{
    if( slotIndex < 0 || slotIndex >= (int) pluginWidgets_.size() ) return -1;
    QWidget *c = pluginWidgets_[ slotIndex ].container;
    // minimumSizeHint() is the LAYOUT's answer and needs no mapped widget:
    // QWidget::minimumSizeHint() returns layout()->totalMinimumSize().
    return c ? c->minimumSizeHint().width() : -1;
}

SPluginParamEditor *SPluginEffectStrip::ensureParamEditor(int slotIndex,
                                                         bool showWindow)
{
    if (!pluginChain_) return nullptr;
    SPluginSlot *slot = pluginChain_->getSlotAt(slotIndex);
    if (!slot) return nullptr;

    const QString trackPath = trackPathString();
    if (trackPath.isEmpty()) {
        // Not a silent nothing (issue a, AC A3): a caller reaching this with
        // an empty path gets NO editor and no explanation, which is exactly
        // the "pressing Edit does nothing" shape the bug report described.
        // Reachable when track_ is reachable from no root of the project
        // (since QBX-231 every arrangement and asset root is searched, not
        // only the master): a track removed from the tree between the strip
        // being built and Edit being pressed.
        TW_LOGW( "pluginui",
                 "generic editor: track path for slot %d did not resolve (the "
                 "track is reachable from no root of the project) -- "
                 "Edit has nothing to open", slotIndex );
        return nullptr;
    }

    // MODULE-LEVEL registry, not the old `editors_` member -- see
    // genericEditorRegistry()'s own comment for why.
    QDialog *dlg = genericEditorRegistry().value(slot).data();
    if (!dlg) {
        // Parented to window() -- the durable top-level ancestor -- exactly
        // as SPluginNativeEditor's constructor climbs past its own
        // parentForPosition. `this` (the strip) is never the Qt parent.
        dlg = new QDialog(window());
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->setWindowTitle(storedName(slot));
        dlg->resize(420, 320);
        QVBoxLayout *lay = new QVBoxLayout(dlg);
        lay->setContentsMargins(4, 4, 4, 4);
        SPluginParamEditor *editor =
            new SPluginParamEditor(slot, trackPath, slotIndex, dlg);
        editor->setObjectName(QStringLiteral("paramEditor"));
        lay->addWidget(editor);
        genericEditorRegistry().insert(slot, dlg);

        // The slot outliving its editor is the normal case; the reverse is not.
        // remove-plugin deletes the slot, so close the window with it rather than
        // leaving a dialog holding a dangling model pointer.
        //
        // SPluginSlot::slotDestroying(), NOT QObject::destroyed() -- the
        // SAME connection SPluginNativeEditor switched to (spluginslot.h's
        // own comment on the signal), for CONSISTENCY rather than a proven
        // crash here: unlike the native editor, SPluginParamEditor holds no
        // ABI twPluginEditor to detach() and its close path was verified NOT
        // to crash under the old destroyed()-based connection (a dedicated
        // probe script found no repro). destroyed() firing only after the
        // slot's plugin is already torn down is still the wrong signal to
        // build on, though -- SPluginParamEditor reads slot->getProcessor()
        // in several of its own slots (onParamsChanged(), onMeterTick()),
        // and nothing guarantees none of those can fire in the gap.
        connect(slot, &SPluginSlot::slotDestroying, dlg, &QDialog::close);

        // The registry entry outliving the dialog is a leak, not a crash (the
        // QPointer already reads null), but it would grow for as long as the
        // app runs and plugins get inserted/removed. Erase it when the dialog
        // actually goes -- `slot` is used only as a KEY here (pointer
        // identity), never dereferenced, so it is safe to capture even if the
        // slot itself is what triggered the close via the connection above.
        connect(dlg, &QObject::destroyed, dlg, [slot]() {
            genericEditorRegistry().remove(slot);
        } );
    }

    if (showWindow) {
        dlg->show();
        dlg->raise();
        dlg->activateWindow();
    }
    return dlg->findChild<SPluginParamEditor *>(QStringLiteral("paramEditor"));
}

bool SPluginEffectStrip::isGenericEditorOpenFor(SPluginSlot *slot)
{
    return genericEditorRegistry().value(slot).data() != nullptr;
}

void SPluginEffectStrip::closeGenericEditorFor(SPluginSlot *slot)
{
    if (QDialog *dlg = genericEditorRegistry().value(slot).data()) dlg->close();
}

void SPluginEffectStrip::openParamEditor(int slotIndex)
{
    // NOTHING IS PUT ON SCREEN UNDER --test-case, and the editor is still
    // built and attached. See the header: a qxa run uses the REAL platform
    // plugin, so a shown editor would appear on the developer's desktop
    // mid-suite — the rule SPluginNativeEditor::restoreOpenEditors() already
    // follows, and what lets a case drive the real double-click and the real
    // menu item instead of asserting around them.
    const bool showWindow = !SApplication::app().isTestCaseMode();

    // THE FALLBACK CHAIN (proposal 33, decision D3). A plugin with its own GUI
    // opens that and ONLY that: the slider list is not reachable alongside it,
    // which is why every native edit has to be undoable (M5) before this branch
    // may ship. Anything that cannot embed — no editor, a plugin that refuses
    // our window, an X11 run loop we do not provide yet — falls through to the
    // generic editor, which is a complete substitute and not an error state.
    if( pluginChain_ && track_ ) {
        if( SPluginSlot *slot = pluginChain_->getSlotAt( slotIndex ) ) {
            // FIRST AN APP-SIDE EDITOR (proposal 56 §4.11, QBX-279): an
            // instrument whose model lives in the app registered its own window
            // by uid (spluginappeditors.h), and that window is its editor --
            // neither a native GUI nor the slider list is.
            if( spluginappeditors::hasEditorFor( slot ) ) {
                spluginappeditors::openFor( track_, slot, this, showWindow );
                return;
            }
            // The TRACK and the SLOT, not a path and an index: the window
            // outlives this strip and derives its own address at every commit
            // (see SPluginNativeEditor::openFor).
            if( SPluginNativeEditor::openFor( track_, slot, this, showWindow ) )
                return;
        }
    }

    ensureParamEditor(slotIndex, showWindow);
}

QWidget *SPluginEffectStrip::openEditorWindowFor( SPluginSlot *slot, bool *floating )
{
    if( floating ) *floating = false;
    if( !slot ) return nullptr;
    // openParamEditor()'s order: an app editor, then the native one, then the
    // slider list. At most one of them is open for a slot.
    if( QWidget *w = spluginappeditors::windowFor( slot ) ) return w;
    if( QWidget *w = SPluginNativeEditor::windowFor( slot ) ) {
        if( floating ) *floating = SPluginNativeEditor::isFloatingFor( slot );
        return w;
    }
    return genericEditorRegistry().value( slot ).data();
}

QString SPluginEffectStrip::editToggleDecisionFor( SPluginSlot *slot, QWidget *front )
{
    bool floating = false;
    QWidget *w = openEditorWindowFor( slot, &floating );
    const bool inFront = w && front && w->window() == front->window();
    return spluginedittoggle::decisionName(
        spluginedittoggle::decide( w != nullptr, floating, inFront ) );
}

void SPluginEffectStrip::toggleParamEditor( int slotIndex )
{
    SPluginSlot *slot = pluginChain_ ? pluginChain_->getSlotAt( slotIndex ) : nullptr;
    if( !slot ) { openParamEditor( slotIndex ); return; }

    QWidget *front = spluginedittoggle::frontAtGesture();
    const QString decision = editToggleDecisionFor( slot, front );
    TW_LOGI( "pluginui",
             "edit toggle: slot %d -> %s (in front at the press: %s; last "
             "activation %lld ms before the press, grace %lld ms)",
             slotIndex, decision.toUtf8().constData(),
             front ? front->metaObject()->className() : "none",
             (long long) spluginedittoggle::gestureActivationGapMs(),
             (long long) spluginedittoggle::kActivationGraceMs );

    if( decision == QLatin1String( "open" ) ) {
        openParamEditor( slotIndex );
    } else if( decision == QLatin1String( "close" ) ||
               decision == QLatin1String( "close-floating" ) ) {
        // Whichever kind is open; the other two are no-ops.
        spluginappeditors::closeFor( slot );
        SPluginNativeEditor::closeFor( slot );
        closeGenericEditorFor( slot );
    } else {
        spluginedittoggle::raiseWindow( openEditorWindowFor( slot ),
                                        !SApplication::app().isTestCaseMode() );
    }
}

QString SPluginEffectStrip::describeEditToggle( int slotIndex ) const
{
    SPluginSlot *slot = pluginChain_ ? pluginChain_->getSlotAt( slotIndex ) : nullptr;
    if( !slot ) return QString();
    QWidget *front = spluginedittoggle::frontWindowAt( spluginedittoggle::nowMs() );
    bool floating = false;
    QWidget *w = openEditorWindowFor( slot, &floating );
    const char *frontName = !front ? "none"
                          : ( w && w->window() == front->window() ) ? "editor" : "other";
    return QStringLiteral( "decision=%1|open=%2|floating=%3|front=%4|raises=%5" )
        .arg( editToggleDecisionFor( slot, front ) )
        .arg( w ? 1 : 0 )
        .arg( floating ? 1 : 0 )
        .arg( QLatin1String( frontName ) )
        .arg( spluginedittoggle::raiseCount() );
}

QString SPluginEffectStrip::editorKindFor( int slotIndex )
{
    if( !pluginChain_ ) return QStringLiteral( "none" );
    SPluginSlot *slot = pluginChain_->getSlotAt( slotIndex );
    if( !slot ) return QStringLiteral( "none" );
    if( trackPathString().isEmpty() ) return QStringLiteral( "none" );

    // The SAME predicates openParamEditor() branches on, called rather than
    // restated: a second copy of the rule could drift from the one that runs.
    if( track_ && spluginappeditors::hasEditorFor( slot ) )
        return QStringLiteral( "app" );
    if( track_ && SPluginNativeEditor::isAvailableFor( slot ) )
        return QStringLiteral( "native" );

    // A non-Active slot has no parameters to show either; the strip disables
    // its Edit button for exactly that reason.
    if( slot->getSlotState() != audio::twPluginSlotState::Active )
        return QStringLiteral( "none" );

    return QStringLiteral( "generic" );
}

bool SPluginEffectStrip::editorSetParam(int slotIndex, std::uint32_t paramId,
                                       double value)
{
    // showWindow = false on purpose: see the header. A qxa run on Windows uses
    // the real platform plugin, and a test must not put a window on screen.
    SPluginParamEditor *editor = ensureParamEditor(slotIndex, /*showWindow=*/false);
    return editor && editor->setParamFromUi(paramId, value);
}

bool SPluginEffectStrip::editorDoubleClickParam(int slotIndex,
                                               std::uint32_t paramId)
{
    SPluginParamEditor *editor = ensureParamEditor(slotIndex, /*showWindow=*/false);
    return editor && editor->doubleClickParam(paramId);
}

QString SPluginEffectStrip::editorValueText(int slotIndex, int row)
{
    SPluginParamEditor *editor = ensureParamEditor(slotIndex, /*showWindow=*/false);
    return editor ? editor->valueLabelText(row) : QString();
}

bool SPluginEffectStrip::ensureGenericEditorForTest(int slotIndex)
{
    return ensureParamEditor(slotIndex, /*showWindow=*/false) != nullptr;
}

void SPluginEffectStrip::onAddInstrumentClicked()
{
    openAddDialog_((int) SPluginBrowserDialog::Kind::Instruments);
}

void SPluginEffectStrip::onAddPluginClicked()
{
    openAddDialog_((int) SPluginBrowserDialog::Kind::Effects);
}

// THE ONE ADD ROUTE (QBX-467/468) -- see the header.
void SPluginEffectStrip::openAddDialog_(int kind)
{
    SPluginBrowserDialog browser(this, (SPluginBrowserDialog::Kind) kind);
    if (addCapture_) {
        // The test sink: the REAL dialog, built and filtered, never shown.
        *addCapture_ = browser.describeBrowser();
        return;
    }
    if (browser.exec() != QDialog::Accepted) return;
    const auto *descriptor = browser.selectedPlugin();
    if (!descriptor) return;
    const QString trackPath = trackPathString();
    if (trackPath.isEmpty()) return;
    // Slot 0 for an instrument is what the caller MEANS; the action enforces
    // it regardless (an instrument always lands at 0, and a second is
    // refused). An effect is appended.
    const int slotIndex = descriptor->isInstrument
                              ? 0
                              : (pluginChain_ ? pluginChain_->getSlotCount() : 0);
    SApplication::app().submitAction(
        new SInsertPluginAction(trackPath, slotIndex, *descriptor));
}

int SPluginEffectStrip::rowsBottom_() const
{
    // The last WIDGET in the rows' layout -- a row, or the chain-latency
    // footer -- ends the list; the trailing stretch is not part of it.
    int bottom = pluginsLayout_->geometry().top();
    for (int i = 0; i < pluginsLayout_->count(); ++i) {
        QLayoutItem *it = pluginsLayout_->itemAt(i);
        if (it && it->widget() && !it->widget()->isHidden())
            bottom = qMax(bottom, it->widget()->geometry().bottom());
    }
    return bottom;
}

void SPluginEffectStrip::mouseDoubleClickEvent(QMouseEvent *ev)
{
    // QBX-467: the empty space BELOW the list is "add a plugin here". Not in
    // the compact mixer mount (the mixer strip owns that space), not over a
    // row (rows open their editor through the event filter, and a double-
    // click that reaches here from inside a row was left unhandled by it on
    // purpose), and only BELOW the list -- the gap between two rows is not
    // "below".
    if (compact_ || ev->button() != Qt::LeftButton
        || rowIndexAt(ev->position().toPoint()) >= 0
        || ev->position().toPoint().y() <= rowsBottom_()) {
        QWidget::mouseDoubleClickEvent(ev);
        return;
    }
    ev->accept();
    openAddDialog_((int) SPluginBrowserDialog::Kind::Effects);
}

bool SPluginEffectStrip::driveDoubleClickBelowRows()
{
    if (!addEffectBtn_) return false;
    const int top = rowsBottom_() + 1;
    const int bottom = addEffectBtn_->geometry().top() - 1;
    if (bottom - top < 4) return false;
    const QPoint inStrip(width() / 2, (top + bottom) / 2);
    // To the DEEPEST widget at that point, as the window system would: if a
    // child covered the "empty" space, it -- not this strip -- would get the
    // click, and Qt's propagation would decide from there.
    QWidget *target = childAt(inStrip);
    if (!target) target = this;
    const QPointF local = target->mapFrom(this, inStrip);
    const QPointF global = mapToGlobal(inStrip);
    QMouseEvent press(QEvent::MouseButtonPress, local, global, Qt::LeftButton,
                      Qt::LeftButton, Qt::NoModifier);
    QMouseEvent release(QEvent::MouseButtonRelease, local, global, Qt::LeftButton,
                        Qt::NoButton, Qt::NoModifier);
    QMouseEvent dbl(QEvent::MouseButtonDblClick, local, global, Qt::LeftButton,
                    Qt::LeftButton, Qt::NoModifier);
    QMouseEvent release2(QEvent::MouseButtonRelease, local, global,
                         Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(target, &press);
    QCoreApplication::sendEvent(target, &release);
    QCoreApplication::sendEvent(target, &dbl);
    QCoreApplication::sendEvent(target, &release2);
    return true;
}

bool SPluginEffectStrip::driveAddButton(const QString &which)
{
    QPushButton *b = which == QLatin1String("effect")       ? addEffectBtn_
                     : which == QLatin1String("instrument") ? addInstrumentBtn_
                                                            : nullptr;
    if (!b || !b->isVisibleTo(this) || !b->isEnabled()) return false;
    const QPointF c(b->width() / 2.0, b->height() / 2.0);
    const QPointF g = b->mapToGlobal(c.toPoint());
    QMouseEvent press(QEvent::MouseButtonPress, c, g, Qt::LeftButton,
                      Qt::LeftButton, Qt::NoModifier);
    QMouseEvent release(QEvent::MouseButtonRelease, c, g, Qt::LeftButton,
                        Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(b, &press);
    QCoreApplication::sendEvent(b, &release);
    return true;
}

void SPluginEffectStrip::onRemovePluginClicked(int slotIndex)
{
    const QString trackPath = trackPathString();
    if (trackPath.isEmpty()) return;
    SApplication::app().submitAction(new SRemovePluginAction(trackPath, slotIndex));
}

void SPluginEffectStrip::onPluginBypassToggled(int slotIndex, bool bypassed)
{
    // Through the ACTION (proposal 08 M5). This used to be a direct
    // slot->setBypass(), which is the CONTRACT invariant 3 violation: the toggle
    // was not undoable and did not appear in a saved action script.
    const QString trackPath = trackPathString();
    if (trackPath.isEmpty()) return;
    SApplication::app().submitAction(
        new SSetPluginBypassAction(trackPath, slotIndex, bypassed));
}

void SPluginEffectStrip::onReloadPluginClicked(int slotIndex)
{
    if (!pluginChain_) return;
    SPluginSlot *slot = pluginChain_->getSlotAt(slotIndex);
    if (!slot) return;
    // Deliberately NOT an action. reloadPlugin() re-resolves the descriptor
    // against the registry and re-instantiates in place; it mutates no document
    // state (the descriptor and the state chunk are untouched, and a re-save
    // produces the same bytes), so there is nothing to undo. It is UI-thread
    // only, which is exactly where a button click is.
    slot->reloadPlugin();
}

void SPluginEffectStrip::onPluginSlotInserted(int index, SPluginSlot &slot)
{
    rebuildUI();
}

void SPluginEffectStrip::onPluginSlotRemoved(int index, SPluginSlot &slot)
{
    rebuildUI();
}

void SPluginEffectStrip::onPluginSlotsReordered()
{
    rebuildUI();
}

// --- the drag (QBX-225) -------------------------------------------------------
//
// THE PAYLOAD names the insert by ADDRESS (the source track's qualified spec
// and the slot index) plus the slot's identity and this process, so a drop
// can check that the insert it is asked about is still the one that was
// grabbed -- and a drag from another process is never accepted.

namespace {

// One live drag capture, set only while driveRowDrag() runs: the drag start
// hands its payload here instead of entering QDrag::exec()'s modal loop.
QMimeData **sDragCapture = nullptr;

struct InsertPayload {
    QString     track;
    int         slot = -1;
    quintptr    identity = 0;
    bool        ok = false;
};

InsertPayload readPayload(const QMimeData *mime)
{
    InsertPayload p;
    if (!mime || !mime->hasFormat(QLatin1String(SPluginEffectStrip::insertMimeType())))
        return p;
    const QStringList f = QString::fromUtf8(
        mime->data(QLatin1String(SPluginEffectStrip::insertMimeType()))).split(QLatin1Char('\n'));
    if (f.size() != 4) return p;
    if (f[0].toLongLong() != QCoreApplication::applicationPid()) return p;
    p.identity = (quintptr) f[1].toULongLong();
    p.track = f[2];
    p.slot = f[3].toInt();
    p.ok = !p.track.isEmpty() && p.slot >= 0;
    return p;
}

bool copyModifier(Qt::KeyboardModifiers m)
{
    // Qt::ControlModifier IS Cmd on macOS, so this is "Ctrl/Cmd" everywhere.
    return m & Qt::ControlModifier;
}

}  // namespace

const char *SPluginEffectStrip::insertMimeType()
{
    return "application/x-qbx-plugin-insert";
}

QMimeData *SPluginEffectStrip::makeRowMime_(int row) const
{
    if (row < 0 || row >= (int) pluginWidgets_.size()) return nullptr;
    const QString track = trackPathString();
    if (track.isEmpty() || !pluginWidgets_[row].slot) return nullptr;
    auto *mime = new QMimeData();
    const QString payload = QStringLiteral("%1\n%2\n%3\n%4")
        .arg(QCoreApplication::applicationPid())
        .arg((qulonglong) reinterpret_cast<quintptr>(pluginWidgets_[row].slot))
        .arg(track)
        .arg(row);
    mime->setData(QLatin1String(insertMimeType()), payload.toUtf8());
    mime->setText(storedName(pluginWidgets_[row].slot));
    return mime;
}

void SPluginEffectStrip::startRowDrag_(int row)
{
    pressRow_ = -1;
    QMimeData *mime = makeRowMime_(row);
    if (!mime) return;
    if (sDragCapture) {
        // The seam (driveRowDrag): the payload is what is under test, the
        // modal loop is what no headless run may enter.
        delete *sDragCapture;
        *sDragCapture = mime;
        return;
    }
    QPointer<SPluginEffectStrip> self(this);
    // Parented to the STRIP, not to the row: a drop on this very chain
    // rebuilds the rows while the drag is still on the stack.
    QDrag *drag = new QDrag(this);
    drag->setMimeData(mime);
    if (QWidget *c = pluginWidgets_[row].container) drag->setPixmap(c->grab());
    drag->exec(Qt::MoveAction | Qt::CopyAction, Qt::MoveAction);
    if (self) drag->deleteLater();
}

bool SPluginEffectStrip::handleInsertDrag_(QEvent *ev, int row)
{
    auto *de = static_cast<QDropEvent *>(ev);   // DragEnter and DragMove are QDropEvents
    const InsertPayload p = readPayload(de->mimeData());
    const QString here = trackPathString();
    if (!p.ok || here.isEmpty() || !pluginChain_) { de->ignore(); return false; }
    const bool copy = copyModifier(de->modifiers());

    if (ev->type() != QEvent::Drop) {
        de->setDropAction(copy ? Qt::CopyAction : Qt::MoveAction);
        de->accept();
        return true;
    }

    // THE DROP. The grabbed insert must still be where the payload says, and
    // be the same slot object -- compared as an ADDRESS, never dereferenced,
    // because a slot removed since the grab may be gone.
    SProject *project = SApplication::app().getCurrentProject();
    QString root;
    STrack *srcTrack = dynamic_cast<STrack *>(
        project ? splacements::laneBySpec(project, p.track, root) : nullptr);
    SPluginChain *srcChain = srcTrack ? srcTrack->getPluginChain() : nullptr;
    SPluginSlot *slot = srcChain ? srcChain->getSlotAt(p.slot) : nullptr;
    if (!slot || reinterpret_cast<quintptr>(slot) != p.identity) {
        TW_LOGW("pluginui", "[fx strip] drop refused: the dragged insert is no "
                "longer at %s slot %d", p.track.toUtf8().constData(), p.slot);
        de->ignore();
        return false;
    }

    de->setDropAction(copy ? Qt::CopyAction : Qt::MoveAction);
    de->accept();
    if (copy) {
        // A copy lands AT the row it was dropped on, pushing that row down;
        // on the empty space it is appended.
        SApplication::app().submitAction(
            new SCopyPluginAction(p.track, p.slot, here, row));
    } else if (srcChain == pluginChain_) {
        // Within the chain: the dropped-on row is the slot's new index
        // (reorder-plugin's own semantics), the empty space the last one.
        const int n = pluginChain_->getSlotCount();
        int to = row < 0 ? n - 1 : row;
        // An effect dropped on the instrument's row lands right behind it --
        // insert-plugin's clamp -- rather than being refused for asking for
        // the one place nothing may go.
        if (to == 0 && !slot->isInstrument() && track_ && track_->instrumentSlot())
            to = 1;
        if (to != p.slot)
            SApplication::app().submitAction(
                new SReorderPluginAction(here, p.slot, to));
    } else {
        SApplication::app().submitAction(
            new SMovePluginAction(p.track, p.slot, here, row));
    }
    return true;
}

bool SPluginEffectStrip::driveRowDrag(int slotIndex, SPluginEffectStrip *target,
                                      int targetRow, bool copy)
{
    if (!target) return false;
    if (slotIndex < 0 || slotIndex >= (int) pluginWidgets_.size()) return false;
    QWidget *c = pluginWidgets_[slotIndex].container;
    if (!c) return false;
    const Qt::KeyboardModifiers mods = copy ? Qt::ControlModifier : Qt::NoModifier;

    // THE GRAB: a real press and a real move past the drag distance, to the
    // real row, so the filter is what starts the drag. The capture replaces
    // QDrag::exec() and nothing else.
    QMimeData *mime = nullptr;
    sDragCapture = &mime;
    const QPointF local(2, 2);
    QMouseEvent press(QEvent::MouseButtonPress, local, c->mapToGlobal(local),
                      Qt::LeftButton, Qt::LeftButton, mods);
    QCoreApplication::sendEvent(c, &press);
    const QPointF far(2, 2 + QApplication::startDragDistance() + 4);
    QMouseEvent move(QEvent::MouseMove, far, c->mapToGlobal(far),
                     Qt::NoButton, Qt::LeftButton, mods);
    QCoreApplication::sendEvent(c, &move);
    sDragCapture = nullptr;
    // A drag that does not start leaves the button "down"; let it go.
    QMouseEvent release(QEvent::MouseButtonRelease, far, c->mapToGlobal(far),
                        Qt::LeftButton, Qt::NoButton, mods);
    QCoreApplication::sendEvent(c, &release);
    pressRow_ = -1;
    if (!mime) return false;
    std::unique_ptr<QMimeData> hold(mime);

    // THE DROP, where a user would make it.
    if (targetRow >= (int) target->pluginWidgets_.size()) return false;
    QWidget *to = targetRow >= 0 ? target->pluginWidgets_[targetRow].container
                                 : static_cast<QWidget *>(target);
    QPointer<QWidget> guard(to);
    const QPoint at(2, 2);
    const Qt::DropActions actions = Qt::MoveAction | Qt::CopyAction;
    QDragEnterEvent enter(at, actions, mime, Qt::LeftButton, mods);
    enter.ignore();
    QCoreApplication::sendEvent(to, &enter);
    if (!enter.isAccepted() || !guard) return false;
    QDragMoveEvent over(at, actions, mime, Qt::LeftButton, mods);
    over.ignore();
    QCoreApplication::sendEvent(to, &over);
    if (!over.isAccepted() || !guard) return false;
    QDropEvent drop(QPointF(at), actions, mime, Qt::LeftButton, mods);
    drop.ignore();
    QCoreApplication::sendEvent(to, &drop);
    return drop.isAccepted();
}

void SPluginEffectStrip::dragEnterEvent(QDragEnterEvent *event)
{
    // The strip's own empty space (below the rows, the Add buttons): a drop
    // there appends. A drag over a ROW is answered by eventFilter().
    handleInsertDrag_(event, -1);
}

void SPluginEffectStrip::dragMoveEvent(QDragMoveEvent *event)
{
    handleInsertDrag_(event, -1);
}

void SPluginEffectStrip::dropEvent(QDropEvent *event)
{
    handleInsertDrag_(event, -1);
}
