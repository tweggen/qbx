#include "app/servicesui/soptionsdialog.h"
#include "app/servicesui/soptions.h"
#include "app/shell/ssettings.h"
#include "app/shell/sapplication.h"
#include "tw/playback/twspeaker.h"
#include "tw/devices/audio_backend.h"
#include "tw/record/loopback_runner.h"
#include "tw/devices/audio_input.h"
#include "tw/devices/midi_output.h"
#include "app/shell/smidiinputhub.h"
#include "app/shell/smidioutpump.h"
#include "app/shell/smediaaccountmanager.h"
#include "app/shell/svault.h"
#include "app/servicesui/svaultdialog.h"
#include "tw/core/twlog.h"

#include <QTreeWidget>
#include <QStackedWidget>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QCheckBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QFormLayout>
#include <QLabel>
#include <QAbstractItemView>
#include <QLineEdit>
#include <QListWidget>
#include <QListWidgetItem>
#include <QAbstractButton>
#include <QApplication>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStringList>
#include <QTimer>
#include <cstdint>
#include <memory>

#include "tw/plugins/twpluginsearchpaths.h"

// A combo populated with every wheel action; the enum value is the item data.
static QComboBox *makeWheelActionCombo()
{
    QComboBox *c = new QComboBox;
    for( int a = SOpt::None; a <= SOpt::ZoomVertical; ++a ) {
        c->addItem( SOpt::wheelActionLabel( (SOpt::WheelAction) a ), a );
    }
    return c;
}

static void selectByData( QComboBox *c, const QVariant &data )
{
    int i = c->findData( data );
    if( i >= 0 ) c->setCurrentIndex( i );
}

// ------------------------------------------- OK writes only what changed
// QBX-365 (servicesui inv. 15). OK used to write every control's SHOWN value.
// A combo that cannot show a stored value (a solo scope a newer build added,
// sitting in the roaming vault) shows its fallback instead, and OK wrote the
// fallback back: the other device's setting, downgraded by a dialog the user
// only opened. So each load*Page() remembers what its controls show, and an
// apply*Page() writes a key only when its control shows something else.

QVariant SOptionsDialog::controlValue( const QWidget *w ) const
{
    if( const auto *c = qobject_cast<const QComboBox *>( w ) )
        return QVariantList{ c->currentData(), c->currentText() };
    if( const auto *b = qobject_cast<const QAbstractButton *>( w ) )
        return b->isChecked();
    if( const auto *sp = qobject_cast<const QSpinBox *>( w ) )
        return sp->value();
    if( const auto *d = qobject_cast<const QDoubleSpinBox *>( w ) )
        return d->value();
    if( const auto *l = qobject_cast<const QListWidget *>( w ) ) {
        // The plugin directory list stores its ITEMS; selecting one to
        // remove it is not a change. The MIDI input list stores its
        // SELECTION.
        const bool selection = ( l != pluginDirs_ );
        QStringList items;
        for( int i = 0; i < l->count(); ++i ) {
            const QListWidgetItem *it = l->item( i );
            QString row = it->text() + QChar( 0x1f )
                        + it->data( Qt::UserRole ).toString();
            if( selection ) {
                row += QChar( 0x1f );
                row += QChar( it->isSelected() ? '1' : '0' );
            }
            items << row;
        }
        return items;
    }
    return QVariant();
}

void SOptionsDialog::rememberShown( const QList<QWidget *> &controls )
{
    for( QWidget *w : controls )
        if( w ) shown_.insert( w, controlValue( w ) );
}

bool SOptionsDialog::edited( QWidget *control )
{
    if( !control ) return false;
    const QVariant now = controlValue( control );
    const auto it = shown_.constFind( control );
    if( it == shown_.constEnd() ) {
        qWarning().noquote()
            << "SOptionsDialog: a setting control no page load remembered ("
            << control->metaObject()->className()
            << ") - writing it, as every control was written before QBX-365";
        shown_.insert( control, now );
        return true;
    }
    if( it.value() == now ) return false;
    shown_.insert( control, now );
    return true;
}

SOptionsDialog::SOptionsDialog( QWidget *parent, int initialPage )
    : QDialog( parent )
{
    setWindowTitle( "Options" );

    tree_ = new QTreeWidget;
    tree_->setHeaderHidden( true );
    tree_->setFixedWidth( 160 );
    // The tree item order and the stack order must MATCH: currentItemChanged
    // maps by top-level index, nothing else.
    tree_->addTopLevelItem( new QTreeWidgetItem( QStringList( "Mouse navigation" ) ) );
    tree_->addTopLevelItem( new QTreeWidgetItem( QStringList( "Event Editor" ) ) );
    tree_->addTopLevelItem( new QTreeWidgetItem( QStringList( "Audio" ) ) );
    tree_->addTopLevelItem( new QTreeWidgetItem( QStringList( "MIDI" ) ) );
    tree_->addTopLevelItem( new QTreeWidgetItem( QStringList( "Log" ) ) );
    tree_->addTopLevelItem( new QTreeWidgetItem( QStringList( "Plugins" ) ) );
    tree_->addTopLevelItem( new QTreeWidgetItem( QStringList( "Media" ) ) );
    // APPENDED, and that is not a style choice (QBX-256). The tree and the
    // stack map by top-level INDEX, openOptionsDialogAt() names Audio by its
    // number, and SOpt::OptionsLastPage remembers a page -- so a category
    // inserted anywhere but the end silently moves pages other code names.
    tree_->addTopLevelItem( new QTreeWidgetItem( QStringList( "Mixing" ) ) );
    // APPENDED too (QBX-192), for the same reason. describeRecordingPage()
    // reports where this item and its stack page ended up, and
    // options_recording_page.qxa holds both at 8 and every page above it at
    // its old number.
    tree_->addTopLevelItem( new QTreeWidgetItem( QStringList( "Recording" ) ) );
    // APPENDED (QBX-356, plan 59 V0), for the same reason as the two above:
    // the user vault's folder. describeVaultPage() reports where the item and
    // its stack page ended up (both 9), and every page above keeps its number.
    tree_->addTopLevelItem( new QTreeWidgetItem( QStringList( "Vault" ) ) );

    stack_ = new QStackedWidget;
    stack_->addWidget( buildMousePage() );        // index 0
    stack_->addWidget( buildEventEditorPage() );  // index 1
    stack_->addWidget( buildAudioPage() );        // index 2
    stack_->addWidget( buildMidiPage() );         // index 3
    stack_->addWidget( buildLogPage() );          // index 4
    stack_->addWidget( buildPluginsPage() );      // index 5
    stack_->addWidget( buildMediaPage() );        // index 6
    stack_->addWidget( buildMixingPage() );       // index 7
    stack_->addWidget( buildRecordingPage() );    // index 8
    stack_->addWidget( buildVaultPage() );        // index 9

    QObject::connect( tree_, &QTreeWidget::currentItemChanged,
                      this, [this]( QTreeWidgetItem *cur, QTreeWidgetItem * ) {
        if( cur ) stack_->setCurrentIndex( tree_->indexOfTopLevelItem( cur ) );
    } );

    QDialogButtonBox *buttons = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel | QDialogButtonBox::Apply );
    QObject::connect( buttons, &QDialogButtonBox::accepted, this, &SOptionsDialog::accept );
    QObject::connect( buttons, &QDialogButtonBox::rejected, this, &SOptionsDialog::reject );
    QObject::connect( buttons->button( QDialogButtonBox::Apply ),
                      &QPushButton::clicked, this, &SOptionsDialog::apply );

    QHBoxLayout *top = new QHBoxLayout;
    top->addWidget( tree_ );
    top->addWidget( stack_, 1 );

    QVBoxLayout *root = new QVBoxLayout( this );
    root->addLayout( top, 1 );
    root->addWidget( buttons );

    // Populate from current settings.
    loadMousePage();
    loadEventEditorPage();
    loadAudioPage();
    loadMidiPage();
    // A MIDI device plugged in or pulled while the dialog is open (QBX-386):
    // the MIDI page follows it, keeping what the user selected.
    connect( &SApplication::app(), &SApplication::midiInputPortsChanged,
             this, &SOptionsDialog::refreshMidiPorts );

    // -1 is the "no explicit page" sentinel (AC-b1): resolve it to the page
    // this dialog was last CLOSED on, by NAME (see SOpt::OptionsLastPage's
    // comment for why a name and not the index this used to be). Anything
    // else -- no remembered name yet, a name no page currently carries, or
    // an explicit out-of-range index -- falls back to page 0, exactly as an
    // out-of-range explicit page always has.
    if( initialPage < 0 ) {
        const QString rememberedName = SSettings::instance().value(
            SOpt::OptionsLastPage, SOpt::def( SOpt::OptionsLastPage ) ).toString();
        initialPage = 0;
        for( int i = 0; i < tree_->topLevelItemCount(); ++i ) {
            if( tree_->topLevelItem( i )->text( 0 ) == rememberedName ) {
                initialPage = i;
                break;
            }
        }
    } else if( initialPage >= tree_->topLevelItemCount() ) {
        initialPage = 0;
    }
    tree_->setCurrentItem( tree_->topLevelItem( initialPage ) );
    resize( 520, 320 );
}

QWidget *SOptionsDialog::buildMousePage()
{
    QWidget *page = new QWidget;
    QFormLayout *form = new QFormLayout( page );

    wheelPlain_     = makeWheelActionCombo();
    wheelShift_     = makeWheelActionCombo();
    wheelCtrl_      = makeWheelActionCombo();
    wheelCtrlShift_ = makeWheelActionCombo();
    form->addRow( "Wheel:", wheelPlain_ );
    form->addRow( "Shift + Wheel:", wheelShift_ );
    form->addRow( "Ctrl + Wheel:", wheelCtrl_ );
    form->addRow( "Ctrl + Shift + Wheel:", wheelCtrlShift_ );

    wheelSensitivity_ = new QSpinBox;
    // Percent, not a raw factor: "150 %" is self-explanatory where "1.5" needs a
    // legend. The floor is 10 % rather than 0 because a zero would stall every
    // gesture and read as a broken wheel; the arranger clamps to this same range
    // in case the INI was hand-edited.
    wheelSensitivity_->setRange( 10, 500 );
    wheelSensitivity_->setSingleStep( 10 );
    wheelSensitivity_->setSuffix( " %" );
    wheelSensitivity_->setToolTip(
        "How far one wheel notch travels, for all four gestures at once. "
        "Lower = less sensitive (more wheel per step), higher = more sensitive. "
        "100 % is the shipped feel." );
    form->addRow( "Wheel sensitivity:", wheelSensitivity_ );
    form->addRow( QString(), new QLabel( "Lower = less sensitive, higher = more "
                                         "sensitive. 100 % = default." ) );

    zoomToCursor_   = new QCheckBox( "Zoom toward the mouse cursor" );
    invertZoom_     = new QCheckBox( "Invert zoom direction" );
    followPlayhead_ = new QCheckBox( "Follow the playhead during playback" );
    form->addRow( QString(), zoomToCursor_ );
    form->addRow( QString(), invertZoom_ );
    form->addRow( QString(), followPlayhead_ );

    return page;
}

// ------------------------------------------------------------ Event Editor

// The piano roll's own copy of the mouse page above (same four gestures, same
// sensitivity/zoom-to-cursor/invert-zoom controls, own SOpt namespace so the
// two views can be tuned independently — SOpt::EventWheelPlain and co.). No
// "Follow the playhead" here: the event editor has no playhead-follow feature
// of its own to mirror (its view instead LINKS to the arranger's zoom/scroll,
// toggled from the dock's own "Link" checkbox, not from Options).
QWidget *SOptionsDialog::buildEventEditorPage()
{
    QWidget *page = new QWidget;
    QFormLayout *form = new QFormLayout( page );

    form->addRow( new QLabel( "Mouse wheel over the piano roll (note grid, "
                              "velocity and CC lanes):" ) );

    eventWheelPlain_     = makeWheelActionCombo();
    eventWheelShift_     = makeWheelActionCombo();
    eventWheelCtrl_      = makeWheelActionCombo();
    eventWheelCtrlShift_ = makeWheelActionCombo();
    form->addRow( "Wheel:", eventWheelPlain_ );
    form->addRow( "Shift + Wheel:", eventWheelShift_ );
    form->addRow( "Ctrl + Wheel:", eventWheelCtrl_ );
    form->addRow( "Ctrl + Shift + Wheel:", eventWheelCtrlShift_ );

    eventWheelSensitivity_ = new QSpinBox;
    eventWheelSensitivity_->setRange( 10, 500 );
    eventWheelSensitivity_->setSingleStep( 10 );
    eventWheelSensitivity_->setSuffix( " %" );
    eventWheelSensitivity_->setToolTip(
        "How far one wheel notch travels in the piano roll, for all four "
        "gestures at once. 100 % is the shipped feel (the same as the "
        "arranger's default)." );
    form->addRow( "Wheel sensitivity:", eventWheelSensitivity_ );
    form->addRow( QString(), new QLabel( "Lower = less sensitive, higher = more "
                                         "sensitive. 100 % = default." ) );

    eventZoomToCursor_ = new QCheckBox( "Zoom toward the mouse cursor" );
    eventInvertZoom_   = new QCheckBox( "Invert zoom direction" );
    form->addRow( QString(), eventZoomToCursor_ );
    form->addRow( QString(), eventInvertZoom_ );

    return page;
}

