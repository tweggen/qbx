#include "app/servicesui/sprojectsettingsdialog.h"

#include "app/actions/scompositeaction.h"
#include "app/actions/ssetpropertyaction.h"
#include "app/model/sautofade.h"
#include "app/model/sproject.h"
#include "app/model/sprojectprops.h"
#include "app/shell/sapplication.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QStackedWidget>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace {

// How many items a combo offers BY CONSTRUCTION, stored on it when it is
// built, so the test seam can tell those from one selectOrKeep() added.
constexpr const char *kOffered = "qbxOfferedItems";

// Select the item whose DATA is `value`. A value the combo does not offer --
// a project file edited by hand, a spelling a later build added -- is KEPT as
// an extra item rather than replaced by the first one, so opening the dialog
// and pressing OK cannot rewrite a value the user never touched (the "a
// restore must not write" rule; SOptionsDialog's Recording page does the
// same).
void selectOrKeep( QComboBox *c, const QString &value )
{
    int i = c->findData( value );
    if( i < 0 ) {
        c->addItem( QStringLiteral( "%1 (from the project file)" ).arg( value ), value );
        i = c->count() - 1;
    }
    c->setCurrentIndex( i );
}

QString tf( bool b ) { return b ? QStringLiteral( "true" ) : QStringLiteral( "false" ); }

// The page names, in tree AND stack order.
const char *const kPages[] = { "Playback", "Recording", "Timeline" };

} // namespace

SProjectSettingsDialog::SProjectSettingsDialog( SProject *project, QWidget *parent,
                                                int initialPage )
    : QDialog( parent ), project_( project )
{
    setWindowTitle( tr( "Project Settings" ) );

    tree_ = new QTreeWidget;
    tree_->setHeaderHidden( true );
    tree_->setRootIsDecorated( false );
    tree_->setMaximumWidth( 140 );
    for( const char *p : kPages )
        tree_->addTopLevelItem( new QTreeWidgetItem( QStringList( QString::fromLatin1( p ) ) ) );

    stack_ = new QStackedWidget;
    stack_->addWidget( buildPlaybackPage() );    // index 0
    stack_->addWidget( buildRecordingPage() );   // index 1
    stack_->addWidget( buildTimelinePage() );    // index 2

    QObject::connect( tree_, &QTreeWidget::currentItemChanged,
                      this, [this]( QTreeWidgetItem *cur, QTreeWidgetItem * ) {
        if( cur ) stack_->setCurrentIndex( tree_->indexOfTopLevelItem( cur ) );
    } );

    buttons_ = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel | QDialogButtonBox::Apply );
    QObject::connect( buttons_, &QDialogButtonBox::accepted, this, &SProjectSettingsDialog::accept );
    QObject::connect( buttons_, &QDialogButtonBox::rejected, this, &SProjectSettingsDialog::reject );
    QObject::connect( buttons_->button( QDialogButtonBox::Apply ),
                      &QPushButton::clicked, this, &SProjectSettingsDialog::apply );

    QHBoxLayout *top = new QHBoxLayout;
    top->addWidget( tree_ );
    top->addWidget( stack_, 1 );
    QVBoxLayout *root = new QVBoxLayout( this );
    root->addLayout( top, 1 );
    root->addWidget( buttons_ );

    load();

    if( initialPage < 0 || initialPage >= tree_->topLevelItemCount() ) initialPage = 0;
    tree_->setCurrentItem( tree_->topLevelItem( initialPage ) );
    resize( 520, 300 );
}

SProjectSettingsDialog::~SProjectSettingsDialog() = default;

QWidget *SProjectSettingsDialog::buildPlaybackPage()
{
    QWidget *page = new QWidget;
    QFormLayout *form = new QFormLayout( page );

    autoFadeMs_ = new QDoubleSpinBox;
    autoFadeMs_->setRange( 0.0, 100.0 );
    autoFadeMs_->setDecimals( 1 );
    autoFadeMs_->setSingleStep( 0.5 );
    autoFadeMs_->setSuffix( QStringLiteral( " ms" ) );
    autoFadeMs_->setSpecialValueText( QStringLiteral( "off" ) );   // shown at 0
    autoFadeMs_->setToolTip( tr(
        "How long the automatic fade at every clip edge of THIS project is. It "
        "removes the click a hard edge makes. 0 turns it off. New projects "
        "start with the value set in Options -> Recording." ) );
    form->addRow( tr( "Auto-fade at clip edges:" ), autoFadeMs_ );

    deviceAtProjectRate_ = new QCheckBox( tr( "Set the audio device to the project rate" ) );
    deviceAtProjectRate_->setToolTip( tr(
        "Ask the output device for this project's sample rate when playback "
        "starts. Off: the device keeps its own rate, playback resamples, and "
        "live monitoring is refused while the two differ. The same switch as "
        "File -> Set Audio Device to Project Rate." ) );
    form->addRow( QString(), deviceAtProjectRate_ );
    return page;
}

