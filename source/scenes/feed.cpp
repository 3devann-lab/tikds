#include "headers.hpp"
#include <math.h>
#include <map>

#include "scenes/feed.hpp"
#include "ui/theme.hpp"
#include "network_decoder/network_io.hpp"
#include "network_decoder/stream_decoder.hpp"
#include "network_decoder/thumbnail_loader.hpp"
#include "providers/tiktok/tiktok_provider.hpp"
#include "providers/tiktok/session.hpp"
#include "util/misc_tasks.hpp"

namespace Feed {
	enum class PlayState { IDLE, LOADING, PLAYING, FAILED };

	constexpr int HEADER_HEIGHT = 26;
	constexpr int GEAR_CX = 302;
	constexpr int GEAR_CY = 13;
	constexpr int SWIPE_MIN = 36;
	constexpr int TAP_MAX = 10;
	constexpr double SEEK_STEP = 5;
	constexpr int TEX_SIZE = 1024; // largest texture the GPU takes
	constexpr int TEX_PART1_HEIGHT = 512;
	constexpr int MAX_VIDEO_WIDTH = 1024; // Y2R and texture limit
	constexpr int HW_MAX_PIXELS = 720 * 1280;
	constexpr int HW_FALLBACK_PACKETS = 90;
	constexpr u64 AUTO_FETCH_INTERVAL_MS = 8000;

	bool already_init = false;
	volatile bool threads_run = false;
	volatile bool should_suspend_decoding = false;

	TikTokProvider *provider = NULL;
	Mutex lock; // items, preload, messages
	std::vector<feed::FeedItem> items;
	volatile int cur_index = 0; // == items.size() means the end card

	volatile bool fetch_requested = false;
	volatile bool fetching = false;
	std::string fetch_message;
	u64 last_fetch_end = 0;

	StreamDecoder decoder;
	NetworkStreamDownloader downloader;
	Mutex decoder_lock;
	Thread decode_thread_handle, convert_thread_handle, downloader_thread_handle, worker_thread_handle;
	volatile bool change_request = false;
	volatile int requested_index = -1;
	volatile int playing_index = -1;
	volatile PlayState play_state = PlayState::IDLE;
	std::string play_message;
	volatile bool paused = false;
	volatile bool seek_request = false;
	volatile double seek_pos = 0;
	volatile double cur_pos = 0;
	volatile double duration = 0;
	volatile bool skip_request = false;
	volatile int hw_packets_since_frame = 0;
	bool hw_failed = false;
	int sample_rate = 0;
	int vid_width = 0, vid_height = 0, vid_width_org = 0, vid_height_org = 0;

	struct Preload {
		std::string id;
		NetworkStream *stream = NULL;
	};
	Preload preload;

	Image_data vid_image[2][2]; // [buffer][part], part 1 holds rows past 1024
	bool part1_allocated[2] = {false, false};
	int tex_rows[2][2] = {{0, 0}, {0, 0}};
	int tex_width[2] = {0, 0};
	volatile int texture_head = 0;
	volatile bool frame_ready = false;
	u64 last_upload_ms = 0;

	std::map<std::string, int> cover_handles;

	bool touching = false;
	int touch_start_x = 0, touch_start_y = 0, touch_last_x = 0, touch_last_y = 0;
	bool show_old3ds_notice = false;
	std::string toast;
	int toast_frames = 0;
	int frame_counter = 0;
}
using namespace Feed;

static u64 now_ms() { return osGetTime(); }

static int item_count() {
	lock.lock();
	int res = items.size();
	lock.unlock();
	return res;
}

// captions can contain line breaks, the text helpers expect one line
static std::string one_line(std::string text) {
	for (auto &c : text) if (c == '\n' || c == '\r' || c == '\t') c = ' ';
	return text;
}

static std::string format_count(u64 n) {
	char buf[32];
	if (n < 1000) return std::to_string(n);
	const char *suffix = "K";
	double v = n / 1000.0;
	if (n >= 1000000000ULL) suffix = "B", v = n / 1e9;
	else if (n >= 1000000ULL) suffix = "M", v = n / 1e6;
	if (v >= 100) snprintf(buf, sizeof(buf), "%.0f%s", v, suffix);
	else snprintf(buf, sizeof(buf), "%.1f%s", v, suffix);
	std::string res = buf;
	size_t dot = res.find(".0");
	if (dot != std::string::npos && dot + 2 == res.size() - strlen(suffix)) res.erase(dot, 2);
	return res;
}

static std::string format_time(double sec) {
	if (sec < 0) sec = 0;
	int s = (int) sec;
	char buf[16];
	snprintf(buf, sizeof(buf), "%d:%02d", s / 60, s % 60);
	return buf;
}

static feed::DeviceCaps device_caps() {
	feed::DeviceCaps caps;
	caps.is_new3ds = var_is_new3ds;
	caps.max_width = var_is_new3ds ? 720 : 576;
	caps.max_height = var_is_new3ds ? 1280 : 1024;
	return caps;
}

static void set_play_message(const std::string &msg) {
	lock.lock();
	play_message = msg;
	lock.unlock();
	var_need_reflesh = true;
}

