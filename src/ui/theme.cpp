#include "ui/theme.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include <imgui_internal.h>

#include "core/paths.h"

namespace sb {
namespace {

ImVec4 rgb(int r, int g, int b, float a = 1.0f) {
    return ImVec4(r / 255.0f, g / 255.0f, b / 255.0f, a);
}

ImVec4 kBackground = rgb(16, 19, 26);
ImVec4 kPanel      = rgb(25, 30, 41);
ImVec4 kPanelHigh  = rgb(34, 40, 54);
ImVec4 kBorder     = rgb(48, 56, 72);
ImVec4 kText       = rgb(241, 244, 250);
ImVec4 kTextMuted  = rgb(145, 154, 174);
ImVec4 kAccent     = rgb(124, 108, 242);
ImVec4 kSuccess    = rgb(70, 201, 139);
ImVec4 kWarning    = rgb(241, 180, 76);
ImVec4 kDanger     = rgb(242, 92, 116);

ImVec4 lift(ImVec4 value, float amount) {
    return ImVec4(value.x + (1.0f - value.x) * amount,
                  value.y + (1.0f - value.y) * amount,
                  value.z + (1.0f - value.z) * amount, value.w);
}

ImVec4 fade(ImVec4 value, float factor) {
    return ImVec4(value.x * factor, value.y * factor, value.z * factor, value.w);
}

float luminance(ImVec4 value) {
    return value.x * 0.2126f + value.y * 0.7152f + value.z * 0.0722f;
}

} // namespace

void applyTheme() {
    applyTheme(Settings{});
}

ImVec4 themeColorFromHex(const std::string& value, ImVec4 fallback) {
    if (value.size() != 7 || value[0] != '#') return fallback;
    unsigned int parsed = 0;
    if (std::sscanf(value.c_str() + 1, "%06x", &parsed) != 1) return fallback;
    return rgb((parsed >> 16) & 0xff, (parsed >> 8) & 0xff, parsed & 0xff);
}

std::string themeColorToHex(ImVec4 color) {
    int r = std::clamp((int)std::round(color.x * 255.0f), 0, 255);
    int g = std::clamp((int)std::round(color.y * 255.0f), 0, 255);
    int b = std::clamp((int)std::round(color.z * 255.0f), 0, 255);
    char buffer[8] = {};
    std::snprintf(buffer, sizeof(buffer), "#%02X%02X%02X", r, g, b);
    return buffer;
}

void applyTheme(const Settings& settings) {
    if (settings.themePreset == "graphite") {
        kBackground = rgb(20, 21, 23);
        kPanel = rgb(29, 31, 34);
        kPanelHigh = rgb(40, 42, 46);
        kText = rgb(239, 239, 236);
        kAccent = rgb(88, 166, 255);
    } else if (settings.themePreset == "light") {
        kBackground = rgb(244, 246, 250);
        kPanel = rgb(255, 255, 255);
        kPanelHigh = rgb(235, 239, 246);
        kText = rgb(28, 34, 45);
        kAccent = rgb(91, 76, 214);
    } else if (settings.themePreset == "custom") {
        kBackground = themeColorFromHex(settings.themeBackground, rgb(16, 19, 26));
        kPanel = themeColorFromHex(settings.themeSurface, rgb(25, 30, 41));
        kText = themeColorFromHex(settings.themeText, rgb(241, 244, 250));
        kAccent = themeColorFromHex(settings.themeAccent, rgb(124, 108, 242));
        const bool light = luminance(kBackground) > 0.55f;
        kPanelHigh = light ? fade(kPanel, 0.94f) : lift(kPanel, 0.07f);
    } else {
        kBackground = rgb(16, 19, 26);
        kPanel = rgb(25, 30, 41);
        kPanelHigh = rgb(34, 40, 54);
        kText = rgb(241, 244, 250);
        kAccent = rgb(124, 108, 242);
    }

    const bool light = luminance(kBackground) > 0.55f;
    kBorder = light ? fade(kPanelHigh, 0.82f) : lift(kPanelHigh, 0.11f);
    kTextMuted = light ? mixColor(kText, kBackground, 0.43f) : mixColor(kText, kBackground, 0.48f);
    kSuccess = light ? rgb(25, 143, 89) : rgb(70, 201, 139);
    kWarning = light ? rgb(184, 116, 20) : rgb(241, 180, 76);
    kDanger = light ? rgb(205, 55, 79) : rgb(242, 92, 116);

    ImGuiStyle& style = ImGui::GetStyle();
    if (light) ImGui::StyleColorsLight();
    else ImGui::StyleColorsDark();

    const float rounding = settings.uiRounding;
    const float density = settings.compactUi ? 0.82f : 1.0f;
    style.WindowRounding = rounding;
    style.ChildRounding = rounding;
    style.FrameRounding = std::max(3.0f, rounding - 2.0f);
    style.PopupRounding = rounding;
    style.GrabRounding = std::max(3.0f, rounding - 2.0f);
    style.TabRounding = std::max(3.0f, rounding - 2.0f);
    style.ScrollbarRounding = rounding;
    style.WindowPadding = ImVec2(14 * density, 14 * density);
    style.FramePadding = ImVec2(11 * density, 7 * density);
    style.ItemSpacing = ImVec2(10 * density, 8 * density);
    style.ItemInnerSpacing = ImVec2(8 * density, 6 * density);
    style.CellPadding = ImVec2(8 * density, 6 * density);
    style.IndentSpacing = 19.0f * density;
    style.ScrollbarSize = 13.0f;
    style.WindowBorderSize = 1.0f;
    style.FrameBorderSize = 0.0f;
    style.WindowTitleAlign = ImVec2(0.0f, 0.5f);
    style.SeparatorTextBorderSize = 2.0f;
    ImGui::GetIO().FontGlobalScale = settings.uiScale;

    ImVec4* c = style.Colors;
    c[ImGuiCol_Text] = kText;
    c[ImGuiCol_TextDisabled] = kTextMuted;
    c[ImGuiCol_WindowBg] = kBackground;
    c[ImGuiCol_ChildBg] = kPanel;
    c[ImGuiCol_PopupBg] = ImVec4(kPanel.x, kPanel.y, kPanel.z, 0.985f);
    c[ImGuiCol_Border] = kBorder;
    c[ImGuiCol_FrameBg] = kPanelHigh;
    c[ImGuiCol_FrameBgHovered] = light ? fade(kPanelHigh, 0.97f) : lift(kPanelHigh, 0.08f);
    c[ImGuiCol_FrameBgActive] = mixColor(kPanelHigh, kAccent, 0.18f);
    c[ImGuiCol_TitleBg] = kPanel;
    c[ImGuiCol_TitleBgActive] = kPanelHigh;
    c[ImGuiCol_TitleBgCollapsed] = kPanel;
    c[ImGuiCol_MenuBarBg] = kPanel;
    c[ImGuiCol_ScrollbarBg] = ImVec4(kBackground.x, kBackground.y, kBackground.z, 0.6f);
    c[ImGuiCol_ScrollbarGrab] = kBorder;
    c[ImGuiCol_ScrollbarGrabHovered] = mixColor(kBorder, kAccent, 0.35f);
    c[ImGuiCol_ScrollbarGrabActive] = kAccent;
    c[ImGuiCol_CheckMark] = kAccent;
    c[ImGuiCol_SliderGrab] = kAccent;
    c[ImGuiCol_SliderGrabActive] = lift(kAccent, 0.14f);
    c[ImGuiCol_Button] = kPanelHigh;
    c[ImGuiCol_ButtonHovered] = mixColor(kPanelHigh, kAccent, 0.20f);
    c[ImGuiCol_ButtonActive] = kAccent;
    c[ImGuiCol_Header] = kPanelHigh;
    c[ImGuiCol_HeaderHovered] = mixColor(kPanelHigh, kAccent, 0.16f);
    c[ImGuiCol_HeaderActive] = mixColor(kPanelHigh, kAccent, 0.26f);
    c[ImGuiCol_Separator] = kBorder;
    c[ImGuiCol_SeparatorHovered] = kAccent;
    c[ImGuiCol_SeparatorActive] = kAccent;
    c[ImGuiCol_Tab] = kPanel;
    c[ImGuiCol_TabHovered] = mixColor(kPanelHigh, kAccent, 0.15f);
    c[ImGuiCol_TabSelected] = kPanelHigh;
    c[ImGuiCol_TabDimmed] = kBackground;
    c[ImGuiCol_TabDimmedSelected] = kPanel;
    c[ImGuiCol_TableHeaderBg] = kPanelHigh;
    c[ImGuiCol_TableBorderStrong] = kBorder;
    c[ImGuiCol_TableBorderLight] = ImVec4(kBorder.x, kBorder.y, kBorder.z, 0.65f);
    c[ImGuiCol_TableRowBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_TableRowBgAlt] = rgb(255, 255, 255, 0.02f);
    c[ImGuiCol_TextSelectedBg] = ImVec4(kAccent.x, kAccent.y, kAccent.z, 0.35f);
    c[ImGuiCol_DockingPreview] = ImVec4(kAccent.x, kAccent.y, kAccent.z, 0.4f);
    c[ImGuiCol_NavCursor] = kAccent;
}

void loadFonts() {
    ImGuiIO& io = ImGui::GetIO();
    // Ship no font files: the built-in font is scaled up so the dense tables
    // stay readable on high-dpi screens. It only carries ASCII though, so a
    // subject line with "ą" or "ł" in it came out as empty boxes and looked
    // like the text had been eaten. A system font is borrowed when there is
    // one - ImGui rasterises whatever codepoint is asked for, so no glyph
    // range has to be listed here.
    ImFontConfig config;
    config.SizePixels = 16.0f;
    config.OversampleH = 2;
    config.OversampleV = 2;

#if defined(_WIN32)
    std::string windows = envOr("WINDIR", "C:\\Windows") + "\\Fonts\\";
    const std::string candidates[] = {windows + "segoeui.ttf", windows + "tahoma.ttf",
                                      windows + "arial.ttf", windows + "verdana.ttf"};
#elif defined(__APPLE__)
    const std::string candidates[] = {"/System/Library/Fonts/SFNS.ttf",
                                      "/System/Library/Fonts/Helvetica.ttc",
                                      "/Library/Fonts/Arial.ttf"};
#else
    const std::string candidates[] = {"/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
                                      "/usr/share/fonts/TTF/DejaVuSans.ttf",
                                      "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
                                      "/usr/share/fonts/liberation/LiberationSans-Regular.ttf"};
#endif
    for (const std::string& path : candidates) {
        // AddFontFromFileTTF asserts on a file it cannot read, so it is only
        // offered files that are there.
        if (!fileExists(path)) continue;
        if (io.Fonts->AddFontFromFileTTF(path.c_str(), config.SizePixels, &config)) return;
    }
    io.Fonts->AddFontDefault(&config);
}

ImVec4 colorWindowBackground() { return kBackground; }
ImVec4 colorAccent() { return kAccent; }
ImVec4 colorOnAccent() {
    return luminance(kAccent) > 0.58f ? rgb(18, 21, 28) : rgb(255, 255, 255);
}
ImVec4 colorMuted() { return kTextMuted; }
ImVec4 colorDanger() { return kDanger; }
ImVec4 colorSuccess() { return kSuccess; }
ImVec4 colorWarning() { return kWarning; }

static ImVec4 categoryBase(NodeCategory category) {
    switch (category) {
        case NodeCategory::Trigger: return rgb(72, 140, 210);
        case NodeCategory::Filter:  return rgb(150, 120, 200);
        case NodeCategory::Ai:      return rgb(58, 168, 154);
        case NodeCategory::Action:  return rgb(206, 132, 74);
        case NodeCategory::Control: return rgb(110, 118, 138);
    }
    return rgb(110, 118, 138);
}

static ImU32 shade(ImVec4 base, float factor) {
    return ImGui::ColorConvertFloat4ToU32(ImVec4(base.x * factor, base.y * factor, base.z * factor, 1.0f));
}

ImU32 categoryColor(NodeCategory category) { return shade(categoryBase(category), 0.62f); }
ImU32 categoryColorHovered(NodeCategory category) { return shade(categoryBase(category), 0.78f); }
ImU32 categoryColorSelected(NodeCategory category) { return shade(categoryBase(category), 1.0f); }

ImVec4 statusColor(RunStatus status) {
    switch (status) {
        case RunStatus::Running:  return kAccent;
        case RunStatus::Success:  return kSuccess;
        case RunStatus::Resolved: return kSuccess;
        case RunStatus::Failed:   return kDanger;
        case RunStatus::Filtered: return kTextMuted;
    }
    return kTextMuted;
}

ImVec4 statusColor(StepStatus status) {
    switch (status) {
        case StepStatus::Running: return kAccent;
        case StepStatus::Ok:      return kSuccess;
        case StepStatus::Failed:  return kDanger;
        case StepStatus::Skipped: return kTextMuted;
        case StepStatus::Info:    return kText;
        case StepStatus::DryRun:  return kWarning;
    }
    return kTextMuted;
}

void helpMarker(const char* text) {
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    if (ImGui::BeginItemTooltip()) {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 26.0f);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

void sectionHeader(const char* label) {
    ImGui::PushStyleColor(ImGuiCol_Text, kTextMuted);
    ImGui::SeparatorText(label);
    ImGui::PopStyleColor();
}

void badge(const char* text, ImVec4 color) {
    ImDrawList* draw = ImGui::GetWindowDrawList();
    ImVec2 size = ImGui::CalcTextSize(text);
    ImVec2 pos = ImGui::GetCursorScreenPos();
    ImVec2 padding(6.0f, 2.0f);
    ImVec2 boxMax(pos.x + size.x + padding.x * 2, pos.y + size.y + padding.y * 2);
    ImVec4 bg = color;
    bg.w = 0.18f;
    draw->AddRectFilled(pos, boxMax, ImGui::ColorConvertFloat4ToU32(bg), 4.0f);
    draw->AddRect(pos, boxMax, ImGui::ColorConvertFloat4ToU32(ImVec4(color.x, color.y, color.z, 0.5f)),
                  4.0f);
    draw->AddText(ImVec2(pos.x + padding.x, pos.y + padding.y), ImGui::ColorConvertFloat4ToU32(color),
                  text);
    ImGui::Dummy(ImVec2(size.x + padding.x * 2, size.y + padding.y * 2));
}

void statusDot(ImVec4 color, float radius) {
    ImDrawList* draw = ImGui::GetWindowDrawList();
    ImVec2 pos = ImGui::GetCursorScreenPos();
    float line = ImGui::GetTextLineHeight();
    draw->AddCircleFilled(ImVec2(pos.x + radius + 1.0f, pos.y + line * 0.5f), radius,
                          ImGui::ColorConvertFloat4ToU32(color), 16);
    ImGui::Dummy(ImVec2(radius * 2 + 4.0f, line));
}

void heartbeat(ImVec4 color, double phase) {
    float pulse = 0.5f + 0.5f * (float)std::sin(phase * 3.14159265 * 2.0);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    ImVec2 pos = ImGui::GetCursorScreenPos();
    float line = ImGui::GetTextLineHeight();
    ImVec2 center(pos.x + 8.0f, pos.y + line * 0.5f);
    ImVec4 glow = color;
    glow.w = 0.18f + 0.22f * pulse;
    draw->AddCircleFilled(center, 5.0f + 4.0f * pulse, ImGui::ColorConvertFloat4ToU32(glow), 24);
    draw->AddCircleFilled(center, 4.5f, ImGui::ColorConvertFloat4ToU32(color), 20);
    ImGui::Dummy(ImVec2(18.0f, line));
}

void textMuted(const std::string& text) {
    ImGui::TextDisabled("%s", text.c_str());
}

void textWrappedMuted(const std::string& text) {
    ImGui::PushStyleColor(ImGuiCol_Text, kTextMuted);
    ImGui::TextWrapped("%s", text.c_str());
    ImGui::PopStyleColor();
}

void bigText(const std::string& text, ImVec4 color, float scale) {
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * scale);
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::TextUnformatted(text.c_str());
    ImGui::PopStyleColor();
    ImGui::PopFont();
}

ImVec2 bigTextSize(const std::string& text, float scale) {
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * scale);
    ImVec2 size = ImGui::CalcTextSize(text.c_str());
    ImGui::PopFont();
    return size;
}

ImVec4 mixColor(ImVec4 a, ImVec4 b, float t) {
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t,
                  a.w + (b.w - a.w) * t);
}

float pulse(double speed) {
    return 0.5f + 0.5f * (float)std::sin(ImGui::GetTime() * speed * 3.14159265 * 2.0);
}

} // namespace sb
