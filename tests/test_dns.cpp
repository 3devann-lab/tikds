#include "test.hpp"
#include "network/dns_resolver.hpp"

#include <arpa/inet.h>
#include <atomic>
#include <netinet/in.h>
#include <poll.h>
#include <string.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

using namespace dns;

namespace {

// builds DNS responses by hand
struct Builder {
	std::vector<uint8_t> b;
	void u8(uint8_t v) { b.push_back(v); }
	void u16(uint16_t v) { b.push_back(v >> 8); b.push_back(v & 0xFF); }
	void u32(uint32_t v) { u16(v >> 16); u16(v & 0xFFFF); }
	void name(const std::string &n) {
		size_t s = 0;
		while (s < n.size()) {
			size_t d = n.find('.', s);
			if (d == std::string::npos) d = n.size();
			u8(d - s);
			for (size_t i = s; i < d; i++) u8(n[i]);
			s = d + 1;
		}
		u8(0);
	}
	void ptr(uint16_t off) { u16(0xC000 | off); }
	void header(uint16_t id, uint16_t flags, uint16_t qd, uint16_t an) { u16(id); u16(flags); u16(qd); u16(an); u16(0); u16(0); }
	void question(const std::string &n) { name(n); u16(1); u16(1); }
};

uint32_t ip(int a, int b, int c, int d) { return (a << 24) | (b << 16) | (c << 8) | d; }

std::vector<uint8_t> simple_a(uint16_t id, const std::string &n, uint32_t addr, uint32_t ttl) {
	Builder r;
	r.header(id, 0x8180, 1, 1);
	r.question(n);
	r.ptr(12); r.u16(1); r.u16(1); r.u32(ttl); r.u16(4); r.u32(addr);
	return r.b;
}

}

TEST(dns_build_query_layout) {
	std::vector<uint8_t> q;
	CHECK(build_query("www.Example.com.", 0xBEEF, q));
	const uint8_t expected[] = {
		0xBE, 0xEF, 0x01, 0x00, 0, 1, 0, 0, 0, 0, 0, 0,
		3, 'w', 'w', 'w', 7, 'e', 'x', 'a', 'm', 'p', 'l', 'e', 3, 'c', 'o', 'm', 0,
		0, 1, 0, 1 };
	CHECK_EQ(q.size(), sizeof(expected));
	CHECK(memcmp(q.data(), expected, sizeof(expected)) == 0);
}

TEST(dns_build_query_rejects_bad_names) {
	std::vector<uint8_t> q;
	CHECK(!build_query("", 1, q));
	CHECK(!build_query("a..b", 1, q));
	CHECK(!build_query(std::string(64, 'a') + ".com", 1, q));
	CHECK(!build_query("bad name.com", 1, q));
	CHECK(!build_query(std::string(300, 'a'), 1, q));
	CHECK(build_query(std::string(63, 'a') + ".com", 1, q));
}

TEST(dns_parse_simple_a) {
	auto r = simple_a(7, "www.tiktok.com", ip(1, 2, 3, 4), 300);
	auto p = parse_response(r.data(), r.size(), 7, "WWW.TikTok.com");
	CHECK(p.error == Error::NONE);
	CHECK_EQ(p.addrs.size(), 1u);
	CHECK_EQ(p.addrs[0], ip(1, 2, 3, 4));
	CHECK_EQ(p.ttl, 300u);
}

TEST(dns_parse_cname_chain_with_compression) {
	// www.tiktok.com -> edge.cdn.net (ttl 120) -> e1.cdn.net (ttl 60) -> two A records (ttl 30, 90)
	Builder r;
	r.header(42, 0x8180, 1, 5);
	r.question("www.tiktok.com");
	r.ptr(12); r.u16(5); r.u16(1); r.u32(120);
	size_t rdlen_pos = r.b.size(); r.u16(0);
	size_t edge_off = r.b.size();
	r.name("edge.cdn.net");
	uint16_t rdlen = r.b.size() - rdlen_pos - 2;
	r.b[rdlen_pos] = rdlen >> 8; r.b[rdlen_pos + 1] = rdlen & 0xFF;
	// an unrelated A record should be ignored
	r.name("other.example"); r.u16(1); r.u16(1); r.u32(5); r.u16(4); r.u32(ip(9, 9, 9, 9));
	r.ptr(edge_off); r.u16(5); r.u16(1); r.u32(60);
	r.u16(5); r.u8(2); r.u8('e'); r.u8('1'); r.ptr(edge_off + 5); // e1 + pointer to "cdn.net"
	r.u8(2); r.u8('e'); r.u8('1'); r.ptr(edge_off + 5); r.u16(1); r.u16(1); r.u32(30); r.u16(4); r.u32(ip(5, 6, 7, 8));
	r.u8(2); r.u8('e'); r.u8('1'); r.ptr(edge_off + 5); r.u16(1); r.u16(1); r.u32(90); r.u16(4); r.u32(ip(5, 6, 7, 9));
	auto p = parse_response(r.b.data(), r.b.size(), 42, "www.tiktok.com");
	CHECK(p.error == Error::NONE);
	CHECK_EQ(p.addrs.size(), 2u);
	if (p.addrs.size() == 2) {
		CHECK_EQ(p.addrs[0], ip(5, 6, 7, 8));
		CHECK_EQ(p.addrs[1], ip(5, 6, 7, 9));
	}
	CHECK_EQ(p.ttl, 30u);
}

