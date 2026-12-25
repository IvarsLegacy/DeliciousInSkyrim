-- Skyrim 1.7 beta of RandomSpawnFramework: the same sources against alandtse's CommonLibSSE-NG 22.x (knows 1.7 and the
-- format-5 Address Library). Used by tools/build17.ps1, which copies this file into the ignored build17 folder (25.12.2026).
set_xmakever('3.0.1')
includes(os.getenv('COMMONLIB_PATH'))

set_project('RandomSpawnFramework')
set_version('0.1.0')
set_license('GPL-3.0')
set_languages('c++23')
set_toolset('msvc', 'ninja')
add_rules('mode.release')

target('RandomSpawnFramework')
    add_deps('commonlibsse-ng')
    set_symbols('debug')
    add_rules('commonlibsse-ng.plugin', {
        name        = 'RandomSpawnFramework',
        author      = 'LencevioX',
        description = 'Generic INI driven random spawn framework (temporary and persistent spawn profiles).'
    })
    local root = os.getenv('RSF_ROOT')
    add_files(root .. '/src/**.cpp')
    add_includedirs(root .. '/src')
    set_pcxxheader(root .. '/src/pch.h')
    add_cxxflags('/EHsc', '/utf-8', '/permissive-', '/Zc:preprocessor', '/wd4100', '/wd4189', {force = true})
    add_defines('RSF_BUILD17', 'WIN32_LEAN_AND_MEAN', 'NOMINMAX')