QWidget *SProjectSettingsDialog::buildRecordingPage()
{
    QWidget *page = new QWidget;
    QFormLayout *form = new QFormLayout( page );

    recordMode_ = new QComboBox;
    recordMode_->addItem( tr( "Takes" ), QStringLiteral( "takes" ) );
    recordMode_->addItem( tr( "Takes, split at the punch" ), QStringLiteral( "takes-split" ) );
    recordMode_->addItem( tr( "Overdub" ), QStringLiteral( "overdub" ) );
    recordMode_->addItem( tr( "Replace" ), QStringLiteral( "replace" ) );
    recordMode_->setProperty( kOffered, recordMode_->count() );
    recordMode_->setToolTip( tr(
        "How a recording lands on a track that already has material, for "
        "every track of this project that does not set its own mode." ) );
    form->addRow( tr( "Record mode:" ), recordMode_ );
    return page;
}

QWidget *SProjectSettingsDialog::buildTimelinePage()
{
    QWidget *page = new QWidget;
    QFormLayout *form = new QFormLayout( page );

    snapToGrid_ = new QCheckBox( tr( "Snap to grid" ) );
    snapToGrid_->setToolTip( tr( "The same switch as the S button on the toolbar." ) );
    form->addRow( QString(), snapToGrid_ );

    gridVisible_ = new QCheckBox( tr( "Show the grid" ) );
    gridVisible_->setToolTip( tr( "The same switch as the G button on the toolbar." ) );
    form->addRow( QString(), gridVisible_ );

    rulerMode_ = new QComboBox;
    rulerMode_->addItem( tr( "Bars and beats" ), QStringLiteral( "bars" ) );
    rulerMode_->addItem( tr( "Time" ), QStringLiteral( "time" ) );
    rulerMode_->setProperty( kOffered, rulerMode_->count() );
    rulerMode_->setToolTip( tr(
        "How the ruler and the transport readout show positions. The same "
        "setting as the ruler menu's Time display: Bars." ) );
    form->addRow( tr( "Ruler shows:" ), rulerMode_ );
    return page;
}

void SProjectSettingsDialog::load()
{
    SProject *p = project_.data();
    // Each key read the way its CONSUMER reads it, with that consumer's
    // default, so the dialog cannot show a value the product does not use.
    autoFadeMs_->setValue( p ? sautofade::msOf( p ) : 0.0 );
    deviceAtProjectRate_->setChecked(
        p ? p->prop( SProjectProps::DeviceAtProjectRate,
                     SProjectProps::deviceAtProjectRateDefault() ).toBool()
          : SProjectProps::deviceAtProjectRateDefault() );
    selectOrKeep( recordMode_,
        p ? p->prop( SProjectProps::RecordMode,
                     QString::fromLatin1( SProjectProps::recordModeDefault() ) ).toString()
          : QString::fromLatin1( SProjectProps::recordModeDefault() ) );
    snapToGrid_->setChecked( p ? p->prop( SProjectProps::SnapToGrid, true ).toBool() : true );
    gridVisible_->setChecked( p ? p->prop( SProjectProps::GridVisible, true ).toBool() : true );
    selectOrKeep( rulerMode_,
        p ? p->prop( SProjectProps::RulerMode, QStringLiteral( "bars" ) ).toString()
          : QStringLiteral( "bars" ) );

    // The baseline is what the CONTROLS show, not the raw property: a 2.75 ms
    // project shows 2.8 in a one-decimal spin box, and comparing against 2.75
    // would make an untouched control look edited and write 2.8.
    loaded_ = controls();
}

SProjectSettingsDialog::Values SProjectSettingsDialog::controls() const
{
    Values v;
    v.autoFadeMs          = autoFadeMs_->value();
    v.deviceAtProjectRate = deviceAtProjectRate_->isChecked();
    v.recordMode          = recordMode_->currentData().toString();
    v.snapToGrid          = snapToGrid_->isChecked();
    v.gridVisible         = gridVisible_->isChecked();
    v.rulerMode           = rulerMode_->currentData().toString();
    return v;
}

QStringList SProjectSettingsDialog::dirtyFields() const
{
    const Values now = controls();
    QStringList out;
    if( now.autoFadeMs != loaded_.autoFadeMs )                   out << QStringLiteral( "autoFadeMs" );
    if( now.deviceAtProjectRate != loaded_.deviceAtProjectRate ) out << QStringLiteral( "deviceAtProjectRate" );
    if( now.recordMode != loaded_.recordMode )                   out << QStringLiteral( "recordMode" );
    if( now.snapToGrid != loaded_.snapToGrid )                   out << QStringLiteral( "snapToGrid" );
    if( now.gridVisible != loaded_.gridVisible )                 out << QStringLiteral( "gridVisible" );
    if( now.rulerMode != loaded_.rulerMode )                     out << QStringLiteral( "rulerMode" );
    return out;
}