static void show_toast(const std::string &msg) {
	toast = msg;
	toast_frames = 150;
	var_need_reflesh = true;
}

// lock must be held
static void release_preload() {
	if (preload.stream) preload.stream->quit_request = true;
	preload = Preload();
}

static void request_fetch() {
	if (!fetching && !fetch_requested) fetch_requested = true;
}

static void request_play(int index) {
	requested_index = index;
	paused = false;
	frame_ready = false;
	play_state = index >= 0 ? PlayState::LOADING : PlayState::IDLE;
	set_play_message("");
	decoder.interrupt = true;
	change_request = true;
}

static void go_to(int index) {
	int size = item_count();
	index = std::max(0, std::min(index, size));
	if (index == cur_index) return;
	cur_index = index;
	if (index < size) request_play(index);
	else {
		request_play(-1);
		request_fetch();
	}
	var_need_reflesh = true;
}

static void update_cover_requests() {
	std::map<std::string, int> wanted;
	lock.lock();
	for (int i = cur_index - 1; i <= cur_index + 2; i++) {
		if (i < 0 || i >= (int) items.size() || items[i].cover_url.empty()) continue;
		wanted[items[i].id] = i == cur_index ? PRIORITY_FOREGROUND : 10;
		if (!cover_handles.count(items[i].id)) cover_handles[items[i].id] = thumbnail_request(items[i].cover_url, SceneType::FEED, 0);
	}
	lock.unlock();
	for (auto it = cover_handles.begin(); it != cover_handles.end(); ) {
		if (!wanted.count(it->first)) {
			thumbnail_cancel_request(it->second);
			it = cover_handles.erase(it);
		} else {
			thumbnail_set_priority(it->second, wanted[it->first]);
			it++;
		}
	}
}

/* ---------------- worker: fetches pages ---------------- */

static void worker_thread(void *) {
	while (threads_run) {
		if (!fetch_requested) {
			usleep(50000);
			continue;
		}
		fetching = true;
		fetch_requested = false;
		var_need_reflesh = true;
		auto res = provider->fetch_next_page();
		lock.lock();
		if (res.ok()) {
			items.insert(items.end(), res.value.begin(), res.value.end());
			fetch_message.clear();
		} else fetch_message = res.message;
		lock.unlock();
		last_fetch_end = now_ms();
		fetching = false;
		var_need_reflesh = true;
	}
	threadExit(0);
}

/* ---------------- decode thread ---------------- */

static void schedule_preload(int index) {
	lock.lock();
	if (index + 1 >= (int) items.size()) {
		lock.unlock();
		return;
	}
	feed::FeedItem next = items[index + 1];
	lock.unlock();
	auto url = provider->resolve_playable_url(next, device_caps());
	lock.lock();
	if (url.ok() && preload.id != next.id) {
		release_preload();
		NetworkStream *stream = new NetworkStream(url.value, 0, NULL, provider->media_headers(url.value));
		stream->max_blocks_ahead = var_is_new3ds ? 2 : 1;
		preload.id = next.id;
		preload.stream = stream;
		downloader.add_stream(stream);
	}
	lock.unlock();
}

static std::string stream_failure_message(int http_status, bool stream_error, const Result_with_string &result) {
	if (http_status == 403 || http_status == 410) return "Video link expired or blocked (HTTP " + std::to_string(http_status) + "). A: retry";
	if (http_status == 429) return "Too many requests, wait a bit. A: retry";
	if (http_status) return "Video server returned HTTP " + std::to_string(http_status) + ". A: retry";
	if (stream_error) return "Couldn't download the video. Check Wi-Fi. A: retry";
	return "Couldn't play this video (" + result.error_description + ")";
}

