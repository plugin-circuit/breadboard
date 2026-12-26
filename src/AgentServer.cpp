#include "AgentServer.h"

#include "AgentSocket.h"

#include <choc/text/choc_JSON.h>

#include <chrono>
#include <utility>

namespace breadboard {

AgentServer::AgentServer() {
	static std::atomic<int> counter{0};
	const auto folder = agent::socketFolder();
	if (folder.empty()) return;
	// a DAW may hold several of our binaries (each format, Plugin Circuit too), and each counts for itself
	const auto binary = (reinterpret_cast<std::uintptr_t>(&counter) >> 12) % 1000000;
	path_ = folder + "/" + std::to_string(platform::processId()) + "-" + std::to_string(binary) + "-" + std::to_string(++counter);
	agent::remove(path_); // left by a crashed process that had our number
	const auto address = agent::addressOf(path_);
	const auto listener = address ? agent::openSocket() : agent::kNoSocket;
	if (listener == agent::kNoSocket) return;
	listener_ = std::uintptr_t(listener) + 1;
	if (bind(listener, (const sockaddr *)&*address, sizeof(*address)) != 0 || listen(listener, 8) != 0) return;
	thread_ = std::thread([this] { run(); });
}

AgentServer::~AgentServer() {
	{
		std::lock_guard lock(mutex_);
		stop_ = true;
	}
	answered_.notify_all();
	if (thread_.joinable()) thread_.join();
	if (listener_) agent::closeSocket(agent::Socket(listener_ - 1));
	if (!path_.empty()) agent::remove(path_);
}

void AgentServer::run() {
	const auto listener = agent::Socket(listener_ - 1);
	while (!stop_) {
		pollfd p{listener, POLLIN, 0};
		if (agent::waitFor(&p, 100) <= 0) continue;
		const auto peer = accept(listener, nullptr, nullptr);
		if (peer == agent::kNoSocket) continue;
		agent::quietly(peer);
		if (const auto request = agent::receiveLine(peer, 1000)) agent::sendLine(peer, answerFor(*request));
		agent::closeSocket(peer);
	}
}

std::string AgentServer::answerFor(const std::string &text) {
	choc::value::Value request;
	try {
		request = choc::json::parse(text);
	} catch (const std::exception &) {
		return R"({"error":"not JSON"})";
	}
	std::unique_lock lock(mutex_);
	request_ = std::move(request);
	answer_.reset();
	waiting_ = true;
	answered_.wait_for(lock, std::chrono::seconds(30), [this] { return answer_ || stop_; });
	waiting_ = false;
	request_.reset();
	if (answer_) return *std::exchange(answer_, {});
	return stop_ ? R"({"error":"The window was closed"})" : R"({"error":"The window didn't answer within 30 seconds"})";
}

std::optional<choc::value::Value> AgentServer::take() {
	std::lock_guard lock(mutex_);
	return std::exchange(request_, {});
}

void AgentServer::reply(const choc::value::ValueView &answer) {
	{
		std::lock_guard lock(mutex_);
		if (!waiting_) return;
		answer_ = choc::json::toString(answer);
	}
	answered_.notify_all();
}

} // namespace breadboard
