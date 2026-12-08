set(FIZMO_HAS_WAYLAND OFF)
set(FIZMO_WAYLAND_SOURCES "")
set(FIZMO_WAYLAND_INCLUDE_DIRS "")
set(FIZMO_WAYLAND_CONFIG_HEADER "${FIZMO_GENERATED_DIR}/fizmo_wayland_config.hpp")

if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT ANDROID)
    option(FIZMO_WAYLAND "Build the native Wayland window backend (picked at runtime in a Wayland session, X11 stays as the fallback)" ON)
else()
    set(FIZMO_WAYLAND OFF)
endif()

if(FIZMO_WAYLAND)
    find_package(PkgConfig QUIET)
    set(_fizmo_wl_hint_dirs "")

    if(PkgConfig_FOUND)
        pkg_check_modules(FIZMO_WAYLAND_PC QUIET wayland-client wayland-cursor xkbcommon)
        if(FIZMO_WAYLAND_PC_FOUND)
            list(APPEND _fizmo_wl_hint_dirs ${FIZMO_WAYLAND_PC_INCLUDE_DIRS})
        endif()
        if(NOT FIZMO_WAYLAND_SCANNER)
            pkg_get_variable(_fizmo_wl_scanner wayland-scanner wayland_scanner)
            if(_fizmo_wl_scanner AND EXISTS "${_fizmo_wl_scanner}")
                set(FIZMO_WAYLAND_SCANNER "${_fizmo_wl_scanner}" CACHE FILEPATH "wayland-scanner used to generate fizmo's Wayland protocol code")
            endif()
            unset(_fizmo_wl_scanner)
        endif()
    endif()

    find_program(FIZMO_WAYLAND_SCANNER NAMES wayland-scanner)
    find_path(FIZMO_WAYLAND_CLIENT_INCLUDE_DIR wayland-client-core.h HINTS ${_fizmo_wl_hint_dirs})
    find_path(FIZMO_WAYLAND_CURSOR_INCLUDE_DIR wayland-cursor.h HINTS ${_fizmo_wl_hint_dirs})
    find_path(FIZMO_XKBCOMMON_INCLUDE_DIR xkbcommon/xkbcommon-compose.h HINTS ${_fizmo_wl_hint_dirs})
    unset(_fizmo_wl_hint_dirs)

    if(FIZMO_WAYLAND_SCANNER AND FIZMO_WAYLAND_CLIENT_INCLUDE_DIR AND FIZMO_WAYLAND_CURSOR_INCLUDE_DIR AND FIZMO_XKBCOMMON_INCLUDE_DIR)
        enable_language(C)
        set(FIZMO_HAS_WAYLAND ON)
        set(_fizmo_wl_xml_dir "${CMAKE_CURRENT_SOURCE_DIR}/Source/Windows/Windows Impl/Wayland/protocols")
        set(_fizmo_wl_out_dir "${FIZMO_GENERATED_DIR}/wayland")
        file(MAKE_DIRECTORY "${_fizmo_wl_out_dir}")

        set(_fizmo_wl_protocols
            wayland
            xdg-shell
            xdg-decoration-unstable-v1
            xdg-output-unstable-v1
            xdg-activation-v1
            xdg-toplevel-icon-v1
            viewporter
            fractional-scale-v1
            cursor-shape-v1
            tablet-v2
            relative-pointer-unstable-v1
            pointer-constraints-unstable-v1
            text-input-unstable-v3)

        set(_fizmo_wl_headers "")

        foreach(_fizmo_wl_name IN LISTS _fizmo_wl_protocols)
            set(_fizmo_wl_xml "${_fizmo_wl_xml_dir}/${_fizmo_wl_name}.xml")
            if(_fizmo_wl_name STREQUAL "wayland")
                set(_fizmo_wl_header "${_fizmo_wl_out_dir}/fizmo-wayland-client-protocol.h")
            else()
                set(_fizmo_wl_header "${_fizmo_wl_out_dir}/${_fizmo_wl_name}-client-protocol.h")
            endif()
            set(_fizmo_wl_code "${_fizmo_wl_out_dir}/${_fizmo_wl_name}-protocol.c")

            add_custom_command(
                OUTPUT "${_fizmo_wl_header}"
                COMMAND "${FIZMO_WAYLAND_SCANNER}" client-header "${_fizmo_wl_xml}" "${_fizmo_wl_header}"
                DEPENDS "${_fizmo_wl_xml}"
                COMMENT "Generating ${_fizmo_wl_name} Wayland client header"
                VERBATIM)

            add_custom_command(
                OUTPUT "${_fizmo_wl_code}"
                COMMAND "${FIZMO_WAYLAND_SCANNER}" private-code "${_fizmo_wl_xml}" "${_fizmo_wl_code}"
                DEPENDS "${_fizmo_wl_xml}"
                COMMENT "Generating ${_fizmo_wl_name} Wayland protocol code"
                VERBATIM)

            list(APPEND _fizmo_wl_headers "${_fizmo_wl_header}")
            list(APPEND FIZMO_WAYLAND_SOURCES "${_fizmo_wl_code}")
        endforeach()

        add_custom_target(fizmo_wayland_protocols DEPENDS ${_fizmo_wl_headers} ${FIZMO_WAYLAND_SOURCES})

        set_source_files_properties(${FIZMO_WAYLAND_SOURCES} PROPERTIES
            GENERATED ON
            LANGUAGE C
            SKIP_PRECOMPILE_HEADERS ON
            SKIP_UNITY_BUILD_INCLUSION ON)
        set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/Source/Windows/Windows Impl/window_wayland_impl.cpp" PROPERTIES
            SKIP_UNITY_BUILD_INCLUSION ON)

        set(FIZMO_WAYLAND_INCLUDE_DIRS
            "${_fizmo_wl_out_dir}"
            "${FIZMO_WAYLAND_CLIENT_INCLUDE_DIR}"
            "${FIZMO_WAYLAND_CURSOR_INCLUDE_DIR}"
            "${FIZMO_XKBCOMMON_INCLUDE_DIR}")
        list(REMOVE_DUPLICATES FIZMO_WAYLAND_INCLUDE_DIRS)

        unset(_fizmo_wl_xml_dir)
        unset(_fizmo_wl_out_dir)
        unset(_fizmo_wl_protocols)
        unset(_fizmo_wl_headers)
        unset(_fizmo_wl_name)
        unset(_fizmo_wl_xml)
        unset(_fizmo_wl_header)
        unset(_fizmo_wl_code)
        message(STATUS "fizmo: native Wayland backend enabled (X11 stays available as the fallback)")
    else()
        message(WARNING
            "fizmo: the native Wayland backend is turned off because its build files were not found, so windows will use X11 (Xwayland in a Wayland session).\n"
            "  Fedora:        sudo dnf install wayland-devel libxkbcommon-devel\n"
            "  Debian/Ubuntu: sudo apt install libwayland-dev libxkbcommon-dev\n"
            "  Arch:          sudo pacman -S wayland libxkbcommon\n"
            "Set -DFIZMO_WAYLAND=OFF to silence this.")
    endif()
