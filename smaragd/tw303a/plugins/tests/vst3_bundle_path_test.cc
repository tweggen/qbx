// vst3_bundle_path_test -- a .vst3 BUNDLE under a non-ASCII directory resolves
// to its binary and loads (QBX-402).
//
// The scanner hands twVst3Module::open() a UTF-8 path (QString::toStdString()).
// On Windows the bundle's binary was found with GetFileAttributesA and
// FindFirstFileA, which read a narrow path in the ANSI code page, so a bundle
// under C:\Users\Jörg\... or a CJK folder never resolved to its DLL, although
// the LoadLibraryExW after it was always wide. Resolution now goes through the
// W calls on twUtf8ToWide().
//
// So this lays the twtestvst3 fixture out as two bundles in
// "qbx402_vst3_ä_日本" (日本 is outside every ANSI code page, so no lucky round
// trip through cp1252 can pass it):
//   - "Prüf_日本.vst3/Contents/<arch>/Prüf_日本.<ext>": the conventional inner
//     name, found by isRegularFile() on the candidate spellings;
//   - "Zwei_é.vst3/Contents/<arch>/inner_日本.<ext>": an inner name that matches
//     no candidate, found only by soleFileIn()'s directory listing, whose name
//     comes back from FindFirstFileW as UTF-16 and must be turned into UTF-8.
// Each must open and hand out a factory with at least one class.
//
// On Linux a narrow path is UTF-8 already, so this passes with or without the
// fix there; the failure it pins is a Windows one. The directories are made
// and removed through std::filesystem::u8path, the wide API on Windows. Not
// built on macOS, where a bundle is opened as a CFBundle and the flat fixture
// is not one (twtestvst3bundle gates that path).

#include "twvst3module.h"

#include "pluginterfaces/base/ipluginbase.h"

#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <system_error>

#ifndef TW_TESTVST3_PATH
#error "TW_TESTVST3_PATH must name the twtestvst3 fixture module"
#endif

namespace fs = std::filesystem;

namespace {

int failures = 0;

void check( bool ok, const std::string &what )
{
    std::printf( "%s %s\n", ok ? "ok  " : "FAIL", what.c_str() );
    if( !ok ) ++failures;
}

// The first architecture folder twVst3Module looks in on this platform
// (archDirs() in twvst3module.cc), and the inner binary's extension.
#if defined( _WIN32 )
#if defined( __aarch64__ ) || defined( _M_ARM64 )
const char *const kArch = "arm64ec-win";
#else
const char *const kArch = "x86_64-win";
#endif
const char *const kExt = ".vst3";
#else
#if defined( __aarch64__ )
const char *const kArch = "aarch64-linux";
#else
const char *const kArch = "x86_64-linux";
#endif
const char *const kExt = ".so";
#endif

// UTF-8 spelled as bytes, so the source encoding the compiler assumes cannot
// change what is tested.
const char *const kDirUtf8    = "qbx402_vst3_\xC3\xA4_\xE6\x97\xA5\xE6\x9C\xAC";  // ä_日本
const char *const kConvStem   = "Pr\xC3\xBC" "f_\xE6\x97\xA5\xE6\x9C\xAC";        // Prüf_日本
const char *const kSoleBundle = "Zwei_\xC3\xA9";                                  // Zwei_é
const char *const kSoleInner  = "inner_\xE6\x97\xA5\xE6\x9C\xAC";                 // inner_日本

// Lay the fixture out as <dir>/<bundleStem>.vst3/Contents/<arch>/<inner>.
// Returns the bundle's UTF-8 path, as the scanner would hand it over.
std::string layOut( const fs::path &dir, const std::string &bundleStem,
                    const std::string &innerStem )
{
    const fs::path bundle = dir / fs::u8path( bundleStem + ".vst3" );
    const fs::path arch   = bundle / "Contents" / kArch;
    std::error_code ec;
    fs::create_directories( arch, ec );
    if( !ec )
        fs::copy_file( fs::u8path( TW_TESTVST3_PATH ),
                       arch / fs::u8path( innerStem + kExt ),
                       fs::copy_options::overwrite_existing, ec );
    check( !ec, "lay out " + bundleStem + ".vst3" + ( ec ? "  -- " + ec.message() : "" ) );
    return bundle.u8string();
}

void openBundle( const std::string &bundle, const std::string &what )
{
    std::shared_ptr<audio::twVst3Module> m = audio::twVst3Module::open( bundle );
    check( m != nullptr, what + ": twVst3Module::open resolves and loads the bundle" );
    Steinberg::IPluginFactory *f = m ? m->factory() : nullptr;
    check( f != nullptr && f->countClasses() >= 1,
           what + ": the factory is there and lists a class" );
}

}  // namespace

int main()
{
    const fs::path dir = fs::current_path() / fs::u8path( kDirUtf8 );
    std::error_code ec;
    fs::remove_all( dir, ec );
    fs::create_directories( dir, ec );
    check( !ec && fs::is_directory( dir ), "create the non-ASCII directory" );

    const std::string conv = layOut( dir, kConvStem, kConvStem );
    const std::string sole = layOut( dir, kSoleBundle, kSoleInner );

    // Each module is released at the end of openBundle(), before the directory
    // is removed: Windows will not delete a loaded DLL.
    openBundle( conv, "conventional inner name" );
    openBundle( sole, "sole-file fallback" );

    // A bundle that is not there still fails: the wide lookup is not one that
    // succeeds on anything.
    const std::string missing = ( dir / fs::u8path( "Fehlt_\xE6\x97\xA5.vst3" ) ).u8string();
    check( audio::twVst3Module::open( missing ) == nullptr,
           "a missing non-ASCII bundle does not open" );

    fs::remove_all( dir, ec );

    std::printf( failures ? "\n%d FAILURE(S)\n" : "\nall vst3 bundle path tests passed\n",
                 failures );
    return failures ? 1 : 0;
}
