#pragma once
// A child process whose output the test reads. Its input stays open until it ends or is killed.
#include <string>
#include <vector>

#if defined(_WIN32)
#	ifndef NOMINMAX
#		define NOMINMAX
#	endif
#	include <windows.h>
#else
#	include <csignal>
#	include <spawn.h>
#	include <sys/wait.h>
#	include <unistd.h>
extern char **environ;
#endif

class Process {
public:
	// `piped`: its output comes to readLine() instead of ours, and its input is a pipe
	Process(const std::vector<std::string> &command, bool piped) {
#if defined(_WIN32)
		std::string line;
		for (const auto &word : command) line += "\"" + word + "\" ";
		SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
		STARTUPINFOA start{};
		start.cb = sizeof(start);
		HANDLE childIn = nullptr, childOut = nullptr;
		if (piped) {
			CreatePipe(&childIn, &in_, &inherit, 0);
			CreatePipe(&out_, &childOut, &inherit, 0);
			SetHandleInformation(in_, HANDLE_FLAG_INHERIT, 0);
			SetHandleInformation(out_, HANDLE_FLAG_INHERIT, 0);
			start.dwFlags = STARTF_USESTDHANDLES;
			start.hStdInput = childIn, start.hStdOutput = childOut, start.hStdError = GetStdHandle(STD_ERROR_HANDLE);
		}
		PROCESS_INFORMATION info{};
		if (CreateProcessA(nullptr, line.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &start, &info)) {
			process_ = info.hProcess;
			CloseHandle(info.hThread);
		}
		if (piped) CloseHandle(childIn), CloseHandle(childOut);
#else
		std::vector<char *> words;
		for (const auto &word : command) words.push_back(const_cast<char *>(word.c_str()));
		words.push_back(nullptr);
		int in[2], out[2];
		posix_spawn_file_actions_t actions;
		posix_spawn_file_actions_init(&actions);
		if (piped && pipe(in) == 0 && pipe(out) == 0) {
			posix_spawn_file_actions_adddup2(&actions, in[0], 0);
			posix_spawn_file_actions_adddup2(&actions, out[1], 1);
			for (int fd : {in[0], in[1], out[0], out[1]}) posix_spawn_file_actions_addclose(&actions, fd);
		}
		if (posix_spawn(&process_, words[0], &actions, nullptr, words.data(), environ) != 0) process_ = 0;
		posix_spawn_file_actions_destroy(&actions);
		if (piped) close(in[0]), close(out[1]), in_ = in[1], out_ = out[0];
#endif
	}
	bool started() const { return process_ != 0; }

	std::string readLine() {
		std::string line;
		for (char c = 0; line.size() < (1 << 20);) {
#if defined(_WIN32)
			DWORD n = 0;
			if (!ReadFile(out_, &c, 1, &n, nullptr) || n != 1 || c == '\n') break;
#else
			if (read(out_, &c, 1) != 1 || c == '\n') break;
#endif
			line += c;
		}
		return line;
	}
	void write(const std::string &text) {
#if defined(_WIN32)
		DWORD n = 0;
		WriteFile(in_, text.data(), DWORD(text.size()), &n, nullptr);
#else
		(void)!::write(in_, text.data(), text.size());
#endif
	}
	bool running() {
		if (ended_) return false;
#if defined(_WIN32)
		DWORD code = 0;
		if (WaitForSingleObject(process_, 0) == WAIT_TIMEOUT) return true;
		GetExitCodeProcess(process_, &code);
		status = int(code);
#else
		int code = 0;
		if (waitpid(process_, &code, WNOHANG) == 0) return true;
		status = WIFEXITED(code) ? WEXITSTATUS(code) : -1;
#endif
		ended_ = true;
		return false;
	}
	void kill() {
#if defined(_WIN32)
		TerminateProcess(process_, 1);
		WaitForSingleObject(process_, INFINITE);
#else
		::kill(process_, SIGTERM);
		waitpid(process_, nullptr, 0);
#endif
		ended_ = true;
	}

	int status = -1;

private:
#if defined(_WIN32)
	HANDLE process_ = nullptr, in_ = nullptr, out_ = nullptr;
#else
	pid_t process_ = 0;
	int in_ = -1, out_ = -1;
#endif
	bool ended_ = false;
};
