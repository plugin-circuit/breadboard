#include "AgentServer.h"

#include "AgentSocket.h"

#include <choc/text/choc_JSON.h>

#include <chrono>

namespace breadboard {

AgentServer::AgentServer() {
	static std::atomic<int> counter{0};
	const auto folder = agent::socketFolder();
	if (folder.empty()) return;
	path_ = folder + "/" + std::to_string(getpid()) + "-" + std::to_string(++counter);
	unlink(path_.c_str()); // left by a crashed process that had our number
	listener_ = agent::openSocket();
	const auto address = agent::addressOf(path_);
	if (listener_ < 0 || bind(listener_, (const sockaddr *)&address, sizeof(address)) != 0 || listen(listener_, 8) != 0) return;
	thread_ = std::thread([this] { run(); });
}

AgentServer::~AgentServer() {
	{
		std::lock_guard lock(mutex_);
		stop_ = true;
	}
	answered_.notify_all();
	if (thread_.joinable()) thread_.join();
	if (listener_ >= 0) close(listener_);
	if (!path_.empty()) unlink(path_.c_str());
}

void AgentServer::run() {
	while (!stop_) {
		pollfd p{listener_, POLLIN, 0};
		if (poll(&p, 1, 100) <= 0) continue;
		const int fd = accept(listener_, nullptr, nullptr);
		if (fd < 0) continue;
		const int on = 1;
		setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
		if (const auto request = agent::receiveLine(fd, 1000)) agent::sendLine(fd, answerFor(*request));
		close(fd);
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
	return stop_ ? R"({"error":"The Breadboard window was closed"})" : R"({"error":"Breadboard didn't answer within 30 seconds"})";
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
