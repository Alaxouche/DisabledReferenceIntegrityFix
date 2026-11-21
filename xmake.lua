set_xmakever('3.0.1')
includes(os.getenv('CLIBDT_COMMONLIB_SOURCE'))

set_project('DisabledReferenceIntegrityFix')
set_version((os.getenv('CLIBDT_PROJECT_VERSION') or '1.5.0'))
set_license('GPL-3.0')

set_languages('c++23')
set_warnings('allextra')
set_policy('package.requires_lock', true)
set_toolset('msvc', 'ninja')

add_rules('mode.debug', 'mode.releasedbg', 'mode.release')

option('skyrim_se')
    set_default(false)
    set_showmenu(true)
    set_description('Build for Skyrim Special Edition')
option_end()

option('skyrim_ae')
    set_default(false)
    set_showmenu(true)
    set_description('Build for Skyrim Anniversary Edition')
option_end()

option('skyrim_vr')
    set_default(false)
    set_showmenu(true)
    set_description('Build for Skyrim VR only')
option_end()

if has_config('skyrim_vr') and (has_config('skyrim_se') or has_config('skyrim_ae')) then
    raise('Cannot combine Skyrim VR with SE/AE builds. Enable only one configuration.')
end

target('DisabledReferenceIntegrityFix')
    add_deps('commonlibsse-ng')

    local runtime = 'se_ae'
    if has_config('skyrim_vr') then
        runtime = 'vr'
    elseif has_config('skyrim_ae') and not has_config('skyrim_se') then
        runtime = 'ae'
    elseif has_config('skyrim_se') and not has_config('skyrim_ae') then
        runtime = 'se'
    end

    add_rules('commonlibsse-ng.plugin', {
        name        = 'DisabledReferenceIntegrityFix',
        author      = 'Alaxouche',
        description = 'Fixes references incorrectly disabled, deleted or parked below the world floor.',
        runtime     = runtime,
        options = {
            address_library = true
        }
    })

    add_files('src/**.cpp')
    add_headerfiles('src/**.h')
    
    -- Install INI file alongside DLL
    after_install(function (target)
        local installdir = target:installdir()
        os.cp("$(projectdir)/DisabledReferenceIntegrityFix.ini", path.join(installdir, "SKSE/Plugins/DisabledReferenceIntegrityFix.ini"))
        print("✓ Installed DisabledReferenceIntegrityFix.ini to: " .. path.join(installdir, "SKSE/Plugins/"))
    end)

    add_includedirs(
        'src',
        '$(projectdir)'
    )

    set_pcxxheader('src/pch.h')
    -- Emit a .pdb next to the .dll so crash logs can be symbolicated.
    -- Added automatically by ClibDT.
    set_symbols('debug')
    set_strip('none')


    if has_config('skyrim_vr') then
        add_defines('ENABLE_SKYRIM_VR')
    elseif has_config('skyrim_se') and not has_config('skyrim_ae') then
        add_defines('ENABLE_SKYRIM_SE')
    elseif has_config('skyrim_ae') and not has_config('skyrim_se') then
        add_defines('ENABLE_SKYRIM_AE')
    else
        add_defines('ENABLE_SKYRIM_SE')
        add_defines('ENABLE_SKYRIM_AE')
    end

-- CLibDT6 path adapter: keep old CommonLib sources unchanged while avoiding MAX_PATH in generated PCH paths.
target('commonlibsse-ng')
    before_config(function(target)
        local header = target:pcheaderfile('cxx')
        if header then target:pcheaderfile_set('cxx', path.absolute(header)) end
    end)
target_end()
