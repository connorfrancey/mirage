#include "core/clock.h"
#include "core/module.h"
#include "core/profiler/recorder.h"
#include "core/scheduler.h"
#include "core/tasks.h"
#include "game/game.h"
#include "game/object_query.h"
#include "gui.h"
#include "paths.h"
#include "render/d3d9_stats.h"
#include "runtime/engine/gc_monitor.h"
#include "runtime/mem/engine_malloc.h"
#include "runtime/world/maps.h"
#include "theme.h"

#include <imgui.h>
#include <spdlog/spdlog.h>

#include <atomic>
#include <cfloat>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>

namespace
{
	constexpr ImVec4 kWarning{1.f, 0.72f, 0.34f, 1.f};
	constexpr ImVec4 kGood{0.42f, 0.85f, 0.56f, 1.f};
	constexpr double kSnapshotRefreshSec = 0.25;

	std::string BuildUnifiedReport(const prof::recorder::Snapshot& recSnap,
	                               const mirage::gc::Stats& gcStats,
	                               const game::QueryStats& queryStats,
	                               const mirage::mem::engine_malloc::Stats& mallocStats,
	                               const render::d3d9_stats::Snapshot& d3dSnap,
	                               const sched::TickView& schedTick)
	{
		std::string out;
		out.reserve(4096);
		out += "=== MIRAGE Unified Performance Telemetry Report ===\n";
		out += "Map: " + game::MapName() + "\n\n";

		out += "--- P1: Frame & Zone Recorder ---\n";
		out += prof::recorder::ReportText(32);
		out += "\n\n";

		char buf[512];
		std::snprintf(buf, sizeof buf,
		              "--- Scheduler ---\n"
		              "ticks=%llu | work last=%.3f ms avg=%.3f ms (budget=%.2f ms) | pressure=%.2fx\n\n",
		              static_cast<unsigned long long>(schedTick.ticks),
		              schedTick.lastMs, schedTick.avgMs, schedTick.budgetMs, schedTick.pressure);
		out += buf;

		out += "--- P3: UE3 Garbage Collector & Object Query ---\n";
		out += mirage::gc::ReportText() + "\n";
		std::snprintf(buf, sizeof buf,
		              "ObjectQuery: slots=%zu classes=%zu names=%zu | passes=%llu (exact=%llu restarts=%llu) "
		              "lastPass=%.3f ms | levelListsOk=%s levels=%zu actors=%zu\n\n",
		              queryStats.slots, queryStats.classes, queryStats.names,
		              static_cast<unsigned long long>(queryStats.passes),
		              static_cast<unsigned long long>(queryStats.exactPasses),
		              static_cast<unsigned long long>(queryStats.restarts),
		              queryStats.lastPassMs, queryStats.levelListsOk ? "yes" : "no",
		              queryStats.levels, queryStats.actors);
		out += buf;

		out += "--- P2: Engine GMalloc ---\n";
		out += mirage::mem::engine_malloc::ReportText() + "\n\n";

		out += "--- P4: D3D9 Draw / State / GPU ---\n";
		out += render::d3d9_stats::ReportText() + "\n";

		(void)recSnap;
		(void)gcStats;
		(void)mallocStats;
		(void)d3dSnap;
		return out;
	}

	class PerfTelemetryWindow final : public Module
	{
	public:
		PerfTelemetryWindow()
			: Module("Performance Telemetry", "Debug",
			         "Inspect frame times, UE3 GC pauses, GMalloc stats, and D3D9 draw/state telemetry")
		{
		}

		void OnRender() override
		{
			if (!gui::visible) return;
			theme::Begin();
			ImGui::SetNextWindowSize({820.f, 560.f}, ImGuiCond_FirstUseEver);
			ImGui::SetNextWindowSizeConstraints({520.f, 340.f}, {FLT_MAX, FLT_MAX});
			bool open = true;
			if (ImGui::Begin("Performance Telemetry", &open)) Draw();
			ImGui::End();
			theme::End();
			if (!open) SetEnabled(false);
		}