TEST(dns_parse_rejects_wrong_id_and_query_bit) {
	auto r = simple_a(7, "a.com", ip(1, 1, 1, 1), 10);
	CHECK(parse_response(r.data(), r.size(), 8, "a.com").error == Error::MALFORMED);
	r[2] &= 0x7F; // clear QR
	CHECK(parse_response(r.data(), r.size(), 7, "a.com").error == Error::MALFORMED);
}

TEST(dns_parse_rejects_question_mismatch) {
	auto r = simple_a(7, "evil.com", ip(1, 1, 1, 1), 10);
	CHECK(parse_response(r.data(), r.size(), 7, "good.com").error == Error::MALFORMED);
}

TEST(dns_parse_rcodes) {
	Builder r;
	r.header(1, 0x8183, 1, 0);
	r.question("nope.com");
	CHECK(parse_response(r.b.data(), r.b.size(), 1, "nope.com").error == Error::NOT_FOUND);
	Builder s;
	s.header(1, 0x8182, 1, 0);
	s.question("nope.com");
	CHECK(parse_response(s.b.data(), s.b.size(), 1, "nope.com").error == Error::SERVER_FAILURE);
	Builder t;
	t.header(1, 0x8380, 1, 0); // truncated
	t.question("nope.com");
	CHECK(parse_response(t.b.data(), t.b.size(), 1, "nope.com").error == Error::SERVER_FAILURE);
}

TEST(dns_parse_nodata) {
	Builder r;
	r.header(1, 0x8180, 1, 0);
	r.question("v6only.com");
	CHECK(parse_response(r.b.data(), r.b.size(), 1, "v6only.com").error == Error::NO_IPV4);
}

TEST(dns_parse_malformed_inputs) {
	auto good = simple_a(3, "a.com", ip(1, 1, 1, 1), 10);
	for (size_t cut = 0; cut < good.size(); cut++) {
		auto p = parse_response(good.data(), cut, 3, "a.com");
		CHECK(p.error != Error::NONE);
	}
	// pointer loop in the answer name
	Builder r;
	r.header(3, 0x8180, 1, 1);
	r.question("a.com");
	size_t self = r.b.size();
	r.ptr(self); r.u16(1); r.u16(1); r.u32(1); r.u16(4); r.u32(1);
	CHECK(parse_response(r.b.data(), r.b.size(), 3, "a.com").error == Error::MALFORMED);
	// A record with wrong rdlength
	Builder s;
	s.header(3, 0x8180, 1, 1);
	s.question("a.com");
	s.ptr(12); s.u16(1); s.u16(1); s.u32(1); s.u16(5); s.u32(1); s.u8(0);
	CHECK(parse_response(s.b.data(), s.b.size(), 3, "a.com").error == Error::MALFORMED);
	// pointer past the end
	Builder t;
	t.header(3, 0x8180, 1, 1);
	t.question("a.com");
	t.ptr(0x3FFF); t.u16(1); t.u16(1); t.u32(1); t.u16(4); t.u32(1);
	CHECK(parse_response(t.b.data(), t.b.size(), 3, "a.com").error == Error::MALFORMED);
}

TEST(dns_cname_loop_is_no_address) {
	Builder r;
	r.header(9, 0x8180, 1, 2);
	r.question("a.com");
	size_t a_off = 12;
	r.ptr(a_off); r.u16(5); r.u16(1); r.u32(10); r.u16(7); r.name("b.com");
	r.name("b.com"); r.u16(5); r.u16(1); r.u32(10); r.u16(2); r.ptr(a_off);
	CHECK(parse_response(r.b.data(), r.b.size(), 9, "a.com").error == Error::NO_IPV4);
}