static void decode_thread(void *) {
	logger.info(DEF_FEED_DECODE_THREAD_STR, "Thread started.");
	Result_with_string result;
	int ch = 0;
	int audio_size = 0;
	int w = 0, h = 0;
	bool key = false;

	while (threads_run) {
		while (threads_run && should_suspend_decoding) usleep(DEF_INACTIVE_THREAD_SLEEP_TIME);
		if (!change_request) {
			usleep(10000);
			continue;
		}
		change_request = false;
		int index = requested_index;
		feed::FeedItem item;
		lock.lock();
		bool valid = index >= 0 && index < (int) items.size();
		if (valid) item = items[index];
		lock.unlock();
		playing_index = -1;
		if (!valid) {
			play_state = PlayState::IDLE;
			continue;
		}
		play_state = PlayState::LOADING;
		frame_ready = false;
		cur_pos = 0;
		duration = item.duration_sec;
		seek_request = false;
		var_need_reflesh = true;

		auto url = provider->resolve_playable_url(item, device_caps());
		const feed::VideoVariant *variant = NULL;
		if (url.ok()) for (auto &v : item.variants) if (v.url == url.value) variant = &v;
		if (url.ok() && variant && variant->width > MAX_VIDEO_WIDTH) url = feed::Result<std::string>::failure(feed::Error::UNSUPPORTED_CODEC, "Video is too large for the 3DS, skipping");
		if (!url.ok()) {
			set_play_message(url.message);
			play_state = PlayState::FAILED;
			if (url.error == feed::Error::UNSUPPORTED_CODEC) skip_request = true;
			continue;
		}

		NetworkStream *stream = NULL;
		lock.lock();
		if (preload.stream && preload.id == item.id) {
			stream = preload.stream;
			preload = Preload();
		}
		lock.unlock();
		if (stream) stream->max_blocks_ahead = 0;
		else {
			stream = new NetworkStream(url.value, 0, NULL, provider->media_headers(url.value));
			downloader.add_stream(stream);
		}
		bool hw = var_is_new3ds && var_hw_decoder_enabled && !hw_failed && variant && variant->width * variant->height <= HW_MAX_PIXELS;
		decoder.set_low_power(!var_is_new3ds);
		logger.info(DEF_FEED_DECODE_THREAD_STR, "open " + redact_url(url.value) + (hw ? " (hw)" : " (sw)"));
		result = decoder.init(stream, hw);
		if (result.code != 0) {
			if (change_request) continue; // the user moved on while it loaded
			set_play_message(stream_failure_message(decoder.last_http_status, decoder.last_stream_error, result));
			play_state = PlayState::FAILED;
			continue;
		}

		auto audio_info = decoder.get_audio_info();
		sample_rate = audio_info.sample_rate;
		ch = audio_info.ch;
		auto video_info = decoder.get_video_info();
		vid_width = vid_width_org = video_info.width;
		vid_height = vid_height_org = video_info.height;
		if (vid_width % 16) vid_width += 16 - vid_width % 16;
		if (vid_height % 16) vid_height += 16 - vid_height % 16;
		if (decoder.get_duration() > 0) duration = decoder.get_duration();
		if (vid_width > MAX_VIDEO_WIDTH) {
			decoder_lock.lock();
			decoder.deinit();
			decoder_lock.unlock();
			set_play_message("Video is too large for the 3DS, skipping");
			play_state = PlayState::FAILED;
			skip_request = true;
			continue;
		}
		Util_speaker_init(0, ch, sample_rate);
		hw_packets_since_frame = 0;
		playing_index = index;
		play_state = PlayState::PLAYING;
		var_need_reflesh = true;
		schedule_preload(index);

		bool fallback_to_sw = false;
		while (threads_run && !change_request) {
			if (should_suspend_decoding) {
				usleep(10000);
				continue;
			}
			if (seek_request) {
				Util_speaker_clear_buffer(0);
				decoder_lock.lock();
				while (seek_request && !change_request) {
					double pos = seek_pos;
					seek_request = false;
					decoder.interrupt = false;
					result = decoder.seek((s64) (pos * 1000 * 1000));
					if (decoder.interrupt) continue;
					cur_pos = pos;
					break;
				}
				decoder_lock.unlock();
				if (result.code != 0 && !change_request) {
					logger.error(DEF_FEED_DECODE_THREAD_STR, "seek failed : " + result.error_description);
					set_play_message("Seeking failed. A: retry");
					break;
				}
				var_need_reflesh = true;
				continue;
			}
			if (paused) {
				usleep(10000);
				continue;
			}
			auto type = decoder.next_decode_type();
			if (type == StreamDecoder::PacketType::EoF && decoder.stream_failed()) {
				set_play_message(stream_failure_message(decoder.get_stream_http_status(), true, result));
				break;
			}
			if (type == StreamDecoder::PacketType::EoF) {
				// loop: let the queued audio finish, then start over
				while (Util_speaker_is_playing(0) && !paused && !change_request && !seek_request && threads_run) usleep(10000);
				if (!change_request && !seek_request && !paused) {
					seek_pos = 0;
					seek_request = true;
				}
				continue;
			}
			if (type == StreamDecoder::PacketType::AUDIO) {
				double pos;
				u8 *audio = NULL;
				result = decoder.decode_audio(&audio_size, &audio, &pos);
				if (result.code == 0) {
					while (threads_run) {
						result = Util_speaker_add_buffer(0, ch, audio, audio_size, pos);
						if (result.code == 0 || change_request || seek_request) break;
						usleep(10000);
					}
					free(audio);
				} else if (result.code != DEF_ERR_NEED_MORE_INPUT) logger.error(DEF_FEED_DECODE_THREAD_STR, "audio : " + result.error_description, result.code);
			} else if (type == StreamDecoder::PacketType::VIDEO) {
				result = decoder.decode_video(&w, &h, &key);
				while (result.code == DEF_ERR_NEED_MORE_OUTPUT && threads_run && !change_request && !seek_request) {
					usleep(5000);
					result = decoder.decode_video(&w, &h, &key);
				}
				if (decoder.hw_decoder_enabled && ++hw_packets_since_frame > HW_FALLBACK_PACKETS) {
					logger.warning(DEF_FEED_DECODE_THREAD_STR, "hardware decoder produced no frames, using software");
					fallback_to_sw = true;
					break;
				}
				if (!decoder.hw_decoder_enabled && result.code != 0 && result.code != DEF_ERR_NEED_MORE_INPUT && result.code != DEF_ERR_NEED_MORE_OUTPUT)
					logger.error(DEF_FEED_DECODE_THREAD_STR, "video : " + result.error_description, result.code);
			}
		}

		// leave PLAYING first so the convert thread lets go of the decoder
		if (!change_request) play_state = fallback_to_sw ? PlayState::LOADING : PlayState::FAILED;
		Util_speaker_clear_buffer(0);
		Util_speaker_exit(0);
		decoder_lock.lock();
		decoder.deinit();
		decoder_lock.unlock();
		playing_index = -1;
		if (fallback_to_sw) {
			hw_failed = true;
			if (!change_request) {
				requested_index = index;
				change_request = true;
			}
		}
		var_need_reflesh = true;
	}
	logger.info(DEF_FEED_DECODE_THREAD_STR, "Thread exit.");
	threadExit(0);
}

