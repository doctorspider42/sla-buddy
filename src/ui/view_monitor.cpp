// Watch stage: what the app is doing right now, and what it did.
#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include <imgui.h>
#include <imgui_stdlib.h>

#include "core/strutil.h"
#include "model/nodespec.h"
#include "ui/app.h"
#include "ui/theme.h"

namespace sb {
namespace {

const char* spinnerFrame() {
    static const char* frames[] = {"|", "/", "-", "\\"};
    return frames[(int)(ImGui::GetTime() * 8.0) % 4];
}

// Rolling activity history so the operator can see the app breathing.
struct Activity {
    std::vector<float> samples;
    double lastSampleTime = 0.0;
    int lastRuns = 0;
    int lastChecks = 0;
};

Activity& activity() {
    static Activity state;
    return state;
}

bool projectInScope(const App& app, const std::string& projectId) {
    return app.observedProjectIds.empty() || app.observedProjectIds.count(projectId) != 0;
}

std::vector<std::string> scopedProjectIds(App& app) {
    std::vector<std::string> ids;
    for (const auto& project : app.config().projects)
        if (projectInScope(app, project.id)) ids.push_back(project.id);
    return ids;
}

void drawProjectScope(App& app) {
    ImGui::BeginChild("##projectscope", ImVec2(0, ImGui::GetFrameHeight() + 20.0f), true,
                      ImGuiWindowFlags_HorizontalScrollbar);
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("PROJECTS IN VIEW");
    ImGui::SameLine(0, 12);

    bool all = app.observedProjectIds.empty();
    if (all) {
        ImGui::PushStyleColor(ImGuiCol_Button, colorAccent());
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, colorAccent());
        ImGui::PushStyleColor(ImGuiCol_Text, colorOnAccent());
    }
    if (ImGui::SmallButton("All projects")) app.observedProjectIds.clear();
    if (all) ImGui::PopStyleColor(3);

    for (const auto& project : app.config().projects) {
        ImGui::SameLine();
        ImGui::PushID(project.id.c_str());
        bool selected = all || app.observedProjectIds.count(project.id) != 0;
        if (!all && selected) {
            ImGui::PushStyleColor(ImGuiCol_Button, colorAccent());
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, colorAccent());
            ImGui::PushStyleColor(ImGuiCol_Text, colorOnAccent());
        }
        std::string label = (app.engine().watchingProject(project.id) ? "* " : "") + project.name;
        if (ImGui::SmallButton(label.c_str())) {
            if (all) {
                app.observedProjectIds.insert(project.id);
            } else if (selected) {
                app.observedProjectIds.erase(project.id);
                if (app.observedProjectIds.empty()) app.observedProjectIds.clear();
            } else {
                app.observedProjectIds.insert(project.id);
            }
        }
        if (!all && selected) ImGui::PopStyleColor(3);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Click projects to build a combined view.\n* means the project is running.");
        ImGui::PopID();
    }
    ImGui::EndChild();
}

void sampleActivity(const EngineStats& stats) {
    Activity& act = activity();
    double now = ImGui::GetTime();
    if (act.samples.empty()) act.samples.assign(120, 0.0f);
    if (now - act.lastSampleTime < 0.5) return;
    act.lastSampleTime = now;
    int runDelta = std::max(0, stats.runsTotal - act.lastRuns);
    int checkDelta = std::max(0, stats.checksTotal - act.lastChecks);
    act.lastRuns = stats.runsTotal;
    act.lastChecks = stats.checksTotal;
    float value = (float)runDelta * 1.0f + (float)checkDelta * 0.35f +
                  (stats.activeRuns > 0 ? 0.5f : 0.0f);
    act.samples.erase(act.samples.begin());
    act.samples.push_back(value);
}

// One number, big enough to read from across the room.
void drawMetric(const char* label, const std::string& value, ImVec4 color, float x, float y) {
    ImGui::SetCursorPos(ImVec2(x, y));
    bigText(value, color, 2.0f);
    ImGui::SetCursorPosX(x);
    ImGui::TextDisabled("%s", label);
}

// The one sentence the whole view exists for: is anything wrong right now?
struct Verdict {
    std::string headline;
    std::string detail;
    ImVec4 color;
    bool alarm = false;
};

