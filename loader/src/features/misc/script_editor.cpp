// The in-game script editor (Mirage step 27; see script_editor.h), on ImGuiColorTextEdit (goossens' fork): Lua
// highlighting, line numbers, find and replace (Ctrl+F), JetBrains Mono Nerd Font, ImGui's clipboard (the system's).
// Also: atomic save, unsaved-changes guard, external-change detection, live syntax check, output panel,
// go to line / symbol, find in files, run file, zoom, status bar.

#include "features/misc/script_editor.h"

#include "core/module.h"
#include "font.h"
#include "game/game.h"
#include "gui.h"
#include "paths.h"
#include "runtime/mods/mods.h"
#include "theme.h"

#include <IconsFontAwesome6.h>
#include <imgui.h>
#include <spdlog/spdlog.h>
#include <TextEditor.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cfloat>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

namespace fs = std::filesystem;

namespace cfg
{
	constexpr float kFontSize = 15.f;
	constexpr float kFontMin = 9.f, kFontMax = 32.f;
	constexpr std::size_t kStatusMax = 160;		// Status text is cut to this
	constexpr double kDiskPollSec = 0.5;		// How often the open file's timestamp is checked
	constexpr double kLintDelaySec = 0.6;		// Pause after the last edit before the syntax check
	constexpr std::size_t kSearchMax = 200;		// Find in files stops here
	constexpr std::size_t kLogMax = 200;		// Output panel lines kept
	constexpr float kConsoleHeight = 110.f;

	struct Settings								// View menu defaults
	{
		bool whitespace = false, lineNumbers = true, minimap = true, autoIndent = true, pairs = true, console = true;
		int tabSize = 4;
	};
}

namespace
{
	enum class Kind { Info, Ok, Err };
	enum class Want { None, Line, Symbols, Files };
	struct LogLine { Kind kind; std::string text; };
	struct Hit { std::string file; int line; std::string text; };
	struct Symbol { std::string name; int line; };

	std::recursive_mutex g_lock;
	std::unique_ptr<TextEditor> g_editor;		// The open file's text (made with the first file)
	int g_markedLine = 0;						// The error's line (1-based) the editor marks, 0 none, -1 to place again
	std::string g_markedMsg;
	std::string g_mod, g_file;					// What is open ("" none)
	fs::path g_path;
	std::string g_saved;						// The text as it is on disk
	std::string g_status;
	std::atomic<unsigned long long> g_frames{0};

	std::atomic<bool> g_dirty{false};			// Buffer differs from disk (refreshed on edits only)
	bool g_externalChange = false;				// Disk changed while the buffer had unsaved edits
	fs::file_time_type g_diskTime;

	bool g_openPopup = false;
	std::string g_pendingMod, g_pendingFile;	// Open waiting on the unsaved-changes popup
	int g_pendingLine = 0;

	cfg::Settings g_set;
	float g_fontSize = cfg::kFontSize;
	Want g_want = Want::None;					// Popup asked for (opened in Draw's ID scope)

	std::deque<LogLine> g_log;
	bool g_logScroll = false;

	// Live syntax check
	bool g_lintPending = false, g_lintBusy = false;
	double g_lintAt = 0;
	int g_lintLine = 0;
	std::string g_lintMsg;
	unsigned g_lintGen = 0;						// Bumped when the file changes under a running check

	// Find in files
	std::vector<Hit> g_hits;
	char g_query[128] = {};

	// ---------------------------------------------------------------------------------------------------------------

