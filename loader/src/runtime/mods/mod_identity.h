#pragma once
// Native mods' MEMID identities (the Mirror's Edge Mod Identifier, its own library: ../lib/MEMID). A native mod's DLL
// is read before it loads, without running it: an identity in its .memid section is checked against this game and
// runtime and registered under the mod's id until the mod unloads.
//
// Policy (MEMID's docs/INTEGRATION.md, "In MIRAGE"):
//   no .memid section                 legacy: loads as before, logged once
//   unreadable or invalid descriptor  loads as legacy, with a warning (the identity is not used)
//   built for another architecture, another game, or a Mirage ABI outside its interop range: refused
//   a mod UUID another loaded mod already has: refused
// A valid identity is a claim by the binary, not proof of who made it: nothing here trusts a mod more for having one.
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace mirage::mods::identity
{
	enum class Status { legacy, malformed, identified };

	// What MIRAGE exposes of a mod's identity (MEMID's descriptor stays inside runtime/mods/mod_identity.cpp)
	struct ModIdentity
	{
		std::string mod;			// The mod's Mirage id (mod.toml)
		Status status = Status::legacy;
		std::string message;		// Why legacy or malformed
		std::string uuid;			// "6f9619ff-..." (identified only)
		std::string reverse_domain, name, publisher, publisher_uuid, homepage, version;
		unsigned interop_min = 0, interop_max = 0;
		unsigned long long capabilities = 0;
		std::size_t custom_entries = 0;	// Entries in its .memidx section
	};

	// Reads `dll` for mod `mod` and registers what it finds. "" when the mod may load, else why not. Game thread.
	std::string Check(const std::string& mod, const std::filesystem::path& dll);
	// The mod's identity is dropped (it unloaded, or failed to load)
	void Forget(const std::string& mod);

	// Any thread
	std::optional<ModIdentity> Find(const std::string& mod);
	std::optional<ModIdentity> FindByUuid(const std::string& uuid);
	std::vector<ModIdentity> All();
}
