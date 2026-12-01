# ShortTube3DS

A lightweight short-video feed client for the Nintendo 3DS. It shows the
logged-out, randomized "For You" style feed from TikTok's public website.
Everything runs on the console. There is no backend or proxy server.

## Screenshots

*Placeholder: screenshots will be added after testing on real hardware.*

## Disclaimer

* **Unofficial.** ShortTube3DS is not affiliated with, endorsed by, or
  connected to TikTok, ByteDance, or any other video platform.
* For **personal and educational use only**.
* It reads public web pages that can change at any time, so it **may break
  whenever the site changes**.
* No account, no login. Nothing personal is stored. Session cookies live in
  memory only and are gone when the app closes, or sooner if you use
  *Settings → Network → Clear session cookies*.

## Features

* Feed screen: swipe up/down on the touch screen, or press D-pad up/down or
  the Circle Pad, for the next or previous video.
* Videos loop like they do in the official app. The next video's first
  seconds are preloaded while the current one plays.
* Cover images while a video loads, plus a loading spinner and a clear
  message for every failure (no Wi-Fi, DNS, TLS, 403/429, layout changes,
  unsupported videos).
* Caption, author, sound and like/comment/share counts on the bottom screen.
  An optional captions overlay sits on the top screen beside the video.
* Rotated (book) mode: hold the console sideways and the video fills the top
  screen, turned 90°.
* Built-in DNS client using Google DNS (UDP or DNS-over-HTTPS) instead of
  the network's DNS server.
* Hardware video decoding on New 3DS, with software decoding as a fallback.
* Dark theme by default, with a light theme option.

### Controls

| Button | Action |
|---|---|
| Swipe up / D-pad down / Circle Pad down | Next video |
| Swipe down / D-pad up / Circle Pad up | Previous video |
| A (or tap the info area) | Play / pause, or retry after an error |
| L / R | Seek −5 s / +5 s |
| START (or the gear button) | Settings (with About and Exit) |
| SELECT | Toggle the captions overlay |
| B (in Settings/About) | Back |

## How the feed works, and its limits

TikTok's logged-out website embeds a small set of videos in the For You
page, but the endless feed behind it comes from an API that needs signed
requests (X-Bogus and similar). ShortTube3DS **does not** reimplement that
signing. Instead it tries, in order:

1. **The For You page.** It reads the videos embedded in the page's
   `__UNIVERSAL_DATA_FOR_REHYDRATION__` data. When this was written, the
   page only held about **2 videos**, often the same ones for everyone. When
   they repeat, the app tries once more as a fresh visitor, then waits.
2. **The public listing endpoint.** It is tried once per session. If it
   answers without videos, which is what it does for unsigned requests, it
   is skipped for the rest of the session.
3. **Your own list (optional).** Put video links or IDs, one per line, in
   `sd:/3ds/ShortTube3DS/videos.txt`. Each one is loaded through its public
   video page. Lines that aren't links or IDs are ignored.

Each page of results is shuffled, videos are never repeated within a
session, and the next page is fetched when you are 3 videos from the end.
Requests back off exponentially, and much more slowly after 403/429. If
nothing works, the app shows *"Feed unavailable, try updating the app"*.

## Install

### CIA (installs to the HOME Menu, needs custom firmware such as Luma3DS)

In **FBI**, choose *Remote Install → Scan QR Code* and scan this code. It
always installs the latest release:

![QR code: latest ShortTube3DS.cia](docs/install-qr.png)

You can also download `ShortTube3DS.cia` from the
[Releases](https://github.com/3devann-lab/tikds/releases) page (each
release also has its own QR code attached), copy it to the SD card, and
install it from FBI's file browser.

### 3DSX (Homebrew Launcher)

Copy `ShortTube3DS.3dsx` to `sd:/3ds/` and start it from the Homebrew
Launcher.

Settings and the optional `videos.txt` live in `sd:/3ds/ShortTube3DS/`.

## New 3DS vs Old 3DS

* **New 3DS / New 2DS XL:** recommended. The hardware decoder is used when a
  video fits its limits. If it can't decode a video, the app switches to
  software decoding by itself. You can turn the hardware decoder off in
  *Settings → Playback*.
* **Old 3DS / 2DS:** supported, but **choppy**. The site only offers H.264
  at 576×1024 or 720×1280, which is far more than the Old 3DS CPU can decode
  in real time. The app picks the smallest H.264 version, drops the
  deblocking filter, and skips frames when it falls behind. You'll see a
  one-time notice about this.
