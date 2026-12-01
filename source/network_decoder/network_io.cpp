#include "headers.hpp"
#include "network_io.hpp"
#include "network/dns_resolver.hpp"
#include <deque>

#include <fcntl.h>

#include <sys/types.h>

#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>

static volatile bool exiting = false;

static std::vector<NetworkSessionList *> deinit_list;

void NetworkSessionList::init() {
	inited = true;
	deinit_list.push_back(this);
}
void NetworkSessionList::deinit() {
	inited = false;
	
	// curl cleanup
	if (curl_multi) {
		curl_multi_cleanup(curl_multi);
		curl_multi = NULL;
	}
}
void NetworkSessionList::exit_request() {
	exiting = true;
}
void NetworkSessionList::at_exit() {
	for (auto session_list : deinit_list) session_list->deinit();
	deinit_list.clear();
}


static std::string remove_leading_whitespaces(std::string str) {
	size_t i = 0;
	while (i < str.size() && str[i] == ' ') i++;
	return str.substr(i, str.size() - i);
}

// libcurl callback functions
static size_t curl_receive_data_callback_func(char *in_ptr, size_t, size_t len, void *user_data) {
	std::vector<u8> *out = (std::vector<u8> *) user_data;
	out->insert(out->end(), in_ptr, in_ptr + len);
	
	// Util_log_save("curl", "received : " + std::to_string(len));
	return len;
}
static size_t curl_receive_headers_callback_func(char* in_ptr, size_t, size_t len, void *user_data) {
	NetworkResult *out = (NetworkResult *) user_data;
	
	std::string cur_line = std::string(in_ptr, in_ptr + len);
	if (cur_line.size() && cur_line.back() == '\n') cur_line.pop_back();
	if (cur_line.size() && cur_line.back() == '\r') cur_line.pop_back();
	if (cur_line.compare(0, 5, "HTTP/") == 0) { // a new response starts (e.g. after 100 Continue)
		out->response_headers.clear();
		out->set_cookies.clear();
		return len;
	}
	auto colon = std::find(cur_line.begin(), cur_line.end(), ':');
	if (colon != cur_line.end()) {
		std::string header_name = remove_leading_whitespaces(std::string(cur_line.begin(), colon));
		std::string header_content = remove_leading_whitespaces(std::string(colon + 1, cur_line.end()));
		for (auto &c : header_name) c = tolower(c);
		if (header_name == "set-cookie") out->set_cookies.push_back(header_content);
		out->response_headers[header_name] = header_content;
	}
	return len;
}
static int curl_set_socket_options(void *, curl_socket_t sockfd, curlsocktype purpose) {
	static const int SOCKET_BUFFER_MAX_SIZE = 0x8000;
	
	// expand socket buffer size
	setsockopt(sockfd, SOL_SOCKET, SO_RCVBUF, &SOCKET_BUFFER_MAX_SIZE, sizeof(int));
	
	return CURL_SOCKOPT_OK;
}
static int curl_progress_callback_func(void *data, curl_off_t dltotal, curl_off_t dlnow, curl_off_t ultotal, curl_off_t ulnow) {
	if (*(std::function<void (u64, u64)> *) data)
		(*(std::function<void (u64, u64)> *) data)(dlnow, dltotal);
	return CURL_PROGRESSFUNC_CONTINUE;
}

// host and port of a URL, port defaults to the scheme's
static bool split_url_host(const std::string &url, std::string &host, std::string &port) {
	CURLU *h = curl_url();
	if (!h) return false;
	bool ok = false;
	if (curl_url_set(h, CURLUPART_URL, url.c_str(), 0) == CURLUE_OK) {
		char *host_c = NULL, *port_c = NULL;
		if (curl_url_get(h, CURLUPART_HOST, &host_c, 0) == CURLUE_OK && curl_url_get(h, CURLUPART_PORT, &port_c, CURLU_DEFAULT_PORT) == CURLUE_OK) {
			host = host_c;
			port = port_c;
			ok = true;
		}
		curl_free(host_c);
		curl_free(port_c);
	}
	curl_url_cleanup(h);
	return ok;
}

// absolute URL for a Location header
static std::string resolve_redirect(const std::string &base, const std::string &location) {
	CURLU *h = curl_url();
	if (!h) return "";
	std::string res;
	if (curl_url_set(h, CURLUPART_URL, base.c_str(), 0) == CURLUE_OK && curl_url_set(h, CURLUPART_URL, location.c_str(), 0) == CURLUE_OK) {
		char *out = NULL;
		if (curl_url_get(h, CURLUPART_URL, &out, 0) == CURLUE_OK) res = out;
		curl_free(out);
	}
	curl_url_cleanup(h);
	return res;
}

