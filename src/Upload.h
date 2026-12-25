#pragma once
// Sends a bundle to Plugin Circuit's catalog (POST /v1/uploads, see the website repo's docs/API.md). Main thread.
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace breadboard {

class Upload {
public:
	struct Request {
		std::string api, user, meta; // meta: UploadMeta as JSON
		std::vector<uint8_t> bundle;
	};
	struct Result {
		int status = 0; // 0: no answer, `body` says why
		std::string body;
	};
	static std::unique_ptr<Upload> start(const Request &request);
	virtual ~Upload() = default; // cancels
	virtual std::optional<Result> take() = 0; // once, when it is over
};

} // namespace breadboard
