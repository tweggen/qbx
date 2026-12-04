#include "app/objects/sampler/ssampleractions.h"
#include "app/model/svaultref.h"

#include "app/actions/sactionregistry.h"
#include "app/model/splacements.h"
#include "app/model/sproject.h"
#include "app/objects/sampler/ssamplerlibraryactions.h"
#include "app/objects/sampler/ssamplerprogram.h"
#include "app/objects/sampler/ssamplerslots.h"

#include "tw/sampler/twsamplerprogrammodel.h"

#include <QDebug>
#include <QDomDocument>
#include <QDomElement>
#include <QDomNamedNodeMap>
#include <QLocale>

#include <algorithm>
#include <vector>

using audio::twSamplerAttrs;
using audio::twSamplerEdit;
using audio::twSamplerParamKind;
using audio::twSamplerPrior;
using audio::twSamplerProgramModel;
using audio::twSamplerScope;

namespace {

// Attributes the .qxa runner and the registry own (sactionscript.cpp); never a
// program parameter.
bool isMetaAttribute( const QString &name )
{
    // `gesture` (QBX-206) is read by the set verbs, never a parameter.
    return name == QLatin1String( "expectReject" ) || name == QLatin1String( "version" ) ||
           name == QLatin1String( "nestedRejects" ) || name == QLatin1String( "gesture" );
}

QStringList names( twSamplerScope scope )
{
    QStringList out;
    for( const std::string &n : twSamplerProgramModel::paramNames( scope ) )
        out << QString::fromStdString( n );
    return out;
}

twSamplerAttrs toCore( const SSamplerAttrList &attrs )
{
    twSamplerAttrs out;
    for( const auto &a : attrs ) out.emplace_back( a.first.toStdString(), a.second.toStdString() );
    return out;
}

// Every attribute of `elem` except the address, the runner's meta attributes
// and the names in `skip`, in document order.
SSamplerAttrList valueAttributes( const QDomElement &elem, const QStringList &skip )
{
    SSamplerAttrList out;
    const QDomNamedNodeMap attrs = elem.attributes();
    for( int i = 0; i < attrs.length(); ++i ) {
        const QDomAttr a = attrs.item( i ).toAttr();
        const QString  n = a.name();
        if( n == QLatin1String( "trackPath" ) || n == QLatin1String( "slotIndex" ) ) continue;
        if( isMetaAttribute( n ) || skip.contains( n ) ) continue;
        out.append( { n, a.value() } );
    }
    return out;
}

void writeAttributes( QDomElement &elem, const SSamplerAttrList &attrs )
{
    for( const auto &a : attrs ) elem.setAttribute( a.first, a.second );
}

// "17" -> {17}; "3;7;12" -> {3,7,12}. False on anything that is not a list of
// positive integers (an empty list included).
bool parseIdList( const QString &text, std::vector<std::uint32_t> &out )
{
    out.clear();
    const QStringList parts = text.split( QLatin1Char( ';' ), Qt::SkipEmptyParts );
    if( parts.isEmpty() ) return false;
    for( const QString &p : parts ) {
        bool ok = false;
        const qulonglong v = p.trimmed().toULongLong( &ok );
        if( !ok || v == 0 || v > 0xFFFFFFFFull ) return false;
        out.push_back( (std::uint32_t)v );
    }
    return true;
}

// A `src` a FORWARD verb may not take literally (Q3): `link:` names a link of
// one program object and is written only by an inverse; `asset:` is resolved
// by set-layer alone. Empty when the attribute list is fine.
QString linkSrcRefusal( const SSamplerAttrList &attrs, bool assetAllowed )
{
    for( const auto &a : attrs ) {
        if( a.first != QLatin1String( "src" ) ) continue;
        if( a.second.startsWith( QLatin1String( "link:" ) ) )
            return QStringLiteral( "src=\"%1\": a link is made with set-layer "
                                   "src=\"asset:<name>\", never written literally" ).arg( a.second );
        if( !assetAllowed && a.second.startsWith( QLatin1String( "asset:" ) ) )
            return QStringLiteral( "src=\"%1\": link an asset with set-layer "
                                   "src=\"asset:<name>\" once the layer exists" ).arg( a.second );
        // Plan 59 V2: a vault reference names its item by its identity, and
        // a reference is only ever made to a hashed item (§3.3).
        if( SVaultRef::isVaultSrc( a.second ) && SVaultRef::hashOfSrc( a.second ).isEmpty() )
            return QStringLiteral( "src=\"%1\": a vault source is vault:sha256:<64 lowercase "
                                   "hex digits>" ).arg( a.second );
    }
    return QString();
}

QString idListText( const QVector<std::uint32_t> &ids )
{
    QStringList parts;
    for( std::uint32_t id : ids ) parts << QString::number( id );
    return parts.join( QLatin1Char( ';' ) );
}

// The front end's value syntax (DESIGN §2.1; see ssampleractions.h). A text
// parameter is literal; otherwise `=` forces absolute, a leading sign makes a
// relative edit, and anything else is the absolute XML text.
bool toEdit( twSamplerScope scope, const QString &attr, const QString &text, twSamplerEdit &e,
             QString *why )
{
    e      = twSamplerEdit{};
    e.attr = attr.toStdString();
    const twSamplerParamKind kind = twSamplerProgramModel::paramKind( scope, e.attr );
    if( kind == twSamplerParamKind::String ) {
        e.value = text.toStdString();
        return true;
    }
    if( text.startsWith( QLatin1Char( '=' ) ) ) {
        e.value = text.mid( 1 ).toStdString();
        return true;
    }
    if( text.startsWith( QLatin1Char( '+' ) ) || text.startsWith( QLatin1Char( '-' ) ) ) {
        bool ok = false;
        const double d = QLocale::c().toDouble( text.startsWith( QLatin1Char( '+' ) )
                                                    ? text.mid( 1 ) : text, &ok );
        if( !ok ) {
            if( why )
                *why = QStringLiteral( "\"%1\" is not a relative number (a leading sign is a "
                                       "relative edit; write a negative absolute value as "
                                       "\"=%1\")" ).arg( text );
            return false;
        }
        e.relative = true;
        e.delta    = d;
        return true;
    }
    e.value = text.toStdString();
    return true;
}

twSamplerScope scopeOf( SSetSamplerValuesAction::Scope s )
{
    switch( s ) {
    case SSetSamplerValuesAction::Scope::Program: return twSamplerScope::Program;
    case SSetSamplerValuesAction::Scope::Zone:    return twSamplerScope::Zone;
    case SSetSamplerValuesAction::Scope::Layer:   return twSamplerScope::Layer;
    }
    return twSamplerScope::Zone;
}

bool scopeFromText( const QString &text, twSamplerScope &out )
{
    if( text == QLatin1String( "program" ) ) { out = twSamplerScope::Program; return true; }
    if( text == QLatin1String( "zone" ) )    { out = twSamplerScope::Zone;    return true; }
    if( text == QLatin1String( "layer" ) )   { out = twSamplerScope::Layer;   return true; }
    return false;
}

QString scopeText( twSamplerScope s )
{
    switch( s ) {
    case twSamplerScope::Program: return QStringLiteral( "program" );
    case twSamplerScope::Zone:    return QStringLiteral( "zone" );
    case twSamplerScope::Layer:   return QStringLiteral( "layer" );
    }
    return QStringLiteral( "zone" );
}

QList<SRestoreSamplerValuesAction::Prior> fromCore( const std::vector<twSamplerPrior> &in )
{
    QList<SRestoreSamplerValuesAction::Prior> out;
    for( const twSamplerPrior &p : in )
        out.append( { p.id, QString::fromStdString( p.attr ), QString::fromStdString( p.value ) } );
    return out;
}

void writeText( QDomElement &elem, const std::string &xml )
{
    // CDATA: the core's XML verbatim, so nothing between the remove and the
    // reinsert (QDom included, which sorts attributes) can reorder it.
    elem.appendChild( elem.ownerDocument().createCDATASection( QString::fromStdString( xml ) ) );
}

// THE INVERSE OF EVERY OVERLAY EDIT ON A LIBRARY INSTANCE (QBX-278, QBX-282):
// the instance's whole program state before it.
SAction *restoreStateOf( const QString &trackPath, int slotIndex, const SSamplerProgram::ProgramState &s )
{
    return new SRestoreSamplerStateAction( trackPath, slotIndex, s.library, s.program, s.base, s.overlay );
}

// An overlay edit on a library instance (QBX-282): `fn` records it on a copy
// of the library (SSamplerProgram::editLibrary); `inverse` is set to the
// restore of the state before. False with `why` (the core's reason first).
bool libraryEdit( SSamplerProgram *prog, const QString &trackPath, int slotIndex,
                  const std::function<bool( audio::twSamplerLibrary &, std::string & )> &fn,
                  SAction **inverse, QString *why )
{
    const SSamplerProgram::ProgramState before = prog->programState();
    std::string err;
    QString     w;
    if( !prog->editLibrary( [&]( audio::twSamplerLibrary &lib ) { return fn( lib, err ); }, &w ) ) {
        if( why ) *why = err.empty() ? w : QString::fromStdString( err );
        return false;
    }
    *inverse = restoreStateOf( trackPath, slotIndex, before );
    return true;
}

// The redo of a library add (QBX-282): the very state its first apply left,
// so the overlay ids come back (an undo keeps the overlay's nextId advanced).
SApplyResult redoLibraryAdd( SSamplerProgram *prog, const QString &trackPath, int slotIndex,
                             const std::string &base, const std::string &overlay, QString *why )
{
    const SSamplerProgram::ProgramState before = prog->programState();
    SSamplerProgram::ProgramState after;
    after.library = true;
    after.base    = base;
    after.overlay = overlay;
    if( !prog->restoreProgramState( after, why ) ) return { false, nullptr };
    return { true, restoreStateOf( trackPath, slotIndex, before ) };
}

QString libraryNote()
{
    return QStringLiteral( ", an overlay edit on the library" );
}

}  // namespace

