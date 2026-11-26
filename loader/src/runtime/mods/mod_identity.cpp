// Native mods' MEMID identities: read before the DLL loads, checked, registered (see mod_identity.h).

#include "runtime/mods/mod_identity.h"

#include <mirage/api.h>
#include <memid/memid.hpp>
#include <spdlog/spdlog.h>

#include <map>
#include <mutex>

namespace mirage::mods::identity
{
	namespace
	{
		memid::Registry g_registry;					// Identified mods, keyed by MEMID UUID (module: the Mirage id)
		std::mutex g_lock;
		std::map<std::string, ModIdentity> g_byMod;	// Every checked mod, legacy ones included

		ModIdentity From(const std::string& mod, const memid::Descriptor& d, std::size_t custom)
		{
			ModIdentity i;
			i.mod = mod;
			i.status = Status::identified;
			i.uuid = d.mod_id.to_string();
			i.reverse_domain = d.reverse_domain;
			i.name = d.name;
			i.publisher = d.publisher;
			i.publisher_uuid = d.publisher_id.nil() ? std::string() : d.publisher_id.to_string();
			i.homepage = d.homepage;
			i.version = d.version.to_string();
			i.interop_min = d.interop_min;
			i.interop_max = d.interop_max;
			i.capabilities = d.capabilities;
			i.custom_entries = custom;
			return i;
		}

		void Remember(ModIdentity i)
		{
			std::lock_guard lock(g_lock);
			g_byMod[i.mod] = std::move(i);
		}

		ModIdentity Unidentified(const std::string& mod, Status status, std::string message)
		{
			ModIdentity i;
			i.mod = mod;
			i.status = status;
			i.message = std::move(message);
			return i;
		}
	}

	std::string Check(const std::string& mod, const std::filesystem::path& dll)
	{
		Forget(mod);	// A reload reads the new build
		const memid::Inspection in = memid::inspect_file(dll);
		if (in.file_error != memid::ErrorCode::none) {
			// Not a readable PE file: LoadLibrary reports it better; the identity is just unknown
			spdlog::warn("[mod {}] MEMID: can't read {}: {}", mod, dll.filename().string(), in.file_message);
			Remember(Unidentified(mod, Status::malformed, in.file_message));
			return {};
		}
		if (!in.has_identity_section) {
			spdlog::info("[mod {}] MEMID: no embedded identity (a legacy mod)", mod);
			Remember(Unidentified(mod, Status::legacy, "no .memid section"));
			return {};
		}
		if (!in.descriptor || !in.validation.ok()) {
			std::string why = in.descriptor ? std::string("it doesn't validate") : in.identity_message;
			for (const memid::Issue& issue : in.validation.issues)
				if (issue.severity == memid::Issue::Severity::error) why += "; " + issue.message;
			spdlog::warn("[mod {}] MEMID: its identity is unusable ({}): loaded as a legacy mod", mod, why);
			Remember(Unidentified(mod, Status::malformed, why));
			return {};
		}
		const memid::Descriptor& d = *in.descriptor;
		for (const memid::Issue& w : in.identity_warnings) spdlog::warn("[mod {}] MEMID: {}", mod, w.message);
		if (!in.custom.ok())
			for (const memid::Issue& issue : in.custom.issues) spdlog::warn("[mod {}] MEMID custom metadata: {}", mod, issue.message);

		// Compatibility: this is a 32-bit Windows game running Mirage's ABI
		if (!memid::supports_architecture(d, memid::Architecture::x86) || !memid::supports_os(d, memid::OperatingSystem::windows))
			return "its MEMID identity says it is built for another platform";
		if (d.game_id != memid::game::none && d.game_id != memid::game::mirrors_edge_2008_pc)
			return "its MEMID identity says it is for another game (" + std::to_string(d.game_id) + ")";
		if ((d.protocol_flags & memid::protocol::mirage_api) && !memid::supports_interop(d, MIRAGE_ABI_VERSION))
			return "its MEMID identity supports Mirage ABI " + std::to_string(d.interop_min) + " to " +
				   std::to_string(d.interop_max) + ", this runtime has " + std::to_string(MIRAGE_ABI_VERSION);

		const memid::RegisterResult r = g_registry.register_identity(d, mod);
		if (!r) return "its MEMID identity can't be registered: " + r.message;
		spdlog::info("[mod {}] MEMID: {} {} ({}, {})", mod, d.name, d.version.to_string(), d.reverse_domain, d.mod_id.to_string());
		Remember(From(mod, d, in.custom.metadata.size()));
		return {};
	}

	void Forget(const std::string& mod)
	{
		g_registry.unregister_module(mod);
		std::lock_guard lock(g_lock);
		g_byMod.erase(mod);
	}

	std::optional<ModIdentity> Find(const std::string& mod)
	{
		std::lock_guard lock(g_lock);
		const auto it = g_byMod.find(mod);
		if (it == g_byMod.end()) return std::nullopt;
		return it->second;
	}

	std::optional<ModIdentity> FindByUuid(const std::string& uuid)
	{
		const auto id = memid::Uuid::parse(uuid);
		if (!id) return std::nullopt;
		const memid::IdentityPtr e = g_registry.find_identity(*id);
		return e ? Find(e->module) : std::nullopt;
	}

	std::vector<ModIdentity> All()
	{
		std::lock_guard lock(g_lock);
		std::vector<ModIdentity> out;
		for (const auto& [mod, i] : g_byMod) out.push_back(i);
		return out;
	}
}
