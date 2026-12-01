#pragma once
#include "providers/feed_provider.hpp"

#include <string>
#include <vector>

// parsing of TikTok's public web pages, kept free of network and 3DS code
namespace tiktok {

// JSON text of <script id="__UNIVERSAL_DATA_FOR_REHYDRATION__">, empty if missing
std::string extract_rehydration_json(const std::string &html);

// items from the For You page's embedded data ("webapp.foryou.video")
feed::Result<std::vector<feed::FeedItem>> parse_foryou_page(const std::string &html);

// the single item on a /@user/video/<id> page ("webapp.video-detail")
feed::Result<feed::FeedItem> parse_video_detail_page(const std::string &html);

// response of the web app's recommend listing; an answer without items is
// what the endpoint sends to unsigned requests, reported as SIGNING_REQUIRED
feed::Result<std::vector<feed::FeedItem>> parse_item_list_api(const std::string &body);

bool is_h264(const std::string &codec);
// index of the variant to play: H.264 only, smallest first; -1 if there is none
int select_variant(const feed::FeedItem &item, const feed::DeviceCaps &caps);

// video id from a share URL (".../video/123") or a bare id; empty if none
std::string extract_video_id(const std::string &text);

} // namespace tiktok