// ============================================================ the address ===

SSamplerProgram *SSamplerAction::program( SProject *project, bool create, QString *why ) const
{
    return ssampler::programAt( project, pathRoot(), trackPath_, slotIndex_, create, why );
}

SApplyResult SSamplerAction::refuse( const QString &why ) const
{
    qWarning().noquote() << QStringLiteral( "%1: track %2 slot %3: REFUSED: %4" )
                                .arg( name(), trackPath_ ).arg( slotIndex_ ).arg( why );
    return { false, nullptr };
}

void SSamplerAction::writeAddress( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", trackPath_ );
    elem.setAttribute( "slotIndex", slotIndex_ );
}

void SSamplerAction::readAddress( const QDomElement &elem )
{
    trackPath_ = elem.attribute( "trackPath", "0" );
    slotIndex_ = elem.attribute( "slotIndex", "0" ).toInt();
}

QStringList SSamplerAction::addressAttributes()
{
    return { QStringLiteral( "trackPath" ), QStringLiteral( "slotIndex" ) };
}

// ============================================================== add-zone ====

SApplyResult SAddZoneAction::apply( SProject *project )
{
    QString why;

    // A LIBRARY INSTANCE (QBX-282): an overlay add-zone, ids from the overlay range.
    if( SSamplerProgram *lib = program( project, false, nullptr ); libDone_ || ( lib && lib->isLibrary() ) ) {
        if( !lib ) return refuse( QStringLiteral( "no program to add to" ) );
        if( libDone_ ) {
            const SApplyResult r =
                redoLibraryAdd( lib, trackPath_, slotIndex_, libAfterBase_, libAfterOverlay_, &why );
            return r.applied ? r : refuse( why );
        }
        for( const SSamplerAttrList &l : layers_ ) {
            const QString r = linkSrcRefusal( l, false );
            if( !r.isEmpty() ) return refuse( r );
        }
        const twSamplerAttrs zoneAttrs = toCore( zone_ );
        std::vector<twSamplerAttrs> layerAttrs;
        for( const SSamplerAttrList &l : layers_ ) layerAttrs.push_back( toCore( l ) );
        std::uint32_t id  = 0;
        SAction      *inv = nullptr;
        if( !libraryEdit( lib, trackPath_, slotIndex_,
                          [&]( audio::twSamplerLibrary &l, std::string &err ) {
                              id = l.recordAddZone( zoneAttrs, layerAttrs, &err );
                              return id != 0;
                          },
                          &inv, &why ) )
            return refuse( why );
        const SSamplerProgram::ProgramState after = lib->programState();
        libDone_         = true;
        libAfterBase_    = after.base;
        libAfterOverlay_ = after.overlay;
        qInfo().noquote() << QStringLiteral( "add-zone: track %1 slot %2: zone %3 with %4 layer(s)%5" )
                                 .arg( trackPath_ ).arg( slotIndex_ ).arg( id ).arg( layers_.size() )
                                 .arg( libraryNote() );
        return { true, inv };
    }

    // THE REDO: put back the zone the first apply made, ids and all.
    if( createdId_ != 0 ) {
        SSamplerProgram *prog = program( project, false, &why );
        if( !prog ) return refuse( why );
        std::string err;
        if( !prog->edit( [&]( twSamplerProgramModel &m ) {
                return m.reinsertZone( createdXml_, createdIndex_, &err );
            }, &why ) )
            return refuse( why.isEmpty() ? QString::fromStdString( err ) : why );
        SAction *inv = new SRemoveZoneAction( trackPath_, slotIndex_, createdId_ );
        return { true, inv };
    }

    for( const SSamplerAttrList &l : layers_ ) {
        const QString r = linkSrcRefusal( l, false );
        if( !r.isEmpty() ) return refuse( r );
    }

    // Validate on a scratch copy first, so the program OBJECT is created only
    // for an add that is going to succeed (a refusal mutates nothing).
    const twSamplerAttrs zoneAttrs = toCore( zone_ );
    std::vector<twSamplerAttrs> layerAttrs;
    for( const SSamplerAttrList &l : layers_ ) layerAttrs.push_back( toCore( l ) );

    SSamplerProgram *prog = program( project, false, nullptr );
    {
        twSamplerProgramModel scratch = prog ? prog->model() : twSamplerProgramModel();
        std::string err;
        if( scratch.addZone( zoneAttrs, layerAttrs, &err ) == 0 )
            return refuse( QString::fromStdString( err ) );
    }
    if( !prog ) prog = program( project, true, &why );
    if( !prog ) return refuse( why );

    std::uint32_t id = 0;
    std::string   err;
    if( !prog->edit( [&]( twSamplerProgramModel &m ) {
            id = m.addZone( zoneAttrs, layerAttrs, &err );
            return id != 0 && m.zoneXml( id, &createdXml_, &createdIndex_ );
        }, &why ) )
        return refuse( why.isEmpty() ? QString::fromStdString( err ) : why );
    createdId_ = id;

    qInfo().noquote() << QStringLiteral( "add-zone: track %1 slot %2: zone %3 with %4 layer(s)" )
                             .arg( trackPath_ ).arg( slotIndex_ ).arg( id ).arg( layers_.size() );
    return { true, new SRemoveZoneAction( trackPath_, slotIndex_, id ) };
}

