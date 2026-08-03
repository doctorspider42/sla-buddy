cmake_minimum_required(VERSION 3.20)
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" SLA_BUDDY_BASE_VERSION LIMIT_COUNT 1)
string(STRIP "${SLA_BUDDY_BASE_VERSION}" SLA_BUDDY_BASE_VERSION)
project(sla_buddy VERSION ${SLA_BUDDY_BASE_VERSION} LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(MSVC)
  # Release archives should not require a separately installed VC++ runtime.
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()
set(SLA_BUDDY_VERSION "${SLA_BUDDY_BASE_VERSION}-dev" CACHE STRING
    "Version displayed by the application and used by update checks")
if(NOT SLA_BUDDY_VERSION MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+(-[0-9A-Za-z.-]+)?$")
  message(FATAL_ERROR
    "SLA_BUDDY_VERSION must be a semantic version such as 0.1.0 or 0.1.0-dev")
endif()

file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/generated")
configure_file(
  "${CMAKE_CURRENT_SOURCE_DIR}/src/build_version.h.in"
  "${CMAKE_CURRENT_BINARY_DIR}/generated/build_version.h"
  @ONLY)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

include(FetchContent)
set(FETCHCONTENT_QUIET OFF)

# ---------------------------------------------------------------- dependencies
FetchContent_Declare(glfw
  GIT_REPOSITORY https://github.com/glfw/glfw.git
  # GLFW 3.4. Full commits keep release builds reproducible.
  GIT_TAG        7b6aead9fb88b3623e3b3725ebb42670cbe4c579)
set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS    OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_DOCS     OFF CACHE BOOL "" FORCE)
set(GLFW_INSTALL        OFF CACHE BOOL "" FORCE)

FetchContent_Declare(imgui
  GIT_REPOSITORY https://github.com/ocornut/imgui.git
  # Tested docking-branch revision.
  GIT_TAG        81cfcb8c1fed1e4dac8bcdc059ce811c17b6194c)

# imnodes ships a CMakeLists.txt that expects a vcpkg-installed imgui, and a
# vcpkg submodule we do not need. Point SOURCE_SUBDIR at a directory without a
# CMakeLists so the sources are only downloaded, then compile them ourselves.
FetchContent_Declare(imnodes
  GIT_REPOSITORY https://github.com/Nelarius/imnodes.git
  GIT_TAG        eb36902c892548ef94f88f51ad7e7c9c7058a71c
  GIT_SUBMODULES ""
  SOURCE_SUBDIR  sources-only-no-cmake)

FetchContent_Declare(json
  URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.hpp
  URL_HASH SHA256=9bea4c8066ef4a1c206b2be5a36302f8926f7fdc6087af5d20b417d0cf103ea6
  DOWNLOAD_NO_EXTRACT TRUE)

FetchContent_MakeAvailable(glfw imgui imnodes json)

# ---------------------------------------------------------------------- imgui
add_library(imgui STATIC
  ${imgui_SOURCE_DIR}/imgui.cpp
  ${imgui_SOURCE_DIR}/imgui_draw.cpp
  ${imgui_SOURCE_DIR}/imgui_tables.cpp
  ${imgui_SOURCE_DIR}/imgui_widgets.cpp
  ${imgui_SOURCE_DIR}/imgui_demo.cpp
  ${imgui_SOURCE_DIR}/misc/cpp/imgui_stdlib.cpp
  ${imgui_SOURCE_DIR}/backends/imgui_impl_glfw.cpp
  ${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp
  ${imnodes_SOURCE_DIR}/imnodes.cpp)
target_include_directories(imgui PUBLIC
  ${imgui_SOURCE_DIR}
  ${imgui_SOURCE_DIR}/backends
  ${imgui_SOURCE_DIR}/misc/cpp
  ${imnodes_SOURCE_DIR})
target_link_libraries(imgui PUBLIC glfw)
# imnodes defines IMGUI_DEFINE_MATH_OPERATORS itself; defining it on the command
# line as well only produces a redefinition warning.

# ------------------------------------------------------------------ sla-buddy
add_executable(sla-buddy
  src/main.cpp
  src/core/log.cpp
  src/core/paths.cpp
  src/core/strutil.cpp
  src/core/process.cpp
  src/core/http.cpp
  src/core/jsonvars.cpp
  src/core/loopback.cpp
  src/core/schedule.cpp
  src/core/sha256.cpp
  src/core/version.cpp
  src/model/model.cpp
  src/model/nodespec.cpp
  src/services/email_service.cpp
  src/services/slack_service.cpp
  src/services/slack_oauth.cpp
  src/services/sql_service.cpp
  src/services/ai_service.cpp
  src/services/update_service.cpp
  src/engine/engine.cpp
  src/engine/executor.cpp
  src/ui/theme.cpp
  src/ui/app.cpp
  src/ui/view_projects.cpp
  src/ui/view_designer.cpp
  src/ui/view_connections.cpp
  src/ui/view_monitor.cpp)

target_include_directories(sla-buddy PRIVATE
  src
  ${json_SOURCE_DIR}
  ${CMAKE_CURRENT_BINARY_DIR}/generated)
target_link_libraries(sla-buddy PRIVATE imgui)

# Identity of the Slack app behind "Sign in to Slack". Without it the button is
# replaced by an explanation and a bot token can still be pasted by hand, so a
# plain `cmake -S . -B build` keeps working.
#   cmake -S . -B build -DSLACK_CLIENT_ID=123.456 -DSLACK_CLIENT_SECRET=abc
set(SLACK_CLIENT_ID "" CACHE STRING "Client id of the Slack app used for the sign-in button")
set(SLACK_CLIENT_SECRET "" CACHE STRING "Client secret of that Slack app")
if(SLACK_CLIENT_ID AND SLACK_CLIENT_SECRET)
  target_compile_definitions(sla-buddy PRIVATE
    SLACK_CLIENT_ID="${SLACK_CLIENT_ID}"
    SLACK_CLIENT_SECRET="${SLACK_CLIENT_SECRET}")
endif()

find_package(OpenGL REQUIRED)
target_link_libraries(sla-buddy PRIVATE OpenGL::GL)

find_package(Threads REQUIRED)
target_link_libraries(sla-buddy PRIVATE Threads::Threads)

if(WIN32)
  target_compile_definitions(sla-buddy PRIVATE NOMINMAX)
  configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/src/sla-buddy.rc.in
    ${CMAKE_CURRENT_BINARY_DIR}/sla-buddy.rc
    @ONLY)
  target_sources(sla-buddy PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/sla-buddy.rc)
  target_link_libraries(sla-buddy PRIVATE ws2_32 shell32 ole32)
  if(MINGW)
    # Static runtime: the executable then runs on a machine without the MinGW
    # DLLs, and cannot pick up a mismatched libstdc++ from PATH.
    target_link_options(sla-buddy PRIVATE -static-libgcc -static-libstdc++ -static)
  endif()
  # Ship as a GUI app in Release, keep the console in Debug for logs. The
  # generator expression also works with Visual Studio's multi-config builds.
  if(MSVC)
    set_target_properties(sla-buddy PROPERTIES WIN32_EXECUTABLE "$<CONFIG:Release>")
  else()
    target_link_options(sla-buddy PRIVATE "$<$<CONFIG:Release>:-mwindows>")
  endif()
elseif(APPLE)
  target_link_libraries(sla-buddy PRIVATE "-framework CoreFoundation")
endif()

if(MSVC)
  target_compile_options(sla-buddy PRIVATE /W3 /utf-8 /permissive-)
else()
  target_compile_options(sla-buddy PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()

install(TARGETS sla-buddy RUNTIME DESTINATION . BUNDLE DESTINATION .)
install(FILES LICENSE THIRD_PARTY_NOTICES.md README.md CHANGELOG.md DESTINATION .)
install(FILES assets/sla-buddy-icon.png DESTINATION assets)
install(DIRECTORY docs/screenshots DESTINATION docs)

include(CTest)
if(BUILD_TESTING)
  add_executable(sla-buddy-core-tests
    tests/core_tests.cpp
    src/core/jsonvars.cpp
    src/core/schedule.cpp
    src/core/sha256.cpp
    src/core/strutil.cpp
    src/core/version.cpp)
  target_include_directories(sla-buddy-core-tests PRIVATE
    src
    ${json_SOURCE_DIR}
    ${CMAKE_CURRENT_BINARY_DIR}/generated)
  add_test(NAME sla-buddy-core-tests COMMAND sla-buddy-core-tests)
endif()