endif()

if(FIZMO_HAS_WAYLAND)
    set(_fizmo_wl_config_body "#ifndef FIZMO_WAYLAND_CONFIG_HPP\n#define FIZMO_WAYLAND_CONFIG_HPP\n\n#ifndef FIZMO_HAS_WAYLAND\n    #define FIZMO_HAS_WAYLAND 1\n#endif\n\n#endif // FIZMO_WAYLAND_CONFIG_HPP\n")
else()
    set(_fizmo_wl_config_body "#ifndef FIZMO_WAYLAND_CONFIG_HPP\n#define FIZMO_WAYLAND_CONFIG_HPP\n\n#endif // FIZMO_WAYLAND_CONFIG_HPP\n")
endif()

if(EXISTS "${FIZMO_WAYLAND_CONFIG_HEADER}")
    file(READ "${FIZMO_WAYLAND_CONFIG_HEADER}" _fizmo_wl_config_old)
else()
    set(_fizmo_wl_config_old "")
endif()

if(NOT _fizmo_wl_config_old STREQUAL _fizmo_wl_config_body)
    file(WRITE "${FIZMO_WAYLAND_CONFIG_HEADER}" "${_fizmo_wl_config_body}")
endif()

unset(_fizmo_wl_config_body)
unset(_fizmo_wl_config_old)

function(fizmo_attach_wayland target)
    if(NOT FIZMO_HAS_WAYLAND)
        return()
    endif()
    target_sources(${target} PRIVATE ${FIZMO_WAYLAND_SOURCES})
    target_include_directories(${target} SYSTEM PRIVATE ${FIZMO_WAYLAND_INCLUDE_DIRS})
    add_dependencies(${target} fizmo_wayland_protocols)
endfunction()