/* ---------------- convert thread: YUV -> texture ---------------- */

static void upload_frame(u8 *video) {
	int head = texture_head;
	int rows0 = std::min(vid_height_org, TEX_SIZE);
	int rows1 = std::min(vid_height_org - rows0, TEX_PART1_HEIGHT);
	Result_with_string result = Draw_set_texture_data(&vid_image[head][0], video, vid_width, vid_height_org, TEX_SIZE, TEX_SIZE, GPU_RGB565);
	if (result.code != 0) logger.error(DEF_FEED_CONVERT_THREAD_STR, "texture upload failed", result.code);
	if (rows1 > 0 && !part1_allocated[head]) {
		if (Draw_c2d_image_init(&vid_image[head][1], TEX_SIZE, TEX_PART1_HEIGHT, GPU_RGB565).code == 0) {
			part1_allocated[head] = true;
			Draw_c2d_image_set_filter(&vid_image[head][1], var_video_linear_filter);
		} else rows1 = 0;
	}
	if (rows1 > 0) Draw_set_texture_data(&vid_image[head][1], video, vid_width, vid_height_org, 0, TEX_SIZE, TEX_SIZE, TEX_PART1_HEIGHT, GPU_RGB565);
	tex_rows[head][0] = rows0;
	tex_rows[head][1] = rows1;
	tex_width[head] = vid_width_org;
	texture_head = !head;
	frame_ready = true;
	last_upload_ms = now_ms();
	var_need_reflesh = true;
}

static void convert_thread(void *) {
	logger.info(DEF_FEED_CONVERT_THREAD_STR, "Thread started.");
	u8 *yuv_video = NULL;
	u8 *video = NULL;
	Result_with_string result;
	y2rInit();

	while (threads_run) {
		if (play_state != PlayState::PLAYING || seek_request || change_request) {
			usleep(10000);
			continue;
		}
		int lag = 0, on_time = 0;
		bool skipping = false;
		decoder_lock.lock();
		while (threads_run && play_state == PlayState::PLAYING && !seek_request && !change_request) {
			double pts;
			result = decoder.get_decoded_video_frame(vid_width, vid_height, decoder.hw_decoder_enabled ? &video : &yuv_video, &pts);
			if (result.code == DEF_ERR_NEED_MORE_INPUT) {
				decoder_lock.unlock();
				usleep(paused ? 10000 : 3000);
				decoder_lock.lock();
				continue;
			}
			if (result.code != 0) {
				logger.error(DEF_FEED_CONVERT_THREAD_STR, "no decoded frame : " + result.error_description, result.code);
				break;
			}
			hw_packets_since_frame = 0;
			bool need_free = false;
			if (!decoder.hw_decoder_enabled) {
				result = Util_converter_y2r_yuv420p_to_bgr565(yuv_video, &video, vid_width, vid_height, false);
				need_free = result.code == 0;
			}
			if (result.code == 0) {
				double sound_pos = Util_speaker_get_current_timestamp(0, sample_rate);
				bool late = sound_pos >= 0 && pts < sound_pos - 0.12;
				if (late) {
					on_time = 0;
					if (++lag >= 4 && !skipping) {
						decoder.set_frame_skip(true);
						skipping = true;
					}
				} else {
					lag = 0;
					if (skipping && ++on_time > 90) {
						decoder.set_frame_skip(false);
						skipping = false;
					}
					while (sound_pos >= 0 && pts - sound_pos > 0.003 && play_state == PlayState::PLAYING && !seek_request && !change_request && threads_run) {
						usleep(std::min(0.1, pts - sound_pos - 0.0015) * 1000000);
						sound_pos = Util_speaker_get_current_timestamp(0, sample_rate);
					}
				}
				cur_pos = pts;
				// late frames are dropped, but keep the picture moving at least a few times a second
				if (!late || now_ms() - last_upload_ms > 250) upload_frame(video);
			} else logger.error(DEF_FEED_CONVERT_THREAD_STR, "color conversion failed", result.code);
			if (need_free) free(video);
			video = NULL;
			yuv_video = NULL;
		}
		decoder_lock.unlock();
	}
	y2rExit();
	logger.info(DEF_FEED_CONVERT_THREAD_STR, "Thread exit.");
	threadExit(0);
}

/* ---------------- drawing ---------------- */

static void draw_rect(float x, float y, float w, float h, u32 color) {
	C2D_DrawRectSolid(x, y, 0.0f, w, h, color); // same depth as text, so drawing order decides
}

