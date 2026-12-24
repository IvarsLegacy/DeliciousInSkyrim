set_xmakever('3.0.1')
includes('../ETHOS/lib/commonlibsse-ng')

set_project('DeliciousCore')
set_version('1.2.0')
set_license('GPL-3.0')

set_languages('c++23')
set_warnings('allextra')
set_policy('package.requires_lock', true)
set_toolset('msvc', 'ninja')

add_rules('mode.debug', 'mode.releasedbg', 'mode.release')

target('DeliciousCore')
    add_deps('commonlibsse-ng')
    set_symbols('debug')
    local runtime = 'se_ae'
    if has_config('skyrim_ae') and not has_config('skyrim_se') then
        runtime = 'ae'
    elseif has_config('skyrim_se') and not has_config('skyrim_ae') then
        runtime = 'se'
    end
    add_rules('commonlibsse-ng.plugin', {
        name        = 'DeliciousCore',
        author      = 'LencevioX',
        description = 'Delicious in Skyrim - core: stocks per star, cooking, gathering skills, garden, Prisma menus.',
        runtime     = runtime
    })
    add_files('src/**.cpp')
    add_headerfiles('src/**.h')
    add_includedirs('src', 'extern')
    set_pcxxheader('src/pch.h')