std::string redact_url(const std::string &url) {
	if (var_debug_logging) return url;
	size_t q = url.find_first_of("?#");
	return q == std::string::npos ? url : url.substr(0, q) + "?...";
}

static NetworkErrorKind classify_curl_error(CURLcode code) {
	switch (code) {
		case CURLE_COULDNT_RESOLVE_HOST : return NetworkErrorKind::DNS;
		case CURLE_COULDNT_CONNECT : return NetworkErrorKind::CONNECT;
		case CURLE_OPERATION_TIMEDOUT : return NetworkErrorKind::TIMEOUT;
		case CURLE_SSL_CONNECT_ERROR :
		case CURLE_PEER_FAILED_VERIFICATION :
		case CURLE_SSL_CERTPROBLEM :
		case CURLE_SSL_CIPHER :
		case CURLE_SSL_CACERT_BADFILE :
		case CURLE_SSL_ISSUER_ERROR :
			return NetworkErrorKind::TLS;
		default : return NetworkErrorKind::OTHER;
	}
}

std::string network_error_message(const NetworkResult &result) {
	if (!result.fail) {
		if (result.status_code == 403) return "Access denied by the server (403)";
		if (result.status_code == 429) return "Too many requests, slowing down (429)";
		return "Server returned HTTP " + std::to_string(result.status_code);
	}
	switch (result.error_kind) {
		case NetworkErrorKind::DNS : return "DNS lookup failed: " + result.error;
		case NetworkErrorKind::CONNECT : return "Could not connect. Check Wi-Fi, the network may block this site";
		case NetworkErrorKind::TLS : return "Secure connection failed (TLS). Check the system clock";
		case NetworkErrorKind::TIMEOUT : return "Connection timed out";
		default : return result.error.size() ? result.error : "Network error";
	}
}

static NetworkSessionList doh_session_list;
static bool doh_transport(const std::vector<uint8_t> &query, std::vector<uint8_t> &response, std::string &error) {
	static const char *DOH_IPS[2] = {"8.8.8.8", "8.8.4.4"};
	static int ip_index = 0;
	if (!doh_session_list.inited) doh_session_list.init();
	HttpRequest request = HttpRequest::POST("https://dns.google/dns-query", {
		{"Content-Type", "application/dns-message"},
		{"Accept", "application/dns-message"}
	}, std::string(query.begin(), query.end()));
	request.resolve_override_ip = DOH_IPS[ip_index];
	NetworkResult result = doh_session_list.perform(request);
	if (result.fail || result.status_code != 200) {
		ip_index ^= 1; // try the other server next time
		error = result.fail ? result.error : "HTTP " + std::to_string(result.status_code);
		return false;
	}
	response = result.data;
	return true;
}

void network_apply_dns_settings() {
	dns::Config config;
	config.mode = (dns::Mode) var_dns_mode;
	config.custom_server = var_dns_custom_ip;
	dns::Resolver &resolver = dns::global_resolver();
	resolver.set_doh_transport(doh_transport);
	resolver.seed_random(svcGetSystemTick() ^ osGetTime());
	resolver.set_config(config);
}

