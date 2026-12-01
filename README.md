# ShortTube3DS

A lightweight short-video feed client for the Nintendo 3DS. Everything runs
on the console. There is no backend or proxy server.

> **Status: early work in progress.** This branch is the rebranded base. The
> feed, custom DNS and the new UI are not in yet.

## Disclaimer

* **Unofficial.** ShortTube3DS is not affiliated with, endorsed by, or
  connected to TikTok, ByteDance, or any other video platform.
* For **personal and educational use only**.
* It reads public web pages that can change at any time, so it **may break
  whenever the site changes**.

## Based on ThirdTube

ShortTube3DS is **based on [ThirdTube](https://github.com/windows-server-2003/ThirdTube)
by windows-server-2003**, which in turn uses video playback code from
*Video player for 3DS* by Core 2 Extreme.

**This is a modified version of ThirdTube.** Main changes so far:

* new name, title ID and product code, artwork and color theme
* builds with the current devkitARM toolchain
* trimmed CIA permissions
* GitHub Actions build and release workflow

The import of the original code is commit `dccb7d3` (upstream `dc65af8`,
ThirdTube v0.5.4). Every change since then is in this repository's git
history.

## Building

Requires [devkitPro](https://devkitpro.org/wiki/Getting_Started) with
devkitARM and the `3ds-dev`, `3ds-mbedtls` and `3ds-zlib` packages, plus
`makerom` and `bannertool` on your `PATH`. FFmpeg, libcurl, nghttp2, brotli
and the libctru fork come prebuilt under `library/`.

```bash
make
```

This produces `ShortTube3DS.3dsx` and `ShortTube3DS.cia`. You can also
build in the same container CI uses:

```bash
docker run --rm -v "$PWD":/src -w /src devkitpro/devkitarm:20260610 make
```

To regenerate the icon, banner and banner sound (needs Pillow):

```bash
python3 tools/make_assets.py
```

## License

GPL-3.0, the same as ThirdTube. See [LICENSE](LICENSE). Third-party
libraries keep their own licenses (FFmpeg: LGPL-2.1, libcurl: curl license,
libctru: zlib, rapidjson: MIT, brotli: MIT, stb: MIT/public domain).
