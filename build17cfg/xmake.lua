-- Skyrim 1.7 beta of DeliciousCore: the same sources against alandtse's CommonLibSSE-NG 22.x (knows 1.7 and the
-- format-5 Address Library). Used by tools/build17.ps1, which copies this file into the ignored build17 folder.
-- Pattern from BondedSteeds/build17cfg (24.12.2026).
set_xmakever('3.0.1')
includes(os.getenv('COMMONLIB_PATH'))

set_project('DeliciousCore')
set_version('1.2.1')
set_license('GPL-3.0')
set_languages('c++23')
set_toolset('msvc', 'ninja')
add_rules('mode.release')

target('DeliciousCore')
    add_deps('commonlibsse-ng')
    set_symbols('debug')
    add_rules('commonlibsse-ng.plugin', {
        name        = 'DeliciousCore',
        author      = 'LencevioX',
        description = 'Delicious in Skyrim - core: stocks per star, cooking, gathering skills, garden, Prisma menus.'
    })
    local root = os.getenv('DIS_ROOT')
    add_files(root .. '/src/**.cpp')
    add_includedirs(root .. '/src', root .. '/extern')
    set_pcxxheader(root .. '/src/pch.h')
    add_cxxflags('/EHsc', '/utf-8', '/permissive-', '/Zc:preprocessor', '/wd4100', '/wd4189', {force = true})
    add_defines('DIS_BUILD17', 'WIN32_LEAN_AND_MEAN', 'NOMINMAX')