void SAddZoneAction::writeXml( QDomElement &elem ) const
{
    writeAddress( elem );
    writeAttributes( elem, zone_ );
    for( const SSamplerAttrList &l : layers_ ) {
        QDomElement le = elem.ownerDocument().createElement( QStringLiteral( "layer" ) );
        writeAttributes( le, l );
        elem.appendChild( le );
    }
}

bool SAddZoneAction::readXml( const QDomElement &elem, int /*version*/ )
{
    readAddress( elem );
    zone_ = valueAttributes( elem, {} );
    layers_.clear();
    for( QDomElement c = elem.firstChildElement( QStringLiteral( "layer" ) ); !c.isNull();
         c = c.nextSiblingElement( QStringLiteral( "layer" ) ) )
        layers_.append( valueAttributes( c, {} ) );
    return true;
}

QStringList SAddZoneAction::knownAttributes() const
{
    // `id`: an explicit zone id (QBX-265), validated by the core's wrapper.
    return addressAttributes() + names( twSamplerScope::Zone ) + QStringList{ QStringLiteral( "id" ) };
}

// =========================================================== remove-zone ====

SApplyResult SRemoveZoneAction::apply( SProject *project )
{
    QString why;
    if( zone_ == 0 ) return refuse( QStringLiteral( "no zone id" ) );
    SSamplerProgram *prog = program( project, false, &why );
    if( !prog ) return refuse( why );
    if( prog->isLibrary() ) {   // QBX-282: a stored hide, base zone or overlay zone alike
        SAction *inv = nullptr;
        if( !libraryEdit( prog, trackPath_, slotIndex_,
                          [&]( audio::twSamplerLibrary &l, std::string &err ) {
                              return l.recordHideZone( zone_, &err );
                          },
                          &inv, &why ) )
            return refuse( why );
        qInfo().noquote() << QStringLiteral( "remove-zone: track %1 slot %2: zone %3 hidden%4" )
                                 .arg( trackPath_ ).arg( slotIndex_ ).arg( zone_ ).arg( libraryNote() );
        return { true, inv };
    }
    std::string xml, err;
    std::size_t at = 0;
    if( !prog->edit( [&]( twSamplerProgramModel &m ) {
            return m.removeZone( zone_, &xml, &at, &err );
        }, &why ) )
        return refuse( why.isEmpty() ? QString::fromStdString( err ) : why );
    qInfo().noquote() << QStringLiteral( "remove-zone: track %1 slot %2: zone %3" )
                             .arg( trackPath_ ).arg( slotIndex_ ).arg( zone_ );
    return { true, new SReinsertZoneAction( trackPath_, slotIndex_, zone_, at, xml ) };
}

