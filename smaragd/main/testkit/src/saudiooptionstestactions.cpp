#include "app/testkit/saudiooptionstestactions.h"

#include <QDebug>
#include <QDialog>
#include <QDomElement>

#include "app/actions/sactionregistry.h"
#include "app/servicesui/soptionsdialog.h"

// --- set-audio-options (QBX-457) -------------------------------------------

QStringList SSetAudioOptionsAction::knownAttributes() const
{
    return { QStringLiteral( "outputDevice" ), QStringLiteral( "inputDevice" ),
             QStringLiteral( "loopbackInput" ), QStringLiteral( "measure" ),
             QStringLiteral( "contains" ), QStringLiteral( "absent" ),
             QStringLiteral( "press" ) };
}

SApplyResult SSetAudioOptionsAction::apply( SProject * )
{
    // The page LOADS in the ctor, exactly as Edit -> Options opens it.
    SOptionsDialog dialog( nullptr );

    // Device first: the loopback picker is sized from the selected INPUT.
    const QList<QPair<QString, QString>> controls = {
        { QStringLiteral( "outputDevice" ),  outputDevice_ },
        { QStringLiteral( "inputDevice" ),   inputDevice_ },
        { QStringLiteral( "loopbackInput" ), loopbackInput_ },
    };
    for( const auto &c : controls ) {
        if( c.second.isEmpty() ) continue;
        const QString why = dialog.setAudioControl( c.first, c.second );
        if( !why.isEmpty() ) {
            qWarning().noquote() << "set-audio-options: refused -" << why
                                 << "in" << dialog.describeAudioPage();
            return { false, nullptr };
        }
    }

    if( measure_ ) {
        const QString why = dialog.pressMeasureLoopback();
        if( !why.isEmpty() ) {
            qWarning().noquote() << "set-audio-options: the measurement refused -"
                                 << QString( why ).replace( QLatin1Char( '\n' ),
                                                            QLatin1Char( ' ' ) );
            return { false, nullptr };
        }
    }

    const QString desc = dialog.describeAudioPage();
    QStringList problems;
    if( !contains_.isEmpty() && !desc.contains( contains_ ) )
        problems << QString( "expected to contain '%1'" ).arg( contains_ );
    if( !absent_.isEmpty() && desc.contains( absent_ ) )
        problems << QString( "expected NOT to contain '%1'" ).arg( absent_ );

    // Closed either way, through a QDialog* because SOptionsDialog overrides
    // done() privately (close-options-dialog).
    QDialog *base = &dialog;
    if( press_ == QLatin1String( "ok" ) ) base->accept();
    else                                  base->reject();

    if( !problems.isEmpty() ) {
        qWarning().noquote() << "set-audio-options: FAILED -" << problems.join( "; " )
                             << "in" << desc;
        return { false, nullptr };
    }
    qDebug().noquote() << "set-audio-options: OK" << desc;
    return { true, nullptr };   // Not undoable: per-user state, like set-option.
}

void SSetAudioOptionsAction::writeXml( QDomElement &elem ) const
{
    if( !outputDevice_.isEmpty() )  elem.setAttribute( "outputDevice", outputDevice_ );
    if( !inputDevice_.isEmpty() )   elem.setAttribute( "inputDevice", inputDevice_ );
    if( !loopbackInput_.isEmpty() ) elem.setAttribute( "loopbackInput", loopbackInput_ );
    if( measure_ )                  elem.setAttribute( "measure", "1" );
    if( !contains_.isEmpty() )      elem.setAttribute( "contains", contains_ );
    if( !absent_.isEmpty() )        elem.setAttribute( "absent", absent_ );
    if( press_ != QLatin1String( "cancel" ) ) elem.setAttribute( "press", press_ );
}

bool SSetAudioOptionsAction::readXml( const QDomElement &elem, int )
{
    outputDevice_  = elem.attribute( "outputDevice" );
    inputDevice_   = elem.attribute( "inputDevice" );
    loopbackInput_ = elem.attribute( "loopbackInput" );
    measure_       = elem.attribute( "measure", "0" ) == QLatin1String( "1" );
    contains_      = elem.attribute( "contains" );
    absent_        = elem.attribute( "absent" );
    press_         = elem.attribute( "press", "cancel" );
    if( press_ != QLatin1String( "cancel" ) && press_ != QLatin1String( "ok" ) )
        return false;
    // Something to do or to check, or the verb gates nothing.
    return !outputDevice_.isEmpty() || !inputDevice_.isEmpty() || !loopbackInput_.isEmpty()
           || measure_ || !contains_.isEmpty() || !absent_.isEmpty();
}

static const bool s_reg_set_audio_options = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "set-audio-options" ),
        []{ return new SSetAudioOptionsAction; } ), true );