QWidget *SOptionsDialog::buildAudioPage()
{
    QWidget *page = new QWidget;
    QFormLayout *form = new QFormLayout( page );

    audioDevice_ = new QComboBox;
    form->addRow( "Output device:", audioDevice_ );
    form->addRow( new QLabel( "Device changes take effect on the next Play." ) );

    outputLatencyLabel_ = new QLabel;
    form->addRow( "Output latency:", outputLatencyLabel_ );

    audioInputDevice_ = new QComboBox;
    form->addRow( "Input device:", audioInputDevice_ );
    form->addRow( new QLabel( "Device selection is used when recording starts." ) );
    connect( audioInputDevice_, QOverload<int>::of( &QComboBox::currentIndexChanged ),
             this, &SOptionsDialog::onAudioInputDeviceSelected );

    inputLatencyLabel_ = new QLabel;
    form->addRow( "Input latency:", inputLatencyLabel_ );

    // THE LAST TERM OF THE PLACEMENT CONVERSION (proposal 21 L3b, design D6).
    // Per INPUT DEVICE, and stored under the device's NAME, so it survives an
    // id change the way midiPortId() does. Same range and same sign as the
    // MIDI-out offset on the MIDI page: POSITIVE = the driver under-reports,
    // compensate more, place the recorded audio EARLIER. It is the number a
    // "record a click, look at where it landed, type the difference"
    // calibration produces.
    recordingOffsetMs_ = new QSpinBox;
    recordingOffsetMs_->setRange( -500, 500 );
    recordingOffsetMs_->setSuffix( " ms" );
    form->addRow( "Recording offset (+ = earlier):", recordingOffsetMs_ );
    form->addRow( new QLabel(
        "Applies to the selected input device. The driver's reported latencies "
        "are compensated automatically; this corrects what it misreports." ) );

    // MEASURE IT INSTEAD OF TYPING IT (proposal 21 L6a). The label above asks
    // the user to produce a number by ear; this produces it with a cable.
    measureLoopbackBtn_ = new QPushButton( "Measure with a loopback cable..." );
    measureLoopbackBtn_->setToolTip(
        "Plays a short click out and listens for it coming back, then offers the "
        "difference between the real round trip and what the driver claims.\n\n"
        "Needs a cable from an output to the input, and ONE device selected for "
        "both directions." );
    // WHICH INPUT THE CABLE COMES BACK ON (QBX-457). It used to be input 1,
    // always, so a cable in input 9 of a 16-input interface could not be
    // measured at all. A combo BESIDE the button rather than a picker inside
    // the confirmation: the choice is visible before the press, it sits on
    // the row it belongs to, the question keeps being a plain message box,
    // and a re-measure after a buffer change is one click. The probe is still
    // played on every output; only the listening side is chosen.
    loopbackInput_ = new QComboBox;
    loopbackInput_->setToolTip(
        "The input the loopback cable is plugged into. The click is played on "
        "every output and listened for on this input only." );
    QWidget *loopbackRow = new QWidget;
    QHBoxLayout *loopbackLayout = new QHBoxLayout( loopbackRow );
    loopbackLayout->setContentsMargins( 0, 0, 0, 0 );
    loopbackLayout->addWidget( loopbackInput_ );
    loopbackLayout->addWidget( measureLoopbackBtn_ );
    loopbackLayout->addStretch( 1 );
    form->addRow( "Loopback cable into:", loopbackRow );
    connect( measureLoopbackBtn_, &QPushButton::clicked,
             this, &SOptionsDialog::onMeasureLoopback );
    // Connected AFTER onAudioInputDeviceSelected, so a device whose channel
    // count that slot has just probed is filled with the count it found.
    connect( audioInputDevice_, QOverload<int>::of( &QComboBox::currentIndexChanged ),
             this, [this]( int ) { fillLoopbackInputs(); } );

    // TRANSPORT POLISH (proposal 21 L5). Three per-USER knobs, on the Audio
    // page because that is where the transport's other timing numbers already
    // are. Whether the metronome is ON is a PROJECT property and stays on the
    // transport bar - this is only how loud it is.
    metronomeLevel_ = new QSpinBox;
    metronomeLevel_->setRange( 0, 100 );
    metronomeLevel_->setSuffix( " %" );
    form->addRow( "Metronome level:", metronomeLevel_ );

    countInBars_ = new QSpinBox;
    countInBars_->setRange( 0, 8 );
    countInBars_->setSuffix( " bar(s)" );
    form->addRow( "Count-in:", countInBars_ );

    preRollBars_ = new QSpinBox;
    preRollBars_->setRange( 0, 8 );
    preRollBars_->setSuffix( " bar(s)" );
    form->addRow( "Pre-roll:", preRollBars_ );
    form->addRow( new QLabel(
        "Count-in clicks the bars BEFORE the record position without moving "
        "the playhead; pre-roll ROLLS them. Recording begins at the locator "
        "either way." ) );

    // PROPOSAL 60 M10 (D3, D15): constrain delay compensation. The transport
    // bar's toggle writes the same key.
    constrainDelayComp_ = new QCheckBox( "Constrain delay compensation" );
    constrainDelayComp_->setObjectName( QStringLiteral( "constrainDelayCompensation" ) );
    constrainDelayComp_->setToolTip(
        "Off (the default): while a track is monitored through plugins that "
        "report latency, the backing is delayed by that latency, so what you "
        "play is heard together with what you play it against.\n\n"
        "On: the backing is not delayed and the monitored input is heard late by "
        "its plugins' latency. No plugin is bypassed, and tracks monitored at "
        "the same time stay together." );
    form->addRow( QString(), constrainDelayComp_ );

    bufferSizeCombo_ = new QComboBox;
    form->addRow( "Buffer size:", bufferSizeCombo_ );
    form->addRow( new QLabel( "Smaller buffer = lower latency but higher CPU load. "
                             "Requires restart of playback to take effect." ) );

    // THE DRIVER'S OWN PANEL (proposal 35 Phase 5). Hidden unless the current
    // backend has one, which today means ASIO: a WASAPI endpoint's settings
    // live in the Windows sound control panel and are not ours to open.
    //
    // It matters more than it looks. On a driver whose buffer size is FIXED —
    // the gate hardware reports min == max == preferred == 256 — the combo
    // above has exactly one entry, and this window is the ONLY place that
    // number can be changed at all.
    driverPanelBtn_ = new QPushButton( "Driver Control Panel..." );
    driverPanelBtn_->setToolTip(
        "Opens the audio driver's own settings window. Buffer size and sample "
        "rate changed there take effect on the next Play." );
    form->addRow( QString(), driverPanelBtn_ );
    connect( driverPanelBtn_, &QPushButton::clicked,
             this, &SOptionsDialog::onOpenDriverPanel );

    return page;
}

// ---------------------------------------------------------------- MIDI page

QWidget *SOptionsDialog::buildMidiPage()
{
    QWidget *page = new QWidget;
    QVBoxLayout *box = new QVBoxLayout( page );

    midiStatusLabel_ = new QLabel;
    box->addWidget( midiStatusLabel_ );

    box->addWidget( new QLabel( "Output ports:" ) );
    midiOutputs_ = new QListWidget;
    // Informational, not a selection: a TRACK chooses its port, by the
    // portable NAME shown here (set-track-midi-output port=...). The
    // machine-local id each name resolves to lives in smaragd.ini, keyed by
    // the name, so the same project follows a different device on the next
    // machine without editing the project.
    midiOutputs_->setSelectionMode( QAbstractItemView::NoSelection );
    box->addWidget( midiOutputs_, 1 );

    midiVirtualBtn_ = new QPushButton( "Create virtual port..." );
    box->addWidget( midiVirtualBtn_ );

    // ACTIVE since proposal 21 L2: a selected port is OPENED, and a track
    // whose `trackInput` names it hears what arrives on it. The list is the
    // hub's, not the out-pump's probe, so the computer keyboard appears in it
    // beside the hardware (design D9).
    box->addWidget( new QLabel(
        "Input ports (selected ports are opened for live play and recording):" ) );
    midiInputs_ = new QListWidget;
    midiInputs_->setSelectionMode( QAbstractItemView::MultiSelection );
    box->addWidget( midiInputs_, 1 );

    QFormLayout *form = new QFormLayout;
    midiOffsetMs_ = new QSpinBox;
    // The same +-500 ms the per-track offset allows, and the same sign: a
    // POSITIVE value sends EARLIER, which is what compensates outboard gear
    // whose audio return arrives late.
    midiOffsetMs_->setRange( -500, 500 );
    midiOffsetMs_->setSuffix( " ms" );
    form->addRow( "MIDI-out offset (+ = earlier):", midiOffsetMs_ );

    midiChaseNoteOns_ = new QCheckBox(
        "Re-attack sounding notes when starting or locating" );
    form->addRow( QString(), midiChaseNoteOns_ );
    form->addRow( new QLabel(
        "Controllers, program changes and pitch bend are always chased." ) );
    box->addLayout( form );

    return page;
}

void SOptionsDialog::loadMidiPage()
{
    // The two per-user values first: they do not depend on the MIDI system,
    // and a page with no pump must still show (and so remember) them.
    SSettings &s = SSettings::instance();
    midiOffsetMs_->setValue( s.value( SOpt::MidiOutOffsetMs,
                                      SOpt::def( SOpt::MidiOutOffsetMs ) ).toInt() );
    midiChaseNoteOns_->setChecked(
        s.value( SOpt::MidiChaseNoteOns,
                 SOpt::def( SOpt::MidiChaseNoteOns ) ).toBool() );

    fillMidiPorts( SSettings::instance().midiInputPortIds() );
    rememberShown( { midiOffsetMs_, midiChaseNoteOns_, midiInputs_ } );
}

void SOptionsDialog::fillMidiPorts( const QStringList &wanted )
{
    SMidiOutPump *pump = SApplication::app().midiOutPump();

    midiOutputs_->clear();
    midiInputs_->clear();
    if( !pump ) {
        midiStatusLabel_->setText( "MIDI is not available." );
        midiVirtualBtn_->setEnabled( false );
        return;
    }

    const std::vector<audio::MidiPortInfo> outs = pump->outputPorts();
    for( const audio::MidiPortInfo &p : outs ) {
        QString label = QString::fromStdString( p.name );
        if( p.isVirtual ) label += "  (virtual)";
        midiOutputs_->addItem( label );
    }
    if( outs.empty() )
        midiOutputs_->addItem( "(no MIDI output ports on this machine)" );

    SMidiInputHub *hub = SApplication::app().midiInputHub();
    const std::vector<audio::MidiPortInfo> ins =
        hub ? hub->listPorts() : pump->inputPorts();
    for( const audio::MidiPortInfo &p : ins ) {
        QListWidgetItem *item =
            new QListWidgetItem( QString::fromStdString( p.name ), midiInputs_ );
        item->setData( Qt::UserRole, QString::fromStdString( p.id ) );
        if( wanted.contains( QString::fromStdString( p.id ) ) )
            item->setSelected( true );
        if( hub && hub->isOpen( QString::fromStdString( p.id ) ) )
            item->setToolTip( "Open." );
    }
    if( ins.empty() )
        midiInputs_->addItem( "(no MIDI input ports on this machine)" );

    // Gate the offer on the CAPABILITY, not on the platform: WinMM has no
    // virtual-port concept at all (a loopMIDI-style driver shows up as an
    // ordinary device instead), and a button that always failed would be worse
    // than no button.
    midiVirtualBtn_->setEnabled( pump->supportsVirtualPorts() );
    if( !pump->supportsVirtualPorts() )
        midiVirtualBtn_->setToolTip(
            "This MIDI system has no virtual ports. Install a loopback driver "
            "(loopMIDI) - its ports then appear in the list above." );

    midiStatusLabel_->setText(
        QString( "MIDI system: %1 - %2 output port(s), %3 input port(s)." )
            .arg( pump->backendName() )
            .arg( (int) outs.size() )
            .arg( (int) ins.size() ) );
}

void SOptionsDialog::refreshMidiPorts()
{
    if( !midiInputs_ ) return;
    // WAS THE LIST EDITED before the device moved? An untouched list is
    // re-remembered after the rebuild, so OK still writes nothing for it
    // (servicesui inv. 15); an edited one keeps its baseline and stays edited.
    const auto it = shown_.constFind( midiInputs_ );
    const bool wasEdited = ( it == shown_.constEnd() )
                           || ( it.value() != controlValue( midiInputs_ ) );
    QStringList wanted;
    QStringList listedBefore;
    for( int i = 0; i < midiInputs_->count(); ++i ) {
        const QListWidgetItem *item = midiInputs_->item( i );
        const QString id = item->data( Qt::UserRole ).toString();
        if( id.isEmpty() ) continue;
        listedBefore << id;
        if( item->isSelected() ) wanted << id;
    }
    // A port that was not listed when the page was built and is now: shown
    // selected if the STORED selection names it, as a page built now would.
    for( const QString &id : SSettings::instance().midiInputPortIds() )
        if( !listedBefore.contains( id ) && !wanted.contains( id ) ) wanted << id;
    fillMidiPorts( wanted );
    if( !wasEdited ) rememberShown( { midiInputs_ } );
}

void SOptionsDialog::applyMidiPage()
{
    SSettings &s = SSettings::instance();
    if( edited( midiOffsetMs_ ) )
        s.setValue( SOpt::MidiOutOffsetMs, midiOffsetMs_->value() );
    if( edited( midiChaseNoteOns_ ) )
        s.setValue( SOpt::MidiChaseNoteOns, midiChaseNoteOns_->isChecked() );

    QStringList selected;
    for( int i = 0; i < midiInputs_->count(); ++i ) {
        QListWidgetItem *item = midiInputs_->item( i );
        const QString id = item->data( Qt::UserRole ).toString();
        if( item->isSelected() && !id.isEmpty() ) selected << id;
    }
    if( edited( midiInputs_ ) ) s.setMidiInputPortIds( selected );

    // OPEN what was selected (proposal 21 L2). Opening is idempotent and a
    // port is kept for the process, so this is "make sure it is listening"
    // rather than a toggle - and it is what makes the page ACTIVE instead of
    // an informational list. Deselecting does NOT close: a track may be armed
    // on that port right now, and the Options dialog is not where a monitoring
    // session gets torn down.
    if( SMidiInputHub *hub = SApplication::app().midiInputHub() )
        for( const QString &id : selected ) hub->fanoutFor( id );
}

