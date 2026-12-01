#include "headers.hpp"
#include "providers/tiktok/tiktok_provider.hpp"
#include "providers/tiktok/tiktok_parser.hpp"
#include "network_decoder/network_io.hpp"

#include <algorithm>

using feed::Error;
using feed::FeedItem;
using ItemsResult = feed::Result<std::vector<FeedItem>>;

namespace {
const char *SITE = "https://www.tiktok.com";
const char *FORYOU_URL = "https://www.tiktok.com/foryou?lang=en";
const char *LISTING_URL = "https://www.tiktok.com/api/recommend/item_list/?aid=1988&app_language=en&app_name=tiktok_web"
	"&browser_language=en-US&browser_name=Mozilla&browser_platform=Win32&channel=tiktok_web&count=10"
	"&device_platform=web_pc&from_page=fyp&os=windows&region=US";
constexpr uint64_t EXHAUSTED_HOLD_MS = 90 * 1000;
constexpr int SEED_BATCH = 3;

uint64_t now_ms() { return osGetTime(); }

bool wifi_connected() {
	u32 status = 0;
	return R_SUCCEEDED(ACU_GetWifiStatus(&status)) && status != 0;
}

// higher wins when several strategies fail differently
int severity(Error e) {
	switch (e) {
		case Error::NO_WIFI : return 9;
		case Error::DNS : return 8;
		case Error::TLS : return 7;
		case Error::NETWORK : return 6;
		case Error::RATE_LIMITED : return 5;
		case Error::HTTP_FORBIDDEN : return 5;
		case Error::HTTP_OTHER : return 4;
		case Error::EXHAUSTED : return 3;
		case Error::PARSE : return 2;
		case Error::SIGNING_REQUIRED : return 1;
		default : return 0;
	}
}
}

TikTokProvider::TikTokProvider() : dedupe((uint32_t) (svcGetSystemTick() ^ osGetTime())), session(new NetworkSessionList()) {
	session->init();
}
TikTokProvider::~TikTokProvider() {
	// the session list is cleaned up by NetworkSessionList::at_exit
}

std::map<std::string, std::string> TikTokProvider::page_headers(const std::string &url, const std::string &referer) {
	std::map<std::string, std::string> headers = {
		{"Accept-Language", "en-US,en;q=0.9"},
	};
	if (referer.size()) headers["Referer"] = referer;
	std::lock_guard<std::mutex> guard(jar_lock);
	std::string cookie = jar.header_for(tiktok::url_host(url));
	if (cookie.size()) headers["Cookie"] = cookie;
	return headers;
}

void TikTokProvider::remember_cookies(const std::string &url, const NetworkResult &result) {
	std::lock_guard<std::mutex> guard(jar_lock);
	jar.store(tiktok::url_host(result.redirected_url.size() ? result.redirected_url : url), result.set_cookies);
}

Error TikTokProvider::classify(const NetworkResult &result) {
	if (result.fail) {
		if (result.error_kind == NetworkErrorKind::DNS) return Error::DNS;
		if (result.error_kind == NetworkErrorKind::TLS) return Error::TLS;
		return Error::NETWORK;
	}
	if (result.status_code == 429) return Error::RATE_LIMITED;
	if (result.status_code == 403) return Error::HTTP_FORBIDDEN;
	if (!result.status_code_is_success()) return Error::HTTP_OTHER;
	return Error::NONE;
}

ItemsResult TikTokProvider::run_foryou_page() {
	auto headers = page_headers(FORYOU_URL, "");
	headers["Accept"] = "text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8";
	NetworkResult result = session->perform(HttpRequest::GET(FORYOU_URL, headers));
	remember_cookies(FORYOU_URL, result);
	Error err = classify(result);
	if (err != Error::NONE) return ItemsResult::failure(err, network_error_message(result));
	return tiktok::parse_foryou_page(std::string(result.data.begin(), result.data.end()));
}

ItemsResult TikTokProvider::run_listing_api() {
	auto headers = page_headers(LISTING_URL, std::string(SITE) + "/foryou");
	headers["Accept"] = "application/json, text/plain, */*";
	NetworkResult result = session->perform(HttpRequest::GET(LISTING_URL, headers));
	remember_cookies(LISTING_URL, result);
	Error err = classify(result);
	if (err != Error::NONE) return ItemsResult::failure(err, network_error_message(result));
	return tiktok::parse_item_list_api(std::string(result.data.begin(), result.data.end()));
}

void TikTokProvider::load_seed_list() {
	seeds_loaded = true;
	char *buf = (char *) malloc(0x10001);
	if (!buf) return;
	u32 read_size = 0;
	Result_with_string res = Path(DEF_MAIN_DIR + "videos.txt").read_file((u8 *) buf, 0x10000, read_size);
	if (res.code == 0) {
		buf[read_size] = '\0';
		std::string line;
		for (u32 i = 0; i <= read_size; i++) {
			if (i == read_size || buf[i] == '\n') {
				std::string id = tiktok::extract_video_id(line);
				if (id.size()) seed_ids.push_back(id);
				line.clear();
			} else line.push_back(buf[i]);
		}
		std::shuffle(seed_ids.begin(), seed_ids.end(), dedupe.random());
		logger.info("feed", "seed list: " + std::to_string(seed_ids.size()) + " videos");
	}
	free(buf);
}