* **HEVC (H.265/bytevc1) is never used.** If a video only exists in HEVC,
  it's skipped.

## Custom DNS (and its limits)

Many school, work and public networks block sites with their DNS server.
ShortTube3DS never asks the Wi-Fi network's DNS server for its own lookups
unless you choose *System*. In *Settings → Network → DNS mode* you can pick:

* **Google UDP** (default): hand-built DNS queries to `8.8.8.8`, falling
  back to `8.8.4.4`. Each attempt has a 2-second timeout, with 2 retries.
  Results are cached for their TTL, kept between 1 minute and 1 hour.
* **Google DoH:** DNS-over-HTTPS (RFC 8484) to `dns.google`, pinned to
  `8.8.8.8`/`8.8.4.4` so no lookup is needed first. It is more private but
  slower, especially on Old 3DS.
* **System:** the network's DNS server (the stock behaviour).

You can also enter a **custom DNS server** IP, which is tried before
Google's in UDP mode.

The app connects to the resolved IP but still sends the real hostname in
the HTTP `Host` header and in TLS SNI, and it **verifies certificates
against the real hostname**. Certificate checks are never turned off.

**Limits:** custom DNS only gets around **DNS-based** blocks. A network that
blocks by IP address, or by the hostname in TLS SNI, will still block the
app.

## Building

You need [devkitPro](https://devkitpro.org/wiki/Getting_Started) with
devkitARM and the `3ds-dev`, `3ds-mbedtls` and `3ds-zlib` packages, plus
[`makerom`](https://github.com/3DSGuy/Project_CTR/releases) (0.18.4) and
`bannertool` (1.2.0) on your `PATH`. libcurl, Mbed TLS and zlib come from
devkitPro's portlibs (`3ds-curl`, `3ds-mbedtls`, `3ds-zlib`), so they always
match each other. FFmpeg and the libctru fork come prebuilt under
`library/`. `tools/build_libctru.sh` rebuilds the libctru fork from its
submodule.

```bash
git clone --recursive https://github.com/3devann-lab/tikds
```

```bash
make
```

This produces `ShortTube3DS.3dsx` and `ShortTube3DS.cia`. The easiest way to
match CI is the same container:

```bash
docker run --rm -v "$PWD":/src -w /src devkitpro/devkitarm:20260610 make
```

The host unit tests for the parsers, cookie jar, backoff and DNS client need
only a normal `g++`:

```bash
make -C tests
```

Other helper scripts:

* `tools/make_assets.py`: regenerates the icon, banner and banner sound
  (needs Pillow).
* `tools/update_cacert.sh`: refreshes the CA bundle in `romfs/cacert.pem`.
* `tools/sanitize_fixture.py`: turns a saved page into a test fixture with
  all personal data removed.

GitHub Actions builds both files on every push and pull request. When a push
to `main` carries an app version (`DEF_CURRENT_APP_VER` in
`source/definitions.hpp`) that has no release yet, it publishes release
`v<version>` with the `.cia`, the `.3dsx` and a QR code for FBI. To ship a new
version, bump that number (and `APP_VER` in the `Makefile`) and merge. Pushing
a `v*` tag yourself also publishes that tag. `tools/make_qr.sh` regenerates
the README QR code.

## Credits

* **Based on [ThirdTube](https://github.com/windows-server-2003/ThirdTube)
  by windows-server-2003.** ShortTube3DS is a **modified version** of
  ThirdTube v0.5.4 (imported in commit `dccb7d3`). All changes since then
  are in this repository's git history. The main changes: the YouTube code
  is removed, there is a new feed UI, a custom DNS client, certificate
  verification turned on, and new branding and build setup.
* Video playback code originally from *Video player for 3DS* by Core 2
  Extreme.
* Libraries: FFmpeg (LGPL-2.1), libcurl (curl license), Mbed TLS
  (Apache-2.0), zlib (zlib), libctru (zlib), citro2d/citro3d
  (zlib), rapidjson (MIT), stb_image (MIT/public domain). CA certificates are
  the Mozilla CA store via curl.se (MPL-2.0).

See [docs/ARCHITECTURE_NOTES.md](docs/ARCHITECTURE_NOTES.md) for how the
code is put together.

## License

GPL-3.0, the same as ThirdTube. See [LICENSE](LICENSE). Third-party
libraries keep their own licenses, listed above.