static void draw_spinner(float cx, float cy, float radius, u32 color) {
	for (int i = 0; i < 8; i++) {
		double angle = i * M_PI / 4;
		int phase = (i + frame_counter / 4) % 8;
		u8 alpha = 40 + phase * 26;
		C2D_DrawCircleSolid(cx + radius * cos(angle), cy + radius * sin(angle), 0.0f, radius * 0.22f, theme::with_alpha(color, alpha));
	}
}

static void draw_gear(float cx, float cy, u32 color, u32 hole) {
	for (int i = 0; i < 8; i++) {
		double angle = i * M_PI / 4;
		C2D_DrawCircleSolid(cx + 7 * cos(angle), cy + 7 * sin(angle), 0.0f, 2.2f, color);
	}
	C2D_DrawCircleSolid(cx, cy, 0.0f, 6.5f, color);
	C2D_DrawCircleSolid(cx, cy, 0.0f, 2.6f, hole);
}

// draws the video into a portrait box, rotated when requested
static void draw_video_texture() {
	int head = !texture_head;
	int w = tex_width[head];
	int rows0 = tex_rows[head][0], rows1 = tex_rows[head][1];
	int h = rows0 + rows1;
	if (w <= 0 || h <= 0) return;
	if (var_rotated_mode == 0) {
		double zoom = std::min(400.0 / w, 240.0 / h);
		double x = (400 - w * zoom) / 2, y = (240 - h * zoom) / 2;
		Draw_texture(vid_image[head][0].c2d, x, y, w * zoom, rows0 * zoom);
		if (rows1 > 0) Draw_texture(vid_image[head][1].c2d, x, y + rows0 * zoom, w * zoom, rows1 * zoom);
		return;
	}
	// portrait canvas 240x400 turned onto the 400x240 screen
	double zoom = std::min(240.0 / w, 400.0 / h);
	double top = (400 - h * zoom) / 2;
	float angle = var_rotated_mode == 1 ? -M_PI / 2 : M_PI / 2;
	int part_rows[2] = {rows0, rows1};
	int part_start[2] = {0, rows0};
	for (int part = 0; part < 2; part++) {
		if (part_rows[part] <= 0) continue;
		double vx = 120, vy = top + (part_start[part] + part_rows[part] / 2.0) * zoom;
		double sx = var_rotated_mode == 1 ? vy : 400 - vy;
		double sy = var_rotated_mode == 1 ? 240 - vx : vx;
		C2D_DrawImageAtRotated(vid_image[head][part].c2d, sx, sy, 0.0f, angle, NULL, zoom, zoom);
	}
}

static bool current_item(feed::FeedItem &out) {
	lock.lock();
	bool ok = cur_index >= 0 && cur_index < (int) items.size();
	if (ok) out = items[cur_index];
	lock.unlock();
	return ok;
}

static void draw_captions_overlay(const feed::FeedItem &item, double video_left) {
	const theme::Palette &p = theme::current();
	float gutter = video_left - 8;
	if (gutter < 60) return;
	float y = 18;
	Draw("@" + item.author, 6, y, 0.45, 0.45, p.accent);
	y += 16;
	for (auto &line : truncate_str(one_line(item.description), gutter, 9, 0.4, 0.4)) {
		Draw(line, 6, y, 0.4, 0.4, 0xFFFFFFFF);
		y += 13;
	}
	float rx = 400 - video_left + 8;
	const char *labels[3] = {"Likes", "Comments", "Shares"};
	u64 values[3] = {item.likes, item.comments, item.shares};
	for (int i = 0; i < 3; i++) {
		Draw(format_count(values[i]), rx, 60 + i * 40, 0.55, 0.55, p.accent2);
		Draw(labels[i], rx, 78 + i * 40, 0.38, 0.38, 0xFFC0C0C8);
	}
}

static void draw_top_screen() {
	const theme::Palette &p = theme::current();
	feed::FeedItem item;
	bool has_item = current_item(item);
	bool show_video = play_state == PlayState::PLAYING && frame_ready && playing_index == cur_index;
	Draw_screen_ready(0, show_video ? 0xFF000000 : p.background);

	double video_left = 400;
	if (show_video) {
		draw_video_texture();
		int head = !texture_head;
		if (tex_width[head] > 0) {
			int h = tex_rows[head][0] + tex_rows[head][1];
			video_left = (400 - tex_width[head] * std::min(400.0 / tex_width[head], 240.0 / h)) / 2;
		}
	} else if (has_item && var_rotated_mode == 0 && cover_handles.count(item.id)) {
		int cw, ch;
		int handle = cover_handles[item.id];
		if (thumbnail_get_size(handle, &cw, &ch) && cw > 0 && ch > 0) {
			double zoom = std::min(400.0 / cw, 240.0 / ch);
			video_left = (400 - cw * zoom) / 2;
			thumbnail_draw(handle, video_left, (240 - ch * zoom) / 2, cw * zoom, ch * zoom);
		}
	}
	if (has_item && var_captions_overlay && var_rotated_mode == 0 && video_left < 400) draw_captions_overlay(item, video_left);

	if (play_state == PlayState::LOADING || (!has_item && fetching)) draw_spinner(200, 120, 18, p.accent);
	if (paused && show_video) {
		C2D_DrawTriangle(188, 104, 0xD0FFFFFF, 188, 136, 0xD0FFFFFF, 216, 120, 0xD0FFFFFF, 0.0f);
	}
	if (!show_video || paused) Draw_top_ui();
	logger.draw();
	if (var_debug_mode) Draw_debug_info();
}