Verdict verdictFor(const EngineStats& stats, const std::vector<Problem>& problems) {
    Verdict v;
    if (!problems.empty()) {
        v.color = colorDanger();
        v.alarm = true;
        v.headline = "SOMETHING IS BROKEN";
        v.detail = problems.front().time + "   " + truncate(problems.front().message, 110);
        return v;
    }
    if (!stats.watching) {
        v.color = colorMuted();
        v.headline = "NOT WATCHING";
        v.detail = "nothing is being checked - press Start watching at the bottom of the sidebar";
        return v;
    }
    // Silence is not the same as health: say so before claiming all is well.
    if (stats.stuckTriggers > 0) {
        v.color = colorWarning();
        v.headline = "NOT CHECKING";
        v.detail = std::to_string(stats.stuckTriggers) + " of " +
                   countOf(stats.enabledTriggers, "trigger") +
                   " went quiet - nothing has checked them for a long while";
        return v;
    }
    if (stats.activeRuns > 0) {
        v.color = colorAccent();
        v.headline = "WORKING";
        v.detail = countOf(stats.activeRuns, "workflow run") + " in progress right now";
        return v;
    }
    v.color = colorSuccess();
    v.headline = "ALL GOOD";
    v.detail = countOf(stats.enabledTriggers, "trigger") + " armed for " +
               humanDuration(stats.uptimeSeconds) + ", last activity " +
               humanDuration(stats.lastActivitySeconds) + " ago";
    return v;
}

void drawStatusBoard(App& app, const EngineStats& stats, const std::vector<Problem>& problems) {
    Verdict verdict = verdictFor(stats, problems);
    float beat = verdict.alarm ? pulse(0.55) : 0.0f;

    ImVec4 tint = mixColor(colorWindowBackground(), verdict.color,
                           verdict.alarm ? 0.16f + 0.12f * beat : 0.10f);
    ImVec4 border = verdict.color;
    border.w = verdict.alarm ? 0.55f + 0.45f * beat : 0.45f;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, tint);
    ImGui::PushStyleColor(ImGuiCol_Border, border);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, verdict.alarm ? 3.0f : 1.5f);
    ImGui::BeginChild("##board", ImVec2(0, 168.0f), true,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    // ---- left: the verdict ---------------------------------------------
    ImGui::SetCursorPos(ImVec2(20, 20));
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 2.8f);
    float headlineHeight = ImGui::GetTextLineHeight();
    ImGui::PopFont();
    ImGui::SetCursorPosY(20.0f + headlineHeight * 0.5f - ImGui::GetTextLineHeight() * 0.5f);
    heartbeat(verdict.color, stats.watching ? ImGui::GetTime() * (verdict.alarm ? 1.6 : 0.6) : 0.0);
    ImGui::SameLine(0, 14);
    ImGui::SetCursorPosY(20.0f);
    bigText(verdict.headline, verdict.color, 2.8f);

    ImGui::SetCursorPos(ImVec2(22, 20.0f + headlineHeight + 8.0f));
    ImGui::PushStyleColor(ImGuiCol_Text, verdict.alarm ? verdict.color
                                                       : ImGui::GetStyleColorVec4(ImGuiCol_Text));
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.3f);
    ImGui::TextUnformatted(verdict.detail.c_str());
    ImGui::PopFont();
    ImGui::PopStyleColor();

    // ---- left, bottom row: what to do about it --------------------------
    ImGui::SetCursorPos(ImVec2(22, 116.0f));
    if (!problems.empty()) {
        if (!problems.front().runId.empty()) {
            if (ImGui::Button("Show me what failed")) {
                app.selectedRunId = problems.front().runId;
                app.followLatestRun = false;
            }
            ImGui::SameLine();
        }
        if (ImGui::Button("Dismiss all")) app.engine().clearProblems();
        ImGui::SameLine();
        ImGui::TextDisabled("%s waiting below", countOf((int)problems.size(), "problem").c_str());
    } else if (!stats.watching) {
        if (ImGui::Button("Run projects in view"))
            requestStartWatchingProjects(app, scopedProjectIds(app));
    } else {
        ImGui::TextDisabled("since %s", stats.startedAt.c_str());
    }
    if (app.config().settings.dryRun) {
        ImGui::SameLine(0, 16);
        badge("DRY RUN - nothing leaves this machine", colorWarning());
    }

    // ---- right: the numbers and the heartbeat graph ----------------------
    const float column = 108.0f;
    float right = std::max(430.0f, ImGui::GetWindowWidth() - 4.0f * column - 24.0f);
    drawMetric("armed", std::to_string(stats.enabledTriggers), colorAccent(), right, 20.0f);
    drawMetric("checks", std::to_string(stats.checksTotal),
               ImGui::GetStyleColorVec4(ImGuiCol_Text), right + column, 20.0f);
    drawMetric("runs", std::to_string(stats.runsTotal), ImGui::GetStyleColorVec4(ImGuiCol_Text),
               right + column * 2, 20.0f);
    drawMetric("failed", std::to_string(stats.runsFailed),
               stats.runsFailed > 0 ? colorDanger() : colorMuted(), right + column * 3, 20.0f);

    // The pulse line is only interesting while something can actually happen.
    if (stats.watching) {
        float graphWidth = std::min(4.0f * column - 8.0f, ImGui::GetWindowWidth() - right - 24.0f);
        ImGui::SetCursorPos(ImVec2(right, 98.0f));
        const Activity& act = activity();
        ImGui::PushStyleColor(ImGuiCol_PlotLines, verdict.color);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0.15f));
        ImGui::PlotLines("##activity", act.samples.data(), (int)act.samples.size(), 0, nullptr, 0.0f,
                         2.0f, ImVec2(graphWidth, 36.0f));
        ImGui::PopStyleColor(2);
        ImGui::SetCursorPosX(right);
        ImGui::TextDisabled("the last minute");
    }

    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
}

