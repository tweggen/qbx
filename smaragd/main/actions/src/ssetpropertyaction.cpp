#include "app/actions/ssetpropertyaction.h"
#include "app/model/sproject.h"
#include "app/actions/sactionregistry.h"
#include <QDomElement>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonValue>

SSetPropertyAction::SSetPropertyAction( const QString &key, const QVariant &value,
                                        bool undoable )
    : key_( key ), value_( value ), undoable_( undoable )
{
}

SSetPropertyAction *SSetPropertyAction::makeUnset( const QString &key, bool undoable )
{
    SSetPropertyAction *a = new SSetPropertyAction( key, QVariant(), undoable );
    a->unset_ = true;
    return a;
}

QStringList SSetPropertyAction::knownAttributes() const
{
    return { QStringLiteral( "key" ), QStringLiteral( "value" ),
             QStringLiteral( "undoable" ), QStringLiteral( "unset" ) };
}

SApplyResult SSetPropertyAction::apply( SProject *project )
{
    if( !project || key_.isEmpty() ) {
        return { false, nullptr };
    }

    // The inverse is built from the state BEFORE the write: the old value if
    // the key was there, its removal if it was not.
    SAction *inverse = nullptr;
    if( undoable_ ) {
        inverse = project->hasProp( key_ )
            ? new SSetPropertyAction( key_, project->prop( key_ ), true )
            : makeUnset( key_, true );
    }

    if( unset_ ) project->removeProp( key_ );
    else         project->setProp( key_, value_ );
    return { true, inverse };   // null unless `undoable`
}

void SSetPropertyAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "key", key_ );
    if( undoable_ ) elem.setAttribute( "undoable", "1" );
    if( unset_ ) {
        elem.setAttribute( "unset", "1" );
        return;
    }
    // Encode the value as JSON (wrapped in a 1-element array so scalars are
    // representable) to preserve its type across save/load.
    QJsonArray arr;
    arr.append( QJsonValue::fromVariant( value_ ) );
    elem.setAttribute( "value",
        QString::fromUtf8( QJsonDocument( arr ).toJson( QJsonDocument::Compact ) ) );
}

bool SSetPropertyAction::readXml( const QDomElement &elem, int /*version*/ )
{
    key_      = elem.attribute( "key" );
    undoable_ = elem.attribute( "undoable", "0" ) == QLatin1String( "1" );
    unset_    = elem.attribute( "unset", "0" ) == QLatin1String( "1" );
    value_    = QVariant();
    if( unset_ ) return true;
    QJsonDocument d = QJsonDocument::fromJson( elem.attribute( "value" ).toUtf8() );
    if( d.isArray() && !d.array().isEmpty() ) {
        value_ = d.array().at( 0 ).toVariant();
    }
    return true;
}

static const bool s_reg_setproperty = (
    SActionRegistry::instance().registerType(
        QStringLiteral("set-property"),
        []{ return new SSetPropertyAction; } ),
    true
);
