#include "network/dns_resolver.hpp"

#include <algorithm>
#include <errno.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#ifdef __3DS__
#include <3ds.h>
#endif

namespace dns {

static constexpr uint16_t TYPE_A = 1;
static constexpr uint16_t TYPE_CNAME = 5;
static constexpr uint16_t CLASS_IN = 1;
static constexpr int MAX_CNAME_HOPS = 10;
static constexpr int MAX_POINTER_JUMPS = 32;
static const uint32_t GOOGLE_PRIMARY = (8u << 24) | (8u << 16) | (8u << 8) | 8u;
static const uint32_t GOOGLE_SECONDARY = (8u << 24) | (8u << 16) | (4u << 8) | 4u;

const char *error_string(Error e) {
	switch (e) {
		case Error::NONE : return "ok";
		case Error::BAD_NAME : return "invalid host name";
		case Error::NOT_FOUND : return "host not found";
		case Error::NO_IPV4 : return "host has no IPv4 address";
		case Error::SERVER_FAILURE : return "DNS server failure";
		case Error::TIMEOUT : return "DNS server did not respond";
		case Error::NETWORK : return "network error during DNS lookup";
		case Error::MALFORMED : return "malformed DNS response";
	}
	return "unknown DNS error";
}

std::string normalize_name(const std::string &name) {
	std::string res = name;
	while (res.size() && res.back() == '.') res.pop_back();
	for (auto &c : res) if (c >= 'A' && c <= 'Z') c = c - 'A' + 'a';
	return res;
}

std::string ipv4_to_string(uint32_t addr) {
	return std::to_string(addr >> 24) + "." + std::to_string((addr >> 16) & 0xFF) + "." +
		std::to_string((addr >> 8) & 0xFF) + "." + std::to_string(addr & 0xFF);
}

bool parse_ipv4(const std::string &str, uint32_t &addr) {
	uint32_t res = 0;
	int parts = 0;
	size_t i = 0;
	while (parts < 4) {
		if (i >= str.size() || str[i] < '0' || str[i] > '9') return false;
		uint32_t part = 0;
		size_t digits = 0;
		while (i < str.size() && str[i] >= '0' && str[i] <= '9') {
			part = part * 10 + (str[i] - '0');
			if (++digits > 3 || part > 255) return false;
			i++;
		}
		res = (res << 8) | part;
		parts++;
		if (parts < 4) {
			if (i >= str.size() || str[i] != '.') return false;
			i++;
		}
	}
	if (i != str.size()) return false;
	addr = res;
	return true;
}

bool build_query(const std::string &name_, uint16_t id, std::vector<uint8_t> &out) {
	std::string name = normalize_name(name_);
	if (name.empty() || name.size() > 253) return false;
	out.clear();
	const uint8_t header[12] = { (uint8_t) (id >> 8), (uint8_t) id, 0x01, 0x00, 0, 1, 0, 0, 0, 0, 0, 0 };
	out.insert(out.end(), header, header + 12);
	size_t start = 0;
	while (start <= name.size()) {
		size_t dot = name.find('.', start);
		if (dot == std::string::npos) dot = name.size();
		size_t len = dot - start;
		if (len == 0 || len > 63) return false;
		out.push_back((uint8_t) len);
		for (size_t i = start; i < dot; i++) {
			char c = name[i];
			bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
			if (!ok) return false;
			out.push_back((uint8_t) c);
		}
		start = dot + 1;
	}
	out.push_back(0);
	const uint8_t tail[4] = { 0, TYPE_A, 0, CLASS_IN };
	out.insert(out.end(), tail, tail + 4);
	return true;
}

namespace {
struct Reader {
	const uint8_t *data;
	size_t len;
	size_t pos = 0;
	bool ok = true;

