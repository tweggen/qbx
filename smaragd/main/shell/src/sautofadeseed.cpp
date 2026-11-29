#include "app/shell/sautofadeseed.h"
#include "app/servicesui/soptions.h"
#include "app/shell/ssettings.h"
#include "app/model/sproject.h"
#include "app/model/sprojectprops.h"

#include <QString>
#include <algorithm>
#include <cmath>

namespace sautofadeseed {

double seedMs()
{
    const double fallback = SOpt::def( SOpt::AutoFadeMs ).toDouble();
    bool ok = false;
    // QVariant's string-to-double is QString::toDouble, which is the C locale
    // whatever LC_NUMERIC says -- never strtod (the qbx rule for parsing).
    const double ms =
        SSettings::instance().value( SOpt::AutoFadeMs, fallback ).toDouble( &ok );
    // A key that is there but is not a number is as good as absent; a NaN must
    // not travel into a project, where msOf() would read it as "off" and the
    // file would then carry it forever.
    if( !ok || !std::isfinite( ms ) ) return fallback;
    // The Options control's own range. Negative means nothing; above 100 ms an
    // "auto-fade" is an audible fade, which is a choice for the clip, not a
    // default for every edge of every new project.
    return std::clamp( ms, 0.0, 100.0 );
}

void seedInto( SProject *project )
{
    if( !project ) return;
    project->setProp( QString::fromLatin1( SProjectProps::AutoFadeMs ), seedMs() );
}

} // namespace sautofadeseed