bool NetworkSessionList::curl_add_request(const HttpRequest &request, NetworkResult *res) {
	if (!curl_multi) {
		curl_multi = curl_multi_init();
		curl_multi_setopt(curl_multi, CURLMOPT_PIPELINING, CURLPIPE_MULTIPLEX);
	}
	
	// every lookup goes through our resolver; curl keeps Host, SNI and cert checks on the real name
	struct curl_slist *resolve_list = NULL;
	std::string host, port;
	if (!split_url_host(request.url, host, port)) {
		res->fail = true;
		res->error = "invalid URL";
		res->error_kind = NetworkErrorKind::OTHER;
		return false;
	}
	std::string ip = request.resolve_override_ip;
	if (ip.empty() && var_dns_mode != (int) dns::Mode::SYSTEM) {
		dns::Result dns_result = dns::global_resolver().resolve(host);
		if (!dns_result.ok()) {
			res->fail = true;
			res->error = std::string(dns::error_string(dns_result.error)) + " (" + host + ")";
			res->error_kind = NetworkErrorKind::DNS;
			logger.error("net", "dns : " + res->error);
			return false;
		}
		ip = dns::ipv4_to_string(dns_result.addrs[0]);
	}
	if (ip.size()) resolve_list = curl_slist_append(NULL, (host + ":" + port + ":" + ip).c_str());
	
	CURL *curl;
	curl = curl_easy_init();
	curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
	curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
	curl_easy_setopt(curl, CURLOPT_CAINFO, DEF_CA_BUNDLE_PATH);
	curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
	curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
	curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 30L);
	if (resolve_list) curl_easy_setopt(curl, CURLOPT_RESOLVE, resolve_list);
	curl_easy_setopt(curl, CURLOPT_BUFFERSIZE, 102400L);
	curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, ""); // whatever this curl build supports
	curl_easy_setopt(curl, CURLOPT_HTTP_VERSION, (long) CURL_HTTP_VERSION_2TLS);
	curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_receive_data_callback_func);
	curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, curl_receive_headers_callback_func);
	curl_easy_setopt(curl, CURLOPT_SOCKOPTFUNCTION, curl_set_socket_options);
	curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &request.progress_func);
	curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, curl_progress_callback_func);
	curl_easy_setopt(curl, CURLOPT_NOPROGRESS, (long) 0);
	char *curl_errbuf = (char *) malloc(CURL_ERROR_SIZE);
	memset(curl_errbuf, 0, CURL_ERROR_SIZE);
	curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, curl_errbuf);
	curl_easy_setopt(curl, CURLOPT_PIPEWAIT, 1L);
	// curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeout);
	
	curl_easy_setopt(curl, CURLOPT_WRITEDATA, &res->data);
	curl_easy_setopt(curl, CURLOPT_HEADERDATA, res);
	curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, request.method.c_str());
	curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L); // redirects are followed in perform() so they use our resolver too
	if (request.method == "POST") {
		curl_easy_setopt(curl, CURLOPT_POSTFIELDS, request.body.c_str());
		curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long) request.body.size());
	}
	curl_easy_setopt(curl, CURLOPT_URL, request.url.c_str());
	
	struct curl_slist *request_headers_list = NULL;
	for (auto i : request.headers) request_headers_list = curl_slist_append(request_headers_list, (i.first + ": " + i.second).c_str());
	curl_easy_setopt(curl, CURLOPT_HTTPHEADER, request_headers_list);
	
	curl_multi_add_handle(curl_multi, curl);
	curl_requests.push_back({curl, res, curl_errbuf, request.url, request.on_finish, request_headers_list, resolve_list});
	return true;
}
CURLMcode NetworkSessionList::curl_perform_requests() {
	auto read_multi_info = [this] () {
		CURLMsg *msg;
		int msg_left;
		while ((msg = curl_multi_info_read(curl_multi, &msg_left))) {
			if (msg->msg == CURLMSG_DONE) {
				CURL *curl = msg->easy_handle;
				
				int request_index = -1;
				for (size_t i = 0; i < curl_requests.size(); i++) {
					if (curl_requests[i].curl == msg->easy_handle) {
						request_index = i;
						break;
					}
				}
				// Util_log_save("bench", "finished #" + std::to_string(request_index));
				
				if (request_index == -1) {
					logger.error("curl", "unexpected : while processing multi message corresponding request not found");
					continue;
				}
				RequestInternal &req = curl_requests[request_index];
				NetworkResult &res = *req.res;
				
				CURLcode each_result = msg->data.result;
				if (each_result == CURLE_OK) {
					long status_code;
					curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status_code);
					res.status_code = status_code;
					
					char *redirected_url;
					curl_easy_getinfo(curl, CURLINFO_EFFECTIVE_URL, &redirected_url);
					res.redirected_url = redirected_url;
				} else {
					logger.error("curl", std::string("deep fail : ") + curl_easy_strerror(each_result) + " / " + req.errbuf);
					res.fail = true;
					res.error = req.errbuf[0] ? req.errbuf : curl_easy_strerror(each_result);
					res.error_kind = classify_curl_error(each_result);
				}
				if (req.on_finish) req.on_finish(res, request_index);
			}
		}
	};
	
	int running_request_num;
	do {
		CURLMcode res = curl_multi_perform(curl_multi, &running_request_num);
		if (res) {
			std::string err = curl_multi_strerror(res);
			logger.error("curl", "curl multi deep fail : " + err);
			for (auto &i : curl_requests) {
				i.res->fail = true;
				i.res->error = err;
			}
			return res;
		}
		if (running_request_num) curl_multi_poll(curl_multi, NULL, 0, 10000, NULL);
		if (exiting) {
			for (auto &i : curl_requests) {
				i.res->fail = true;
				i.res->error = "The app is exiting";
			}
			return CURLM_OK;
		}
		read_multi_info();
	} while (running_request_num > 0);
	
	return CURLM_OK;
}
void NetworkSessionList::curl_clear_requests() {
	for (auto &i : curl_requests) {
		// curl can still write the error buffer while the handle is removed
		curl_multi_remove_handle(curl_multi, i.curl);
		curl_easy_cleanup(i.curl);
		free(i.errbuf);
		curl_slist_free_all(i.headers);
		curl_slist_free_all(i.resolve);
	}
	curl_requests.clear();
}

