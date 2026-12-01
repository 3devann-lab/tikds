#pragma once
#include "providers/feed_provider.hpp"

#include <stdint.h>
#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>

// per-session helpers for the provider; portable so host tests cover them
namespace tiktok {

// in-memory cookie jar, never written to disk
class CookieJar {
public:
	void store(const std::string &request_host, const std::vector<std::string> &set_cookie_lines);
	void store(const std::string &request_host, const std::string &set_cookie_line);
	// value for a Cookie header, empty if nothing applies
	std::string header_for(const std::string &host) const;
	bool has(const std::string &name) const;
	void clear() { cookies.clear(); }
	size_t size() const { return cookies.size(); }
private:
	struct Cookie {
		std::string value;
		bool host_only;
	};
	std::map<std::pair<std::string, std::string>, Cookie> cookies; // (domain, name)
};

// exponential backoff, extra slow after 403/429
class Backoff {
public:
	static constexpr uint64_t BASE_MS = 2000;
	static constexpr uint64_t RATE_LIMIT_BASE_MS = 5000;
	static constexpr uint64_t MAX_MS = 10 * 60 * 1000;

	bool allowed(uint64_t now_ms) const { return now_ms >= next_allowed_ms; }
	uint64_t wait_ms(uint64_t now_ms) const { return allowed(now_ms) ? 0 : next_allowed_ms - now_ms; }
	void on_success() { failures = 0; next_allowed_ms = 0; }
	void on_failure(uint64_t now_ms, bool rate_limited);
	// a pause that does not count as a failure
	void hold(uint64_t now_ms, uint64_t ms) { next_allowed_ms = std::max(next_allowed_ms, now_ms + ms); }
	int failure_count() const { return failures; }
private:
	int failures = 0;
	uint64_t next_allowed_ms = 0;
};

// shuffles pages and drops anything already seen this session
class Deduper {
public:
	explicit Deduper(uint32_t seed = 1) : rng(seed) {}
	std::vector<feed::FeedItem> take_new(std::vector<feed::FeedItem> items);
	bool seen(const std::string &id) const { return seen_ids.count(id); }
	void mark_seen(const std::string &id) { seen_ids.insert(id); }
	void reset() { seen_ids.clear(); }
	size_t seen_count() const { return seen_ids.size(); }
	std::mt19937 &random() { return rng; }
private:
	std::set<std::string> seen_ids;
	std::mt19937 rng;
};

// start loading the next page when this close to the end
constexpr int PREFETCH_DISTANCE = 3;
inline bool should_prefetch(int current_index, int item_count) { return item_count - current_index <= PREFETCH_DISTANCE; }

std::string url_host(const std::string &url);

} // namespace tiktok
