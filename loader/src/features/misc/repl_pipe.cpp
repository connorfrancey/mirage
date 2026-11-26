#include "features/misc/repl_pipe.h"
#include "game/game.h"
#include "runtime/lua/repl.h"
#include "util/glz_compat.h"

#include <Windows.h>
#include <sddl.h>
#include <spdlog/spdlog.h>

#include <chrono>
#include <memory>
#include <mutex>
#include <string>

namespace mirage::repl
{
	namespace
	{
		using namespace std::chrono_literals;
		using Clock = std::chrono::steady_clock;
		constexpr DWORD kRequestSize = 8192;
		constexpr DWORD kPipeCapacity = 262144;

		struct Handle { HANDLE value; ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); } };
		struct Local { void* value; ~Local() { if (value) LocalFree(value); } };

		PSECURITY_DESCRIPTOR OwnerOnly()
		{
			Handle token{nullptr};
			if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token.value)) return nullptr;
			DWORD size = 0;
			GetTokenInformation(token.value, TokenUser, nullptr, 0, &size);
			if (!size) return nullptr;
			Local user{LocalAlloc(LPTR, size)};
			if (!user.value || !GetTokenInformation(token.value, TokenUser, user.value, size, &size)) return nullptr;
			wchar_t* sid = nullptr;
			if (!ConvertSidToStringSidW(static_cast<TOKEN_USER*>(user.value)->User.Sid, &sid)) return nullptr;
			Local ownedSid{sid};
			const std::wstring acl = std::wstring(L"D:P(A;;GA;;;") + sid + L")";
			PSECURITY_DESCRIPTOR descriptor = nullptr;
			return ConvertStringSecurityDescriptorToSecurityDescriptorW(acl.c_str(), SDDL_REVISION_1, &descriptor, nullptr)
				? descriptor : nullptr;
		}

		bool Read(HANDLE pipe, char* bytes, DWORD capacity, DWORD& size, std::stop_token stop, Clock::time_point deadline)
		{
			while (!stop.stop_requested() && Clock::now() < deadline) {
				if (ReadFile(pipe, bytes, capacity, &size, nullptr)) return true;
				if (GetLastError() != ERROR_NO_DATA) return false;
				std::this_thread::sleep_for(10ms);
			}
			return false;
		}

		struct Pending
		{
			std::atomic<bool> cancelled{false};
			std::mutex lock;
			bool ready = false;
			mods::EvalResult result;
		};

		mods::EvalResult Dispatch(std::string code, std::stop_token stop)
		{
			auto pending = std::make_shared<Pending>();
			game::RunOnGameThread([pending, code = std::move(code)] {
				if (pending->cancelled.load()) return;
				auto result = Evaluate(code);
				std::lock_guard lock(pending->lock);
				pending->result = std::move(result);
				pending->ready = true;
			});
			const auto deadline = Clock::now() + 8s;
			while (!stop.stop_requested() && Clock::now() < deadline) {
				{
					std::lock_guard lock(pending->lock);
					if (pending->ready) return std::move(pending->result);
				}
				std::this_thread::sleep_for(10ms);
			}
			pending->cancelled.store(true);
			return {false, {}, "The game thread did not answer in time", {}};
		}
	}

	void PipeServer::SetEnabled(bool enabled)
	{
		std::lock_guard lock(lock_);
		if (enabled && !worker_.joinable()) worker_ = std::jthread([this](std::stop_token stop) { Run(stop); });
		if (!enabled && worker_.joinable()) {
			worker_.request_stop();
			worker_.join();
		}
	}

	void PipeServer::Run(std::stop_token stop)
	{
		Local acl{OwnerOnly()};
		if (!acl.value) { spdlog::error("REPL: could not restrict the pipe to the game account"); return; }
		SECURITY_ATTRIBUTES scope{sizeof scope, acl.value, FALSE};
		const std::wstring path = L"\\\\.\\pipe\\mirage-repl-" + std::to_wstring(GetCurrentProcessId());
		const Handle pipe{CreateNamedPipeW(path.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
			PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_NOWAIT | PIPE_REJECT_REMOTE_CLIENTS, 1,
			kPipeCapacity, kRequestSize, 0, &scope)};
		if (pipe.value == INVALID_HANDLE_VALUE) { spdlog::error("REPL: pipe creation failed ({})", GetLastError()); return; }
		listening_.store(true);
		while (!stop.stop_requested()) {
			const bool listening = ConnectNamedPipe(pipe.value, nullptr) != FALSE;
			const DWORD status = listening ? ERROR_PIPE_LISTENING : GetLastError();
			if (status != ERROR_PIPE_CONNECTED) {
				if (status == ERROR_NO_DATA) DisconnectNamedPipe(pipe.value);
				std::this_thread::sleep_for(20ms);
				continue;
			}
			char request[kRequestSize];
			DWORD count = 0;
			if (Read(pipe.value, request, sizeof request, count, stop, Clock::now() + 2s) && count) {
				const auto result = Dispatch(std::string(request, count), stop);
				jc::json reply = jc::new_object();
				reply["ok"] = result.ok;
				reply["value"] = result.value;
				reply["error"] = result.error;
				reply["printed"] = result.printed;
				std::string bytes = jc::dump(reply);
				bytes += '\n';
				DWORD written = 0;
				if (!stop.stop_requested() && WriteFile(pipe.value, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) &&
					written == bytes.size()) {
					char ack = 0;
					Read(pipe.value, &ack, 1, count, stop, Clock::now() + 2s);
				}
			}
			DisconnectNamedPipe(pipe.value);
		}
		listening_.store(false);
	}
}
