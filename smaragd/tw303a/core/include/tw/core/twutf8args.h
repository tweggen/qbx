#ifndef _TWUTF8ARGS_H_
#define _TWUTF8ARGS_H_

// A program's command-line arguments as UTF-8, on every platform (QBX-403).
//
// The engine's paths are UTF-8 std::strings (see twutf8path.h). A program that
// takes a PATH on its command line must therefore read its arguments as UTF-8,
// and on Windows `main( int argc, char **argv )` does not: the CRT builds the
// narrow argv from the wide command line in the ANSI code page. A character
// outside that code page (a CJK folder) arrives as '?', so the path names
// nothing; one inside it (the 'ö' of C:\Users\Jörg) arrives as a cp1252 byte,
// which is not UTF-8, so twUtf8ToWide() and every widen() after it fail.
//
// twUtf8Args() reads the arguments again from the WIDE command line
// (GetCommandLineW + CommandLineToArgvW) and converts each to UTF-8. Elsewhere
// argv already is UTF-8 and is copied as it is. The app side needs nothing:
// QProcess hands its QString arguments to CreateProcessW as UTF-16.
//
// Why not wmain(): MinGW needs -municode for it, which changes the entry point
// of the whole target for both toolchains, and a program that also has to
// build as main() on every other platform then carries two entry points. This
// keeps main() and changes only what the program reads.
//
// Header-only. On Windows a caller links shell32 (CommandLineToArgvW); MinGW
// and MSVC both link it by default, and smaragd_pluginprobe names it anyway.

#include <string>
#include <vector>

#ifdef _WIN32

#ifndef NOMINMAX
#define NOMINMAX   // keep min/max macros out of the includers
#endif
#include <windows.h>
#include <shellapi.h>

#include <cwchar>

// UTF-16 to UTF-8, the inverse of twUtf8ToWide (twutf8path.h). An invalid
// sequence (a lone surrogate) yields an empty string, as twUtf8ToWide does for
// invalid UTF-8: the caller then reports a failure instead of opening a
// different name.
inline std::string twWideToUtf8( const wchar_t *wide )
{
    if( !wide ) return std::string();
    const int len = (int)std::wcslen( wide );
    if( len == 0 ) return std::string();
    const int n = WideCharToMultiByte( CP_UTF8, WC_ERR_INVALID_CHARS, wide, len,
                                       nullptr, 0, nullptr, nullptr );
    if( n <= 0 ) return std::string();
    std::string utf8( (std::size_t)n, '\0' );
    WideCharToMultiByte( CP_UTF8, WC_ERR_INVALID_CHARS, wide, len, &utf8[0], n,
                         nullptr, nullptr );
    return utf8;
}

#endif  // _WIN32

// The arguments, argv[0] included, as UTF-8 strings. On Windows `argc`/`argv`
// are used only if the wide command line cannot be split (CommandLineToArgvW
// fails only when it cannot allocate), which leaves the narrow behaviour.
inline std::vector<std::string> twUtf8Args( int argc, char **argv )
{
#ifdef _WIN32
    int     wargc = 0;
    LPWSTR *wargv = CommandLineToArgvW( GetCommandLineW(), &wargc );
    if( wargv ) {
        std::vector<std::string> args;
        args.reserve( (std::size_t)( wargc > 0 ? wargc : 0 ) );
        for( int i = 0; i < wargc; ++i )
            args.push_back( twWideToUtf8( wargv[i] ) );
        LocalFree( wargv );
        return args;
    }
#endif
    std::vector<std::string> args;
    for( int i = 0; i < argc; ++i )
        args.push_back( argv[i] ? std::string( argv[i] ) : std::string() );
    return args;
}

#endif