	private:
		void RefreshSnapshotsIfDue()
		{
			const clk::Ticks now = clk::Now();
			if (hasSnapshot_ && clk::Seconds(now - lastRefresh_) < kSnapshotRefreshSec) return;
			lastRefresh_ = now;
			hasSnapshot_ = true;

			recSnap_ = prof::recorder::TakeSnapshot();
			gcStats_ = mirage::gc::ReadStats();
			queryStats_ = game::GetQueryStats();
			mallocStats_ = mirage::mem::engine_malloc::ReadStats();
			d3dSnap_ = render::d3d9_stats::ReadSnapshot();
			schedTick_ = sched::Ticks();
		}

		void ExportReportAsync()
		{
			const std::string text = BuildUnifiedReport(recSnap_, gcStats_, queryStats_, mallocStats_, d3dSnap_, schedTick_);
			const std::string json = prof::recorder::ReportJson(64);
			const auto dir = paths::Logs();

			auto writeFiles = [text, json, dir]() -> std::string {
				std::error_code ec;
				std::filesystem::create_directories(dir, ec);
				const auto txtPath = dir / L"perf_report.txt";
				const auto jsonPath = dir / L"perf_report.json";
				{
					std::ofstream f(txtPath, std::ios::binary | std::ios::trunc);
					if (!f) return "Failed to write " + txtPath.string();
					f.write(text.data(), static_cast<std::streamsize>(text.size()));
				}
				{
					std::ofstream f(jsonPath, std::ios::binary | std::ios::trunc);
					if (f) f.write(json.data(), static_cast<std::streamsize>(json.size()));
				}
				spdlog::info("Performance telemetry exported to {}", txtPath.string());
				return "Exported to " + txtPath.string();
			};

			if (tasks::Running())
			{
				auto t = tasks::Run(std::move(writeFiles), {.priority = tasks::Priority::Low, .name = "Perf report export"});
				t.Then([this](const std::string& msg) {
					std::lock_guard lock(statusMutex_);
					exportStatus_ = msg;
				}, tasks::On::Inline);
			}
			else
			{
				std::lock_guard lock(statusMutex_);
				exportStatus_ = writeFiles();
			}
		}

		void DrawControls()
		{
			const bool recActive = prof::recorder::Active();
			if (ImGui::Button(recActive ? "Stop Recorder" : "Start Recorder"))
			{
				if (recActive) prof::recorder::Stop();
				else prof::recorder::Start(static_cast<double>(hitchThresholdMs_));
				hasSnapshot_ = false;
			}
			ImGui::SameLine();
			if (ImGui::Button("Reset All"))
			{
				prof::recorder::Reset();
				mirage::gc::Reset();
				mirage::mem::engine_malloc::Reset();
				render::d3d9_stats::Reset();
				hasSnapshot_ = false;
			}
			ImGui::SameLine();
			if (ImGui::Button("Stop All"))
			{
				prof::recorder::Stop();
				mirage::mem::engine_malloc::SetActive(false);
				render::d3d9_stats::SetActive(false);
				hasSnapshot_ = false;
			}
			ImGui::SameLine();
			if (ImGui::Button("Export Report")) ExportReportAsync();
			ImGui::SameLine();
			if (ImGui::Button("Copy JSON"))
			{
				const std::string json = prof::recorder::ReportJson(64);
				ImGui::SetClipboardText(json.c_str());
				std::lock_guard lock(statusMutex_);
				exportStatus_ = "Copied profiler JSON to clipboard.";
			}

			ImGui::SetNextItemWidth(160.f);
			ImGui::SliderFloat("Hitch threshold", &hitchThresholdMs_, 5.f, 100.f, "%.0f ms");
			ImGui::SameLine();

			bool mallocActive = mirage::mem::engine_malloc::Active();
			if (ImGui::Checkbox("GMalloc Observer", &mallocActive))
			{
				if (mallocActive && !mirage::mem::engine_malloc::Installed())
				{
					if (!mallocInstallQueued_.exchange(true))
					{
						game::RunOnGameThread([] {
							void** gmallocVar = mirage::maps::GMallocVariable();
							void* inst = gmallocVar ? *gmallocVar : nullptr;
							if (inst && mirage::mem::engine_malloc::Install(inst))
								mirage::mem::engine_malloc::SetActive(true);
						});
					}
				}
				else
				{
					mirage::mem::engine_malloc::SetActive(mallocActive);
				}
				hasSnapshot_ = false;
			}
			ImGui::SameLine();

			bool d3dActive = render::d3d9_stats::Active();
			if (ImGui::Checkbox("D3D9 Telemetry", &d3dActive))
			{
				render::d3d9_stats::SetActive(d3dActive);
				hasSnapshot_ = false;
			}

			{
				std::lock_guard lock(statusMutex_);
				if (!exportStatus_.empty()) ImGui::TextDisabled("%s", exportStatus_.c_str());
			}
			ImGui::TextDisabled("Collectors remain active if you close this window so you can profile without ImGui overhead.");
			ImGui::Separator();
		}