QString SOptionsDialog::describeMidiPage() const
{
    QStringList lines;
    lines << QString( "backend=%1 virtual=%2" )
                 .arg( SApplication::app().midiOutPump()
                           ? SApplication::app().midiOutPump()->backendName()
                           : QStringLiteral( "none" ) )
                 .arg( midiVirtualBtn_->isEnabled() ? "yes" : "no" );
    lines << QString( "outputs=%1" ).arg( midiOutputs_->count() );
    for( int i = 0; i < midiOutputs_->count(); ++i )
        lines << QString( "  out[%1]=%2" ).arg( i ).arg( midiOutputs_->item( i )->text() );
    lines << QString( "inputs=%1" ).arg( midiInputs_->count() );
    for( int i = 0; i < midiInputs_->count(); ++i )
        lines << QString( "  in[%1]=%2 id=%3 selected=%4" )
                     .arg( i )
                     .arg( midiInputs_->item( i )->text() )
                     .arg( midiInputs_->item( i )->data( Qt::UserRole ).toString() )
                     .arg( midiInputs_->item( i )->isSelected() ? 1 : 0 );
    lines << QString( "offsetMs=%1" ).arg( midiOffsetMs_->value() );
    lines << QString( "chaseNoteOns=%1" ).arg( midiChaseNoteOns_->isChecked() ? 1 : 0 );
    return lines.join( "\n" );
}

void SOptionsDialog::loadMousePage()
{
    SSettings &s = SSettings::instance();
    selectByData( wheelPlain_,     s.value( SOpt::WheelPlain,     SOpt::def( SOpt::WheelPlain ) ) );
    selectByData( wheelShift_,     s.value( SOpt::WheelShift,     SOpt::def( SOpt::WheelShift ) ) );
    selectByData( wheelCtrl_,      s.value( SOpt::WheelCtrl,      SOpt::def( SOpt::WheelCtrl ) ) );
    selectByData( wheelCtrlShift_, s.value( SOpt::WheelCtrlShift, SOpt::def( SOpt::WheelCtrlShift ) ) );
    wheelSensitivity_->setValue( s.value( SOpt::WheelSensitivityPct,
                                          SOpt::def( SOpt::WheelSensitivityPct ) ).toInt() );
    zoomToCursor_->setChecked( s.value( SOpt::ZoomToCursor, SOpt::def( SOpt::ZoomToCursor ) ).toBool() );
    invertZoom_->setChecked(  s.value( SOpt::InvertZoom,   SOpt::def( SOpt::InvertZoom ) ).toBool() );
    followPlayhead_->setChecked( s.value( SOpt::FollowPlayhead, SOpt::def( SOpt::FollowPlayhead ) ).toBool() );
    rememberShown( { wheelPlain_, wheelShift_, wheelCtrl_, wheelCtrlShift_,
                     wheelSensitivity_, zoomToCursor_, invertZoom_,
                     followPlayhead_ } );
}

void SOptionsDialog::applyMousePage()
{
    SSettings &s = SSettings::instance();
    if( edited( wheelPlain_ ) )
        s.setValue( SOpt::WheelPlain,     wheelPlain_->currentData() );
    if( edited( wheelShift_ ) )
        s.setValue( SOpt::WheelShift,     wheelShift_->currentData() );
    if( edited( wheelCtrl_ ) )
        s.setValue( SOpt::WheelCtrl,      wheelCtrl_->currentData() );
    if( edited( wheelCtrlShift_ ) )
        s.setValue( SOpt::WheelCtrlShift, wheelCtrlShift_->currentData() );
    if( edited( wheelSensitivity_ ) )
        s.setValue( SOpt::WheelSensitivityPct, wheelSensitivity_->value() );
    if( edited( zoomToCursor_ ) )
        s.setValue( SOpt::ZoomToCursor,   zoomToCursor_->isChecked() );
    if( edited( invertZoom_ ) )
        s.setValue( SOpt::InvertZoom,     invertZoom_->isChecked() );
    if( edited( followPlayhead_ ) )
        s.setValue( SOpt::FollowPlayhead, followPlayhead_->isChecked() );
}

// -------------------------------------------------------- Event Editor page

void SOptionsDialog::loadEventEditorPage()
{
    SSettings &s = SSettings::instance();
    selectByData( eventWheelPlain_,
        s.value( SOpt::EventWheelPlain, SOpt::def( SOpt::EventWheelPlain ) ) );
    selectByData( eventWheelShift_,
        s.value( SOpt::EventWheelShift, SOpt::def( SOpt::EventWheelShift ) ) );
    selectByData( eventWheelCtrl_,
        s.value( SOpt::EventWheelCtrl, SOpt::def( SOpt::EventWheelCtrl ) ) );
    selectByData( eventWheelCtrlShift_,
        s.value( SOpt::EventWheelCtrlShift, SOpt::def( SOpt::EventWheelCtrlShift ) ) );
    eventWheelSensitivity_->setValue( s.value( SOpt::EventWheelSensitivityPct,
        SOpt::def( SOpt::EventWheelSensitivityPct ) ).toInt() );
    eventZoomToCursor_->setChecked(
        s.value( SOpt::EventZoomToCursor, SOpt::def( SOpt::EventZoomToCursor ) ).toBool() );
    eventInvertZoom_->setChecked(
        s.value( SOpt::EventInvertZoom, SOpt::def( SOpt::EventInvertZoom ) ).toBool() );
    rememberShown( { eventWheelPlain_, eventWheelShift_, eventWheelCtrl_,
                     eventWheelCtrlShift_, eventWheelSensitivity_,
                     eventZoomToCursor_, eventInvertZoom_ } );
}

void SOptionsDialog::applyEventEditorPage()
{
    SSettings &s = SSettings::instance();
    if( edited( eventWheelPlain_ ) )
        s.setValue( SOpt::EventWheelPlain,     eventWheelPlain_->currentData() );
    if( edited( eventWheelShift_ ) )
        s.setValue( SOpt::EventWheelShift,     eventWheelShift_->currentData() );
    if( edited( eventWheelCtrl_ ) )
        s.setValue( SOpt::EventWheelCtrl,      eventWheelCtrl_->currentData() );
    if( edited( eventWheelCtrlShift_ ) )
        s.setValue( SOpt::EventWheelCtrlShift, eventWheelCtrlShift_->currentData() );
    if( edited( eventWheelSensitivity_ ) )
        s.setValue( SOpt::EventWheelSensitivityPct, eventWheelSensitivity_->value() );
    if( edited( eventZoomToCursor_ ) )
        s.setValue( SOpt::EventZoomToCursor,   eventZoomToCursor_->isChecked() );
    if( edited( eventInvertZoom_ ) )
        s.setValue( SOpt::EventInvertZoom,     eventInvertZoom_->isChecked() );
}

// "Lautsprecher (US-16x08) — 48000 Hz". The rate is a per-ENDPOINT Windows
// setting, and an input endpoint at one rate with an output endpoint at another
// on the SAME interface makes the OS resample one side and misreport its clock
// — which no arithmetic downstream can undo. Putting the number in the label is
// the cheapest way to make a mismatch visible AT THE POINT OF CHOICE, next to
// the other one. Rate 0 = the backend could not read it; say nothing rather
// than guess.
static QString sDeviceLabel( const std::string &name, std::uint32_t rate )
{
    const QString n = QString::fromStdString( name );
    if( rate == 0 ) return n;
    return QStringLiteral( "%1 — %2 Hz" ).arg( n ).arg( rate );
}

void SOptionsDialog::loadAudioPage()
{
    // Load output devices
    audioDevice_->clear();
    auto spk = SApplication::app().getSpeaker();
    std::vector<audio::AudioDeviceInfo> devs = spk ? spk->outputDevices()
                                                   : std::vector<audio::AudioDeviceInfo>();
    if( devs.empty() ) {
        audioDevice_->addItem( "System default", "default" );
    } else {
        for( const audio::AudioDeviceInfo &d : devs ) {
            audioDevice_->addItem( sDeviceLabel( d.name, d.sampleRate ),
                                   QString::fromStdString( d.id ) );
        }
    }
    QString cur = spk ? QString::fromStdString( spk->outputDevice() )
                      : SSettings::instance().audioDeviceId();
    int i = audioDevice_->findData( cur );
    if( i >= 0 ) audioDevice_->setCurrentIndex( i );

    // Load input devices. REAL since proposal 21 L1b / main PR #54: the same
    // createAudioInput() the live lane uses, so the list is the backend the env
    // selected (a headless run sees the file or null backend, a desktop one
    // sees WASAPI / ALSA / CoreAudio). The label carries the endpoint's
    // shared-mode MIX RATE and channel count (main PR #55): a rate mismatch
    // between the input and the output is then visible AT THE POINT OF CHOICE.
    // The probe device is opened and closed here and nowhere else; a failure
    // to enumerate leaves just "System default", which is what it did before.
    audioInputDevice_->clear();
    audioInputDevice_->addItem( "System default", "default" );
    {
        std::unique_ptr<audio::AudioInput> probe = audio::createAudioInput();
        if( probe ) {
            for( const audio::AudioInputDeviceInfo &d : probe->listDevices() ) {
                const QString id   = QString::fromStdString( d.id );
                if( id.isEmpty() || id == QStringLiteral( "default" ) ) continue;
                // channels==0 (an ASIO entry — no driver loaded to ask it) may
                // already be known from a PAST probe (onAudioInputDeviceSelected
                // below); use that cached count for the label so a reopened
                // dialog does not look like it forgot.
                uint32_t channels = d.channels;
                if( channels == 0 )
                    channels = SSettings::instance().audioInputChannelCount( id );
                QString label = sDeviceLabel( d.name, d.sampleRate );
                if( channels > 0 )
                    label = QStringLiteral( "%1 (%2 ch)" ).arg( label ).arg( channels );
                audioInputDevice_->addItem( label, id );
                audioInputDevice_->setItemData(
                    audioInputDevice_->count() - 1, channels, Qt::UserRole + 1 );
            }
        }
    }
    QString curIn = SSettings::instance().audioInputDeviceId();
    if( curIn.isEmpty() ) curIn = "default";
    int j = audioInputDevice_->findData( curIn );
    if( j >= 0 ) audioInputDevice_->setCurrentIndex( j );
    // setCurrentIndex() is silent when the index does not move.
    fillLoopbackInputs();
    if( recordingOffsetMs_ )
        recordingOffsetMs_->setValue(
            (int) SSettings::instance().recordingOffsetMs( curIn ) );
    if( metronomeLevel_ )
        metronomeLevel_->setValue( (int) qRound(
            100.0 * SSettings::instance()
                        .value( SOpt::MetronomeLevel,
                                SOpt::def( SOpt::MetronomeLevel ) ).toDouble() ) );
    if( countInBars_ )
        countInBars_->setValue( SSettings::instance()
                                    .value( SOpt::CountInBars,
                                            SOpt::def( SOpt::CountInBars ) ).toInt() );
    if( preRollBars_ )
        preRollBars_->setValue( SSettings::instance()
                                    .value( SOpt::PreRollBars,
                                            SOpt::def( SOpt::PreRollBars ) ).toInt() );
    if( constrainDelayComp_ )
        constrainDelayComp_->setChecked( SSettings::instance()
            .value( SOpt::ConstrainDelayCompensation,
                    SOpt::def( SOpt::ConstrainDelayCompensation ) ).toBool() );

    // Load latencies (cached from startup) and buffer size options
    if( spk ) {
        audio::AudioBackend *backend = spk->getBackend();

        // Display output latency (from cache)
        QString outDeviceId = audioDevice_->currentData().toString();
        uint32_t cachedOutLatency = SSettings::instance().audioOutputLatencyFrames( outDeviceId );
        if( cachedOutLatency > 0 ) {
            uint32_t sampleRate = backend ? backend->getConfig().sampleRate : 48000;
            double ms = static_cast<double>(cachedOutLatency) / sampleRate * 1000.0;
            outputLatencyLabel_->setText( QString::asprintf( "~%.1f ms (%u frames)", ms, cachedOutLatency ) );
        } else {
            outputLatencyLabel_->setText( "(not yet measured)" );
        }

        // Display input latency (from cache)
        QString inDeviceId = audioInputDevice_->currentData().toString();
        uint32_t cachedInLatency = SSettings::instance().audioInputLatencyFrames( inDeviceId );
        if( cachedInLatency > 0 ) {
            // Estimate sample rate for display (use 48kHz if unknown)
            uint32_t sampleRate = 48000;
            if( backend ) sampleRate = backend->getConfig().sampleRate;
            double ms = static_cast<double>(cachedInLatency) / sampleRate * 1000.0;
            inputLatencyLabel_->setText( QString::asprintf( "~%.1f ms (%u frames)", ms, cachedInLatency ) );
        } else {
            inputLatencyLabel_->setText( "(not yet measured)" );
        }

        // Load available buffer sizes
        if( backend ) {
            bufferSizeCombo_->clear();
            std::vector<uint32_t> sizes = backend->getAvailableBufferSizes();
            if( sizes.empty() ) {
                bufferSizeCombo_->addItem( QString::number( backend->getConfig().bufferFrames )
                                          + " frames (device-managed)" );
                bufferSizeCombo_->setEnabled( false );
            } else {
                for( uint32_t size : sizes ) {
                    bufferSizeCombo_->addItem( QString::number( size ) + " frames", size );
                }
                uint32_t current = backend->getConfig().bufferFrames;
                int idx = -1;
                for( int k = 0; k < bufferSizeCombo_->count(); ++k ) {
                    if( bufferSizeCombo_->itemData( k ).toUInt() == current ) {
                        idx = k;
                        break;
                    }
                }
                if( idx >= 0 ) bufferSizeCombo_->setCurrentIndex( idx );
                bufferSizeCombo_->setEnabled( true );
            }
        }

    } else {
        outputLatencyLabel_->setText( "(not available)" );
        inputLatencyLabel_->setText( "(not available)" );
        bufferSizeCombo_->setEnabled( false );
    }

    // The panel button is shown only for a backend that HAS a panel. There is
    // no "does it?" query that does not open one, so the id prefix is the
    // test: `asio:` has one, everything else does not. A driver that turns out
    // to have none answers ASE_NotPresent and the click is a no-op with a log
    // line, which is the honest outcome for a question only the driver can
    // answer.
    if( driverPanelBtn_ ) {
        const QString outId = audioDevice_->currentData().toString();
        const bool isAsio = outId.startsWith( QStringLiteral( "asio:" ),
                                              Qt::CaseInsensitive );
        driverPanelBtn_->setVisible( isAsio );
        driverPanelBtn_->setEnabled( isAsio );
    }
    // Every reload re-remembers (the driver panel's re-read included): what
    // a reload shows is what the device or the settings hold, not an edit.
    rememberShown( { audioDevice_, audioInputDevice_, recordingOffsetMs_,
                     metronomeLevel_, countInBars_, preRollBars_,
                     constrainDelayComp_, bufferSizeCombo_, loopbackInput_ } );
}