void SRemoveZoneAction::writeXml( QDomElement &elem ) const
{
    writeAddress( elem );
    elem.setAttribute( "zone", (qulonglong)zone_ );
}

bool SRemoveZoneAction::readXml( const QDomElement &elem, int /*version*/ )
{
    readAddress( elem );
    zone_ = (std::uint32_t)elem.attribute( "zone", "0" ).toULongLong();
    return true;
}

QStringList SRemoveZoneAction::knownAttributes() const
{
    return addressAttributes() << QStringLiteral( "zone" );
}

// ========================================================= reinsert-zone ====

SApplyResult SReinsertZoneAction::apply( SProject *project )
{
    QString why;
    SSamplerProgram *prog = program( project, false, &why );
    if( !prog ) return refuse( why );
    std::string err;
    if( !prog->edit( [&]( twSamplerProgramModel &m ) {
            if( !m.reinsertZone( xml_, at_, &err ) ) return false;
            if( !m.hasZone( zone_ ) ) {
                err = "the reinserted zone does not carry id " + std::to_string( zone_ );
                return false;
            }
            return true;
        }, &why ) )
        return refuse( why.isEmpty() ? QString::fromStdString( err ) : why );
    return { true, new SRemoveZoneAction( trackPath_, slotIndex_, zone_ ) };
}

void SReinsertZoneAction::writeXml( QDomElement &elem ) const
{
    writeAddress( elem );
    elem.setAttribute( "zone", (qulonglong)zone_ );
    elem.setAttribute( "at", (qulonglong)at_ );
    writeText( elem, xml_ );
}

bool SReinsertZoneAction::readXml( const QDomElement &elem, int /*version*/ )
{
    readAddress( elem );
    zone_ = (std::uint32_t)elem.attribute( "zone", "0" ).toULongLong();
    at_   = (std::size_t)elem.attribute( "at", "0" ).toULongLong();
    xml_  = elem.text().toStdString();
    return true;
}

QStringList SReinsertZoneAction::knownAttributes() const
{
    return addressAttributes() << QStringLiteral( "zone" ) << QStringLiteral( "at" );
}

// ============================================================= add-layer ====

SApplyResult SAddLayerAction::apply( SProject *project )
{
    QString why;
    SSamplerProgram *prog = program( project, false, &why );
    if( !prog ) return refuse( why );

    if( libDone_ || prog->isLibrary() ) {   // a LIBRARY instance (QBX-282), as add-zone's
        if( libDone_ ) {
            const SApplyResult r =
                redoLibraryAdd( prog, trackPath_, slotIndex_, libAfterBase_, libAfterOverlay_, &why );
            return r.applied ? r : refuse( why );
        }
        std::vector<std::uint32_t> zone;
        if( !parseIdList( zone_, zone ) || zone.size() != 1 )
            return refuse( QStringLiteral( "zone=\"%1\" is not one zone id" ).arg( zone_ ) );
        {
            const QString r = linkSrcRefusal( layer_, false );
            if( !r.isEmpty() ) return refuse( r );
        }
        const twSamplerAttrs attrs = toCore( layer_ );
        std::uint32_t id  = 0;
        SAction      *inv = nullptr;
        if( !libraryEdit( prog, trackPath_, slotIndex_,
                          [&]( audio::twSamplerLibrary &l, std::string &err ) {
                              id = l.recordAddLayer( zone.front(), attrs, &err );
                              return id != 0;
                          },
                          &inv, &why ) )
            return refuse( why );
        const SSamplerProgram::ProgramState after = prog->programState();
        libDone_         = true;
        libAfterBase_    = after.base;
        libAfterOverlay_ = after.overlay;
        qInfo().noquote() << QStringLiteral( "add-layer: track %1 slot %2: layer %3 in zone %4%5" )
                                 .arg( trackPath_ ).arg( slotIndex_ ).arg( id ).arg( zone.front() )
                                 .arg( libraryNote() );
        return { true, inv };
    }

    if( createdId_ != 0 ) {   // the redo, as add-zone's
        std::string err;
        if( !prog->edit( [&]( twSamplerProgramModel &m ) {
                return m.reinsertLayer( createdXml_, createdZone_, createdIndex_, &err );
            }, &why ) )
            return refuse( why.isEmpty() ? QString::fromStdString( err ) : why );
        return { true, new SRemoveLayerAction( trackPath_, slotIndex_, createdId_ ) };
    }

    std::vector<std::uint32_t> zone;
    if( !parseIdList( zone_, zone ) || zone.size() != 1 )
        return refuse( QStringLiteral( "zone=\"%1\" is not one zone id" ).arg( zone_ ) );
    {
        const QString r = linkSrcRefusal( layer_, false );
        if( !r.isEmpty() ) return refuse( r );
    }

    std::uint32_t id = 0;
    std::string   err;
    const twSamplerAttrs attrs = toCore( layer_ );
    if( !prog->edit( [&]( twSamplerProgramModel &m ) {
            id = m.addLayer( zone.front(), attrs, &err );
            return id != 0 && m.layerXml( id, &createdXml_, &createdZone_, &createdIndex_ );
        }, &why ) )
        return refuse( why.isEmpty() ? QString::fromStdString( err ) : why );
    createdId_ = id;
    qInfo().noquote() << QStringLiteral( "add-layer: track %1 slot %2: layer %3 in zone %4" )
                             .arg( trackPath_ ).arg( slotIndex_ ).arg( id ).arg( zone.front() );
    return { true, new SRemoveLayerAction( trackPath_, slotIndex_, id ) };
}

