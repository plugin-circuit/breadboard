#include "Upload.h"

#import <Foundation/Foundation.h>

#include <mutex>
#include <utility>

namespace breadboard {

namespace {

struct Shared {
	std::mutex mutex;
	std::optional<Upload::Result> result;
};

class MacUpload final : public Upload {
public:
	explicit MacUpload(const Request &r) {
		NSString *boundary = [@"breadboard-" stringByAppendingString:NSUUID.UUID.UUIDString];
		NSMutableData *body = [NSMutableData data];
		auto text = [&](NSString *s) { [body appendData:[s dataUsingEncoding:NSUTF8StringEncoding]]; };
		text([NSString stringWithFormat:@"--%@\r\nContent-Disposition: form-data; name=\"meta\"\r\n\r\n", boundary]);
		[body appendBytes:r.meta.data() length:r.meta.size()];
		// the server doesn't use the file's name: a fixed one needs no escaping
		text([NSString stringWithFormat:@"\r\n--%@\r\nContent-Disposition: form-data; name=\"bundle\"; filename=\"plugin.wclap.tar.gz\"\r\n"
		                                @"Content-Type: application/gzip\r\n\r\n", boundary]);
		[body appendBytes:r.bundle.data() length:r.bundle.size()];
		text([NSString stringWithFormat:@"\r\n--%@--\r\n", boundary]);

		NSURL *url = [NSURL URLWithString:[@(r.api.c_str()) stringByAppendingString:@"/v1/uploads"]];
		if (!url) {
			shared->result = Result{0, "The address isn't valid"};
			return;
		}
		NSMutableURLRequest *request = [NSMutableURLRequest requestWithURL:url];
		request.HTTPMethod = @"POST";
		request.timeoutInterval = 120;
		[request setValue:[@"multipart/form-data; boundary=" stringByAppendingString:boundary] forHTTPHeaderField:@"Content-Type"];
		[request setValue:@(r.user.c_str()) forHTTPHeaderField:@"X-PluginCircuit-User"];
		auto state = shared;
		session = [NSURLSession sessionWithConfiguration:NSURLSessionConfiguration.ephemeralSessionConfiguration];
		[[session uploadTaskWithRequest:request
		                       fromData:body
		              completionHandler:^(NSData *data, NSURLResponse *response, NSError *error) {
			              Result result;
			              if (error) {
				              result.body = error.localizedDescription.UTF8String;
			              } else {
				              result.status = int(((NSHTTPURLResponse *)response).statusCode);
				              result.body.assign((const char *)data.bytes, data.length);
			              }
			              std::lock_guard lock(state->mutex);
			              state->result = std::move(result);
		              }] resume];
		[session finishTasksAndInvalidate];
	}
	~MacUpload() override { [session invalidateAndCancel]; }

	std::optional<Result> take() override {
		std::lock_guard lock(shared->mutex);
		return std::exchange(shared->result, std::nullopt);
	}

private:
	std::shared_ptr<Shared> shared = std::make_shared<Shared>();
	NSURLSession *session = nil;
};

} // namespace

std::unique_ptr<Upload> Upload::start(const Request &request) { return std::make_unique<MacUpload>(request); }

} // namespace breadboard