	fs::path DirOf(const std::string& modId)
	{
		for (const auto& m : mirage::mods::List())
			if (m.id == modId && m.loaded) return m.dir;
		return {};
	}
	std::string ProblemOf(const std::string& modId)
	{
		for (const auto& m : mirage::mods::List())
			if (m.id == modId) return m.problem;
		return {};
	}
	// "main.lua: main.lua:12: unexpected symbol near 'x'" -> 12 when it names `file`
	int LineIn(const std::string& problem, const std::string& file)
	{
		const std::string name = fs::path(file).filename().string() + ":";
		for (auto at = problem.find(name); at != std::string::npos; at = problem.find(name, at + 1)) {
			const std::size_t digits = at + name.size();
			if (digits < problem.size() && std::isdigit(static_cast<unsigned char>(problem[digits]))) return std::atoi(problem.c_str() + digits);
		}
		return 0;
	}

	std::string BufferText() { return g_editor ? g_editor->GetText() : std::string(); }

	bool ReadFile(const fs::path& path, std::string& out)
	{
		std::ifstream in(path, std::ios::binary);
		if (!in) return false;
		std::stringstream text;
		text << in.rdbuf();
		out = text.str();
		return true;
	}

	// Status line (cut) and Output panel (whole). Caller holds g_lock.
	void SetStatus(std::string s, Kind k = Kind::Info)
	{
		g_log.push_back({k, s});
		if (g_log.size() > cfg::kLogMax) g_log.pop_front();
		g_logScroll = true;
		if (s.size() > cfg::kStatusMax) s = s.substr(0, cfg::kStatusMax) + "...";
		g_status = std::move(s);
	}

	std::string Trim(const std::string& s)
	{
		const auto a = s.find_first_not_of(" \t\r\n");
		return a == std::string::npos ? std::string() : s.substr(a, s.find_last_not_of(" \t\r\n") - a + 1);
	}