void drawTriggers(App& app, std::vector<TriggerState> triggers) {
    ImGui::BeginChild("##triggers", ImVec2(0, ImGui::GetContentRegionAvail().y * 0.55f), true);
    sectionHeader("What is being watched");
    if (triggers.empty()) {
        textWrappedMuted("No armed trigger. Enable a workflow whose trigger watches something - a "
                         "mailbox, a channel, a schedule, a query, a webhook, an endpoint or a "
                         "folder - in the workflow designer.");
        ImGui::EndChild();
        return;
    }

    // A broken trigger belongs at the top of the list, not in reading order.
    std::stable_partition(triggers.begin(), triggers.end(),
                          [](const TriggerState& t) { return !t.lastOk; });

    for (const auto& trigger : triggers) {
        ImGui::PushID(trigger.key.c_str());
        bool watching = app.engine().watchingProject(trigger.projectId);
        bool quiet = watching && triggerIsQuiet(trigger);
        ImVec4 color = trigger.lastOk ? colorSuccess() : colorDanger();
        if (trigger.checks == 0) color = colorMuted();
        if (quiet && trigger.lastOk) color = colorWarning();
        if (trigger.busy) color = colorAccent();

        // The panel is narrow, so everything is cut to what actually fits
        // instead of running under the edge.
        size_t room = (size_t)std::max(12.0f, (ImGui::GetContentRegionAvail().x - 40.0f) /
                                                  std::max(1.0f, ImGui::CalcTextSize("M").x));
        statusDot(color, 7.0f);
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Text,
                              trigger.lastOk ? ImGui::GetStyleColorVec4(ImGuiCol_Text) : colorDanger());
        ImGui::TextUnformatted(truncate(trigger.nodeTitle, room).c_str());
        ImGui::PopStyleColor();
        if (!trigger.lastOk) {
            ImGui::SameLine();
            badge("NOT WORKING", colorDanger());
        } else if (quiet) {
            ImGui::SameLine();
            badge("NOT CHECKING", colorWarning());
        }

        ImGui::Indent(16.0f);
        ImGui::TextDisabled("%s", truncate(trigger.projectName + " / " + trigger.flowName, room).c_str());
        ImGui::TextDisabled("%s", truncate(trigger.description, room).c_str());

        if (trigger.busy) {
            ImGui::PushStyleColor(ImGuiCol_Text, colorAccent());
            ImGui::Text("%s checking now", spinnerFrame());
            ImGui::PopStyleColor();
        } else if (watching) {
            float fraction = trigger.intervalSeconds > 0
                                 ? 1.0f - (float)(trigger.secondsUntilNext / trigger.intervalSeconds)
                                 : 0.0f;
            fraction = std::clamp(fraction, 0.0f, 1.0f);
            ImGui::PushStyleColor(ImGuiCol_PlotHistogram, colorAccent());
            ImGui::ProgressBar(fraction, ImVec2(-FLT_MIN, 6.0f), "");
            ImGui::PopStyleColor();
            ImGui::TextDisabled("next check in %s", humanDuration(trigger.secondsUntilNext).c_str());
        } else {
            ImGui::TextDisabled("paused");
        }
        if (quiet) {
            ImGui::PushStyleColor(ImGuiCol_Text, colorWarning());
            ImGui::Text("no check has finished for %s",
                        humanDuration(trigger.secondsSinceLastCheck).c_str());
            ImGui::PopStyleColor();
        }

        if (!trigger.lastCheck.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, trigger.lastOk ? colorMuted() : colorDanger());
            ImGui::TextWrapped("%s  %s", trigger.lastCheck.c_str(),
                               truncate(trigger.lastResult, 150).c_str());
            ImGui::PopStyleColor();
        }
        ImGui::TextDisabled("%s, %s started", countOf(trigger.checks, "check").c_str(),
                            countOf(trigger.fires, "run").c_str());
        if (ImGui::SmallButton("Check now")) {
            app.engine().runManually(trigger.projectId, trigger.flowId, trigger.nodeId);
            app.setStatus("checking " + trigger.nodeTitle + " right now");
        }
        ImGui::Unindent(16.0f);
        ImGui::Separator();
        ImGui::PopID();
    }
    ImGui::EndChild();
}

