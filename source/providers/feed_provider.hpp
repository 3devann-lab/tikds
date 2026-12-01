#pragma once
#include <stdint.h>
#include <map>
#include <string>
#include <vector>

// provider-neutral feed types (no 3DS dependencies, also built by host tests)
namespace feed {

enum class Error {
	NONE,
	NO_WIFI,
	DNS,
	TLS,
	NETWORK,
	HTTP_FORBIDDEN,
	RATE_LIMITED,
	HTTP_OTHER,
	PARSE,
	SIGNING_REQUIRED,
	UNSUPPORTED_CODEC,
	EXHAUSTED,
};

template <typename T> struct Result {
	T value{};
	Error error = Error::NONE;
	std::string message;

	bool ok() const { return error == Error::NONE; }
	static Result success(T value) {
		Result res;
		res.value = std::move(value);
		return res;
	}
	static Result failure(Error error, const std::string &message) {
		Result res;
		res.error = error;
		res.message = message;
		return res;
	}
};

struct VideoVariant {
	std::string url;
	int width = 0, height = 0, bitrate = 0;
	std::string codec;
	std::vector<std::string> mirrors; // same file on other CDN hosts
};

struct FeedItem {
	std::string id, author, description, music_title;
	std::string author_nickname;
	std::string cover_url;
	std::vector<VideoVariant> variants;
	uint64_t likes = 0, comments = 0, shares = 0;
	int duration_sec = 0;
};

struct DeviceCaps {
	bool is_new3ds = false;
	int max_width = 720; // above this we still play, but prefer smaller variants
	int max_height = 1280;
};

class FeedProvider {
public:
	virtual ~FeedProvider() = default;
	virtual Result<std::vector<FeedItem>> fetch_next_page() = 0;
	virtual Result<std::string> resolve_playable_url(const FeedItem &item, const DeviceCaps &caps) = 0;
	// headers needed to download media (cover images, video) from `url`
	virtual std::map<std::string, std::string> media_headers(const std::string &url) { (void) url; return {}; }
	// forgets cookies and any other per-session state
	virtual void clear_session() {}
};

} // namespace feed