	uint8_t u8() {
		if (pos + 1 > len) { ok = false; return 0; }
		return data[pos++];
	}
	uint16_t u16() {
		if (pos + 2 > len) { ok = false; return 0; }
		uint16_t res = (data[pos] << 8) | data[pos + 1];
		pos += 2;
		return res;
	}
	uint32_t u32() {
		uint32_t hi = u16();
		uint32_t lo = u16();
		return (hi << 16) | lo;
	}
	// reads a possibly-compressed name starting at pos; pos ends after the in-place part
	std::string name() {
		std::string res;
		size_t cur = pos;
		bool jumped = false;
		int jumps = 0;
		size_t total = 0;
		while (true) {
			if (cur >= len) { ok = false; return ""; }
			uint8_t l = data[cur];
			if ((l & 0xC0) == 0xC0) {
				if (cur + 1 >= len || ++jumps > MAX_POINTER_JUMPS) { ok = false; return ""; }
				size_t target = ((l & 0x3F) << 8) | data[cur + 1];
				if (!jumped) pos = cur + 2;
				jumped = true;
				if (target >= len) { ok = false; return ""; }
				cur = target;
				continue;
			}
			if (l & 0xC0) { ok = false; return ""; }
			if (l == 0) {
				if (!jumped) pos = cur + 1;
				break;
			}
			if (cur + 1 + l > len) { ok = false; return ""; }
			total += l + 1;
			if (total > 255) { ok = false; return ""; }
			if (res.size()) res.push_back('.');
			res.append((const char *) data + cur + 1, l);
			cur += 1 + l;
		}
		return normalize_name(res);
	}
};
}

ParsedResponse parse_response(const uint8_t *data, size_t len, uint16_t expected_id, const std::string &name_) {
	ParsedResponse res;
	std::string name = normalize_name(name_);
	Reader r{data, len};
	uint16_t id = r.u16();
	uint16_t flags = r.u16();
	uint16_t qdcount = r.u16();
	uint16_t ancount = r.u16();
	r.u16(); // nscount
	r.u16(); // arcount
	if (!r.ok || id != expected_id || !(flags & 0x8000) || ((flags >> 11) & 0xF) != 0) {
		res.error = Error::MALFORMED;
		return res;
	}
	if (flags & 0x0200) { // truncated, would need TCP
		res.error = Error::SERVER_FAILURE;
		return res;
	}
	res.rcode = flags & 0xF;
	if (res.rcode == 3) {
		res.error = Error::NOT_FOUND;
		return res;
	}
	if (res.rcode != 0) {
		res.error = Error::SERVER_FAILURE;
		return res;
	}
	if (qdcount != 1) {
		res.error = Error::MALFORMED;
		return res;
	}
	std::string qname = r.name();
	uint16_t qtype = r.u16();
	uint16_t qclass = r.u16();
	if (!r.ok || qname != name || qtype != TYPE_A || qclass != CLASS_IN) {
		res.error = Error::MALFORMED;
		return res;
	}

	std::map<std::string, std::pair<std::string, uint32_t> > cnames;
	std::map<std::string, std::pair<std::vector<uint32_t>, uint32_t> > a_records;
	for (int i = 0; i < ancount; i++) {
		std::string owner = r.name();
		uint16_t type = r.u16();
		uint16_t cls = r.u16();
		uint32_t ttl = r.u32();
		uint16_t rdlen = r.u16();
		if (!r.ok || r.pos + rdlen > len) {
			res.error = Error::MALFORMED;
			return res;
		}
		size_t rdata_end = r.pos + rdlen;
		if (ttl & 0x80000000) ttl = 0;
		if (cls == CLASS_IN && type == TYPE_A) {
			if (rdlen != 4) {
				res.error = Error::MALFORMED;
				return res;
			}
			auto &entry = a_records[owner];
			if (entry.first.empty() || ttl < entry.second) entry.second = ttl;
			entry.first.push_back(r.u32());
		} else if (cls == CLASS_IN && type == TYPE_CNAME) {
			std::string target = r.name();
			if (!r.ok || r.pos != rdata_end) {
				res.error = Error::MALFORMED;
				return res;
			}
			cnames[owner] = {target, ttl};
		}
		r.pos = rdata_end;
	}

	std::string cur = name;
	uint32_t ttl = 0xFFFFFFFF;
	for (int hop = 0; hop <= MAX_CNAME_HOPS; hop++) {
		auto a = a_records.find(cur);
		if (a != a_records.end()) {
			res.addrs = a->second.first;
			res.ttl = std::min(ttl, a->second.second);
			return res;
		}
		auto c = cnames.find(cur);
		if (c == cnames.end()) break;
		ttl = std::min(ttl, c->second.second);
		cur = c->second.first;
	}
	res.error = Error::NO_IPV4;
	return res;
}

constexpr uint32_t Cache::MIN_TTL;
constexpr uint32_t Cache::MAX_TTL;

void Cache::put(const std::string &name, const std::vector<uint32_t> &addrs, uint32_t ttl, uint64_t now_sec) {
	if (addrs.empty()) return;
	if (entries.size() >= MAX_ENTRIES && !entries.count(name)) {
		auto oldest = entries.begin();
		for (auto it = entries.begin(); it != entries.end(); it++) if (it->second.expires < oldest->second.expires) oldest = it;
		entries.erase(oldest);
	}
	entries[name] = Entry{addrs, now_sec + clamp_ttl(ttl)};
}

bool Cache::get(const std::string &name, uint64_t now_sec, std::vector<uint32_t> &addrs) const {
	auto it = entries.find(name);
	if (it == entries.end() || it->second.expires <= now_sec) return false;
	addrs = it->second.addrs;
	return true;
}

static int64_t monotonic_ms() {
#ifdef __3DS__
	return osGetTime();
#else
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t) ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
#endif
}