void SAddLayerAction::writeXml( QDomElement &elem ) const
{
    writeAddress( elem );
    elem.setAttribute( "zone", zone_ );
    writeAttributes( elem, layer_ );
}

bool SAddLayerAction::readXml( const QDomElement &elem, int /*version*/ )
{
    readAddress( elem );
    zone_  = elem.attribute( "zone" );
    layer_ = valueAttributes( elem, { QStringLiteral( "zone" ) } );
    return true;
}

QStringList SAddLayerAction::knownAttributes() const
{
    return addressAttributes() << QStringLiteral( "zone" ) << names( twSamplerScope::Layer );
}

// ========================================================== remove-layer ====

SApplyResult SRemoveLayerAction::apply( SProject *project )
{
    QString why;
    if( layer_ == 0 ) return refuse( QStringLiteral( "no layer id" ) );
    SSamplerProgram *prog = program( project, false, &why );
    if( !prog ) return refuse( why );
    if( prog->isLibrary() ) {   // QBX-282: a stored hide-layer
        SAction *inv = nullptr;
        if( !libraryEdit( prog, trackPath_, slotIndex_,
                          [&]( audio::twSamplerLibrary &l, std::string &err ) {
                              return l.recordHideLayer( layer_, &err );
                          },
                          &inv, &why ) )
            return refuse( why );
        qInfo().noquote() << QStringLiteral( "remove-layer: track %1 slot %2: layer %3 hidden%4" )
                                 .arg( trackPath_ ).arg( slotIndex_ ).arg( layer_ ).arg( libraryNote() );
        return { true, inv };
    }
    std::string   xml, err;
    std::uint32_t zone = 0;
    std::size_t   at   = 0;
    if( !prog->edit( [&]( twSamplerProgramModel &m ) {
            return m.removeLayer( layer_, &xml, &zone, &at, &err );
        }, &why ) )
        return refuse( why.isEmpty() ? QString::fromStdString( err ) : why );
    return { true, new SReinsertLayerAction( trackPath_, slotIndex_, layer_, zone, at, xml ) };
}

void SRemoveLayerAction::writeXml( QDomElement &elem ) const
{
    writeAddress( elem );
    elem.setAttribute( "layer", (qulonglong)layer_ );
}

bool SRemoveLayerAction::readXml( const QDomElement &elem, int /*version*/ )
{
    readAddress( elem );
    layer_ = (std::uint32_t)elem.attribute( "layer", "0" ).toULongLong();
    return true;
}

QStringList SRemoveLayerAction::knownAttributes() const
{
    return addressAttributes() << QStringLiteral( "layer" );
}

// ======================================================== reinsert-layer ====

SApplyResult SReinsertLayerAction::apply( SProject *project )
{
    QString why;
    SSamplerProgram *prog = program( project, false, &why );
    if( !prog ) return refuse( why );
    std::string err;
    if( !prog->edit( [&]( twSamplerProgramModel &m ) {
            if( !m.reinsertLayer( xml_, zone_, at_, &err ) ) return false;
            if( !m.hasLayer( layer_ ) ) {
                err = "the reinserted layer does not carry id " + std::to_string( layer_ );
                return false;
            }
            return true;
        }, &why ) )
        return refuse( why.isEmpty() ? QString::fromStdString( err ) : why );
    return { true, new SRemoveLayerAction( trackPath_, slotIndex_, layer_ ) };
}

void SReinsertLayerAction::writeXml( QDomElement &elem ) const
{
    writeAddress( elem );
    elem.setAttribute( "layer", (qulonglong)layer_ );
    elem.setAttribute( "zone", (qulonglong)zone_ );
    elem.setAttribute( "at", (qulonglong)at_ );
    writeText( elem, xml_ );
}

bool SReinsertLayerAction::readXml( const QDomElement &elem, int /*version*/ )
{
    readAddress( elem );
    layer_ = (std::uint32_t)elem.attribute( "layer", "0" ).toULongLong();
    zone_  = (std::uint32_t)elem.attribute( "zone", "0" ).toULongLong();
    at_    = (std::size_t)elem.attribute( "at", "0" ).toULongLong();
    xml_   = elem.text().toStdString();
    return true;
}

QStringList SReinsertLayerAction::knownAttributes() const
{
    return addressAttributes() << QStringLiteral( "layer" ) << QStringLiteral( "zone" )
                               << QStringLiteral( "at" );
}

// ===================================== set-zone / set-layer / set-sampler-program ===

QString SSetSamplerValuesAction::name() const
{
    switch( scope_ ) {
    case Scope::Program: return QStringLiteral( "set-sampler-program" );
    case Scope::Zone:    return QStringLiteral( "set-zone" );
    case Scope::Layer:   return QStringLiteral( "set-layer" );
    }
    return QStringLiteral( "set-zone" );
}