static void draw_wrapped(const std::string &text, float x, float y, float width, int max_lines, float size, u32 color) {
	for (auto &line : truncate_str(one_line(text), width, max_lines, size, size)) {
		Draw(line, x, y, size, size, color);
		y += size * 26;
	}
}

static void draw_bottom_screen() {
	const theme::Palette &p = theme::current();
	Draw_screen_ready(1, p.background);

	draw_rect(0, 0, 320, HEADER_HEIGHT, p.surface);
	Draw("ShortTube3DS", 8, 5, 0.5, 0.5, p.accent);
	lock.lock();
	int size = items.size();
	std::string fetch_msg = fetch_message;
	std::string play_msg = play_message;
	lock.unlock();
	if (size) Draw_right(std::to_string(std::min(cur_index + 1, size)) + " / " + std::to_string(size), 286, 7, 0.42, 0.42, p.text_secondary);
	draw_gear(GEAR_CX, GEAR_CY, p.text, p.surface);

	feed::FeedItem item;
	if (current_item(item)) {
		float y = HEADER_HEIGHT + 6;
		Draw("@" + item.author, 8, y, 0.55, 0.55, p.text);
		if (item.author_nickname.size() && item.author_nickname != item.author)
			Draw(item.author_nickname, 8 + Draw_get_width("@" + item.author, 0.55) + 8, y + 3, 0.42, 0.42, p.text_secondary);
		y += 20;
		draw_wrapped(item.description.size() ? item.description : "(no caption)", 8, y, 304, 3, 0.45, p.text);
		y += 40;
		if (item.music_title.size()) draw_wrapped("Sound: " + item.music_title, 8, y, 304, 1, 0.4, p.text_secondary);

		draw_rect(4, 132, 312, 38, p.surface);
		const char *labels[3] = {"Likes", "Comments", "Shares"};
		u64 values[3] = {item.likes, item.comments, item.shares};
		for (int i = 0; i < 3; i++) {
			float cx = 4 + 52 + i * 104;
			Draw_x_centered(format_count(values[i]), cx - 50, cx + 50, 134, 0.55, 0.55, p.accent2);
			Draw_x_centered(labels[i], cx - 50, cx + 50, 153, 0.38, 0.38, p.text_secondary);
		}

		double dur = duration > 0 ? duration : item.duration_sec;
		double ratio = dur > 0 ? std::min(1.0, std::max(0.0, cur_pos / dur)) : 0;
		draw_rect(8, 178, 304, 4, p.surface_raised);
		draw_rect(8, 178, 304 * ratio, 4, p.accent);
		Draw_right(format_time(cur_pos) + " / " + format_time(dur), 312, 184, 0.38, 0.38, p.text_secondary);

		std::string status;
		u32 status_color = p.text_secondary;
		if (play_state == PlayState::LOADING) status = decoder.get_network_waiting_status() ? "Buffering..." : "Loading video...";
		else if (play_state == PlayState::FAILED) status = play_msg.size() ? play_msg : "Playback stopped. A: retry", status_color = p.error;
		else if (paused) status = "Paused";
		if (status.size()) {
			if (play_state == PlayState::LOADING) draw_spinner(16, 202, 6, p.accent);
			draw_wrapped(status, play_state == PlayState::LOADING ? 28 : 8, 196, play_state == PlayState::LOADING ? 284 : 304, 1, 0.42, status_color);
		}
	} else {
		// end of the list, or nothing loaded yet
		if (fetching) {
			draw_spinner(160, 110, 14, p.accent);
			Draw_x_centered(size ? "Loading more videos..." : "Loading the feed...", 0, 320, 136, 0.5, 0.5, p.text);
		} else if (fetch_msg.size()) {
			Draw_x_centered("Feed problem", 0, 320, 70, 0.55, 0.55, p.error);
			auto lines = truncate_str(fetch_msg, 290, 5, 0.45, 0.45);
			for (size_t i = 0; i < lines.size(); i++) Draw_x_centered(lines[i], 0, 320, 96 + i * 14, 0.45, 0.45, p.text);
			Draw_x_centered("A: try again", 0, 320, 180, 0.45, 0.45, p.text_secondary);
		} else {
			Draw_x_centered("You're all caught up", 0, 320, 96, 0.55, 0.55, p.text);
			Draw_x_centered("A: look for more", 0, 320, 120, 0.45, 0.45, p.text_secondary);
		}
	}

	draw_rect(0, 216, 320, 24, p.surface);
	Draw_x_centered(var_rotated_mode ? "Swipe/D-pad: next  A: pause  L/R: seek  START: menu" : "Swipe/Up/Down: next  A: pause  L/R: seek  START: menu",
		0, 320, 221, 0.37, 0.37, p.text_secondary);

	if (toast_frames > 0) {
		float tw = Draw_get_width(toast, 0.45) + 16;
		draw_rect((320 - tw) / 2, 92, tw, 22, theme::with_alpha(p.surface_raised, 0xF0));
		Draw_x_centered(toast, 0, 320, 96, 0.45, 0.45, p.text);
	}
	if (show_old3ds_notice) {
		draw_rect(0, 0, 320, 240, 0xA0000000);
		draw_rect(20, 40, 280, 160, p.surface);
		draw_rect(20, 40, 280, 4, p.accent);
		Draw_x_centered("Old 3DS detected", 20, 300, 54, 0.55, 0.55, p.text);
		draw_wrapped("Old 3DS is supported, but these videos are large for it, so playback will be choppy. "
			"A New 3DS plays them much more smoothly.", 32, 80, 256, 5, 0.43, p.text);
		Draw_x_centered("A: OK", 20, 300, 176, 0.45, 0.45, p.accent2);
	}
}

