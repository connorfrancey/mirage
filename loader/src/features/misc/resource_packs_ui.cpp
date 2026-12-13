// In-game Resource Packs manager: standalone .mrp discovery, enable/disable, priority order, mod-shipped packs,
// streaming status, and overlay diagnostics.

#include "core/module.h"
#include "gui.h"
#include "runtime/content/file_redirect.h"
#include "runtime/content/resource_packs.h"
#include "runtime/content/texture_overlays.h"
#include "theme.h"

#include <Windows.h>
#include <shellapi.h>
#include <fmt/format.h>
#include <imgui.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace
{
	constexpr ImVec4 kErrorColor{0.95f, 0.35f, 0.30f, 1.0f};
	constexpr ImVec4 kAmberColor{0.95f, 0.78f, 0.30f, 1.0f};
	constexpr ImVec4 kActiveColor{0.40f, 0.85f, 0.45f, 1.0f};

	std::string ToUtf8(const std::filesystem::path& path)
	{
		const std::u8string u8 = path.u8string();
		return std::string(u8.begin(), u8.end());
	}

	std::string FormatSize(std::uint64_t bytes)
	{
		if (bytes < 1024ULL) return fmt::format("{} B", bytes);
		if (bytes < 1024ULL * 1024ULL) return fmt::format("{:.1f} KB", static_cast<double>(bytes) / 1024.0);
		if (bytes < 1024ULL * 1024ULL * 1024ULL)
			return fmt::format("{:.1f} MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
		return fmt::format("{:.2f} GB", static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
	}

	const std::string& DisplayName(const mirage::resource_packs::PackStatus& pack)
	{
		return pack.name.empty() ? pack.id : pack.name;
	}

	std::string FormatMetadata(const mirage::resource_packs::PackStatus& pack)
	{
		std::string out;
		if (!pack.version.empty()) out += "v" + pack.version;
		if (!pack.author.empty()) {
			if (!out.empty()) out += " | ";
			out += "by " + pack.author;
		}
		if (!out.empty()) out += " | ";
		out += fmt::format("{} texture{} | {}", pack.textureCount, pack.textureCount == 1 ? "" : "s",
						   FormatSize(pack.totalBytes));
		return out;
	}

	void DrawPackNotes(const mirage::resource_packs::PackStatus& pack)
	{
		if (!pack.description.empty()) ImGui::TextWrapped("%s", pack.description.c_str());
		if (!pack.error.empty()) {
			ImGui::PushStyleColor(ImGuiCol_Text, kErrorColor);
			ImGui::TextWrapped("Error: %s", pack.error.c_str());
			ImGui::PopStyleColor();
		}
		if (pack.hasOversizedTextures) {
			ImGui::PushStyleColor(ImGuiCol_Text, kAmberColor);
			ImGui::TextWrapped("Contains >2048px textures; verify Highest texture detail / TdEngine.ini MaxLODSize.");
			ImGui::PopStyleColor();
		}
	}

	void DrawStandalonePack(const mirage::resource_packs::PackStatus& pack, std::size_t index, std::size_t total)
	{
		ImGui::PushID(pack.id.c_str());

		const bool broken = !pack.error.empty();
		ImGui::BeginDisabled(broken);
		bool enabled = pack.enabled;
		if (ImGui::Checkbox("##enabled", &enabled)) mirage::resource_packs::SetEnabled(pack.id, enabled);
		ImGui::EndDisabled();
		if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
			ImGui::SetTooltip(broken ? "Cannot enable pack with errors"
									 : (enabled ? "Disable resource pack" : "Enable resource pack"));

		ImGui::SameLine();
		ImGui::BeginDisabled(index == 0);
		if (ImGui::SmallButton("Up")) mirage::resource_packs::MovePriority(pack.id, -1);
		ImGui::EndDisabled();
		if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
			ImGui::SetTooltip("Move earlier (lower priority)");

		ImGui::SameLine();
		ImGui::BeginDisabled(index + 1 >= total);
		if (ImGui::SmallButton("Down")) mirage::resource_packs::MovePriority(pack.id, +1);
		ImGui::EndDisabled();
		if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
			ImGui::SetTooltip("Move later (higher priority)");

		ImGui::SameLine();
		const std::string& title = DisplayName(pack);
		if (pack.enabled) ImGui::TextUnformatted(title.c_str());
		else ImGui::TextDisabled("%s", title.c_str());
		if (ImGui::IsItemHovered()) {
			ImGui::SetTooltip("ID: %s\nPriority: #%zu of %zu\nPath: %s", pack.id.c_str(), index + 1, total,
							  ToUtf8(pack.path).c_str());
		}

		ImGui::Indent();
		const std::string meta = fmt::format("#{} | {}", index + 1, FormatMetadata(pack));
		ImGui::TextDisabled("%s", meta.c_str());
		DrawPackNotes(pack);
		ImGui::Unindent();

		ImGui::PopID();
	}

	void DrawModPack(const mirage::resource_packs::PackStatus& pack, std::size_t index)
	{
		ImGui::PushID(static_cast<int>(index));

		const bool broken = !pack.error.empty();
		if (broken) ImGui::TextColored(kErrorColor, "[Error]");
		else if (pack.enabled) ImGui::TextColored(kActiveColor, "[Active]");
		else ImGui::TextDisabled("[Inactive]");

		ImGui::SameLine();
		ImGui::TextUnformatted(DisplayName(pack).c_str());
		if (ImGui::IsItemHovered()) {
			ImGui::SetTooltip("Mod: %s\nID: %s\nPath: %s", pack.modId.c_str(), pack.id.c_str(),
							  ToUtf8(pack.path).c_str());
		}

		ImGui::SameLine();
		ImGui::TextDisabled("(mod: %s)", pack.modId.c_str());

		ImGui::Indent();
		const std::string meta = FormatMetadata(pack);
		ImGui::TextDisabled("%s", meta.c_str());
		DrawPackNotes(pack);
		ImGui::Unindent();

		ImGui::PopID();
	}

	class ResourcePacksUi final : public Module
	{
	public:
		ResourcePacksUi()
			: Module("Resource Packs", "Misc",
					 "Standalone and mod-shipped .mrp texture packs, priority order, and streaming status", 2)
		{
		}

		void OnRender() override
		{
			if (!gui::visible) return;
			theme::Begin();
			const auto* viewport = ImGui::GetMainViewport();
			const ImVec2 room{std::max(1.f, viewport->WorkSize.x - 16.f), std::max(1.f, viewport->WorkSize.y - 16.f)};
			ImGui::SetNextWindowPos(viewport->GetWorkCenter(), ImGuiCond_FirstUseEver, {0.5f, 0.5f});
			ImGui::SetNextWindowSize({std::min(700.f, room.x), std::min(480.f, room.y)}, ImGuiCond_FirstUseEver);
			ImGui::SetNextWindowSizeConstraints({std::min(410.f, room.x), std::min(260.f, room.y)}, room);

			bool open = true;
			if (ImGui::Begin("Resource Packs", &open, ImGuiWindowFlags_NoCollapse)) DrawContents();
			ImGui::End();
			theme::End();
			if (!open) SetEnabled(false);
		}

	private:
		static void DrawContents()
		{
			const auto packs = mirage::resource_packs::List();
			const auto texStatus = mirage::textures::GetStatus();
			const int held = mirage::files::Held();
			const std::filesystem::path packsDir = mirage::resource_packs::PacksDir();

			std::vector<const mirage::resource_packs::PackStatus*> standalone;
			std::vector<const mirage::resource_packs::PackStatus*> modPacks;
			std::size_t activePacks = 0;
			for (const auto& p : packs) {
				if (p.enabled) ++activePacks;
				if (p.isModPack) modPacks.push_back(&p);
				else standalone.push_back(&p);
			}

			// Header bar
			if (ImGui::Button("Refresh")) mirage::resource_packs::Refresh();
			if (ImGui::IsItemHovered())
				ImGui::SetTooltip("Rescan %s for .mrp resource packs", ToUtf8(packsDir).c_str());

			ImGui::SameLine();
			if (ImGui::Button("Open Folder")) {
				std::error_code ec;
				std::filesystem::create_directories(packsDir, ec);
				ShellExecuteW(nullptr, L"open", packsDir.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
			}
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("Open %s in Explorer", ToUtf8(packsDir).c_str());

			const std::string summary = fmt::format(
				"Active packs: {}  |  Indexed packages: {}  |  Replaced textures: {}", activePacks,
				texStatus.indexedPackages, texStatus.textures);
			ImGui::TextUnformatted(summary.c_str());
			if (texStatus.busy) {
				ImGui::SameLine();
				ImGui::TextColored(kAmberColor, "(Busy)");
			}

			if (held > 0) {
				ImGui::PushStyleColor(ImGuiCol_Text, kAmberColor);
				ImGui::TextWrapped(
					"Reload map or restart game for changes to apply to already-opened packages (%d held).", held);
				ImGui::PopStyleColor();
			}

			ImGui::Separator();

			if (ImGui::BeginChild("##resource-packs-body", {0.f, 0.f}, ImGuiChildFlags_None)) {
				// Standalone Resource Packs
				ImGui::TextUnformatted("Standalone Resource Packs");
				ImGui::SameLine();
				ImGui::TextDisabled("(Lowest -> Highest priority; lower in list overrides earlier)");

				if (standalone.empty()) {
					const std::string dirUtf8 = ToUtf8(packsDir);
					ImGui::Indent();
					ImGui::TextDisabled("No standalone resource packs found in:");
					ImGui::TextWrapped("%s", dirUtf8.c_str());
					ImGui::TextDisabled("Build one with: uv run mirage pack build");
					ImGui::Unindent();
				} else {
					for (std::size_t i = 0; i < standalone.size(); ++i) {
						if (i > 0) ImGui::Separator();
						DrawStandalonePack(*standalone[i], i, standalone.size());
					}
				}

				// Mod Resource Packs (read-only)
				if (!modPacks.empty()) {
					ImGui::Spacing();
					ImGui::Separator();
					ImGui::Spacing();
					ImGui::TextUnformatted("Mod Resource Packs");
					ImGui::SameLine();
					ImGui::TextDisabled("(Read-only, managed by enabled mods)");
					for (std::size_t i = 0; i < modPacks.size(); ++i) {
						if (i > 0) ImGui::Separator();
						DrawModPack(*modPacks[i], i);
					}
				}

				// Problems
				if (!texStatus.problems.empty()) {
					ImGui::Spacing();
					ImGui::Separator();
					ImGui::Spacing();
					const std::string header = fmt::format("Problems ({})###problems", texStatus.problems.size());
					ImGui::PushStyleColor(ImGuiCol_Text, kAmberColor);
					const bool problemsOpen = ImGui::CollapsingHeader(header.c_str());
					ImGui::PopStyleColor();
					if (problemsOpen) {
						ImGui::PushTextWrapPos(0.f);
						for (const std::string& problem : texStatus.problems) {
							ImGui::Bullet();
							ImGui::TextUnformatted(problem.c_str());
						}
						ImGui::PopTextWrapPos();
					}
				}
			}
			ImGui::EndChild();
		}
	};
	MEM_MODULE(ResourcePacksUi)
}
