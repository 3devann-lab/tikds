# Architecture notes (ThirdTube v0.5.4 → ShortTube3DS)

These notes describe the upstream ThirdTube code as imported in commit
`dccb7d3` (upstream `dc65af8`, v0.5.4). They exist to decide what to keep,
replace, or remove. File references are relative to the repo root.

Everything marked **[verified]** was checked during this review: by building
in the current `devkitpro/devkitarm` Docker image, or by fetching the live
site on 2026-12-01 from a US datacenter IP.

---

## 1. Build system and third-party libraries

* `Makefile`: a standard devkitARM 3DS makefile. It builds sources
  recursively under `source/`, embeds `romfs/` and produces `ThirdTube.3dsx`.
  It then runs `resource/bannertool` and `resource/makerom`, which are
  committed binaries for Linux and Windows, to produce `ThirdTube.cia`.
  * Title data: `APP_TITLE`, `PRODUCT_CODE := CTR-TYT`,
    `UNIQUE_ID := 0xBF74D`, `APP_VER := 84`.
  * Flags: `-Wall -Wextra -Wno-unused -O2`, `-std=gnu++14 -fno-exceptions`.
* **All heavy libraries are prebuilt static archives committed to the
  repo.** There are no build scripts, only `build.txt` notes:
  | Library | Location | Version / notes |
  |---|---|---|
  | FFmpeg (avcodec/avformat/avutil/swresample/swscale/avfilter) | `library/FFmpeg/{include,lib}` | Fork built with devkitARM r57. Decoders: `aac,h264,opus`. Demuxer: `mov`. Source submodule `library/FFmpeg/FFmpeg` (fork with a pthread patch). |
  | libcurl 7.82.0 | `library/libcurl` | mbedTLS + brotli + nghttp2, `--disable-threaded-resolver`, `--disable-ipv6`, plus a 3DS patch |
  | nghttp2 1.47.0 | `library/nghttp2` | HTTP/2 for curl |
  | libbrotli 1.0.9 | `library/libbrotli` | `Accept-Encoding: br` |
  | libctru (fork) | `library/libctru/{include,lib}` | Fork, source submodule `library/libctru/source`. The Makefile puts it **before** devkitPro's libctru on the include and link paths. |
  | rapidjson, stb_image | `library/` | header-only |
  | mbedTLS, zlib, citro2d, citro3d | devkitPro portlibs | taken from the toolchain image |
* **[verified]** The untouched upstream tree **does not link** with the
  current `devkitpro/devkitarm` image (GCC 16.1, libctru 2.7.0,
  3ds-mbedtls 2.28.8). Newlib's `libsysbase` now ships its own `pthread_*`,
  and those clash with `source/system/fake_pthread.cpp`. Every source file
  compiles, and mbedTLS 2.28 still matches the prebuilt curl. Removing
  `fake_pthread.cpp` alone is not enough, because `network_decoder.cpp`
  calls `Util_fake_pthread_set_enabled_core()` to pin FFmpeg worker threads
  to specific cores. A small fix is needed, for example
  `-Wl,--allow-multiple-definition` so the app's shim wins, or renaming the
  shim and keeping FFmpeg's thread-to-core pinning. Upstream's CI
  (`.github/workflows/c-cpp.yml`) uses floating `actions/*@v3` and
  `devkitpro/devkitarm:latest`, so it is broken the same way.
* `resource/app.rsf` asks for far more access than needed (CtrNandRw,
  TwlNand, cam, mic, nwm::UDS, boss, news, ...). We will cut it down.

## 2. Networking and TLS

