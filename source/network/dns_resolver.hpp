#pragma once
#include <stdint.h>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

// minimal DNS client: UDP, DNS-over-HTTPS (wire format) or the system resolver
namespace dns {

enum class Mode { GOOGLE_UDP = 0, GOOGLE_DOH = 1, SYSTEM = 2 };

enum class Error { NONE, BAD_NAME, NOT_FOUND, NO_IPV4, SERVER_FAILURE, TIMEOUT, NETWORK, MALFORMED };
const char *error_string(Error e);

// --- wire format (exposed for tests) ---

// returns false for names that can't be encoded
bool build_query(const std::string &name, uint16_t id, std::vector<uint8_t> &out);

struct ParsedResponse {
	Error error = Error::NONE;
	int rcode = 0;
	std::vector<uint32_t> addrs; // IPv4, host byte order
	uint32_t ttl = 0; // smallest TTL along the CNAME chain
};
// validates id, flags, rcode, question and follows CNAMEs from `name` to its A records
ParsedResponse parse_response(const uint8_t *data, size_t len, uint16_t expected_id, const std::string &name);

std::string normalize_name(const std::string &name);
std::string ipv4_to_string(uint32_t addr);
bool parse_ipv4(const std::string &str, uint32_t &addr);

// --- cache ---

class Cache {
public:
	static constexpr uint32_t MIN_TTL = 60;
	static constexpr uint32_t MAX_TTL = 3600;
	static uint32_t clamp_ttl(uint32_t ttl) { return ttl < MIN_TTL ? MIN_TTL : ttl > MAX_TTL ? MAX_TTL : ttl; }

	void put(const std::string &name, const std::vector<uint32_t> &addrs, uint32_t ttl, uint64_t now_sec);
	bool get(const std::string &name, uint64_t now_sec, std::vector<uint32_t> &addrs) const;
	void clear() { entries.clear(); }
	size_t size() const { return entries.size(); }
private:
	struct Entry { std::vector<uint32_t> addrs; uint64_t expires; };
	std::map<std::string, Entry> entries;
	static constexpr size_t MAX_ENTRIES = 64;
};

// --- resolver ---

struct Server {
	uint32_t addr; // host byte order
	uint16_t port;
};

struct Config {
	Mode mode = Mode::GOOGLE_UDP;
	std::string custom_server; // optional IPv4, used first in UDP mode
	int timeout_ms = 2000;
	int retries = 2;
	uint16_t port = 53;
};

struct Result {
	bool ok() const { return error == Error::NONE; }
	Error error = Error::NONE;
	std::vector<uint32_t> addrs;
	bool from_cache = false;
};

class Resolver {
public:
	// sends one wire-format query over HTTPS and returns the wire-format answer
	using DohTransport = std::function<bool (const std::vector<uint8_t> &query, std::vector<uint8_t> &response, std::string &error)>;
	using Clock = std::function<uint64_t ()>; // seconds

	Resolver();
	void set_config(const Config &config);
	Config get_config();
	void set_doh_transport(DohTransport transport);
	void set_clock(Clock clock);
	void seed_random(uint64_t seed);
	void clear_cache();

	// in SYSTEM mode this still returns the address so callers can treat all modes alike
	Result resolve(const std::string &host);

	// UDP query against explicit servers, used by resolve() and tests
	Result query_udp(const std::string &name, const std::vector<Server> &servers);
	Result query_doh(const std::string &name);
	Result query_system(const std::string &name);

	std::vector<Server> udp_servers();
private:
	std::mutex lock;
	Config config;
	Cache cache;
	DohTransport doh_transport;
	Clock clock;
	uint64_t rng_state;
	uint16_t next_id();
};

Resolver &global_resolver();

} // namespace dns
