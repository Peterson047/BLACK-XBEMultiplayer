# Black (original Xbox), statically recompiled

cmake_minimum_required(VERSION 3.25)
if(WIN32)
    project(black LANGUAGES C CXX RC)
else()
    project(black LANGUAGES C CXX)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# The host: SDL3 + Vulkan on Linux and on Windows (src/common/main_sdl.cpp, multiplayer included).
# BLACK_WIN32_HOST=ON brings back the original Windows host (Win32 + D3D12 + XAudio2), no multiplayer start-up.
option(BLACK_WIN32_HOST "Windows: the original Win32/D3D12/XAudio2 host instead of SDL3 + Vulkan" OFF)
if(BLACK_WIN32_HOST AND NOT WIN32)
    message(FATAL_ERROR "BLACK_WIN32_HOST is a Windows host")
endif()
if(BLACK_WIN32_HOST)
    set(XBE_SDL_HOST OFF)
else()
    set(XBE_SDL_HOST ON)
endif()

# the SDK: sdk/ here, a checkout beside this repository, else downloaded
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/sdk/cmake/XbeRecomp.cmake)
    set(SDK ${CMAKE_CURRENT_SOURCE_DIR}/sdk)
elseif(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/../XboxXBE-Recomp/cmake/XbeRecomp.cmake)
    set(SDK ${CMAKE_CURRENT_SOURCE_DIR}/../XboxXBE-Recomp)
