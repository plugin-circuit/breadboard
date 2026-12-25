#pragma once
// Takes requests from AI agents (through breadboard-mcp) while the window is open. A thread does the socket work; the
// main thread fetches each request with take() and answers it, then or later, with reply(). One request at a time.
#include <choc/containers/choc_Value.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace breadboard {

class AgentServer {
public:
	AgentServer();
	~AgentServer();

	std::optional<choc::value::Value> take();
	void reply(const choc::value::ValueView &answer); // ignored if nobody waits any more

private:
	void run();
	std::string answerFor(const std::string &request);

	std::string path_;
	std::uintptr_t listener_ = 0; // the socket + 1: this header stays free of <winsock2.h>
	std::atomic<bool> stop_{false};
	std::thread thread_;
	std::mutex mutex_;
	std::condition_variable answered_;
	std::optional<choc::value::Value> request_;
	std::optional<std::string> answer_;
	bool waiting_ = false;
};

} // namespace breadboard
