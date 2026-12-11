#ifndef _TWUTF8PATH_H_
#define _TWUTF8PATH_H_

// Opening a file named by a UTF-8 path, on every platform (QBX-145, QBX-151).
//
// Engine paths are UTF-8 std::strings: the app hands them over as
// QString::toStdString(), and the modules below Qt have nothing else to
// convert with. On Windows a NARROW path is read in the ANSI code page, both
// by std::fopen and -- measured in QBX-145 -- by this build's libsndfile
// sf_open (vcpkg, MinGW). A name with any character outside that code page
// (a profile like C:\Users\Jörg, a CJK folder) then opens a mojibake name, or
// nothing. So these helpers widen the path on Windows and call the wide API
// (_wfopen, sf_wchar_open). Elsewhere the narrow path already IS UTF-8 and is
// used as it is.
//
// An engine open of a UTF-8 path goes through here, not through a bare
// fopen/sf_open. The wide API is the whole fix: no sf_set_string, no
// code-page setting.
//
// INCLUDE THIS BEFORE <sndfile.h>. On Windows it brings <windows.h> and turns
// on ENABLE_SNDFILE_WINDOWS_PROTOTYPES, which older libsndfile headers need
// before they declare sf_wchar_open.
//
// tw/core does not depend on libsndfile, and this header never names it.
// twSfOpenUtf8 is a template, so its sf_open / sf_wchar_open calls depend on
// the SF_INFO argument and are resolved where it is instantiated -- by
// argument-dependent lookup, since SF_INFO lives in the global namespace, in a
// module that includes <sndfile.h> and links libsndfile. tw/core instantiates
// nothing.
//
// What this does NOT change: the open itself. A file libsndfile opened before
// is opened by the same library call, only with its name intact -- including
// the ID3v2 hazard of a bare open (tw/sources CONTRACT invariant 14), which a
// caller decoding untrusted MP3s must still avoid with twSampleSource's view.

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>

#ifdef _WIN32

#ifndef NOMINMAX
#define NOMINMAX   // keep min/max macros out of the includers
#endif
#include <windows.h>

#ifndef ENABLE_SNDFILE_WINDOWS_PROTOTYPES
#define ENABLE_SNDFILE_WINDOWS_PROTOTYPES 1
#endif

// UTF-8 to UTF-16. An invalid sequence yields an empty string, which no open
// accepts: the caller then reports a failure instead of writing somewhere else.
inline std::wstring twUtf8ToWide( const std::string &utf8 )
{
    if( utf8.empty() ) return std::wstring();
    const int n = MultiByteToWideChar( CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                                       (int)utf8.size(), nullptr, 0 );
    if( n <= 0 ) return std::wstring();
    std::wstring wide( (std::size_t)n, L'\0' );
    MultiByteToWideChar( CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), (int)utf8.size(),
                         &wide[0], n );
    return wide;
}

#endif  // _WIN32

// std::fopen on a UTF-8 path. `mode` is the usual ASCII mode string.
inline std::FILE *twFopenUtf8( const std::string &path, const char *mode )
{
#ifdef _WIN32
    const std::wstring wmode( mode, mode + std::strlen( mode ) );
    return _wfopen( twUtf8ToWide( path ).c_str(), wmode.c_str() );
#else
    return std::fopen( path.c_str(), mode );
#endif
}

// std::remove and std::rename on UTF-8 paths (QBX-399: the log sink's
// rotation). Same return convention as the std:: calls: 0 on success. Without
// them a sink that opens its file through twFopenUtf8 could never rotate it on
// Windows: every rename would miss, the reopen would append to the same file,
// and it would grow without bound.
inline int twRemoveUtf8( const std::string &path )
{
#ifdef _WIN32
    return _wremove( twUtf8ToWide( path ).c_str() );
#else
    return std::remove( path.c_str() );
#endif
}

inline int twRenameUtf8( const std::string &from, const std::string &to )
{
#ifdef _WIN32
    return _wrename( twUtf8ToWide( from ).c_str(), twUtf8ToWide( to ).c_str() );
#else
    return std::rename( from.c_str(), to.c_str() );
#endif
}

// Create the directory a UTF-8 path names, with every missing parent (QBX-419:
// the log sink's config directory, which on a first run does not exist yet).
// An empty error_code when the directory exists afterwards -- whether this
// call made it or it was there already -- the reason otherwise. u8path is
// what keeps the name intact on Windows: it widens the UTF-8 bytes, where a
// path built from a narrow std::string would read them in the ANSI code page.
inline std::error_code twMkpathUtf8( const std::string &dir )
{
    std::error_code ec;
    if( dir.empty() ) return std::make_error_code( std::errc::invalid_argument );
    const std::filesystem::path p = std::filesystem::u8path( dir );
    std::filesystem::create_directories( p, ec );
    std::error_code statEc;
    if( std::filesystem::is_directory( p, statEc ) ) return std::error_code();
    if( ec ) return ec;
    if( statEc ) return statEc;
    return std::make_error_code( std::errc::not_a_directory );
}

// sf_open on a UTF-8 path: twSfOpenUtf8( path, SFM_READ, &sfInfo ).
template <class SfInfo>
inline auto twSfOpenUtf8( const std::string &path, int mode, SfInfo *info )
{
#ifdef _WIN32
    return sf_wchar_open( twUtf8ToWide( path ).c_str(), mode, info );
#else
    return sf_open( path.c_str(), mode, info );
#endif
}

#endif
