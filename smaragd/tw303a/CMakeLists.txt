# tw303a — the Smaragd audio engine, split into modules (proposal 14, Phase 2).
#
# Each module is a STATIC library named tw_<module> that
#   - publishes ONLY its own headers (<module>/include, included as
#     "tw/<module>/<header>.h"),
#   - declares its dependencies explicitly via target_link_libraries.
# A module therefore physically cannot include a header of a module it does
# not link — the dependency DAG in proposal 14 §4.1 is enforced by the build.
#
# The umbrella INTERFACE target `tw303a` links every module and additionally
# publishes compat/ (forwarding headers under the pre-modularization include
# strings) so the application keeps compiling unchanged until its own
# modularization phase.

function(tw_module NAME)
    cmake_parse_arguments(TWM "" "" "SOURCES;DEPS" ${ARGN})
    add_library(tw_${NAME} STATIC ${TWM_SOURCES})
    target_include_directories(tw_${NAME}
        PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/${NAME}/include
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/${NAME}/src
    )
    if(TWM_DEPS)
        target_link_libraries(tw_${NAME} PUBLIC ${TWM_DEPS})
    endif()
endfunction()

# --- E1 core: types, format, fraction, conversion, logging/exceptions -------
tw_module(core
    SOURCES
        core/include/tw/core/twtypes.h
        core/include/tw/core/twformat.h
        core/include/tw/core/twconvert.h
        core/include/tw/core/twfraction.h
        core/include/tw/core/twdomains.h
        core/include/tw/core/twframerange.h
        core/include/tw/core/exc.h
        core/include/tw/core/twsyslog.h
        core/include/tw/core/twlog.h
        core/include/tw/core/generation_promise.h
        core/include/tw/core/twcontenthash.h
        core/include/tw/core/twwarpmap.h
        core/include/tw/core/position_code.h
        core/include/tw/core/twqtfree.h
        core/include/tw/core/twutf8path.h
        core/include/tw/core/twutf8args.h
        core/src/twqtfree.cc
        core/src/twcontenthash.cc
        core/src/twwarpmap.cc
        core/src/generation_promise.cc
        core/src/twlog.cc
        core/src/twconvert.cc
        core/src/twfraction.cpp
    DEPS Qt${QT_VERSION_MAJOR}::Core
)

# --- E2 pages: frozen output pages, IOVector, capture page pool -------------
tw_module(pages
    SOURCES
        pages/include/tw/pages/tw_output_page.h
        pages/include/tw/pages/page_interface.h
        pages/include/tw/pages/io_vector.h
        pages/include/tw/pages/capture_page_pool.h
        pages/include/tw/pages/tw_page_accounting.h
        pages/src/tw_output_page.cc
        pages/src/tw_page_accounting.cc
        pages/src/io_vector.cc
        pages/src/capture_page_pool.cc
    DEPS tw_core
)

# --- E3 graph: the component contract, latches, views, environment ----------
tw_module(graph
    SOURCES
        graph/include/tw/graph/twcomponent.h
        graph/include/tw/graph/twlatch.h
        graph/include/tw/graph/tw_freeze_context.h
        graph/include/tw/graph/tw_frozen_inputs.h
        graph/include/tw/graph/tw_page_plan.h
        graph/include/tw/graph/twview.h
        graph/include/tw/graph/twnegotiator.h
        graph/include/tw/graph/tw303aenv.h
        graph/src/twcomponent.cc
        graph/src/twlatch.cc
        graph/src/twstreaminglatch.cc
        graph/src/tw_freeze_context.cc
        graph/src/tw_frozen_inputs.cc
        graph/src/twview.cc
        graph/src/twnegotiator.cc
        graph/src/tw303aenv.cc
    DEPS tw_core tw_pages
)

# --- E4 sources: sample data, readers, resampling, grain --------------------
tw_module(sources
    SOURCES
        sources/include/tw/sources/twrandomsource.h
        sources/include/tw/sources/twsamplesource.h
        sources/include/tw/sources/twsamplereader.h
        sources/include/tw/sources/twresampledsource.h
        sources/include/tw/sources/twresampler.h
        sources/include/tw/sources/twcapturingsource.h
        sources/include/tw/sources/twgrowingcapturesource.h
        sources/include/tw/sources/twloopreader.h
        sources/include/tw/sources/twgrainsource.h
        sources/include/tw/sources/twgrainparams.h
        sources/include/tw/sources/twpagedvocoder.h
        sources/include/tw/sources/twwavinput.h
        sources/src/twsamplesource.cc
        sources/src/twsamplereader.cc
        sources/src/twresampledsource.cc
        sources/src/twresampler.cc
        sources/src/twcapturingsource.cc
        sources/src/twgrowingcapturesource.cc
        sources/src/twloopreader.cc
        sources/src/twgrainsource.cc
        sources/src/twpagedvocoder.cc
        sources/src/twwavinput.cc
    DEPS tw_core tw_pages tw_graph tw_sidecar
)

# tw_sources decodes imported sample files (WAV fast-path in twSampleSource plus
# every other format — MP3/FLAC/AIFF/Ogg/Opus and non-16-bit WAV — via libsndfile).
# Same discovery as tw_sinks below (vcpkg CMake-config on Windows, pkg-config on
# macOS/Linux); this is a third-party link, not a tw_ module edge, so the layering
# checker is unaffected. MP3 read needs a libsndfile built with mpg123 (vcpkg's
# `mpeg` default feature; Homebrew's mpg123 dep).
if(SMARAGD_WINDOWS)
    find_package(SndFile CONFIG REQUIRED)
    target_link_libraries(tw_sources PRIVATE SndFile::sndfile)
else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(SNDFILE_SOURCES REQUIRED IMPORTED_TARGET sndfile)
    target_link_libraries(tw_sources PRIVATE PkgConfig::SNDFILE_SOURCES)
endif()


# --- E5 dsp: unit generators and filters -------------------------------------
tw_module(dsp
    SOURCES
        dsp/include/tw/dsp/twosc.h
        dsp/include/tw/dsp/twsaw.h
        dsp/include/tw/dsp/twsimplesaw.h
        dsp/include/tw/dsp/twmoog.h
        dsp/include/tw/dsp/twwhitenoise.h
        dsp/include/tw/dsp/twconstant.h
        dsp/include/tw/dsp/twpipe.h
        dsp/include/tw/dsp/twtestseq.h
        dsp/src/twosc.cc
        dsp/src/twsaw.cc
        dsp/src/twsimplesaw.cc
        dsp/src/twmoog.cc
        dsp/src/twwhitenoise.cc
        dsp/src/twconstant.cc
        dsp/src/twpipe.cc
        dsp/src/twtestseq.cc
    DEPS tw_core tw_graph
)

# --- events: MIDI/event model leaf (proposal 37 P0b) ---------------------------
# The one twEvent, the immutable event sequence, the tempo map (the ONLY
# tick<->frame converter), the SMF reader/writer, the automation curve, and the
# event clip set + merge the instrument slot and the MIDI-out pump read through.
# Declared BEFORE tw_plugins because the plugin ABI links it (proposal 37 P2).
# CORE ONLY, and no place in the dataflow DAG: events are model data, not pages
# (D1), and tw/plugins may not include tw/mix (F15) - which is why the clip set
# lives here and returns a core twFrameRange. See events/CONTRACT.md.
tw_module(events
    SOURCES
        events/include/tw/events/twevent.h
        events/include/tw/events/tweventseq.h
        events/include/tw/events/tweventsource.h
        events/include/tw/events/tweventclipset.h
        events/include/tw/events/tweventmerge.h
        events/include/tw/events/twtempomap.h
        events/include/tw/events/twsmf.h
        events/include/tw/events/twautomationcurve.h
        events/include/tw/events/twcompmap.h
        events/include/tw/events/twfade.h
        events/src/tweventseq.cc
        events/src/tweventclipset.cc
        events/src/tweventmerge.cc
        events/src/twtempomap.cc
        events/src/twsmf.cc
        events/src/twautomationcurve.cc
    DEPS tw_core
)

# --- E6 mix: arrangement composition (track mix, mixer, rewire) --------------
tw_module(mix
    SOURCES
        mix/include/tw/mix/twcompcolumn.h
        mix/include/tw/mix/twtrackmix.h
        mix/include/tw/mix/twmixer.h
        mix/include/tw/mix/twrewire.h
        mix/include/tw/mix/twgainstage.h
        mix/include/tw/mix/twpanlaw.h
        mix/src/twcompcolumn.cc
        mix/src/twtrackmix.cc
        mix/src/twmixer.cc
        mix/src/twrewire.cc
        mix/src/twgainstage.cc
    DEPS tw_core tw_pages tw_graph tw_events
)

# --- E7 plugins: plugin ABI, registry, hosting chain --------------------------
tw_module(plugins
    SOURCES
        plugins/include/tw/plugins/twplugin.h
        plugins/include/tw/plugins/twpluginevents.h
        plugins/include/tw/plugins/twplugindescriptor.h
        plugins/include/tw/plugins/twpluginchain.h
        plugins/include/tw/plugins/twplugininsert.h
        plugins/include/tw/plugins/twpluginauxtap.h
        plugins/include/tw/plugins/twpluginslotproc.h
        plugins/include/tw/plugins/twpluginsearchpaths.h
        plugins/src/twpluginchain.cc
        plugins/src/twplugininsert.cc
        plugins/src/twpluginauxtap.cc
        plugins/src/twpluginslotproc.cc
        plugins/src/twpassthrough.cc
        plugins/src/twnullplugin.cc
        plugins/src/twpluginregistry.cc
        plugins/src/twpluginscancache.h
        plugins/src/twpluginscancache.cc
        plugins/src/twpluginsearchpaths.cc
        plugins/src/twnativeinstrument.cc
    DEPS tw_core tw_graph tw_events
)

