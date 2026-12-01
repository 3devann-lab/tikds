# Plan

See `ARCHITECTURE_NOTES.md` for the findings behind this plan.

## Decisions (2026-12-01)

* Feed: built from the logged-out For You page (`/foryou` scrape, shuffle,
  dedupe, reload for more). No request signing. The listing endpoint is
  tried once per session, and an optional `videos.txt` list fills the gap.
* Old 3DS stays supported, with a one-time "slow on Old 3DS" notice.
* Upstream imported as a single snapshot commit.

## Blockers found in step 1

1. **No unsigned random feed.** The logged-out paging feed
   (`/api/recommend/item_list/`) returns nothing without X-Bogus/X-Gnarly
   signing, and the spec forbids reimplementing that. Unsigned sources:
   a fixed 2-item preview on `/foryou`, plus single videos by ID from
   `/@user/video/<id>`.
2. **Decode cost.** The only H.264 variants are 576×1024 or 720×1280, High
   profile, often one keyframe per clip. Old 3DS will play these as a
   slideshow. New 3DS MVD at these sizes is unproven and needs hardware
   testing. 1280 px is also taller than the 1024 px texture limit.
3. **Upstream TLS verification is off.** We will turn it on and ship a CA
   bundle. That costs some RAM and startup time, mostly on Old 3DS.
4. **Upstream doesn't link with current devkitARM** (pthread clash). Small
   fix in step 2.

## Steps (as in the brief, adjusted)

1. Architecture notes + this plan. *(done)*
2. Rebrand (`ShortTube3DS`, new unique ID and product code), `ui/theme.hpp`,
   `tools/make_assets.py` → icon/banner/wav, trimmed `app.rsf`, the
   pthread link fix, and CI (`build.yml`) building `.3dsx`/`.cia` with
   pinned makerom/bannertool. CI must be green before going on. *(done)*
3. `source/network/dns_resolver.{hpp,cpp}` (UDP 8.8.8.8/8.8.4.4, DoH
   option, TTL cache) with a host-testable core, wired into curl through
   `CURLOPT_RESOLVE`. Turn on cert verification with a bundled CA file.
   Host unit tests in CI. *(done)*
4. Remove YouTube code, scenes, the decrypter, and history/subscriptions. *(done)*
5. `source/providers/tiktok/`: `FeedProvider` interface, cookie jar, page
   scraper for `__UNIVERSAL_DATA_FOR_REHYDRATION__`, the strategy chain
   (depends on blocker 1), variant selection (H.264 only, smallest first),
   backoff. Fixtures with personal data removed in `tests/fixtures/`, plus
   host parser tests. *(done)*
6. Feed scene: swipe, D-pad and Circle Pad navigation, loop on end, preload,
   rotated mode, bottom-screen info, cover-while-loading, gear → Settings
   and About. *(done)*
7. Polish, error screens, README, tag `v0.1.0`. *(done)*

Commits stay small (one concern each) on `claude/gracious-dirac-xuh2zf`.