namespace {

// ONE PASS on the selected devices, listening on input `channel` (QBX-457):
// what the button runs and what pressMeasureLoopback() runs. FRESH device
// objects rather than the app's. On ASIO the registry hands back the same
// underlying driver anyway (proposal 35), so this measures the device the
// user actually selected without disturbing whatever the speaker is holding.
//
// ONLY THE CHOSEN INPUT IS REQUESTED: `requestChannels( 1 << channel )`, so a
// 16-input interface opens one input for the run rather than sixteen (the
// stream stays `channel + 1` wide, bit n == input n, devices'
// asio_channels.h, but only the requested input is converted). `*listened`
// and `*mask` are the very values handed to the runner and to
// requestChannels(), for describeAudioPage().
audio::LoopbackRun runLoopbackOn( const QString &outId, const QString &inId,
                                  std::uint32_t channel, std::uint32_t *listened,
                                  std::uint64_t *mask, QString *openError )
{
    audio::LoopbackRun r;
    std::unique_ptr<audio::AudioBackend> be = audio::createAudioBackend();
    std::unique_ptr<audio::AudioInput>   in = audio::createAudioInput();
    if( !be || !in ) {
        *openError = QStringLiteral( "No audio backend is available." );
        return r;
    }

    audio::LoopbackRunParams p;
    p.outputDeviceId   = outId.toStdString();
    p.inputDeviceId    = inId.toStdString();
    p.inputChannel     = channel;
    p.inputChannelMask = std::uint64_t( 1 ) << channel;
    // What describeAudioPage() reports is what the RUN was given, not what
    // the picker shows.
    *listened = p.inputChannel;
    *mask     = p.inputChannelMask;
    TW_LOGI( "record", "loopback: listening on input %u of '%s' (requested mask 0x%llx)",
             channel + 1, p.inputDeviceId.c_str(),
             (unsigned long long) p.inputChannelMask );

    in->requestChannels( p.inputChannelMask );
    if( in->openDevice( p.inputDeviceId, 0 ) != 0 ) {
        *openError = QString( "The input device would not open:\n%1" )
                         .arg( QString::fromUtf8( in->errorMessage() ) );
        return r;
    }
    if( be->openDevice( p.outputDeviceId, 0 ) != 0 ) {
        in->closeDevice();
        *openError = QStringLiteral( "The output device would not open." );
        return r;
    }

    r = audio::runLoopback( be.get(), in.get(), p );

    be->closeDevice();
    in->closeDevice();
    return r;
}

// describeAudioPage()'s account of one pass.
QString describeLoopbackRun( const audio::LoopbackRun &r, std::uint32_t channel,
                             std::uint64_t mask, const QString &openError )
{
    if( !openError.isEmpty() )
        return QStringLiteral( "measured=error|why=%1" )
                   .arg( QString( openError ).replace( QLatin1Char( '\n' ),
                                                       QLatin1Char( ' ' ) ) );
    return QStringLiteral( "measured=%1|measuredInput=%2|requestedMask=0x%3"
                           "|roundTripFrames=%4|why=%5" )
        .arg( r.result.found ? QStringLiteral( "found" ) : QStringLiteral( "refused" ) )
        .arg( channel + 1 )
        .arg( QString::number( (qulonglong) mask, 16 ) )
        .arg( (qlonglong) r.result.roundTripFrames )
        .arg( QString::fromStdString( r.error ) );
}

}  // namespace

QString SOptionsDialog::loopbackRefusal() const
{
    const QString outId = audioDevice_->currentData().toString();
    const QString inId  = audioInputDevice_->currentData().toString();

    // ONE DEVICE FOR BOTH DIRECTIONS, and this is not fussiness. The
    // measurement counts frames from each stream's OWN start, so if the two
    // streams started at different moments the difference carries that skew
    // and is not a latency at all. On a full-duplex ASIO driver one callback
    // serves both directions, so the two counters share an origin by
    // construction; two separate endpoints do not. The runner refuses it as
    // well — this check exists only so the refusal arrives as a sentence
    // rather than as a failed run.
    if( outId.isEmpty() || outId != inId )
        return QStringLiteral(
            "This measurement needs ONE device selected for BOTH the output and "
            "the input.\n\n"
            "It counts frames from each stream's own start, so two separately "
            "started streams would contribute the gap between their start times "
            "as if it were latency. A full-duplex ASIO driver serves both "
            "directions from one callback, which is what makes the two counts "
            "comparable." );

    // Not while the transport owns the devices: the run starts and stops them.
    if( SApplication::app().isPlaying() || SApplication::app().isRecordingActive() )
        return QStringLiteral( "Stop playback and recording first — the measurement "
                               "needs to start and stop the device itself." );
    return QString();
}

void SOptionsDialog::fillLoopbackInputs()
{
    if( !loopbackInput_ || !audioInputDevice_ ) return;
    const int idx = audioInputDevice_->currentIndex();
    const QString id = audioInputDevice_->currentData().toString();
    // The count the input combo already knows (listDevices(), or the probe
    // onAudioInputDeviceSelected ran). Unknown -- "System default", an ASIO
    // driver that would not open -- offers input 1, what the measurement
    // always listened on. 64 at most: the channel MASK is 64 bits wide.
    uint32_t n = idx >= 0 ? audioInputDevice_->itemData( idx, Qt::UserRole + 1 ).toUInt()
                          : 0u;
    if( n == 0 ) n = 1;
    if( n > 64 ) n = 64;
    int want = SSettings::instance().loopbackInputChannel( id );
    if( want < 0 || want >= (int) n ) want = 0;

    const QSignalBlocker block( loopbackInput_ );
    loopbackInput_->clear();
    for( uint32_t c = 0; c < n; ++c )
        loopbackInput_->addItem( QStringLiteral( "Input %1" ).arg( c + 1 ), (int) c );
    loopbackInput_->setCurrentIndex( want );
    // What a device switch shows is what the settings hold for that device,
    // not an edit: OK must not write input 1 over a stored input this device
    // cannot show today (servicesui inv. 15).
    rememberShown( { loopbackInput_ } );
}

void SOptionsDialog::onMeasureLoopback()
{
    const QString refusal = loopbackRefusal();
    if( !refusal.isEmpty() ) {
        QMessageBox::information( this, "Measure round trip", refusal );
        return;
    }

    const std::uint32_t channel =
        loopbackInput_ ? (std::uint32_t) qMax( 0, loopbackInput_->currentData().toInt() ) : 0u;
    if( QMessageBox::question(
            this, "Measure round trip",
            QString( "Connect a cable from an OUTPUT of this device to INPUT %1, "
                     "then continue.\n\n"
                     "A short click will be played. The app will be unresponsive "
                     "for about three seconds.\n\n"
                     "Nothing is changed without your say-so: the result is shown "
                     "first." ).arg( channel + 1 ),
            QMessageBox::Ok | QMessageBox::Cancel ) != QMessageBox::Ok )
        return;

    // The run BLOCKS for the capture window plus the driver's start-up (~0.5 s
    // on the hardware this was built against). A wait cursor is the honest
    // signal; a progress dialog would not repaint anyway, because nothing
    // returns to the event loop until the pass is done.
    QString openError;
    std::uint64_t mask = 0;
    std::uint32_t listened = channel;
    QApplication::setOverrideCursor( Qt::WaitCursor );
    const audio::LoopbackRun r =
        runLoopbackOn( audioDevice_->currentData().toString(),
                       audioInputDevice_->currentData().toString(), channel, &listened,
                       &mask, &openError );
    QApplication::restoreOverrideCursor();
    lastLoopback_ = describeLoopbackRun( r, listened, mask, openError );

    if( !openError.isEmpty() ) {
        QMessageBox::warning( this, "Measure round trip", openError );
        return;
    }

    if( !r.result.found ) {
        QString why = QString::fromStdString( r.error );
        if( why.isEmpty() ) why = "No probe was found in the capture.";
        QMessageBox::warning(
            this, "Measure round trip",
            why + "\n\n" +
                QString::fromUtf8( audio::loopbackLevelAdvice(
                    audio::loopbackLevelOf( r.result ) ) ) );
        return;
    }

    const double offerMs = r.suggestedOffsetMs();
    const audio::LoopbackLevel level = audio::loopbackLevelOf( r.result );

    QString body =
        QString( "Round trip: %1 frames (%2 ms)\n"
                 "The driver reports %3 out + %4 in = %5 frames.\n\n"
                 "Residual it did NOT report: %6 ms." )
            .arg( (qlonglong) r.result.roundTripFrames )
            .arg( audio::loopbackMs( r.result.roundTripFrames, r.sampleRate ), 0, 'f', 2 )
            .arg( r.reportedOutputFrames )
            .arg( r.reportedInputFrames )
            .arg( r.reportedOutputFrames + r.reportedInputFrames )
            .arg( offerMs, 0, 'f', 2 );

    // A WEAK return is reported even though the measurement SUCCEEDED. The
    // first real measurement on hardware passed at 1.5x the refusal floor —
    // correct, but one gain step away from being refused — and a user deciding
    // whether to trust a number deserves to know that.
    if( level != audio::LoopbackLevel::Good )
        body += QString( "\n\nNote: %1." )
                    .arg( QString::fromUtf8( audio::loopbackLevelAdvice( level ) ) );

    body += QString( "\n\nSet the recording offset to %1 ms?" )
                .arg( offerMs, 0, 'f', 0 );

    // IT PROPOSES; THE USER DISPOSES. And even "Yes" only fills the spin box —
    // the value is not written until the dialog itself is applied, so there
    // are two deliberate steps between a measurement and a timing constant
    // that shifts every take recorded afterwards.
    if( QMessageBox::question( this, "Measure round trip", body,
                               QMessageBox::Yes | QMessageBox::No ) == QMessageBox::Yes ) {
        if( recordingOffsetMs_ )
            recordingOffsetMs_->setValue( (int) qRound( offerMs ) );
    }
}

void SOptionsDialog::onAudioInputDeviceSelected( int index )
{
    if( index < 0 || !audioInputDevice_ ) return;
    // Already known — either a WASAPI endpoint (listDevices() reads its mix
    // format for free) or an ASIO device this dialog probed before. Nothing to
    // open.
    if( audioInputDevice_->itemData( index, Qt::UserRole + 1 ).toUInt() > 0 ) return;

    const QString id = audioInputDevice_->currentData().toString();
    if( id.isEmpty() || id == QStringLiteral( "default" ) ) return;

    // Opening an ASIO driver just to learn its channel count can briefly
    // block (driver init, occasionally a splash screen) — acceptable HERE,
    // a deliberate "configure this device" gesture in a modal settings
    // dialog, and never from the arm button's context menu, which can appear
    // mid-session during playback or recording.
    QApplication::setOverrideCursor( Qt::WaitCursor );
    std::unique_ptr<audio::AudioInput> probe = audio::createAudioInput();
    uint32_t channels = 0;
    // Rate 0 == "no preference": this is counting channels, and a non-zero
    // preferredRate makes an ASIO driver SET its rate. deviceInputChannels()
    // rather than getConfig().channels, which is the width as OPENED — one
    // channel on ASIO until something demands more.
    if( probe && probe->openDevice( id.toStdString(), 0 ) == 0 )
        channels = probe->deviceInputChannels();
    QApplication::restoreOverrideCursor();
    if( channels == 0 ) return;   // driver refused to open; leave it unmarked

    SSettings::instance().setAudioInputChannelCount( id, channels );
    audioInputDevice_->setItemData( index, channels, Qt::UserRole + 1 );
    audioInputDevice_->setItemText( index,
        QStringLiteral( "%1 (%2 ch)" ).arg( audioInputDevice_->itemText( index ) )
                                       .arg( channels ) );
}

void SOptionsDialog::onOpenDriverPanel()
{
    // THE PANEL FOLLOWS THE SELECTION, NOT WHATEVER HAPPENS TO BE OPEN
    // (QBX-329, first found and fixed in acf7cbde, which never reached main).
    // The button's visibility follows the COMBO (loadAudioPage), but this used
    // to ask `twSpeaker::getBackend()->openControlPanel()`: the backend the
    // dispatcher last ROUTED. A device change takes effect on the next Play,
    // so selecting an ASIO driver and pressing this before playing asked the
    // WASAPI backend, which rightly answered "no panel" for a driver that has
    // one. Any Options control acting on "the audio device" must say which it
    // means, the one SELECTED or the one OPEN; this one means the selected one,
    // exactly as onMeasureLoopback() does.
    const QString outId = audioDevice_->currentData().toString();

    if( !outId.startsWith( QStringLiteral( "asio:" ), Qt::CaseInsensitive ) ) {
        QMessageBox::information(
            this, "Driver Control Panel",
            "This device has no driver control panel of its own.\n\n"
            "A shared-mode endpoint is configured in the system's own Sound "
            "settings, not by the application." );
        return;
    }

    // A FRESH backend opened on the selected id, as the loopback measurement
    // does. On ASIO that is free: the registry hands back the same underlying
    // driver the speaker may already hold (proposal 35), so this shows the
    // panel of the driver the user picked, without waiting for a Play and
    // without disturbing the speaker. Rate 0 == no preference: a rate here is
    // an instruction, and ASIO would SET it (QBX-296).
    std::unique_ptr<audio::AudioBackend> be = audio::createAudioBackend();
    if( !be || be->openDevice( outId.toStdString(), 0 ) != 0 ) {
        QMessageBox::warning(
            this, "Driver Control Panel",
            "That device would not open, so it has no panel to show.\n\n"
            "Another application may be holding the driver; ASIO allows only "
            "one at a time." );
        return;
    }

    // BLOCKS for as long as the user leaves the driver's window open. That is
    // the driver's call being modal, not a choice here; every host behaves
    // this way.
    const int rc = be->openControlPanel();
    be->closeDevice();
    if( rc != 0 ) {
        QMessageBox::information(
            this, "Driver Control Panel",
            "This driver does not offer a control panel." );
        return;
    }

    // Re-read: the whole point of the panel on a fixed-buffer driver is that
    // the number it shows is the one that just changed.
    loadAudioPage();
}

