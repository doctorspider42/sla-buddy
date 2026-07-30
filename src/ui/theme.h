#pragma once
#include <imgui.h>

#include <string>

#include "engine/engine.h"
#include "model/model.h"
#include "model/nodespec.h"

namespace sb {

void applyTheme();
void applyTheme(const Settings& settings);
void loadFonts();

// Theme editor helpers. Colours are stored as portable #RRGGBB strings in
// config.json and converted only at the UI boundary.
ImVec4 themeColorFromHex(const std::string& value, ImVec4 fallback);
std::string themeColorToHex(ImVec4 color);

ImVec4 colorWindowBackground();
ImU32 categoryColor(NodeCategory category);
ImU32 categoryColorHovered(NodeCategory category);
ImU32 categoryColorSelected(NodeCategory category);
ImVec4 statusColor(RunStatus status);
ImVec4 statusColor(StepStatus status);
ImVec4 colorAccent();
// Readable foreground for controls filled with the current accent colour.
ImVec4 colorOnAccent();
ImVec4 colorMuted();
ImVec4 colorDanger();
ImVec4 colorSuccess();
ImVec4 colorWarning();

// Small building blocks shared by the views.
void helpMarker(const char* text);
void sectionHeader(const char* label);
void badge(const char* text, ImVec4 color);
void statusDot(ImVec4 color, float radius = 5.0f);
// Pulsing dot used to show that the engine is alive.
void heartbeat(ImVec4 color, double phase);
void textMuted(const std::string& text);
void textWrappedMuted(const std::string& text);

// Oversized text for the watch board: the state has to be readable from the
// other side of the room, not only from the chair in front of the screen.
void bigText(const std::string& text, ImVec4 color, float scale);
ImVec2 bigTextSize(const std::string& text, float scale);
ImVec4 mixColor(ImVec4 a, ImVec4 b, float t);
// 0..1 pulse for alarm states.
float pulse(double speed = 1.0);

} // namespace sb