static bool is_redirect(const NetworkResult &result) {
	return !result.fail && (result.status_code == 301 || result.status_code == 302 || result.status_code == 303 ||
		result.status_code == 307 || result.status_code == 308) && result.get_header_const("location").size();
}

std::vector<NetworkResult> NetworkSessionList::perform(const std::vector<HttpRequest> &requests_) {
	static constexpr int MAX_REDIRECTS = 8;
	std::vector<NetworkResult> results(requests_.size());
	
	if (!this->inited) {
		for (auto &result : results) {
			result.fail = true;
			result.error = "invalid session list";
		}
		return results;
	}
	
	std::vector<HttpRequest> requests = requests_;
	std::vector<size_t> pending(requests.size());
	for (size_t i = 0; i < pending.size(); i++) pending[i] = i;
	for (int hop = 0; hop <= MAX_REDIRECTS && pending.size(); hop++) {
		std::vector<NetworkResult> cur(pending.size());
		std::vector<HttpRequest> hop_requests;
		for (size_t i = 0; i < pending.size(); i++) {
			size_t idx = pending[i];
			HttpRequest hop_request = requests[idx];
			auto user_on_finish = requests[idx].on_finish;
			bool last_hop = hop == MAX_REDIRECTS;
			hop_request.on_finish = [user_on_finish, idx, last_hop, &requests] (NetworkResult &res, int) {
				bool will_follow = !last_hop && requests[idx].follow_redirect && requests[idx].method != "POST" && is_redirect(res);
				if (user_on_finish && !will_follow) user_on_finish(res, idx);
			};
			hop_requests.push_back(hop_request);
		}
		for (size_t i = 0; i < pending.size(); i++) {
			if (!this->curl_add_request(hop_requests[i], &cur[i]) && hop_requests[i].on_finish) hop_requests[i].on_finish(cur[i], i);
		}
		this->curl_perform_requests();
		this->curl_clear_requests();
		
		std::vector<size_t> next;
		for (size_t i = 0; i < pending.size(); i++) {
			size_t idx = pending[i];
			HttpRequest &req = requests[idx];
			if (req.follow_redirect && req.method != "POST" && is_redirect(cur[i]) && hop < MAX_REDIRECTS) {
				std::string target = resolve_redirect(req.url, cur[i].get_header("location"));
				if (target.size()) {
					req.url = target;
					req.resolve_override_ip.clear();
					next.push_back(idx);
					continue;
				}
				if (req.on_finish) req.on_finish(cur[i], idx);
			}
			results[idx] = std::move(cur[i]);
			results[idx].redirected_url = req.url;
		}
		pending = next;
	}
	return results;
}
NetworkResult NetworkSessionList::perform(const HttpRequest &request) {
	return perform(std::vector<HttpRequest>{request})[0];
}

std::string NetworkResult::get_header(std::string key) {
	return get_header_const(key);
}
std::string NetworkResult::get_header_const(std::string key) const {
	for (auto &c : key) c = tolower(c);
	auto it = response_headers.find(key);
	return it != response_headers.end() ? it->second : "";
}


static bool exclusive_state_entered = false;
void lock_network_state() {
	int res = 0;
	if (!exclusive_state_entered) {
		res = ndmuInit();
		if (res != 0) logger.error("init",  "ndmuInit(): " + std::to_string(res));
		res = NDMU_EnterExclusiveState(NDM_EXCLUSIVE_STATE_INFRASTRUCTURE);
		if (R_SUCCEEDED(res)) res = NDMU_LockState(); // prevents ndm from switching to StreetPass when the lid is closed
		exclusive_state_entered = R_SUCCEEDED(res);
	}
}
void unlock_network_state() {
	int res = 0;
	if (exclusive_state_entered) {
		res = NDMU_UnlockState();
		if (R_SUCCEEDED(res)) res = NDMU_LeaveExclusiveState();
		ndmuExit();
		exclusive_state_entered = R_FAILED(res);
	}
}