void feed_draw_top_screen() {
	if (already_init) draw_top_screen();
	else Draw_screen_ready(0, theme::current().background);
}

/* ---------------- input ---------------- */

// maps a step "towards the top of the video" to next/previous depending on rotation
static int axis_step(int dx, int dy) {
	if (var_rotated_mode == 1) return dx < 0 ? 1 : -1;
	if (var_rotated_mode == 2) return dx > 0 ? 1 : -1;
	return dy < 0 ? 1 : -1;
}

static void toggle_pause() {
	if (play_state != PlayState::PLAYING) return;
	if (paused) {
		Util_speaker_resume(0);
		paused = false;
	} else {
		Util_speaker_pause(0);
		paused = true;
	}
	var_need_reflesh = true;
}

static void retry_current() {
	if (cur_index < item_count()) request_play(cur_index);
	else request_fetch();
}

static void seek_by(double delta) {
	if (play_state != PlayState::PLAYING || duration <= 0) return;
	double pos = std::max(0.0, std::min((double) duration - 0.5, cur_pos + delta));
	seek_pos = pos;
	seek_request = true;
	show_toast(std::string(delta > 0 ? "+" : "") + std::to_string((int) delta) + " s");
}

static void handle_input(Hid_info &key) {
	if (show_old3ds_notice) {
		if (key.p_a || key.p_b || key.p_touch) {
			show_old3ds_notice = false;
			var_old3ds_notice_shown = true;
			misc_tasks_request(TASK_SAVE_SETTINGS);
			var_need_reflesh = true;
		}
		return;
	}

	if (key.p_touch) {
		touching = true;
		touch_start_x = touch_last_x = key.touch_x;
		touch_start_y = touch_last_y = key.touch_y;
	} else if (key.h_touch && touching) {
		touch_last_x = key.touch_x;
		touch_last_y = key.touch_y;
	} else if (!key.h_touch && touching) {
		touching = false;
		int dx = touch_last_x - touch_start_x, dy = touch_last_y - touch_start_y;
		bool horizontal_axis = var_rotated_mode != 0;
		int main = horizontal_axis ? dx : dy, cross = horizontal_axis ? dy : dx;
		if (abs(main) >= SWIPE_MIN && abs(main) > abs(cross)) go_to(cur_index + axis_step(dx, dy));
		else if (abs(dx) <= TAP_MAX && abs(dy) <= TAP_MAX) {
			if (touch_start_y < HEADER_HEIGHT && touch_start_x >= GEAR_CX - 18) global_intent.next_scene = SceneType::SETTINGS;
			else if (touch_start_y >= HEADER_HEIGHT && touch_start_y < 216) {
				if (play_state == PlayState::FAILED || cur_index >= item_count()) retry_current();
				else toggle_pause();
			}
		}
	}

	bool next = key.p_d_down || key.p_c_down;
	bool prev = key.p_d_up || key.p_c_up;
	if (var_rotated_mode == 1) next |= key.p_d_right || key.p_c_right, prev |= key.p_d_left || key.p_c_left;
	if (var_rotated_mode == 2) next |= key.p_d_left || key.p_c_left, prev |= key.p_d_right || key.p_c_right;
	if (next) go_to(cur_index + 1);
	else if (prev) go_to(cur_index - 1);

	if (key.p_a) {
		if (play_state == PlayState::FAILED || cur_index >= item_count()) retry_current();
		else toggle_pause();
	}
	if (key.p_l) seek_by(-SEEK_STEP);
	if (key.p_r) seek_by(SEEK_STEP);
	if (key.p_start && !key.h_select) global_intent.next_scene = SceneType::SETTINGS;
	if (key.p_select && !key.h_start) {
		var_captions_overlay = !var_captions_overlay;
		misc_tasks_request(TASK_SAVE_SETTINGS);
		show_toast(var_captions_overlay ? "Captions on" : "Captions off");
	}
}

/* ---------------- scene interface ---------------- */

