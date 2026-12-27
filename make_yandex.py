#!/usr/bin/env python3
"""Volter Strike -> archive for Yandex Games (index.html in the root of the zip).

usage:  python3 make_yandex.py VolterStrike.html [SERVER] [out.zip]
        SERVER = your always-on server with HTTPS, e.g. https://play.example.ru
                 (Yandex Games pages are https - the browser blocks plain http/ws servers there)

What changes compared to the normal browser version:
  * the Yandex Games SDK (/sdk.js) is loaded: LoadingAPI.ready, GameplayAPI start/stop,
    language of the player's Yandex, sound off during ads and when the tab is hidden,
    a fullscreen ad between matches (the SDK decides how often)
  * no registration / online accounts / friends, no LAN screen (needs a download), no external links
  * the game field on desktops is never wider than 2:1
"""
import sys, zipfile, re

if len(sys.argv) < 2:
    print(__doc__); sys.exit(1)
src = sys.argv[1]
server = sys.argv[2] if len(sys.argv) > 2 else ""
out = sys.argv[3] if len(sys.argv) > 3 else "VolterStrike_Yandex.zip"
html = open(src, encoding="utf-8").read()

if server and not re.match(r"^https?://", server):
    server = "https://" + server
if server.startswith("http://"):
    print("WARNING: Yandex Games runs over https - an http:// server will be blocked by the browser.")
    print("         Give the server a domain and HTTPS (install_ubuntu.sh DOMAIN does it for free).")

a = 'window.VS_DEFAULT_SERVER = "";'
b = 'window.VS_YANDEX = window.VS_YANDEX || false;'
if a not in html or b not in html:
    sys.exit("this does not look like VolterStrike.html 3.7 or newer (or it was patched already)")
html = html.replace(a, 'window.VS_DEFAULT_SERVER = "%s";' % server.rstrip("/"), 1)
html = html.replace(b, "window.VS_YANDEX = true;", 1)
html = html.replace("<title>VOLTER STRIKE</title>", '<title>VOLTER STRIKE</title>\n<script src="/sdk.js"></script>', 1)

with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    z.writestr("index.html", html)
print("ready:", out, "(%d KB, server: %s)" % (len(html.encode("utf-8")) // 1024, server or "none - online play off"))
