// mod.toml (loader/src/runtime/mods/manifest.h)
#include "runtime/mods/manifest.h"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>

using namespace mirage::mods;

namespace
{
	bool HasMessage(const std::vector<std::string>& list, const std::string& part)
	{
		for (const auto& s : list)
			if (s.find(part) != std::string::npos) return true;
		return false;
	}
}

TEST(Manifest, ReadsEverything)
{
	const Parsed p = Parse(R"(
id = "hello-world"
name = "Hello World"
version = "1.2.3-beta"
description = "Says hello"
authors = ["A", "B"]
mirage = ">=0.1, <1"
game = "1.0"
entry = "bin/hello.dll"
lua = "main.lua"
phase = "world"
content = ["content"]

[dependencies]
core-lib = "^1.2"

[optional]
extras = "*"

[incompatible]
old_hello = "<2"
)");
	ASSERT_TRUE(p.manifest) << (p.errors.empty() ? "" : p.errors[0]);
	EXPECT_TRUE(p.errors.empty());
	EXPECT_TRUE(p.warnings.empty());
	const Manifest& m = *p.manifest;
	EXPECT_EQ(m.id, "hello-world");
	EXPECT_EQ(m.name, "Hello World");
	EXPECT_EQ(m.version.ToString(), "1.2.3-beta");
	EXPECT_EQ(m.authors.size(), 2u);
	EXPECT_TRUE(m.mirage.Matches(*mirage::semver::Version::Parse("0.5.0")));
	EXPECT_FALSE(m.mirage.Matches(*mirage::semver::Version::Parse("1.0.0")));
	EXPECT_EQ(m.entry, "bin/hello.dll");
	EXPECT_EQ(m.phase, Phase::World);
	ASSERT_EQ(m.required.size(), 1u);
	EXPECT_EQ(m.required[0].id, "core-lib");
	EXPECT_TRUE(m.required[0].range.Matches(*mirage::semver::Version::Parse("1.9.0")));
	ASSERT_EQ(m.optional.size(), 1u);
	ASSERT_EQ(m.incompatible.size(), 1u);
	EXPECT_EQ(m.incompatible[0].id, "old_hello");
}

TEST(Manifest, Defaults)
{
	const Parsed p = Parse("id = \"tiny\"\nversion = \"0.1.0\"\n");
	ASSERT_TRUE(p.manifest);
	EXPECT_EQ(p.manifest->name, "tiny");
	EXPECT_EQ(p.manifest->phase, Phase::Engine);
	EXPECT_TRUE(p.manifest->mirage.Matches(*mirage::semver::Version::Parse("9.9.9")));
}

TEST(Manifest, DiscoveryFindsOnlyTopLevelModFoldersInOrder)
{
	namespace fs = std::filesystem;
	const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
	const auto root = fs::temp_directory_path() / ("mirage-test-discovery-" + std::to_string(stamp));
	fs::create_directories(root / "other" / "nested");
	fs::create_directory(root / "zeta");
	fs::create_directory(root / "alpha");
	std::ofstream(root / "other" / "nested" / "mod.toml") << "id = \"nested\"";
	std::ofstream(root / "zeta" / "mod.toml") << "broken manifest";
	std::ofstream(root / "alpha" / "mod.toml") << "id = \"alpha\"\nversion = \"1.0.0\"";
	std::ofstream(root / "loose.toml") << "id = \"loose\"";
	EXPECT_EQ(FindInstalledMods(root), (std::vector<fs::path>{root / "alpha", root / "zeta"}));
	EXPECT_TRUE(FindInstalledMods(root / "missing").empty());
	EXPECT_TRUE(Load(root / "alpha").manifest);
	EXPECT_FALSE(Load(root / "zeta").manifest);
	fs::remove_all(root);
}