void Feed_init(void) {
	logger.info(DEF_FEED_INIT_STR, "Initializing...");
	provider = new TikTokProvider();

	for (int i = 0; i < 2; i++) {
		Result_with_string result = Draw_c2d_image_init(&vid_image[i][0], TEX_SIZE, TEX_SIZE, GPU_RGB565);
		if (result.code != 0) {
			Util_err_set_error_message(DEF_ERR_OUT_OF_LINEAR_MEMORY_STR, "", DEF_FEED_INIT_STR, DEF_ERR_OUT_OF_LINEAR_MEMORY);
			Util_err_set_error_show_flag(true);
		}
		Draw_c2d_image_set_filter(&vid_image[i][0], var_video_linear_filter);
	}

	threads_run = true;
	add_cpu_limit(CPU_LIMIT);
	if (var_is_new3ds) {
		bool frame_cores[4] = {false, true, var_core2_available, var_core3_available};
		bool slice_cores[4] = {false, true, false, var_core3_available};
		decoder.set_frame_cores_enabled(frame_cores);
		decoder.set_slice_cores_enabled(slice_cores);
		decode_thread_handle = threadCreate(decode_thread, NULL, DEF_STACKSIZE, DEF_THREAD_PRIORITY_HIGH, 2, false);
	} else {
		bool frame_cores[4] = {true, true, false, false};
		bool slice_cores[4] = {false, true, false, false};
		decoder.set_frame_cores_enabled(frame_cores);
		decoder.set_slice_cores_enabled(slice_cores);
		decode_thread_handle = threadCreate(decode_thread, NULL, DEF_STACKSIZE, DEF_THREAD_PRIORITY_HIGH, 1, false);
	}
	convert_thread_handle = threadCreate(convert_thread, NULL, DEF_STACKSIZE, DEF_THREAD_PRIORITY_NORMAL, 0, false);
	downloader_thread_handle = threadCreate(network_downloader_thread, &downloader, DEF_STACKSIZE, DEF_THREAD_PRIORITY_NORMAL, 0, false);
	worker_thread_handle = threadCreate(worker_thread, NULL, DEF_STACKSIZE, DEF_THREAD_PRIORITY_LOW, 0, false);

	show_old3ds_notice = !var_is_new3ds && !var_old3ds_notice_shown;
	request_fetch();
	already_init = true;
	Feed_resume("");
	logger.info(DEF_FEED_INIT_STR, "Initialized.");
}

void Feed_exit(void) {
	logger.info(DEF_FEED_EXIT_STR, "Exiting...");
	u64 time_out = 10000000000;
	already_init = false;
	threads_run = false;
	decoder.interrupt = true;
	change_request = true;
	downloader.request_thread_exit();
	threadJoin(decode_thread_handle, time_out);
	threadJoin(convert_thread_handle, time_out);
	threadJoin(downloader_thread_handle, time_out);
	threadJoin(worker_thread_handle, time_out);
	threadFree(decode_thread_handle);
	threadFree(convert_thread_handle);
	threadFree(downloader_thread_handle);
	threadFree(worker_thread_handle);
	downloader.delete_all();
	remove_cpu_limit(CPU_LIMIT);
	for (int i = 0; i < 2; i++) {
		Draw_c2d_image_free(vid_image[i][0]);
		if (part1_allocated[i]) Draw_c2d_image_free(vid_image[i][1]);
		part1_allocated[i] = false;
	}
	for (auto &h : cover_handles) thumbnail_cancel_request(h.second);
	cover_handles.clear();
	delete provider;
	provider = NULL;
	logger.info(DEF_FEED_EXIT_STR, "Exited.");
}

void Feed_suspend(void) {}

void Feed_resume(std::string) {
	var_need_reflesh = true;
}

void feed_set_should_suspend_decoding(bool should_suspend) { should_suspend_decoding = should_suspend; }

void feed_set_linear_filter_enabled(bool enabled) {
	if (!already_init) return;
	for (int i = 0; i < 2; i++) {
		Draw_c2d_image_set_filter(&vid_image[i][0], enabled);
		if (part1_allocated[i]) Draw_c2d_image_set_filter(&vid_image[i][1], enabled);
	}
}

void feed_clear_session() {
	if (provider) provider->clear_session();
}

void Feed_draw(void) {
	Hid_info key;
	Util_hid_query_key_state(&key);
	thumbnail_set_active_scene(SceneType::FEED);
	frame_counter++;

	// keep the list moving: start what is selected, skip what can't play, fetch ahead
	int size = item_count();
	if (cur_index < size && requested_index != cur_index) request_play(cur_index);
	if (skip_request) {
		skip_request = false;
		lock.lock();
		std::string msg = play_message;
		lock.unlock();
		show_toast(msg.size() ? msg : "Skipped a video");
		go_to(cur_index + 1);
	}
	bool near_end = tiktok::should_prefetch(cur_index, size);
	// failures back off inside the provider, so this stays cheap
	if (near_end && (last_fetch_end == 0 || now_ms() - last_fetch_end > AUTO_FETCH_INTERVAL_MS)) request_fetch();
	update_cover_requests();

	if (play_state == PlayState::PLAYING && !paused) var_afk_time = 0;
	if (play_state == PlayState::LOADING || fetching || toast_frames > 0) var_need_reflesh = true;
	if (toast_frames > 0) toast_frames--;

	if (var_need_reflesh || !var_eco_mode) {
		var_need_reflesh = false;
		Draw_frame_ready();
		draw_top_screen();
		draw_bottom_screen();
		if (Util_err_query_error_show_flag()) Util_err_draw();
		Draw_touch_pos();
		Draw_apply_draw();
	} else gspWaitForVBlank();

	if (Util_err_query_error_show_flag()) Util_err_main(key);
	else handle_input(key);
}
