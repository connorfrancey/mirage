// Mirage TAS Studio 2.0 — First-party native mod (mods/mirage-tas).
// Communicates strictly through MirageApi (tas_*, input_*, imgui_context).

#include "merp_view.h"
#include "tas_client.h"

#include "mirage/imgui.hpp"
#include "mirage/mirage.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace
{
    using namespace tas_ui;

    const char *ModeLabel(int mode, bool armed, bool paused)
    {
        if (mode == 0) return "Idle";
        if (armed) return mode == 1 ? "Armed (Record)" : "Armed (Play)";
        if (paused) return mode == 1 ? "Recording (Paused)" : "Playing (Paused)";
        return mode == 1 ? "Recording" : "Playing";
    }

    const char *EventKindLabel(std::uint8_t k)
    {
        switch (k)
        {
            case 0: return "Down";
            case 1: return "Up";
            case 2: return "Repeat";
            case 3: return "DblClick";
            case 255: return "Axis";
            default: return "?";
        }
    }

    class TasStudio final : public mirage::Module
    {
    public:
        TasStudio()
            : Module("TAS Studio", "TAS",
                     "Timeline, input track editor, telemetry graphs, frame inspector, bookmarks and snapshots", 10)
        {
        }

        void OnRender() override
        {
            if (!mirage::UseImGui()) return;

            const TasStatus st = GetStatus();
            const std::uint64_t rev = ReplayRevision();
            if (rev != cachedRev_)
            {
                cachedRev_ = rev;
                const std::string bytes = ReplayGet();
                if (!bytes.empty()) replay_.Parse(bytes);
                else replay_ = {};
                RebuildGraphCache();
            }

            ImGui::SetNextWindowSize({940.f, 620.f}, ImGuiCond_FirstUseEver);
            bool open = true;
            if (!ImGui::Begin("Mirage TAS Studio 2.0", &open))
            {
                ImGui::End();
                if (!open) SetEnabled(false);
                return;
            }

            if (!st.available)
            {
                ImGui::TextColored({1.f, 0.45f, 0.35f, 1.f},
                                   "TAS engine hooks are unavailable (check Mirage.log for missing symbols).");
                ImGui::End();
                if (!open) SetEnabled(false);
                return;
            }

            DrawTransportBar(st);
            ImGui::Separator();
            DrawTimeline(st);
            ImGui::Separator();

            if (ImGui::BeginTabBar("##tas-studio-tabs"))
            {
                if (ImGui::BeginTabItem("Input Editor"))
                {
                    DrawInputEditor(st);
                    ImGui::EndTabItem();
                }
                if (ImGui::BeginTabItem("Telemetry & Graphs"))
                {
                    DrawTelemetry(st);
                    ImGui::EndTabItem();
                }
                if (ImGui::BeginTabItem("Frame Inspector"))
                {
                    DrawInspector(st);
                    ImGui::EndTabItem();
                }
                if (ImGui::BeginTabItem("Files & Settings"))
                {
                    DrawFilesAndSettings(st);
                    ImGui::EndTabItem();
                }
                ImGui::EndTabBar();
            }

            ImGui::End();
            if (!open) SetEnabled(false);
        }

    private:
        void CommitEdit()
        {
            const std::string bytes = replay_.Serialize();
            if (ReplaySet(bytes))
            {
                cachedRev_ = ReplayRevision();
                RebuildGraphCache();
            }
        }

        void RebuildGraphCache()
        {
            horizSpeedGraph_.clear();
            vertSpeedGraph_.clear();
            horizSpeedGraph_.reserve(replay_.sync.size());
            vertSpeedGraph_.reserve(replay_.sync.size());
            for (const auto &s: replay_.sync)
            {
                horizSpeedGraph_.push_back(s.present ? std::sqrt(s.vx * s.vx + s.vy * s.vy) : 0.f);
                vertSpeedGraph_.push_back(s.present ? s.vz : 0.f);
            }
        }

        void DrawTransportBar(const TasStatus &st)
        {
            const ImVec4 badgeColor = st.mode == 1 ? ImVec4{0.95f, 0.25f, 0.25f, 1.f}
                                    : st.mode == 2 ? ImVec4{0.25f, 0.85f, 0.45f, 1.f}
                                                   : ImVec4{0.65f, 0.70f, 0.78f, 1.f};
            ImGui::TextColored(badgeColor, "[%s]", ModeLabel(st.mode, st.armed, st.paused));
            ImGui::SameLine();
            ImGui::Text("Frame %llu / %llu  (%.3fs)",
                        static_cast<unsigned long long>(st.frame),
                        static_cast<unsigned long long>(st.frames),
                        st.time);
            if (st.verified)
            {
                ImGui::SameLine();
                ImGui::TextColored({0.25f, 0.95f, 0.45f, 1.f}, "VERIFIED");
            } else if (st.desyncFrame >= 0)
            {
                ImGui::SameLine();
                ImGui::TextColored({1.f, 0.3f, 0.3f, 1.f}, "DESYNC @%lld",
                                   static_cast<long long>(st.desyncFrame));
            }
            if (!st.message.empty())
            {
                ImGui::SameLine();
                ImGui::TextDisabled("| %s", st.message.c_str());
            }

            if (ImGui::Button("Rec (Now)")) Record(0, "", "", "");
            ImGui::SameLine();
            if (ImGui::Button("Rec (Cmd)")) Record(1, startCmd_, "", "");
            ImGui::SameLine();
            if (ImGui::Button("Play")) Command(MIRAGE_TAS_PLAY);
            ImGui::SameLine();
            if (ImGui::Button(st.paused ? "Resume" : "Pause")) Command(MIRAGE_TAS_TOGGLE_PAUSE);
            ImGui::SameLine();
            if (ImGui::Button("-1F")) Command(MIRAGE_TAS_FRAME_BACK, 1);
            ImGui::SameLine();
            if (ImGui::Button("+1F")) Command(MIRAGE_TAS_ADVANCE, 1);
            ImGui::SameLine();
            if (ImGui::Button("+5F")) Command(MIRAGE_TAS_ADVANCE, 5);
            ImGui::SameLine();
            if (ImGui::Button("Take Over")) Command(MIRAGE_TAS_TAKE_OVER);
            ImGui::SameLine();
            if (ImGui::Button("Rewind")) Command(MIRAGE_TAS_REWIND);
            ImGui::SameLine();
            if (ImGui::Button("Stop")) Command(MIRAGE_TAS_STOP);

            ImGui::SetNextItemWidth(140.f);
            if (ImGui::SliderFloat("Speed", &opt_.speed, 0.f, 4.f, opt_.speed <= 0.01f ? "Max" : "%.2fx"))
                ApplyOptions(opt_);
            ImGui::SameLine();
            ImGui::SetNextItemWidth(100.f);
            if (ImGui::InputFloat("Hz", &opt_.recordHz, 0.f, 0.f, "%.0f"))
            {
                opt_.recordHz = std::clamp(opt_.recordHz, 0.f, 240.f);
                ApplyOptions(opt_);
            }
            ImGui::SameLine();
            ImGui::SetNextItemWidth(220.f);
            ImGui::InputTextWithHint("##startcmd", "Start command (e.g. open edge_p)", startCmd_, sizeof startCmd_);
        }

        void DrawTimeline(const TasStatus &st)
        {
            const std::size_t total = std::max<std::size_t>(1, replay_.frames.size());
            ImGui::SetNextItemWidth(120.f);
            ImGui::SliderFloat("Zoom", &zoom_, 0.5f, 16.f, "%.1fx");
            ImGui::SameLine();
            if (ImGui::Button("Prev BM")) Command(MIRAGE_TAS_GOTO_BOOKMARK, -1);
            ImGui::SameLine();
            if (ImGui::Button("Next BM")) Command(MIRAGE_TAS_GOTO_BOOKMARK, +1);
            ImGui::SameLine();
            if (ImGui::Button("Go To Selected")) Command(MIRAGE_TAS_GOTO, static_cast<int64_t>(selectedFrame_));
            ImGui::SameLine();
            ImGui::TextDisabled("Selected: F%u", selectedFrame_);

            const ImVec2 avail = ImGui::GetContentRegionAvail();
            const float height = 74.f;
            const ImVec2 p0 = ImGui::GetCursorScreenPos();
            const ImVec2 p1{p0.x + std::max(100.f, avail.x), p0.y + height};

            ImDrawList *dl = ImGui::GetWindowDrawList();
            dl->AddRectFilled(p0, p1, IM_COL32(22, 24, 30, 255), 4.f);
            dl->AddRect(p0, p1, IM_COL32(65, 72, 86, 255), 4.f);

            const float width = p1.x - p0.x;
            const float visibleFrames = std::max(10.f, static_cast<float>(total) / zoom_);
            panFrame_ = std::clamp(panFrame_, 0.f, std::max(0.f, static_cast<float>(total) - visibleFrames));

            auto frameToX = [&](float f) { return p0.x + ((f - panFrame_) / visibleFrames) * width; };

            // Input event ticks
            const std::size_t fStart = static_cast<std::size_t>(std::max(0.f, std::floor(panFrame_)));
            const std::size_t fEnd = std::min(replay_.frames.size(), static_cast<std::size_t>(std::ceil(panFrame_ + visibleFrames)));
            for (std::size_t fi = fStart; fi < fEnd; ++fi)
            {
                if (replay_.frames[fi].count == 0) continue;
                const float x = frameToX(static_cast<float>(fi));
                dl->AddLine({x, p0.y + 38.f}, {x, p1.y - 6.f}, IM_COL32(95, 175, 255, 190), 1.5f);
            }

            // Bookmarks (gold) and splits (cyan)
            for (const auto &m: replay_.markers)
            {
                const float x = frameToX(static_cast<float>(m.frame));
                if (x >= p0.x && x <= p1.x)
                    dl->AddLine({x, p0.y + 4.f}, {x, p1.y - 4.f}, IM_COL32(245, 200, 65, 230), 2.f);
            }
            for (const auto &sp: replay_.splits)
            {
                const float x = frameToX(static_cast<float>(sp.frame));
                if (x >= p0.x && x <= p1.x)
                    dl->AddLine({x, p0.y + 4.f}, {x, p1.y - 4.f}, IM_COL32(70, 230, 240, 230), 2.f);
            }

            // Desync marker (red)
            if (st.desyncFrame >= 0)
            {
                const float x = frameToX(static_cast<float>(st.desyncFrame));
                if (x >= p0.x && x <= p1.x)
                    dl->AddLine({x, p0.y + 2.f}, {x, p1.y - 2.f}, IM_COL32(255, 65, 65, 255), 2.5f);
            }

            // Selected frame (white) & live playhead (green)
            const float selX = frameToX(static_cast<float>(selectedFrame_));
            if (selX >= p0.x && selX <= p1.x)
                dl->AddLine({selX, p0.y + 2.f}, {selX, p1.y - 2.f}, IM_COL32(240, 240, 245, 200), 1.5f);

            const float playX = frameToX(static_cast<float>(st.frame));
            if (playX >= p0.x && playX <= p1.x)
                dl->AddLine({playX, p0.y + 2.f}, {playX, p1.y - 2.f}, IM_COL32(65, 240, 120, 255), 2.f);

            ImGui::InvisibleButton("##timeline-canvas", {width, height});
            if (ImGui::IsItemHovered())
            {
                const float wheel = ImGui::GetIO().MouseWheel;
                if (wheel != 0.f) zoom_ = std::clamp(zoom_ * (wheel > 0 ? 1.2f : 0.83f), 0.5f, 16.f);
                if (ImGui::IsMouseDragging(ImGuiMouseButton_Right))
                    panFrame_ -= ImGui::GetIO().MouseDelta.x * (visibleFrames / width);
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseDragging(ImGuiMouseButton_Left))
                {
                    const float rel = std::clamp((ImGui::GetMousePos().x - p0.x) / width, 0.f, 1.f);
                    selectedFrame_ = static_cast<std::uint32_t>(std::clamp(
                        panFrame_ + rel * visibleFrames, 0.f, static_cast<float>(total > 0 ? total - 1 : 0)));
                }
            }
        }

        void DrawInputEditor(const TasStatus &)
        {
            if (ImGui::Button("Undo") && undo_.CanUndo())
            {
                if (undo_.Undo(replay_)) CommitEdit();
            }
            ImGui::SameLine();
            if (ImGui::Button("Redo") && undo_.CanRedo())
            {
                if (undo_.Redo(replay_)) CommitEdit();
            }
            ImGui::SameLine();
            if (ImGui::Button("+1 Blank Frame"))
            {
                undo_.Push(replay_);
                replay_.InsertBlankFrames(selectedFrame_, 1);
                CommitEdit();
            }
            ImGui::SameLine();
            if (ImGui::Button("-1 Frame") && selectedFrame_ < replay_.frames.size())
            {
                undo_.Push(replay_);
                replay_.EraseFrames(selectedFrame_, 1);
                if (selectedFrame_ >= replay_.frames.size() && !replay_.frames.empty())
                    selectedFrame_ = static_cast<std::uint32_t>(replay_.frames.size() - 1);
                CommitEdit();
            }
            ImGui::SameLine();
            if (ImGui::Button("+ Bookmark"))
            {
                undo_.Push(replay_);
                replay_.SetMarker(selectedFrame_, "BM @" + std::to_string(selectedFrame_));
                CommitEdit();
            }
            ImGui::SameLine();
            if (ImGui::Button("+ Split"))
            {
                undo_.Push(replay_);
                replay_.AddSplit(selectedFrame_, "Split @" + std::to_string(selectedFrame_));
                CommitEdit();
            }

            // Add event row
            ImGui::SetNextItemWidth(130.f);
            ImGui::InputTextWithHint("##addkey", "Key (W, SpaceBar...)", addKeyBuf_, sizeof addKeyBuf_);
            ImGui::SameLine();
            ImGui::SetNextItemWidth(90.f);
            const char *kinds[] = {"Down", "Up", "Repeat", "Axis"};
            ImGui::Combo("##addkind", &addKindIdx_, kinds, 4);
            ImGui::SameLine();
            ImGui::SetNextItemWidth(80.f);
            ImGui::InputFloat("Val", &addVal_, 0.f, 0.f, "%.2f");
            ImGui::SameLine();
            if (ImGui::Button("Add Event") && addKeyBuf_[0] != '\0' && selectedFrame_ < replay_.frames.size())
            {
                undo_.Push(replay_);
                MerpEvent ev{};
                ev.name = replay_.NameIndex(addKeyBuf_);
                ev.kind = addKindIdx_ == 3 ? 255 : static_cast<std::uint8_t>(addKindIdx_);
                ev.value = addKindIdx_ == 1 ? 0.f : addVal_;
                replay_.AddEvent(selectedFrame_, ev);
                CommitEdit();
            }

            // Events on selected frame
            if (selectedFrame_ < replay_.frames.size())
            {
                const MerpFrame &fr = replay_.frames[selectedFrame_];
                ImGui::Text("Events on Frame %u (dt = %.5fs, %u event(s)):", selectedFrame_, fr.dt, fr.count);
                if (ImGui::BeginTable("##frame-events", 5, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg))
                {
                    ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, 32.f);
                    ImGui::TableSetupColumn("Key");
                    ImGui::TableSetupColumn("Kind", ImGuiTableColumnFlags_WidthFixed, 75.f);
                    ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthFixed, 90.f);
                    ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthFixed, 70.f);
                    ImGui::TableHeadersRow();
                    for (std::uint32_t j = 0; j < fr.count; ++j)
                    {
                        const MerpEvent &ev = replay_.events[fr.first + j];
                        ImGui::TableNextRow();
                        ImGui::TableNextColumn();
                        ImGui::Text("%u", j);
                        ImGui::TableNextColumn();
                        ImGui::TextUnformatted(replay_.Name(ev.name).c_str());
                        ImGui::TableNextColumn();
                        ImGui::TextUnformatted(EventKindLabel(ev.kind));
                        ImGui::TableNextColumn();
                        ImGui::Text("%.3f", ev.value);
                        ImGui::TableNextColumn();
                        ImGui::PushID(static_cast<int>(j));
                        if (ImGui::SmallButton("Delete"))
                        {
                            undo_.Push(replay_);
                            replay_.EraseEvent(selectedFrame_, j);
                            CommitEdit();
                            ImGui::PopID();
                            break;
                        }
                        ImGui::PopID();
                    }
                    ImGui::EndTable();
                }
            } else
            {
                ImGui::TextDisabled("No frames recorded yet. Press Rec (Now) or Load a .merp/.demo file.");
            }
        }

        void DrawTelemetry(const TasStatus &st)
        {
            const float hSpeed = std::sqrt(st.vx * st.vx + st.vy * st.vy);
            const float speed3d = std::sqrt(st.vx * st.vx + st.vy * st.vy + st.vz * st.vz);
            ImGui::Text("Live Player: pos=(%.2f, %.2f, %.2f)  vel=(%.1f, %.1f, %.1f)  H=%.1f  3D=%.1f  EMovement=%d",
                        st.px, st.py, st.pz, st.vx, st.vy, st.vz, hSpeed, speed3d, st.moveState);

            if (!horizSpeedGraph_.empty())
            {
                const float w = ImGui::GetContentRegionAvail().x;
                ImGui::PlotLines("Horizontal Speed (UU/s)", horizSpeedGraph_.data(),
                                 static_cast<int>(horizSpeedGraph_.size()), 0, nullptr, 0.f, 1200.f, {w, 110.f});
                ImGui::PlotLines("Vertical Velocity (UU/s)", vertSpeedGraph_.data(),
                                 static_cast<int>(vertSpeedGraph_.size()), 0, nullptr, -1000.f, 1000.f, {w, 110.f});
            } else
            {
                ImGui::TextDisabled("Record or load a replay with SYNC data to view speed graphs.");
            }
        }

        void DrawInspector(const TasStatus &st)
        {
            ImGui::Text("Snapshots: %s | Keyframes: %llu | Memory: %.2f MB | Capture: %.2f ms | Restore: %.2f ms",
                        st.snapshots ? "ON" : "OFF",
                        static_cast<unsigned long long>(st.keyframes),
                        static_cast<double>(st.snapshotBytes) / (1024.0 * 1024.0),
                        st.captureMs, st.restoreMs);
            if (st.desyncFrame >= 0)
            {
                ImGui::TextColored({1.f, 0.35f, 0.35f, 1.f}, "First Desync: Frame %lld — %s",
                                   static_cast<long long>(st.desyncFrame), st.desyncInfo.c_str());
            } else
            {
                ImGui::Text("Sync Checked: %llu frames | Corrections: %llu",
                            static_cast<unsigned long long>(st.syncChecked),
                            static_cast<unsigned long long>(st.corrections));
            }

            if (selectedFrame_ < replay_.sync.size())
            {
                const MerpSync &s = replay_.sync[selectedFrame_];
                ImGui::Separator();
                ImGui::Text("Recorded Frame %u State: present=%u move=%u pos=(%.2f, %.2f, %.2f) vel=(%.2f, %.2f, %.2f)",
                            selectedFrame_, s.present, s.state, s.x, s.y, s.z, s.vx, s.vy, s.vz);
            }

            ImGui::Separator();
            if (ImGui::Button("Refresh Preflight")) preflight_ = Preflight();
            for (const auto &iss: preflight_)
            {
                const ImVec4 col = iss.level == 2 ? ImVec4{1.f, 0.35f, 0.35f, 1.f}
                                 : iss.level == 1 ? ImVec4{1.f, 0.8f, 0.3f, 1.f}
                                                  : ImVec4{0.7f, 0.8f, 0.9f, 1.f};
                ImGui::TextColored(col, "• %s", iss.text.c_str());
            }
        }

        void DrawFilesAndSettings(const TasStatus &)
        {
            ImGui::InputTextWithHint("Replay Path", "C:\\path\\to\\run.merp (.json / .demo)", filePath_, sizeof filePath_);
            if (ImGui::Button("Load"))
            {
                std::string err;
                lastFileMsg_ = FileOp(false, filePath_, err) ? "Loaded successfully" : ("Load failed: " + err);
            }
            ImGui::SameLine();
            if (ImGui::Button("Save"))
            {
                std::string err;
                lastFileMsg_ = FileOp(true, filePath_, err) ? "Saved successfully" : ("Save failed: " + err);
            }
            ImGui::SameLine();
            if (ImGui::Button("Clear Replay")) Command(MIRAGE_TAS_CLEAR);
            if (!lastFileMsg_.empty()) ImGui::TextWrapped("%s", lastFileMsg_.c_str());

            ImGui::Separator();
            bool changed = false;
            const char *desyncModes[] = {"Pause", "Correct", "Continue", "Stop"};
            changed |= ImGui::Combo("On Desync", &opt_.onDesync, desyncModes, 4);
            const char *atEndModes[] = {"Stop", "Pause", "Record", "Loop"};
            changed |= ImGui::Combo("At End", &opt_.atEnd, atEndModes, 4);
            const char *deathModes[] = {"Nothing", "Restart", "Rewind"};
            changed |= ImGui::Combo("On Death", &opt_.onDeath, deathModes, 3);
            changed |= ImGui::Checkbox("Enable Tier 1 Snapshots", &opt_.snapshots);
            changed |= ImGui::SliderInt("Keyframe Interval (frames)", &opt_.keyframeInterval, 15, 300);
            changed |= ImGui::SliderInt("Snapshot Budget (MB)", &opt_.snapshotBudgetMB, 16, 512);
            changed |= ImGui::SliderFloat("Rewind Seconds", &opt_.rewindSeconds, 0.5f, 10.f, "%.1f s");
            if (changed) ApplyOptions(opt_);
        }

        TasOptions opt_;
        MerpReplay replay_;
        UndoStack undo_;
        std::uint64_t cachedRev_ = 0;
        std::uint32_t selectedFrame_ = 0;
        float zoom_ = 1.f;
        float panFrame_ = 0.f;
        char startCmd_[256] = "open edge_p";
        char filePath_[512] = "";
        char addKeyBuf_[64] = "SpaceBar";
        int addKindIdx_ = 0;
        float addVal_ = 1.f;
        std::string lastFileMsg_;
        std::vector<PreflightIssue> preflight_;
        std::vector<float> horizSpeedGraph_;
        std::vector<float> vertSpeedGraph_;
    };
    MIRAGE_MODULE(TasStudio)

    class TasInputOverlay final : public mirage::Module
    {
    public:
        TasInputOverlay()
            : Module("TAS Input Overlay", "TAS",
                     "Real-time keyboard, mouse and KPS overlay showing exact inputs delivered to the engine", 11)
        {
        }

        void OnRender() override
        {
            if (!mirage::UseImGui()) return;
            ImGui::SetNextWindowBgAlpha(0.55f);
            ImGui::SetNextWindowSize({230.f, 125.f}, ImGuiCond_FirstUseEver);
            constexpr ImGuiWindowFlags kFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoFocusOnAppearing;
            if (!ImGui::Begin("##tas-input-overlay", nullptr, kFlags))
            {
                ImGui::End();
                return;
            }

            auto drawKey = [](const char *label, const char *engineKey, ImVec2 size = {36.f, 28.f})
            {
                MirageKeyState ks{sizeof(MirageKeyState), 0, 0, -1.0, -1.0};
                const bool held = MIRAGE_API_HAS(&mirage::Api(), input_key_state) &&
                                  mirage::Api().input_key_state(engineKey, &ks) != 0 && ks.held != 0;
                const ImVec4 col = held ? ImVec4{0.20f, 0.78f, 0.42f, 0.95f} : ImVec4{0.18f, 0.20f, 0.25f, 0.85f};
                ImGui::PushStyleColor(ImGuiCol_Button, col);
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, col);
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, col);
                ImGui::Button(label, size);
                ImGui::PopStyleColor(3);
            };

            ImGui::Dummy({40.f, 0.f});
            ImGui::SameLine();
            drawKey("W", "W");
            ImGui::SameLine();
            drawKey("LMB", "LeftMouseButton", {44.f, 28.f});
            ImGui::SameLine();
            drawKey("RMB", "RightMouseButton", {44.f, 28.f});

            drawKey("A", "A");
            ImGui::SameLine();
            drawKey("S", "S");
            ImGui::SameLine();
            drawKey("D", "D");
            ImGui::SameLine();
            drawKey("SHFT", "LeftShift", {48.f, 28.f});

            drawKey("CTRL", "LeftControl", {48.f, 28.f});
            ImGui::SameLine();
            drawKey("SPACE", "SpaceBar", {96.f, 28.f});

            float mx = 0.f, my = 0.f;
            int32_t kps = 0;
            if (MIRAGE_API_HAS(&mirage::Api(), input_mouse)) mirage::Api().input_mouse(0.05f, &mx, &my);
            if (MIRAGE_API_HAS(&mirage::Api(), input_kps)) kps = mirage::Api().input_kps();
            ImGui::Text("Mouse: %+.0f, %+.0f  |  KPS: %d", mx, my, kps);

            ImGui::End();
        }
    };
    MIRAGE_MODULE(TasInputOverlay)
} // namespace

MIRAGE_MOD()