QList<SAction *> SProjectSettingsDialog::changedActions() const
{
    const Values now = controls();
    QList<SAction *> out;
    auto set = [&out]( const char *key, const QVariant &v ) {
        out.append( new SSetPropertyAction( QString::fromLatin1( key ), v, /*undoable*/ true ) );
    };
    for( const QString &f : dirtyFields() ) {
        if( f == QLatin1String( "autoFadeMs" ) )          set( SProjectProps::AutoFadeMs, now.autoFadeMs );
        else if( f == QLatin1String( "deviceAtProjectRate" ) ) set( SProjectProps::DeviceAtProjectRate, now.deviceAtProjectRate );
        else if( f == QLatin1String( "recordMode" ) )     set( SProjectProps::RecordMode, now.recordMode );
        else if( f == QLatin1String( "snapToGrid" ) )     set( SProjectProps::SnapToGrid, now.snapToGrid );
        else if( f == QLatin1String( "gridVisible" ) )    set( SProjectProps::GridVisible, now.gridVisible );
        else if( f == QLatin1String( "rulerMode" ) )      set( SProjectProps::RulerMode, now.rulerMode );
    }
    return out;
}

void SProjectSettingsDialog::apply()
{
    // The project the dialog was opened on, and only while it is still the
    // one the app plays: submitAction applies to the CURRENT project.
    if( !project_ || SApplication::app().getCurrentProject() != project_.data() )
        return;
    const QList<SAction *> children = changedActions();
    if( !children.isEmpty() ) {
        // ONE composite, so ONE undo step restores everything this Apply
        // changed. Its children are undoable, so the composite is.
        SApplication::app().submitAction( new SCompositeAction( children ) );
    }
    // Reload: the controls now show what is STORED, and the next Apply
    // writes only what is changed after this one.
    load();
}

void SProjectSettingsDialog::accept()
{
    apply();
    QDialog::accept();
}

QString SProjectSettingsDialog::setControl( const QString &field, const QString &value )
{
    auto setBool = [&]( QCheckBox *c ) -> QString {
        if( value == QLatin1String( "true" ) )       c->setChecked( true );
        else if( value == QLatin1String( "false" ) ) c->setChecked( false );
        else return QStringLiteral( "%1=%2 is not true or false" ).arg( field, value );
        return QString();
    };
    auto setCombo = [&]( QComboBox *c ) -> QString {
        const int i = c->findData( value );
        // Only what the combo offers by construction: an item selectOrKeep()
        // added for a hand-edited file is not one the user can choose.
        if( i < 0 || i >= c->property( kOffered ).toInt() )
            return QStringLiteral( "%1 offers no '%2'" ).arg( field, value );
        c->setCurrentIndex( i );
        return QString();
    };

    if( field == QLatin1String( "autoFadeMs" ) ) {
        bool ok = false;
        const double ms = value.toDouble( &ok );   // C locale, never strtod
        if( !ok || ms < autoFadeMs_->minimum() || ms > autoFadeMs_->maximum() )
            return QStringLiteral( "autoFadeMs=%1 is not a number in 0..100" ).arg( value );
        autoFadeMs_->setValue( ms );
        return QString();
    }
    if( field == QLatin1String( "deviceAtProjectRate" ) ) return setBool( deviceAtProjectRate_ );
    if( field == QLatin1String( "recordMode" ) )          return setCombo( recordMode_ );
    if( field == QLatin1String( "snapToGrid" ) )          return setBool( snapToGrid_ );
    if( field == QLatin1String( "gridVisible" ) )         return setBool( gridVisible_ );
    if( field == QLatin1String( "rulerMode" ) )           return setCombo( rulerMode_ );
    return QStringLiteral( "no Project Settings control named '%1'" ).arg( field );
}

bool SProjectSettingsDialog::clickButton( const QString &which )
{
    QDialogButtonBox::StandardButton b;
    if( which == QLatin1String( "apply" ) )       b = QDialogButtonBox::Apply;
    else if( which == QLatin1String( "ok" ) )     b = QDialogButtonBox::Ok;
    else if( which == QLatin1String( "cancel" ) ) b = QDialogButtonBox::Cancel;
    else return false;
    QPushButton *btn = buttons_->button( b );
    if( !btn ) return false;
    btn->click();
    return true;
}

QString SProjectSettingsDialog::describe() const
{
    const Values v = controls();
    QStringList pages;
    for( int i = 0; i < tree_->topLevelItemCount(); ++i )
        pages << tree_->topLevelItem( i )->text( 0 );
    QTreeWidgetItem *cur = tree_->currentItem();
    return QStringLiteral( "autoFadeMs=" ) + QString::number( v.autoFadeMs, 'f', 1 )
         + QStringLiteral( "|deviceAtProjectRate=" ) + tf( v.deviceAtProjectRate )
         + QStringLiteral( "|recordMode=" ) + v.recordMode
         + QStringLiteral( "|recordModeShown=" ) + recordMode_->currentText()
         + QStringLiteral( "|snapToGrid=" ) + tf( v.snapToGrid )
         + QStringLiteral( "|gridVisible=" ) + tf( v.gridVisible )
         + QStringLiteral( "|rulerMode=" ) + v.rulerMode
         + QStringLiteral( "|page=" ) + ( cur ? cur->text( 0 ) : QString() )
         + QStringLiteral( "|pages=" ) + pages.join( ';' )
         + QStringLiteral( "|dirty=" ) + dirtyFields().join( ';' );
}