TEST(dns_ipv4_helpers) {
	uint32_t a;
	CHECK(parse_ipv4("8.8.4.4", a));
	CHECK_EQ(a, ip(8, 8, 4, 4));
	CHECK_EQ(ipv4_to_string(a), std::string("8.8.4.4"));
	CHECK(!parse_ipv4("8.8.4", a));
	CHECK(!parse_ipv4("256.1.1.1", a));
	CHECK(!parse_ipv4("1.2.3.4.5", a));
	CHECK(!parse_ipv4("1.2.3.x", a));
	CHECK(!parse_ipv4("", a));
}

TEST(dns_cache_ttl_clamp_and_expiry) {
	Cache c;
	std::vector<uint32_t> out;
	c.put("a.com", {1}, 5, 1000); // clamped up to 60
	CHECK(c.get("a.com", 1059, out));
	CHECK(!c.get("a.com", 1060, out));
	c.put("b.com", {2}, 100000, 0); // clamped down to 3600
	CHECK(c.get("b.com", 3599, out));
	CHECK(!c.get("b.com", 3600, out));
	c.put("c.com", {}, 100, 0);
	CHECK(!c.get("c.com", 1, out));
	for (int i = 0; i < 200; i++) c.put("h" + std::to_string(i) + ".com", {1}, 100, i);
	CHECK(c.size() <= 64);
}

namespace {

// tiny UDP DNS server on localhost
struct FakeServer {
	int fd = -1;
	uint16_t port = 0;
	std::thread th;
	std::atomic<bool> stop{false};
	std::atomic<int> received{0};
	std::function<std::vector<std::vector<uint8_t>> (const std::vector<uint8_t> &query)> reply;

	FakeServer() {
		fd = socket(AF_INET, SOCK_DGRAM, 0);
		struct sockaddr_in a;
		memset(&a, 0, sizeof(a));
		a.sin_family = AF_INET;
		a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		a.sin_port = 0;
		bind(fd, (struct sockaddr *) &a, sizeof(a));
		socklen_t l = sizeof(a);
		getsockname(fd, (struct sockaddr *) &a, &l);
		port = ntohs(a.sin_port);
	}
	void start() {
		th = std::thread([this] {
			while (!stop) {
				struct pollfd p = {fd, POLLIN, 0};
				if (poll(&p, 1, 20) <= 0) continue;
				uint8_t buf[1500];
				struct sockaddr_in from;
				socklen_t fl = sizeof(from);
				ssize_t n = recvfrom(fd, buf, sizeof(buf), 0, (struct sockaddr *) &from, &fl);
				if (n <= 0) continue;
				received++;
				if (!reply) continue;
				for (auto &pkt : reply(std::vector<uint8_t>(buf, buf + n)))
					sendto(fd, pkt.data(), pkt.size(), 0, (struct sockaddr *) &from, fl);
			}
		});
	}
	~FakeServer() {
		stop = true;
		if (th.joinable()) th.join();
		close(fd);
	}
	Server server() { return {ip(127, 0, 0, 1), port}; }
};

uint16_t query_id(const std::vector<uint8_t> &q) { return (q[0] << 8) | q[1]; }

Config fast_config() {
	Config c;
	c.timeout_ms = 150;
	c.retries = 2;
	return c;
}

}

TEST(dns_udp_resolves_and_caches) {
	FakeServer s;
	s.reply = [] (const std::vector<uint8_t> &q) { return std::vector<std::vector<uint8_t>>{simple_a(query_id(q), "x.test", ip(10, 0, 0, 1), 300)}; };
	s.start();
	Resolver r;
	r.set_config(fast_config());
	uint64_t now = 100;
	r.set_clock([&] { return now; });
	auto res = r.query_udp("x.test", {s.server()});
	CHECK(res.ok());
	CHECK_EQ(res.addrs.size(), 1u);
	CHECK_EQ(s.received.load(), 1);
}

