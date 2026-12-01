#include "test.hpp"
#include "providers/tiktok/session.hpp"
#include "providers/tiktok/tiktok_parser.hpp"

#include <fstream>
#include <sstream>

using namespace tiktok;
using feed::Error;
using feed::FeedItem;

static std::string read_fixture(const std::string &name) {
	std::ifstream f("fixtures/" + name, std::ios::binary);
	std::stringstream ss;
	ss << f.rdbuf();
	return ss.str();
}

static std::string replace_all(std::string s, const std::string &from, const std::string &to) {
	for (size_t pos = 0; (pos = s.find(from, pos)) != std::string::npos; pos += to.size()) s.replace(pos, from.size(), to);
	return s;
}

TEST(tiktok_extract_rehydration_json) {
	std::string html = read_fixture("foryou_page.html");
	CHECK(html.size() > 1000);
	std::string json = extract_rehydration_json(html);
	CHECK(json.size() > 0 && json[0] == '{' && json.back() == '}');
	CHECK(json.find("tiktok-environment") == std::string::npos); // the decoy script before it is skipped
	CHECK(extract_rehydration_json("<html><script id=\"other\">{}</script></html>").empty());
	CHECK(extract_rehydration_json("<script id=\"__UNIVERSAL_DATA_FOR_REHYDRATION__\">{\"a\":1}").empty()); // unterminated
}

TEST(tiktok_parse_foryou_fixture) {
	auto res = parse_foryou_page(read_fixture("foryou_page.html"));
	CHECK(res.ok());
	CHECK_EQ(res.value.size(), 2u);
	if (res.value.size() != 2) return;
	const FeedItem &a = res.value[0];
	CHECK_EQ(a.id, std::string("7000000000000000001"));
	CHECK_EQ(a.author, std::string("sample_user_1"));
	CHECK_EQ(a.author_nickname, std::string("Sample User 1"));
	CHECK_EQ(a.description, std::string("Sample clip 1 #fixture"));
	CHECK_EQ(a.music_title, std::string("original sound - Sample Artist 1"));
	CHECK_EQ(a.duration_sec, 6);
	CHECK_EQ(a.likes, 851200u);
	CHECK_EQ(a.comments, 3094u);
	CHECK_EQ(a.shares, 36300u);
	CHECK(a.cover_url.find("image-cdn.example.invalid") != std::string::npos);
	CHECK_EQ(a.variants.size(), 5u); // 4 from bitrateInfo + the default playAddr
	CHECK_EQ(a.variants[0].codec, std::string("h264"));
	CHECK_EQ(a.variants[0].width, 720);
	CHECK_EQ(a.variants[0].height, 1280);
	CHECK_EQ(a.variants[0].bitrate, 1300695);
	CHECK_EQ(a.variants[0].mirrors.size(), 2u);
	const FeedItem &b = res.value[1];
	CHECK_EQ(b.duration_sec, 206);
}

TEST(tiktok_parse_video_detail_fixture) {
	auto res = parse_video_detail_page(read_fixture("video_detail_page.html"));
	CHECK(res.ok());
	CHECK(res.value.id.size() > 0);
	CHECK(res.value.variants.size() >= 3);
	int idx = select_variant(res.value, feed::DeviceCaps());
	CHECK(idx >= 0);
	if (idx >= 0) {
		CHECK(is_h264(res.value.variants[idx].codec));
		CHECK_EQ(res.value.variants[idx].width, 576);
	}
}