TEST(Manifest, ReportsMistakes)
{
	struct Case
	{
		const char* toml;
		const char* message;
	};
	const Case cases[] = {
		{"version = \"1.0.0\"", "id is required"},
		{"id = \"Hello\"\nversion = \"1.0.0\"", "id 'Hello'"},
		{"id = \"x\"\nversion = \"1.0.0\"", "id 'x'"},
		{"id = \"hello\"", "version is required"},
		{"id = \"hello\"\nversion = \"1.0\"", "version:"},
		{"id = \"hello\"\nversion = 1", "version must be a string"},
		{"id = \"hello\"\nversion = \"1.0.0\"\nentry = \"../evil.dll\"", "entry"},
		{"id = \"hello\"\nversion = \"1.0.0\"\nentry = \"C:/evil.dll\"", "entry"},
		{"id = \"hello\"\nversion = \"1.0.0\"\nentry = \"hello.exe\"", "entry"},
		{"id = \"hello\"\nversion = \"1.0.0\"\nlua = \"main.txt\"", "lua"},
		{"id = \"hello\"\nversion = \"1.0.0\"\nphase = \"later\"", "phase"},
		{"id = \"hello\"\nversion = \"1.0.0\"\nmirage = \">=\"", "mirage:"},
		{"id = \"hello\"\nversion = \"1.0.0\"\n[dependencies]\nhello = \"*\"", "names the mod itself"},
		{"id = \"hello\"\nversion = \"1.0.0\"\n[dependencies]\nother = 2", "version range string"},
		{"id = \"hello\"\nversion = \"1.0.0\"\n[dependencies]\nother = \"*\"\n[optional]\nother = \"*\"", "listed twice"},
		{"id = \"hello\"\nversion = \"1.0.0\"\ndependencies = \"other\"", "[dependencies] must be a table"},
		{"id = \"hello\"\nversion = \"1.0.0\"\nauthors = \"me\"", "authors must be a list"},
		{"id = \"hello\nversion = \"1.0.0\"", "mod.toml"},		// TOML syntax: toml11's message names the file
	};
	for (const Case& c : cases) {
		const Parsed p = Parse(c.toml);
		EXPECT_FALSE(p.manifest) << c.toml;
		EXPECT_TRUE(HasMessage(p.errors, c.message)) << c.toml << "\nexpected: " << c.message
													 << "\ngot: " << (p.errors.empty() ? "nothing" : p.errors[0]);
	}
}

TEST(Manifest, WarnsAboutUnknownKeys)
{
	const Parsed p = Parse("id = \"hello\"\nversion = \"1.0.0\"\nentri = \"hello.dll\"\n");
	ASSERT_TRUE(p.manifest);
	EXPECT_TRUE(HasMessage(p.warnings, "unknown key 'entri'"));
}

TEST(Manifest, LoadChecksTheFolder)
{
	namespace fs = std::filesystem;
	const fs::path root = fs::temp_directory_path() / "mirage_test_manifest";
	fs::remove_all(root);
	const fs::path dir = root / "hello";
	fs::create_directories(dir);
	std::ofstream(dir / "mod.toml") << "id = \"hello\"\nversion = \"1.0.0\"\n";
	std::ofstream(dir / "main.lua") << "-- hi\n";

	Parsed p = Load(dir);
	ASSERT_TRUE(p.manifest) << (p.errors.empty() ? "" : p.errors[0]);
	EXPECT_EQ(p.manifest->lua, "main.lua");		// Found by itself
	EXPECT_EQ(p.manifest->dir, dir);

	std::ofstream(dir / "mod.toml") << "id = \"other\"\nversion = \"1.0.0\"\n";
	p = Load(dir);
	EXPECT_FALSE(p.manifest);
	EXPECT_TRUE(HasMessage(p.errors, "must match"));

	std::ofstream(dir / "mod.toml") << "id = \"hello\"\nversion = \"1.0.0\"\nentry = \"hello.dll\"\n";
	p = Load(dir);
	EXPECT_FALSE(p.manifest);
	EXPECT_TRUE(HasMessage(p.errors, "not in the folder"));

	EXPECT_FALSE(Load(root / "missing").manifest);
	fs::remove_all(root);
}

