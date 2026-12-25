#pragma once
// How breadboard-mcp reaches a Breadboard window: a Unix socket per window in a folder only this user can open. One
// connection carries one request: a line of JSON each way.
#include <cerrno>
#include <cstdint>
#include <optional>
#include <string>

#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace breadboard::agent {

inline constexpr size_t kMaxMessage = 8u << 20;

// In /tmp: socket paths must stay under 104 characters, which a home folder can't promise. "" if someone else made it.
inline std::string socketFolder() {
	const std::string dir = "/tmp/plugincircuit-breadboard-" + std::to_string(getuid());
	mkdir(dir.c_str(), 0700);
	struct stat info {};
	if (lstat(dir.c_str(), &info) != 0 || !S_ISDIR(info.st_mode) || info.st_uid != getuid() || (info.st_mode & 077)) return {};
	return dir;
}

inline sockaddr_un addressOf(const std::string &path) {
	sockaddr_un a{};
	a.sun_family = AF_UNIX;
	path.copy(a.sun_path, sizeof(a.sun_path) - 1);
	return a;
}

inline int openSocket() {
	const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
	const int on = 1;
	if (fd >= 0) setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on)); // a vanished peer is an error, not a signal
	return fd;
}

inline bool sendLine(int fd, std::string text) {
	text += '\n';
	for (size_t at = 0; at < text.size();) {
		const auto n = send(fd, text.data() + at, text.size() - at, 0);
		if (n < 0 && errno == EINTR) continue;
		if (n <= 0) return false;
		at += size_t(n);
	}
	return true;
}

// Waits up to `timeoutMs` for each part of the line.
inline std::optional<std::string> receiveLine(int fd, int timeoutMs) {
	std::string text;
	char buffer[16384];
	while (text.size() < kMaxMessage) {
		pollfd p{fd, POLLIN, 0};
		const int ready = poll(&p, 1, timeoutMs);
		if (ready < 0 && errno == EINTR) continue;
		if (ready <= 0) return {};
		const auto n = recv(fd, buffer, sizeof(buffer), 0);
		if (n <= 0) return {};
		text.append(buffer, size_t(n));
		if (const auto end = text.find('\n'); end != std::string::npos) return text.substr(0, end);
	}
	return {};
}

} // namespace breadboard::agent