TEST(tiktok_parse_errors) {
	CHECK(parse_foryou_page("<html></html>").error == Error::PARSE);
	CHECK(parse_foryou_page("<script id=\"__UNIVERSAL_DATA_FOR_REHYDRATION__\" type=\"application/json\">{not json</script>").error == Error::PARSE);
	CHECK(parse_foryou_page("<script id=\"__UNIVERSAL_DATA_FOR_REHYDRATION__\" type=\"application/json\">{\"__DEFAULT_SCOPE__\":{}}</script>").error == Error::PARSE);
	auto status = parse_foryou_page("<script id=\"__UNIVERSAL_DATA_FOR_REHYDRATION__\" type=\"application/json\">"
		"{\"__DEFAULT_SCOPE__\":{\"webapp.foryou.video\":{\"statusCode\":10201}}}</script>");
	CHECK(status.error == Error::HTTP_OTHER);
	// wrong types everywhere must not crash, items are just skipped
	auto odd = parse_foryou_page("<script id=\"__UNIVERSAL_DATA_FOR_REHYDRATION__\" type=\"application/json\">"
		"{\"__DEFAULT_SCOPE__\":{\"webapp.foryou.video\":{\"statusCode\":0,\"itemList\":[1,\"x\",{\"id\":5},{\"id\":\"1\",\"video\":[]},"
		"{\"id\":\"2\",\"video\":{\"bitrateInfo\":[{\"PlayAddr\":{\"UrlList\":[3,\"javascript:x\"]}}]}}]}}}</script>");
	CHECK(odd.ok());
	CHECK_EQ(odd.value.size(), 0u);
	CHECK(parse_video_detail_page("<html></html>").error == Error::PARSE);
}

TEST(tiktok_ads_are_skipped) {
	std::string html = read_fixture("foryou_page.html");
	size_t first = html.find("\"isAd\":false");
	CHECK(first != std::string::npos);
	html.replace(first, 12, "\"isAd\":true");
	auto res = parse_foryou_page(html);
	CHECK(res.ok());
	CHECK_EQ(res.value.size(), 1u);
}

TEST(tiktok_unsigned_listing_is_signing_required) {
	auto res = parse_item_list_api(read_fixture("recommend_unsigned.json"));
	CHECK(res.error == Error::SIGNING_REQUIRED);
	CHECK(parse_item_list_api("").error == Error::SIGNING_REQUIRED);
	CHECK(parse_item_list_api("{\"itemList\":[]}").error == Error::SIGNING_REQUIRED);
	CHECK(parse_item_list_api("{\"status_code\":10101}").error == Error::HTTP_OTHER);
	CHECK(parse_item_list_api("<html>").error == Error::PARSE);
}

TEST(tiktok_codec_detection) {
	CHECK(is_h264("h264"));
	CHECK(is_h264("H264"));
	CHECK(is_h264("avc1.64001f"));
	CHECK(!is_h264("h265_hvc1"));
	CHECK(!is_h264("bytevc1"));
	CHECK(!is_h264("hevc"));
	CHECK(!is_h264("hev1"));
	CHECK(!is_h264(""));
	CHECK(!is_h264("vp9"));
}

TEST(tiktok_select_variant_prefers_smallest_h264) {
	FeedItem item;
	auto add = [&] (int w, int h, int br, const char *codec) {
		feed::VideoVariant v;
		v.url = "https://x/" + std::to_string(item.variants.size());
		v.width = w; v.height = h; v.bitrate = br; v.codec = codec;
		item.variants.push_back(v);
	};
	add(1080, 1920, 900000, "h265_hvc1");
	add(720, 1280, 1300000, "h264");
	add(540, 960, 800000, "bytevc1");
	add(576, 1024, 1400000, "h264");
	add(576, 1024, 1100000, "h264");
	feed::DeviceCaps caps;
	CHECK_EQ(select_variant(item, caps), 4);
	caps.max_width = 480; caps.max_height = 854; // nothing fits, still picks the smallest
	CHECK_EQ(select_variant(item, caps), 4);
}

TEST(tiktok_hevc_only_is_skipped) {
	std::string html = replace_all(read_fixture("foryou_page.html"), "\"h264\"", "\"bytevc1\"");
	auto res = parse_foryou_page(html);
	CHECK(res.ok());
	for (auto &item : res.value) CHECK_EQ(select_variant(item, feed::DeviceCaps()), -1);
}

TEST(tiktok_extract_video_id) {
	CHECK_EQ(extract_video_id("https://www.tiktok.com/@someone/video/7692127369112456478?lang=en"), std::string("7692127369112456478"));
	CHECK_EQ(extract_video_id("7692127369112456478"), std::string("7692127369112456478"));
	CHECK_EQ(extract_video_id("  7692127369112456478 \r"), std::string("7692127369112456478"));
	CHECK_EQ(extract_video_id("# comment 7692127369112456478"), std::string(""));
	CHECK_EQ(extract_video_id("12345"), std::string(""));
	CHECK_EQ(extract_video_id(""), std::string(""));
}

