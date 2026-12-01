#include "providers/tiktok/tiktok_parser.hpp"

#include <stdlib.h>
#include <algorithm>

#define RAPIDJSON_HAS_STDSTRING 1
#include "rapidjson/document.h"

using feed::Error;
using feed::FeedItem;
using feed::VideoVariant;
using rapidjson::Value;

namespace tiktok {

static const char *SCRIPT_MARKER = "id=\"__UNIVERSAL_DATA_FOR_REHYDRATION__\"";

std::string extract_rehydration_json(const std::string &html) {
	size_t marker = html.find(SCRIPT_MARKER);
	if (marker == std::string::npos) return "";
	size_t tag_start = html.rfind("<script", marker);
	size_t tag_end = html.find('>', marker);
	if (tag_start == std::string::npos || tag_end == std::string::npos) return "";
	size_t close = html.find("</script>", tag_end);
	if (close == std::string::npos) return "";
	return html.substr(tag_end + 1, close - tag_end - 1);
}

namespace {

const Value *member(const Value *v, const char *key) {
	if (!v || !v->IsObject()) return NULL;
	auto it = v->FindMember(key);
	return it == v->MemberEnd() ? NULL : &it->value;
}

std::string str(const Value *v) {
	if (!v) return "";
	if (v->IsString()) return std::string(v->GetString(), v->GetStringLength());
	if (v->IsInt64()) return std::to_string(v->GetInt64());
	if (v->IsUint64()) return std::to_string(v->GetUint64());
	return "";
}

// counts come as numbers in "stats" and as strings in "statsV2"
bool number(const Value *v, uint64_t &out) {
	if (!v) return false;
	if (v->IsUint64()) { out = v->GetUint64(); return true; }
	if (v->IsInt64()) { out = v->GetInt64() < 0 ? 0 : v->GetInt64(); return true; }
	if (v->IsDouble()) { out = v->GetDouble() < 0 ? 0 : (uint64_t) v->GetDouble(); return true; }
	if (v->IsString()) {
		const char *s = v->GetString();
		char *end;
		unsigned long long res = strtoull(s, &end, 10);
		if (end == s || *end) return false;
		out = res;
		return true;
	}
	return false;
}

int integer(const Value *v) {
	uint64_t res = 0;
	if (!number(v, res)) return 0;
	return res > 0x7FFFFFFF ? 0x7FFFFFFF : (int) res;
}

uint64_t stat(const Value *item, const char *key) {
	uint64_t res = 0;
	if (number(member(member(item, "stats"), key), res)) return res;
	if (number(member(member(item, "statsV2"), key), res)) return res;
	return 0;
}

std::vector<std::string> url_list(const Value *list) {
	std::vector<std::string> res;
	if (!list || !list->IsArray()) return res;
	for (auto &u : list->GetArray()) {
		std::string s = str(&u);
		if (s.compare(0, 8, "https://") == 0 || s.compare(0, 7, "http://") == 0) res.push_back(s);
	}
	return res;
}

bool parse_item(const Value &item, FeedItem &out) {
	if (!item.IsObject()) return false;
	const Value *is_ad = member(&item, "isAd");
	if (is_ad && is_ad->IsBool() && is_ad->GetBool()) return false;
	out.id = str(member(&item, "id"));
	if (out.id.empty()) return false;
	const Value *video = member(&item, "video");
	if (!video) return false;

	const Value *author = member(&item, "author");
	out.author = str(member(author, "uniqueId"));
	out.author_nickname = str(member(author, "nickname"));
	out.description = str(member(&item, "desc"));
	const Value *music = member(&item, "music");
	out.music_title = str(member(music, "title"));
	std::string music_author = str(member(music, "authorName"));
	if (music_author.size() && out.music_title.size()) out.music_title += " - " + music_author;
	else if (out.music_title.empty()) out.music_title = music_author;

	out.likes = stat(&item, "diggCount");
	out.comments = stat(&item, "commentCount");
	out.shares = stat(&item, "shareCount");
	out.duration_sec = integer(member(video, "duration"));

	const Value *zoom = member(video, "zoomCover");
	for (const char *size : {"240", "480", "720", "960"}) {
		out.cover_url = str(member(zoom, size));
		if (out.cover_url.size()) break;
	}
	if (out.cover_url.empty()) out.cover_url = str(member(video, "cover"));
	if (out.cover_url.empty()) out.cover_url = str(member(video, "originCover"));

	const Value *bitrates = member(video, "bitrateInfo");
	if (bitrates && bitrates->IsArray()) {
		for (auto &b : bitrates->GetArray()) {
			const Value *addr = member(&b, "PlayAddr");
			auto urls = url_list(member(addr, "UrlList"));
			if (urls.empty()) continue;
			VideoVariant v;
			v.url = urls[0];
			v.mirrors.assign(urls.begin() + 1, urls.end());
			v.width = integer(member(addr, "Width"));
			v.height = integer(member(addr, "Height"));
			v.bitrate = integer(member(&b, "Bitrate"));
			v.codec = str(member(&b, "CodecType"));
			out.variants.push_back(v);
		}
	}
	// some items only carry the default stream
	std::string play_addr = str(member(video, "playAddr"));
	if (play_addr.size()) {
		bool known = false;
		for (auto &v : out.variants) if (v.url == play_addr) known = true;
		if (!known) {
			VideoVariant v;
			v.url = play_addr;
			v.width = integer(member(video, "width"));
			v.height = integer(member(video, "height"));
			v.bitrate = integer(member(video, "bitrate"));
			v.codec = str(member(video, "codecType"));
			out.variants.push_back(v);
		}
	}
	return !out.variants.empty();
}

bool parse_json(rapidjson::Document &doc, const std::string &json) {
	doc.Parse(json.c_str(), json.size());
	return !doc.HasParseError() && doc.IsObject();
}

const Value *scope(const rapidjson::Document &doc, const char *key) {
	return member(member(&doc, "__DEFAULT_SCOPE__"), key);
}

}

feed::Result<std::vector<FeedItem>> parse_foryou_page(const std::string &html) {
	using R = feed::Result<std::vector<FeedItem>>;
	std::string json = extract_rehydration_json(html);
	if (json.empty()) return R::failure(Error::PARSE, "page data not found (site layout changed?)");
	rapidjson::Document doc;
	if (!parse_json(doc, json)) return R::failure(Error::PARSE, "page data is not valid JSON");
	const Value *fyp = scope(doc, "webapp.foryou.video");
	if (!fyp) return R::failure(Error::PARSE, "no feed in page data (site layout changed?)");
	int status = integer(member(fyp, "statusCode"));
	if (status != 0) return R::failure(Error::HTTP_OTHER, "feed status " + std::to_string(status));
	const Value *list = member(fyp, "itemList");
	if (!list || !list->IsArray()) return R::failure(Error::PARSE, "feed has no item list");
	std::vector<FeedItem> items;
	for (auto &it : list->GetArray()) {
		FeedItem item;
		if (parse_item(it, item)) items.push_back(item);
	}
	return R::success(items);
}

feed::Result<FeedItem> parse_video_detail_page(const std::string &html) {
	using R = feed::Result<FeedItem>;
	std::string json = extract_rehydration_json(html);
	if (json.empty()) return R::failure(Error::PARSE, "page data not found (site layout changed?)");
	rapidjson::Document doc;
	if (!parse_json(doc, json)) return R::failure(Error::PARSE, "page data is not valid JSON");
	const Value *detail = scope(doc, "webapp.video-detail");
	if (!detail) return R::failure(Error::PARSE, "no video in page data");
	int status = integer(member(detail, "statusCode"));
	if (status != 0) return R::failure(Error::HTTP_OTHER, "video unavailable (status " + std::to_string(status) + ")");
	FeedItem item;
	const Value *item_struct = member(member(detail, "itemInfo"), "itemStruct");
	if (!item_struct || !parse_item(*item_struct, item)) return R::failure(Error::PARSE, "video has no playable stream");
	return R::success(item);
}

feed::Result<std::vector<FeedItem>> parse_item_list_api(const std::string &body) {
	using R = feed::Result<std::vector<FeedItem>>;
	if (body.empty()) return R::failure(Error::SIGNING_REQUIRED, "empty response");
	rapidjson::Document doc;
	if (!parse_json(doc, body)) return R::failure(Error::PARSE, "response is not valid JSON");
	const Value *list = member(&doc, "itemList");
	if (!list || !list->IsArray() || list->Empty()) {
		int status = integer(member(&doc, "status_code"));
		if (status == 0) status = integer(member(&doc, "statusCode"));
		if (status != 0) return R::failure(Error::HTTP_OTHER, "listing status " + std::to_string(status));
		return R::failure(Error::SIGNING_REQUIRED, "listing returned no items");
	}
	std::vector<FeedItem> items;
	for (auto &it : list->GetArray()) {
		FeedItem item;
		if (parse_item(it, item)) items.push_back(item);
	}
	return R::success(items);
}

static std::string lower(std::string s) {
	for (auto &c : s) if (c >= 'A' && c <= 'Z') c = c - 'A' + 'a';
	return s;
}

bool is_h264(const std::string &codec_) {
	std::string codec = lower(codec_);
	if (codec.find("265") != std::string::npos || codec.find("hevc") != std::string::npos ||
		codec.find("hvc") != std::string::npos || codec.find("hev") != std::string::npos ||
		codec.find("bytevc") != std::string::npos) return false;
	return codec.find("h264") != std::string::npos || codec.find("avc") != std::string::npos;
}

int select_variant(const FeedItem &item, const feed::DeviceCaps &caps) {
	int best = -1;
	bool best_fits = false;
	for (size_t i = 0; i < item.variants.size(); i++) {
		const VideoVariant &v = item.variants[i];
		if (!is_h264(v.codec) || v.url.empty()) continue;
		bool fits = v.width > 0 && v.height > 0 && std::min(v.width, v.height) <= std::min(caps.max_width, caps.max_height) &&
			std::max(v.width, v.height) <= std::max(caps.max_width, caps.max_height);
		if (best == -1) {
			best = i;
			best_fits = fits;
			continue;
		}
		const VideoVariant &b = item.variants[best];
		long long pixels = (long long) v.width * v.height, best_pixels = (long long) b.width * b.height;
		bool better;
		if (fits != best_fits) better = fits;
		else if (pixels != best_pixels) better = pixels < best_pixels;
		else better = v.bitrate < b.bitrate;
		if (better) {
			best = i;
			best_fits = fits;
		}
	}
	return best;
}

std::string extract_video_id(const std::string &text) {
	auto is_digit = [] (char c) { return c >= '0' && c <= '9'; };
	size_t pos = text.find("/video/");
	size_t start = pos == std::string::npos ? 0 : pos + 7;
	while (start < text.size() && (text[start] == ' ' || text[start] == '\t')) start++;
	size_t end = start;
	while (end < text.size() && is_digit(text[end])) end++;
	if (end - start < 10 || end - start > 25) return "";
	if (pos == std::string::npos) { // bare id: nothing but whitespace around it
		for (size_t i = end; i < text.size(); i++) if (!(text[i] == ' ' || text[i] == '\t' || text[i] == '\r' || text[i] == '\n')) return "";
	}
	return text.substr(start, end - start);
}

} // namespace tiktok
