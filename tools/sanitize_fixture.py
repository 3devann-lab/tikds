#!/usr/bin/env python3
"""Turn a saved TikTok web page into a small test fixture without personal data.

Usage: python3 -I tools/sanitize_fixture.py <page.html> <out.html>

Keeps the structure the parser reads (item list or video detail, video
variants, stats, durations) and replaces names, descriptions, IDs, avatars
and every signed URL with synthetic values.
"""
import json
import re
import sys

KEEP_SCOPES = ("webapp.foryou.video", "webapp.video-detail")
counter = {"id": 7000000000000000000, "url": 0}


def fake_id():
    counter["id"] += 1
    return str(counter["id"])


def fake_url(kind, ext):
    counter["url"] += 1
    return "https://%s.example.invalid/%s/%d.%s?x-signature=REDACTED" % (kind, kind, counter["url"], ext)


def clean_variant(v):
    pa = v.get("PlayAddr", {})
    return {
        "Bitrate": v.get("Bitrate"),
        "QualityType": v.get("QualityType"),
        "GearName": v.get("GearName"),
        "CodecType": v.get("CodecType"),
        "Format": v.get("Format"),
        "PlayAddr": {
            "Width": pa.get("Width"),
            "Height": pa.get("Height"),
            "DataSize": pa.get("DataSize"),
            "UrlList": [fake_url("video-cdn", "mp4") for _ in pa.get("UrlList", [])],
        },
    }


def clean_item(it, n):
    v = it.get("video", {})
    video = {k: v.get(k) for k in ("height", "width", "duration", "ratio", "bitrate", "format", "codecType", "definition") if k in v}
    video["id"] = fake_id()
    for k in ("cover", "originCover", "dynamicCover"):
        if v.get(k):
            video[k] = fake_url("image-cdn", "jpeg")
    if isinstance(v.get("zoomCover"), dict):
        video["zoomCover"] = {size: fake_url("image-cdn", "jpeg") for size in v["zoomCover"]}
    for k in ("playAddr", "downloadAddr"):
        if v.get(k):
            video[k] = fake_url("video-cdn", "mp4")
    video["bitrateInfo"] = [clean_variant(b) for b in v.get("bitrateInfo", [])]
    m = it.get("music", {})
    return {
        "id": video["id"],
        "desc": "Sample clip %d #fixture" % n,
        "createTime": "1700000000",
        "video": video,
        "author": {"id": fake_id(), "uniqueId": "sample_user_%d" % n, "nickname": "Sample User %d" % n},
        "music": {"id": fake_id(), "title": "original sound", "authorName": "Sample Artist %d" % n,
                  "duration": m.get("duration")},
        "stats": it.get("stats"),
        "statsV2": it.get("statsV2"),
        "isAd": it.get("isAd", False),
    }


def main():
    html = open(sys.argv[1], encoding="utf-8").read()
    m = re.search(r'<script id="__UNIVERSAL_DATA_FOR_REHYDRATION__"[^>]*>(.*?)</script>', html, re.S)
    data = json.loads(m.group(1))
    scope = data["__DEFAULT_SCOPE__"]
    out_scope = {"webapp.app-context": {"language": "en", "region": "US"}}
    n = 0
    for key in KEEP_SCOPES:
        if key not in scope:
            continue
        s = scope[key]
        if key == "webapp.foryou.video":
            items = []
            for it in s.get("itemList", []):
                n += 1
                items.append(clean_item(it, n))
            out_scope[key] = {"itemList": items, "statusCode": s.get("statusCode")}
        else:
            n += 1
            st = s.get("itemInfo", {}).get("itemStruct", {})
            out_scope[key] = {"itemInfo": {"itemStruct": clean_item(st, n)}, "statusCode": s.get("statusCode"), "statusMsg": ""}
    body = json.dumps({"__DEFAULT_SCOPE__": out_scope}, separators=(",", ":"))
    page = (
        '<!DOCTYPE html><html lang="en"><head><meta charset="utf-8">'
        '<script id="tiktok-environment" type="application/json">{"env":"fixture"}</script>'
        '<script id="__UNIVERSAL_DATA_FOR_REHYDRATION__" type="application/json">' + body + "</script>"
        "</head><body></body></html>\n"
    )
    open(sys.argv[2], "w", encoding="utf-8").write(page)


if __name__ == "__main__":
    main()
