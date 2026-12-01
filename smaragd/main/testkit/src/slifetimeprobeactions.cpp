#include "app/testkit/slifetimeprobeactions.h"

#include <QDebug>
#include <QDomElement>

#include "app/actions/sactionregistry.h"

namespace {
int s_made = 0;
int s_live = 0;

// The inverse: not a registered verb, only ever made by probe-lifetime.
class SProbeLifetimeInverse : public SAction
{
public:
    explicit SProbeLifetimeInverse( bool fail ) : fail_( fail )
    {
        SProbeLifetimeAction::noteMade();
    }
    ~SProbeLifetimeInverse() override { SProbeLifetimeAction::noteDeleted(); }

    QString name() const override { return QStringLiteral( "probe-lifetime-inverse" ); }
    SApplyResult apply( SProject *project ) override
    {
        if( !project ) return { false, nullptr };
        if( fail_ ) {
            qWarning().noquote() << "probe-lifetime: the inverse refuses (failInverse)";
            return { false, nullptr };
        }
        // The redo: a FRESH object, owned by whoever applied this inverse.
        return { true, SProbeLifetimeAction::madeByApply() };
    }
    void writeXml( QDomElement & ) const override {}
    bool readXml( const QDomElement &, int ) override { return false; }

private:
    bool fail_;
};
}  // namespace

int SProbeLifetimeAction::made() { return s_made; }
int SProbeLifetimeAction::live() { return s_live; }
void SProbeLifetimeAction::noteMade() { ++s_made; ++s_live; }
void SProbeLifetimeAction::noteDeleted() { --s_live; }

SProbeLifetimeAction *SProbeLifetimeAction::madeByApply()
{
    auto *p = new SProbeLifetimeAction;
    p->counted_ = true;
    noteMade();
    return p;
}

SProbeLifetimeAction::~SProbeLifetimeAction()
{
    if( counted_ ) noteDeleted();
}

SApplyResult SProbeLifetimeAction::apply( SProject *project )
{
    if( !project ) return { false, nullptr };
    if( fail_ ) {
        qWarning().noquote() << "probe-lifetime: refuses (fail)";
        return { false, nullptr };
    }
    return { true, new SProbeLifetimeInverse( failInverse_ ) };
}

void SProbeLifetimeAction::writeXml( QDomElement &elem ) const
{
    if( fail_ ) elem.setAttribute( "fail", 1 );
    if( failInverse_ ) elem.setAttribute( "failInverse", 1 );
}

bool SProbeLifetimeAction::readXml( const QDomElement &elem, int )
{
    fail_        = elem.attribute( "fail", "0" ) == QLatin1String( "1" );
    failInverse_ = elem.attribute( "failInverse", "0" ) == QLatin1String( "1" );
    return true;
}

SApplyResult SAssertLifetimeProbeAction::apply( SProject * )
{
    const int made = SProbeLifetimeAction::made();
    const int live = SProbeLifetimeAction::live();
    const bool ok = ( made_ < 0 || made == made_ ) && ( live_ < 0 || live == live_ );
    if( !ok )
        qWarning().noquote() << "assert-lifetime-probe FAILED: want made=" << made_
                             << "live=" << live_ << "; got made=" << made
                             << "live=" << live;
    else
        qInfo().noquote() << "assert-lifetime-probe OK: made=" << made << "live=" << live;
    return { ok, nullptr };
}

void SAssertLifetimeProbeAction::writeXml( QDomElement &elem ) const
{
    if( made_ >= 0 ) elem.setAttribute( "made", made_ );
    if( live_ >= 0 ) elem.setAttribute( "live", live_ );
}

bool SAssertLifetimeProbeAction::readXml( const QDomElement &elem, int )
{
    bool ok = true;
    made_ = elem.hasAttribute( "made" ) ? elem.attribute( "made" ).toInt( &ok ) : -1;
    if( !ok ) return false;
    live_ = elem.hasAttribute( "live" ) ? elem.attribute( "live" ).toInt( &ok ) : -1;
    if( !ok ) return false;
    // An element that checks nothing passes on anything: refuse it.
    return made_ >= 0 || live_ >= 0;
}

static const bool s_reg_probe_lifetime = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "probe-lifetime" ),
        []{ return new SProbeLifetimeAction; } ), true );

static const bool s_reg_assert_lifetime_probe = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "assert-lifetime-probe" ),
        []{ return new SAssertLifetimeProbeAction; } ), true );
