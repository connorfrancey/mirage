#pragma once

#include <atomic>
#include <mutex>
#include <thread>

namespace mirage::repl
{
	class PipeServer
	{
	public:
		void SetEnabled(bool enabled);
		bool Listening() const { return listening_.load(); }
	private:
		void Run(std::stop_token stop);
		std::atomic<bool> listening_{false};
		std::mutex lock_;
		std::jthread worker_;
	};
}
