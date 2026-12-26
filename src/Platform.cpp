#include "Platform.h"

#if defined(_WIN32)
#	ifndef NOMINMAX
#		define NOMINMAX
#	endif
#	include <windows.h>
#else
#	include <dlfcn.h>
#	include <unistd.h>
#	if defined(__linux__)
#		include <link.h>
#	endif
#endif

// next to the binary; Plugin Circuit, which has the page as a view, sets its own
#ifndef BREADBOARD_RESOURCES
#	define BREADBOARD_RESOURCES "Breadboard.resources"
#endif

namespace breadboard::platform {

namespace fs = std::filesystem;

fs::path binary() {
	static const char anchor = 0;
#if defined(_WIN32)
	HMODULE module = nullptr;
	if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&anchor), &module)) return {};
	std::wstring name(32768, L'\0');
	name.resize(GetModuleFileNameW(module, name.data(), DWORD(name.size())));
	return name;
#else
	std::error_code ec;
#	if defined(__linux__)
	// the program itself has no name here; dladdr would say what it was started as, which may not be a path
	struct Found {
		uintptr_t address;
		std::string name;
		bool program = false;
	} found{reinterpret_cast<uintptr_t>(&anchor), {}};
	dl_iterate_phdr([](dl_phdr_info *info, size_t, void *data) {
		auto &f = *static_cast<Found *>(data);
		for (int i = 0; i < info->dlpi_phnum; ++i) {
			const auto &part = info->dlpi_phdr[i];
			const auto from = info->dlpi_addr + part.p_vaddr;
			if (part.p_type != PT_LOAD || f.address < from || f.address >= from + part.p_memsz) continue;
			f.name = info->dlpi_name ? info->dlpi_name : "";
			f.program = f.name.empty();
			return 1;
		}
		return 0;
	}, &found);
	return fs::canonical(found.program ? "/proc/self/exe" : found.name, ec);
#	else
	Dl_info info{};
	if (!dladdr(&anchor, &info) || !info.dli_fname) return {};
	return fs::canonical(info.dli_fname, ec);
#	endif
#endif
}

fs::path resources() {
	const auto folder = binary().parent_path();
#if !defined(__APPLE__)
	if (folder.filename() == BREADBOARD_RESOURCES) return folder; // breadboard-mcp
	return folder / BREADBOARD_RESOURCES;
#else
	return folder.parent_path() / "Resources" / "breadboard";
#endif
}

fs::path helper() {
#if defined(_WIN32)
	return resources() / "breadboard-mcp.exe";
#elif defined(__APPLE__)
	return binary().parent_path() / "breadboard-mcp";
#else
	return resources() / "breadboard-mcp";
#endif
}

bool isAudioUnit() { return binary().parent_path().parent_path().parent_path().extension() == ".component"; }

int processId() {
#if defined(_WIN32)
	return int(GetCurrentProcessId());
#else
	return int(getpid());
#endif
}

std::string text(const fs::path &path) {
	const auto s = path.u8string();
	return {reinterpret_cast<const char *>(s.data()), s.size()};
}
fs::path path(const std::string &utf8) { return fs::path(std::u8string(reinterpret_cast<const char8_t *>(utf8.data()), utf8.size())); }

} // namespace breadboard::platform
