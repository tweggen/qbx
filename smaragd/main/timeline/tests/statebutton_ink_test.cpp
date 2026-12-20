// Gate for QBX-354: every colour pair app/timeline/sstatebutton.h names -- the
// track head's M/S/R/T/G/I/A buttons in every state, including the hover and
// pressed faces and all six automation modes -- reaches WCAG AA, 4.5:1, and
// what a button's own style sheet is read back as (SStateButton::painted, the
// head's `ink=` seam) is exactly what the table built it from.
//
// The .qxa case `track_head_button_contrast` reads the same through the REAL
// head. This test is the exhaustive half: the hover/pressed faces and the
// modes a case would need a lane per mode to reach.

#include "app/timeline/sstatebutton.h"

#include <QApplication>
#include <QPushButton>
#include <QString>

#include <cmath>
#include <cstdio>
#include <utility>

namespace {

int g_failures = 0;

void check( bool ok, const QString &what )
{
    std::printf( "%s %s\n", ok ? "ok  " : "FAIL", qPrintable( what ) );
    if( !ok ) ++g_failures;
}

// WCAG 2.x, written out here rather than borrowed from the code under test.
double channel( int c )
{
    const double s = c / 255.0;
    return s <= 0.04045 ? s / 12.92 : std::pow( ( s + 0.055 ) / 1.055, 2.4 );
}
double contrast( const QColor &a, const QColor &b )
{
    auto lum = []( const QColor &c ) {
        return 0.2126 * channel( c.red() ) + 0.7152 * channel( c.green() )
             + 0.0722 * channel( c.blue() );
    };
    double x = lum( a ), y = lum( b );
    if( x < y ) std::swap( x, y );
    return ( x + 0.05 ) / ( y + 0.05 );
}

void checkInk( const QString &what, const SStateButton::Ink &i )
{
    const double cr = contrast( i.face, i.letter );
    check( i.face.isValid() && i.letter.isValid() && cr >= 4.5,
           QStringLiteral( "%1: %2 on %3 = %4:1 (>= 4.5)" )
               .arg( what, i.letter.name(), i.face.name() ).arg( cr, 0, 'f', 2 ) );
}

bool same( const SStateButton::Ink &a, const SStateButton::Ink &b )
{
    return a.face == b.face && a.letter == b.letter;
}

} // namespace

// This test's main(): run as `smaragd --unit-test statebutton_ink_test` (QBX-471),
// registered by smaragd_unit_test() in main/CMakeLists.txt.
int smaragdUnitTest_statebutton_ink_test( int argc, char **argv )
{
    QApplication app( argc, argv );   // a QPushButton needs one; offscreen

    // The oracle itself, on the two pairs everybody knows.
    check( std::abs( contrast( Qt::black, Qt::white ) - 21.0 ) < 1e-9,
           QStringLiteral( "oracle: black on white is 21:1" ) );
    check( std::abs( contrast( QColor( "#767676" ), Qt::white ) - 4.54 ) < 0.01,
           QStringLiteral( "oracle: #767676 on white is 4.54:1" ) );

    using K = SStateButton::Kind;
    const std::pair<K, const char *> kinds[] = {
        { K::Mute, "M" }, { K::Solo, "S" }, { K::Arm, "R" }, { K::Takes, "T" },
        { K::Group, "G" }, { K::Instrument, "I" }, { K::Monitor, "Mon" } };

    checkInk( QStringLiteral( "released" ), SStateButton::released() );
    checkInk( QStringLiteral( "released:hover" ), SStateButton::releasedHover() );
    checkInk( QStringLiteral( "released:pressed" ), SStateButton::releasedPressed() );
    for( const auto &k : kinds )
        checkInk( QStringLiteral( "%1 engaged" ).arg( QLatin1String( k.second ) ),
                  SStateButton::engaged( k.first ) );

    const std::pair<SAutomationMode, const char *> modes[] = {
        { SAutomationMode::Off, "off" }, { SAutomationMode::Trim, "trim" },
        { SAutomationMode::Read, "read" }, { SAutomationMode::Touch, "touch" },
        { SAutomationMode::Latch, "latch" }, { SAutomationMode::Write, "write" } };
    for( const auto &m : modes )
        checkInk( QStringLiteral( "A %1" ).arg( QLatin1String( m.second ) ),
                  SStateButton::automation( m.first ) );

    // THE READ-BACK. A button carrying a sheet from the table reads back as the
    // table, in both states, with an explicit face -- so the seam reports what
    // the sheet paints.
    for( const auto &k : kinds ) {
        QPushButton b;
        b.setStyleSheet( SStateButton::styleSheet( k.first ) );
        const SStateButton::Painted p = SStateButton::painted( &b );
        const QString tag = QLatin1String( k.second );
        if( k.first == K::Instrument ) {
            check( same( p.rest, SStateButton::engaged( k.first ) ) && !p.hasEngaged,
                   tag + QStringLiteral( ": one state, read back as the table" ) );
        } else {
            check( same( p.rest, SStateButton::released() ),
                   tag + QStringLiteral( ": released read back as the table" ) );
            check( p.hasEngaged && same( p.engaged, SStateButton::engaged( k.first ) ),
                   tag + QStringLiteral( ": engaged read back as the table" ) );
        }
    }
    for( const auto &m : modes ) {
        QPushButton b;
        b.setStyleSheet( SStateButton::automationStyleSheet( m.first ) );
        check( same( SStateButton::painted( &b ).rest, SStateButton::automation( m.first ) ),
               QStringLiteral( "A %1 read back as the table" ).arg( QLatin1String( m.second ) ) );
    }

    // A FACE WITHOUT A BORDER IS NOT A FACE: the style's native panel paints
    // it, so the seam must not claim the declared colour. And a sheet that
    // states no colour reads `native`, which no contrast gate can pass.
    {
        QPushButton b;
        b.setStyleSheet( QStringLiteral( "QPushButton { background:#3a3a3a; color:#d0d0d0; }" ) );
        const SStateButton::Painted p = SStateButton::painted( &b );
        check( !p.rest.face.isValid() && p.rest.letter == QColor( "#d0d0d0" ),
               QStringLiteral( "borderless face reads as native" ) );
        b.setStyleSheet( QStringLiteral( "QPushButton { color:#303030; }"
                                         "QPushButton:checked { background:#d04040; color:white; }" ) );
        check( SStateButton::describe( QStringLiteral( "M" ), &b )
                   == QStringLiteral( "M.rest:native/#303030,M.on:native/#ffffff" ),
               QStringLiteral( "the pre-QBX-354 sheet describes as native faces: " )
                   + SStateButton::describe( QStringLiteral( "M" ), &b ) );
    }

    std::printf( "%s (%d failure%s)\n", g_failures ? "FAILED" : "PASSED",
                 g_failures, g_failures == 1 ? "" : "s" );
    return g_failures ? 1 : 0;
}