SApplyResult SSetSamplerValuesAction::apply( SProject *project )
{
    QString why;
    const twSamplerScope scope = scopeOf( scope_ );

    // The targets.
    bool all = false;
    std::vector<std::uint32_t> ids;
    if( scope_ != Scope::Program ) {
        if( selectorAttr_.isEmpty() )
            return refuse( scope_ == Scope::Zone
                               ? QStringLiteral( "no zone= or zones= (an id, a list or \"all\")" )
                               : QStringLiteral( "no layer= or layers=" ) );
        if( selector_ == QLatin1String( "all" ) ) {
            if( scope_ != Scope::Zone )
                return refuse( QStringLiteral( "the ALL scope is a zone scope (DESIGN §2.1)" ) );
            all = true;
        } else if( !parseIdList( selector_, ids ) ||
                   ( ( selectorAttr_ == QLatin1String( "zone" ) ||
                       selectorAttr_ == QLatin1String( "layer" ) ) && ids.size() != 1 ) ) {
            return refuse( QStringLiteral( "%1=\"%2\" is not %3" )
                               .arg( selectorAttr_, selector_,
                                     selectorAttr_.endsWith( QLatin1Char( 's' ) )
                                         ? QStringLiteral( "a list of ids or \"all\"" )
                                         : QStringLiteral( "one id or \"all\"" ) ) );
        }
    }

    {
        const QString r = linkSrcRefusal( values_, scope_ == Scope::Layer );
        if( !r.isEmpty() ) return refuse( r );
    }

    SSamplerProgram *prog = program( project, false, &why );
    if( !prog ) return refuse( why );

    // THE ASSET LINK (proposal 56 §4.7, Q3): src="asset:<name>" becomes
    // `link:<n>`. The name is resolved NOW; the link then holds the body, so a
    // later rename changes nothing (Q3.4).
    SSamplerAttrList values = values_;
    std::uint32_t mintedLink = 0;
    bool mintedNew = false;
    for( auto &a : values ) {
        if( a.first != QLatin1String( "src" ) || !a.second.startsWith( QLatin1String( "asset:" ) ) )
            continue;
        const QString assetName = a.second.mid( 6 );
        SObject *body = project ? project->asset( assetName ) : nullptr;
        if( !body ) return refuse( QStringLiteral( "there is no asset \"%1\"" ).arg( assetName ) );
        // DESIGN §6.2: a link whose asset contains the sampler's own track is
        // a render cycle, refused when it is made (Q3.3) -- through other
        // samplers' links too (Q3.q1).
        QString root = pathRoot();
        SObject *track = splacements::laneBySpec( project, trackPath_, root );
        if( !track ) return refuse( QStringLiteral( "no track at \"%1\"" ).arg( trackPath_ ) );
        QString via;
        if( ssampler::assetReachesTrack( body, track, &via ) )
            return refuse( QStringLiteral( "asset \"%1\" contains this sampler's own track \"%2\"%3: "
                                           "linking it would render the instrument into its own "
                                           "sample (a cycle)" )
                               .arg( assetName, track->getSName(),
                                     via.isEmpty() ? QString()
                                                   : QStringLiteral( " (%1)" ).arg( via ) ) );
        mintedNew  = prog->linkTarget( linkId_ ) != body;
        mintedLink = prog->linkAsset( body, linkId_ );
        a.second   = QStringLiteral( "link:%1" ).arg( mintedLink );
    }

    // The edits.
    std::vector<twSamplerEdit> edits;
    for( const auto &a : values ) {
        twSamplerEdit e;
        if( !toEdit( scope, a.first, a.second, e, &why ) ) return refuse( why );
        edits.push_back( std::move( e ) );
    }
    if( edits.empty() ) return refuse( QStringLiteral( "nothing to set" ) );

    // A LIBRARY INSTANCE (QBX-282): the core's set-zone / set-layer /
    // set-program in the overlay. ONE GESTURE IS ONE VERB PER TARGET (the
    // author's answer of 2026-11-07): the undo stack merges a gesture's steps
    // after each has applied, so a later step of the same gesture that finds
    // the instance as the previous step left it records from the state the
    // gesture STARTED from, replacing that step's verbs. The returned inverse
    // is the restore of that start, which is what one undo of the whole
    // gesture must put back.
    if( prog->isLibrary() ) {
        const QString key = mergeKey();
        const SSamplerProgram::LibraryGesture &g = prog->libraryGesture();
        const bool continuing = !key.isEmpty() && g.key == key &&
                                g.afterBase == prog->library()->baseXml() &&
                                g.afterOverlay == prog->library()->overlayXml();
        const SSamplerProgram::ProgramState start = continuing ? g.before : prog->programState();
        std::string err;
        if( !prog->editLibrary(
                [&]( audio::twSamplerLibrary &lib ) {
                    if( continuing ) {
                        audio::twSamplerLibrary from;
                        if( !audio::twSamplerLibrary::fromXml( start.base, start.overlay, from, &err ) )
                            return false;
                        from.raiseOverlayNextId( lib.overlayNextId() );
                        lib = from;
                    }
                    return lib.recordSet( scope, all, ids, edits, &err );
                },
                &why ) ) {
            if( mintedNew ) prog->forgetLink( mintedLink );   // a refusal mutates nothing
            return refuse( err.empty() ? why : QString::fromStdString( err ) );
        }
        prog->setLibraryGesture( { key, start, prog->library()->baseXml(), prog->library()->overlayXml() } );
        if( mintedLink ) linkId_ = mintedLink;
        qInfo().noquote() << QStringLiteral( "%1: track %2 slot %3: %4 set%5" )
                                 .arg( name(), trackPath_ ).arg( slotIndex_ )
                                 .arg( selectorAttr_.isEmpty() ? QStringLiteral( "the program" )
                                                               : selectorAttr_ + QLatin1Char( '=' ) + selector_ )
                                 .arg( continuing ? libraryNote() + QStringLiteral( " (the same gesture)" )
                                                  : libraryNote() );
        return { true, restoreStateOf( trackPath_, slotIndex_, start ) };
    }

    std::vector<twSamplerPrior> prior;
    std::string err;
    if( !prog->edit( [&]( twSamplerProgramModel &m ) {
            return m.set( scope, all, ids, edits, &prior, &err );
        }, &why ) ) {
        if( mintedNew ) prog->forgetLink( mintedLink );   // a refusal mutates nothing
        return refuse( why.isEmpty() ? QString::fromStdString( err ) : why );
    }
    if( mintedLink ) {
        linkId_ = mintedLink;
        qInfo().noquote() << QStringLiteral( "set-layer: track %1 slot %2: layer(s) %3 linked to "
                                             "link %4" )
                                 .arg( trackPath_ ).arg( slotIndex_ ).arg( selector_ )
                                 .arg( mintedLink );
    }

    return { true, new SRestoreSamplerValuesAction( trackPath_, slotIndex_, scopeText( scope ),
                                                    fromCore( prior ) ) };
}

