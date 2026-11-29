#include "app/persistence/sobjectclone.h"

#include "app/model/slink.h"
#include "app/model/sobject.h"
#include "app/model/sproject.h"
#include "app/persistence/sprojectloader.h"

#include <QDomDocument>
#include <QDomElement>
#include <QTextStream>

#include <cstdint>

namespace sobjectclone {

SObject *deepCopy( SProject &project, SObject &original, QString *why )
{
    auto fail = [why]( const QString &w ) -> SObject * {
        if( why ) *why = w;
        return nullptr;
    };

    QString text;
    {
        QTextStream ts( &text );
        if( original.serialize( ts ) < 0 )
            return fail( QStringLiteral( "the object could not be written" ) );
    }
    QDomDocument doc;
    if( !doc.setContent( text ) )
        return fail( QStringLiteral( "the object's own element could not be read back" ) );
    QDomElement elem = doc.documentElement();
    const QString type = elem.tagName();

    // A loader over no file (loaded_ stays false: it is used only for its
    // dictionary and its type registry). A resource path that does not exist,
    // because QFile warns about an EMPTY name and opens nothing silently here. Its destructor deletes every handle
    // in the dictionary, which is what lets go of the ones made here.
    SProjectLoader loader( project, QStringLiteral( ":/qbx-object-clone" ) );
    for( SLink *lk : original.childLinks() ) {
        if( !lk ) continue;
        SObject &target = lk->getSObject();
        // The id SLink::serializeSelfAttributes writes.
        const QString id = QString::number(
            (qulonglong) reinterpret_cast<std::uintptr_t>( &target ) );
        if( !loader.getObjectDictionary().contains( id ) )
            loader.getObjectDictionary().insert( id, new SLink( target, nullptr ) );
    }

    SLink *handle = loader.instantiateSObjectFromDomElement( type, elem, nullptr );
    if( !handle )
        return fail( QStringLiteral( "no loader for <%1>" ).arg( type ) );
    SObject *copy = &handle->getSObject();
    copy->addRef();   // the caller's reference, before the handle goes
    delete handle;
    return copy;
}

}  // namespace sobjectclone
