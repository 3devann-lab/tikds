#pragma once
#include "providers/feed_provider.hpp"
#include "providers/tiktok/session.hpp"

#include <mutex>
#include <string>
#include <vector>

struct NetworkSessionList;
struct NetworkResult;

// TikTok's logged-out web feed, tried as a chain of strategies
class TikTokProvider : public feed::FeedProvider {
public:
	TikTokProvider();
	~TikTokProvider();

	feed::Result<std::vector<feed::FeedItem>> fetch_next_page() override;
	feed::Result<std::string> resolve_playable_url(const feed::FeedItem &item, const feed::DeviceCaps &caps) override;
	std::map<std::string, std::string> media_headers(const std::string &url) override;
	void clear_session() override;

private:
	enum Strategy { FORYOU_PAGE, LISTING_API, SEED_LIST, STRATEGY_COUNT };
	struct StrategyState {
		tiktok::Backoff backoff;
		bool disabled = false; // needs request signing, skipped for the rest of the session
	};

	std::mutex jar_lock;
	tiktok::CookieJar jar;
	tiktok::Deduper dedupe;
	NetworkSessionList *session;
	StrategyState states[STRATEGY_COUNT];
	std::vector<std::string> seed_ids;
	bool seeds_loaded = false;

	feed::Result<std::vector<feed::FeedItem>> run(Strategy strategy);
	feed::Result<std::vector<feed::FeedItem>> run_foryou_page();
	feed::Result<std::vector<feed::FeedItem>> run_listing_api();
	feed::Result<std::vector<feed::FeedItem>> run_seed_list();
	void load_seed_list();
	std::map<std::string, std::string> page_headers(const std::string &url, const std::string &referer);
	void remember_cookies(const std::string &url, const NetworkResult &result);
	static feed::Error classify(const NetworkResult &result);
};