void SOptionsDialog::applyAudioPage()
{
    // Save output device
    // The dialog shows the device the speaker RUNS, which is not the stored
    // one when that is missing; an untouched combo therefore never replaces
    // the stored choice with the fallback (QBX-365).
    QString id = audioDevice_->currentData().toString();
    if( !id.isEmpty() && edited( audioDevice_ ) ) {
        // ONE route for the dialog and the `set-output-device` verb (QBX-387):
        // the failure notice, the speaker, and the live lane's re-open on the
        // new device when a track is armed.
        SApplication::app().applyOutputDevice( id );
        SSettings::instance().setAudioDeviceId( id );
    }

    // Save input device
    QString inId = audioInputDevice_->currentData().toString();
    const bool inputEdited = edited( audioInputDevice_ );
    if( !inId.isEmpty() && recordingOffsetMs_ && edited( recordingOffsetMs_ ) ) {
        // Written against the device the combo NOW names, so changing both in
        // one visit stores the offset for the device it was typed for.
        SSettings::instance().setRecordingOffsetMs(
            inId, (double) recordingOffsetMs_->value() );
    }
    // QBX-457: the loopback input, stored for the device the combo NOW names
    // (as the offset above is) and only when the picker was changed. A device
    // switch re-fills the picker with that device's stored input and is not
    // an edit (fillLoopbackInputs).
    if( !inId.isEmpty() && loopbackInput_ && edited( loopbackInput_ ) )
        SSettings::instance().setLoopbackInputChannel(
            inId, loopbackInput_->currentData().toInt() );
    if( !inId.isEmpty() && inputEdited ) {
        const bool moved = SSettings::instance().audioInputDeviceId() != inId;
        SSettings::instance().setAudioInputDeviceId( inId );
        // A DEVICE CHANGE is a live-plan rebuild trigger (proposal 21 design
        // section 3): a track whose trackInput names no device follows this
        // setting, and the monitor has to re-open the input for it. Nothing
        // else in the app is watching this key.
        if( moved ) SApplication::app().liveLanesChanged();
    }

    // Transport polish (proposal 21 L5). The level is a plan-rebuild trigger,
    // and it arrives through the plan SIGNATURE the demand tick compares
    // (SLiveMonitor::planSignature) rather than through a signal - the same
    // arrangement a fader move uses.
    if( edited( metronomeLevel_ ) )
        SSettings::instance().setValue( SOpt::MetronomeLevel,
                                        metronomeLevel_->value() / 100.0 );
    if( edited( countInBars_ ) )
        SSettings::instance().setValue( SOpt::CountInBars, countInBars_->value() );
    if( edited( preRollBars_ ) )
        SSettings::instance().setValue( SOpt::PreRollBars, preRollBars_->value() );
    // Proposal 60 M10: a live-plan input (it moves the backing delay); the
    // monitor re-asks it through the plan signature, and is told at once.
    if( edited( constrainDelayComp_ ) ) {
        SSettings::instance().setValue( SOpt::ConstrainDelayCompensation,
                                        constrainDelayComp_->isChecked() );
        SApplication::app().liveLanesChanged();
    }

    // Apply buffer size change (if supported)
    if( auto spk = SApplication::app().getSpeaker() ) {
        audio::AudioBackend *backend = spk->getBackend();
        if( backend && edited( bufferSizeCombo_ ) && bufferSizeCombo_->isEnabled() &&
            bufferSizeCombo_->currentData().toUInt() > 0 ) {
            uint32_t newSize = bufferSizeCombo_->currentData().toUInt();
            uint32_t currentSize = backend->getConfig().bufferFrames;
            if( newSize != currentSize ) {
                // Buffer size can only be changed when not playing
                if( !spk->isPlaying() ) {
                    int rc = backend->setBufferSize( newSize );
                    if( rc != 0 ) {
                        qWarning( "Failed to change buffer size to %u frames", newSize );
                    }
                } else {
                    qWarning( "Cannot change buffer size while playing. Stop playback and try again." );
                }
            }
        }
    }
}

void SOptionsDialog::apply()
{
    applyMousePage();
    applyEventEditorPage();
    applyAudioPage();
    applyMidiPage();
    applyLogPage();
    applyPluginsPage();
    applyMixingPage();
    applyRecordingPage();
}

// ------------------------------------------------------------- Mixing page
// QBX-256. What SOLO is applied across. Worded as a BEHAVIOUR and not as the
// scope's name: "arrangement" and "global" are what the INI stores and what
// ssolorules.h branches on, and neither tells a user what they will hear.

QWidget *SOptionsDialog::buildMixingPage()
{
    QWidget *page = new QWidget;
    QFormLayout *form = new QFormLayout( page );

    soloScope_ = new QComboBox;
    soloScope_->addItem( "the whole project", "global" );
    soloScope_->addItem( "only the arrangement it lives in", "arrangement" );
    soloScope_->setToolTip(
        "Solo a lane inside a sub-arrangement and the whole project goes "
        "quiet except that lane, which is what the button means when you "
        "hit it to fine-tune one sound. The other setting keeps a solo "
        "inside the arrangement that holds it, so the rest of the "
        "arrangement you placed it in keeps playing." );
    form->addRow( "Solo affects:", soloScope_ );

    // QBX-260. Worded as the BEHAVIOUR, like the row above: "armed-only" and
    // "any" are what the INI stores and what computeClosure branches on, and
    // neither tells a user what their microphone is about to do.
    monitorArming_ = new QComboBox;
    monitorArming_->addItem( "only tracks that are record-armed", "armed-only" );
    monitorArming_->addItem( "any track whose monitor is on", "any" );
    monitorArming_->setToolTip(
        "A track's monitor setting normally says what it will do once you "
        "arm it for recording, so nothing listens to an input, takes an "
        "instrument live or stops playing its own clips until you arm. The "
        "other setting lets monitor \"on\" alone put a track live, which is "
        "the older behaviour." );
    form->addRow( "Monitor:", monitorArming_ );

    // QBX-136 (the author's convention `master-strip-side-option`). The mixer
    // PANE only: the arranger's track list and the timeline's mixer view keep
    // their own order, so the label names the pane.
    masterSide_ = new QComboBox;
    masterSide_->addItem( "on the right, after the tracks", "right" );
    masterSide_->addItem( "on the left, before the tracks", "left" );
    masterSide_->setToolTip(
        "Where the mixer pane shows the master strip. It stays in place "
        "while the other strips scroll, on either side." );
    form->addRow( "Master strip in the mixer:", masterSide_ );

    loadMixingPage();
    return page;
}

void SOptionsDialog::loadMixingPage()
{
    SSettings &s = SSettings::instance();
    selectByData( soloScope_,
        s.value( SOpt::SoloScope, SOpt::def( SOpt::SoloScope ) ).toString() );
    selectByData( monitorArming_,
        s.value( SOpt::MonitorArming,
                 SOpt::def( SOpt::MonitorArming ) ).toString() );
    // An unrecognised side (a newer build's, from the roaming vault) leaves
    // the combo on "right"; untouched, OK does not write it back (QBX-365).
    selectByData( masterSide_,
        s.value( SOpt::MixerMasterSide,
                 SOpt::def( SOpt::MixerMasterSide ) ).toString() );
    rememberShown( { soloScope_, monitorArming_, masterSide_ } );
}

void SOptionsDialog::applyMixingPage()
{
    // The write is all this does: SApplication watches SSettings::changed for
    // this key and pushes the scope onto the project, so the setting is live
    // and there is exactly one place that converts the string (QBX-256).
    //
    // A solo scope this build does not offer (a newer build's, from the
    // roaming vault) leaves the combo on its fallback; untouched, it is not
    // written back (QBX-365).
    if( edited( soloScope_ ) )
        SSettings::instance().setValue( SOpt::SoloScope,
                                        soloScope_->currentData().toString() );
    // Same shape (QBX-260): the write is all this does, and SApplication
    // watches SSettings::changed for the key and refreshes the live set.
    if( edited( monitorArming_ ) )
        SSettings::instance().setValue( SOpt::MonitorArming,
                                        monitorArming_->currentData().toString() );
    // Same shape (QBX-136): every SMixerPane watches SSettings::changed for
    // the key and moves its master column, so an open pane follows at once.
    if( edited( masterSide_ ) )
        SSettings::instance().setValue( SOpt::MixerMasterSide,
                                        masterSide_->currentData().toString() );
}

QString SOptionsDialog::setMixingControl( const QString &field,
                                          const QString &value )
{
    QComboBox *combo = nullptr;
    if( field == QLatin1String( "masterSide" ) ) combo = masterSide_;
    if( !combo ) return QStringLiteral( "no Mixing control named '%1'" ).arg( field );
    const int i = combo->findData( value );
    if( i < 0 ) return QStringLiteral( "%1 offers no '%2'" ).arg( field, value );
    combo->setCurrentIndex( i );
    return QString();
}

QString SOptionsDialog::describePluginsPage() const
{
    return QStringLiteral( "stateMarkDebounceMs=" )
         + ( pluginStateMarkDebounceMs_
                 ? QString::number( pluginStateMarkDebounceMs_->value() )
                 : QStringLiteral( "?" ) );
}

QString SOptionsDialog::setPluginsControl( const QString &field, const QString &value )
{
    if( field != QLatin1String( "stateMarkDebounceMs" ) || !pluginStateMarkDebounceMs_ )
        return QStringLiteral( "no Plugins control named '%1'" ).arg( field );
    bool ok = false;
    const int v = value.toInt( &ok );
    if( !ok || v < pluginStateMarkDebounceMs_->minimum() ||
        v > pluginStateMarkDebounceMs_->maximum() )
        return QStringLiteral( "%1 offers no '%2' (%3..%4)" )
            .arg( field, value )
            .arg( pluginStateMarkDebounceMs_->minimum() )
            .arg( pluginStateMarkDebounceMs_->maximum() );
    pluginStateMarkDebounceMs_->setValue( v );
    return QString();
}

QString SOptionsDialog::describeMixingPage() const
{
    // APPENDED, never inserted: assert-mixing-options matches substrings and
    // four committed cases carry `soloScope=`.
    return QStringLiteral( "soloScope=" )
         + ( soloScope_ ? soloScope_->currentData().toString()
                        : QStringLiteral( "?" ) )
         + QStringLiteral( "|monitorArming=" )
         + ( monitorArming_ ? monitorArming_->currentData().toString()
                            : QStringLiteral( "?" ) )
         + QStringLiteral( "|masterSide=" )
         + ( masterSide_ ? masterSide_->currentData().toString()
                         : QStringLiteral( "?" ) );
}

// ---------------------------------------------------------- Recording page
// QBX-192. Plan 53's four per-user settings, which until now had an SOpt key
// and a documented default and no control anywhere. Two are SEEDS -- what a
// NEW project starts with -- and say so in their label, because a label that
// read "Auto-fade" would promise to change the open project and would not do
// it (D3a (a): a project's own auto-fade is a per-song property, and its
// control is QBX-326's Project settings surface, never this per-user page).
// The other two are preferences P6 (QBX-184) reads when a take stops.
//
// The combos SHOW plan 53's words and STORE the INI's. For the record mode
// the two differ -- the INI's `new-take` is plan 53's `takes`, a mapping
// srecordmodeseed.cpp owns -- and a combo that showed the INI spelling would
// teach users a word the rest of the product no longer uses, while one that
// stored plan 53's would write a spelling the MIDI recorder does not read.

namespace {

// Select the item whose DATA is `value`. A value the combo does not offer --
// an INI edited by hand, or a spelling a later build added -- is KEPT as an
// extra item rather than silently replaced by the first one, so opening the
// dialog and pressing Apply cannot rewrite a preference the user never
// touched (the "a restore must not write" rule).
// How many items a Recording combo offers BY CONSTRUCTION, stored on it when
// it is built, so the test seam can tell those from one selectOrKeep() added.
constexpr const char *kOffered = "qbxOfferedItems";

void selectOrKeep( QComboBox *c, const QString &value )
{
    int i = c->findData( value );
    if( i < 0 ) {
        c->addItem( QStringLiteral( "%1 (from smaragd.ini)" ).arg( value ), value );
        i = c->count() - 1;
    }
    c->setCurrentIndex( i );
}

} // namespace

