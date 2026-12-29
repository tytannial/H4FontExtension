cmake_minimum_required(VERSION 3.25)
project(H4CN VERSION 3.3.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# heroes4.exe is 32-bit and every address in game_addrs.h belongs to that image:
# this target must never be built for x64. The presets pin x86.
add_library(H4CN SHARED
    blit.cc
    blit.h
    config.cc
    config.h
    diagnostics.cc
    diagnostics.h
    font_cache.cc
    font_cache.h
    font_profile.cc
    font_profile.h
    game_addrs.h
    game_types.h
    hooks.cc
    hooks.h
    inline_hook.cc
    inline_hook.h
    main.cc
    raster_dwrite.cc
    raster_gdi.cc
    raster_util.h
    render_backend.h
    text_edit_model.cc
    text_edit_model.h
    text_input.cc
    text_input.h
    wrap.cc
    wrap.h
)

# The startup line in H4CN.log carries this; a stale-looking version string in a
# player's log is the cheapest way to spot an outdated deployment.
configure_file(version.h.in ${CMAKE_CURRENT_BINARY_DIR}/generated/version.h @ONLY)

target_compile_definitions(H4CN PRIVATE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
)

# generated/ carries version.h; ../deps carries the single-header toml++ that
# only config.cc includes.
target_include_directories(H4CN PRIVATE
    ${CMAKE_CURRENT_BINARY_DIR}/generated
    ${CMAKE_CURRENT_SOURCE_DIR}/../deps
)

if(MSVC)
    # /utf-8: sources are UTF-8 without BOM (font-alias comments carry CJK);
    # without it cl.exe assumes the ANSI codepage and every such file gets a
    # C4819 warning. All narrow *literals* are ASCII, so the execution charset
    # change is inert; CJK names reach the log via WideCharToMultiByte at
    # runtime, not through literals.
    target_compile_options(H4CN PRIVATE /W4 /permissive- /utf-8)
endif()

# Whole-program optimisation (/GL + /LTCG) for the shipped Release build only.
# It lets the compiler inline across the module - most valuably turning the
# virtual Advancer::Advance call in the WrapText measurement loop into a direct
# GlyphRouter::Advance, and the per-character original/GDI routing check, which
# is the hot path for every width/wrap/height pass. Debug is left untouched (it
# is never shipped) so breakpoints and step-through keep working. check_ipo_
# supported guards toolchains without LTCG; Ninja+MSVC has it.
include(CheckIPOSupported)
check_ipo_supported(RESULT H4CN_IPO_SUPPORTED OUTPUT H4CN_IPO_OUTPUT)
if(H4CN_IPO_SUPPORTED)
    set_target_properties(H4CN PROPERTIES INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
else()
    message(STATUS "IPO not supported, Release builds without LTCG: ${H4CN_IPO_OUTPUT}")
endif()

# gdi32 renders the GDI-backend glyphs (and hands out the DIB the DirectWrite
# backend reads back), user32 hands out the screen DC (GetDC/ReleaseDC), kernel32
# provides the memory and code-patching APIs, and dwrite is the DirectWrite glyph
# rasteriser selected by [render].backend. Nothing else: the blitter is
# hand-written, so no other drawing call sneaks in.
target_link_libraries(H4CN PRIVATE
    dwrite
    gdi32
    imm32
    kernel32
    user32
)

set_target_properties(H4CN PROPERTIES
    OUTPUT_NAME "H4CN"
    SUFFIX ".asi"
    PREFIX ""
    DEBUG_POSTFIX ""
)

# Host unit tests for the pure line-breaking logic. wrap.cc measures through
# the Advancer interface, so this target links neither GDI nor the game code;
# it is a console exe, never part of the shipped .asi.
option(H4CN_BUILD_TESTS "Build the WrapText host tests (console exe)" OFF)
if(H4CN_BUILD_TESTS)
    enable_testing()
    add_executable(wrap_tests
        tests/wrap_test.cc
        wrap.cc
        wrap.h
    )
    target_compile_definitions(wrap_tests PRIVATE
        NOMINMAX
        WIN32_LEAN_AND_MEAN
    )
    if(MSVC)
        target_compile_options(wrap_tests PRIVATE /W4 /permissive- /utf-8)
    endif()
    add_test(NAME wrap_tests COMMAND wrap_tests)

    # Pure half of the config layer: ParseConfig/Resolve against in-memory
    # TOML text. config.cc still drags in diagnostics.cc (file reads are not
    # exercised), which needs no libraries beyond the defaults.
    add_executable(config_tests
        tests/config_test.cc
        config.cc
        diagnostics.cc
        font_profile.cc
    )
    target_include_directories(config_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../deps
    )
    target_compile_definitions(config_tests PRIVATE
        NOMINMAX
        WIN32_LEAN_AND_MEAN
    )
    if(MSVC)
        target_compile_options(config_tests PRIVATE /W4 /permissive- /utf-8)
    endif()
    add_test(NAME config_tests COMMAND config_tests)

    add_executable(text_edit_tests
        tests/text_edit_test.cc
        text_edit_model.cc
        wrap.cc
        wrap.h
    )
    target_compile_definitions(text_edit_tests PRIVATE
        NOMINMAX
        WIN32_LEAN_AND_MEAN
    )
    if(MSVC)
        target_compile_options(text_edit_tests PRIVATE /W4 /permissive- /utf-8)
    endif()
    add_test(NAME text_edit_tests COMMAND text_edit_tests)
endif()

# Optional: copy the plugin into the ASI loader's scan folder after every build.
# The loader's version.ini sets LoadFromScriptsOnly=1, so that folder is
# <game>\plugins - not the game directory itself.
#   ./build.ps1 -Config Release -DeployDir 'D:\Games\Heroes4\plugins'
set(H4CN_DEPLOY_DIR "" CACHE PATH
    "ASI plugin directory (usually <game>\\plugins) to copy H4CN.asi into (empty = do not copy)")
if(H4CN_DEPLOY_DIR)
    add_custom_command(TARGET H4CN POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:H4CN>" "${H4CN_DEPLOY_DIR}/H4CN.asi"
        COMMENT "Deploying H4CN.asi to ${H4CN_DEPLOY_DIR}"
        VERBATIM
    )
endif()

# Optional: the same binary as a Heroes4GL mod. Its loader scans <game>\mods
# for *.mod, so the copy must carry that extension; install one host copy only
# (see the mod-exports comment in main.cc). The target directory must exist.
set(H4CN_MOD_DIR "" CACHE PATH
    "Heroes4GL mods directory (<game>\\mods) to copy H4CN.mod into (empty = do not copy)")
if(H4CN_MOD_DIR)
    add_custom_command(TARGET H4CN POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:H4CN>" "${H4CN_MOD_DIR}/H4CN.mod"
        COMMENT "Deploying H4CN.mod to ${H4CN_MOD_DIR}"
        VERBATIM
    )
endif()