		void DrawFramesAndZones() const
		{
			const auto& r = recSnap_.render;
			const auto& g = recSnap_.gameTick;
			ImGui::Text("Recorder: %s | Elapsed: %.1f s | Hitch threshold: %.1f ms",
			            recSnap_.recording ? "RECORDING" : "Idle",
			            recSnap_.elapsedSeconds, recSnap_.hitchThresholdMs);
			ImGui::Text("Render Frames (%llu): avg %.2f ms | p50 %.2f | p95 %.2f | p99 %.2f | max %.2f ms",
			            static_cast<unsigned long long>(r.count), r.avgMs, r.p50Ms, r.p95Ms, r.p99Ms, r.maxMs);
			ImGui::Text("Game Ticks    (%llu): avg %.2f ms | p50 %.2f | p95 %.2f | p99 %.2f | max %.2f ms",
			            static_cast<unsigned long long>(g.count), g.avgMs, g.p50Ms, g.p95Ms, g.p99Ms, g.maxMs);
			ImGui::Text("Scheduler: %llu ticks | work avg %.3f ms (last %.3f ms, budget %.2f ms) | pressure %.2fx",
			            static_cast<unsigned long long>(schedTick_.ticks),
			            schedTick_.avgMs, schedTick_.lastMs, schedTick_.budgetMs, schedTick_.pressure);

			if (!recSnap_.hitches.empty())
			{
				ImGui::SeparatorText("Recent Hitches");
				const std::size_t show = recSnap_.hitches.size() > 8 ? 8 : recSnap_.hitches.size();
				for (std::size_t i = recSnap_.hitches.size() - show; i < recSnap_.hitches.size(); ++i)
				{
					const auto& h = recSnap_.hitches[i];
					ImGui::TextColored(kWarning, "[%s #%llu @ %.1fs] %.2f ms",
					                   h.track == prof::recorder::FrameTrack::Render ? "Render" : "GameTick",
					                   static_cast<unsigned long long>(h.frameIndex), h.atSeconds, h.durationMs);
				}
			}

			ImGui::SeparatorText("Top Zones (by Total Time)");
			constexpr ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
			                                  ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY;
			if (ImGui::BeginTable("##perf_zones", 7, flags, {0.f, 0.f}))
			{
				ImGui::TableSetupScrollFreeze(0, 1);
				ImGui::TableSetupColumn("Zone");
				ImGui::TableSetupColumn("Calls");
				ImGui::TableSetupColumn("Total (ms)");
				ImGui::TableSetupColumn("Avg (ms)");
				ImGui::TableSetupColumn("p95 (ms)");
				ImGui::TableSetupColumn("p99 (ms)");
				ImGui::TableSetupColumn("Max (ms)");
				ImGui::TableHeadersRow();
				for (const auto& z : recSnap_.zones)
				{
					ImGui::TableNextRow();
					ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(z.name.c_str());
					ImGui::TableSetColumnIndex(1); ImGui::Text("%llu", static_cast<unsigned long long>(z.calls));
					ImGui::TableSetColumnIndex(2); ImGui::Text("%.2f", z.totalMs);
					ImGui::TableSetColumnIndex(3); ImGui::Text("%.4f", z.avgMs);
					ImGui::TableSetColumnIndex(4); ImGui::Text("%.4f", z.p95Ms);
					ImGui::TableSetColumnIndex(5); ImGui::Text("%.4f", z.p99Ms);
					ImGui::TableSetColumnIndex(6); ImGui::Text("%.3f", z.maxMs);
				}
				ImGui::EndTable();
			}
		}