# --- CLAP plugin backend (plugins only) ---------------------------------------
# Proposal 08 M1. CLAP is MIT, header-only and one C ABI on every platform, so
# discovery is simply "is the submodule checked out?" — there is no library to
# find, no pkg-config file, and nothing to install (_env.sh's ensure_submodules
# fetches it from both build.sh and rebuild.sh). Follows the shape of the
# TW_HAVE_RUBBERBAND block this file used to carry: discover, then PRIVATE
# include dirs + a PRIVATE compile definition, then STATUS or WARNING.
#
# PRIVATE is load-bearing. The clap headers and TW_HAVE_CLAP must stay invisible
# to every other target: a public tw/plugins/*.h whose declarations changed with
# TW_HAVE_CLAP would give tw_plugins and its consumers different views of the
# same types (ODR/ABI skew). That is why the backend's own header lives in
# plugins/src/, not plugins/include/.
set(TW_CLAP_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/clap)
set(_tw_have_clap FALSE)
if(EXISTS ${TW_CLAP_DIR}/include/clap/clap.h)
    set(_tw_have_clap TRUE)
    target_sources(tw_plugins PRIVATE
        plugins/src/twclapmodule.h
        plugins/src/twclapmodule.cc
        plugins/src/twclapplugin.cc
        plugins/src/twclapeditor.h
        plugins/src/twclapeditor.cc
    )
    target_include_directories(tw_plugins PRIVATE ${TW_CLAP_DIR}/include)
    target_compile_definitions(tw_plugins PRIVATE TW_HAVE_CLAP=1)
    if(SMARAGD_LINUX)
        target_link_libraries(tw_plugins PRIVATE dl)
    endif()
    message(STATUS "tw_plugins: CLAP backend ENABLED (proposal 08 M1)")

    # De-risking spike, NOT shipped and NOT a test gate: loads one .clap with the
    # production loader and prints the factory contents. Under plugins/tools/ so
    # check_logging.py exempts its table (tools/ is an ALLOW_DIR); it needs the
    # same PRIVATE clap includes because it uses the backend's private header.
    add_executable(clap_probe plugins/tools/clap_probe.cc)
    target_link_libraries(clap_probe PRIVATE tw_plugins)
    target_include_directories(clap_probe PRIVATE
        ${TW_CLAP_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/plugins/src
    )

    # Build-time test fixture: a real 2-in/2-out CLAP module built from this
    # repo, so plugins_test can exercise the actual load path without anyone
    # installing a third-party plugin. Written in C so the .clap has no
    # libstdc++/libgcc import and loads wherever ctest runs it. Later milestones
    # reuse it as the headless stereo plugin for qxa render cases.
    add_library(twtestclap MODULE plugins/tests/twtestclap.c)
    target_include_directories(twtestclap PRIVATE ${TW_CLAP_DIR}/include)
    set_target_properties(twtestclap PROPERTIES
        PREFIX ""
        SUFFIX ".clap"
        C_STANDARD 11
        AUTOMOC OFF
    )
    # ALSO drop it next to the app binary (proposal 08 M3). A qxa action script
    # names the module with a RELATIVE path, and SInsertPluginAction resolves a
    # relative path against the .qxa's directory and then against
    # QCoreApplication::applicationDirPath() — so "twtestclap.clap" reaches the
    # fixture whatever the build directory is called, which a path like
    # ../../build/lib/twtestclap.clap would not.
    add_custom_command(TARGET twtestclap POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                $<TARGET_FILE:twtestclap>
                ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/twtestclap.clap
        COMMENT "Copying the twtestclap fixture next to the app binary (qxa cases)")
else()
    message(WARNING "tw_plugins: third_party/clap not checked out; CLAP plugin hosting DISABLED. Run 'git submodule update --init --recursive' (or ./build.sh, which does it).")
endif()

# --- VST3 plugin backend (plugins only) ---------------------------------------
# Proposal 08 M6, gated by the vst3_probe spike below (which came first and
# proved the MinGW <-> MSVC ABI works before any of this was written).
#
# Same PRIVATE discipline as the CLAP block above, and load-bearing for the same
# reason: the pluginterfaces include directory and TW_HAVE_VST3 must stay
# invisible to every other target, so the backend's headers live in plugins/src/
# and never in plugins/include/ (CONTRACT invariant 4).
#
# The include path needs explaining. The SDK headers include each other as
# "pluginterfaces/base/funknown.h", so the compiler must be able to resolve a
# directory literally NAMED pluginterfaces. Our submodule is checked out as
# third_party/vst3_pluginterfaces (the upstream repository name), which does not
# match, so a bare -I third_party would resolve nothing. Mirroring the 664 KB of
# headers into the build tree at configure time is the portable fix: a symlink
# needs privileges on Windows, and renaming the submodule would churn .gitmodules
# and every checkout for a cosmetic reason. It reruns only on re-configure —
# which is also what has to happen after a submodule bump, so nothing goes stale
# unnoticed.
set(TW_VST3_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/vst3_pluginterfaces)
set(_tw_have_vst3 FALSE)
if(EXISTS ${TW_VST3_DIR}/base/funknown.h)
    set(_tw_have_vst3 TRUE)
    set(TW_VST3_INC ${CMAKE_CURRENT_BINARY_DIR}/vst3_inc)
    file(COPY ${TW_VST3_DIR}/base ${TW_VST3_DIR}/gui ${TW_VST3_DIR}/vst
         DESTINATION ${TW_VST3_INC}/pluginterfaces)

    # The SDK sources we compile. 08_PLUGIN_HOSTING_EXECUTION.md M6 named exactly
    # these four and that list is right for LINKING — but not sufficient for
    # RUNNING: vst3_pluginterfaces ships no vstinitiids.cpp, so base/coreiids.cpp
    # defines only the BASE IIDs and every VST module IID (IComponent,
    # IAudioProcessor, IEditController, the host interfaces) has to be defined by
    # us. That is plugins/src/twvst3iids.cc, and it must be linked exactly once.
    set(TW_VST3_SDK_SOURCES
        ${TW_VST3_INC}/pluginterfaces/base/funknown.cpp
        ${TW_VST3_INC}/pluginterfaces/base/coreiids.cpp
        ${TW_VST3_INC}/pluginterfaces/base/ustring.cpp
        ${TW_VST3_INC}/pluginterfaces/base/conststringtable.cpp
    )
    # On macOS the SDK base sources (ustring.cpp, funknown.cpp) call into
    # CoreFoundation (CFStringCreateWithBytes, CFRelease). Every target that
    # COMPILES these sources — tw_plugins and the standalone twtestvst3 fixture —
    # must link the framework, or the arm64 link fails with undefined _CFRelease /
    # _CFStringCreateWithBytes. The Windows path uses Win32 instead, which is why
    # this only bites on macOS. Same find_library pattern as the AU/CoreAudio
    # blocks below.
    if(SMARAGD_MACOS)
        find_library(TW_VST3_COREFOUNDATION CoreFoundation)
    endif()
    # The project sets a global -Wall; the vendored SDK is not ours to keep clean,
    # so silence it per-source rather than lowering the bar for our own files.
    if(NOT MSVC)
        set_source_files_properties(${TW_VST3_SDK_SOURCES}
            PROPERTIES COMPILE_OPTIONS "-w")
    endif()

    target_sources(tw_plugins PRIVATE
        plugins/src/twvst3host.h
        plugins/src/twvst3host.cc
        plugins/src/twvst3module.h
        plugins/src/twvst3module.cc
        plugins/src/twvst3plugin.cc
        plugins/src/twvst3editor.h
        plugins/src/twvst3editor.cc
        plugins/src/twvst3iids.cc
        ${TW_VST3_SDK_SOURCES}
    )
    target_include_directories(tw_plugins PRIVATE ${TW_VST3_INC})
    target_compile_definitions(tw_plugins PRIVATE TW_HAVE_VST3=1)
    if(SMARAGD_LINUX)
        target_link_libraries(tw_plugins PRIVATE dl)
    elseif(SMARAGD_MACOS)
        target_link_libraries(tw_plugins PRIVATE ${TW_VST3_COREFOUNDATION})
    endif()
    message(STATUS "tw_plugins: VST3 backend ENABLED (proposal 08 M6)")

    # De-risking spike, NOT shipped and NOT a test gate — the M6 ABI gate. Kept
    # after the backend landed because it is the fastest way to triage "this one
    # plugin will not load" without running the app. It links tw_plugins (which
    # now carries the SDK objects), so it must NOT compile them again.
    add_executable(vst3_probe plugins/tools/vst3_probe.cc)
    target_link_libraries(vst3_probe PRIVATE tw_plugins)
    target_include_directories(vst3_probe PRIVATE
        ${TW_VST3_INC}
        ${CMAKE_CURRENT_SOURCE_DIR}/plugins/src
    )
    set_target_properties(vst3_probe PROPERTIES AUTOMOC OFF)
    # tw_plugins links CoreFoundation PRIVATE, so the probe needs its own: it
    # opens the bundle itself, to hand bundleEntry a real CFBundleRef.
    if(SMARAGD_MACOS)
        target_link_libraries(vst3_probe PRIVATE ${TW_VST3_COREFOUNDATION})
    endif()

    # Build-time test fixture: a real 2-in/2-out VST3 module built from this
    # repo, so plugins_test can exercise the actual VST3 load path without anyone
    # installing a third-party plugin. The counterpart of twtestclap, and C++
    # rather than C because VST3's ABI *is* a C++ vtable.
    #
    # It links its OWN copies of the SDK sources: a plugin and its host are
    # separate binaries and must not share IID definitions or FUnknown internals.
    add_library(twtestvst3 MODULE
        plugins/tests/twtestvst3.cpp
        ${TW_VST3_SDK_SOURCES}
    )
    target_include_directories(twtestvst3 PRIVATE ${TW_VST3_INC})
    set_target_properties(twtestvst3 PROPERTIES
        PREFIX ""
        SUFFIX ".vst3"
        AUTOMOC OFF
    )
    # It compiles the SDK base sources but does NOT link tw_plugins, so it needs
    # CoreFoundation directly on macOS (see the note by TW_VST3_SDK_SOURCES).
    if(SMARAGD_MACOS)
        target_link_libraries(twtestvst3 PRIVATE ${TW_VST3_COREFOUNDATION})
    endif()
    # ALSO drop it next to the app binary, for the same reason twtestclap is: a
    # qxa action script names the module with a RELATIVE path, and
    # SInsertPluginAction resolves that against the .qxa's directory and then
    # against QCoreApplication::applicationDirPath().
    add_custom_command(TARGET twtestvst3 POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                $<TARGET_FILE:twtestvst3>
                ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/twtestvst3.vst3
        COMMENT "Copying the twtestvst3 fixture next to the app binary (qxa cases)")

    # --- the macOS BUNDLE twin of the fixture ---------------------------------
    #
    # Every .vst3 a mac user actually installs is a BUNDLE, and the loader's
    # bundle path is a different code path from the flat one: it must open the
    # .vst3 as a CFBundle and hand bundleEntry a real CFBundleRef. Passing null
    # there segfaults inside every stock-SDK and iPlug2 plugin (measured: all
    # four installed on the box this was found on), and NOTHING IN THE TREE
    # COULD DETECT THAT, because the only VST3 fixture is a flat dylib for
    # which null is the correct argument.
    #
    # So this target is the same sources laid out as a real bundle, compiled
    # with TWTEST_REQUIRE_BUNDLE so its bundleEntry REFUSES anything that is not
    # a CFBundle. It fails cleanly rather than crashing, which is what lets a
    # test assert on it. The flat twtestvst3 target above is untouched and still
    # covers the flat path.
    if(SMARAGD_MACOS)
        add_library(twtestvst3bundle MODULE
            plugins/tests/twtestvst3.cpp
            ${TW_VST3_SDK_SOURCES}
        )
        target_include_directories(twtestvst3bundle PRIVATE ${TW_VST3_INC})
        target_compile_definitions(twtestvst3bundle PRIVATE TWTEST_REQUIRE_BUNDLE)
        set_target_properties(twtestvst3bundle PROPERTIES
            PREFIX ""
            SUFFIX ""
            OUTPUT_NAME "twtestvst3bundle"
            AUTOMOC OFF
        )
        target_link_libraries(twtestvst3bundle PRIVATE ${TW_VST3_COREFOUNDATION})

        # Contents/MacOS/<name> + a minimal Info.plist is all CFBundleCreate
        # needs; resolveBinary() already prefers Contents/MacOS, so the
        # production loader finds the binary with no special casing.
        set(TW_TESTVST3_BUNDLE
            ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/twtestvst3bundle.vst3)
        add_custom_command(TARGET twtestvst3bundle POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory
                    ${TW_TESTVST3_BUNDLE}/Contents/MacOS
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    $<TARGET_FILE:twtestvst3bundle>
                    ${TW_TESTVST3_BUNDLE}/Contents/MacOS/twtestvst3bundle
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    ${CMAKE_CURRENT_SOURCE_DIR}/plugins/tests/twtestvst3bundle.plist
                    ${TW_TESTVST3_BUNDLE}/Contents/Info.plist
            COMMENT "Laying out the twtestvst3 BUNDLE fixture (macOS bundle load path)")
    endif()
else()
    message(WARNING "tw_plugins: third_party/vst3_pluginterfaces not checked out; VST3 plugin hosting DISABLED. Run 'git submodule update --init --recursive' (or ./build.sh, which does it).")
endif()

# --- AudioUnit plugin backend (macOS only) ------------------------------------
# Proposal 08 M8. Unlike CLAP there is nothing to fetch: the AudioUnit /
# AudioToolbox / CoreFoundation headers ship in the macOS SDK, so discovery is
# simply "are we on macOS?". The backend is pure C CoreAudio (no Objective-C), so
# the sources are .cc. AU is discovered from the OS component registry rather than
# by walking directories (twaumodule.cc), so it needs no search-path plumbing.
#
# PRIVATE, exactly like CLAP: the AudioToolbox includes reach tw_plugins only, and
# the frameworks are PRIVATE link deps. Because tw_plugins is a STATIC library,
# CMake still propagates these PRIVATE link deps (as LINK_ONLY) to whatever links
# it — the app and smaragd_pluginprobe — so neither needs to name the frameworks.
option(ENABLE_AU "Host AudioUnit plugins (macOS)" ON)
set(_tw_have_au FALSE)
if(SMARAGD_MACOS AND ENABLE_AU)
    set(_tw_have_au TRUE)
    find_library(AU_AUDIOTOOLBOX   AudioToolbox)
    find_library(AU_AUDIOUNIT      AudioUnit)
    find_library(AU_COREAUDIO      CoreAudio)
    find_library(AU_COREFOUNDATION CoreFoundation)
    target_sources(tw_plugins PRIVATE
        plugins/src/twaumodule.h
        plugins/src/twaumodule.cc
        plugins/src/twauplugin.cc
    )
    target_compile_definitions(tw_plugins PRIVATE TW_HAVE_AU=1)
    target_link_libraries(tw_plugins PRIVATE
        ${AU_AUDIOTOOLBOX}
        ${AU_AUDIOUNIT}
        ${AU_COREAUDIO}
        ${AU_COREFOUNDATION}
    )
    message(STATUS "tw_plugins: AudioUnit backend ENABLED (proposal 08 M8)")
endif()

# --- Out-of-process scan probe (shipped) --------------------------------------
# The reason plugin scanning cannot take the app down (proposal 08 M2 /
# §Decisions 2): one module per run, JSON to stdout, so a plugin that crashes or
# hangs while being instantiated kills THIS process and becomes a cached
# failed/timeout record. Built whenever ANY probe-able backend is present. It
# links tw_plugins statically and calls the backends' descriptor enumerators
# directly, so its own TU must see the same TW_HAVE_* it dispatches on. Under
# plugins/tools/ so check_logging.py exempts its stdout (tools/ is an ALLOW_DIR).
if(_tw_have_clap OR _tw_have_vst3 OR _tw_have_au)
    add_executable(smaragd_pluginprobe plugins/tools/plugin_probe.cc)
    target_link_libraries(smaragd_pluginprobe PRIVATE tw_plugins)
    target_include_directories(smaragd_pluginprobe PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/plugins/src)
    set_target_properties(smaragd_pluginprobe PROPERTIES AUTOMOC OFF)
    if(_tw_have_clap)
        target_compile_definitions(smaragd_pluginprobe PRIVATE TW_HAVE_CLAP=1)
        target_include_directories(smaragd_pluginprobe PRIVATE ${TW_CLAP_DIR}/include)
    endif()
    if(_tw_have_vst3)
        target_compile_definitions(smaragd_pluginprobe PRIVATE TW_HAVE_VST3=1)
        target_include_directories(smaragd_pluginprobe PRIVATE ${TW_VST3_INC})
    endif()
    if(_tw_have_au)
        target_compile_definitions(smaragd_pluginprobe PRIVATE TW_HAVE_AU=1)
    endif()
    # QBX-403: the probe reads its module path from the WIDE command line
    # (tw/core/twutf8args.h: CommandLineToArgvW). Both toolchains link shell32
    # by default; named here so the probe does not depend on that.
    if(WIN32)
        target_link_libraries(smaragd_pluginprobe PRIVATE shell32)
    endif()
endif()

# --- E8 devices: platform audio I/O (backends + inputs) + MIDI I/O ------------
# The MIDI half (proposal 37 P7a) is the same shape as the audio half: one
# interface pair (MidiOutput/MidiInput), a factory selected by an environment
# variable ahead of the platform, and the platform backends added by the
# per-platform blocks further down. tw_core only, exactly as before.
tw_module(devices
    SOURCES
        devices/include/tw/devices/audio_backend.h
        devices/include/tw/devices/null_backend.h
        devices/include/tw/devices/capture_backend.h
        devices/include/tw/devices/audio_input.h
        devices/include/tw/devices/audio_ring.h
        devices/include/tw/devices/data_signal.h
        devices/include/tw/devices/midi_output.h
        devices/include/tw/devices/midi_input.h
        devices/include/tw/devices/midi_out_scheduler.h
        devices/include/tw/devices/capture_midi.h
        devices/include/tw/devices/keyboard_midi.h
        devices/include/tw/devices/midi_in_ring.h
        devices/include/tw/devices/midi_in_fanout.h
        devices/include/tw/devices/twliveeventsource.h
        devices/include/tw/devices/null_midi.h
        devices/src/audio_backend.cc
        devices/src/null_backend.cc
        devices/src/capture_backend.cc
        devices/src/audio_input.cc
        devices/src/audio_ring.cc
        devices/src/data_signal.cc
        devices/src/file_input.cc
        devices/src/file_input.h
        devices/src/precise_waiter.cc
        devices/include/tw/devices/precise_waiter.h
        devices/src/null_input.cc
        devices/src/null_input.h
        devices/src/midi_factory.cc
        devices/src/midi_out_scheduler.cc
        devices/src/capture_midi.cc
        devices/src/keyboard_midi.cc
        devices/src/midi_in_fanout.cc
        devices/src/twliveeventsource.cc
    # devices -> events since proposal 21 L2: twLiveEventSource IS a
    # twEventSource - it turns the bytes a MIDI input delivers into the ONE
    # twEvent this codebase has, placed inside the block the live pump is
    # rendering. tw/events is core-only and outside the dataflow DAG, so this
    # adds no page dependency; the alternative (events -> devices) would break
    # the leaf status events is deliberately kept at.
    DEPS tw_core tw_events
)

# --- E9 sinks: audio destinations (file writers, sinks) -----------------------
tw_module(sinks
    SOURCES
        sinks/include/tw/sinks/audio_sink.h
        sinks/include/tw/sinks/file_sink.h
        sinks/include/tw/sinks/playback_sink.h
        sinks/include/tw/sinks/audio_file_writer.h
        sinks/src/audio_file_writer.cc
        sinks/src/file_sink.cc
        sinks/src/playback_sink.cc
        sinks/src/sndfile_writer.cc
        sinks/src/sndfile_writer.h
        sinks/src/ogg_writer.cc
        sinks/src/ogg_writer.h
    DEPS tw_core
)

# --- E12 playback: speaker, engine pump, THE LIVE LANE ------------------------
#
# playback -> plugins, mix since proposal 21 L1a. The LiveGraphPump renders a
# live-owned track BLOCK-WISE, outside the frozen-page machinery, and the three
# pieces of the graph that survive block-wise are exactly
# twPluginSlotProcessor::render (tw/plugins), twGainStage::applyGain and
# twRewire's channel map (tw/mix). Neither module depends on playback, so the
# DAG stays acyclic; tw/events comes in transitively through both.
tw_module(playback
    SOURCES
        playback/include/tw/playback/twspeaker.h
        playback/include/tw/playback/audio_engine.h
        playback/include/tw/playback/playback_context.h
        playback/include/tw/playback/twliveclock.h
        playback/include/tw/playback/twliveeventclock.h
        playback/include/tw/playback/twlivering.h
        playback/include/tw/playback/twliveplan.h
        playback/include/tw/playback/twliverecord.h
        playback/include/tw/playback/twlivepump.h
        playback/include/tw/playback/twliverender.h
        playback/include/tw/playback/twlivetail.h
        playback/include/tw/playback/twlivejoin.h
        playback/include/tw/playback/twlivejob.h
        playback/include/tw/playback/twliveowner.h
        playback/include/tw/playback/twmetronome.h
        playback/include/tw/playback/twrtquiescence.h
        playback/src/twspeaker.cc
        playback/src/audio_engine.cc
        playback/src/twlivering.cc
        playback/src/twliveplan.cc
        playback/src/twliverecord.cc
        playback/src/twlivepump.cc
        playback/src/twliverender.cc
        playback/src/twlivetail.cc
        playback/src/twlivejoin.cc
        playback/src/twlivejob.cc
        playback/src/twliveowner.cc
        playback/src/twmetronome.cc
    DEPS tw_core tw_pages tw_graph tw_devices tw_sources tw_schedule
         tw_plugins tw_mix
)
if(WIN32)
    # MMCSS ("Pro Audio") for the live pump thread, exactly as the WASAPI render
    # thread does it. avrt is already a tw_devices dependency; the pump lives
    # here, so the link line has to say so here too.
    target_link_libraries(tw_playback PRIVATE avrt)
endif()

# --- E10 render: the offline rendering engine ---------------------------------
tw_module(render
    SOURCES
        render/include/tw/render/render_session.h
        render/src/render_session.cc
    DEPS tw_core tw_pages tw_graph tw_sinks tw_playback tw_schedule
)

# --- E11 record: capture from input devices -----------------------------------
tw_module(record
    SOURCES
        record/include/tw/record/capture_bridge.h
        record/include/tw/record/recording_session.h
        record/src/capture_bridge.cc
        record/src/loopback_runner.cc
        record/src/recording_session.cc
    DEPS tw_core tw_devices tw_sinks tw_sources
)

# --- E13 schedule: async revalidation ------------------------------------------
tw_module(schedule
    SOURCES
        schedule/include/tw/schedule/capture_revalidator.h
        schedule/include/tw/schedule/revalidatable.h
        schedule/include/tw/schedule/capture_aspects.h
        schedule/src/capture_revalidator.cc
    DEPS tw_core tw_pages tw_graph
)

# --- analysis: acoustic metrics for tests --------------------------------------
tw_module(analysis
    SOURCES
        analysis/include/tw/analysis/audio_analysis.h
        analysis/src/audio_analysis.cc
    DEPS tw_core
)

# --- metering: level meters (proposal 34) ---------------------------------------
# Reads levels out of frozen pages BY POSITION (a page frozen ahead of the
# playhead still describes the audio at the position it covers), plus the
# wall-clock ballistics the UI draws. No taps of its own: the app picks the
# component. Never freezes, never demands — see metering/CONTRACT.md.
tw_module(metering
    SOURCES
        metering/include/tw/metering/tw_level_scan.h
        metering/include/tw/metering/tw_meter_ballistics.h
        metering/include/tw/metering/tw_level_probe.h
        metering/src/tw_meter_ballistics.cc
        metering/src/tw_level_probe.cc
    DEPS tw_core tw_pages tw_graph
)

# --- body: anthropometrics and the closed forms (proposal 44 C2) ----------------
# Pure, tw_core only. The plant (C4) lands here too; this is the measures half.
tw_module(body
    SOURCES
        body/include/tw/body/twbodymeasures.h
        body/include/tw/body/twbodyjoint.h
        body/include/tw/body/twbodyobjective.h
        body/include/tw/body/twbodychain.h
        body/src/twbodymeasures.cc
        body/src/twbodyjoint.cc
        body/src/twbodyobjective.cc
        body/src/twbodychain.cc
    DEPS tw_core)

# --- sidecar: derived-data QAF container + LRU store (proposal 27) --------------
tw_module(sidecar
    SOURCES
        sidecar/include/tw/sidecar/twqaf.h
        sidecar/include/tw/sidecar/twsidecarstore.h
        sidecar/include/tw/sidecar/twaspects.h
        sidecar/include/tw/sidecar/twanalyzers.h
        sidecar/include/tw/sidecar/twgroove.h
        sidecar/include/tw/sidecar/twgroovependulum.h
        sidecar/include/tw/sidecar/twgrooveaspect.h
        sidecar/include/tw/sidecar/twbodyposeaspect.h
        sidecar/include/tw/sidecar/twbodyplant.h
        sidecar/include/tw/sidecar/twgroovemetrics.h
        sidecar/src/twqaf.cc
        sidecar/src/twsidecarstore.cc
        sidecar/src/twanalyzers.cc
        sidecar/src/twgroove.cc
        sidecar/src/twgroovependulum.cc
        sidecar/src/twgrooveaspect.cc
        sidecar/src/twbodyposeaspect.cc
        sidecar/src/twbodyplant.cc
        sidecar/src/twgroovemetrics.cc
    # tw_body since proposal 44 C5: the "body.pose" aspect's params blob
    # NESTS the groove one and its DOF trajectories are the plant's. Acyclic --
    # tw_body depends on tw_core alone and knows nothing of the sidecar.
    DEPS tw_core tw_body)

# --- Audio file format libraries (sinks only) -----------------------------------
# On Windows these come from vcpkg (CMake config packages); on macOS/Linux the
# system libraries ship .pc files, so pkg-config is the discovery path.
if(SMARAGD_WINDOWS)
    find_package(SndFile CONFIG REQUIRED)
    find_package(Ogg CONFIG REQUIRED)
    find_package(Vorbis CONFIG REQUIRED)
    target_link_libraries(tw_sinks PRIVATE
        SndFile::sndfile
        Ogg::ogg
        Vorbis::vorbis
        Vorbis::vorbisenc
    )
    target_link_libraries(tw_analysis PRIVATE SndFile::sndfile)
else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(SNDFILE REQUIRED IMPORTED_TARGET sndfile)
    pkg_check_modules(OGG REQUIRED IMPORTED_TARGET ogg)
    pkg_check_modules(VORBIS REQUIRED IMPORTED_TARGET vorbis vorbisenc)
    target_link_libraries(tw_sinks PRIVATE
        PkgConfig::SNDFILE
        PkgConfig::OGG
        PkgConfig::VORBIS
    )
    target_link_libraries(tw_analysis PRIVATE PkgConfig::SNDFILE)
endif()
message(STATUS "tw_sinks: audio file I/O libraries found (libsndfile, libvorbis)")

# --- warp_ab: standalone A/B time-stretch quality harness (proposal 27 M3) -------
# NOT shipped. An offline developer tool that scores a candidate stretch/pitch
# backend (the paged vocoder) against the Rubber Band reference over a synthetic
# corpus. Self-contained DSP (own FFT/onset/envelope), double precision,
# deterministic. Lives under analysis/tools/ so check_logging exempts its metric
# table output (tools/ is an ALLOW_DIR). Links tw_analysis (WAV-metric reuse /
# cross-check) plus libsndfile directly for raw-sample loading and corpus
# writing.
add_executable(warp_ab analysis/tools/warp_ab.cc)
target_link_libraries(warp_ab PRIVATE tw_analysis)
if(SMARAGD_WINDOWS)
    target_link_libraries(warp_ab PRIVATE SndFile::sndfile)
else()
    target_link_libraries(warp_ab PRIVATE PkgConfig::SNDFILE)
endif()

# --- gen_position_fixture: writer + verifier for the position-coded fixture ----
# NOT shipped, and NOT a ctest gate — an offline tool, like warp_ab. It writes
# tests/test_position.wav (the "integer-cycle tone staircase" of
# tw/core/position_code.h) and, in --verify mode, decodes every block of an
# existing file back to its own position. That mode is why the fixture may be
# committed: unlike test_sawtooth.wav, which nobody can regenerate or check,
# this one is provable from source at any time.
add_executable(gen_position_fixture analysis/tools/gen_position_fixture.cc)
target_link_libraries(gen_position_fixture PRIVATE tw_analysis)
if(SMARAGD_WINDOWS)
    target_link_libraries(gen_position_fixture PRIVATE SndFile::sndfile)
else()
    target_link_libraries(gen_position_fixture PRIVATE PkgConfig::SNDFILE)
endif()

# --- gen_channel_fixture: writer + verifier for the asymmetric-channel fixture -
# Same deal as gen_position_fixture, for tests/test_channels4.wav: four channels
# on a 6 dB RMS ladder, so a test can prove WHICH channel it measured. --verify
# measures every channel of an existing file against the ladder, which is why
# that .wav may be committed. Offline tool, not a gate.
add_executable(gen_channel_fixture analysis/tools/gen_channel_fixture.cc)
target_link_libraries(gen_channel_fixture PRIVATE tw_analysis)
if(SMARAGD_WINDOWS)
    target_link_libraries(gen_channel_fixture PRIVATE SndFile::sndfile)
else()
    target_link_libraries(gen_channel_fixture PRIVATE PkgConfig::SNDFILE)
endif()

# --- body_probe: what the feel-flow puppet's motion actually IS ------------------
# An offline probe (the analog of clap_probe / vst3_probe / asio_probe), NOT a
# gate: it runs the REAL shipped groove chain over a committed fixture and
# reports the kinematics of the five-part pose the puppet draws, plus the forces
# that motion would demand of a real body. Built because proposal 40's puppet
# was reported as not honouring body physics, and this repo measures such a
# claim rather than arguing about it. Links tw_sidecar only -- no Qt, no audio
# file library -- which is also why tools/build_body_probe.sh can build it with
# a bare compiler, without configuring Qt/vcpkg at all.
add_executable(body_probe sidecar/tools/body_probe.cc)
target_link_libraries(body_probe PRIVATE tw_sidecar tw_body)

# --- Platform audio backends (devices only) --------------------------------------
if(SMARAGD_LINUX AND ENABLE_ALSA)
    find_package(ALSA REQUIRED)
    target_compile_definitions(tw_devices PRIVATE QBX_LINUX_ALSA=1 QBX_LINUX_ALSA_INPUT=1)
    target_link_libraries(tw_devices PRIVATE ALSA::ALSA)
    target_sources(tw_devices PRIVATE
        devices/src/alsa_backend.cc
        devices/include/tw/devices/alsa_backend.h
        devices/src/alsa_input.cc
        devices/src/alsa_input.h
    )
    # The MIDI half rides on the same libasound (proposal 37 P7a): the ALSA
    # SEQUENCER, not raw MIDI, because that is where virtual ports and
    # queue-scheduled delivery live. It is inside the ENABLE_ALSA block because
    # it needs exactly the same library — a Linux build with ALSA off has no
    # sound and no MIDI, which is the coherent outcome.
    target_compile_definitions(tw_devices PRIVATE QBX_LINUX_ALSASEQ=1)
    target_sources(tw_devices PRIVATE
        devices/src/alsa_seq_midi.cc
        devices/src/alsa_seq_midi.h
    )
    message(STATUS "tw_devices: ALSA backend, input (recording) and sequencer MIDI enabled (MIDI UNVERIFIED)")
endif()

if(SMARAGD_LINUX AND ENABLE_PIPEWIRE)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(PIPEWIRE REQUIRED IMPORTED_TARGET libpipewire-0.3)
    target_compile_definitions(tw_devices PRIVATE QBX_LINUX_PIPEWIRE=1)
    target_link_libraries(tw_devices PRIVATE PkgConfig::PIPEWIRE)
    message(STATUS "tw_devices: PipeWire backend enabled (placeholder; implementation pending)")
endif()

if(SMARAGD_LINUX AND ENABLE_PULSEAUDIO)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(PULSEAUDIO REQUIRED IMPORTED_TARGET libpulse libpulse-simple)
    target_compile_definitions(tw_devices PRIVATE QBX_LINUX_PULSEAUDIO=1)
    target_link_libraries(tw_devices PRIVATE PkgConfig::PULSEAUDIO)
    message(STATUS "tw_devices: PulseAudio backend enabled (placeholder; implementation pending)")
endif()

if(ENABLE_JACK)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(JACK REQUIRED IMPORTED_TARGET jack)
    target_compile_definitions(tw_devices PRIVATE QBX_JACK=1)
    target_link_libraries(tw_devices PRIVATE PkgConfig::JACK)
    message(STATUS "tw_devices: JACK backend enabled (placeholder; implementation pending)")
endif()

if(SMARAGD_WINDOWS AND ENABLE_WASAPI)
    target_compile_definitions(tw_devices PRIVATE QBX_WIN_WASAPI=1 QBX_WIN_WASAPI_INPUT=1)
    target_link_libraries(tw_devices PRIVATE ole32 oleaut32 mmdevapi avrt ksuser uuid winmm)
    target_sources(tw_devices PRIVATE
        devices/src/wasapi_backend.cc
        devices/include/tw/devices/wasapi_backend.h
        devices/src/wasapi_input.cc
        devices/src/wasapi_input.h
        # The OUTPUT dispatcher (proposal 35 Phase 2). Compiled with WASAPI, not
        # with ASIO: a build WITHOUT the Steinberg SDK still has to PARSE an
        # `asio:` device id — a user who selected a driver in an SDK-enabled
        # build and then ran an SDK-less one must get a reason, not a mystery.
        devices/src/win_multi_backend.cc
        devices/src/win_multi_backend.h
        devices/src/win_multi_input.cc
        devices/src/win_multi_input.h
        devices/src/asio_id.h
        devices/src/asio_channels.h
    )
    message(STATUS "tw_devices: WASAPI backend and input (recording) enabled")
endif()

# --- Platform MIDI backends (devices only) — proposal 37 P7a ------------------
# Same shape as the audio backends above: a PRIVATE compile definition, PRIVATE
# platform libraries, and the backend's own header under devices/src so no other
# target can see a platform type. Nothing here is optional in the way CLAP/VST3
# are — every one of these APIs ships with its OS — so there is no submodule to
# detect and no build that silently loses MIDI: with none of the defines set,
# createMidiOutput() returns the null port.
if(SMARAGD_WINDOWS)
    target_compile_definitions(tw_devices PRIVATE QBX_WIN_MIDI=1)
    # winmm carries BOTH the MIDI API and timeBeginPeriod, which the scheduler
    # thread needs for its 1 ms wait granularity. It is already on the link line
    # when WASAPI is enabled; naming it again is free and keeps MIDI working
    # with -DENABLE_WASAPI=OFF.
    target_link_libraries(tw_devices PRIVATE winmm)
    target_sources(tw_devices PRIVATE
        devices/src/winmm_midi.cc
        devices/src/winmm_midi.h
    )
    message(STATUS "tw_devices: WinMM MIDI in/out enabled")
endif()

if(SMARAGD_MACOS)
    find_library(COREMIDI_LIBRARY CoreMIDI)
    find_library(COREAUDIO_FOR_MIDI CoreAudio)      # AudioConvertNanosToHostTime
    find_library(COREFOUNDATION_FOR_MIDI CoreFoundation)
    target_compile_definitions(tw_devices PRIVATE QBX_MAC_COREMIDI=1)
    target_link_libraries(tw_devices PRIVATE
        ${COREMIDI_LIBRARY}
        ${COREAUDIO_FOR_MIDI}
        ${COREFOUNDATION_FOR_MIDI}
    )
    target_sources(tw_devices PRIVATE
        devices/src/coremidi_midi.cc
        devices/src/coremidi_midi.h
    )
    message(STATUS "tw_devices: CoreMIDI in/out enabled (UNVERIFIED — written on Windows)")
endif()

# --- ASIO backend (Windows) — proposal 35, Phase 1: SDK detection + probe -----
# The Steinberg ASIO SDK is licensed but NOT redistributable, so unlike
# clap/vst3_pluginterfaces it cannot be a submodule: the user unzips it to
# third_party/asiosdk by hand and this block detects the sentinel header —
# the same EXISTS-else-WARNING pattern as the VST3 block in this file. The
# directory is gitignored; a build without it stays green with ASIO disabled.
#
# Phase 1 builds ONLY the asio_probe spike (the analog of vst3_probe): it has
# to prove that this MinGW-built host can CoCreate an MSVC-built ASIO driver
# and call through its C++ vtable (x64 has a single calling convention, the
# same bet vst3_probe proved for VST3) BEFORE any backend architecture lands.
# We compile ZERO SDK sources — headers only for the types; driver discovery
# is our own registry scan (asio_driver_list.cc, pure advapi32), which is
# what sidesteps the MSVC-isms in the SDK's host/pc/asiolist.cpp on MinGW.
# Phase 2 promotes asio_driver_list into tw_devices and adds the backend.
set(TW_ASIOSDK_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/asiosdk)

# ASIO is the ONE audio backend whose OPTION and OUTCOME can differ, so it is
# the one that needs a resolved variable. Every other backend either fails the
# configure outright when its library is absent (ALSA, PipeWire, PulseAudio and
# JACK all use REQUIRED) or is a system API that is always there (WASAPI,
# CoreAudio). ASIO cannot do either: the SDK is not redistributable, so a
# missing SDK has to warn and continue rather than break the build.
#
# TW_ASIO_ACTIVE is that outcome, propagated to the parent scope so the backend
# summary can report what HAPPENED instead of what was ASKED FOR. Before this,
# a Windows build with no SDK printed the warning below and then "ASIO=ON" sixty
# lines later, because the summary read ENABLE_ASIO -- which is an option
# defaulting to ON on Windows and says nothing about whether the SDK was found.
set(TW_ASIO_ACTIVE OFF)

if(SMARAGD_WINDOWS AND ENABLE_ASIO)
    if(EXISTS ${TW_ASIOSDK_DIR}/common/iasiodrv.h)
        # Phase 2: the backend itself. TW_HAVE_ASIO is PRIVATE to tw_devices and
        # must never enter a public tw/devices/*.h — the same ODR/ABI discipline
        # TW_HAVE_CLAP and TW_HAVE_VST3 keep. The SDK include dir is likewise
        # PRIVATE: only asio_device.cc names an SDK type.
        target_compile_definitions(tw_devices PRIVATE TW_HAVE_ASIO=1)
        target_include_directories(tw_devices PRIVATE ${TW_ASIOSDK_DIR}/common)
        target_link_libraries(tw_devices PRIVATE ole32 advapi32 user32)
        target_sources(tw_devices PRIVATE
            devices/src/asio_device.cc
            devices/src/asio_device.h
            devices/src/asio_backend.cc
            devices/src/asio_backend.h
            devices/src/asio_input.cc
            devices/src/asio_input.h
            devices/src/asio_driver_list.cc
            devices/src/asio_driver_list.h
            devices/src/asio_convert.h
            devices/src/asio_bufsize.h
        )

        # audio_backend_probe drives the PRODUCTION path (createAudioBackend ->
        # the dispatcher -> WASAPI or ASIO) against a real device. A TARGET, not
        # a gate — like clap_probe and vst3_probe — because everything it walks
        # needs real hardware. It is the only way Phase 2's backend can be
        # verified at all, so it is built whenever the backend is.
        add_executable(audio_backend_probe devices/tools/audio_backend_probe.cc)
        # tw_record too: the `take` subcommand drives CaptureBridge, which is
        # the object SAudioRecorder drives — so a take goes through the real
        # write path rather than the probe reading the ring itself.
        target_link_libraries(audio_backend_probe PRIVATE tw_devices tw_record tw_core)
        # It reaches the module-private AsioDevice to read the gate counter —
        # the only direct evidence of late callbacks.
        target_compile_definitions(audio_backend_probe PRIVATE TW_HAVE_ASIO=1)
        target_include_directories(audio_backend_probe PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/devices/src)
        set_target_properties(audio_backend_probe PROPERTIES AUTOMOC OFF)

        add_executable(asio_probe
            devices/tools/asio_probe.cc
            devices/src/asio_driver_list.cc
            devices/src/asio_driver_list.h
        )
        target_include_directories(asio_probe PRIVATE
            ${TW_ASIOSDK_DIR}/common
            ${CMAKE_CURRENT_SOURCE_DIR}/devices/src
        )
        # ole32: CoCreateInstance/CLSIDFromString; advapi32: the registry scan;
        # user32: the HWND handed to IASIO::init (drivers park their control
        # panel on it).
        target_link_libraries(asio_probe PRIVATE ole32 advapi32 user32)
        set_target_properties(asio_probe PROPERTIES AUTOMOC OFF)
        set(TW_ASIO_ACTIVE ON)
        message(STATUS "tw_devices: ASIO SDK found — asio_probe spike enabled (proposal 35 Phase 1)")
    else()
        message(WARNING "tw_devices: third_party/asiosdk not present; ASIO DISABLED. Download the Steinberg ASIO SDK and unzip it to smaragd/third_party/asiosdk (so that common/iasiodrv.h exists). It is deliberately not a submodule: Steinberg's license forbids redistribution.")
    endif()
endif()

# set(... PARENT_SCOPE) does not touch the current scope, so this is a second
# statement rather than part of the sets above.
set(TW_ASIO_ACTIVE "${TW_ASIO_ACTIVE}" PARENT_SCOPE)

if(SMARAGD_MACOS AND ENABLE_COREAUDIO)
    find_library(COREAUDIO_LIBRARY  CoreAudio)
    find_library(AUDIOUNIT_LIBRARY  AudioUnit)
    find_library(AUDIOTOOLBOX       AudioToolbox)
    find_library(COREFOUNDATION     CoreFoundation)
    find_library(AVFOUNDATION       AVFoundation)
    target_compile_definitions(tw_devices PRIVATE QBX_MAC_COREAUDIO=1 QBX_MAC_COREAUDIO_INPUT=1)
    target_link_libraries(tw_devices PRIVATE
        ${COREAUDIO_LIBRARY}
        ${AUDIOUNIT_LIBRARY}
        ${AUDIOTOOLBOX}
        ${COREFOUNDATION}
        ${AVFOUNDATION}
    )
    target_sources(tw_devices PRIVATE
        devices/src/coreaudio_backend.cc
        devices/include/tw/devices/coreaudio_backend.h
        devices/src/coreaudio_input.mm
        devices/src/coreaudio_input.h
    )
    message(STATUS "tw_devices: CoreAudio backend and input (recording) enabled")
endif()

# --- sampler: NassauDigital as a native instrument (proposal 56 §4.1, §4.2) ----
#
# THE CORE IS FOUND, NOT VENDORED. tweggen/nassau-digital is a sibling Nassau
# repo, pinned ONCE for a release as a top-level nassau-suite submodule (the
# author's decision of 2026-10-26, proposal 56 A2). qbx carries NO submodule
# for it: ../cmake/NassauDigital.cmake is a VERBATIM copy of nassau-digital's
# cmake/bootstrap/NassauDigital.cmake (change it there and re-copy), and it
# resolves, in one order:
#   1. -DNASSAU_DIGITAL_DIR=<checkout>   what the nassau-suite superbuild passes
#   2. a sibling ../nassau-digital beside THIS checkout's root
#   3. FetchContent of NASSAU_DIGITAL_GIT_REF below   a bare clone, and qbx's CI
# and logs "nassau-digital: <route>, <dir> at <commit>" on every configure.
#
# REQUIRED, NOT OPTIONAL (proposal 56 B1) — the opposite of the CLAP block's
# WARNING, on purpose: a sampler that silently vanished from a build would take
# its .qxa cases with it and CI would test less than it claims. Finding nothing
# is a FATAL_ERROR naming the clone command.
#
# NASSAU_DIGITAL_GIT_REF is a COMMIT, never a branch (a branch builds different
# code on different days), and it must be a commit on nassau-digital's main: a
# PR branch is deleted on merge. Moving it is its own PR, gated by the whole
# suite (proposal 56 §4.1, "a core bump"). For a RELEASE the suite's pin is the
# authority and this ref is not used (the suite passes NASSAU_DIGITAL_DIR); the
# two are different numbers by design, and the configure log says which was
# built. nassau-dsp, which the core takes from its gate C5 on, is found by the
# core's own locator the same way (the suite passes NASSAU_DSP_DIR too).
set(NASSAU_DIGITAL_GIT_REF "7206b5dd6f47a56abfca30c9352d52690c048565")
# This file sits two levels below the checkout's root (smaragd/tw303a/).
get_filename_component(NASSAU_DIGITAL_SIBLING_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
include(${CMAKE_CURRENT_SOURCE_DIR}/../cmake/NassauDigital.cmake)

tw_module(sampler
    SOURCES
        sampler/include/tw/sampler/twsamplertypes.h
        sampler/include/tw/sampler/twsamplerhost.h
        sampler/include/tw/sampler/twsamplerregistry.h
        sampler/include/tw/sampler/twsamplerprogrammodel.h
        sampler/include/tw/sampler/twsamplerstretch.h
        sampler/src/twsamplerimpl.h
        sampler/src/twsamplertypes.cc
        sampler/src/twsamplerprogrammodel.cc
        sampler/src/twsamplerinstrument.cc
        sampler/src/twsamplerstretch.cc
    # tw_sources since Q4 (QBX-268): the stretch renderer runs twPagedVocoder.
    DEPS tw_core tw_graph tw_events tw_plugins tw_sources
)
# PRIVATE is load-bearing (proposal 56 invariant 1), exactly as for the CLAP
# headers: the core's include directory reaches tw_sampler and nothing else, so
# no other module and no app module can include a core header, and
# check_layering.py needs no rule for it. A static library's PRIVATE link still
# carries the archive to whatever links tw_sampler ($<LINK_ONLY:>).
target_link_libraries(tw_sampler PRIVATE nassau::digital)

# R7 (nassau-digital GATES.md): no -ffast-math, no -march=native — for the core
# AND for the module that drives it. qbx sets neither today (checked for
# proposal 56: smaragd/, tw303a/, main/ CMakeLists.txt), and a future flag change
# that added one would break R7 silently, so the configure stops instead. It
# reads every place a flag can be set before this point: the global flag
# variables of every configuration, the directory's compile options (inherited
# from smaragd/CMakeLists.txt's add_compile_options) and the two targets' own.
set(_tw_sampler_flag_text "${CMAKE_CXX_FLAGS}")
foreach(_cfg DEBUG RELEASE RELWITHDEBINFO MINSIZEREL ${CMAKE_CONFIGURATION_TYPES})
    string(TOUPPER "${_cfg}" _cfg)
    string(APPEND _tw_sampler_flag_text " ${CMAKE_CXX_FLAGS_${_cfg}}")
endforeach()
get_directory_property(_tw_sampler_dir_opts COMPILE_OPTIONS)
get_target_property(_tw_sampler_tgt_opts tw_sampler COMPILE_OPTIONS)
get_target_property(_tw_sampler_core_opts nassau_digital_core COMPILE_OPTIONS)
string(APPEND _tw_sampler_flag_text " ${_tw_sampler_dir_opts} ${_tw_sampler_tgt_opts} ${_tw_sampler_core_opts}")
foreach(_bad -ffast-math -Ofast /fp:fast -march=native -mcpu=native)
    string(FIND "${_tw_sampler_flag_text}" "${_bad}" _at)
    if(NOT _at EQUAL -1)
        message(FATAL_ERROR
            "tw_sampler: the compile flags contain '${_bad}', which nassau-digital's R7 "
            "forbids for the NassauDigital core (determinism and portable bytes). "
            "Remove it, or keep it away from tw_sampler and nassau_digital_core.")
    endif()
endforeach()
message(STATUS "tw_sampler: R7 flag check passed (no -ffast-math, no -march=native)")

# The bytes must not depend on the CPU: -ffp-contract=off forbids FMA fusion,
# so x86-64 (no FMA in the baseline) and aarch64 (FMA everywhere, and clang's
# default contraction ON) produce the SAME samples, which the sampler's render
# goldens assume — the same reason tw_sources carries it below.
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(tw_sampler PRIVATE -ffp-contract=off)
    target_compile_options(nassau_digital_core PRIVATE -ffp-contract=off)
endif()

if(NOT (ENABLE_ALSA OR ENABLE_PIPEWIRE OR ENABLE_PULSEAUDIO OR ENABLE_JACK OR ENABLE_WASAPI OR ENABLE_COREAUDIO))
    message(WARNING "tw303a: no audio backend enabled; the synthesizer will build but cannot output sound.")
endif()

# --- Umbrella target: the app links this until its own modularization phase ------
add_library(tw303a INTERFACE)
target_link_libraries(tw303a INTERFACE
    tw_core tw_pages tw_graph tw_sources tw_dsp tw_mix tw_plugins
    tw_devices tw_sinks tw_playback tw_render tw_record tw_schedule tw_analysis
    tw_sidecar tw_metering tw_events tw_sampler
)

# --- DSP optimization flags (proposal 28 W5) ----------------------------------
# The vocoder and the analyzers are the measured hot paths (warp_bench).
# -O3 enables auto-vectorization of the element-wise loops; without
# -ffast-math GCC will not reassociate FP reductions, so results stay
# bit-identical to -O2. -ffp-contract=off forbids FMA fusion so x86-64
# (baseline: no FMA) and aarch64 (FMA everywhere) produce the SAME bytes —
# the cross-platform determinism the render byte-cmp gates assume.
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(tw_sources PRIVATE -O3 -ffp-contract=off)
    target_compile_options(tw_sidecar PRIVATE -O3 -ffp-contract=off)
endif()
# Legacy include strings ("twcomponent.h", "audio/audio_backend.h", …) resolve
# through forwarding headers; new code uses "tw/<module>/<header>.h" directly.
target_include_directories(tw303a INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/compat)

# --- Module tests (proposal 14, Phase 4) -------------------------------------
# Thin per-module executables: each links ONLY its module's subtree, so a
# test that stops linking is a layering regression in itself. Registered
# with CTest (see also the qxa suite registered in ../CMakeLists.txt).

function(tw_module_test NAME SRC)
    add_executable(${NAME} ${SRC})
    target_link_libraries(${NAME} PRIVATE ${ARGN})
    add_test(NAME ${NAME} COMMAND ${NAME})
endfunction()

tw_module_test(exact_arithmetic_test        core/tests/test_exact_arithmetic.cpp        tw_core)
tw_module_test(serialization_roundtrip_test core/tests/test_serialization_roundtrip.cpp tw_core)
tw_module_test(twfraction_test              core/tests/test_twfraction.cpp              tw_core)
tw_module_test(twwarpmap_test               core/tests/test_twwarpmap.cpp               tw_core)
tw_module_test(timemap_test                 core/tests/test_timemap.cpp                 tw_core)
tw_module_test(twlog_test                   core/tests/test_twlog.cpp                   tw_core)

# QBX-137 / plan 51 stage 1: the user-visible product name reaches the ENGINE.
# It links tw_core and nothing else, which is the gate: the plan's first draft
# put the name in an app_model accessor, and 21 of the 41 surveyed name
# literals are in this subtree, where an app header may not be included. If the
# carrier ever moves out of the generated header to somewhere only the app can
# see, this target stops compiling -- which, per the comment on tw_module_test
# above, is the layering regression announcing itself.
#
# TEST_EXPECTED_PRODUCT_NAME is the same CMake variable arriving by a second
# path, so the test can tell a correctly generated header from a STALE one. A
# test that only asserted "non-empty" could not.
tw_module_test(product_name_test             core/tests/test_product_name.cpp            tw_core)
target_compile_definitions(product_name_test PRIVATE
    TEST_EXPECTED_PRODUCT_NAME="${NASSAU_PRODUCT_NAME}")
# twlog_test asserts a WALL-CLOCK LATENCY BOUND: one non-blocking TW_LOG call
# from a pretend-RT thread must complete in < 2000 us while four threads contend
# the logger lock. That is the whole point of the try_lock, but it means the test
# measures the MACHINE as much as the code -- 137-191 us on an idle box, but
# 4 000-51 000 us at ~100% CPU, failing 6 runs in 10 with no code change. Under
# `ctest -j` the rest of the suite IS that load, so give it the box to itself.
# It must be set HERE, not in ../CMakeLists.txt: set_tests_properties() only
# reaches tests added in the same directory scope, and from the parent
# `if(TEST twlog_test)` is simply false -- it fails silently, not loudly.
set_tests_properties(twlog_test PROPERTIES RUN_SERIAL TRUE)
tw_module_test(io_vector_test               pages/tests/io_vector_test.cc               tw_pages)
# The releaseOldPages retention boundary (FRAMES, not bytes) and the page-memory
# accounting. Both are unreachable from a .qxa case: releaseOldPages has no
# production caller at all, and a page-count assertion tight enough to catch an
# accounting regression would flake on the readahead. So they are pinned here,
# against a page count the test controls exactly.
tw_module_test(graph_test                   graph/tests/graph_test.cc                   tw_graph)
# Proposal 36 B1b: the page's channel dimension. The ONLY gate that can see a
# wrong `samples` -> `channelPtr()` conversion — at width 1, which is every page
# in the tree today, a mistake and a correct conversion are the same instruction,
# so neither the byte-exactness gate nor the grep can tell them apart.
tw_module_test(page_channels_test           graph/tests/page_channels_test.cc           tw_graph)
tw_module_test(latch_orphan_test            graph/tests/latch_orphan_test.cc            tw_graph)
tw_module_test(metering_test                metering/tests/metering_test.cc             tw_metering)
tw_module_test(body_measures_test           body/tests/body_measures_test.cc            tw_body)
tw_module_test(body_joint_test              body/tests/body_joint_test.cc               tw_body)
tw_module_test(body_objective_test          body/tests/body_objective_test.cc           tw_body)
tw_module_test(body_chain_test              body/tests/body_chain_test.cc               tw_body)
tw_module_test(body_plant_test              sidecar/tests/body_plant_test.cc            tw_sidecar)
tw_module_test(plugins_test                 plugins/tests/test_plugin_insert.cc         tw_plugins)
target_compile_definitions(plugins_test PRIVATE TEST_PLUGIN_INSERT_MAIN=1)
if(TARGET twtestclap)
    # The fixture's absolute path, resolved by the generator so it is correct for
    # whatever output layout the platform picks. Its presence is also what makes
    # the CLAP half of plugins_test compile at all — the test #ifdefs on it, so a
    # build without the submodule skips those checks instead of failing to build.
    add_dependencies(plugins_test twtestclap)
    target_compile_definitions(plugins_test PRIVATE
        TW_TESTCLAP_PATH="$<TARGET_FILE:twtestclap>")
endif()
# The M6 counterpart. Same shape: its presence is what makes the VST3 half of
# plugins_test compile at all, so a build without the submodule skips those
# checks instead of failing to build.
if(TARGET twtestvst3)
    add_dependencies(plugins_test twtestvst3)
    target_compile_definitions(plugins_test PRIVATE
        TW_TESTVST3_PATH="$<TARGET_FILE:twtestvst3>")
endif()
# Proposal 60 M1 (QBX-406): the PDC fixture (tw.test.clap.latency and its VST3
# twin) driven by a RAW host that counts what the plugin asks for -- the
# reported value follows the Latency parameter, and every reset re-requests a
# restart. qbx's own backends would hide the count (twClapPlugin keeps a flag
# only an editor drains; twVst3ComponentHandler drops a restart raised inside a
# host call), so the test loads the modules itself through the backends'
# private module loaders. The VST3 half needs the SDK's private include path,
# as vst3_host_test does, and compiles only where both exist.
if(TARGET twtestclap)
    tw_module_test(latency_fixture_test plugins/tests/latency_fixture_test.cc tw_plugins)
    add_dependencies(latency_fixture_test twtestclap)
    target_include_directories(latency_fixture_test PRIVATE
        ${TW_CLAP_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/plugins/src)
    target_compile_definitions(latency_fixture_test PRIVATE
        TW_TESTCLAP_PATH="$<TARGET_FILE:twtestclap>")
    set_target_properties(latency_fixture_test PROPERTIES AUTOMOC OFF)
    if(TARGET twtestvst3 AND TARGET vst3_probe)
        add_dependencies(latency_fixture_test twtestvst3)
        target_include_directories(latency_fixture_test PRIVATE ${TW_VST3_INC})
        target_compile_definitions(latency_fixture_test PRIVATE
            TW_TESTVST3_PATH="$<TARGET_FILE:twtestvst3>")
    endif()
endif()
# QBX-313: the VST3 host objects, driven directly - IComponentHandler2::setDirty
# is offered, reported, and filtered inside a host-initiated call. Needs the
# backend's private header and the SDK's (private) include path, as vst3_probe
# does; vst3_probe exists exactly when the VST3 backend is built.
if(TARGET vst3_probe)
    tw_module_test(vst3_host_test plugins/tests/vst3_host_test.cc tw_plugins)
    target_include_directories(vst3_host_test PRIVATE
        ${TW_VST3_INC}
        ${CMAKE_CURRENT_SOURCE_DIR}/plugins/src)
    set_target_properties(vst3_host_test PROPERTIES AUTOMOC OFF)
endif()
# QBX-402: a .vst3 BUNDLE under a non-ASCII directory resolves to its binary
# and loads -- the conventional inner name and the sole-file fallback. The
# bundle is laid out from the flat twtestvst3 fixture at run time. Not on macOS,
# where a bundle is opened as a CFBundle (twtestvst3bundle gates that path).
if(TARGET vst3_probe AND TARGET twtestvst3 AND NOT APPLE)
    tw_module_test(vst3_bundle_path_test plugins/tests/vst3_bundle_path_test.cc tw_plugins)
    target_include_directories(vst3_bundle_path_test PRIVATE
        ${TW_VST3_INC}
        ${CMAKE_CURRENT_SOURCE_DIR}/plugins/src)
    set_target_properties(vst3_bundle_path_test PROPERTIES AUTOMOC OFF)
    add_dependencies(vst3_bundle_path_test twtestvst3)
    target_compile_definitions(vst3_bundle_path_test PRIVATE
        TW_TESTVST3_PATH="$<TARGET_FILE:twtestvst3>")
endif()
# The scanner/cache gate (proposal 08 M2): cache hit / miss / invalidate-on-mtime,
# the stickiness of a failed record, and the out-of-process probe. It needs
# plugins/src on its include path for the cache's private header, and both the
# fixture module and the probe executable built first.
tw_module_test(plugins_scan_test             plugins/tests/scan_test.cc                  tw_plugins)
target_include_directories(plugins_scan_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/plugins/src)
if(TARGET twtestclap)
    add_dependencies(plugins_scan_test twtestclap)
    target_compile_definitions(plugins_scan_test PRIVATE
        TW_TESTCLAP_PATH="$<TARGET_FILE:twtestclap>")
endif()
if(TARGET twtestvst3)
    add_dependencies(plugins_scan_test twtestvst3)
    target_compile_definitions(plugins_scan_test PRIVATE
        TW_TESTVST3_PATH="$<TARGET_FILE:twtestvst3>")
endif()
if(TARGET twtestvst3bundle)
    add_dependencies(plugins_scan_test twtestvst3bundle)
    target_compile_definitions(plugins_scan_test PRIVATE
        TW_TESTVST3_BUNDLE_PATH="${TW_TESTVST3_BUNDLE}")
endif()
if(TARGET smaragd_pluginprobe)
    add_dependencies(plugins_scan_test smaragd_pluginprobe)
    target_compile_definitions(plugins_scan_test PRIVATE
        TW_PLUGINPROBE_PATH="$<TARGET_FILE:smaragd_pluginprobe>")
endif()
# The scan gate asserts exact module counts against a controlled fixture dir, so
# it must NOT also enumerate the machine's system AudioUnits (proposal 08 M8).
set_tests_properties(plugins_scan_test PROPERTIES ENVIRONMENT "SMARAGD_SCAN_AU=0")
# The AudioUnit backend gate (proposal 08 M8). Built only where the AU backend
# is; it skips at runtime when the machine registers no hostable AU, so it is
# safe on a headless mac. Needs plugins/src for the backend's private header.
if(_tw_have_au)
    tw_module_test(au_test plugins/tests/au_test.cc tw_plugins)
    target_include_directories(au_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/plugins/src)
    target_compile_definitions(au_test PRIVATE TW_HAVE_AU=1)
endif()
tw_module_test(sources_test                 sources/tests/sources_test.cc               tw_sources)
# Proposal 36 B3: the clip path goes wide. The one gate that reads a REAL STEREO
# FILE through the reader seam and compares every page channel sample-for-sample
# against the source at the same position — an RMS check cannot see the failure
# §4.3 exists to prevent (channel 1 holding the next page's audio). It lives in
# sources/tests because tw_sources is what it needs and what the module DAG
# allows; the scheduler half of AC B3.2 is the qxa case mc_stereo_clip_width.
tw_module_test(wide_reader_test             sources/tests/wide_reader_test.cc           tw_sources)
target_compile_definitions(wide_reader_test PRIVATE
    TW_STEREO_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/../tests/test_stereo.wav"
    TW_MONO_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/../tests/test_position.wav")
tw_module_test(vocoder_test                 sources/tests/vocoder_test.cc               tw_sources)
# QBX-305: twSampleSource decodes on a RAW std::thread without Qt adopting it
# (THREADING rule 1). The sampler's generation job decodes a dropped file on
# one; a QFile in the loader made Qt adopt the worker, whose Qt-TLS cleanup at
# thread exit then crashed on Windows. The witness counts QObjects constructed
# inside a twQtFreeScope (adoption builds one, the QAdoptedThread), and two
# control sections prove it bites. Also: a non-ASCII path still decodes.
tw_module_test(sample_source_thread_test    sources/tests/sample_source_thread_test.cc  tw_sources)
target_compile_definitions(sample_source_thread_test PRIVATE
    TW_MONO_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/../tests/test_position.wav")
# NOT a gate: timing benchmark for the W5 SIMD work (run manually).
add_executable(warp_bench sources/tests/warp_bench.cc)
target_link_libraries(warp_bench PRIVATE tw_sources tw_sidecar)
tw_module_test(mix_test                     mix/tests/mix_test.cc                       tw_mix)
tw_module_test(panlaw_test                  mix/tests/panlaw_test.cc                    tw_mix)
# QBX-196: twCompColumn::xfadeSpanOf, the crossfade query a painter asks, is
# the fade the column RENDERS -- measured in a frozen page at every clamp.
tw_module_test(compcolumn_test              mix/tests/compcolumn_test.cc                tw_mix)
tw_module_test(schedule_test                schedule/tests/schedule_test.cc             tw_schedule tw_pages)
tw_module_test(events_test                  events/tests/events_test.cc                 tw_events)
# The committed SMF corpus (type 0 with running status, a multi-track type 1 with
# meta + sysex, a 30k-event file, and the writer-authored ones the byte-identity
# check needs) is read from the source tree, not copied - the test only reads.
target_compile_definitions(events_test PRIVATE
    TW_EVENTS_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/events/tests/fixtures")
# The MIDI device layer (proposal 37 P7a): the scheduler's timing and shutdown,
# the capture port, the env-var selection, and the audio capture backend's
# host-time -> frame map. It measures WALL-CLOCK LATENESS of a paced sender, so
# like twlog_test it measures the machine as much as the code — RUN_SERIAL, or a
# -j4 run's own load is what it reports.
tw_module_test(devices_midi_test            devices/tests/midi_test.cc                  tw_devices)
set_tests_properties(devices_midi_test PROPERTIES RUN_SERIAL TRUE)
# The INPUT device layer (proposal 21 L0): the SPSC ring under a producer three
# times the consumer's block (the WASAPI tail-drop regression), FileAudioInput's
# paced replay of a position-coded fixture it generates itself, the capture MIDI
# input's injection order, and the backend selection. Like devices_midi_test it
# measures WALL-CLOCK pacing, so it needs the box to itself. It reaches
# file_input.h, which is PRIVATE to the module (src/), the same way
# plugins_scan_test reaches the scan cache's private header.
tw_module_test(devices_input_test           devices/tests/input_test.cc                 tw_devices)
target_include_directories(devices_input_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/devices/src)
set_tests_properties(devices_input_test PROPERTIES RUN_SERIAL TRUE)

# The CROSS-PLATFORM half of the ASIO backend (proposal 35 Phase 2): device-id
# routing, the SPSC ring, the buffer-size granularity walk and the sample
# converters. Every one of those is a header with no SDK type and no Windows
# type in it, deliberately, so this runs on macOS and Linux too — which is the
# only coverage those four will ever get, since everything that touches a real
# driver is Windows-manual by nature. NOT RUN_SERIAL: it measures nothing
# wall-clock and opens no device.
tw_module_test(multi_backend_test           devices/tests/multi_backend_test.cc         tw_devices)
target_include_directories(multi_backend_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/devices/src)
# QBX-456: WHOSE render callback a shared output device runs. AsioDevice and
# AsioBackend are Windows-only, but their choice of callback and their facade
# lifecycle are the SDK-free devices/src/shared_output.h, which this drives over
# a fake device modelling AsioDevice's one callback and start refcount. Opens
# no device and measures nothing wall-clock: NOT RUN_SERIAL.
tw_module_test(shared_output_test           devices/tests/shared_output_test.cc         tw_devices)
target_include_directories(shared_output_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/devices/src)
# The CAPTURE BRIDGE gate (proposal 21 L3a): twGrowingCaptureSource as a data
# structure, then the whole fan-out end to end over a paced FileAudioInput —
# pages == WAV == the input file SAMPLE-EXACT at 2 and 6 channels, a
# deliberately stalled WAV writer that must not cost a single ring overrun, the
# live-lane pull, the per-sink channel mask, and RecordingSession as a bridge
# consumer. It drives a REAL-TIME PACED device, so like devices_input_test it
# measures the machine as well as the code: RUN_SERIAL. It reaches file_input.h
# (PRIVATE to tw_devices) the same way devices_input_test does, and writes its
# fixtures into the build tree rather than the source tree.
tw_module_test(record_bridge_test           record/tests/record_bridge_test.cc          tw_record)
# The loopback CALIBRATION measurement (proposal 21 L6a). Pure arithmetic over
# two buffers, so it runs on every platform — the physical half of a loopback
# (a cable between an output and an input) is Windows-manual by nature and is
# not what this gates.
tw_module_test(loopback_test                record/tests/loopback_test.cc               tw_record)
# QBX-456: runLoopback leaves no render callback behind on any return, and the
# callback it installs owns its state. A deterministic fake duplex device (no
# threads, no clock), so it runs everywhere and is NOT RUN_SERIAL.
tw_module_test(loopback_runner_test         record/tests/loopback_runner_test.cc        tw_record)
# QBX-529: the live pull's standing margin, through the product's own decision
# (liveGateTake) on a virtual timeline of scripted device jitter and a late
# block. No thread, no clock: NOT realtime, NOT RUN_SERIAL.
tw_module_test(record_live_gate_test        record/tests/live_gate_test.cc              tw_record)
target_include_directories(record_bridge_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/devices/src)
set_tests_properties(record_bridge_test PROPERTIES RUN_SERIAL TRUE TIMEOUT 300
    ENVIRONMENT "TW_RECORD_TEST_DIR=${CMAKE_CURRENT_BINARY_DIR}/record-test")
file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/record-test)
# Proposal 36 B2: components declare their width (getOutputChannels), the wide
# render path exists (renderPageWide), the plug channel rule and the direct
# bound-page read. It lives under schedule/tests because AC B2.1 requires the
# wide page to travel THROUGH THE REAL SCHEDULER — B1b proved the page at unit
# level only — and schedule is the module whose tests may link tw_schedule.
tw_module_test(wide_graph_test              schedule/tests/wide_graph_test.cc           tw_schedule tw_pages)
# The synthetic 4-channel component stays where B1b put it (graph/tests, in a
# HEADER precisely so B2 could promote it without moving it); this is the one
# include path that reaches it.
target_include_directories(wide_graph_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/graph/tests)
tw_module_test(sidecar_test                 sidecar/tests/sidecar_test.cc               tw_sidecar)

# tw_sinks's test (QBX-145). It replaced mp3_candidates_test, a string test over
# the dlopen candidate list of an MP3 writer whose open() always failed -- it
# passed for as long as MP3 export was broken. MP3 now goes through libsndfile
# (SF_FORMAT_MPEG), so this writes a sine, reads it back through libsndfile and
# checks length and energy, the writer's refusals (>2 channels, non-MPEG rates),
# that the availability probe agrees with them, that the bitrate reaches the
# encoder, and (Windows) that every writer opens a non-ANSI UTF-8 path. It needs
# a libsndfile built with MPEG support, which is the same libsndfile MP3 import
# (mp3_sample_import.qxa) already requires on every platform.
tw_module_test(mp3_writer_test              sinks/tests/test_mp3_writer.cc              tw_sinks)
if(SMARAGD_WINDOWS)
    target_link_libraries(mp3_writer_test PRIVATE SndFile::sndfile)
else()
    target_link_libraries(mp3_writer_test PRIVATE PkgConfig::SNDFILE)
endif()
tw_module_test(analyzers_test               sidecar/tests/analyzers_test.cc             tw_sidecar)
tw_module_test(groove_test                  sidecar/tests/groove_test.cc                tw_sidecar)
# The M0 fixture corpus (proposal 40) is read from the source tree, not
# copied -- the test only reads the committed WAVs and manifest.json.
target_compile_definitions(groove_test PRIVATE
    TW_GROOVE_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/tests/groove")
# The pendulum core integrates a 5-unit ensemble over whole-file envelope
# streams (up to 64 s at 200 Hz) for 12 fixtures under BOTH estimators; -O3
# keeps this test's wall clock reasonable the same way sidecar/CMakeLists.txt
# already does for the vocoder analysis path (see the -O3 note beside
# tw_sidecar above).
if(NOT MSVC)
    target_compile_options(groove_test PRIVATE -O2)
endif()
# tw_schedule + tw_pages are named EXPLICITLY (playback already depends on both,
# so this is a link-line fact, not a new module edge — check_layering.py's DAG is
# unchanged): the position-coded case constructs a CapturePagePool and a
# CaptureRevalidator and hands the latter to AudioEngine::setScheduler, which is
# the first time the demand scheduler is exercised from a unit test at all.
tw_module_test(playback_test                playback/tests/playback_test.cc             tw_playback tw_schedule tw_pages tw_plugins tw_mix)
# The proposal 21 L1a SYNTHETIC-PLAN HARNESS runs a live plan over the REAL
# `tw.test.clap.gain` fixture and compares it, sample for sample, against the
# frozen render of the same material through the same insert. Without the CLAP
# submodule the harness compiles out (the test #ifdefs on the path) and the rest
# of playback_test is unaffected.
if(TARGET twtestclap)
    add_dependencies(playback_test twtestclap)
    target_compile_definitions(playback_test PRIVATE
        TW_TESTCLAP_PATH="$<TARGET_FILE:twtestclap>")
endif()
# RUN_SERIAL, for the same reason twlog_test and devices_input_test are: this
# binary carries a WALL-CLOCK-SHAPED assertion. L1a T2 -- "a steady run causes
# NO repositions" -- is a claim about a pump keeping up with a clock, and a
# loaded box makes it reposition legitimately. It is not an isolation bug: the
# test shares no file, no key and no device with anything.
#
# MEASURED on a 4-core box, same binary, no code change: 10 of 10 idle, and
# 4 of 8 with six spinners running. It surfaced under `ctest -j4`, which on
# 4 cores is full saturation rather than the comfortable setting CLAUDE.md's
# 16-core table describes.
#
# The assertion is NOT weakened to buy this back. It is the one thing standing
# between the current pump and the fill-until-full pump it replaced, which
# repositioned on every clock stamp.
set_tests_properties(playback_test PROPERTIES RUN_SERIAL TRUE)
# QBX-498 (plan 61 M0, playback inv. 37): THE LIVE-LANE INTERLEAVING SWEEP,
# compiled into playback_test and run one (owner state, second event) pair
# per ctest entry, so a failure names its cells and runs alone. Each entry
# asserts its cells' pinned baseline (playback/tests/live_sweep_baseline.inc).
# On the virtual clock, so not RUN_SERIAL; the 2 s hang limit inside a cell
# is the only real-time bound.
target_sources(playback_test PRIVATE playback/tests/live_sweep.cc)
foreach(_ctx pump arriving rechased departing released takenback full frozen)
    foreach(_ev arm disarm laggrow lagshrink aligngrow alignshrink seek wrap shrinkgrow seekaligngrow seekback tooutput)
        # QBX-541: the full job meets an arm, the frozen input a disarm.
        if(_ctx STREQUAL "full" AND NOT _ev STREQUAL "arm")
            continue()
        endif()
        if(_ctx STREQUAL "frozen" AND NOT _ev STREQUAL "disarm")
            continue()
        endif()
        if(_ev STREQUAL "shrinkgrow" AND NOT _ctx STREQUAL "rechased")
            continue()
        endif()
        if(_ev STREQUAL "seekaligngrow" AND NOT _ctx STREQUAL "pump")
            continue()
        endif()
        if(_ev STREQUAL "seekback" AND NOT (_ctx STREQUAL "pump" OR _ctx STREQUAL "departing"))
            continue()
        endif()
        # QBX-546: a cancelled member's processor moved onto the output track.
        if(_ev STREQUAL "tooutput" AND NOT _ctx STREQUAL "arriving")
            continue()
        endif()
        if(_ev STREQUAL "disarm" AND (_ctx STREQUAL "released" OR _ctx STREQUAL "takenback"))
            continue()
        endif()
        add_test(NAME playback_sweep.${_ctx}.${_ev}
                 COMMAND playback_test --sweep ${_ctx}.${_ev})
        set_tests_properties(playback_sweep.${_ctx}.${_ev} PROPERTIES TIMEOUT 600)
    endforeach()
endforeach()
# fix/stateful-insert-retry: a stateful insert in a twPluginChain, demanded
# through CaptureRevalidator (the path every export and playback readahead
# takes), must be rendered exactly once per page. Registered under playback/
# only because check_layering lets a playback test see both tw/schedule and
# tw/plugins; it needs nothing from the engine itself.
tw_module_test(scheduled_insert_continuity_test playback/tests/scheduled_insert_continuity_test.cc tw_schedule tw_pages tw_plugins)
tw_module_test(render_test                  render/tests/render_test.cc                 tw_render)
# Proposal 56 Q0.2: NassauDigital through registerBuiltin, twSamplerHost by
# capability, installs through applyToInstances read by process(), the
# generator rows, and the state blob that holds no sample. Links the core only
# through tw_sampler — the test cannot include a core header either.
tw_module_test(sampler_test                 sampler/tests/sampler_test.cc               tw_sampler tw_plugins)
# QBX-145: render_test reads its MP3 render back to check length and energy,
# so it links libsndfile itself (a third-party link, not a module edge).
if(SMARAGD_WINDOWS)
    target_link_libraries(render_test PRIVATE SndFile::sndfile)
else()
    target_link_libraries(render_test PRIVATE PkgConfig::SNDFILE)
endif()

# --- the real-time tier (QBX-510) --------------------------------------------
#
# The module tests whose result depends on wall-clock scheduling carry the CTest
# label `realtime`, like the qxa cases that say `<!-- ctest-label: realtime -->`
# (../CMakeLists.txt). `ci/gates.sh --fast` leaves them out and
# tools/rt_runner.sh runs them continuously after merge; plain gates.sh and CI
# run everything. These are the five whose assertions are wall-clock bounds:
#   twlog_test          one non-blocking TW_LOG call under contention < 2 ms.
#   devices_midi_test   the paced MIDI sender's lateness and stop() join time.
#   devices_input_test  the null and file inputs are PACED at their rate.
#   playback_test       the live pump threaded against a paced device ("the
#                       pump stayed ahead", late commits, repositions).
#   record_bridge_test  a paced input fan-out where a stalled writer must not
#                       cost one ring overrun.
# Not labelled, though threaded: schedule_test, graph_test,
# render_test, plugins_test -- their clocks are hang guards (a deadline that
# only bounds a wait), so load makes them slower, not wrong. Must be set in THIS
# directory scope, for the reason the twlog_test note above gives.
set_property(TEST twlog_test devices_midi_test devices_input_test playback_test
                  record_bridge_test
             APPEND PROPERTY LABELS realtime)
