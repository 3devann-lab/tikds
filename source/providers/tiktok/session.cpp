#include "providers/tiktok/session.hpp"

#include <stdlib.h>
#include <algorithm>

namespace tiktok {

static std::string lower(std::string s) {
	for (auto &c : s) if (c >= 'A' && c <= 'Z') c = c - 'A' + 'a';
	return s;
}

static std::string trim(const std::string &s) {
	size_t l = 0, r = s.size();
	while (l < r && (s[l] == ' ' || s[l] == '\t')) l++;
	while (r > l && (s[r - 1] == ' ' || s[r - 1] == '\t')) r--;
	return s.substr(l, r - l);
}

static bool domain_match(const std::string &host, const std::string &domain) {
	if (host == domain) return true;
	return host.size() > domain.size() && host.compare(host.size() - domain.size(), domain.size(), domain) == 0 &&
		host[host.size() - domain.size() - 1] == '.';
}

std::string url_host(const std::string &url) {
	size_t scheme = url.find("://");
	size_t start = scheme == std::string::npos ? 0 : scheme + 3;
	size_t end = url.find_first_of("/?#", start);
	std::string host = url.substr(start, end == std::string::npos ? std::string::npos : end - start);
	size_t at = host.rfind('@');
	if (at != std::string::npos) host = host.substr(at + 1);
	size_t colon = host.find(':');
	if (colon != std::string::npos) host = host.substr(0, colon);
	return lower(host);
}

void CookieJar::store(const std::string &request_host_, const std::string &line) {
	std::string request_host = lower(request_host_);
	size_t semi = line.find(';');
	std::string pair = line.substr(0, semi);
	size_t eq = pair.find('=');
	if (eq == std::string::npos) return;
	std::string name = trim(pair.substr(0, eq));
	std::string value = trim(pair.substr(eq + 1));
	if (name.empty()) return;

	std::string domain;
	bool remove = value.empty();
	size_t pos = semi;
	while (pos != std::string::npos) {
		size_t next = line.find(';', pos + 1);
		std::string attr = trim(line.substr(pos + 1, next == std::string::npos ? std::string::npos : next - pos - 1));
		size_t aeq = attr.find('=');
		std::string key = lower(trim(attr.substr(0, aeq)));
		std::string val = aeq == std::string::npos ? "" : trim(attr.substr(aeq + 1));
		if (key == "domain") {
			domain = lower(val);
			while (domain.size() && domain[0] == '.') domain.erase(0, 1);
		} else if (key == "max-age") {
			char *end;
			long age = strtol(val.c_str(), &end, 10);
			if (end != val.c_str() && age <= 0) remove = true;
		}
		pos = next;
	}
	bool host_only = domain.empty();
	if (host_only) domain = request_host;
	else if (!domain_match(request_host, domain) || domain.find('.') == std::string::npos) return; // foreign or top-level domain
	if (remove) cookies.erase({domain, name});
	else cookies[{domain, name}] = Cookie{value, host_only};
}

void CookieJar::store(const std::string &request_host, const std::vector<std::string> &lines) {
	for (auto &line : lines) store(request_host, line);
}

std::string CookieJar::header_for(const std::string &host_) const {
	std::string host = lower(host_);
	std::string res;
	for (auto &c : cookies) {
		const std::string &domain = c.first.first;
		bool applies = c.second.host_only ? host == domain : domain_match(host, domain);
		if (!applies) continue;
		if (res.size()) res += "; ";
		res += c.first.second + "=" + c.second.value;
	}
	return res;
}

bool CookieJar::has(const std::string &name) const {
	for (auto &c : cookies) if (c.first.second == name) return true;
	return false;
}

constexpr uint64_t Backoff::BASE_MS;
constexpr uint64_t Backoff::RATE_LIMIT_BASE_MS;
constexpr uint64_t Backoff::MAX_MS;

void Backoff::on_failure(uint64_t now_ms, bool rate_limited) {
	failures++;
	uint64_t delay = rate_limited ? RATE_LIMIT_BASE_MS : BASE_MS;
	for (int i = 1; i < failures && delay < MAX_MS; i++) delay *= 2;
	next_allowed_ms = now_ms + std::min(delay, MAX_MS);
}

std::vector<feed::FeedItem> Deduper::take_new(std::vector<feed::FeedItem> items) {
	std::vector<feed::FeedItem> res;
	for (auto &item : items) {
		if (item.id.empty() || seen_ids.count(item.id)) continue;
		seen_ids.insert(item.id);
		res.push_back(std::move(item));
	}
	std::shuffle(res.begin(), res.end(), rng);
	return res;
}

} // namespace tiktok
