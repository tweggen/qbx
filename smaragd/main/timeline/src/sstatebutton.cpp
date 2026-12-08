#include "app/timeline/sstatebutton.h"

#include <QPushButton>
#include <QStringList>


namespace SStateButton {

namespace {

// The released face is the automation button's old "Off" face, so every
// button that is not engaged now shares one neutral body. The letter is the
// author's light grey: 7.4:1 on it.
const char *const kReleasedFace    = "#3a3a3a";
const char *const kReleasedHover   = "#4a4a4a";   // 5.7:1 under the letter
const char *const kReleasedPressed = "#555555";   // 4.8:1 under the letter
const char *const kReleasedLetter  = "#d0d0d0";
const char *const kReleasedBorder  = "#1e1e1e";

// The pre-QBX-354 face of each engaged state, and what changed:
//   Mute  #d04040 / white  4.7:1  unchanged
//   Solo  #e0c020 / black 11.7:1  unchanged
//   Arm   #c04040 / white  5.2:1  unchanged
//   Takes #4080c0 / white  4.1:1  -> #3070b0, 5.2:1 (the Read mode's blue)
//   Group #40a060 / white  3.3:1  -> #2e8048, 4.9:1
//   Instr #6050a0 / white  6.7:1  unchanged
// and the one added since:
//   Monitor (lit) #1f7a80 / white 5.1:1  (QBX-143: a teal, apart from Group's
//                                         green and Takes' blue beside it)
Ink ink( const char *face, const char *letter )
{
    return { QColor( QLatin1String( face ) ), QColor( QLatin1String( letter ) ) };
}

QString rule( const QString &selector, const Ink &i, const QColor &border )
{
    return QStringLiteral( "%1 { background:%2; color:%3; border:1px solid %4;"
                           " border-radius:3px; }" )
        .arg( selector, i.face.name(), i.letter.name(), border.name() );
}

QString faceOnly( const QString &selector, const QColor &face )
{
    return QStringLiteral( "%1 { background:%2; }" ).arg( selector, face.name() );
}

// The released look plus its hover and pressed faces. `:checked` comes after
// these in every sheet: equal specificity, so the later rule wins, and a
// checked button under the pointer keeps its engaged face.
QString releasedRules()
{
    return rule( QStringLiteral( "QPushButton" ), released(),
                 QColor( QLatin1String( kReleasedBorder ) ) )
         + faceOnly( QStringLiteral( "QPushButton:hover" ), releasedHover().face )
         + faceOnly( QStringLiteral( "QPushButton:pressed" ), releasedPressed().face );
}

// One `{ ... }` body of a style sheet, as the few properties this file uses.
struct Decl {
    QColor face, letter;
    bool   border = false;
};

Decl parseBody( const QString &body )
{
    Decl d;
    for( const QString &item : body.split( QLatin1Char( ';' ), Qt::SkipEmptyParts ) ) {
        const int colon = item.indexOf( QLatin1Char( ':' ) );
        if( colon < 0 ) continue;
        const QString prop  = item.left( colon ).trimmed().toLower();
        const QString value = item.mid( colon + 1 ).trimmed();
        if( prop == QLatin1String( "background" )
            || prop == QLatin1String( "background-color" ) )
            d.face = QColor( value );
        else if( prop == QLatin1String( "color" ) )
            d.letter = QColor( value );
        else if( prop == QLatin1String( "border" ) || prop == QLatin1String( "border-width" ) )
            d.border = !value.startsWith( QLatin1String( "none" ) )
                    && !value.startsWith( QLatin1Char( '0' ) );
    }
    return d;
}

QString spell( const QColor &c ) { return c.isValid() ? c.name() : QStringLiteral( "native" ); }

} // namespace

Ink released()        { return ink( kReleasedFace, kReleasedLetter ); }
Ink releasedHover()   { return ink( kReleasedHover, kReleasedLetter ); }
Ink releasedPressed() { return ink( kReleasedPressed, kReleasedLetter ); }

Ink engaged( Kind k )
{
    switch( k ) {
        case Kind::Mute:       return ink( "#d04040", "#ffffff" );
        case Kind::Solo:       return ink( "#e0c020", "#000000" );
        case Kind::Arm:        return ink( "#c04040", "#ffffff" );
        case Kind::Takes:      return ink( "#3070b0", "#ffffff" );
        case Kind::Group:      return ink( "#2e8048", "#ffffff" );
        case Kind::Instrument: return ink( "#6050a0", "#ffffff" );
        case Kind::Monitor:    return ink( "#1f7a80", "#ffffff" );
    }
    return released();
}

Ink automation( SAutomationMode m )
{
    // Before QBX-354: Off was #909090 on #3a3a3a (3.6:1) and Touch white on
    // #b08030 (3.5:1). Off now IS the released look; Touch is darkened.
    switch( m ) {
        case SAutomationMode::Off:   return released();
        case SAutomationMode::Trim:  return ink( "#4a5a6a", "#ffffff" );
        case SAutomationMode::Read:  return ink( "#3070b0", "#ffffff" );
        case SAutomationMode::Touch: return ink( "#946a20", "#ffffff" );
        case SAutomationMode::Latch: return ink( "#a05010", "#ffffff" );
        case SAutomationMode::Write: return ink( "#c02020", "#ffffff" );
    }
    return released();
}

QString styleSheet( Kind k )
{
    const Ink on = engaged( k );
    if( k == Kind::Instrument )        // not checkable: its one state
        return rule( QStringLiteral( "QPushButton" ), on, on.face.darker( 160 ) );
    return releasedRules()
         + rule( QStringLiteral( "QPushButton:checked" ), on, on.face.darker( 160 ) );
}

QString automationStyleSheet( SAutomationMode m )
{
    if( m == SAutomationMode::Off ) return releasedRules();
    const Ink i = automation( m );
    return rule( QStringLiteral( "QPushButton" ), i, i.face.darker( 160 ) );
}

Painted painted( const QPushButton *b )
{
    Painted p;
    if( !b ) return p;
    Decl rest, checked;
    bool sawChecked = false;
    const QString sheet = b->styleSheet();
    int pos = 0;
    while( true ) {
        const int open = sheet.indexOf( QLatin1Char( '{' ), pos );
        if( open < 0 ) break;
        const int close = sheet.indexOf( QLatin1Char( '}' ), open );
        if( close < 0 ) break;
        const QString selector = sheet.mid( pos, open - pos ).trimmed();
        const Decl d = parseBody( sheet.mid( open + 1, close - open - 1 ) );
        if( selector == QLatin1String( "QPushButton" ) ) {
            if( d.face.isValid() )   rest.face   = d.face;
            if( d.letter.isValid() ) rest.letter = d.letter;
            rest.border = rest.border || d.border;
        } else if( selector == QLatin1String( "QPushButton:checked" ) ) {
            sawChecked = true;
            if( d.face.isValid() )   checked.face   = d.face;
            if( d.letter.isValid() ) checked.letter = d.letter;
            checked.border = checked.border || d.border;
        }
        pos = close + 1;
    }
    // The checked button is painted by BOTH rules, the more specific one
    // winning property by property -- the stylesheet cascade.
    Decl on = rest;
    if( checked.face.isValid() )   on.face   = checked.face;
    if( checked.letter.isValid() ) on.letter = checked.letter;
    on.border = rest.border || checked.border;

    p.rest    = { rest.border ? rest.face : QColor(), rest.letter };
    p.engaged = { on.border ? on.face : QColor(), on.letter };
    p.hasEngaged = sawChecked;
    return p;
}

QString describe( const QString &tag, const QPushButton *b )
{
    const Painted p = painted( b );
    QString s = QStringLiteral( "%1.rest:%2/%3" )
                    .arg( tag, spell( p.rest.face ), spell( p.rest.letter ) );
    if( p.hasEngaged )
        s += QStringLiteral( ",%1.on:%2/%3" )
                 .arg( tag, spell( p.engaged.face ), spell( p.engaged.letter ) );
    return s;
}

} // namespace SStateButton
