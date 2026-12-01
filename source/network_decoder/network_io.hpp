#pragma once
#include <vector>
#include <map>
#include <string>
#include <functional>
#include <3ds.h>
#include <curl/curl.h>
#include "definitions.hpp"


enum class NetworkErrorKind {
	NONE,
	DNS,
	CONNECT,
	TLS,
	TIMEOUT,
	OTHER,
};

struct NetworkResult {
	std::string redirected_url;
	bool fail = false; // whether some network error occured; receiving http error code like 404 is still counted as a 'success'
	std::string error;
	NetworkErrorKind error_kind = NetworkErrorKind::NONE;
	std::vector<std::string> set_cookies; // every Set-Cookie line of the final response
	int status_code = -1;
	std::string status_message;
	std::vector<u8> data;
	std::map<std::string, std::string> response_headers;
	
	bool status_code_is_success() const { return status_code / 100 == 2; }
	std::string get_header(std::string key);
	std::string get_header_const(std::string key) const;
};
struct HttpRequest { // including https
	std::string method;
	std::string url;
	std::map<std::string, std::string> headers;
	std::string body;
	bool follow_redirect = true; // ignored when method == POST (never follow redirects when posting)
	
	using progress_callback_t = std::function<void (u64, u64)>;
	progress_callback_t progress_func{};
	using on_finish_callback_t = std::function<void (NetworkResult &, int)>;
	on_finish_callback_t on_finish{};
	std::string resolve_override_ip; // connect here instead of resolving the host (used by DoH)
	
	static std::map<std::string, std::string> default_headers_added(std::map<std::string, std::string> headers) {
		static const std::string DEFAULT_USER_AGENT = DEF_BROWSER_USER_AGENT;
		static const std::map<std::string, std::string> default_headers = {
			{"Accept", "*/*"},
			{"Connection", "Keep-Alive"},
			{"User-Agent", DEFAULT_USER_AGENT}
		};
		for (auto default_header : default_headers) if (!headers.count(default_header.first)) headers[default_header.first] = default_header.second;
		return headers;
	}
	static HttpRequest make(const std::string &method, const std::string &url, const std::map<std::string, std::string> &headers, const std::string &body, bool follow_redirect) {
		HttpRequest res;
		res.method = method;
		res.url = url;
		res.headers = default_headers_added(headers);
		res.body = body;
		res.follow_redirect = follow_redirect;
		return res;
	}
	static HttpRequest GET(const std::string &url, const std::map<std::string, std::string> &headers, bool follow_redirect = true) {
		return make("GET", url, headers, "", follow_redirect);
	}
	static HttpRequest POST(const std::string &url, const std::map<std::string, std::string> &headers, const std::string &body) {
		return make("POST", url, headers, body, false);
	}
	HttpRequest with_progress_func(progress_callback_t progress_func) const {
		HttpRequest res = *this;
		res.progress_func = progress_func;
		return res;
	}
	HttpRequest with_on_finish_callback(on_finish_callback_t on_finish) const {
		HttpRequest res = *this;
		res.on_finish = on_finish;
		return res;
	}
};

struct NetworkSessionList { // one instance per thread
private :
	void deinit(); // will be called for each instance when the app exits
	
	bool curl_add_request(const HttpRequest &request, NetworkResult *res);
	CURLMcode curl_perform_requests();
	void curl_clear_requests();
public :
	// used for libcurl
	CURLM* curl_multi = NULL; // curl manages sessions within a single CURL *
	struct RequestInternal {
		CURL *curl;
		NetworkResult *res;
		char *errbuf;
		std::string orig_url;
		HttpRequest::on_finish_callback_t on_finish;
		struct curl_slist *headers;
		struct curl_slist *resolve;
	};
	std::vector<RequestInternal> curl_requests; // {curl context, corresponding result, error buffer}
	
	volatile bool inited = false;
	
	// this function does NOT perform any network/socket related operations
	void init();
	void close_sessions();
	
	// network operations
	NetworkResult perform(const HttpRequest &request);
	std::vector<NetworkResult> perform(const std::vector<HttpRequest> &requests);
	
	static void at_exit();
	static void exit_request();
};

void lock_network_state();

// applies the DNS settings to the resolver and wires up DoH
void network_apply_dns_settings();
// strips the query string unless debug logging is on
std::string redact_url(const std::string &url);
// a short message for the user
std::string network_error_message(const NetworkResult &result);
void unlock_network_state();

#define HTTP_STATUS_CODE_OK 200
#define HTTP_STATUS_CODE_NO_CONTENT 204
#define HTTP_STATUS_CODE_PARTIAL_CONTENT 206
#define HTTP_STATUS_CODE_FORBIDDEN 403
#define HTTP_STATUS_CODE_NOT_FOUND 404
