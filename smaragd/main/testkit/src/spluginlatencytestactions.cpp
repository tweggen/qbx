#include "app/testkit/spluginlatencytestactions.h"

#include <QCoreApplication>
#include <QDebug>
#include <QDomElement>
#include <QElapsedTimer>
#include <QThread>

#include "app/actions/sactionregistry.h"
#include "app/model/splacements.h"
#include "app/objects/track/spluginchain.h"
#include "app/objects/track/spluginslot.h"
#include "app/objects/track/strack.h"
#include "app/servicesui/soptionsdialog.h"

#include <QDialog>

namespace {

SPluginSlot *slotAt( SProject *project, const QString &trackPath, int slotIndex,
                     const char *verb )
{
    if( !project ) return nullptr;
    QString root;
    STrack *t = dynamic_cast<STrack *>( splacements::laneBySpec( project, trackPath, root ) );
    if( !t ) {
        qWarning().noquote() << verb << "FAILED: no track at" << trackPath;
        return nullptr;
    }
    SPluginChain *chain = t->getPluginChain();
    SPluginSlot  *slot  = ( chain && slotIndex >= 0 && slotIndex < chain->getSlotCount() )
                              ? chain->getSlotAt( slotIndex ) : nullptr;
    if( !slot )
        qWarning().noquote() << verb << "FAILED: no slot" << slotIndex << "on" << trackPath;
    return slot;
}

}  // namespace

// --- assert-plugin-latency ----------------------------------------------------

SApplyResult SAssertPluginLatencyAction::apply( SProject *project )
{
    SPluginSlot *slot = slotAt( project, trackPath_, slotIndex_, "assert-plugin-latency" );
    if( !slot ) return { false, nullptr };

    const QString desc = slot->describeLatency();
    bool ok = true;
    if( !contains_.isEmpty() && !desc.contains( contains_ ) ) {
        qWarning().noquote() << "assert-plugin-latency FAILED [" << trackPath_ << "slot"
                             << slotIndex_ << "]: got" << desc << "want contains" << contains_;
        ok = false;
    }
    if( !absent_.isEmpty() && desc.contains( absent_ ) ) {
        qWarning().noquote() << "assert-plugin-latency FAILED [" << trackPath_ << "slot"
                             << slotIndex_ << "]: got" << desc << "want absent" << absent_;
        ok = false;
    }
    if( ok )
        qInfo().noquote() << "assert-plugin-latency OK [" << trackPath_ << "slot"
                          << slotIndex_ << "]" << desc;
    return { ok, nullptr };
}

void SAssertPluginLatencyAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", trackPath_ );
    elem.setAttribute( "slotIndex", slotIndex_ );
    if( !contains_.isEmpty() ) elem.setAttribute( "contains", contains_ );
    if( !absent_.isEmpty() )   elem.setAttribute( "absent", absent_ );
}

bool SAssertPluginLatencyAction::readXml( const QDomElement &elem, int )
{
    trackPath_ = elem.attribute( "trackPath" );
    slotIndex_ = elem.attribute( "slotIndex", "0" ).toInt();
    contains_  = elem.attribute( "contains" );
    absent_    = elem.attribute( "absent" );
    return !trackPath_.isEmpty();
}

// --- plugin-reset-storm -------------------------------------------------------

