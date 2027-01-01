cmake_minimum_required(VERSION 3.22)
project(NativeScaler VERSION 0.1.0 LANGUAGES C CXX)

if(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
    # For one user, needs no root. packaging/arch installs to /usr
    set(CMAKE_INSTALL_PREFIX "$ENV{HOME}/.local" CACHE PATH "" FORCE)
endif()
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "" FORCE)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_C_VISIBILITY_PRESET hidden)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(NATIVESCALER_TESTS "Build the SDL2/Vulkan test application" ON)
set(NATIVESCALER_NGX_SDK "" CACHE FILEPATH "NVIDIA's static libnvsdk_ngx.a for the test applications testapp_sdk_*, not to be distributed")
set(NATIVESCALER_SDL3_STATIC "" CACHE FILEPATH "A static libSDL3.a for the test application testapp_sdl3_static")
set(NATIVESCALER_FFX_PROVIDER "" CACHE FILEPATH "fsr4-vk's amd_fidelityfx_upscaler_vk.so, to install next to the layer")

# Many distributions have older ones than the layer needs, which knows the structs of recent extensions
set(VULKAN_HEADERS_NEEDED 335)
find_path(VULKAN_HEADERS_DIR vulkan/vk_layer.h)
set(headers_version 0)
if(VULKAN_HEADERS_DIR)
    file(STRINGS "${VULKAN_HEADERS_DIR}/vulkan/vulkan_core.h" headers_version REGEX "^#define VK_HEADER_VERSION [0-9]+")
    string(REGEX REPLACE "[^0-9]" "" headers_version "${headers_version}")
endif()
if(headers_version LESS VULKAN_HEADERS_NEEDED)
    set(headers 1.4.370)
    message(STATUS "The Vulkan headers are missing or older than 1.4.${VULKAN_HEADERS_NEEDED}, using ${headers} from Khronos")
    set(headers_dir "${CMAKE_CURRENT_BINARY_DIR}/Vulkan-Headers-${headers}")
    if(NOT EXISTS "${headers_dir}/include/vulkan/vk_layer.h")
        set(archive "${CMAKE_CURRENT_BINARY_DIR}/vulkan-headers.tar.gz")
        file(DOWNLOAD "https://github.com/KhronosGroup/Vulkan-Headers/archive/refs/tags/v${headers}.tar.gz" "${archive}"
            EXPECTED_HASH SHA256=7d26bdd22ada1173c8c537d6bea68e31a2bad9a019419d4572f24a1614d98e87 STATUS status)
        list(GET status 0 failed)
        if(failed)
            message(FATAL_ERROR "Can't download the Vulkan headers: ${status}\n"
                "Without a connection, set VULKAN_HEADERS_DIR to the include folder of newer ones")
        endif()
        file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${CMAKE_CURRENT_BINARY_DIR}")
    endif()
    set(VULKAN_HEADERS_DIR "${headers_dir}/include" CACHE PATH "" FORCE)
endif()
find_package(Freetype REQUIRED)
# Headers only: the layer uses whatever SDL2 the game has already loaded.
find_path(SDL2_HEADERS_DIR SDL2/SDL_events.h REQUIRED)
find_program(GLSLC glslc REQUIRED)

# --- UI fragment shader, one variant per swapchain colour space ---
set(SHADER_DIR "${CMAKE_CURRENT_BINARY_DIR}/shaders")
file(MAKE_DIRECTORY "${SHADER_DIR}")
set(SHADER_HEADERS)
foreach(variant srgb_format hdr10 scrgb)
    string(TOUPPER "${variant}" define)
    set(out "${SHADER_DIR}/ui_${variant}.inc")
    add_custom_command(OUTPUT "${out}"
        COMMAND "${GLSLC}" -O -mfmt=num -DOUTPUT_${define} -o "${out}" "${CMAKE_CURRENT_SOURCE_DIR}/src/menu/ui.frag"
        DEPENDS src/menu/ui.frag VERBATIM)
    list(APPEND SHADER_HEADERS "${out}")
endforeach()