	bool ContainsNoCase(const std::string& hay, const char* needle)
	{
		if (!*needle) return true;
		const std::string n = needle;
		return std::search(hay.begin(), hay.end(), n.begin(), n.end(),
						   [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); }) != hay.end();
	}

	void GotoLine(int line)		// 1-based. Caller holds g_lock.
	{
		if (!g_editor) return;
		line = std::clamp(line, 1, std::max(1, static_cast<int>(g_editor->GetLineCount())));
		g_editor->SelectLine(line - 1);
		g_editor->ScrollToLine(line - 1, TextEditor::Scroll::alignMiddle);
	}

	void ApplySettings()
	{
		if (!g_editor) return;
		g_editor->SetShowWhitespacesEnabled(g_set.whitespace);
		g_editor->SetShowLineNumbersEnabled(g_set.lineNumbers);
		g_editor->SetShowScrollbarMiniMapEnabled(g_set.minimap);
		g_editor->SetAutoIndentEnabled(g_set.autoIndent);
		g_editor->SetCompletePairedGlyphs(g_set.pairs);
		g_editor->SetTabSize(g_set.tabSize);
	}

	// Disk -> buffer (and `path` becomes the open path). Caller holds g_lock.
	bool LoadFromDisk(const fs::path& path)
	{
		std::string text;
		if (!ReadFile(path, text)) return false;
		g_path = path;
		g_editor->SetText(text);
		g_editor->ClearMarkers();
		g_markedLine = 0;
		g_markedMsg.clear();
		g_lintLine = 0; g_lintMsg.clear(); g_lintPending = false; ++g_lintGen;
		g_saved = BufferText();		// As the editor gives it back, so "unsaved" means edited
		g_dirty = false;
		g_externalChange = false;
		std::error_code ec;
		g_diskTime = fs::last_write_time(g_path, ec);
		return true;
	}

	// Silently reloads a clean buffer when the file changes on disk, flags a dirty one. Caller holds g_lock.
	void PollDisk()
	{
		static double next = 0;
		const double now = ImGui::GetTime();
		if (now < next) return;
		next = now + cfg::kDiskPollSec;
		std::error_code ec;
		const auto t = fs::last_write_time(g_path, ec);
		if (ec || t == g_diskTime) return;
		if (g_dirty) { g_diskTime = t; g_externalChange = true; }
		else if (LoadFromDisk(g_path)) SetStatus("reloaded: file changed on disk");
	}

	// The error marked on its line (its number and text in red, the message as their tooltip), or no mark
	void MarkError(int line, const std::string& problem)
	{
		if (!g_editor || (line == g_markedLine && problem == g_markedMsg)) return;
		g_editor->ClearMarkers();
		g_markedLine = line;
		g_markedMsg = problem;
		if (line <= 0 || static_cast<std::size_t>(line) > g_editor->GetLineCount()) return;
		g_editor->AddMarker(static_cast<std::size_t>(line - 1), IM_COL32(255, 90, 90, 255), IM_COL32(120, 30, 30, 160), problem, problem);
	}

	// ---- Symbols: `function a.b:c(`, `local function f(`, `name = function(` ----
	std::vector<Symbol> FindSymbols(const std::string& text)
	{
		std::vector<Symbol> out;
		std::istringstream in(text);
		std::string ln;
		for (int n = 1; std::getline(in, ln); ++n) {
			std::string s = Trim(ln), name;
			if (s.rfind("local ", 0) == 0) s.erase(0, 6);
			if (s.rfind("function ", 0) == 0) {
				const auto p = s.find('(');
				name = Trim(s.substr(9, p == std::string::npos ? std::string::npos : p - 9));
			} else if (const auto eq = s.find('='); eq != std::string::npos && eq + 1 < s.size() && s[eq + 1] != '=') {
				if (s.find_first_not_of(" \t", eq + 1) == s.find("function", eq)) name = Trim(s.substr(0, eq));
			}
			if (!name.empty() && name.find_first_of(" \t,") == std::string::npos) out.push_back({name, n});
		}
		return out;
	}

	// ---- Find in files (this mod; the open file is searched as edited). Caller holds g_lock. ----
	void SearchFiles()
	{
		g_hits.clear();
		if (!g_query[0]) return;
		for (const auto& f : script_editor::Files(g_mod)) {
			std::string text;
			if (f == g_file) text = BufferText();
			else if (!ReadFile(DirOf(g_mod) / fs::path(f), text)) continue;
			std::istringstream in(text);
			std::string ln;
			for (int n = 1; std::getline(in, ln); ++n) {
				if (!ContainsNoCase(ln, g_query)) continue;
				g_hits.push_back({f, n, Trim(ln).substr(0, 120)});
				if (g_hits.size() >= cfg::kSearchMax) return;
			}
		}
	}

	// ---- Live syntax check: load() compiles in the mod's state without running anything ----
	std::string LongString(const std::string& s)
	{
		std::string eq;
		while (s.find("]" + eq + "]") != std::string::npos) eq += '=';
		return "[" + eq + "[\n" + s + "\n]" + eq + "]";		// Lua skips the first newline, so line numbers match
	}

	void PumpLint()		// Caller holds g_lock
	{
		if (!g_lintPending || g_lintBusy || ImGui::GetTime() < g_lintAt) return;
		g_lintPending = false;
		g_lintBusy = true;
		std::string code = "return select(2, (load or loadstring)(" + LongString(BufferText()) + ", '=lint')) or ''";
		game::RunOnGameThread([mod = g_mod, gen = g_lintGen, code = std::move(code)] {
			const auto r = mirage::mods::Eval(mod, code);
			int line = 0;
			std::string msg;
			if (r.ok)
				if (const auto at = r.value.find("lint:"); at != std::string::npos) {
					msg = r.value.substr(at + 5);
					while (!msg.empty() && (msg.back() == '"' || msg.back() == '\'' || std::isspace(static_cast<unsigned char>(msg.back())))) msg.pop_back();
					line = std::max(1, std::atoi(msg.c_str()));
				}
			std::lock_guard lock(g_lock);
			g_lintBusy = false;
			if (gen != g_lintGen) return;		// File changed under it
			g_lintLine = line;
			g_lintMsg = msg;
		});
	}

	// ---------------------------------------------------------------------------------------------------------------

	class ScriptEditor final : public Module
	{
	public:
		ScriptEditor() : Module("Script Editor", "Misc", "Edit a mod's Lua files in the game: saved files hot reload, errors marked, selections run", 4) {}

		void OnRender() override
		{
			if (!gui::visible) return;
			++g_frames;
			theme::Begin();
			ImGui::SetNextWindowPos({300.f, 100.f}, ImGuiCond_FirstUseEver);
			ImGui::SetNextWindowSize({820.f, 560.f}, ImGuiCond_FirstUseEver);
			ImGui::SetNextWindowSizeConstraints({420.f, 240.f}, {FLT_MAX, FLT_MAX});
			bool open = true;
			const bool dirty = g_dirty.load();
			if (ImGui::Begin(dirty ? "Script Editor *###ScriptEditor" : "Script Editor###ScriptEditor", &open,
							 ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_MenuBar | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
				Draw();
			ImGui::End();
			theme::End();
			if (!open) SetEnabled(false);
		}

	private:
		void Draw()
		{
			std::lock_guard lock(g_lock);
			DrawMenuBar();
			DrawUnsavedPopup();
			if (g_file.empty() || !g_editor) {
				ImGui::TextDisabled("Open a mod's Lua file from the menu above");
				return;
			}

			// ---- Shortcuts ----
			const ImGuiIO& io = ImGui::GetIO();
			const bool focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
			if (focused) {
				if (io.KeyCtrl) {
					if (ImGui::IsKeyPressed(ImGuiKey_S, false)) script_editor::Save();
					if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)) RunSelection();
					if (!io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_L, false)) g_want = Want::Line;
					if (io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_O, false)) g_want = Want::Symbols;
					if (io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_H, false)) g_want = Want::Files;
					if (ImGui::IsKeyPressed(ImGuiKey_0, false)) g_fontSize = cfg::kFontSize;
				}
				if (ImGui::IsKeyPressed(ImGuiKey_F5, false)) RunCode(BufferText());
			}
			if (io.KeyCtrl && io.MouseWheel != 0.f && ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows))
				g_fontSize = std::clamp(g_fontSize + io.MouseWheel, cfg::kFontMin, cfg::kFontMax);

			switch (g_want) {		// Opened here, not in the menu, so the popup's ID matches its Begin
				case Want::Line: ImGui::OpenPopup("Go to line"); break;
				case Want::Symbols: ImGui::OpenPopup("Go to symbol"); break;
				case Want::Files: ImGui::OpenPopup("Find in files"); break;
				default: break;
			}
			g_want = Want::None;
			DrawGotoPopup();
			DrawSymbolsPopup();
			DrawFilesPopup();

			// ---- Disk changes ----
			PollDisk();
			if (g_externalChange) {
				ImGui::TextColored({1.f, 0.75f, 0.3f, 1.f}, ICON_FA_TRIANGLE_EXCLAMATION " Changed on disk.");
				ImGui::SameLine();
				if (ImGui::SmallButton("Reload (discard mine)")) { LoadFromDisk(g_path); SetStatus("reloaded"); }
				ImGui::SameLine();
				if (ImGui::SmallButton("Keep mine")) g_externalChange = false;
			}

			// ---- Error mark: a dirty buffer shows the live check, a clean one the mod's load error ----
			const int line = g_dirty ? g_lintLine : script_editor::ErrorLine();
			MarkError(line, g_dirty ? g_lintMsg : (line ? ProblemOf(g_mod) : std::string()));

			ImGui::TextDisabled("%s / %s", g_mod.c_str(), g_file.c_str());
			if (!g_status.empty()) {
				ImGui::SameLine();
				ImGui::TextUnformatted(g_status.c_str());
			}

			// ---- The editor fills the rest of the window (less the Output panel and the status bar), in JetBrains Mono
			// (or the console's monospace font). Ctrl+Enter is Run selection here, the editor's "insert a line below":
			// read-only while it is held, the editor leaves it be. ----
			const bool runKey = io.KeyCtrl && (ImGui::IsKeyDown(ImGuiKey_Enter) || ImGui::IsKeyDown(ImGuiKey_KeypadEnter));
			g_editor->SetReadOnlyEnabled(runKey);
			ImVec2 size = ImGui::GetContentRegionAvail();
			size.y = std::max(60.f, size.y - ImGui::GetFrameHeightWithSpacing() - (g_set.console ? cfg::kConsoleHeight + ImGui::GetStyle().ItemSpacing.y : 0.f));
			ImFont* mono = font::Editor();
			if (mono) ImGui::PushFont(mono, g_fontSize);
			const bool changed = g_editor->Render("##script", size);		// True when the document changed (typing, undo, redo)
			if (mono) ImGui::PopFont();
			g_editor->SetReadOnlyEnabled(false);
			if (changed) {
				g_dirty = BufferText() != g_saved;
				g_lintPending = true;
				g_lintAt = ImGui::GetTime() + cfg::kLintDelaySec;
			}
			PumpLint();

			DrawConsole();
			DrawStatusBar();
		}

		void DrawMenuBar()
		{
			if (!ImGui::BeginMenuBar()) return;
			if (ImGui::BeginMenu(ICON_FA_FOLDER_OPEN " Open")) {
				for (const auto& m : mirage::mods::List()) {
					if (!m.loaded) continue;
					const auto files = script_editor::Files(m.id);
					if (files.empty()) continue;
					if (ImGui::BeginMenu(m.id.c_str())) {
						for (const auto& f : files)
							if (ImGui::MenuItem(f.c_str())) RequestOpen(m.id, f);
						ImGui::EndMenu();
					}
				}
				ImGui::EndMenu();
			}
			ImGui::BeginDisabled(g_file.empty());
			if (ImGui::MenuItem(ICON_FA_FLOPPY_DISK " Save", "Ctrl+S")) script_editor::Save();
			if (ImGui::MenuItem(ICON_FA_PLAY " Run selection", "Ctrl+Enter")) RunSelection();
			if (ImGui::MenuItem("Run file", "F5")) RunCode(BufferText());
			if (ImGui::MenuItem(ICON_FA_MAGNIFYING_GLASS " Find", "Ctrl+F") && g_editor) g_editor->OpenFindReplaceWindow();
			if (ImGui::BeginMenu("Edit")) {
				if (ImGui::MenuItem("Undo", "Ctrl+Z", false, g_editor && g_editor->CanUndo())) g_editor->Undo();
				if (ImGui::MenuItem("Redo", "Ctrl+Y", false, g_editor && g_editor->CanRedo())) g_editor->Redo();
				ImGui::Separator();
				if (ImGui::MenuItem("Go to line...", "Ctrl+L")) g_want = Want::Line;
				if (ImGui::MenuItem("Go to symbol...", "Ctrl+Shift+O")) g_want = Want::Symbols;
				if (ImGui::MenuItem("Find in files...", "Ctrl+Shift+H")) g_want = Want::Files;
				ImGui::EndMenu();
			}
			ImGui::EndDisabled();
			if (ImGui::BeginMenu("View")) {
				bool changed = false;
				changed |= ImGui::MenuItem("Whitespace", nullptr, &g_set.whitespace);
				changed |= ImGui::MenuItem("Line numbers", nullptr, &g_set.lineNumbers);
				changed |= ImGui::MenuItem("Minimap", nullptr, &g_set.minimap);
				changed |= ImGui::MenuItem("Auto indent", nullptr, &g_set.autoIndent);
				changed |= ImGui::MenuItem("Auto close brackets", nullptr, &g_set.pairs);
				ImGui::MenuItem("Output panel", nullptr, &g_set.console);
				if (ImGui::BeginMenu("Tab size")) {
					for (int n : {2, 4, 8})
						if (ImGui::MenuItem(std::to_string(n).c_str(), nullptr, g_set.tabSize == n)) { g_set.tabSize = n; changed = true; }
					ImGui::EndMenu();
				}
				if (ImGui::MenuItem("Reset zoom", "Ctrl+0")) g_fontSize = cfg::kFontSize;
				if (changed) ApplySettings();
				ImGui::EndMenu();
			}
			ImGui::EndMenuBar();
		}

		void DrawConsole()
		{
			if (!g_set.console) return;
			ImGui::BeginChild("##console", {0.f, cfg::kConsoleHeight}, ImGuiChildFlags_Borders);
			if (ImGui::SmallButton("Clear")) g_log.clear();
			ImGui::SameLine();
			ImGui::TextDisabled("Output");
			ImGui::Separator();
			ImGui::BeginChild("##log", {0.f, 0.f});
			ImGui::PushTextWrapPos(0.f);
			for (const auto& l : g_log) {
				const ImVec4 col = l.kind == Kind::Ok ? ImVec4(0.45f, 0.9f, 0.5f, 1.f)
								 : l.kind == Kind::Err ? ImVec4(1.f, 0.4f, 0.4f, 1.f)
								 : ImGui::GetStyleColorVec4(ImGuiCol_Text);
				ImGui::TextColored(col, "%s", l.text.c_str());
			}
			ImGui::PopTextWrapPos();
			if (g_logScroll) { ImGui::SetScrollHereY(1.f); g_logScroll = false; }
			ImGui::EndChild();
			ImGui::EndChild();
		}

		void DrawStatusBar()
		{
			const auto cur = g_editor->GetMainCursorPosition();
			const auto vis = g_editor->DocPos2VisPos(cur);		// Column counts tabs at their width
			ImGui::TextDisabled("Ln %d, Col %d   %d lines   Lua   Tab %d   %d%%", static_cast<int>(cur.line) + 1, static_cast<int>(vis.column) + 1,
								static_cast<int>(g_editor->GetLineCount()), g_set.tabSize, static_cast<int>(g_fontSize / cfg::kFontSize * 100.f));
			if (g_dirty && g_lintLine > 0) {
				ImGui::SameLine();
				ImGui::TextColored({1.f, 0.4f, 0.4f, 1.f}, "syntax error");
				if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", g_lintMsg.c_str());
			}
		}

		// ---- Opening ----
		static void RequestOpen(const std::string& mod, const std::string& file, int line = 0)
		{
			if (mod == g_mod && file == g_file) { if (line) GotoLine(line); return; }		// Never reload what's open
			if (g_dirty) { g_pendingMod = mod; g_pendingFile = file; g_pendingLine = line; g_openPopup = true; return; }
			script_editor::Open(mod, file);
			if (line) GotoLine(line);
		}

		static void OpenPending()
		{
			script_editor::Open(g_pendingMod, g_pendingFile);
			if (g_pendingLine) GotoLine(g_pendingLine);
		}

		static void DrawUnsavedPopup()
		{
			if (g_openPopup) { ImGui::OpenPopup("Unsaved changes"); g_openPopup = false; }
			if (!ImGui::BeginPopupModal("Unsaved changes", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
			ImGui::Text("%s has unsaved edits.", g_file.c_str());
			if (ImGui::Button("Save and open")) { if (script_editor::Save()) OpenPending(); ImGui::CloseCurrentPopup(); }
			ImGui::SameLine();
			if (ImGui::Button("Discard")) { OpenPending(); ImGui::CloseCurrentPopup(); }
			ImGui::SameLine();
			if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
			ImGui::EndPopup();
		}

		// ---- Navigation popups ----
		static void CenterNext()
		{
			const ImVec2 p = ImGui::GetWindowPos(), s = ImGui::GetWindowSize();
			ImGui::SetNextWindowPos({p.x + s.x * 0.5f, p.y + s.y * 0.4f}, ImGuiCond_Appearing, {0.5f, 0.5f});
		}

		static void DrawGotoPopup()
		{
			CenterNext();
			if (!ImGui::BeginPopup("Go to line")) return;
			static int line = 1;
			if (ImGui::IsWindowAppearing()) {
				line = static_cast<int>(g_editor->GetMainCursorPosition().line) + 1;
				ImGui::SetKeyboardFocusHere();
			}
			ImGui::TextDisabled("Line (1-%d)", static_cast<int>(g_editor->GetLineCount()));
			if (ImGui::InputInt("##line", &line, 0, 0, ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll)) {
				GotoLine(line);
				ImGui::CloseCurrentPopup();
			}
			ImGui::EndPopup();
		}

		static void DrawSymbolsPopup()
		{
			CenterNext();
			if (!ImGui::BeginPopup("Go to symbol")) return;
			static std::vector<Symbol> syms;
			static char filter[64];
			if (ImGui::IsWindowAppearing()) {
				syms = FindSymbols(BufferText());
				filter[0] = 0;
				ImGui::SetKeyboardFocusHere();
			}
			const bool enter = ImGui::InputTextWithHint("##filter", "Go to symbol", filter, sizeof filter, ImGuiInputTextFlags_EnterReturnsTrue);
			ImGui::BeginChild("##syms", {360.f, 220.f}, ImGuiChildFlags_Borders);
			bool first = true;
			for (const auto& s : syms) {
				if (!ContainsNoCase(s.name, filter)) continue;
				ImGui::PushID(s.line);
				const bool pick = ImGui::Selectable(s.name.c_str());
				ImGui::SameLine(300.f);
				ImGui::TextDisabled(":%d", s.line);
				ImGui::PopID();
				if (pick || (enter && first)) { GotoLine(s.line); ImGui::CloseCurrentPopup(); break; }
				first = false;
			}
			ImGui::EndChild();
			ImGui::EndPopup();
		}

		static void DrawFilesPopup()
		{
			CenterNext();
			ImGui::SetNextWindowSize({560.f, 340.f}, ImGuiCond_Appearing);
			if (!ImGui::BeginPopup("Find in files")) return;
			if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
			bool go = ImGui::InputTextWithHint("##q", "Search this mod's Lua files", g_query, sizeof g_query, ImGuiInputTextFlags_EnterReturnsTrue);
			ImGui::SameLine();
			go |= ImGui::Button("Search");
			if (go) SearchFiles();
			ImGui::TextDisabled("%zu result(s)%s", g_hits.size(), g_hits.size() >= cfg::kSearchMax ? " (capped)" : "");
			ImGui::BeginChild("##hits", {0.f, 0.f}, ImGuiChildFlags_Borders);
			for (std::size_t i = 0; i < g_hits.size(); ++i) {
				const auto& h = g_hits[i];
				char label[256];
				std::snprintf(label, sizeof label, "%s:%d   %s", h.file.c_str(), h.line, h.text.c_str());
				ImGui::PushID(static_cast<int>(i));
				const bool pick = ImGui::Selectable(label);
				ImGui::PopID();
				if (pick) { RequestOpen(g_mod, h.file, h.line); ImGui::CloseCurrentPopup(); break; }
			}
			ImGui::EndChild();
			ImGui::EndPopup();
		}

		// ---- Running: the selection (or the line the cursor is on), or the whole file, in the mod's state through
		// the REPL; the answer in the status and the Output panel ----
		static void RunSelection()
		{
			if (!g_editor) return;
			RunCode(g_editor->MainCursorHasSelection() ? g_editor->GetSectionText(g_editor->GetMainCursorSelection())
													   : g_editor->GetLineText(g_editor->GetMainCursorPosition().line));
		}

		static void RunCode(std::string code)
		{
			if (code.find_first_not_of(" \t\r\n") == std::string::npos) return;
			std::string head = code.substr(0, code.find('\n'));
			if (head.size() > 80) head = head.substr(0, 80) + "...";
			SetStatus("> " + head);
			game::RunOnGameThread([mod = g_mod, code = std::move(code)] {
				const auto r = mirage::mods::Eval(mod, code);
				std::string text = r.ok ? (r.value.empty() ? std::string("ran") : "= " + r.value) : "error: " + r.error;
				if (!r.printed.empty()) {
					std::string p = r.printed;
					if (p.back() == '\n') p.pop_back();
					text += "  (printed: " + p + ")";
				}
				const Kind kind = r.ok ? Kind::Ok : Kind::Err;
				std::lock_guard lock(g_lock);
				SetStatus(std::move(text), kind);
			});
		}
	};
	MEM_MODULE(ScriptEditor)
}