// A mod project (`mirage new`): its code in src/, found by itself
TEST(Manifest, FindsCodeInSrc)
{
	namespace fs = std::filesystem;
	const fs::path root = fs::temp_directory_path() / "mirage_test_manifest_src";
	fs::remove_all(root);
	const fs::path dir = root / "hello";
	fs::create_directories(dir / "src");
	std::ofstream(dir / "mod.toml") << "id = \"hello\"\nversion = \"1.0.0\"\n";
	std::ofstream(dir / "src" / "main.lua") << "-- hi\n";
	Parsed p = Load(dir);
	ASSERT_TRUE(p.manifest) << (p.errors.empty() ? "" : p.errors[0]);
	EXPECT_EQ(p.manifest->lua, "src/main.lua");

	fs::remove(dir / "src" / "main.lua");
	std::ofstream(dir / "src" / "main.cs") << "// hi\n";
	p = Load(dir);
	ASSERT_TRUE(p.manifest) << (p.errors.empty() ? "" : p.errors[0]);
	EXPECT_EQ(p.manifest->dotnet, "src/main.cs");
	EXPECT_EQ(p.manifest->lua, "");

	std::ofstream(dir / "main.cs") << "// at the top\n";	// An older mod's place wins
	p = Load(dir);
	ASSERT_TRUE(p.manifest);
	EXPECT_EQ(p.manifest->dotnet, "main.cs");
	fs::remove_all(root);
}

TEST(Manifest, DeclaredSettings)
{
	const Parsed p = Parse(R"(
id = "hello"
version = "1.0.0"

[settings.zeta]
type = "bool"
default = true

[settings.alpha]
type = "float"
name = "Alpha"
description = "Tooltip"
default = 0.5
min = 0
max = 1
format = "%.1f"
module = "Other"

[settings.count]
type = "int"
default = 3
min = 1
max = 10

[settings.text]
type = "string"
default = "hi"

[settings.mode]
type = "choice"
options = ["a", "b", "c"]
default = "b"

[settings.boost]
type = "key"
default = 16
)");
	ASSERT_TRUE(p.manifest) << (p.errors.empty() ? "" : p.errors[0]);
	const auto& s = p.manifest->settings;
	ASSERT_EQ(s.size(), 6u);
	using T = SettingDecl::Type;
	EXPECT_EQ(s[0].key, "zeta");		// The file's order, not sorted
	EXPECT_EQ(s[0].name, "zeta");		// Default name: the key
	EXPECT_EQ(s[0].type, T::Bool);
	EXPECT_TRUE(s[0].boolDefault);
	EXPECT_EQ(s[1].name, "Alpha");
	EXPECT_EQ(s[1].type, T::Float);
	EXPECT_DOUBLE_EQ(s[1].floatDefault, 0.5);
	EXPECT_DOUBLE_EQ(s[1].max, 1.0);
	EXPECT_EQ(s[1].format, "%.1f");
	EXPECT_EQ(s[1].module, "Other");
	EXPECT_EQ(s[2].intDefault, 3);
	EXPECT_EQ(s[3].stringDefault, "hi");
	EXPECT_EQ(s[4].type, T::Choice);
	EXPECT_EQ(s[4].intDefault, 1);		// The index of "b"
	EXPECT_EQ(s[4].options.size(), 3u);
	EXPECT_EQ(s[5].type, T::Key);
	EXPECT_EQ(s[5].intDefault, 16);
}