QWidget *SOptionsDialog::buildRecordingPage()
{
    QWidget *page = new QWidget;
    recordingPage_ = page;
    QFormLayout *form = new QFormLayout( page );

    autoFadeMs_ = new QDoubleSpinBox;
    autoFadeMs_->setRange( 0.0, 100.0 );
    autoFadeMs_->setDecimals( 1 );
    autoFadeMs_->setSingleStep( 0.5 );
    autoFadeMs_->setSuffix( QStringLiteral( " ms" ) );
    autoFadeMs_->setSpecialValueText( QStringLiteral( "off" ) );   // shown at 0
    autoFadeMs_->setToolTip(
        "How long the automatic fade at every clip edge is in a project you "
        "create from now on. It removes the click a hard edge makes. The "
        "project you have open, and every project you saved before, keep "
        "their own value. 0 means new projects have no auto-fade." );
    form->addRow( "Auto-fade for new projects:", autoFadeMs_ );

    recordMode_ = new QComboBox;
    recordMode_->addItem( "Takes", "new-take" );
    // QBX-170: the transport selector's "Use as default for new projects" can
    // store `takes-split`, so the page offers it too, under the Project
    // Settings dialog's label, rather than showing it "(from smaragd.ini)".
    recordMode_->addItem( "Takes, split at the punch", "takes-split" );
    recordMode_->addItem( "Overdub", "overdub" );
    recordMode_->addItem( "Replace", "replace" );
    recordMode_->setToolTip(
        "The record mode a project you create from now on starts in. Takes "
        "keeps every pass as a take you can go back to; Overdub adds to what "
        "is there; Replace records over it. Each project then keeps its own "
        "mode." );
    form->addRow( "Record mode for new projects:", recordMode_ );

    locatorAfterRecord_ = new QComboBox;
    locatorAfterRecord_->addItem( "Return to where the take started", "return" );
    locatorAfterRecord_->addItem( "Stay where the take stopped", "stay" );
    locatorAfterRecord_->setToolTip(
        "Where the playhead goes when you stop recording: back to the start "
        "of the take, ready to hear it, or left where you stopped, ready to "
        "punch in the next phrase." );
    form->addRow( "Locator after a take:", locatorAfterRecord_ );

    expandOnLanding_ = new QComboBox;
    expandOnLanding_->addItem( "Never", "never" );
    expandOnLanding_->addItem( "Tracks that got a take", "landing" );
    expandOnLanding_->addItem( "Every armed track", "armed" );
    expandOnLanding_->setToolTip(
        "Whether a track's take lanes open by themselves when a recording "
        "lands on it, so you can see the take you just made. Only up to two "
        "tracks open; when a take lands on more, the lanes stay as they are "
        "and the status bar says so." );
    form->addRow( "Expand take lanes on landing:", expandOnLanding_ );

    // QBX-472. Read at each edit, never pushed: changing it changes no take
    // that is already trimmed or extended (shell inv. 110).
    extendReveals_ = new QComboBox;
    extendReveals_->addItem( "Each lane's own earlier material", "material" );
    extendReveals_->addItem( "Silence", "silence" );
    extendReveals_->setToolTip(
        "What you see and hear when you drag a take group's edge outward. "
        "Earlier material shows what each lane's recording holds just before "
        "(or after) it, as far as the recording goes. Silence keeps each lane "
        "to what was recorded for it, so the new region stays empty. It "
        "applies to the edits you make from now on; takes you have already "
        "edited keep what they show." );
    form->addRow( "Extending a take group reveals:", extendReveals_ );

    // QBX-141. The one LIVE control on this page: a track whose monitor mode
    // is Default follows it at once, armed or not (shell inv. 99).
    defaultMonitorMode_ = new QComboBox;
    defaultMonitorMode_->addItem( "Auto (tape machine)", "auto" );
    defaultMonitorMode_->addItem( "On", "on" );
    defaultMonitorMode_->addItem( "Off", "off" );
    defaultMonitorMode_->setToolTip(
        "How a track monitors its input when you have not set its monitor by "
        "hand (its monitor shows Default). Auto hears an audio input while "
        "stopped or recording and the track's own material on Play, and a "
        "MIDI input always, on top of the track's own notes; On always hears "
        "the input; Off never does. Changing it changes every such track at "
        "once, in every project; a track you set by hand keeps its own." );
    form->addRow( "Default track monitoring:", defaultMonitorMode_ );

    for( QComboBox *c : { recordMode_, locatorAfterRecord_, expandOnLanding_,
                          extendReveals_, defaultMonitorMode_ } )
        c->setProperty( kOffered, c->count() );

    loadRecordingPage();
    return page;
}

void SOptionsDialog::loadRecordingPage()
{
    SSettings &s = SSettings::instance();
    autoFadeMs_->setValue(
        s.value( SOpt::AutoFadeMs, SOpt::def( SOpt::AutoFadeMs ) ).toDouble() );
    selectOrKeep( recordMode_,
        s.value( SOpt::MidiRecordMode,
                 SOpt::def( SOpt::MidiRecordMode ) ).toString() );
    selectOrKeep( locatorAfterRecord_,
        s.value( SOpt::LocatorAfterRecord,
                 SOpt::def( SOpt::LocatorAfterRecord ) ).toString() );
    selectOrKeep( expandOnLanding_,
        s.value( SOpt::TakesExpandOnLanding,
                 SOpt::def( SOpt::TakesExpandOnLanding ) ).toString() );
    selectOrKeep( extendReveals_,
        s.value( SOpt::TakesExtendReveals,
                 SOpt::def( SOpt::TakesExtendReveals ) ).toString() );
    selectOrKeep( defaultMonitorMode_,
        s.value( SOpt::DefaultMonitorMode,
                 SOpt::def( SOpt::DefaultMonitorMode ) ).toString() );
    rememberShown( { autoFadeMs_, recordMode_, locatorAfterRecord_,
                     expandOnLanding_, extendReveals_, defaultMonitorMode_ } );
}

void SOptionsDialog::applyRecordingPage()
{
    // The writes are all this does. Only the default monitoring is live, and
    // not here: SApplication hears the key change and re-derives the live
    // lanes (QBX-141, shell inv. 99). The two seeds are
    // read when a project is CREATED (sautofadeseed / srecmodeseed), the
    // MIDI recorder reads the record mode at each record start, and the
    // audio recorder reads the other two when a take stops. So an open
    // project is unchanged by Apply, which is what the labels promise.
    SSettings &s = SSettings::instance();
    if( edited( autoFadeMs_ ) )
        s.setValue( SOpt::AutoFadeMs, autoFadeMs_->value() );
    if( edited( recordMode_ ) )
        s.setValue( SOpt::MidiRecordMode, recordMode_->currentData().toString() );
    if( edited( locatorAfterRecord_ ) )
        s.setValue( SOpt::LocatorAfterRecord,
                    locatorAfterRecord_->currentData().toString() );
    if( edited( expandOnLanding_ ) )
        s.setValue( SOpt::TakesExpandOnLanding,
                    expandOnLanding_->currentData().toString() );
    if( edited( extendReveals_ ) )
        s.setValue( SOpt::TakesExtendReveals,
                    extendReveals_->currentData().toString() );
    if( edited( defaultMonitorMode_ ) )
        s.setValue( SOpt::DefaultMonitorMode,
                    defaultMonitorMode_->currentData().toString() );
}

QString SOptionsDialog::setRecordingControl( const QString &field,
                                             const QString &value )
{
    QComboBox *combo = nullptr;
    if( field == QLatin1String( "autoFadeMs" ) ) {
        bool ok = false;
        const double ms = value.toDouble( &ok );   // C locale, never strtod
        if( !ok || ms < autoFadeMs_->minimum() || ms > autoFadeMs_->maximum() )
            return QStringLiteral( "autoFadeMs=%1 is not a number in 0..100" )
                .arg( value );
        autoFadeMs_->setValue( ms );
        return QString();
    }
    if( field == QLatin1String( "recordMode" ) )         combo = recordMode_;
    if( field == QLatin1String( "locatorAfterRecord" ) ) combo = locatorAfterRecord_;
    if( field == QLatin1String( "expandOnLanding" ) )    combo = expandOnLanding_;
    if( field == QLatin1String( "extendReveals" ) )      combo = extendReveals_;
    if( field == QLatin1String( "defaultMonitorMode" ) ) combo = defaultMonitorMode_;
    if( !combo ) return QStringLiteral( "no Recording control named '%1'" ).arg( field );
    const int i = combo->findData( value );
    // Only what the combo offers by construction: an item selectOrKeep()
    // added for a hand-edited INI is not one the user can choose to set.
    if( i < 0 || i >= combo->property( kOffered ).toInt() )
        return QStringLiteral( "%1 offers no '%2'" ).arg( field, value );
    combo->setCurrentIndex( i );
    return QString();
}

QString SOptionsDialog::describeRecordingPage() const
{
    auto data = []( const QComboBox *c ) {
        return c ? c->currentData().toString() : QStringLiteral( "?" );
    };
    return QStringLiteral( "autoFadeMs=" )
         + ( autoFadeMs_ ? QString::number( autoFadeMs_->value(), 'f', 1 )
                         : QStringLiteral( "?" ) )
         + QStringLiteral( "|recordMode=" ) + data( recordMode_ )
         + QStringLiteral( "|recordModeShown=" )
         + ( recordMode_ ? recordMode_->currentText() : QStringLiteral( "?" ) )
         + QStringLiteral( "|locatorAfterRecord=" ) + data( locatorAfterRecord_ )
         + QStringLiteral( "|expandOnLanding=" ) + data( expandOnLanding_ )
         + QStringLiteral( "|page=" ) + currentPageName()
         + QStringLiteral( "|treeIndex=" )
         + QString::number( [this] {
               for( int i = 0; i < tree_->topLevelItemCount(); ++i )
                   if( tree_->topLevelItem( i )->text( 0 )
                       == QLatin1String( "Recording" ) )
                       return i;
               return -1;
           }() )
         + QStringLiteral( "|stackIndex=" )
         + QString::number( recordingPage_ ? stack_->indexOf( recordingPage_ ) : -1 )
         // QBX-141, APPENDED LAST.
         + QStringLiteral( "|defaultMonitorMode=" ) + data( defaultMonitorMode_ )
         // QBX-472, APPENDED LAST.
         + QStringLiteral( "|extendReveals=" ) + data( extendReveals_ );
}

// ------------------------------------------------------------ Vault page
// QBX-356, plan 59 V0. Shows the vault folder and lets the user change or
// forget it. Both buttons are LIVE actions, like the Plugins page's "Rescan
// now" and the Media page's Save: the state lives on SVault, not on this
// dialog, so OK / Cancel / Apply touch nothing for this page. Choose opens
// the SAME dialog the first use does (SVaultDialog), and creates nothing
// unless the user confirms there.

QWidget *SOptionsDialog::buildVaultPage()
{
    QWidget *page = new QWidget;
    vaultPage_ = page;
    QVBoxLayout *v = new QVBoxLayout( page );

    vaultStatus_ = new QLabel;
    vaultStatus_->setWordWrap( true );
    vaultStatus_->setTextInteractionFlags( Qt::TextSelectableByMouse );
    v->addWidget( vaultStatus_ );

    vaultId_ = new QLabel;
    vaultId_->setTextInteractionFlags( Qt::TextSelectableByMouse );
    v->addWidget( vaultId_ );

    QHBoxLayout *row = new QHBoxLayout;
    vaultChooseBtn_ = new QPushButton( QStringLiteral( "Choose folder..." ) );
    vaultChooseBtn_->setToolTip(
        "Pick the folder that holds your vault. A folder that already holds a "
        "vault, from another computer, is used as it is; otherwise a new vault "
        "is set up there once you confirm." );
    vaultForgetBtn_ = new QPushButton( QStringLiteral( "Forget" ) );
    vaultForgetBtn_->setToolTip(
        "Stop using this folder as the vault on this computer. The folder and "
        "everything in it stay where they are; choose it again to use it." );
    row->addWidget( vaultChooseBtn_ );
    row->addWidget( vaultForgetBtn_ );
    row->addStretch( 1 );
    v->addLayout( row );
    v->addStretch( 1 );

    connect( vaultChooseBtn_, &QPushButton::clicked, this, [this] {
        SVault &vault = SVault::instance();
        const QString proposal = vault.isPresent() ? vault.root()
                                                   : vault.proposedRoot();
        bool confirmed = false;
        const bool taken = vault.askAndChoose(
            // With no vault yet this IS the first use, so it gets the
            // first-use wording (what a vault is); otherwise just the folder.
            [this, firstUse = !vault.isPresent()]( const QString &p,
                                                   QString *chosen ) {
                return SVaultDialog::ask( this, p, chosen, firstUse );
            },
            proposal, &confirmed );
        if( !taken && confirmed ) SVaultDialog::warnRefused( this, vault.reason() );
        refreshVaultPage();
    } );
    connect( vaultForgetBtn_, &QPushButton::clicked, this, [this] {
        SVault::instance().forget();
        refreshVaultPage();
    } );

    refreshVaultPage();
    return page;
}

void SOptionsDialog::refreshVaultPage()
{
    const SVault &vault = SVault::instance();
    const QString root = QDir::toNativeSeparators( vault.root() );
    QString text;
    switch( vault.state() ) {
    case SVault::State::Absent:
        text = QStringLiteral( "No vault yet. It is set up the first time "
                               "something needs it, or here." );
        break;
    case SVault::State::Disabled:
        text = QStringLiteral( "The vault is switched off for this run "
                               "(SMARAGD_VAULT_DIR=off)." );
        break;
    case SVault::State::Unavailable:
        text = QStringLiteral( "The vault folder %1 cannot be used: %2. "
                               "Nothing is created there until you choose it "
                               "again." ).arg( root, vault.reason() );
        break;
    case SVault::State::Present:
        text = QStringLiteral( "Vault folder: %1" ).arg( root );
        break;
    }
    if( vault.envOwnsLocation() && vault.state() != SVault::State::Disabled )
        text += QStringLiteral( " (Set by SMARAGD_VAULT_DIR for this run.)" );
    vaultStatus_->setText( text );
    vaultId_->setText( vault.isPresent()
                           ? QStringLiteral( "Vault id: %1" ).arg( vault.id() )
                           : QString() );

    // The environment owns the location for this run: a choice made here
    // would be stored and then overruled, so neither button is offered.
    vaultChooseBtn_->setEnabled( !vault.envOwnsLocation() );
    vaultForgetBtn_->setEnabled( !vault.envOwnsLocation()
                                 && vault.state() != SVault::State::Absent );
}

QString SOptionsDialog::describeVaultPage() const
{
    // APPENDED, never inserted: assert-vault-options matches substrings.
    int treeIndex = -1;
    for( int i = 0; i < tree_->topLevelItemCount(); ++i )
        if( tree_->topLevelItem( i )->text( 0 ) == QLatin1String( "Vault" ) )
            treeIndex = i;
    return QStringLiteral( "state=" ) + SVault::stateName( SVault::instance().state() )
         + QStringLiteral( "|shown=" ) + vaultStatus_->text()
         + QStringLiteral( "|idShown=" ) + vaultId_->text()
         + QStringLiteral( "|choose=" ) + ( vaultChooseBtn_->isEnabled() ? "1" : "0" )
         + QStringLiteral( "|forget=" ) + ( vaultForgetBtn_->isEnabled() ? "1" : "0" )
         + QStringLiteral( "|treeIndex=" ) + QString::number( treeIndex )
         + QStringLiteral( "|stackIndex=" )
         + QString::number( vaultPage_ ? stack_->indexOf( vaultPage_ ) : -1 );
}