static uint64_t default_clock() {
	return monotonic_ms() / 1000;
}

Resolver::Resolver() : clock(default_clock), rng_state(0x9E3779B97F4A7C15ULL ^ (uint64_t) time(NULL)) {}

void Resolver::set_config(const Config &config) {
	std::lock_guard<std::mutex> guard(lock);
	bool changed = config.mode != this->config.mode || config.custom_server != this->config.custom_server;
	this->config = config;
	if (changed) cache.clear();
}
Config Resolver::get_config() {
	std::lock_guard<std::mutex> guard(lock);
	return config;
}
void Resolver::set_doh_transport(DohTransport transport) {
	std::lock_guard<std::mutex> guard(lock);
	doh_transport = transport;
}
void Resolver::set_clock(Clock clock) {
	std::lock_guard<std::mutex> guard(lock);
	this->clock = clock;
}
void Resolver::seed_random(uint64_t seed) {
	std::lock_guard<std::mutex> guard(lock);
	rng_state ^= seed * 0x2545F4914F6CDD1DULL;
	if (!rng_state) rng_state = 1;
}
void Resolver::clear_cache() {
	std::lock_guard<std::mutex> guard(lock);
	cache.clear();
}

uint16_t Resolver::next_id() {
	rng_state ^= rng_state << 13;
	rng_state ^= rng_state >> 7;
	rng_state ^= rng_state << 17;
	return (uint16_t) (rng_state >> 24);
}

std::vector<Server> Resolver::udp_servers() {
	std::vector<Server> res;
	uint32_t custom;
	if (config.custom_server.size() && parse_ipv4(config.custom_server, custom)) res.push_back({custom, config.port});
	res.push_back({GOOGLE_PRIMARY, config.port});
	if (res.size() < 2) res.push_back({GOOGLE_SECONDARY, config.port});
	else if (res[0].addr != GOOGLE_SECONDARY) res.push_back({GOOGLE_SECONDARY, config.port});
	return res;
}

