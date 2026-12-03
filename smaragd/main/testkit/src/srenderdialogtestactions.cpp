#include "app/testkit/srenderdialogtestactions.h"

#include "app/actions/sactionregistry.h"
#include "app/model/sproject.h"
#include "app/servicesui/srenderdialog.h"
#include "tw/render/render_session.h"

#include <QDebug>
#include <QDomElement>

QStringList SAssertRenderDialogAction::knownAttributes() const
{
    return { QStringLiteral( "contains" ), QStringLiteral( "absent" ) };
}

SApplyResult SAssertRenderDialogAction::apply( SProject *project )
{
    if( !project ) return { false, nullptr };
    if( contains_.isEmpty() && absent_.isEmpty() ) {
        qWarning() << "assert-render-dialog: give contains= or absent=";
        return { false, nullptr };
    }

    // The REAL dialog, built off screen and never shown; its defaults are what
    // File > Render opens with.
    SRenderDialog dialog( project, nullptr );
    const audio::RenderParams params = dialog.getRenderParams();
    const QString desc = QStringLiteral( "extent=%1|start=%2|end=%3" )
        .arg( params.extent == audio::RenderParams::Extent::TimeSelection
                  ? QStringLiteral( "selection" ) : QStringLiteral( "project" ) )
        .arg( params.startTimeSec, 0, 'f', 6 )
        .arg( params.endTimeSec, 0, 'f', 6 );

    QStringList problems;
    if( !contains_.isEmpty() && !desc.contains( contains_ ) )
        problems << QStringLiteral( "lacks \"%1\"" ).arg( contains_ );
    if( !absent_.isEmpty() && desc.contains( absent_ ) )
        problems << QStringLiteral( "contains \"%1\"" ).arg( absent_ );
    if( !problems.isEmpty() ) {
        qWarning().noquote() << QStringLiteral(
            "assert-render-dialog FAILED: the dialog reports \"%1\", which %2" )
            .arg( desc, problems.join( QStringLiteral( " and " ) ) );
        return { false, nullptr };
    }
    return { true, nullptr };
}

void SAssertRenderDialogAction::writeXml( QDomElement &elem ) const
{
    if( !contains_.isEmpty() ) elem.setAttribute( "contains", contains_ );
    if( !absent_.isEmpty() )   elem.setAttribute( "absent", absent_ );
}

bool SAssertRenderDialogAction::readXml( const QDomElement &elem, int )
{
    contains_ = elem.attribute( "contains", "" );
    absent_   = elem.attribute( "absent", "" );
    return true;
}

static const bool s_reg_assert_render_dialog = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "assert-render-dialog" ),
        []{ return new SAssertRenderDialogAction; } ), true );