void SSetSamplerValuesAction::writeXml( QDomElement &elem ) const
{
    writeAddress( elem );
    if( !selectorAttr_.isEmpty() ) elem.setAttribute( selectorAttr_, selector_ );
    writeAttributes( elem, values_ );
}

bool SSetSamplerValuesAction::readXml( const QDomElement &elem, int /*version*/ )
{
    readAddress( elem );
    QStringList selectors;
    if( scope_ == Scope::Zone )  selectors = { QStringLiteral( "zone" ), QStringLiteral( "zones" ) };
    if( scope_ == Scope::Layer ) selectors = { QStringLiteral( "layer" ), QStringLiteral( "layers" ) };
    selectorAttr_.clear();
    selector_.clear();
    for( const QString &s : selectors ) {
        if( !elem.hasAttribute( s ) ) continue;
        if( !selectorAttr_.isEmpty() ) return false;   // zone= AND zones= is ambiguous
        selectorAttr_ = s;
        selector_     = elem.attribute( s );
    }
    values_ = valueAttributes( elem, selectors );
    // A script's `gesture="n"` (QBX-206; QBX-279 for these verbs): two
    // elements naming one number are one gesture and merge (mergeWith). Offset
    // into the script range, as set-track-volume does, so a script's small
    // numbers never meet a token a real knob drag minted.
    if( elem.hasAttribute( QStringLiteral( "gesture" ) ) ) {
        const qulonglong g = elem.attribute( QStringLiteral( "gesture" ) ).toULongLong();
        if( g ) setGesture( SCRIPT_GESTURE_BASE + g );
    }
    return true;
}

namespace {
// Edits that cannot merge: an asset link (its first apply minted a link) and
// a RELATIVE value (two `+1` in one gesture applied +2, and a merged forward
// holding only the later `+1` would redo half of it).
bool linksAnAsset( const SSamplerAttrList &values )
{
    for( const auto &a : values ) {
        if( a.first == QLatin1String( "src" ) && a.second.startsWith( QLatin1String( "asset:" ) ) )
            return true;
        if( a.second.startsWith( QLatin1Char( '+' ) ) || a.second.startsWith( QLatin1Char( '-' ) ) )
            return true;
    }
    return false;
}
QStringList attrNames( const SSamplerAttrList &values )
{
    QStringList out;
    for( const auto &a : values ) out << a.first;
    return out;
}
}  // namespace

QString SSetSamplerValuesAction::mergeKey() const
{
    if( linksAnAsset( values_ ) ) return QString();
    return QStringLiteral( "%1:%2:%3:%4:%5=%6:%7" )
               .arg( name(), pathRoot_, trackPath_ )
               .arg( slotIndex_ )
               .arg( selectorAttr_, selector_, attrNames( values_ ).join( QLatin1Char( ',' ) ) )
           + gestureKeySuffix();
}

bool SSetSamplerValuesAction::mergeWith( const SAction *later )
{
    const auto *o = dynamic_cast<const SSetSamplerValuesAction *>( later );
    if( !o || o->scope_ != scope_ || o->trackPath_ != trackPath_ || o->slotIndex_ != slotIndex_ ||
        o->selectorAttr_ != selectorAttr_ || o->selector_ != selector_ ||
        attrNames( o->values_ ) != attrNames( values_ ) || linksAnAsset( values_ ) ||
        linksAnAsset( o->values_ ) || !sameGesture( o ) )
        return false;
    values_ = o->values_;
    return true;
}

QStringList SSetSamplerValuesAction::knownAttributes() const
{
    QStringList out = addressAttributes();
    if( scope_ == Scope::Zone )  out << QStringLiteral( "zone" ) << QStringLiteral( "zones" );
    if( scope_ == Scope::Layer ) out << QStringLiteral( "layer" ) << QStringLiteral( "layers" );
    return out + names( scopeOf( scope_ ) ) + QStringList{ QStringLiteral( "gesture" ) };
}

// =================================================== restore-sampler-values ===

SApplyResult SRestoreSamplerValuesAction::apply( SProject *project )
{
    QString why;
    twSamplerScope scope;
    if( !scopeFromText( scope_, scope ) )
        return refuse( QStringLiteral( "scope=\"%1\" is not program, zone or layer" ).arg( scope_ ) );
    std::vector<twSamplerPrior> prior;
    for( const Prior &p : prior_ ) prior.push_back( { p.id, p.attr.toStdString(), p.value.toStdString() } );

    SSamplerProgram *prog = program( project, false, &why );
    if( !prog ) return refuse( why );
    std::vector<twSamplerPrior> replaced;
    std::string err;
    if( !prog->edit( [&]( twSamplerProgramModel &m ) {
            return m.restore( scope, prior, &replaced, &err );
        }, &why ) )
        return refuse( why.isEmpty() ? QString::fromStdString( err ) : why );
    return { true, new SRestoreSamplerValuesAction( trackPath_, slotIndex_, scope_,
                                                    fromCore( replaced ) ) };
}