* `source/network_decoder/network_io.{hpp,cpp}`
  * `HttpRequest` (method, url, headers, body, follow_redirect, progress and
    finish callbacks) and `NetworkResult` (status, headers lower-cased into a
    `std::map`, body as `std::vector<u8>`, redirected URL).
  * `NetworkSessionList`: one per thread. It wraps a `CURLM` multi handle
    with HTTP/2 multiplexing (`CURLPIPE_MULTIPLEX`, `PIPEWAIT`).
    `perform()` is blocking and also has a batch form. Default headers are a
    fixed mobile Chrome UA, `Accept: */*` and `Connection: Keep-Alive`.
  * **`CURLOPT_SSL_VERIFYPEER = 0`: upstream turns off certificate
    verification.** No CA bundle is shipped. This breaks the "never disable
    verification" rule, so we have to fix it (ship a CA bundle in romfs, use
    `CURLOPT_CAINFO`, and keep `VERIFYHOST` on).
  * No cookie handling. Each easy handle is created fresh per request, and
    `Set-Cookie` lines collapse into one map entry. A cookie jar has to be
    added (curl's in-memory cookie engine via a shared `CURLSH` with
    `CURL_LOCK_DATA_COOKIE`, or our own jar).
  * DNS: curl is built without the threaded resolver, so it calls the
    blocking `getaddrinfo()` from libctru `soc`, which means the Wi-Fi's DNS
    server. **Plan:** our own resolver gives back an IP, and we hand it to
    curl with `CURLOPT_RESOLVE` (`host:443:ip`). curl then connects to that IP
    but still uses the real hostname for `Host`, SNI and certificate
    hostname checks. No TLS changes are needed beyond turning verification
    on.
  * `lock_network_state()` uses NDM to stay in infrastructure mode. Keep.
* `source/network_decoder/network_downloader.{hpp,cpp}`: progressive,
  range-based download cache.
  * `NetworkStream` holds 256 KiB blocks in a `std::map<block, vector>`,
    capped at about 12 MB on New 3DS and about 4 MB on Old 3DS. When full it
    evicts blocks behind or far ahead of the read head. **This is already
    the "small ring buffer"** the spec asks for. Whole files are never held
    in RAM.
  * One downloader thread serves several streams and picks the one with
    the least buffered margin.
  * **YouTube-specific:** once the length is known it adds a `&range=a-b`
    **URL parameter** (a googlevideo feature). It only uses a `Range`
    header for the first request. This must switch to `Range` headers
    everywhere. It also has livestream and `x-head-seqnum` logic to delete.
* `source/main.cpp`, `source/scene_switcher.cpp`: `socInit` with a 1 MiB
  buffer, plus `sslcInit` and `httpcInit`. Those last two are unused
  because curl+mbedTLS does TLS and HTTP, so they can go.
  `scene_switcher.cpp` also downloads the YouTube cipher "decrypter" from
  GitHub at startup. Remove.

## 3. JSON / HTML parsing

* rapidjson, with two thin wrappers (`source/rapidjson_wrapper.hpp`,
  `source/youtube_parser/rapidjson_wrapper.hpp`) that give safe chained
  lookups (`json["a"]["b"].string_value()`).
* HTML is not parsed with a real parser. `youtube_parser/internal_common.cpp`
  searches for marker strings (`ytInitialData = `) and then parses the JSON
  that follows. The same approach works for
  `<script id="__UNIVERSAL_DATA_FOR_REHYDRATION__" type="application/json">`.
* The settings file is a small XML-like key/value format
  (`parse_xml_like_text` in `source/util/util.cpp`).
* All of `source/youtube_parser/` (about 2,100 lines: innertube, cipher,
  search, channel, home, video) is YouTube-only. **Remove.**

## 4. Video decoding and playback

* `source/network_decoder/network_decoder.{hpp,cpp}` (about 1,100 lines):
  * FFmpeg I/O goes through custom `AVIOContext` read and seek callbacks on
    `NetworkStream`. These block until the needed bytes arrive and report a
    "network waiting" status. It supports separate audio and video streams
    (YouTube DASH) and muxed streams. TikTok MP4s are muxed, with `moov`
    before `mdat` **[verified]**, so progressive playback works.
  * **Software path:** FFmpeg H.264 with frame or slice threading.
    `fake_pthread` pins worker threads to cores 0–3, using cores 2 and 3 only
    on New 3DS. Frames go into a ring buffer (`output_buffer<AVFrame*>`),
    capped at 3 MB on Old 3DS and 8 MB on New 3DS. The UI thread converts
    YUV420P to RGB565 with the hardware **Y2R** unit
    (`Util_converter_y2r_yuv420p_to_bgr565`).
  * **MVD hardware path (New 3DS):** `mvd_decode()` turns AVCC packets into
    Annex-B, sends SPS/PPS from `extradata` on the first frame, and calls
    `mvdstdProcessVideoFrame` / `mvdstdRenderVideoFrame` straight into a
    linear RGB565 buffer. `network_decoder_multiple.cpp` calls
    `mvdstdInit(MVDMODE_VIDEOPROCESSING, MVD_INPUT_H264, MVD_OUTPUT_BGR565, …)`.
    **Upstream only turns this on for 360p**
    (`var_is_new3ds && video_p_value == 360` in `video_player.cpp`). Larger
    or High-profile streams were never tried.
  * Audio: AAC/Opus decode → `swresample` to S16 → `avfilter` graph
    (volume, tempo, pitch, equalizer) → `source/system/speaker.cpp` (NDSP).
    A/V sync uses audio timestamps.
  * Seeking: `avformat_seek_file`, then re-reading packets.