TEST(dns_udp_ignores_garbage_and_wrong_id) {
	FakeServer s;
	s.reply = [] (const std::vector<uint8_t> &q) {
		std::vector<uint8_t> junk = {1, 2, 3};
		auto wrong = simple_a(query_id(q) ^ 1, "x.test", ip(6, 6, 6, 6), 300);
		auto good = simple_a(query_id(q), "x.test", ip(10, 0, 0, 2), 300);
		return std::vector<std::vector<uint8_t>>{junk, wrong, good};
	};
	s.start();
	Resolver r;
	r.set_config(fast_config());
	auto res = r.query_udp("x.test", {s.server()});
	CHECK(res.ok());
	if (res.ok()) CHECK_EQ(res.addrs[0], ip(10, 0, 0, 2));
}

TEST(dns_udp_falls_back_to_second_server) {
	FakeServer dead;
	dead.start();
	FakeServer good;
	good.reply = [] (const std::vector<uint8_t> &q) { return std::vector<std::vector<uint8_t>>{simple_a(query_id(q), "y.test", ip(10, 0, 0, 3), 60)}; };
	good.start();
	Resolver r;
	r.set_config(fast_config());
	auto res = r.query_udp("y.test", {dead.server(), good.server()});
	CHECK(res.ok());
	CHECK_EQ(dead.received.load(), 1);
	CHECK_EQ(good.received.load(), 1);
}

TEST(dns_udp_times_out_after_retries) {
	FakeServer dead;
	dead.start();
	Resolver r;
	r.set_config(fast_config());
	auto res = r.query_udp("z.test", {dead.server()});
	CHECK(res.error == Error::TIMEOUT);
	CHECK_EQ(dead.received.load(), 3);
}

TEST(dns_udp_nxdomain_is_final) {
	FakeServer s;
	s.reply = [] (const std::vector<uint8_t> &q) {
		Builder b;
		b.header(query_id(q), 0x8183, 1, 0);
		b.question("gone.test");
		return std::vector<std::vector<uint8_t>>{b.b};
	};
	s.start();
	Resolver r;
	r.set_config(fast_config());
	auto res = r.query_udp("gone.test", {s.server(), s.server()});
	CHECK(res.error == Error::NOT_FOUND);
	CHECK_EQ(s.received.load(), 1);
}

TEST(dns_resolve_uses_cache_and_ip_literals) {
	Resolver r;
	Config c = fast_config();
	c.mode = Mode::GOOGLE_DOH;
	r.set_config(c);
	uint64_t now = 0;
	r.set_clock([&] { return now; });
	int calls = 0;
	r.set_doh_transport([&] (const std::vector<uint8_t> &q, std::vector<uint8_t> &resp, std::string &) {
		calls++;
		CHECK_EQ(query_id(q), 0);
		resp = simple_a(0, "doh.test", ip(10, 1, 1, 1), 10);
		return true;
	});
	auto a = r.resolve("doh.test");
	CHECK(a.ok() && !a.from_cache);
	auto b = r.resolve("DOH.test.");
	CHECK(b.ok() && b.from_cache);
	CHECK_EQ(calls, 1);
	now = 61; // ttl 10 was clamped to 60
	auto c2 = r.resolve("doh.test");
	CHECK(c2.ok() && !c2.from_cache);
	CHECK_EQ(calls, 2);
	auto lit = r.resolve("93.184.216.34");
	CHECK(lit.ok());
	CHECK_EQ(calls, 2);
	CHECK(r.resolve("bad host").error == Error::BAD_NAME);
}

TEST(dns_doh_transport_failure) {
	Resolver r;
	Config c = fast_config();
	c.mode = Mode::GOOGLE_DOH;
	r.set_config(c);
	int calls = 0;
	r.set_doh_transport([&] (const std::vector<uint8_t> &, std::vector<uint8_t> &, std::string &e) { calls++; e = "tls"; return false; });
	CHECK(r.resolve("fail.test").error == Error::NETWORK);
	CHECK_EQ(calls, 3);
}

TEST(dns_udp_server_order) {
	Resolver r;
	auto s = r.udp_servers();
	CHECK_EQ(s.size(), 2u);
	CHECK_EQ(s[0].addr, ip(8, 8, 8, 8));
	CHECK_EQ(s[1].addr, ip(8, 8, 4, 4));
	Config c;
	c.custom_server = "1.1.1.1";
	r.set_config(c);
	s = r.udp_servers();
	CHECK_EQ(s.size(), 3u);
	CHECK_EQ(s[0].addr, ip(1, 1, 1, 1));
	c.custom_server = "not an ip";
	r.set_config(c);
	CHECK_EQ(r.udp_servers()[0].addr, ip(8, 8, 8, 8));
}