TEST(Manifest, ReportsSettingMistakes)
{
	const std::string head = "id = \"hello\"\nversion = \"1.0.0\"\n";
	struct Case
	{
		const char* toml;
		const char* message;
	};
	const Case cases[] = {
		{"[settings.a1]\ndefault = [1]", "type must be"},
		{"[settings.a1]\ntype = \"colour\"\ndefault = 1", "not 'colour'"},
		{"[settings.a1]\ntype = \"bool\"", "default is required"},
		{"[settings.a1]\ntype = \"bool\"\ndefault = 1", "true or false"},
		{"[settings.a1]\ndefault = 1\nrange = [0, 3]\nstep = 0.5", ".step must be positive"},
		{"[settings.a1]\ntype = \"int\"\ndefault = 1\nmin = 0", "go together"},
		{"[settings.a1]\ntype = \"int\"\ndefault = 1\nmin = 5\nmax = 2", "below max"},
		{"[settings.a1]\ntype = \"int\"\ndefault = 20\nmin = 0\nmax = 10", "outside min..max"},
		{"[settings.a1]\ntype = \"float\"\ndefault = \"x\"\nmin = 0\nmax = 1", "must be a number"},
		{"[settings.a1]\ntype = \"choice\"\ndefault = \"x\"", "needs options"},
		{"[settings.a1]\ntype = \"choice\"\noptions = [\"a\"]\ndefault = \"x\"", "not one of the options"},
		{"[settings.a1]\ntype = \"key\"\ndefault = -1", "key code"},
		{"[settings.a1]\ntype = \"bool\"\ndefault = true\nname = \"N\"\n[settings.b1]\ntype = \"bool\"\ndefault = true\nname = \"N\"", "also named 'N'"},
		{"[settings.Bad]\ntype = \"bool\"\ndefault = true", "a setting key"},
		{"settings = 3", "settings must be tables"},
	};
	for (const Case& c : cases) {
		const std::string text = head + c.toml;
		const Parsed p = Parse(text);
		EXPECT_FALSE(p.manifest) << c.toml;
		EXPECT_TRUE(HasMessage(p.errors, c.message)) << c.toml << "\nexpected: " << c.message
													 << "\ngot: " << (p.errors.empty() ? "nothing" : p.errors[0]);
	}
	const Parsed warn = Parse(head + "[settings.a1]\ntype = \"bool\"\ndefault = true\ncolour = 1\nmin = 2");
	ASSERT_TRUE(warn.manifest);
	EXPECT_TRUE(HasMessage(warn.warnings, "unknown key 'colour'"));
	EXPECT_TRUE(HasMessage(warn.warnings, "min and max are for int and float"));
}

TEST(Manifest, ReadsExternalDeclarationsAndRejectsUnsafePaths)
{
	namespace fs = std::filesystem;
	const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
	const auto root = fs::temp_directory_path() / ("mirage-split-manifest-" + std::to_string(stamp));
	const auto mod = root / "cryptigo.field-lab";
	fs::create_directories(mod / "config");
	fs::create_directory(mod / "scripts");
	std::ofstream(mod / "scripts/main.lua") << "-- fixture";
	const std::string head =
		"id = \"cryptigo.field-lab\"\nversion = \"1.0.0\"\nsettings = \"config/settings.toml\"\n";
	const auto write = [&](std::string_view actionsPath) {
		std::ofstream(mod / "mod.toml") << head << "actions = \"" << actionsPath <<
			"\"\n[entrypoints]\nlua = \"scripts/main.lua\"\n";
	};
	write("config/actions.toml");
	std::ofstream(mod / "config/actions.toml") <<
		"deploy = \"F6\"\n[scanner]\nkey = \"Ctrl+F6\"\nlabel = \"Toggle Scanner\"\n";
	std::ofstream(mod / "config/settings.toml") <<
		"hud = true\ncount = 2\n[volume]\ndefault = 0.5\nrange = [0.0, 1.0]\nstep = 0.05\n"
		"[scanner_mode]\ndefault = \"normal\"\noptions = [\"normal\", \"advanced\"]\n"
		"[scanner_key]\ntype = \"keybind\"\ndefault = \"Ctrl+F7\"\n";

	const auto parsed = Load(mod);
	EXPECT_TRUE(parsed.manifest) << (parsed.errors.empty() ? "" : parsed.errors.front());
	if (parsed.manifest) {
		const auto& m = *parsed.manifest;
		EXPECT_EQ(m.lua, "scripts/main.lua");
		EXPECT_EQ(m.actionsFile, fs::path("config/actions.toml"));
		if (m.actions.size() == 2) {
			EXPECT_EQ(m.actions[1].label, "Toggle Scanner");
			EXPECT_EQ(m.actions[1].chord.engineKey, "f6");
			EXPECT_EQ(m.actions[1].chord.modifiers, keys::kCtrl);
		} else ADD_FAILURE() << "expected two actions";
		if (m.settings.size() == 5) {
			EXPECT_TRUE(m.settings[0].boolDefault);
			EXPECT_FALSE(m.settings[1].hasRange);
			EXPECT_DOUBLE_EQ(m.settings[2].step, 0.05);
			EXPECT_EQ(m.settings[3].type, SettingDecl::Type::Choice);
			const auto binding = keys::ParseChord("Ctrl+F7");
			EXPECT_EQ(m.settings[4].intDefault, binding->vk | binding->modifiers);
		} else ADD_FAILURE() << "expected five settings";
	}
	write("config/missing.toml");
	EXPECT_TRUE(HasMessage(Load(mod).errors, "missing.toml"));
	write("../outside.toml");
	EXPECT_TRUE(HasMessage(Load(mod).errors, "inside the mod folder"));
	write("C:/outside.toml");
	EXPECT_FALSE(Load(mod).manifest);
	fs::remove_all(root);
}