* `network_decoder_multiple.{hpp,cpp}`: wraps `NetworkDecoder` for
  YouTube livestream fragments. TikTok only needs the single-stream case,
  so this simplifies a lot.
* Rendering (`video_player.cpp`): frames are uploaded to a citro2d texture,
  up to **1024×1024** (the GPU's max texture size), via `Draw_set_texture_data`.
  Rotation exists only as a CPU helper (`Util_converter_bgr888_rotate_90_degree`).
  For rotated mode we can draw the texture rotated with citro2d instead.

### Fit with TikTok's streams [verified]

* Sample `bitrateInfo` from the logged-out `/foryou` page:
  `h264 720×1280 ~1.3 Mbps`, `h265_hvc1 1080×1920 / 720×1280 / 576×1024`.
  Another item had `h264 576×1024` as its only H.264 variant.
  **No H.264 variant below 576×1024 was offered.**
* Sample H.264 stream: **High profile (100), level 3.1**, about 24 fps,
  **one keyframe in 6 s**.
* Effects:
  * Old 3DS (268 MHz ARM11, app core only): software H.264 High at
    576×1024 or larger is many times beyond real time. Expect a
    slideshow of a few fps, not just "choppy". Dropping non-reference
    frames and turning off the loop filter helps a little. Skipping to
    keyframes does not help, because there is often only one per clip.
  * New 3DS software: 576×1024 is about 2.5× the pixels of the 640×360 that
    ThirdTube targets. Probably not full frame rate.
  * New 3DS MVD: whether it handles High profile at 576×1024 / 720×1280 is
    **untested** and needs real hardware. 720×1280 frames are also taller
    than the 1024-pixel texture limit, so they need to be split across two
    textures or scaled down by MVD's output scaler, if it has one.
  * ±5 s seeking in a 6–15 s clip with a single keyframe means decoding from
    the start. Fine for short clips, slow on Old 3DS.

## 5. UI framework and scenes

* Rendering: citro2d/citro3d wrapped by `source/ui/draw/draw.{hpp,cpp}`
  (text with system and external fonts, textures, lines, top and bottom
  screen handling). `source/ui/draw/external_font.cpp` adds glyph sheets
  from `romfs/gfx/font`.
* Views: a small retained-mode toolkit in `source/ui/views/` (`View`,
  vertical and horizontal lists, `ScrollView`, `TextView`, `SelectorView`,
  bars, overlay dialogs, tabs). `views/specialized/` holds YouTube widgets
  (channel, post, succinct video, caption overlay). Most of those go.
* `source/ui/overlay.cpp`: the slide-in global menu
  (Home/Search/History/Settings/About/Exit). It gets replaced by a gear
  button.
* Colors: `source/ui/colors.hpp`, ABGR8888 macros switched by
  `var_night_mode`. This becomes `source/ui/theme.hpp`.
* Scenes: `scene_switcher.cpp` runs a scene loop with `SceneType` and
  `Intent`. Each scene has `X_init/X_main/X_exit/X_suspend/X_resume`.
  Upstream scenes: Home, Search, Channel, VideoPlayer, WatchHistory,
  Settings, About. **Keep:** VideoPlayer (rewritten as the Feed scene),
  Settings, About. **Remove:** Home, Search, Channel, WatchHistory.
* Input: `source/system/hid.cpp` gives per-frame `Hid_info` (buttons,
  touch, drag, inertial scroll). Swipe detection can be built on it.
* Background workers: `async_task.cpp` (task queue thread),
  `misc_tasks.cpp`, and `thumbnail_loader.cpp` (prioritised image
  downloader, decoded with stb_image). TikTok covers are JPEG **[verified]**,
  so stb_image works.
* Error and log overlay: `source/util/log.{hpp,cpp}` (in-memory log with an
  on-screen overlay) and `source/util/error.cpp`.

## 6. Settings and storage

* `source/data_io/settings.cpp`: XML-like `settings.txt` in
  `/3ds/ThirdTube/`, which comes from `DEF_MAIN_DIR` in
  `source/definitions.hpp`. Values go into `var_*` globals in
  `variables.{hpp,cpp}`. This is easy to extend (DNS mode, custom DNS IP,
  rotated mode, debug logging).
* `history.cpp` and `subscription_util.cpp`: YouTube watch history and
  subscriptions. Remove, since nothing personal should be stored.
* `string_resource.cpp` with `romfs/gfx/msg/*`: localised UI strings (en/ja).

## 7. TikTok logged-out web: what is reachable without signing [verified]

These checks used plain HTTPS GETs with a desktop Chrome UA and a fresh
cookie jar.

| Source | Result |
|---|---|
| `GET /foryou` or `/` | 200, about 430 KB HTML. `__UNIVERSAL_DATA_FOR_REHYDRATION__` → `__DEFAULT_SCOPE__["webapp.foryou.video"].itemList` holds **2 items**, with full `video.bitrateInfo[]` (CodecType, Bitrate, `PlayAddr.{Width,Height,UrlList,DataSize}`), `playAddr`, `cover`, `author`, `music`, `stats`. Sets `ttwid`, `tt_chain_token`, `tt_csrf_token`. **The same 2 items came back on every reload and for 3 separate fresh sessions.** |
| `GET /explore` | Only `categoryList`. No items. |
| `GET /@user/video/<id>` | `webapp.video-detail` with that **one** item, playable. No related list. |
| `GET /@user`, `/tag/x`, `/discover/x` | No video items or IDs embedded. |
| `GET /api/recommend/item_list/?…` (unsigned) | 200 `{"status_code":0}` with **no items**. |
| `GET /api/explore/item_list/?…` (unsigned) | 200, empty body. |
| Video CDN `playAddr` | 206 with `Range`, `video/mp4`. Worked even without cookies or Referer in this test. We'll still send both. |
| `SIGI_STATE` | Not present any more. Only `__UNIVERSAL_DATA_FOR_REHYDRATION__`. |

**Conclusion:** the endless, randomized logged-out For You feed is served
only by `/api/recommend/item_list/`. Without signing parameters
(msToken / X-Bogus / X-Gnarly) it returns nothing. The spec rules out
reimplementing those. The unsigned sources give a fixed 2-item preview and
single videos by ID. These results come from one datacenter IP and may
differ on residential networks or in other regions, but nothing suggests
the paging API works unsigned anywhere.

## 8. Keep / replace / remove summary

| Area | Decision |
|---|---|
| curl + mbedTLS + nghttp2 + brotli | **Replaced before the first release** by devkitPro's `3ds-curl` (see §10). Originally: **Keep.** Turn on cert verification with a bundled CA file. Add `CURLOPT_RESOLVE` from our resolver, an in-memory cookie jar, and per-request headers. |
| `NetworkStream` downloader | **Keep.** Switch to `Range` headers, remove livestream code. |
| `NetworkDecoder` (FFmpeg SW + MVD + audio) | **Keep.** Simplify to muxed single-stream. Add loop-on-EOF, frame-skip options, and size limits for the MVD path. |
| `network_decoder_multiple` | Collapse into a thin wrapper, or remove. |
| Draw/views/fonts/hid/log/async tasks/thumbnail loader | **Keep.** |
| `colors.hpp` | Replace with `ui/theme.hpp`. |
| Scenes Home/Search/Channel/History, overlay menu | **Remove.** |
| `video_player.cpp` (2,150 lines, YouTube UI: comments, captions, playlists, quality picker) | **Rewrite** as `scenes/feed.cpp` and reuse its decode/render loop. |
| `youtube_parser/`, `decrypter/`, `romfs/yt_decrypter.txt`, history/subscriptions, camera/mic/swkbd (if unused after cleanup) | **Remove.** |
| `fake_pthread` | Keep core pinning. Fix the link clash with current newlib. |
| `sslc`/`httpc` init, unused rsf permissions | **Remove.** |

---

## 9. Resulting design (v0.1.0)

| Path | Role |
|---|---|
| `source/network/dns_resolver.*` | DNS client: UDP to Google (or a custom server), DoH, or the system resolver. Hand-built queries, strict response checks, TTL cache clamped to 60 s–1 h. Portable and covered by host tests. |
| `source/network_decoder/network_io.*` | curl wrapper. Resolves every host through the DNS client and passes the address with `CURLOPT_RESOLVE`, so `Host`, SNI and certificate checks keep the real name. Follows redirects itself, verifies certificates against `romfs:/cacert.pem`, sets timeouts, captures `Set-Cookie`, and classifies errors for messages. |
| `source/network_decoder/network_downloader.*` | Range-request block cache (the ring buffer), with per-stream headers and a block limit used for preloading. |
| `source/network_decoder/stream_decoder.*` | One muxed MP4: FFmpeg software decoding or MVD on New 3DS. Replaces ThirdTube's livestream-oriented decoder. |
| `source/providers/feed_provider.hpp` | Provider-neutral `FeedItem`, `VideoVariant`, `DeviceCaps`, `Result`, `FeedProvider`. |
| `source/providers/tiktok/` | Everything site-specific: page/API parsers and variant choice (`tiktok_parser`), cookie jar/backoff/dedupe (`session`), and the strategy chain (`tiktok_provider`, console only). |
| `source/scenes/feed.*` | The main screen: navigation, playback threads, preloading, rotated mode, error states. |
| `source/scenes/setting_menu.*`, `about.*` | Settings (Display, Network, Playback, Update, Advanced) and the About screen. |
| `source/ui/theme.hpp` | All colors, dark and light palettes. |
| `tests/` | Host unit tests (DNS, parsers, cookie jar, backoff, dedupe) with sanitized fixtures. CI runs them. |

Not verified on hardware yet: MVD at 576×1024/720×1280 High profile,
software decoding speed on both models, and certificate verification
against the live site with Mbed TLS 2.28. All of these fail visibly with an
on-screen message rather than crashing.

## 10. Toolchain mismatch found in emulator testing

Running the build in the Azahar emulator showed that **untouched upstream
ThirdTube crashes the same way** when built with the current devkitARM image.
There were two causes, and both are fixed:

1. **The prebuilt libctru fork** was compiled against an older newlib. Its
   RomFS device code read a bad mount pointer on the first `romfs:/` access.
   `library/libctru/lib` is now rebuilt from the fork's own submodule with
   the current toolchain (`tools/build_libctru.sh`). The fork's changes
   (bigger heap caps, faster font lookup) are kept.
2. **The prebuilt libcurl 7.82.0** was compiled against older Mbed TLS
   headers but linked against Mbed TLS 2.28.8. curl embeds Mbed TLS structs
   by value, so after a TLS handshake Mbed TLS wrote past curl's allocations
   and corrupted the heap. The app now links devkitPro's `3ds-curl` 8.4.0,
   which is built against the same `3ds-mbedtls`. That build has no HTTP/2
   or brotli, so nghttp2/brotli are gone and responses use gzip. Range
   downloads work over HTTP/1.1 keep-alive.

Also fixed: curl's error buffer was freed before the handle was removed
(upstream bug, a use-after-free on failed requests), and missing system fonts
were retried every 100 ms forever.

Emulator results (Azahar 2127.1, software rendering): the app boots, the
For You page is fetched and parsed, covers show, and a video plays and loops
with audio through the software decoder. Settings and the captions toggle
work. Certificate verification correctly rejects the sandbox's intercepting
proxy (it was checked against a test-only CA). Not covered by the emulator:
the MVD hardware decoder (Azahar does not implement `mvd:STD`), real-device
speed, and wide-mode output (Azahar shows only the left half of the 800 px
top framebuffer).