TEST(tiktok_cookie_jar) {
	CookieJar jar;
	jar.store("www.tiktok.com", std::vector<std::string>{
		"ttwid=1%7Cabc; Domain=.tiktok.com; Path=/; Expires=Wed, 01 Dec 2027 00:00:00 GMT; HttpOnly; Secure",
		"tt_chain_token=xyz; Domain=tiktok.com; Path=/; Max-Age=15552000",
		"tt_csrf_token=hostonly; Path=/; Secure",
		"evil=1; Domain=example.com",
		"tld=1; Domain=com",
		"broken",
	});
	CHECK_EQ(jar.size(), 3u);
	CHECK(jar.has("ttwid"));
	std::string www = jar.header_for("www.tiktok.com");
	CHECK(www.find("ttwid=1%7Cabc") != std::string::npos);
	CHECK(www.find("tt_chain_token=xyz") != std::string::npos);
	CHECK(www.find("tt_csrf_token=hostonly") != std::string::npos);
	std::string m = jar.header_for("m.tiktok.com");
	CHECK(m.find("ttwid") != std::string::npos);
	CHECK(m.find("tt_csrf_token") == std::string::npos);
	CHECK(jar.header_for("nottiktok.com").empty());
	CHECK(jar.header_for("v16m-webapp.tiktokcdn-us.com").empty());
	jar.store("www.tiktok.com", "ttwid=; Domain=.tiktok.com; Max-Age=0");
	CHECK(!jar.has("ttwid"));
	jar.store("www.tiktok.com", "tt_chain_token=new; Domain=.tiktok.com");
	CHECK(jar.header_for("www.tiktok.com").find("tt_chain_token=new") != std::string::npos);
	jar.clear();
	CHECK(jar.header_for("www.tiktok.com").empty());
}

TEST(tiktok_url_host) {
	CHECK_EQ(url_host("https://WWW.TikTok.com/foryou?x=1"), std::string("www.tiktok.com"));
	CHECK_EQ(url_host("https://a.b:8443/x"), std::string("a.b"));
	CHECK_EQ(url_host("https://user@a.b"), std::string("a.b"));
}

TEST(tiktok_backoff) {
	Backoff b;
	CHECK(b.allowed(0));
	b.on_failure(1000, false);
	CHECK(!b.allowed(2999));
	CHECK(b.allowed(3000));
	b.on_failure(3000, false);
	CHECK_EQ(b.wait_ms(3000), 4000u);
	b.on_success();
	CHECK(b.allowed(3000));
	for (int i = 0; i < 30; i++) b.on_failure(0, true);
	CHECK_EQ(b.wait_ms(0), (uint64_t) Backoff::MAX_MS);
	b.on_success();
	b.on_failure(0, true);
	CHECK_EQ(b.wait_ms(0), (uint64_t) Backoff::RATE_LIMIT_BASE_MS);
	b.on_success();
	b.hold(100, 50);
	CHECK(!b.allowed(149));
	CHECK(b.allowed(150));
	CHECK_EQ(b.failure_count(), 0);
}

TEST(tiktok_dedupe_and_shuffle) {
	Deduper d(42);
	std::vector<FeedItem> page;
	for (int i = 0; i < 20; i++) {
		FeedItem it;
		it.id = std::to_string(i);
		page.push_back(it);
	}
	FeedItem dup;
	dup.id = "3";
	page.push_back(dup);
	auto first = d.take_new(page);
	CHECK_EQ(first.size(), 20u);
	bool shuffled = false;
	for (size_t i = 0; i < first.size(); i++) if (first[i].id != std::to_string(i)) shuffled = true;
	CHECK(shuffled);
	auto again = d.take_new(page);
	CHECK_EQ(again.size(), 0u);
	CHECK(d.seen("7"));
	CHECK_EQ(d.seen_count(), 20u);
}

TEST(tiktok_prefetch_rule) {
	CHECK(!should_prefetch(0, 10));
	CHECK(!should_prefetch(6, 10));
	CHECK(should_prefetch(7, 10));
	CHECK(should_prefetch(9, 10));
	CHECK(should_prefetch(0, 2));
}
