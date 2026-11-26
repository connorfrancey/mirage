// Libraries Mirage builds with, used the way Mirage uses them: glaze (JSON from a struct's own members, C++23) and
// ImReflect (ImGui inputs drawn for a struct), in a headless ImGui frame

#include <glaze/glaze.hpp>
#include <imgui.h>
#include <ImReflect.hpp>
#include <taskflow/taskflow.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <string>
#include <vector>

namespace library_test		// Named: glaze's reflection needs a type with external linkage (MSVC)
{
	struct Settings
	{
		int volume = 50;
		float sensitivity = 1.0f;
		bool fullscreen = false;
		std::string name = "Faith";
		std::vector<int> keys{1, 2, 3};
	};
}
using library_test::Settings;
IMGUI_REFLECT(Settings, volume, sensitivity, fullscreen, name)

TEST(Libraries, GlazeRoundTrip)
{
	const Settings in{70, 2.5f, true, "Kate", {4, 5}};
	std::string json;
	ASSERT_FALSE(glz::write_json(in, json));
	EXPECT_EQ(json, R"({"volume":70,"sensitivity":2.5,"fullscreen":true,"name":"Kate","keys":[4,5]})");
	Settings out;
	ASSERT_FALSE(glz::read_json(out, json));
	EXPECT_EQ(out.volume, 70);
	EXPECT_EQ(out.name, "Kate");
	EXPECT_EQ(out.keys, (std::vector<int>{4, 5}));
	EXPECT_TRUE(glz::read_json(out, std::string("{\"volume\":")));		// Cut short: an error
}

TEST(Libraries, ImReflectDrawsAStruct)
{
	ImGui::CreateContext();
	ImGuiIO& io = ImGui::GetIO();
	io.DisplaySize = {800, 600};
	unsigned char* pixels = nullptr;
	int w = 0, h = 0;
	io.Fonts->GetTexDataAsRGBA32(&pixels, &w, &h);
	ImGui::NewFrame();
	Settings s;
	ImGui::Begin("Settings");
	ImReflect::Input("Settings", s);
	const ImGuiID volume = ImGui::GetID("Settings");
	ImGui::End();
	ImGui::EndFrame();
	EXPECT_NE(volume, 0u);
	EXPECT_EQ(s.volume, 50);		// Drawn, not changed
	ImGui::DestroyContext();
}

// Taskflow: a diamond graph (A before B and C, both before D) on a small executor
TEST(Libraries, TaskflowGraph)
{
	tf::Executor executor(2);
	tf::Taskflow flow;
	std::atomic<int> order{0};
	int a = -1, b = -1, c = -1, d = -1;
	auto A = flow.emplace([&] { a = order++; });
	auto B = flow.emplace([&] { b = order++; });
	auto C = flow.emplace([&] { c = order++; });
	auto D = flow.emplace([&] { d = order++; });
	A.precede(B, C);
	D.succeed(B, C);
	executor.run(flow).wait();
	EXPECT_EQ(a, 0);
	EXPECT_GT(b, a);
	EXPECT_GT(c, a);
	EXPECT_EQ(d, 3);
}