void drawProblems(App& app, const std::vector<Problem>& problems) {
    ImGui::BeginChild("##problems", ImVec2(0, 0), true);
    sectionHeader("Problems");
    if (problems.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, colorSuccess());
        ImGui::TextUnformatted("nothing has gone wrong");
        ImGui::PopStyleColor();
        textWrappedMuted("Failures show up here, and go out through the project's alert channel.");
        ImGui::EndChild();
        return;
    }
    if (ImGui::SmallButton("Dismiss all")) app.engine().clearProblems();
    ImGui::SameLine();
    ImGui::TextDisabled("%s", countOf((int)problems.size(), "problem").c_str());

    for (const auto& problem : problems) {
        ImGui::PushID(problem.id.c_str());
        statusDot(colorDanger());
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Text, colorDanger());
        ImGui::TextWrapped("%s", problem.message.c_str());
        ImGui::PopStyleColor();
        ImGui::Indent(16.0f);
        ImGui::TextDisabled("%s  |  %s", problem.time.c_str(), problem.source.c_str());
        if (!problem.detail.empty()) textWrappedMuted(truncate(problem.detail, 600));
        if (!problem.alertNote.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, problem.alertSent ? colorSuccess() : colorWarning());
            ImGui::TextWrapped("alert: %s", problem.alertNote.c_str());
            ImGui::PopStyleColor();
        }
        if (!problem.runId.empty() && ImGui::SmallButton("Open the run")) {
            app.selectedRunId = problem.runId;
            app.followLatestRun = false;
        }
        if (!problem.runId.empty()) ImGui::SameLine();
        if (ImGui::SmallButton("Dismiss")) app.engine().dismissProblem(problem.id);
        ImGui::Unindent(16.0f);
        ImGui::Separator();
        ImGui::PopID();
    }
    ImGui::EndChild();
}