else()
    include(FetchContent)
    FetchContent_Declare(xbe_sdk GIT_REPOSITORY https://github.com/TGP482/XboxXBE-Recomp.git GIT_TAG main)
    FetchContent_MakeAvailable(xbe_sdk)
    set(SDK ${xbe_sdk_SOURCE_DIR})
endif()
include(${SDK}/cmake/XbeRecomp.cmake)
# src/sound, src/d3d, src/audio and src/common/game_files.cpp replace the SDK ones
list(FILTER XBE_RUNTIME_SOURCES EXCLUDE REGEX "/(xdk/dsound|xdk/d3d8|gpu/d3d12|gpu/render_thread|audio/xaudio2|app/game_files)\\.cpp$")
if(XBE_SDL_HOST)
    # main_sdl.cpp is the host
    list(FILTER XBE_RUNTIME_SOURCES EXCLUDE REGEX "/app/main\\.cpp$")
endif()

file(GLOB XBE_HOST_SOURCES CONFIGURE_DEPENDS src/*/*.cpp)
list(FILTER XBE_HOST_SOURCES EXCLUDE REGEX "/src/game/")
# The experimental browser target is built independently with web/build.sh.
list(FILTER XBE_HOST_SOURCES EXCLUDE REGEX "/src/web/")
if(XBE_SDL_HOST)
    list(FILTER XBE_HOST_SOURCES EXCLUDE REGEX "/src/audio/xaudio2\\.cpp$")
    list(FILTER XBE_HOST_SOURCES EXCLUDE REGEX "/src/d3d/d3d12\\.cpp$")
else()
    list(FILTER XBE_HOST_SOURCES EXCLUDE REGEX "/src/audio/sdl3\\.cpp$")
    list(FILTER XBE_HOST_SOURCES EXCLUDE REGEX "/src/common/main_sdl\\.cpp$")
    list(FILTER XBE_HOST_SOURCES EXCLUDE REGEX "/src/d3d/vulkan\\.cpp$")
    # the dedicated server's null renderer lives on the SDL host only
    list(FILTER XBE_HOST_SOURCES EXCLUDE REGEX "/src/d3d/null_backend\\.cpp$")
endif()
if(WIN32)
    # Windows embeds europe.patch as a resource (version.rc)
    list(FILTER XBE_HOST_SOURCES EXCLUDE REGEX "/src/common/europe_patch\\.cpp$")
endif()

# partitions as config/game.toml sets them
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS config/game.toml)
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/config/game.toml)
    file(STRINGS config/game.toml GAME_PARTITIONS REGEX "^partitions *=")
    string(REGEX MATCH "[0-9]+" GAME_PARTITIONS "${GAME_PARTITIONS}")
endif()
if(NOT GAME_PARTITIONS)
    set(GAME_PARTITIONS 8)
endif()

add_xbe_image(Black default.xbe game.toml ${GAME_PARTITIONS} game)
# the game's own module folders, so its sources include each other by file name
foreach(dir engine mp mp/audio mp/modes mp/impact mp/match mp/map mp/player mp/combat mp/world mp/ui mp/native mp/diagnostics legacy/campaign)
    target_include_directories(Black PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/game/${dir})
endforeach()
# test-only environment switches (src/common/dev_hooks.h); tools/package_mp_test.sh builds with them off
option(BLACK_DEV_HOOKS "Honour BLACK_*_TEST_* and other gameplay-altering test switches" ON)
target_compile_definitions(Black PRIVATE BLACK_DEV_HOOKS=$<BOOL:${BLACK_DEV_HOOKS}>)
option(BLACK_TDM_TLS "Enable experimental native TDM TLS sessions" OFF)
if(BLACK_TDM_TLS)
    if(WIN32 AND NOT MSVC AND NOT MINGW)
        # FindOpenSSL.cmake only searches OpenSSL-Win64's lib/VC/<arch>/MD layout
        # when CMake's MSVC variable is true. Clang's GNU-style driver (clang++,
        # not clang-cl) targeting the MSVC ABI leaves MSVC false, so the module
        # falls into its generic search (plain lib/) and never finds the slproweb
        # Win64 package. Seed the variables that generic branch actually reads.
        if(NOT OPENSSL_ROOT_DIR AND EXISTS "C:/Program Files/OpenSSL-Win64/include/openssl/ssl.h")
            set(OPENSSL_ROOT_DIR "C:/Program Files/OpenSSL-Win64")
        endif()
        if(NOT LIB_EAY AND EXISTS "${OPENSSL_ROOT_DIR}/lib/VC/x64/MD/libcrypto.lib")
            set(LIB_EAY "${OPENSSL_ROOT_DIR}/lib/VC/x64/MD/libcrypto.lib" CACHE FILEPATH "")
        endif()
        if(NOT SSL_EAY AND EXISTS "${OPENSSL_ROOT_DIR}/lib/VC/x64/MD/libssl.lib")
            set(SSL_EAY "${OPENSSL_ROOT_DIR}/lib/VC/x64/MD/libssl.lib" CACHE FILEPATH "")
        endif()
    endif()
    find_package(OpenSSL REQUIRED)
    target_sources(Black PRIVATE src/net/tdm/tls_transport.cpp src/net/tdm/tls_client.cpp)
    target_link_libraries(Black PRIVATE OpenSSL::SSL OpenSSL::Crypto)
    target_compile_definitions(Black PRIVATE BLACK_TDM_TLS=1)
endif()

# LAN discovery (UDP 1508), POSIX sockets or Winsock
target_sources(Black PRIVATE src/net/tdm/discovery.cpp)

# build_info.h for the version resource, rewritten only when the commit changes
find_package(Git QUIET)
set(BUILD_INFO ${CMAKE_CURRENT_BINARY_DIR}/build_info.h)
add_custom_target(build_info
    COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_CURRENT_SOURCE_DIR} -DOUT=${BUILD_INFO} -DGIT=${GIT_EXECUTABLE}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tools/build_info.cmake
    BYPRODUCTS ${BUILD_INFO}
    VERBATIM)
if(WIN32)
    # version.rc also embeds src/common/europe.patch
    set_source_files_properties(src/common/version.rc PROPERTIES
        INCLUDE_DIRECTORIES "${CMAKE_CURRENT_BINARY_DIR};${CMAKE_CURRENT_SOURCE_DIR}/src/common"
        OBJECT_DEPENDS "${BUILD_INFO};${CMAKE_CURRENT_SOURCE_DIR}/src/common/europe.patch")
    target_sources(Black PRIVATE src/common/version.rc)
else()
    set_source_files_properties(src/common/europe_patch.cpp PROPERTIES
        INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/src/common"
        OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/common/europe.patch")
endif()
add_dependencies(Black build_info)
set_target_properties(Black PROPERTIES OUTPUT_NAME BLACK)