QString SOptionsDialog::pressVaultButton( const QString &button )
{
    QPushButton *b = nullptr;
    if( button == QLatin1String( "choose" ) ) b = vaultChooseBtn_;
    if( button == QLatin1String( "forget" ) ) b = vaultForgetBtn_;
    if( !b ) return QStringLiteral( "no Vault button named '%1'" ).arg( button );
    // A greyed button does nothing for the mouse, so it does nothing here:
    // QAbstractButton::click() would emit clicked() regardless.
    if( !b->isEnabled() )
        return QStringLiteral( "the %1 button is greyed" ).arg( button );
    b->click();
    return QString();
}

// ---------------------------------------------------------------- Log page

QString SOptionsDialog::describeAudioPage() const
{
    const int idx = audioInputDevice_ ? audioInputDevice_->currentIndex() : -1;
    const uint32_t inChannels =
        idx >= 0 ? audioInputDevice_->itemData( idx, Qt::UserRole + 1 ).toUInt() : 0u;
    return QStringLiteral( "output=%1|input=%2|inputChannels=%3|loopbackInputs=%4"
                           "|loopbackInput=%5|%6" )
        .arg( audioDevice_ ? audioDevice_->currentData().toString() : QString() )
        .arg( audioInputDevice_ ? audioInputDevice_->currentData().toString() : QString() )
        .arg( inChannels )
        .arg( loopbackInput_ ? loopbackInput_->count() : 0 )
        .arg( loopbackInput_ ? loopbackInput_->currentData().toInt() + 1 : 0 )
        .arg( lastLoopback_ );
}

QString SOptionsDialog::setAudioControl( const QString &field, const QString &value )
{
    if( field == QLatin1String( "outputDevice" ) || field == QLatin1String( "inputDevice" ) ) {
        QComboBox *combo = ( field == QLatin1String( "outputDevice" ) ) ? audioDevice_
                                                                        : audioInputDevice_;
        const int i = combo ? combo->findData( value ) : -1;
        if( i < 0 )
            return QStringLiteral( "the %1 combo does not offer '%2'" ).arg( field, value );
        combo->setCurrentIndex( i );
        return QString();
    }
    if( field == QLatin1String( "loopbackInput" ) ) {
        bool ok = false;
        const int n = value.toInt( &ok );
        if( !loopbackInput_ || !ok || n < 1 || n > loopbackInput_->count() )
            return QStringLiteral( "the loopback picker offers inputs 1..%1, not '%2'" )
                .arg( loopbackInput_ ? loopbackInput_->count() : 0 ).arg( value );
        loopbackInput_->setCurrentIndex( n - 1 );
        return QString();
    }
    return QStringLiteral( "no Audio page control '%1'" ).arg( field );
}

QString SOptionsDialog::pressMeasureLoopback()
{
    const QString refusal = loopbackRefusal();
    if( !refusal.isEmpty() ) return refusal;
    const std::uint32_t channel =
        loopbackInput_ ? (std::uint32_t) qMax( 0, loopbackInput_->currentData().toInt() ) : 0u;
    QString openError;
    std::uint64_t mask = 0;
    std::uint32_t listened = channel;
    const audio::LoopbackRun r =
        runLoopbackOn( audioDevice_->currentData().toString(),
                       audioInputDevice_->currentData().toString(), channel, &listened,
                       &mask, &openError );
    lastLoopback_ = describeLoopbackRun( r, listened, mask, openError );
    return QString();
}

QWidget *SOptionsDialog::buildLogPage()
{
    QWidget *page = new QWidget;
    QFormLayout *form = new QFormLayout( page );

    logConsole_ = new QCheckBox( "Also write the log to the console (stderr)" );
    logConsole_->setToolTip(
        "Defaults to on for a debug build and off for a release build. "
        "--log-console / --no-log-console on the command line, and the "
        "SMARAGD_LOG_CONSOLE environment variable, override this." );
    form->addRow( logConsole_ );

    logLevel_ = new QComboBox;
    logLevel_->addItem( "Errors only", "error" );
    logLevel_->addItem( "Warnings",    "warn" );
    logLevel_->addItem( "Info",        "info" );
    logLevel_->addItem( "Debug",       "debug" );
    logLevel_->addItem( "Trace",       "trace" );
    logLevel_->setToolTip( "Records below this level are discarded at the call "
                           "site, so a lower setting also costs less." );
    form->addRow( "Level:", logLevel_ );

    logCapacity_ = new QSpinBox;
    logCapacity_->setRange( 1000, 5000000 );
    logCapacity_->setSingleStep( 10000 );
    logCapacity_->setGroupSeparatorShown( true );
    logCapacity_->setToolTip(
        "How many records the in-memory buffer keeps for the log window. "
        "Memory is only used as records are actually written. Changing this "
        "clears the buffer." );
    form->addRow( "Buffer (records):", logCapacity_ );

    logToFile_ = new QCheckBox( "Write a rotating log file" );
    logToFile_->setToolTip( "smaragd.log next to smaragd.ini, rotated at 8 MB, "
                            "3 backups kept. Takes effect on restart." );
    form->addRow( logToFile_ );

    logPathLabel_ = new QLabel;
    logPathLabel_->setTextInteractionFlags( Qt::TextSelectableByMouse );
    form->addRow( "Folder:", logPathLabel_ );

    loadLogPage();
    return page;
}

void SOptionsDialog::loadLogPage()
{
    SSettings &s = SSettings::instance();
    logConsole_->setChecked(
        s.value( SOpt::LogConsole, SOpt::def( SOpt::LogConsole ) ).toBool() );
    selectByData( logLevel_,
        s.value( SOpt::LogLevel, SOpt::def( SOpt::LogLevel ) ).toString() );
    logCapacity_->setValue(
        s.value( SOpt::LogCapacity, SOpt::def( SOpt::LogCapacity ) ).toInt() );
    logToFile_->setChecked(
        s.value( SOpt::LogToFile, SOpt::def( SOpt::LogToFile ) ).toBool() );
    logPathLabel_->setText( s.configDir() );
    rememberShown( { logConsole_, logLevel_, logCapacity_, logToFile_ } );
}

void SOptionsDialog::applyLogPage()
{
    SSettings &s = SSettings::instance();
    const bool    console = logConsole_->isChecked();
    const QString level   = logLevel_->currentData().toString();
    const int     cap     = logCapacity_->value();

    // Console and level are live — a user turning on Trace to chase something
    // should not have to restart to see it. The file sink is not, because
    // starting or stopping its writer mid-session is not worth the complexity
    // for a setting nobody changes twice. Only an EDITED control is applied
    // live as well as written (QBX-365): an untouched one leaves a run's
    // --log-console / --log-level as the command line set them.
    tw::TwLog &log = tw::TwLog::instance();
    if( edited( logConsole_ ) ) {
        s.setValue( SOpt::LogConsole, console );
        log.setConsole( console );
    }
    if( edited( logLevel_ ) ) {
        s.setValue( SOpt::LogLevel, level );
        if     ( level == "error" ) log.setMinLevel( tw::LogLevel::Error );
        else if( level == "warn"  ) log.setMinLevel( tw::LogLevel::Warn );
        else if( level == "info"  ) log.setMinLevel( tw::LogLevel::Info );
        else if( level == "trace" ) log.setMinLevel( tw::LogLevel::Trace );
        else                        log.setMinLevel( tw::LogLevel::Debug );
    }
    if( edited( logCapacity_ ) ) {
        s.setValue( SOpt::LogCapacity, cap );
        // Resizing copies the ring (it keeps the newest records that fit,
        // QBX-405), so only do it on an actual change.
        if( static_cast<int>( log.capacity() ) != cap ) log.setCapacity( cap );
    }
    if( edited( logToFile_ ) )
        s.setValue( SOpt::LogToFile, logToFile_->isChecked() );
}

// ------------------------------------------------------------ Plugins page
// Proposal 08 M2, AC 1: the search-path list is editable and persisted, the
// scan is cached between startups, and a rescan can be triggered from here.

QWidget *SOptionsDialog::buildPluginsPage()
{
    QWidget     *page = new QWidget;
    QVBoxLayout *v    = new QVBoxLayout( page );

    v->addWidget( new QLabel( "Directories searched for plugins (CLAP), "
                              "including sub-directories:" ) );

    pluginDirs_ = new QListWidget;
    pluginDirs_->setSelectionMode( QAbstractItemView::ExtendedSelection );
    pluginDirs_->setAlternatingRowColors( true );
    pluginDirs_->setToolTip( "A directory that does not exist is skipped, not an "
                             "error — it stays in the list so a plugin installed "
                             "later is found without re-adding it." );
    v->addWidget( pluginDirs_, 1 );

    QPushButton *addBtn = new QPushButton( "Add…" );
    pluginRemoveBtn_    = new QPushButton( "Remove" );
    QPushButton *defBtn = new QPushButton( "Defaults" );
    defBtn->setToolTip( "Restore this platform's standard plugin locations." );

    QHBoxLayout *btns = new QHBoxLayout;
    btns->addWidget( addBtn );
    btns->addWidget( pluginRemoveBtn_ );
    btns->addWidget( defBtn );
    btns->addStretch();
    v->addLayout( btns );

    pluginScanOnStartup_ = new QCheckBox( "Scan for plugins at startup" );
    pluginScanOnStartup_->setToolTip(
        QStringLiteral(
            "The result is cached in plugincache.v<n>.json next to smaragd.ini, "
            "keyed on each module's path, size and modification time — so only "
            "plugins that actually changed are loaded again. The <n> is the "
            "scanner version, so two %1 builds cannot invalidate each other's "
            "cache." )
            .arg( QGuiApplication::applicationDisplayName() ) );
    v->addWidget( pluginScanOnStartup_ );

    // QBX-435 (convention plugin-state-mark-debounced-and-compared).
    {
        QHBoxLayout *debRow = new QHBoxLayout;
        pluginStateMarkDebounceMs_ = new QSpinBox;
        pluginStateMarkDebounceMs_->setRange( 0, 5000 );
        pluginStateMarkDebounceMs_->setSingleStep( 50 );
        pluginStateMarkDebounceMs_->setSuffix( QStringLiteral( " ms" ) );
        pluginStateMarkDebounceMs_->setSpecialValueText( QStringLiteral( "off" ) );  // at 0
        pluginStateMarkDebounceMs_->setToolTip(
            "When a plugin says its own state changed (a preset picked in its "
            "window, an analyzer mode), wait this long after the last such "
            "report, then re-render the plugin's track only if its state "
            "really differs from what is already rendered. Off compares at "
            "once. The project is marked modified immediately either way." );
        debRow->addWidget( new QLabel( "Plugin state changes are compared after:" ) );
        debRow->addWidget( pluginStateMarkDebounceMs_ );
        debRow->addStretch();
        v->addLayout( debRow );
    }

    pluginRescanBtn_ = new QPushButton( "Rescan now" );
    pluginRescanBtn_->setToolTip(
        "Applies the list above and re-probes EVERY module, including ones whose "
        "previous probe crashed or timed out (those are otherwise remembered and "
        "skipped, so one bad plugin does not slow down every launch)." );
    pluginStatusLabel_ = new QLabel;
    pluginStatusLabel_->setWordWrap( true );

    QHBoxLayout *row = new QHBoxLayout;
    row->addWidget( pluginRescanBtn_ );
    row->addWidget( pluginStatusLabel_, 1 );
    v->addLayout( row );

    QObject::connect( addBtn, &QPushButton::clicked,
                      this, &SOptionsDialog::addPluginDir );
    QObject::connect( pluginRemoveBtn_, &QPushButton::clicked,
                      this, &SOptionsDialog::removePluginDirs );
    QObject::connect( defBtn, &QPushButton::clicked,
                      this, &SOptionsDialog::resetPluginDirsToDefaults );
    QObject::connect( pluginRescanBtn_, &QPushButton::clicked,
                      this, &SOptionsDialog::rescanPluginsNow );
    QObject::connect( &SApplication::app(), &SApplication::pluginScanFinished,
                      this, &SOptionsDialog::updatePluginScanStatus );

    // The engine's scanner runs on a worker thread and deliberately does NOT
    // emit Qt signals, so the live progress line is a main-thread poll. It is
    // also what shows a scan already running when this dialog opens.
    pluginStatusTimer_ = new QTimer( this );
    pluginStatusTimer_->setInterval( 400 );
    QObject::connect( pluginStatusTimer_, &QTimer::timeout,
                      this, &SOptionsDialog::updatePluginScanStatus );
    pluginStatusTimer_->start();

    loadPluginsPage();
    return page;
}

void SOptionsDialog::loadPluginsPage()
{
    SSettings &s = SSettings::instance();
    pluginDirs_->clear();
    pluginDirs_->addItems( s.pluginSearchPaths() );
    pluginScanOnStartup_->setChecked( s.pluginScanOnStartup() );
    pluginStateMarkDebounceMs_->setValue( s.pluginStateMarkDebounceMs() );
    updatePluginScanStatus();
    rememberShown( { pluginDirs_, pluginScanOnStartup_, pluginStateMarkDebounceMs_ } );
}

void SOptionsDialog::applyPluginsPage()
{
    QStringList dirs;
    for( int i = 0; i < pluginDirs_->count(); ++i )
        dirs << pluginDirs_->item( i )->text();

    SSettings &s = SSettings::instance();
    if( edited( pluginScanOnStartup_ ) )
        s.setPluginScanOnStartup( pluginScanOnStartup_->isChecked() );
    // Written only when it changed (servicesui inv. 15), like every control.
    if( edited( pluginStateMarkDebounceMs_ ) )
        s.setValue( SOpt::PluginStateMarkDebounceMs, pluginStateMarkDebounceMs_->value() );
    if( !edited( pluginDirs_ ) ) return;
    s.setPluginSearchPaths( dirs );

    // Live: the registry follows the list immediately, so the next scan (from
    // "Rescan now" or the next launch) uses it without a restart.
    SApplication::app().pushPluginSearchPaths();
}

void SOptionsDialog::addPluginDir()
{
    SSettings &s = SSettings::instance();
    const QString start = s.lastDir( "plugins" );
    const QString dir = QFileDialog::getExistingDirectory(
        this, "Add a plugin directory", start );
    if( dir.isEmpty() ) return;

    s.setLastDir( "plugins", dir );

    const QString clean = QDir::cleanPath( dir );
    // Case-insensitively de-duplicated: on Windows the same folder reached two
    // ways would otherwise be scanned twice.
    if( !pluginDirs_->findItems( clean, Qt::MatchFixedString ).isEmpty() ) return;
    pluginDirs_->addItem( clean );
}

