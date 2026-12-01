#include "app/testkit/sapplycompositeaction.h"
#include "app/actions/sactionregistry.h"

#include <QDebug>
#include <QDomElement>

bool SApplyCompositeAction::readXml( const QDomElement &elem, int /*version*/ )
{
    for( QDomElement c = elem.firstChildElement(); !c.isNull();
         c = c.nextSiblingElement() ) {
        SAction *child = SActionRegistry::instance().createFromXml( c );
        if( !child ) {
            qWarning() << "apply-composite: unknown or malformed child <"
                       << c.tagName() << ">";
            return false;
        }
        append( child );
    }
    return true;
}

static const bool s_reg_apply_composite = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "apply-composite" ),
        []{ return new SApplyCompositeAction; }
    ), true
);