ItemsResult TikTokProvider::run_seed_list() {
	if (!seeds_loaded) load_seed_list();
	std::vector<std::string> batch;
	while (seed_ids.size() && (int) batch.size() < SEED_BATCH) {
		std::string id = seed_ids.back();
		seed_ids.pop_back();
		if (!dedupe.seen(id)) batch.push_back(id);
	}
	if (batch.empty()) return ItemsResult::failure(Error::EXHAUSTED, "no more videos in videos.txt");

	std::vector<HttpRequest> requests;
	for (auto &id : batch) {
		std::string url = std::string(SITE) + "/@/video/" + id;
		auto headers = page_headers(url, std::string(SITE) + "/foryou");
		headers["Accept"] = "text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8";
		requests.push_back(HttpRequest::GET(url, headers));
	}
	auto results = session->perform(requests);
	std::vector<FeedItem> items;
	Error worst = Error::NONE;
	std::string worst_msg;
	for (size_t i = 0; i < results.size(); i++) {
		remember_cookies(requests[i].url, results[i]);
		Error err = classify(results[i]);
		if (err == Error::NONE) {
			auto parsed = tiktok::parse_video_detail_page(std::string(results[i].data.begin(), results[i].data.end()));
			if (parsed.ok()) items.push_back(parsed.value);
			else err = parsed.error, worst_msg = parsed.message;
		} else worst_msg = network_error_message(results[i]);
		if (severity(err) > severity(worst)) worst = err;
	}
	if (items.empty()) return ItemsResult::failure(worst == Error::NONE ? Error::PARSE : worst, worst_msg);
	return ItemsResult::success(items);
}

ItemsResult TikTokProvider::run(Strategy strategy) {
	switch (strategy) {
		case FORYOU_PAGE : return run_foryou_page();
		case LISTING_API : return run_listing_api();
		case SEED_LIST : return run_seed_list();
		default : return ItemsResult::failure(Error::PARSE, "unknown strategy");
	}
}

ItemsResult TikTokProvider::fetch_next_page() {
	static const char *NAMES[STRATEGY_COUNT] = {"foryou-page", "listing-api", "seed-list"};
	if (!wifi_connected()) return ItemsResult::failure(Error::NO_WIFI, "No Wi-Fi connection");

	Error worst = Error::NONE;
	std::string worst_msg;
	uint64_t shortest_wait = 0;
	auto record = [&] (Error e, const std::string &msg) {
		if (severity(e) > severity(worst)) worst = e, worst_msg = msg;
	};
	for (int s = 0; s < STRATEGY_COUNT; s++) {
		StrategyState &st = states[s];
		if (st.disabled) continue;
		uint64_t now = now_ms();
		if (!st.backoff.allowed(now)) {
			uint64_t wait = st.backoff.wait_ms(now);
			if (!shortest_wait || wait < shortest_wait) shortest_wait = wait;
			continue;
		}
		ItemsResult res = run((Strategy) s);
		if (res.ok()) {
			auto fresh = dedupe.take_new(res.value);
			if (fresh.empty() && s == FORYOU_PAGE) {
				// the logged-out page repeats itself; one retry as a brand-new visitor
				{
					std::lock_guard<std::mutex> guard(jar_lock);
					jar.clear();
				}
				res = run((Strategy) s);
				if (res.ok()) fresh = dedupe.take_new(res.value);
			}
			st.backoff.on_success();
			if (fresh.size()) {
				logger.info("feed", std::string(NAMES[s]) + ": " + std::to_string(fresh.size()) + " new videos");
				return ItemsResult::success(fresh);
			}
			st.backoff.hold(now_ms(), EXHAUSTED_HOLD_MS);
			record(Error::EXHAUSTED, "");
			continue;
		}
		logger.warning("feed", std::string(NAMES[s]) + ": " + res.message);
		if (res.error == Error::SIGNING_REQUIRED) {
			st.disabled = true;
		} else if (res.error == Error::EXHAUSTED) {
			st.backoff.hold(now_ms(), EXHAUSTED_HOLD_MS);
		} else {
			st.backoff.on_failure(now_ms(), res.error == Error::RATE_LIMITED || res.error == Error::HTTP_FORBIDDEN);
		}
		record(res.error, res.message);
	}

	switch (worst) {
		case Error::NONE :
			if (shortest_wait) return ItemsResult::failure(Error::RATE_LIMITED, "Waiting " + std::to_string((shortest_wait + 999) / 1000) + " s before asking again");
			return ItemsResult::failure(Error::SIGNING_REQUIRED, "Feed unavailable, try updating the app");
		case Error::EXHAUSTED :
			return ItemsResult::failure(Error::EXHAUSTED, "No new videos right now. Try again in a minute, or add links to " + DEF_MAIN_DIR + "videos.txt");
		case Error::PARSE :
		case Error::SIGNING_REQUIRED :
			return ItemsResult::failure(worst, "Feed unavailable, try updating the app");
		case Error::RATE_LIMITED :
		case Error::HTTP_FORBIDDEN :
			return ItemsResult::failure(worst, "The site is limiting requests. Slowing down, try again later");
		default :
			return ItemsResult::failure(worst, worst_msg);
	}
}

feed::Result<std::string> TikTokProvider::resolve_playable_url(const FeedItem &item, const feed::DeviceCaps &caps) {
	int idx = tiktok::select_variant(item, caps);
	if (idx < 0) return feed::Result<std::string>::failure(Error::UNSUPPORTED_CODEC, "Only HEVC is available for this video, skipping");
	return feed::Result<std::string>::success(item.variants[idx].url);
}

std::map<std::string, std::string> TikTokProvider::media_headers(const std::string &url) {
	std::map<std::string, std::string> headers = {
		{"Referer", std::string(SITE) + "/"},
		{"Origin", SITE},
	};
	std::lock_guard<std::mutex> guard(jar_lock);
	std::string cookie = jar.header_for(tiktok::url_host(url));
	if (cookie.size()) headers["Cookie"] = cookie;
	return headers;
}

void TikTokProvider::clear_session() {
	std::lock_guard<std::mutex> guard(jar_lock);
	jar.clear();
}