void SOptionsDialog::removePluginDirs()
{
    const QList<QListWidgetItem *> sel = pluginDirs_->selectedItems();
    for( QListWidgetItem *it : sel ) delete it;
}

void SOptionsDialog::resetPluginDirsToDefaults()
{
    // Must stay in step with SOpt::def( PluginSearchPaths ) — same formats, same
    // de-duplication, or "restore defaults" would silently mean something else
    // than the shipped default.
    pluginDirs_->clear();
    QStringList dirs;
    for( const char *fmt : { "clap", "vst3" } )
        for( const std::string &d : audio::twPluginSearchPaths::defaults( fmt ) )
            dirs << QString::fromStdString( d );
    dirs.removeDuplicates();
    for( const QString &d : dirs ) pluginDirs_->addItem( d );
}

void SOptionsDialog::rescanPluginsNow()
{
    applyPluginsPage();
    // force = true: this is the user explicitly saying "try again", which is the
    // only thing that clears a remembered failed/timeout record.
    SApplication::app().rescanPlugins( true );
    pluginStatusLabel_->setText( "Scanning…" );
    pluginStatusTimer_->start();
}

void SOptionsDialog::updatePluginScanStatus()
{
    SApplication &app = SApplication::app();
    pluginStatusLabel_->setText( app.pluginScanStatusText() );
    pluginRescanBtn_->setEnabled( !app.isPluginScanActive() );
}

// ---------------------------------------------------------------- Media page
// (proposal 38 GATE 5b, design §C GATE 5.) Mirrors the Plugins page's LIVE
// pattern: Add/Save/Remove/Test connection commit straight through
// SApplication::mediaAccounts() rather than through OK/Apply, because the
// state that matters — the account list, the registered SWebDavMediaSource —
// lives on that long-lived manager. This is also what keeps a testkit verb
// that calls the manager directly and a real button click on the SAME code
// path: `onMediaSaveAccount()` is exactly what `SMediaAccountManager::
// setAccount()` returning false looks like from either caller (AC 13).

QWidget *SOptionsDialog::buildMediaPage()
{
    QWidget     *page = new QWidget;
    QVBoxLayout *v    = new QVBoxLayout( page );

    mediaBackendLabel_ = new QLabel;
    mediaBackendLabel_->setWordWrap( true );
    v->addWidget( mediaBackendLabel_ );

    v->addWidget( new QLabel( "Nextcloud accounts:" ) );
    mediaAccountList_ = new QListWidget;
    mediaAccountList_->setSelectionMode( QAbstractItemView::SingleSelection );
    v->addWidget( mediaAccountList_, 1 );

    QFormLayout *form = new QFormLayout;
    mediaAccountId_ = new QLineEdit;
    mediaAccountId_->setToolTip(
        "A short name for this connection (\"home\", \"band-share\", ...). "
        "Becomes the browser's source id, nextcloud:<this>." );
    form->addRow( "Account id:", mediaAccountId_ );
    mediaUrl_ = new QLineEdit;
    mediaUrl_->setPlaceholderText(
        "https://cloud.example.com/remote.php/dav/files/<username>/" );
    form->addRow( "Server URL:", mediaUrl_ );
    mediaUser_ = new QLineEdit;
    form->addRow( "Username:", mediaUser_ );
    mediaPassword_ = new QLineEdit;
    mediaPassword_->setEchoMode( QLineEdit::Password );
    mediaPassword_->setToolTip(
        "A Nextcloud app password (Settings -> Security -> Devices & sessions -> "
        "Create new app password on the server), not your login password." );
    form->addRow( "App password:", mediaPassword_ );
    v->addLayout( form );

    mediaRemember_ = new QCheckBox( "Remember this password" );
    v->addWidget( mediaRemember_ );

    QHBoxLayout *btns = new QHBoxLayout;
    mediaAddBtn_    = new QPushButton( "Add" );
    mediaSaveBtn_   = new QPushButton( "Save" );
    mediaRemoveBtn_ = new QPushButton( "Remove" );
    mediaTestBtn_   = new QPushButton( "Test connection" );
    btns->addWidget( mediaAddBtn_ );
    btns->addWidget( mediaSaveBtn_ );
    btns->addWidget( mediaRemoveBtn_ );
    btns->addStretch();
    btns->addWidget( mediaTestBtn_ );
    v->addLayout( btns );

    mediaTestResultLabel_ = new QLabel;
    mediaTestResultLabel_->setWordWrap( true );
    v->addWidget( mediaTestResultLabel_ );

    QObject::connect( mediaAccountList_, &QListWidget::currentItemChanged,
                      this, &SOptionsDialog::onMediaAccountSelected );
    QObject::connect( mediaAddBtn_, &QPushButton::clicked,
                      this, &SOptionsDialog::onMediaAddAccount );
    QObject::connect( mediaSaveBtn_, &QPushButton::clicked,
                      this, &SOptionsDialog::onMediaSaveAccount );
    QObject::connect( mediaRemoveBtn_, &QPushButton::clicked,
                      this, &SOptionsDialog::onMediaRemoveAccount );
    QObject::connect( mediaTestBtn_, &QPushButton::clicked,
                      this, &SOptionsDialog::onMediaTestConnection );

    loadMediaPage();
    return page;
}

void SOptionsDialog::refreshMediaAccountList()
{
    const QString wasSelected = mediaAccountId_->text();
    mediaAccountList_->blockSignals( true );
    mediaAccountList_->clear();
    SMediaAccountManager *mgr = SApplication::app().mediaAccounts();
    for( const QString &id : mgr->accountIds() )
        mediaAccountList_->addItem( id );
    mediaAccountList_->blockSignals( false );

    for( int i = 0; i < mediaAccountList_->count(); ++i ) {
        if( mediaAccountList_->item( i )->text() == wasSelected ) {
            mediaAccountList_->setCurrentRow( i );
            return;
        }
    }
}

void SOptionsDialog::clearMediaForm()
{
    mediaAccountId_->clear();
    mediaAccountId_->setEnabled( true );   // an id is only fixed once SAVED
    mediaUrl_->clear();
    mediaUser_->clear();
    mediaPassword_->clear();
    mediaPassword_->setPlaceholderText( QString() );
    mediaRemember_->setChecked( SApplication::app().mediaAccounts()->canRememberPasswords() );
    mediaTestResultLabel_->clear();
}

void SOptionsDialog::loadMediaAccountIntoForm( const QString &accountId )
{
    SMediaAccountManager *mgr = SApplication::app().mediaAccounts();
    const SMediaAccountInfo info = mgr->account( accountId );
    mediaAccountId_->setText( info.accountId );
    mediaAccountId_->setEnabled( false );   // renaming is remove + re-add
    mediaUrl_->setText( info.url );
    mediaUser_->setText( info.user );
    mediaPassword_->clear();   // never re-populated: the secret is never read back into the UI
    // ...which leaves an empty box that looks like a missing password. Say
    // which it is, in the one place the user is looking (Test connection
    // uses the saved one when this is left alone).
    switch( info.passwordStatus ) {
    case SMediaPasswordStatus::Set:
        mediaPassword_->setPlaceholderText( "(saved - type here only to replace it)" );
        break;
    case SMediaPasswordStatus::Undecryptable:
        mediaPassword_->setPlaceholderText( "(the saved password cannot be read here - re-enter it)" );
        break;
    case SMediaPasswordStatus::Unset:
        mediaPassword_->setPlaceholderText( QString() );
        break;
    }
    mediaRemember_->setChecked( info.passwordStatus != SMediaPasswordStatus::Unset );
    mediaRemember_->setEnabled( mgr->canRememberPasswords() );
    mediaTestResultLabel_->clear();
}

void SOptionsDialog::loadMediaPage()
{
    // Re-check for a legacy plaintext password key every time the page loads
    // (AC 17): the real trigger — an app LAUNCH finding one on disk — already
    // ran once at startup, so this is a cheap, harmless re-check that also
    // gives a qxa case a way to observe the migration without restarting the
    // process.
    SMediaAccountManager *mgr = SApplication::app().mediaAccounts();
    mgr->rescanForPlaintextMigration();

    mediaBackendLabel_->setText( mgr->backendDescription() );
    mediaRemember_->setEnabled( mgr->canRememberPasswords() );

    refreshMediaAccountList();
    if( mediaAccountList_->currentItem() == nullptr ) clearMediaForm();
}

void SOptionsDialog::onMediaAccountSelected( QListWidgetItem *current, QListWidgetItem * )
{
    if( !current ) { clearMediaForm(); return; }
    loadMediaAccountIntoForm( current->text() );
}

void SOptionsDialog::onMediaAddAccount()
{
    mediaAccountList_->setCurrentItem( nullptr );
    clearMediaForm();
}

void SOptionsDialog::onMediaSaveAccount()
{
    const QString accountId = mediaAccountId_->text().trimmed();
    if( accountId.isEmpty() ) {
        mediaTestResultLabel_->setText( "An account id is required." );
        return;
    }

    SMediaAccountManager *mgr = SApplication::app().mediaAccounts();
    QString error;
    const bool ok = mgr->setAccount( accountId, mediaUrl_->text().trimmed(),
                                     mediaUser_->text(), mediaPassword_->text(),
                                     mediaRemember_->isChecked(), &error );
    if( !ok ) {
        mediaTestResultLabel_->setText( "Not saved: " + error );
        return;
    }

    mediaTestResultLabel_->setText( "Saved." );
    refreshMediaAccountList();
    for( int i = 0; i < mediaAccountList_->count(); ++i ) {
        if( mediaAccountList_->item( i )->text() == accountId ) {
            mediaAccountList_->setCurrentRow( i );
            break;
        }
    }
}

void SOptionsDialog::onMediaRemoveAccount()
{
    QListWidgetItem *cur = mediaAccountList_->currentItem();
    if( !cur ) return;
    SApplication::app().mediaAccounts()->removeAccount( cur->text() );
    refreshMediaAccountList();
    if( mediaAccountList_->currentItem() == nullptr ) clearMediaForm();
}

void SOptionsDialog::onMediaTestConnection()
{
    SMediaAccountManager *mgr = SApplication::app().mediaAccounts();
    mediaTestResultLabel_->setText( "Testing..." );
    QApplication::processEvents();   // paint "Testing..." before the (bounded) blocking call
    // testAccountConnection(), never testConnection(): the field below is
    // EMPTY after a Save and after picking an account out of the list (the
    // secret is never read back into the UI -- shell CONTRACT inv. 39), so
    // the plain call would send an empty password and report a 401 for an
    // account that browses fine. Empty box + unchanged url/user = test the
    // SAVED credential.
    const QString result = mgr->testAccountConnection( mediaAccountId_->text().trimmed(),
                                                       mediaUrl_->text().trimmed(),
                                                       mediaUser_->text(),
                                                       mediaPassword_->text() );
    mediaTestResultLabel_->setText( result );
}

QString SOptionsDialog::describeMediaPage() const
{
    SMediaAccountManager *mgr = SApplication::app().mediaAccounts();
    QStringList lines;
    // Not really a MEDIA-page fact, but the house pattern for asserting
    // ANYTHING about this dialog off screen is "match a describe*() string"
    // (assert-media-options / assert-midi-options), and this is the
    // cheapest way to make AC-b1's remembered-page round trip assertable
    // without a new verb: `currentPageName()` is already a public accessor.
    lines << QString( "page=%1" ).arg( currentPageName() );
    lines << QString( "backend=%1 canRemember=%2" )
                 .arg( mgr->secretBackendName() )
                 .arg( mgr->canRememberPasswords() ? "yes" : "no" );
    lines << QString( "reason=%1" ).arg( mgr->backendDescription() );
    const QStringList ids = mgr->accountIds();
    lines << QString( "accounts=%1" ).arg( ids.size() );
    for( int i = 0; i < ids.size(); ++i ) {
        const SMediaAccountInfo info = mgr->account( ids.at( i ) );
        QString passwordWord;
        switch( info.passwordStatus ) {
        case SMediaPasswordStatus::Set:            passwordWord = "set"; break;
        case SMediaPasswordStatus::Unset:          passwordWord = "unset"; break;
        case SMediaPasswordStatus::Undecryptable:  passwordWord = "undecryptable"; break;
        }
        // Built by concatenation, not QString(...).arg(...): `accountId`
        // appears twice (acct[]=<id> and source=nextcloud:<id>), and a
        // repeated %n placeholder is exactly the kind of thing arg() chains
        // get subtly wrong.
        lines << QStringLiteral( "  acct[%1]=" ).arg( i ) + info.accountId
                     + QStringLiteral( " url=" ) + info.url
                     + QStringLiteral( " user=" ) + info.user
                     + QStringLiteral( " password=" ) + passwordWord
                     + QStringLiteral( " source=nextcloud:" ) + info.accountId;
    }
    lines << QString( "selected=%1" )
                 .arg( mediaAccountList_->currentItem()
                           ? mediaAccountList_->currentItem()->text() : QString() );
    lines << QString( "form.remember=%1 enabled=%2" )
                 .arg( mediaRemember_->isChecked() ? 1 : 0 )
                 .arg( mediaRemember_->isEnabled() ? 1 : 0 );
    lines << QString( "lastTest=%1" ).arg( mediaTestResultLabel_->text() );
    return lines.join( "\n" );
}

void SOptionsDialog::accept()
{
    apply();
    QDialog::accept();
}

QString SOptionsDialog::currentPageName() const
{
    QTreeWidgetItem *cur = tree_->currentItem();
    return cur ? cur->text( 0 ) : QString();
}

void SOptionsDialog::done( int r )
{
    // "Closing is closing" (AC-b1): QDialog::accept() calls done(Accepted)
    // and the default reject() calls done(Rejected), and Escape / the window
    // close box route through reject() the same way -- so this one override
    // remembers the page whichever of those the user used, with no separate
    // hook needed for each. Written by NAME (see SOpt::OptionsLastPage).
    SSettings::instance().setValue( SOpt::OptionsLastPage, currentPageName() );
    QDialog::done( r );
}
