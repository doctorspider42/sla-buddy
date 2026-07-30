// SLA Buddy - entry point. Window and ImGui bootstrap live here, everything
// else hangs off sb::App.
#include <cstdio>
#include <string>

#include <imgui.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_opengl3.h>
#include <imnodes.h>

#include <GLFW/glfw3.h>

#if defined(_WIN32)
#include <windows.h>
#endif

#include "core/log.h"
#include "core/paths.h"
#include "ui/app.h"
#include "ui/theme.h"

namespace {

void glfwErrorCallback(int code, const char* description) {
    SB_LOG_ERROR("glfw", std::string(description) + " (code " + std::to_string(code) + ")");
}

} // namespace

int runApplication() {
    glfwSetErrorCallback(glfwErrorCallback);
    if (!glfwInit()) {
        fprintf(stderr, "SLA Buddy: failed to initialise GLFW - no display?\n");
        return 1;
    }

    // GL 3.2 core is the highest version available everywhere, including macOS.
    const char* glslVersion = "#version 150";
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 2);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GLFW_TRUE);
#ifdef GLFW_SCALE_TO_MONITOR
    glfwWindowHint(GLFW_SCALE_TO_MONITOR, GLFW_TRUE);
#endif

    GLFWwindow* window = glfwCreateWindow(1600, 950, "SLA Buddy", nullptr, nullptr);
    if (!window) {
        fprintf(stderr, "SLA Buddy: failed to create a window\n");
        glfwTerminate();
        return 1;
    }
    glfwMakeContextCurrent(window);
    glfwSwapInterval(1);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImNodes::CreateContext();

    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;

    sb::ensureDir(sb::configDir());
    static std::string iniPath = sb::layoutFile();
    io.IniFilename = iniPath.c_str();

    sb::applyTheme();
    sb::loadFonts();

    ImGui_ImplGlfw_InitForOpenGL(window, true);
    ImGui_ImplOpenGL3_Init(glslVersion);

    ImNodesIO& nodesIo = ImNodes::GetIO();
    nodesIo.LinkDetachWithModifierClick.Modifier = &ImGui::GetIO().KeyCtrl;
    ImNodes::PushAttributeFlag(ImNodesAttributeFlags_EnableLinkDetachWithDragClick);

    sb::App app;
    app.init();

    while (!glfwWindowShouldClose(window)) {
        // The engine runs on its own threads; a slow refresh is enough when the
        // window is not focused, but we still need to redraw for live counters.
        glfwWaitEventsTimeout(app.wantsFastRefresh() ? 0.016 : 0.20);

        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();

        app.draw();
        if (app.wantsQuit()) glfwSetWindowShouldClose(window, GLFW_TRUE);
        // A red banner is useless behind other windows: ask the taskbar to
        // blink instead, and only when the window is not already in front.
        if (app.takeAttentionRequest() && !glfwGetWindowAttrib(window, GLFW_FOCUSED))
            glfwRequestWindowAttention(window);

        ImGui::Render();
        int w = 0, h = 0;
        glfwGetFramebufferSize(window, &w, &h);
        glViewport(0, 0, w, h);
        const ImVec4 bg = sb::colorWindowBackground();
        glClearColor(bg.x, bg.y, bg.z, bg.w);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());

        if (io.ConfigFlags & ImGuiConfigFlags_ViewportsEnable) {
            GLFWwindow* backup = glfwGetCurrentContext();
            ImGui::UpdatePlatformWindows();
            ImGui::RenderPlatformWindowsDefault();
            glfwMakeContextCurrent(backup);
        }
        glfwSwapBuffers(window);
    }

    app.shutdown();

    ImNodes::PopAttributeFlag();
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImNodes::DestroyContext();
    ImGui::DestroyContext();
    glfwDestroyWindow(window);
    glfwTerminate();
    return 0;
}

int main(int, char**) { return runApplication(); }

#if defined(_WIN32)
int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) { return runApplication(); }
#endif