		void DrawGcAndObjects() const
		{
			ImGui::Text("UE3 GC Hook: %s", gcStats_.installed ? "Installed" : "Not installed");
			ImGui::Text("CollectGarbage runs: %llu (full purge: %llu)",
			            static_cast<unsigned long long>(gcStats_.collectRuns),
			            static_cast<unsigned long long>(gcStats_.fullPurgeRuns));
			ImGui::Text("CollectGarbage time: total %.2f ms | last %.2f ms | max %.2f ms",
			            gcStats_.totalCollectMs, gcStats_.lastCollectMs, gcStats_.maxCollectMs);
			ImGui::Text("Last GC UObject count: %u -> %u",
			            gcStats_.lastObjectsBefore, gcStats_.lastObjectsAfter);
			ImGui::Text("IncrementalPurgeGarbage slices: %llu | total %.2f ms | last %.2f ms | max %.2f ms",
			            static_cast<unsigned long long>(gcStats_.purgeSlices),
			            gcStats_.totalPurgeMs, gcStats_.lastPurgeMs, gcStats_.maxPurgeMs);

			ImGui::SeparatorText("Object Query & Actor Cache");
			ImGui::Text("Indexed GObjects: %zu slots | %zu classes | %zu names",
			            queryStats_.slots, queryStats_.classes, queryStats_.names);
			ImGui::Text("Index passes: %llu (exact: %llu, restarts: %llu) | last pass %.3f ms",
			            static_cast<unsigned long long>(queryStats_.passes),
			            static_cast<unsigned long long>(queryStats_.exactPasses),
			            static_cast<unsigned long long>(queryStats_.restarts),
			            queryStats_.lastPassMs);
			ImGui::Text("ULevel::Actors fast path: %s | %zu levels | %zu actors in play",
			            queryStats_.levelListsOk ? "Active" : "Fallback",
			            queryStats_.levels, queryStats_.actors);
		}

		void DrawGMalloc() const
		{
			ImGui::Text("Status: %s | %s",
			            mallocStats_.installed ? "Hooked (read-only)" : "Not hooked",
			            mallocStats_.active ? "Active" : "Idle");
			ImGui::Text("Calls: Malloc %llu (%.1f MB) | Realloc %llu (%.1f MB) | Free %llu",
			            static_cast<unsigned long long>(mallocStats_.mallocCalls),
			            static_cast<double>(mallocStats_.bytesRequested) / (1024.0 * 1024.0),
			            static_cast<unsigned long long>(mallocStats_.reallocCalls),
			            static_cast<double>(mallocStats_.reallocBytesRequested) / (1024.0 * 1024.0),
			            static_cast<unsigned long long>(mallocStats_.freeCalls));
			ImGui::Text("Max single allocation: %zu B | Large (>=4 MB): %llu",
			            mallocStats_.maxSingleAllocation,
			            static_cast<unsigned long long>(mallocStats_.largeAllocations));
			ImGui::Text("Sampled latency (1/1024): Malloc avg %.0f ns (max %.0f ns, n=%llu) | Free avg %.0f ns (max %.0f ns, n=%llu)",
			            mallocStats_.mallocTiming.averageNs, mallocStats_.mallocTiming.maxNs,
			            static_cast<unsigned long long>(mallocStats_.mallocTiming.samples),
			            mallocStats_.freeTiming.averageNs, mallocStats_.freeTiming.maxNs,
			            static_cast<unsigned long long>(mallocStats_.freeTiming.samples));

			ImGui::SeparatorText("Allocation Size Classes");
			constexpr ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV;
			if (ImGui::BeginTable("##gmalloc_sizes", 2, flags))
			{
				ImGui::TableSetupColumn("Size Class");
				ImGui::TableSetupColumn("Allocations");
				ImGui::TableHeadersRow();
				for (int i = 0; i < mirage::mem::kSizeClasses; ++i)
				{
					if (mallocStats_.sizeClass[i] == 0) continue;
					const std::size_t limit = mirage::mem::SizeClassLimit(i);
					ImGui::TableNextRow();
					ImGui::TableSetColumnIndex(0);
					if (limit == static_cast<std::size_t>(-1)) ImGui::TextUnformatted("> max");
					else if (limit >= (1u << 20)) ImGui::Text("<= %zu MiB", limit >> 20);
					else if (limit >= 1024u) ImGui::Text("<= %zu KiB", limit >> 10);
					else ImGui::Text("<= %zu B", limit);
					ImGui::TableSetColumnIndex(1);
					ImGui::Text("%llu", static_cast<unsigned long long>(mallocStats_.sizeClass[i]));
				}
				ImGui::EndTable();
			}
		}