namespace script_editor
{
	std::vector<std::string> Files(const std::string& modId)
	{
		std::vector<std::string> out;
		const fs::path dir = DirOf(modId);
		std::error_code ec;
		if (dir.empty() || !fs::is_directory(dir, ec)) return out;
		for (auto it = fs::recursive_directory_iterator(dir, ec); it != fs::recursive_directory_iterator(); it.increment(ec)) {
			if (ec) break;
			if (it->is_regular_file(ec) && it->path().extension() == ".lua")
				out.push_back(fs::relative(it->path(), dir, ec).generic_string());
		}
		std::sort(out.begin(), out.end());
		return out;
	}

	bool Open(const std::string& modId, const std::string& file)
	{
		const fs::path path = DirOf(modId) / fs::path(file);
		std::error_code ec;
		if (!fs::is_regular_file(path, ec)) return false;
		std::lock_guard lock(g_lock);
		if (!g_editor) {
			g_editor = std::make_unique<TextEditor>();
			g_editor->SetLanguage(TextEditor::Language::Lua());
			g_editor->SetFindReplaceEnabled(true);
			ApplySettings();
		}
		if (!LoadFromDisk(path)) return false;
		g_mod = modId;
		g_file = file;
		g_status.clear();
		return true;
	}

	std::string Text()
	{
		std::lock_guard lock(g_lock);
		return BufferText();
	}