void drawRunList(App& app, const std::vector<FlowRun>& runs) {
    ImGui::BeginChild("##runs", ImVec2(0, ImGui::GetContentRegionAvail().y * 0.42f), true);
    sectionHeader("Workflow runs");
    ImGui::SetNextItemWidth(220.0f);
    ImGui::InputTextWithHint("##runfilter", "filter...", &app.runFilterText);
    ImGui::SameLine();
    ImGui::Checkbox("Only failures", &app.onlyFailedRuns);
    ImGui::SameLine();
    ImGui::Checkbox("Follow the newest", &app.followLatestRun);
    ImGui::SameLine();
    if (ImGui::SmallButton("Clear history")) app.engine().clearRuns();

    ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
                            ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp;
    if (ImGui::BeginTable("##runtable", 5, flags)) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("when", ImGuiTableColumnFlags_WidthFixed, 150.0f);
        ImGui::TableSetupColumn("workflow", ImGuiTableColumnFlags_WidthFixed, 190.0f);
        ImGui::TableSetupColumn("trigger", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("status", ImGuiTableColumnFlags_WidthFixed, 110.0f);
        ImGui::TableSetupColumn("took", ImGuiTableColumnFlags_WidthFixed, 80.0f);
        ImGui::TableHeadersRow();

        for (const auto& run : runs) {
            if (app.onlyFailedRuns && run.status != RunStatus::Failed) continue;
            if (!app.runFilterText.empty() && !containsCI(run.triggerLabel, app.runFilterText) &&
                !containsCI(run.flowName, app.runFilterText) &&
                !containsCI(run.projectName, app.runFilterText))
                continue;

            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            bool selected = run.id == app.selectedRunId;
            if (ImGui::Selectable((run.startedAt.substr(run.startedAt.find(' ') + 1) + "##" + run.id).c_str(),
                                  selected, ImGuiSelectableFlags_SpanAllColumns)) {
                app.selectedRunId = run.id;
                app.followLatestRun = false;
            }
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(truncate(run.flowName, 24).c_str());
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s / %s", run.projectName.c_str(), run.flowName.c_str());
            ImGui::TableSetColumnIndex(2);
            ImGui::TextUnformatted(truncate(run.triggerLabel, 70).c_str());
            if (run.fromEarlierSession) {
                ImGui::SameLine();
                ImGui::TextDisabled("(earlier session)");
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("started %s", run.startedAt.c_str());
            }
            ImGui::TableSetColumnIndex(3);
            ImGui::PushStyleColor(ImGuiCol_Text, statusColor(run.status));
            if (run.status == RunStatus::Running) ImGui::Text("%s running", spinnerFrame());
            else ImGui::TextUnformatted(toString(run.status));
            ImGui::PopStyleColor();
            ImGui::TableSetColumnIndex(4);
            ImGui::TextDisabled("%s", humanDuration(run.seconds).c_str());
        }
        ImGui::EndTable();
    }
    ImGui::EndChild();
}