		void DrawD3D9() const
		{
			ImGui::Text("Status: %s | %s | Frames captured: %llu",
			            d3dSnap_.installed ? "Hooked (read-only)" : "Not hooked",
			            d3dSnap_.active ? "Active" : "Idle",
			            static_cast<unsigned long long>(d3dSnap_.frames));
			ImGui::Text("Draw calls/frame: avg %.1f | max %.0f | last %llu",
			            d3dSnap_.avgDrawCalls, d3dSnap_.maxDrawCalls,
			            static_cast<unsigned long long>(d3dSnap_.last.drawCalls));
			ImGui::Text("Primitives/frame: avg %.0f | last %llu",
			            d3dSnap_.avgPrimitives,
			            static_cast<unsigned long long>(d3dSnap_.last.primitives));
			ImGui::Text("GPU frame time (3-frame timestamp ring): avg %.2f ms | p95 %.2f ms | max %.2f ms | last %.2f ms",
			            d3dSnap_.avgGpuMs, d3dSnap_.p95GpuMs, d3dSnap_.maxGpuMs, d3dSnap_.last.gpuMs);

			ImGui::SeparatorText("Redundant D3D9 State Calls");
			const auto showRedundancy = [](const char* label, double pct, std::uint64_t redundant, std::uint64_t total) {
				const ImVec4 col = pct >= 15.0 ? kWarning : kGood;
				ImGui::TextColored(col, "%s: %.1f%% redundant (%llu / %llu last frame)",
				                   label, pct,
				                   static_cast<unsigned long long>(redundant),
				                   static_cast<unsigned long long>(total));
			};
			showRedundancy("SetRenderState", d3dSnap_.redundantRenderStatePct,
			               d3dSnap_.last.redundantRenderStates, d3dSnap_.last.renderStateCalls);
			showRedundancy("SetTexture", d3dSnap_.redundantTexturePct,
			               d3dSnap_.last.redundantTextureBinds, d3dSnap_.last.textureBinds);
			showRedundancy("SetVertex/PixelShader", d3dSnap_.redundantShaderPct,
			               d3dSnap_.last.redundantShaderSwitches, d3dSnap_.last.shaderSwitches);
			ImGui::TextDisabled("Values >= 15%% indicate strong candidates for a guarded render-thread state cache.");
		}

		void Draw()
		{
			RefreshSnapshotsIfDue();
			DrawControls();

			if (!ImGui::BeginTabBar("PerfTelemetryTabs")) return;
			if (ImGui::BeginTabItem("Frames & Zones")) { DrawFramesAndZones(); ImGui::EndTabItem(); }
			if (ImGui::BeginTabItem("GC & Objects")) { DrawGcAndObjects(); ImGui::EndTabItem(); }
			if (ImGui::BeginTabItem("GMalloc")) { DrawGMalloc(); ImGui::EndTabItem(); }
			if (ImGui::BeginTabItem("D3D9 Render")) { DrawD3D9(); ImGui::EndTabItem(); }
			ImGui::EndTabBar();
		}

		float hitchThresholdMs_ = 20.f;
		clk::Ticks lastRefresh_ = 0;
		bool hasSnapshot_ = false;
		std::atomic<bool> mallocInstallQueued_{false};

		prof::recorder::Snapshot recSnap_{};
		mirage::gc::Stats gcStats_{};
		game::QueryStats queryStats_{};
		mirage::mem::engine_malloc::Stats mallocStats_{};
		render::d3d9_stats::Snapshot d3dSnap_{};
		sched::TickView schedTick_{};

		std::mutex statusMutex_;
		std::string exportStatus_;
	};

	MEM_MODULE(PerfTelemetryWindow)
} // namespace