	void SetText(const std::string& text)
	{
		std::lock_guard lock(g_lock);
		if (g_editor) {
			g_editor->SetText(text);
			g_editor->ClearMarkers();
			g_markedLine = -1;		// Placed again on the new text
			g_dirty = BufferText() != g_saved;
			g_lintPending = true;
			g_lintAt = 0;
		}
	}

	void Goto(int line)
	{
		std::lock_guard lock(g_lock);
		GotoLine(line);
	}

	bool Dirty() { return g_dirty.load(); }

	bool Save()
	{
		std::lock_guard lock(g_lock);
		if (g_file.empty() || !g_editor) return false;
		const std::string text = BufferText();

		// Temp + rename, so the hot reload never sees a truncated file
		const fs::path tmp = g_path.string() + ".tmp";
		{
			std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
			if (!out || !(out << text) || (out.close(), out.fail())) {
				SetStatus("can't write " + tmp.string(), Kind::Err);
				return false;
			}
		}
		std::error_code ec;
		fs::rename(tmp, g_path, ec);		// Replaces the target on Windows and POSIX
		if (ec) {
			fs::remove(tmp, ec);
			SetStatus("can't replace " + g_path.string(), Kind::Err);
			return false;
		}
		g_saved = text;
		g_dirty = false;
		g_externalChange = false;
		g_diskTime = fs::last_write_time(g_path, ec);		// Our own write isn't an external change
		SetStatus("saved: the mod reloads when its files settle", Kind::Ok);
		spdlog::info("Script Editor: {} saved ({} bytes)", g_path.string(), text.size());
		return true;
	}

	int ErrorLine()
	{
		std::lock_guard lock(g_lock);
		return g_file.empty() ? 0 : LineIn(ProblemOf(g_mod), g_file);
	}

	unsigned long long Frames() { return g_frames.load(); }
}