void drawTimeline(App& app, const std::vector<FlowRun>& runs) {
    ImGui::BeginChild("##timeline", ImVec2(0, 0), true);

    const FlowRun* run = nullptr;
    if (app.followLatestRun && !runs.empty()) run = &runs.front();
    for (const auto& candidate : runs)
        if (candidate.id == app.selectedRunId) run = &candidate;

    if (!run) {
        sectionHeader("Run detail");
        textWrappedMuted("Pick a run above to see every step it took: which filter passed, what the "
                         "AI answered, which branch was chosen and what was actually sent.");
        ImGui::EndChild();
        return;
    }

    sectionHeader("Run detail");
    ImGui::PushStyleColor(ImGuiCol_Text, statusColor(run->status));
    ImGui::TextUnformatted(toString(run->status));
    ImGui::PopStyleColor();
    ImGui::SameLine();
    ImGui::TextUnformatted((run->projectName + " / " + run->flowName).c_str());
    ImGui::SameLine();
    ImGui::TextDisabled("%s  |  %s", run->startedAt.c_str(), humanDuration(run->seconds).c_str());
    ImGui::SameLine(ImGui::GetContentRegionMax().x - 160.0f);
    ImGui::Checkbox("Show details", &app.showTimelineDetails);

    ImGui::TextDisabled("trigger: %s", run->triggerLabel.c_str());
    if (run->dryRun) badge("DRY RUN", colorWarning());
    if (!run->resolution.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, colorSuccess());
        ImGui::TextWrapped("closed: %s", run->resolution.c_str());
        ImGui::PopStyleColor();
    }
    if (!run->error.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, colorDanger());
        ImGui::TextWrapped("error: %s", run->error.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::Separator();

    ImGui::BeginChild("##steps", ImVec2(0, ImGui::GetContentRegionAvail().y - 4.0f));
    for (size_t i = 0; i < run->steps.size(); ++i) {
        const RunStep& step = run->steps[i];
        ImGui::PushID((int)i);

        // The vertical rail that makes the timeline read as a sequence.
        ImVec2 origin = ImGui::GetCursorScreenPos();
        ImDrawList* draw = ImGui::GetWindowDrawList();
        float lineHeight = ImGui::GetTextLineHeight();
        ImVec2 center(origin.x + 8.0f, origin.y + lineHeight * 0.5f);
        ImU32 dotColor = ImGui::ColorConvertFloat4ToU32(statusColor(step.status));
        if (i + 1 < run->steps.size())
            draw->AddLine(ImVec2(center.x, center.y + 6.0f), ImVec2(center.x, origin.y + lineHeight * 3.4f),
                          ImGui::ColorConvertFloat4ToU32(colorMuted()), 1.5f);
        draw->AddCircleFilled(center, 5.0f, dotColor, 16);
        ImGui::Dummy(ImVec2(20.0f, lineHeight));
        ImGui::SameLine();

        const NodeSpec* spec = findNodeSpec(step.nodeType);
        ImGui::TextUnformatted(step.nodeTitle.c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("%s  %s", step.time.c_str(),
                            step.seconds > 0.05 ? humanDuration(step.seconds).c_str() : "");
        if (spec && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", spec->description.c_str());

        ImGui::Indent(28.0f);
        ImVec4 summaryColor = statusColor(step.status);
        if (step.status == StepStatus::Running) {
            ImGui::PushStyleColor(ImGuiCol_Text, colorAccent());
            ImGui::Text("%s working...", spinnerFrame());
            ImGui::PopStyleColor();
        } else {
            ImGui::PushStyleColor(ImGuiCol_Text, summaryColor);
            ImGui::TextWrapped("%s", step.summary.c_str());
            ImGui::PopStyleColor();
        }
        if (!step.outputTaken.empty()) ImGui::TextDisabled("-> %s", step.outputTaken.c_str());
        if (app.showTimelineDetails && !step.detail.empty()) {
            if (ImGui::TreeNode("details")) {
                ImGui::PushStyleColor(ImGuiCol_Text, colorMuted());
                ImGui::TextWrapped("%s", step.detail.c_str());
                ImGui::PopStyleColor();
                ImGui::TreePop();
            }
        }
        ImGui::Unindent(28.0f);
        ImGui::PopID();
    }

    if (!run->vars.empty() && ImGui::TreeNode("all variables at the end of the run")) {
        for (const auto& [key, value] : run->vars) {
            ImGui::TextDisabled("%s", key.c_str());
            ImGui::Indent(16.0f);
            ImGui::PushStyleColor(ImGuiCol_Text, colorMuted());
            ImGui::TextWrapped("%s", truncate(value, 1200).c_str());
            ImGui::PopStyleColor();
            ImGui::Unindent(16.0f);
        }
        ImGui::TreePop();
    }
    ImGui::EndChild();
    ImGui::EndChild();
}

void drawProjectOverview(App& app, const std::vector<TriggerState>& triggers,
                         const std::vector<FlowRun>& runs, const std::vector<Problem>& problems) {
    std::vector<Project*> projects;
    for (auto& project : app.config().projects)
        if (projectInScope(app, project.id)) projects.push_back(&project);
    if (projects.empty()) return;

    int columns = std::min(4, std::max(1, (int)projects.size()));
    ImGuiTableFlags flags = ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoSavedSettings;
    if (!ImGui::BeginTable("##projectoverview", columns, flags)) return;
    for (Project* project : projects) {
        int triggerCount = 0;
        int activeRuns = 0;
        int failures = 0;
        for (const auto& trigger : triggers)
            if (trigger.projectId == project->id) ++triggerCount;
        for (const auto& run : runs)
            if (run.projectId == project->id) {
                if (run.status == RunStatus::Running) ++activeRuns;
            }
        for (const auto& problem : problems)
            if (problem.projectId == project->id ||
                (problem.projectId.empty() && problem.projectName == project->name))
                ++failures;

        bool running = app.engine().watchingProject(project->id);
        ImVec4 color = !running ? colorMuted()
                               : failures > 0 ? colorDanger()
                                              : activeRuns > 0 ? colorAccent() : colorSuccess();
        std::string state = !running ? "PAUSED"
                            : failures > 0 ? "NEEDS ATTENTION"
                            : activeRuns > 0 ? "WORKING"
                                             : "RUNNING";

        ImGui::TableNextColumn();
        ImGui::PushID(project->id.c_str());
        ImGui::PushStyleColor(ImGuiCol_ChildBg, mixColor(colorWindowBackground(), color, 0.08f));
        ImGui::PushStyleColor(ImGuiCol_Border, mixColor(colorWindowBackground(), color, 0.55f));
        ImGui::BeginChild("##projectcard", ImVec2(0, 92.0f), true,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        statusDot(color, 6.0f);
        ImGui::SameLine();
        if (ImGui::Selectable(project->name.c_str(), project->id == app.selectedProjectId)) {
            app.selectProject(project->id);
        }
        ImGui::PushStyleColor(ImGuiCol_Text, color);
        ImGui::TextUnformatted(state.c_str());
        ImGui::PopStyleColor();
        ImGui::SameLine();
        ImGui::TextDisabled("%s / %s", countOf(triggerCount, "trigger").c_str(),
                            countOf(activeRuns, "active run").c_str());
        if (running) {
            if (ImGui::SmallButton("Pause")) app.engine().stopProject(project->id);
        } else {
            if (ImGui::SmallButton("Run")) requestStartWatchingProject(app, project->id);
        }
        ImGui::EndChild();
        ImGui::PopStyleColor(2);
        ImGui::PopID();
    }
    ImGui::EndTable();
}

} // namespace

void drawMonitorView(App& app) {
    std::vector<TriggerState> allTriggers = app.engine().triggers();
    std::vector<FlowRun> allRuns = app.engine().runs();
    std::vector<Problem> allProblems = app.engine().problems();

    std::vector<TriggerState> triggers;
    std::vector<FlowRun> runs;
    std::vector<Problem> problems;
    for (const auto& trigger : allTriggers)
        if (projectInScope(app, trigger.projectId)) triggers.push_back(trigger);
    for (const auto& run : allRuns)
        if (projectInScope(app, run.projectId)) runs.push_back(run);
    for (const auto& problem : allProblems) {
        bool visible = problem.projectId.empty() ? app.observedProjectIds.empty()
                                                 : projectInScope(app, problem.projectId);
        if (!visible && problem.projectId.empty())
            for (const auto& project : app.config().projects)
                if (projectInScope(app, project.id) && problem.projectName == project.name) {
                    visible = true;
                    break;
                }
        if (visible) problems.push_back(problem);
    }

    EngineStats stats = app.engine().stats();
    stats.watching = false;
    stats.activeRuns = 0;
    stats.runsTotal = stats.runsOk = stats.runsFailed = 0;
    stats.checksTotal = 0;
    stats.enabledTriggers = 0;
    stats.stuckTriggers = 0;
    stats.projectsWatching = 0;
    for (const auto& project : app.config().projects)
        if (projectInScope(app, project.id) && app.engine().watchingProject(project.id)) {
            stats.watching = true;
            ++stats.projectsWatching;
        }
    for (const auto& trigger : triggers) {
        stats.checksTotal += trigger.checks;
        if (app.engine().watchingProject(trigger.projectId)) {
            ++stats.enabledTriggers;
            if (triggerIsQuiet(trigger)) ++stats.stuckTriggers;
        }
    }
    for (const auto& run : runs) {
        ++stats.runsTotal;
        if (run.status == RunStatus::Running) ++stats.activeRuns;
        else if (run.status == RunStatus::Failed) ++stats.runsFailed;
        else if (run.status == RunStatus::Success || run.status == RunStatus::Resolved)
            ++stats.runsOk;
    }

    drawProjectScope(app);
    sampleActivity(stats);
    drawStatusBoard(app, stats, problems);
    drawProjectOverview(app, triggers, runs, problems);

    ImGuiTableFlags flags = ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV |
                            ImGuiTableFlags_NoSavedSettings;
    if (!ImGui::BeginTable("##watchlayout", 2, flags)) return;
    ImGui::TableSetupColumn("left", ImGuiTableColumnFlags_WidthFixed, 400.0f);
    ImGui::TableSetupColumn("right", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableNextRow();

    ImGui::TableSetColumnIndex(0);
    ImGui::BeginChild("##watchleft", ImVec2(0, 0));
    drawTriggers(app, triggers);
    drawProblems(app, problems);
    ImGui::EndChild();

    ImGui::TableSetColumnIndex(1);
    ImGui::BeginChild("##watchright", ImVec2(0, 0));
    drawRunList(app, runs);
    drawTimeline(app, runs);
    ImGui::EndChild();

    ImGui::EndTable();
}

} // namespace sb