TEST(Manifest, RejectsBadCompactDeclarations)
{
	const std::string head = "id = \"sample\"\nversion = \"1.0.0\"\n";
	EXPECT_FALSE(Parse(head + "[actions]\ndeploy = \"Ctrl+Unknown\"").manifest);
	EXPECT_FALSE(Parse(head + "[actions]\n\"x.y\" = \"F6\"").manifest);
	EXPECT_FALSE(Parse(head + "[actions]\ndeploy = \"Ctrl+ctrl+F6\"").manifest);
	EXPECT_FALSE(Parse(head + "[settings.mode]\ndefault = \"a\"\noptions = [\"a\", \"a\"]").manifest);
	EXPECT_FALSE(Parse(head + "[settings.speed]\ndefault = nan\nrange = [0, 1]").manifest);
	EXPECT_FALSE(Parse(head + "[settings.key]\ntype = \"keybind\"\ndefault = \"Ctrl+Unknown\"").manifest);
	EXPECT_FALSE(Parse(head + "lua = \"main.lua\"\n[entrypoints]\nlua = \"scripts/main.lua\"").manifest);
}

// The mod manager's off list: written and read back; an empty folder has none; garbage reads as none
TEST(Manifest, DisabledListRoundTrip)
{
	const auto dir = std::filesystem::temp_directory_path() / "mirage_test_disabled";
	std::filesystem::create_directories(dir);
	std::filesystem::remove(dir / "disabled.toml");
	EXPECT_TRUE(ReadDisabled(dir).empty());
	ASSERT_TRUE(WriteDisabled(dir, {"hello", "retexture"}));
	EXPECT_EQ(ReadDisabled(dir), (std::set<std::string>{"hello", "retexture"}));
	ASSERT_TRUE(WriteDisabled(dir, {}));
	EXPECT_TRUE(ReadDisabled(dir).empty());
	std::ofstream(dir / "disabled.toml") << "off = [ this is not toml";
	EXPECT_TRUE(ReadDisabled(dir).empty());
	std::filesystem::remove_all(dir);
}

TEST(Manifest, DeclaredActions)
{
	const Parsed p = Parse(R"(
id = "jumper"
version = "1.0.0"

[actions.double_jump]
key = "SpaceBar"
description = "Jump again in the air"

[actions.dash]
key = "Q"
color = "red"

[actions.nokey]
description = "No key"
)");
	ASSERT_FALSE(p.manifest.has_value());       // nokey has no key
	ASSERT_EQ(p.errors.size(), 1u);
	EXPECT_NE(p.errors[0].find("actions.nokey.key"), std::string::npos);
	ASSERT_EQ(p.warnings.size(), 1u);           // dash's unknown key
	EXPECT_NE(p.warnings[0].find("color"), std::string::npos);

	const Parsed ok = Parse(R"(
id = "jumper"
version = "1.0.0"
[actions.double_jump]
key = "SpaceBar"
description = "Jump again in the air"
[actions.dash]
key = "Q"
)");
	ASSERT_TRUE(ok.manifest.has_value());
	ASSERT_EQ(ok.manifest->actions.size(), 2u);
	EXPECT_EQ(ok.manifest->actions[0].name, "double_jump");
	EXPECT_EQ(ok.manifest->actions[0].key, "SpaceBar");
	EXPECT_EQ(ok.manifest->actions[0].description, "Jump again in the air");
	EXPECT_EQ(ok.manifest->actions[1].name, "dash");
	EXPECT_EQ(ok.manifest->actions[1].key, "Q");
}