void SRestoreSamplerValuesAction::writeXml( QDomElement &elem ) const
{
    writeAddress( elem );
    elem.setAttribute( "scope", scope_ );
    for( const Prior &p : prior_ ) {
        QDomElement pe = elem.ownerDocument().createElement( QStringLiteral( "prior" ) );
        pe.setAttribute( "id", (qulonglong)p.id );
        pe.setAttribute( "attr", p.attr );
        pe.setAttribute( "value", p.value );
        elem.appendChild( pe );
    }
}

bool SRestoreSamplerValuesAction::readXml( const QDomElement &elem, int /*version*/ )
{
    readAddress( elem );
    scope_ = elem.attribute( "scope", "zone" );
    prior_.clear();
    for( QDomElement c = elem.firstChildElement( QStringLiteral( "prior" ) ); !c.isNull();
         c = c.nextSiblingElement( QStringLiteral( "prior" ) ) )
        prior_.append( { (std::uint32_t)c.attribute( "id", "0" ).toULongLong(), c.attribute( "attr" ),
                         c.attribute( "value" ) } );
    return true;
}

QStringList SRestoreSamplerValuesAction::knownAttributes() const
{
    return addressAttributes() << QStringLiteral( "scope" );
}

// ========================================================== select-zones ====

SApplyResult SSelectZonesAction::apply( SProject *project )
{
    QString why;
    const bool replace = mode_ == QLatin1String( "replace" );
    const bool add     = mode_ == QLatin1String( "add" );
    const bool toggle  = mode_ == QLatin1String( "toggle" );
    if( !replace && !add && !toggle )
        return refuse( QStringLiteral( "mode=\"%1\" is not replace, add or toggle" ).arg( mode_ ) );

    SSamplerProgram *prog = program( project, false, &why );
    if( !prog ) return refuse( why );

    QVector<std::uint32_t> named;
    if( zones_ == QLatin1String( "all" ) ) {
        for( std::uint32_t id : prog->model().zoneIds() ) named.append( id );
    } else if( !zones_.trimmed().isEmpty() ) {
        std::vector<std::uint32_t> ids;
        if( !parseIdList( zones_, ids ) )
            return refuse( QStringLiteral( "zones=\"%1\" is not a list of zone ids, \"all\" or "
                                           "empty" ).arg( zones_ ) );
        for( std::uint32_t id : ids ) {
            if( !prog->model().hasZone( id ) )
                return refuse( QStringLiteral( "no zone with id %1" ).arg( id ) );
            if( !named.contains( id ) ) named.append( id );
        }
    } else if( !replace ) {
        return refuse( QStringLiteral( "an empty zones= only makes sense with mode=\"replace\"" ) );
    }

    const QVector<std::uint32_t> before = prog->rawSelection();
    QVector<std::uint32_t> after;
    if( replace ) {
        after = named;
    } else {
        after = prog->selectedZones();
        for( std::uint32_t id : named ) {
            const int at = after.indexOf( id );
            if( at < 0 ) after.append( id );
            else if( toggle ) after.remove( at );
        }
    }
    prog->setSelection( after );
    qInfo().noquote() << QStringLiteral( "select-zones: track %1 slot %2: selected [%3]" )
                             .arg( trackPath_ ).arg( slotIndex_ ).arg( idListText( after ) );
    return { true, new SSelectZonesAction( trackPath_, slotIndex_, idListText( before ),
                                           QStringLiteral( "replace" ) ) };
}

void SSelectZonesAction::writeXml( QDomElement &elem ) const
{
    writeAddress( elem );
    elem.setAttribute( "zones", zones_ );
    elem.setAttribute( "mode", mode_ );
}

bool SSelectZonesAction::readXml( const QDomElement &elem, int /*version*/ )
{
    readAddress( elem );
    zones_ = elem.attribute( "zones" );
    mode_  = elem.attribute( "mode", "replace" );
    return true;
}

QStringList SSelectZonesAction::knownAttributes() const
{
    return addressAttributes() << QStringLiteral( "zones" ) << QStringLiteral( "mode" );
}

// ========================================================= registration =====

static const bool s_reg_sampler_verbs = [] {
    SActionRegistry &r = SActionRegistry::instance();
    r.registerType( QStringLiteral( "add-zone" ), [] { return new SAddZoneAction; } );
    r.registerType( QStringLiteral( "remove-zone" ), [] { return new SRemoveZoneAction; } );
    r.registerType( QStringLiteral( "reinsert-zone" ), [] { return new SReinsertZoneAction; } );
    r.registerType( QStringLiteral( "add-layer" ), [] { return new SAddLayerAction; } );
    r.registerType( QStringLiteral( "remove-layer" ), [] { return new SRemoveLayerAction; } );
    r.registerType( QStringLiteral( "reinsert-layer" ), [] { return new SReinsertLayerAction; } );
    r.registerType( QStringLiteral( "set-zone" ), [] {
        return new SSetSamplerValuesAction( SSetSamplerValuesAction::Scope::Zone );
    } );
    r.registerType( QStringLiteral( "set-layer" ), [] {
        return new SSetSamplerValuesAction( SSetSamplerValuesAction::Scope::Layer );
    } );
    r.registerType( QStringLiteral( "set-sampler-program" ), [] {
        return new SSetSamplerValuesAction( SSetSamplerValuesAction::Scope::Program );
    } );
    r.registerType( QStringLiteral( "restore-sampler-values" ),
                    [] { return new SRestoreSamplerValuesAction; } );
    r.registerType( QStringLiteral( "select-zones" ), [] { return new SSelectZonesAction; } );
    return true;
}();