SApplyResult SPluginResetStormAction::apply( SProject *project )
{
    SPluginSlot *slot = slotAt( project, trackPath_, slotIndex_, "plugin-reset-storm" );
    if( !slot ) return { false, nullptr };
    if( count_ < 1 ) {
        qWarning() << "plugin-reset-storm: count must be at least 1";
        return { false, nullptr };
    }

    // Anything left over from before the storm is looked at OUTSIDE it.
    slot->pollLatency( false );

    const quint64 req0 = slot->latencyRequests();
    const quint64 chg0 = slot->latencyChanges();
    const quint64 inv0 = slot->invalidationCount();
    const quint64 rst0 = slot->latencyRestarts();
    for( int i = 0; i < count_; ++i ) {
        slot->resetPluginInstances();
        slot->pollLatency( false );
    }
    const quint64 req = slot->latencyRequests() - req0;
    const quint64 chg = slot->latencyChanges() - chg0;
    const quint64 inv = slot->invalidationCount() - inv0;
    const quint64 rst = slot->latencyRestarts() - rst0;

    // THE IDLE TAIL: with nothing rendering, no plugin has a reason to ask
    // again, so every restart the slot's own timer performs here answers an
    // ECHO of a restart of ours. It must be 0; an unanswered-echo rule that
    // broke shows here as a restart per poll tick, for ever.
    QString idle;
    if( idleMs_ > 0 ) {
        const quint64 rstIdle0 = slot->latencyRestarts();
        QElapsedTimer timer;
        timer.start();
        while( timer.elapsed() < idleMs_ ) {
            QCoreApplication::processEvents();
            QThread::msleep( 2 );
        }
        idle = QStringLiteral( "; idle %1 ms: %2 restarts" )
                   .arg( idleMs_ ).arg( slot->latencyRestarts() - rstIdle0 );
    }

    // The line a case asserts. One qInfo, so assert-log sees it once.
    qInfo().noquote() << QStringLiteral( "plugin-reset-storm: %1 resets, %2 re-reports "
                                         "looked at, %3 changes, %4 invalidations, "
                                         "%5 restarts%6" )
                             .arg( count_ ).arg( req ).arg( chg ).arg( inv ).arg( rst )
                             .arg( idle );
    return { true, nullptr };
}

void SPluginResetStormAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", trackPath_ );
    elem.setAttribute( "slotIndex", slotIndex_ );
    elem.setAttribute( "count", count_ );
    if( idleMs_ > 0 ) elem.setAttribute( "idleMs", idleMs_ );
}

bool SPluginResetStormAction::readXml( const QDomElement &elem, int )
{
    trackPath_ = elem.attribute( "trackPath" );
    slotIndex_ = elem.attribute( "slotIndex", "0" ).toInt();
    count_     = elem.attribute( "count", "50" ).toInt();
    idleMs_    = elem.attribute( "idleMs", "0" ).toInt();
    return !trackPath_.isEmpty();
}

static const bool s_reg_assert_plugin_latency = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "assert-plugin-latency" ),
        []{ return new SAssertPluginLatencyAction; } ), true );

// --- assert-plugin-options / set-plugin-options (QBX-435) --------------------

SApplyResult SAssertPluginOptionsAction::apply( SProject * )
{
    SOptionsDialog dialog( nullptr );
    const QString desc = dialog.describePluginsPage();
    if( !desc.contains( contains_ ) ) {
        qWarning().noquote() << "assert-plugin-options FAILED: got" << desc
                             << "want contains" << contains_;
        return { false, nullptr };
    }
    qInfo().noquote() << "assert-plugin-options OK" << desc;
    return { true, nullptr };
}

void SAssertPluginOptionsAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "contains", contains_ );
}

bool SAssertPluginOptionsAction::readXml( const QDomElement &elem, int )
{
    contains_ = elem.attribute( "contains" );
    return !contains_.isEmpty();
}

SApplyResult SSetPluginOptionsAction::apply( SProject * )
{
    SOptionsDialog dialog( nullptr );
    const QString why =
        dialog.setPluginsControl( QStringLiteral( "stateMarkDebounceMs" ), stateMarkDebounceMs_ );
    if( !why.isEmpty() ) {
        qWarning().noquote() << "set-plugin-options: refused -" << why;
        return { false, nullptr };
    }
    const QString shown = dialog.describePluginsPage();
    // The dialog's own OK, through a QDialog* (done() is a private override).
    QDialog *base = &dialog;
    base->accept();
    qInfo().noquote() << "set-plugin-options: applied" << shown;
    return { true, nullptr };
}

void SSetPluginOptionsAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "stateMarkDebounceMs", stateMarkDebounceMs_ );
}

bool SSetPluginOptionsAction::readXml( const QDomElement &elem, int )
{
    stateMarkDebounceMs_ = elem.attribute( "stateMarkDebounceMs" );
    return !stateMarkDebounceMs_.isEmpty();
}

static const bool s_reg_assert_plugin_options = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "assert-plugin-options" ),
        []{ return new SAssertPluginOptionsAction; } ), true );

static const bool s_reg_set_plugin_options = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "set-plugin-options" ),
        []{ return new SSetPluginOptionsAction; } ), true );

static const bool s_reg_plugin_reset_storm = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "plugin-reset-storm" ),
        []{ return new SPluginResetStormAction; } ), true );
