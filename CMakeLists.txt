cmake_minimum_required(VERSION 3.20)
project(sla_buddy CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

include(FetchContent)
set(FETCHCONTENT_QUIET OFF)

# ---------------------------------------------------------------- dependencies
FetchContent_Declare(glfw
  GIT_REPOSITORY https://github.com/glfw/glfw.git
  GIT_TAG        3.4
  GIT_SHALLOW    TRUE)
set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS    OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_DOCS     OFF CACHE BOOL "" FORCE)
set(GLFW_INSTALL        OFF CACHE BOOL "" FORCE)

FetchContent_Declare(imgui
  GIT_REPOSITORY https://github.com/ocornut/imgui.git
  GIT_TAG        docking
  GIT_SHALLOW    TRUE)

# imnodes ships a CMakeLists.txt that expects a vcpkg-installed imgui, and a
# vcpkg submodule we do not need. Point SOURCE_SUBDIR at a directory without a
# CMakeLists so the sources are only downloaded, then compile them ourselves.
FetchContent_Declare(imnodes
  GIT_REPOSITORY https://github.com/Nelarius/imnodes.git
  GIT_TAG        master
  GIT_SHALLOW    TRUE
  GIT_SUBMODULES ""
  SOURCE_SUBDIR  sources-only-no-cmake)

FetchContent_Declare(json
  URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.hpp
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
  src/core/loopback.cpp
  src/model/model.cpp
  src/model/nodespec.cpp
  src/services/email_service.cpp
  src/services/slack_service.cpp
  src/services/slack_oauth.cpp
  src/services/sql_service.cpp
  src/services/ai_service.cpp
  src/engine/engine.cpp
  src/engine/executor.cpp
  src/ui/theme.cpp
  src/ui/app.cpp
  src/ui/view_projects.cpp
  src/ui/view_designer.cpp
  src/ui/view_connections.cpp
  src/ui/view_monitor.cpp)

target_include_directories(sla-buddy PRIVATE src ${json_SOURCE_DIR})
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
  # Ship as a GUI app in Release, keep the console in Debug for logs.
  if(CMAKE_BUILD_TYPE STREQUAL "Release")
    if(MSVC)
      set_target_properties(sla-buddy PROPERTIES WIN32_EXECUTABLE TRUE)
    else()
      target_link_options(sla-buddy PRIVATE -mwindows)
    endif()
  endif()
elseif(APPLE)
  target_link_libraries(sla-buddy PRIVATE "-framework CoreFoundation")
endif()

if(MSVC)
  target_compile_options(sla-buddy PRIVATE /W3 /utf-8 /permissive-)
else()
  target_compile_options(sla-buddy PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()
