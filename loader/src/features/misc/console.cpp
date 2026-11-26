// The in-game client for the live Lua session. The render thread owns the editor and history, and submits chunks
// to the same game-thread evaluator used by the optional Windows pipe.

#include "core/module.h"
#include "core/setting.h"
#include "features/misc/repl_pipe.h"
#include "game/game.h"
#include "gui.h"
#include "runtime/lua/repl.h"
#include "theme.h"

#include <imgui.h>
#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <cstdio>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace
{
	struct Line
	{
		std::string text;
		int kind = 0;			// 0 input, 1 value, 2 printed, 3 error
	};

	class Console final : public Module
	{
	public:
		Console() : Module("Console", "Misc", "Live Lua expressions and reversible property edits", 2) {}

		void OnDisable() override
		{
			++state_->generation;
			pipe_.SetEnabled(false);
			if (game::IsGameThread()) mirage::repl::Close();
			else game::RunOnGameThread(&mirage::repl::Close);
		}

		void OnRender() override
		{
			if (!gui::visible) return;
			theme::Begin();
			ImGui::SetNextWindowPos({340.f, 160.f}, ImGuiCond_FirstUseEver);
			ImGui::SetNextWindowSize({640.f, 380.f}, ImGuiCond_FirstUseEver);
			ImGui::SetNextWindowSizeConstraints({360.f, 200.f}, {FLT_MAX, FLT_MAX});
			bool open = true;
			if (ImGui::Begin("Console", &open, ImGuiWindowFlags_NoCollapse)) Draw();
			ImGui::End();
			theme::End();
			if (!open) SetEnabled(false);
		}

	private:
		void Draw()
		{
			pipe_.SetEnabled(allowPipe_.Get());
			if (pipe_.Listening()) ImGui::TextDisabled("External REPL ready (PID %lu)", GetCurrentProcessId());
			else ImGui::TextDisabled("Local Lua session");
			ImGui::SameLine();
			if (ImGui::SmallButton("Clear")) {
				std::lock_guard lock(state_->lock);
				state_->lines.clear();
			}
			const float editor = ImGui::GetTextLineHeightWithSpacing() * 4.f;
			const float input = editor + ImGui::GetFrameHeightWithSpacing();
			ImGui::BeginChild("##out", {0.f, -input}, ImGuiChildFlags_Borders);
			{
				std::lock_guard lock(state_->lock);
				static const ImVec4 kColors[] = {{0.6f, 0.75f, 0.9f, 1.f}, {0.9f, 0.9f, 0.9f, 1.f}, {0.7f, 0.7f, 0.7f, 1.f}, {0.95f, 0.45f, 0.4f, 1.f}};
				for (const Line& l : state_->lines) {
					ImGui::PushStyleColor(ImGuiCol_Text, kColors[l.kind]);
					ImGui::TextWrapped("%s%s", l.kind == 0 ? "> " : "", l.text.c_str());
					ImGui::PopStyleColor();
				}
				if (state_->added) {
					ImGui::SetScrollHereY(1.f);
					state_->added = false;
				}
			}
			ImGui::EndChild();
			const bool submit = ImGui::InputTextMultiline("##line", buffer_, sizeof buffer_, {-FLT_MIN, editor},
				ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CtrlEnterForNewLine);
			const bool run = ImGui::Button("Run") || submit;
			ImGui::SameLine();
			if (ImGui::Button("Older")) History(-1);
			ImGui::SameLine();
			if (ImGui::Button("Newer")) History(1);
			ImGui::SameLine();
			if (ImGui::Button("Revert")) Submit(":revert");
			ImGui::SameLine();
			if (ImGui::Button("Revert all")) Submit(":revert all");
			if (run && buffer_[0]) {
				Submit(buffer_);
				history_.push_back(buffer_);
				if (history_.size() > 200) history_.erase(history_.begin());
				historyAt_ = -1;
				buffer_[0] = '\0';
			}
		}

		// The line runs on the game thread; its result comes back into the scrollback
		void Submit(const std::string& code)
		{
			{
				std::lock_guard lock(state_->lock);
				Add(*state_, code, 0);
			}
			game::RunOnGameThread([state = state_, code, generation = state_->generation.load()] {
				if (generation != state->generation.load()) return;
				const auto r = mirage::repl::Evaluate(code);
				std::lock_guard lock(state->lock);
				std::size_t from = 0;
				while (from < r.printed.size()) {
					const std::size_t end = r.printed.find('\n', from);
					Add(*state, r.printed.substr(from, end - from), 2);
					from = end == std::string::npos ? r.printed.size() : end + 1;
				}
				if (!r.ok) Add(*state, r.error, 3);
				else if (!r.value.empty()) Add(*state, r.value, 1);
			});
		}

		void History(int direction)
		{
			if (history_.empty()) return;
			const int n = static_cast<int>(history_.size());
			if (direction < 0) historyAt_ = historyAt_ < 0 ? n - 1 : std::max(0, historyAt_ - 1);
			else historyAt_ = historyAt_ < 0 || historyAt_ >= n - 1 ? -1 : historyAt_ + 1;
			std::snprintf(buffer_, sizeof buffer_, "%s", historyAt_ < 0 ? "" : history_[static_cast<std::size_t>(historyAt_)].c_str());
		}

		struct State
		{
			std::mutex lock;
			std::deque<Line> lines;
			bool added = false;
			std::atomic<unsigned> generation{0};
		};
		static void Add(State& s, std::string text, int kind)
		{
			s.lines.push_back({std::move(text), kind});
			while (s.lines.size() > 1000) s.lines.pop_front();
			s.added = true;
		}

		std::shared_ptr<State> state_ = std::make_shared<State>();	// Shared with lines still running when the menu closes
		ctl::Checkbox allowPipe_{this, "Allow local REPL", false, "Enable mirage repl for this Windows account while Console is enabled"};
		mirage::repl::PipeServer pipe_;
		char buffer_[8193]{};
		std::vector<std::string> history_;
		int historyAt_ = -1;
	};
	MEM_MODULE(Console)
}