Result Resolver::query_udp(const std::string &name, const std::vector<Server> &servers) {
	Result result;
	if (servers.empty()) {
		result.error = Error::NETWORK;
		return result;
	}
	Error last_error = Error::TIMEOUT;
	int attempts = 1 + config.retries;
	for (int attempt = 0; attempt < attempts; attempt++) {
		const Server &server = servers[attempt % servers.size()];
		uint16_t id = next_id();
		std::vector<uint8_t> query;
		if (!build_query(name, id, query)) {
			result.error = Error::BAD_NAME;
			return result;
		}
		int fd = socket(AF_INET, SOCK_DGRAM, 0);
		if (fd < 0) {
			last_error = Error::NETWORK;
			continue;
		}
		struct sockaddr_in addr;
		memset(&addr, 0, sizeof(addr));
		addr.sin_family = AF_INET;
		addr.sin_port = htons(server.port);
		addr.sin_addr.s_addr = htonl(server.addr);
		if (sendto(fd, query.data(), query.size(), 0, (struct sockaddr *) &addr, sizeof(addr)) != (ssize_t) query.size()) {
			close(fd);
			last_error = Error::NETWORK;
			continue;
		}
		int64_t deadline = monotonic_ms() + config.timeout_ms;
		uint8_t buf[1500];
		bool done = false;
		while (!done) {
			int64_t left = deadline - monotonic_ms();
			if (left <= 0) break;
			struct pollfd pfd;
			pfd.fd = fd;
			pfd.events = POLLIN;
			pfd.revents = 0;
			int pres = poll(&pfd, 1, (int) left);
			if (pres <= 0) {
				if (pres < 0 && errno == EINTR) continue;
				if (pres < 0) last_error = Error::NETWORK;
				break;
			}
			struct sockaddr_in from;
			socklen_t from_len = sizeof(from);
			ssize_t n = recvfrom(fd, buf, sizeof(buf), 0, (struct sockaddr *) &from, &from_len);
			if (n <= 0) continue;
			if (from.sin_addr.s_addr != addr.sin_addr.s_addr || from.sin_port != addr.sin_port) continue;
			ParsedResponse parsed = parse_response(buf, n, id, name);
			if (parsed.error == Error::MALFORMED) continue; // could be stray or spoofed, keep waiting
			done = true;
			if (parsed.error == Error::NONE) {
				close(fd);
				result.addrs = parsed.addrs;
				cache.put(normalize_name(name), parsed.addrs, parsed.ttl, clock());
				return result;
			}
			last_error = parsed.error;
			if (parsed.error == Error::NOT_FOUND || parsed.error == Error::NO_IPV4) {
				close(fd);
				result.error = parsed.error;
				return result;
			}
		}
		close(fd);
	}
	result.error = last_error;
	return result;
}

Result Resolver::query_doh(const std::string &name) {
	Result result;
	std::vector<uint8_t> query;
	if (!build_query(name, 0, query)) { // RFC 8484 recommends id 0
		result.error = Error::BAD_NAME;
		return result;
	}
	if (!doh_transport) {
		result.error = Error::NETWORK;
		return result;
	}
	Error last_error = Error::NETWORK;
	for (int attempt = 0; attempt < 1 + config.retries; attempt++) {
		std::vector<uint8_t> response;
		std::string error;
		if (!doh_transport(query, response, error)) {
			last_error = Error::NETWORK;
			continue;
		}
		ParsedResponse parsed = parse_response(response.data(), response.size(), 0, name);
		if (parsed.error == Error::NONE) {
			result.addrs = parsed.addrs;
			cache.put(normalize_name(name), parsed.addrs, parsed.ttl, clock());
			return result;
		}
		last_error = parsed.error;
		if (parsed.error == Error::NOT_FOUND || parsed.error == Error::NO_IPV4) break;
	}
	result.error = last_error;
	return result;
}

Result Resolver::query_system(const std::string &name) {
	Result result;
	struct addrinfo hints;
	memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_INET;
	hints.ai_socktype = SOCK_STREAM;
	struct addrinfo *info = NULL;
	int res = getaddrinfo(name.c_str(), NULL, &hints, &info);
	if (res != 0 || !info) {
		result.error = Error::NOT_FOUND;
		return result;
	}
	for (struct addrinfo *cur = info; cur; cur = cur->ai_next) {
		if (cur->ai_family != AF_INET) continue;
		result.addrs.push_back(ntohl(((struct sockaddr_in *) cur->ai_addr)->sin_addr.s_addr));
	}
	freeaddrinfo(info);
	if (result.addrs.empty()) result.error = Error::NO_IPV4;
	return result;
}

Result Resolver::resolve(const std::string &host) {
	Result result;
	uint32_t literal;
	if (parse_ipv4(host, literal)) {
		result.addrs.push_back(literal);
		return result;
	}
	std::string name = normalize_name(host);
	std::vector<uint8_t> dummy;
	if (!build_query(name, 0, dummy)) {
		result.error = Error::BAD_NAME;
		return result;
	}
	std::lock_guard<std::mutex> guard(lock);
	if (cache.get(name, clock(), result.addrs)) {
		result.from_cache = true;
		return result;
	}
	switch (config.mode) {
		case Mode::GOOGLE_DOH : return query_doh(name);
		case Mode::SYSTEM : return query_system(name);
		case Mode::GOOGLE_UDP :
		default : return query_udp(name, udp_servers());
	}
}

Resolver &global_resolver() {
	static Resolver resolver;
	return resolver;
}

} // namespace dns