# --- Copies what frame generation needs of the game's images ---
set(out "${SHADER_DIR}/fg_capture.inc")
add_custom_command(OUTPUT "${out}"
    COMMAND "${GLSLC}" -O -mfmt=num -o "${out}" "${CMAKE_CURRENT_SOURCE_DIR}/src/framegen/capture.comp"
    DEPENDS src/framegen/capture.comp VERBATIM)
list(APPEND SHADER_HEADERS "${out}")

# --- OptiScaler's shaders, SPIR-V as numbers to include ---
file(GLOB OPTISCALER_SHADERS CONFIGURE_DEPENDS third_party/optiscaler_shaders/*.spv)
foreach(spv ${OPTISCALER_SHADERS})
    get_filename_component(name "${spv}" NAME_WE)
    file(READ "${spv}" hex HEX)
    string(REGEX REPLACE "(..)(..)(..)(..)" "0x\\4\\3\\2\\1," words "${hex}")
    file(GENERATE OUTPUT "${SHADER_DIR}/${name}.inc" CONTENT "${words}\n")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${spv}")
endforeach()

add_library(nativescaler SHARED
    src/core/config.cpp
    src/core/config_overlay.cpp
    src/core/custom_providers.cpp
    src/core/log.cpp
    src/core/plugins.cpp
    src/layer/device_features.cpp
    src/layer/frame_limit.cpp
    src/layer/layer.cpp
    src/layer/low_latency.cpp
    src/layer/present_mode.cpp
    src/layer/sampler_overrides.cpp
    src/layer/spoofing.cpp
    src/layer/vulkan_requirements.cpp
    src/framegen/clock.cpp
    src/framegen/dlssg_generator.cpp
    src/framegen/framegen.cpp
    src/framegen/fsr_generator.cpp
    src/framegen/generator.cpp
    src/framegen/inputs.cpp
    src/framegen/present_timing.cpp
    src/framegen/resources.cpp
    src/framegen/swapchain.cpp
    src/hooks/dl_hooks.cpp
    src/hooks/got_hook.cpp
    src/inputs/ffx_hooks.cpp
    src/inputs/ffx_input.cpp
    src/inputs/ngx.cpp
    src/upscalers/built_in_fsr.cpp
    src/upscalers/ffx_provider.cpp
    src/upscalers/gpu_time.cpp
    src/upscalers/post_process.cpp
    src/upscalers/upscaler.cpp
    src/menu/fps_overlay.cpp
    src/menu/menu.cpp
    src/menu/menu_blur.cpp
    src/menu/menu_framegen.cpp
    src/menu/menu_latency.cpp
    src/menu/menu_post.cpp
    src/menu/menu_textures.cpp
    src/menu/menu_theme.cpp
    src/menu/menu_widgets.cpp
    src/menu/notifications.cpp
    src/menu/overlay.cpp
    src/menu/input/input.cpp
    src/menu/input/keys.cpp
    src/menu/input/sdl2_hooks.cpp
    src/menu/input/sdl3_hooks.cpp
    src/menu/input/sdl_input.cpp
    third_party/imgui/imgui.cpp
    third_party/imgui/imgui_draw.cpp
    third_party/imgui/imgui_modern_theme.cpp
    third_party/imgui/imgui_tables.cpp
    third_party/imgui/imgui_widgets.cpp
    third_party/imgui/misc/freetype/imgui_freetype.cpp
    third_party/imgui/backends/imgui_impl_vulkan.cpp
    ${SHADER_HEADERS})
target_include_directories(nativescaler PRIVATE src plugin_sdk "${SHADER_DIR}")
target_include_directories(nativescaler SYSTEM PRIVATE
    third_party third_party/imgui third_party/fidelityfx-api "${VULKAN_HEADERS_DIR}" "${SDL2_HEADERS_DIR}")
target_compile_definitions(nativescaler PRIVATE
    VK_NO_PROTOTYPES
    IMGUI_IMPL_VULKAN_NO_PROTOTYPES
    IMGUI_USER_CONFIG="menu/imgui_config.hpp"
    NATIVESCALER_VERSION="${PROJECT_VERSION}")
target_compile_options(nativescaler PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
# GCC cannot see through the non-fatal IM_ASSERT of imgui_config.hpp.
set_source_files_properties(third_party/imgui/imgui.cpp third_party/imgui/imgui_widgets.cpp PROPERTIES COMPILE_OPTIONS -Wno-array-bounds)
target_link_options(nativescaler PRIVATE
    -static-libstdc++ -static-libgcc
    -Wl,-Bsymbolic -Wl,--no-undefined
    # The loader dlcloses layers with the last instance, but patched GOT slots keep pointing here.
    -Wl,-z,nodelete
    "-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/src/layer/exports.map")
set_target_properties(nativescaler PROPERTIES LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/layer/exports.map")
target_link_libraries(nativescaler PRIVATE Freetype::Freetype ${CMAKE_DL_LIBS})

# --- Layer manifests: one for the build tree (tests), one for the install ---
include(GNUInstallDirs)
set(LAYER_LIBRARY_PATH "${CMAKE_CURRENT_BINARY_DIR}/libnativescaler.so")
configure_file(src/layer/VkLayer_NATIVESCALER.json.in "${CMAKE_CURRENT_BINARY_DIR}/layer/VkLayer_NATIVESCALER.json" @ONLY)
set(LAYER_LIBRARY_PATH "${CMAKE_INSTALL_PREFIX}/lib/nativescaler/libnativescaler.so")
configure_file(src/layer/VkLayer_NATIVESCALER.json.in "${CMAKE_CURRENT_BINARY_DIR}/install/VkLayer_NATIVESCALER.json" @ONLY)
install(TARGETS nativescaler LIBRARY DESTINATION lib/nativescaler)
if(NATIVESCALER_FFX_PROVIDER)
    # Loaded at run time, never linked. The name is the one ffx_provider.cpp looks for.
    install(PROGRAMS "${NATIVESCALER_FFX_PROVIDER}" DESTINATION lib/nativescaler RENAME amd_fidelityfx_upscaler_vk.so)
endif()
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/install/VkLayer_NATIVESCALER.json"
    DESTINATION share/vulkan/implicit_layer.d)

# --- FSR 3.1, its frame generation and FSR 2, AMD's source with its own names and options. Linked into the layer ---
set(FSR_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/fidelityfx-fsr3")
add_library(built_in_fsr STATIC
    src/upscalers/built_in_fsr_upscalers.cpp
    "${FSR_DIR}/api/internal/ffx_api.cpp"
    "${FSR_DIR}/api/internal/ffx_assert.cpp"
    "${FSR_DIR}/api/internal/ffx_message.cpp"
    "${FSR_DIR}/api/internal/ffx_object_management.cpp"
    "${FSR_DIR}/api/internal/ffx_query_fallback.cpp"
    "${FSR_DIR}/backend/vk/ffx_backends_vk.cpp"
    "${FSR_DIR}/backend/vk/ffx_vk.cpp"
    "${FSR_DIR}/framegeneration/fsr3/internal/ffx_frameinterpolation.cpp"
    "${FSR_DIR}/framegeneration/fsr3/internal/ffx_frameinterpolation_shaderblobs.cpp"
    "${FSR_DIR}/framegeneration/fsr3/internal/ffx_opticalflow.cpp"
    "${FSR_DIR}/framegeneration/fsr3/internal/ffx_opticalflow_shaderblobs.cpp"
    "${FSR_DIR}/framegeneration/fsr3/internal/ffx_provider_fsr3framegeneration.cpp"
    "${FSR_DIR}/upscalers/fsr3/internal/ffx_fsr2.cpp"
    "${FSR_DIR}/upscalers/fsr3/internal/ffx_fsr2_shaderblobs.cpp"
    "${FSR_DIR}/upscalers/fsr3/internal/ffx_fsr3upscaler.cpp"
    "${FSR_DIR}/upscalers/fsr3/internal/ffx_fsr3upscaler_shaderblobs.cpp"
    "${FSR_DIR}/upscalers/fsr3/internal/ffx_provider_fsr2.cpp"
    "${FSR_DIR}/upscalers/fsr3/internal/ffx_provider_fsr3upscale.cpp")
target_include_directories(built_in_fsr SYSTEM PRIVATE
    "${FSR_DIR}" "${FSR_DIR}/upscalers/fsr3/internal/shaders/spirv" "${FSR_DIR}/framegeneration/fsr3/internal/shaders/spirv"
    "${VULKAN_HEADERS_DIR}")
target_compile_definitions(built_in_fsr PRIVATE FFX_BACKEND_VK FFX_UPSCALER)
target_compile_options(built_in_fsr PRIVATE
    "SHELL:-include \"${CMAKE_CURRENT_SOURCE_DIR}/src/upscalers/built_in_fsr_names.hpp\""
    "SHELL:-include \"${FSR_DIR}/linux_compat.h\"" -fno-strict-aliasing
    -Wall -Wno-unknown-pragmas -Wno-unused-function -Wno-unused-variable
    -Wno-unused-but-set-variable -Wno-class-memaccess -Wno-deprecated-declarations)
set_target_properties(built_in_fsr PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_link_libraries(nativescaler PRIVATE built_in_fsr)

if(NATIVESCALER_TESTS)
    find_library(SDL2_LIBRARY SDL2 REQUIRED)
    find_library(VULKAN_LIBRARY vulkan REQUIRED)
    add_library(nvsdk_ngx SHARED tests/fake_ngx.cpp)
    target_include_directories(nvsdk_ngx SYSTEM PRIVATE "${VULKAN_HEADERS_DIR}")
    add_library(ngx_stub STATIC tests/ngx_stub.cpp)
    target_include_directories(ngx_stub SYSTEM PRIVATE "${VULKAN_HEADERS_DIR}")
    add_library(ngx_module SHARED tests/ngx_stub.cpp)
    target_include_directories(ngx_module SYSTEM PRIVATE "${VULKAN_HEADERS_DIR}")
    set_target_properties(ngx_module PROPERTIES CXX_VISIBILITY_PRESET default)
    # What is there with NVIDIA's driver, to find with LD_LIBRARY_PATH
    add_library(fake_ngx_core SHARED tests/fake_ngx_core.cpp)
    target_include_directories(fake_ngx_core SYSTEM PRIVATE "${VULKAN_HEADERS_DIR}")
    set_target_properties(fake_ngx_core PROPERTIES OUTPUT_NAME nvidia-ngx SOVERSION 1
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/fake_ngx_core")
    foreach(relro lazy now) # partial and full RELRO: the GOT patch has to handle both
        # linked has the FidelityFX library as DT_NEEDED, static has the NGX SDK linked statically, as in most games: an
        # imitation of it, and NVIDIA's own in sdk
        set(apps testapp_${relro} testapp_linked_${relro} testapp_static_${relro})
        if(NATIVESCALER_NGX_SDK)
            list(APPEND apps testapp_sdk_${relro})
        endif()
        foreach(app ${apps})
            add_executable(${app} tests/testapp.cpp tests/dlss_scene.cpp tests/ffx_consumer.cpp tests/ngx_checks.cpp)
            target_include_directories(${app} SYSTEM PRIVATE
                third_party/fidelityfx-api "${VULKAN_HEADERS_DIR}" "${SDL2_HEADERS_DIR}")
            set(ngx nvsdk_ngx)
            if(app MATCHES static)
                set(ngx ngx_stub)
            elseif(app MATCHES sdk)
                set(ngx "${NATIVESCALER_NGX_SDK}")
            endif()
            target_link_libraries(${app} PRIVATE ${ngx} "${SDL2_LIBRARY}" "${VULKAN_LIBRARY}" ${CMAKE_DL_LIBS})
            target_compile_options(${app} PRIVATE -Wall -Wextra -Wno-missing-field-initializers -fplt)
            target_link_options(${app} PRIVATE -Wl,-z,relro,-z,${relro})
            set_target_properties(${app} PROPERTIES ENABLE_EXPORTS ON)
        endforeach()
        target_compile_definitions(testapp_linked_${relro} PRIVATE FFX_LINKED)
        target_link_libraries(testapp_linked_${relro} PRIVATE fake_ffx)
    endforeach()

    # The same with SDL3, and with a library that is opened instead of linked
    find_path(SDL3_HEADERS_DIR SDL3/SDL.h)
    find_library(SDL3_LIBRARY SDL3)
    set(sdl_apps testapp_dl)
    if(SDL3_HEADERS_DIR AND SDL3_LIBRARY)
        list(APPEND sdl_apps testapp_sdl3_lazy testapp_sdl3_now testapp_sdl3_dl)
        if(NATIVESCALER_SDL3_STATIC) # exports its symbols, as BeamNG.drive does
            list(APPEND sdl_apps testapp_sdl3_static)
        endif()
    endif()
    foreach(app ${sdl_apps})
        add_executable(${app} tests/testapp.cpp tests/dlss_scene.cpp tests/ffx_consumer.cpp tests/ngx_checks.cpp)
        target_include_directories(${app} SYSTEM PRIVATE
            third_party/fidelityfx-api "${VULKAN_HEADERS_DIR}" "${SDL2_HEADERS_DIR}")
        target_link_libraries(${app} PRIVATE nvsdk_ngx "${VULKAN_LIBRARY}" ${CMAKE_DL_LIBS})
        target_compile_options(${app} PRIVATE -Wall -Wextra -Wno-missing-field-initializers -fplt)
        target_link_options(${app} PRIVATE -Wl,-z,relro,-z,$<IF:$<STREQUAL:${app},testapp_sdl3_now>,now,lazy>)
        set_target_properties(${app} PROPERTIES ENABLE_EXPORTS ON)
        if(app MATCHES "sdl3")
            target_include_directories(${app} SYSTEM PRIVATE "${SDL3_HEADERS_DIR}")
            target_compile_definitions(${app} PRIVATE TESTAPP_SDL3)
            target_sources(${app} PRIVATE tests/sdl3_abi.cpp)
        endif()
        if(app MATCHES "_dl$")
            target_compile_definitions(${app} PRIVATE TESTAPP_SDL_DLOPEN)
        elseif(app MATCHES "_static$")
            target_link_libraries(${app} PRIVATE "${NATIVESCALER_SDL3_STATIC}" m)
        else()
            target_link_libraries(${app} PRIVATE "${SDL3_LIBRARY}")
        endif()
    endforeach()

    # What a program with the FidelityFX API may have around it, see tests/ffx_consumer.hpp
    add_library(fake_ffx SHARED tests/fake_ffx.cpp)
    target_include_directories(fake_ffx SYSTEM PRIVATE third_party/fidelityfx-api "${VULKAN_HEADERS_DIR}")
    set_target_properties(fake_ffx PROPERTIES PREFIX "" OUTPUT_NAME amd_fidelityfx_upscaler_vk
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/fake_ffx")
    add_library(ns_private SHARED tests/ffx_private.cpp)
    set_target_properties(ns_private PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/private")
    add_library(ffx_module SHARED tests/ffx_module.cpp)
    target_link_libraries(ffx_module PRIVATE ${CMAKE_DL_LIBS})
    set_target_properties(ffx_module PROPERTIES BUILD_RPATH "\$ORIGIN/private")
    add_dependencies(ffx_module ns_private)
    foreach(plugin SamplePlugin test_plugin) # to copy into a plugins folder
        add_library(${plugin} MODULE $<IF:$<STREQUAL:${plugin},SamplePlugin>,plugin_sdk/sample/SamplePlugin.cpp,tests/test_plugin.cpp>)
        target_link_libraries(${plugin} PRIVATE ${CMAKE_DL_LIBS})
        set_target_properties(${plugin} PROPERTIES PREFIX "" LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/test_plugins")
    endforeach()
    # A frame generator with DLSSG's API. Only its functions are visible, and its calls to them stay in the library
    add_custom_command(OUTPUT "${SHADER_DIR}/fake_dlssg.inc"
        COMMAND "${GLSLC}" -O -mfmt=num -o "${SHADER_DIR}/fake_dlssg.inc" "${CMAKE_CURRENT_SOURCE_DIR}/tests/fake_dlssg.comp"
        DEPENDS tests/fake_dlssg.comp VERBATIM)
    add_library(fake_dlssg SHARED tests/fake_dlssg.cpp "${SHADER_DIR}/fake_dlssg.inc")
    target_include_directories(fake_dlssg PRIVATE "${SHADER_DIR}")
    target_include_directories(fake_dlssg SYSTEM PRIVATE "${VULKAN_HEADERS_DIR}")
    target_compile_definitions(fake_dlssg PRIVATE VK_NO_PROTOTYPES)
    target_compile_options(fake_dlssg PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
    target_link_options(fake_dlssg PRIVATE -Wl,-Bsymbolic)
    set_target_properties(fake_dlssg PROPERTIES OUTPUT_NAME nvidia-ngx-dlssg
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/test_opti/custom/Fake/dlssg")
    add_library(ns_probe_layer SHARED tests/probe_layer.cpp src/layer/vulkan_requirements.cpp)
    target_include_directories(ns_probe_layer PRIVATE src)
    target_include_directories(ns_probe_layer SYSTEM PRIVATE "${VULKAN_HEADERS_DIR}")
    set_target_properties(ns_probe_layer PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/test_layers")
    configure_file(tests/VkLayer_probe.json.in "${CMAKE_CURRENT_BINARY_DIR}/test_layers/VkLayer_probe.json" @ONLY)
    add_executable(testconfig tests/config_test.cpp src/core/config.cpp src/core/config_overlay.cpp src/menu/input/keys.cpp src/core/log.cpp)
    target_include_directories(testconfig PRIVATE src)
    target_include_directories(testconfig SYSTEM PRIVATE "${VULKAN_HEADERS_DIR}" "${SDL2_HEADERS_DIR}")
    target_link_libraries(testconfig PRIVATE ${CMAKE_DL_LIBS})
    target_compile_options(testconfig PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
    add_executable(testrequirements tests/requirements_test.cpp src/layer/vulkan_requirements.cpp)
    target_include_directories(testrequirements PRIVATE src)
    target_include_directories(testrequirements SYSTEM PRIVATE "${VULKAN_HEADERS_DIR}")
    target_compile_options(testrequirements PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
    add_executable(testpacer tests/pacer_test.cpp)
    target_include_directories(testpacer PRIVATE src)
    target_compile_options(testpacer PRIVATE -Wall -Wextra)
    add_executable(testlatency tests/latency.cpp)
    target_include_directories(testlatency SYSTEM PRIVATE "${VULKAN_HEADERS_DIR}")
    target_link_libraries(testlatency PRIVATE "${VULKAN_LIBRARY}" ${CMAKE_DL_LIBS})
    target_compile_options(testlatency PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
    add_dependencies(testlatency ns_probe_layer)
    add_executable(testspoofing tests/spoofing.cpp)
    target_include_directories(testspoofing SYSTEM PRIVATE "${VULKAN_HEADERS_DIR}")
    target_link_libraries(testspoofing PRIVATE "${VULKAN_LIBRARY}")
    target_compile_options(testspoofing PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
    add_dependencies(testspoofing ns_probe_layer)
    add_executable(testsamplers tests/samplers.cpp)
    target_include_directories(testsamplers SYSTEM PRIVATE "${VULKAN_HEADERS_DIR}")
    target_link_libraries(testsamplers PRIVATE "${VULKAN_LIBRARY}" ${CMAKE_DL_LIBS})
    target_compile_options(testsamplers PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
    add_dependencies(testsamplers ns_probe_layer)
    add_executable(testcustom tests/custom_requirements.cpp)
    target_include_directories(testcustom SYSTEM PRIVATE "${VULKAN_HEADERS_DIR}")
    target_link_libraries(testcustom PRIVATE "${VULKAN_LIBRARY}" ${CMAKE_DL_LIBS})
    target_compile_options(testcustom PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
    add_dependencies(testcustom ns_probe_layer test_plugin)
    add_dependencies(testapp_lazy ffx_module fake_ffx)
    add_dependencies(testapp_now ffx_module fake_ffx)
endif()
