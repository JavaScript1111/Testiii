#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Веб-панель репозитория и браузер сайтов через песочницу.

python3 webui.py поднимает на 0.0.0.0:8080:
  /          — ветка, коммиты, CI и PR (git/gh, кэш 8 с);
  /files     — браузер рабочего дерева (без .git);
  /net       — адресная строка и рамка браузера;
  /browse    — прокси страниц: HTML тянется из песочницы, URL внутри
               переписываются на /browse, чужой CSS/JS пропускается, а если
               CDN недоступен и из песочницы, и из браузера, страница
               получает встроенный тёмный стиль и аккуратные заглушки.
"""
import gzip
import html
import ipaddress
import json
import os
import re
import subprocess
import threading
import time
from concurrent.futures import ThreadPoolExecutor
from html.parser import HTMLParser
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.error import HTTPError, URLError
from urllib.parse import parse_qs, quote, urljoin, urlparse
from urllib.request import (HTTPRedirectHandler, Request, build_opener)

ROOT = Path(__file__).resolve().parent
SLUG = "JavaScript1111/Testiii"
PORT = int(os.environ.get("WEBUI_PORT", "8080"))
TTL = 8.0
MAX_VIEW = 400_000
MAX_FETCH = 8_000_000
UA = ("Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 "
      "(KHTML, like Gecko) Chrome/126.0 Safari/537.36")

_lock = threading.Lock()
_cache = {}
_hosts = {}
PROBE = ThreadPoolExecutor(max_workers=8)


def sh(*args, timeout=30):
    """Вернуть (stdout, None) либо (None, текст ошибки)."""
    try:
        p = subprocess.run(args, cwd=ROOT, capture_output=True, timeout=timeout,
                           encoding="utf-8", errors="replace")
    except Exception as exc:  # noqa: BLE001 — любая ошибка git/gh становится строкой
        return None, f"{type(exc).__name__}: {exc}"
    if p.returncode:
        return None, (p.stderr or p.stdout or "").strip() or f"exit {p.returncode}"
    return p.stdout.strip(), None


def fresh(key, fn):
    now = time.time()
    with _lock:
        hit = _cache.get(key)
        if hit and now - hit[0] < TTL:
            return hit[1]
    val = fn()
    with _lock:
        _cache[key] = (time.time(), val)
    return val


# --- панель: git и gh -------------------------------------------------------


def git_info():
    branch, err = sh("git", "branch", "--show-current")
    commits = []
    out, _ = sh("git", "log", "--pretty=format:%h%x1f%s%x1f%cs", "-14")
    for line in (out or "").splitlines():
        parts = line.split("\x1f")
        if len(parts) == 3:
            commits.append({"h": parts[0], "s": parts[1], "d": parts[2]})
    dirty, _ = sh("git", "status", "--porcelain")
    count = len([ln for ln in (dirty or "").splitlines() if ln.strip()])
    return {"branch": (branch or err or "?").splitlines()[0], "commits": commits,
            "dirty": count}


def gh_runs():
    out, err = sh("gh", "run", "list", "--repo", SLUG, "--limit", "12",
                  "--json", "databaseId,name,status,conclusion,headBranch,event,"
                            "createdAt,displayTitle")
    if err:
        return {"error": err[:400]}
    try:
        return json.loads(out or "[]")
    except Exception as exc:  # noqa: BLE001
        return {"error": f"{exc}: {(out or '')[:200]}"}


def gh_prs():
    out, err = sh("gh", "pr", "list", "--repo", SLUG, "--state", "all",
                  "--limit", "10",
                  "--json", "number,title,state,headRefName,updatedAt")
    if err:
        return {"error": err[:400]}
    try:
        return json.loads(out or "[]")
    except Exception as exc:  # noqa: BLE001
        return {"error": f"{exc}: {(out or '')[:200]}"}


def status():
    with ThreadPoolExecutor(3) as pool:
        git = pool.submit(fresh, "git", git_info)
        runs = pool.submit(fresh, "runs", gh_runs)
        prs = pool.submit(fresh, "prs", gh_prs)
        return {"git": git.result(), "runs": runs.result(), "prs": prs.result(),
                "at": time.strftime("%H:%M:%S")}


# --- браузер: сеть ----------------------------------------------------------

def is_private_host(host):
    h = (host or "").lower().rstrip(".")
    if not h:
        return True
    if h in ("localhost",) or h.endswith((".localhost", ".local", ".internal")):
        return True
    try:
        ip = ipaddress.ip_address(h)
    except ValueError:
        return False
    return bool(ip.is_private or ip.is_loopback or ip.is_link_local
                or ip.is_reserved or ip.is_multicast or ip.is_unspecified)


def host_alive(host):
    """True, если хост отвечает из песочницы (кэш навсегда)."""
    host = (host or "").lower()
    if not host or is_private_host(host):
        return False
    with _lock:
        if host in _hosts:
            return _hosts[host]
    alive = False
    for scheme in ("https", "http"):
        try:
            with OPENER.open(Request(scheme + "://" + host + "/",
                                     headers={"User-Agent": UA},
                                     method="HEAD"), timeout=3):
                alive = True
            break
        except HTTPError:
            alive = True  # любой HTTP-ответ значит, что хост достижим
            break
        except Exception:  # noqa: BLE001 — пробуем следующую схему
            continue
    with _lock:
        _hosts[host] = alive
    return alive


class GuardedRedirect(HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        if is_private_host(urlparse(newurl).hostname):
            raise URLError("редирект на закрытый адрес заблокирован")
        return super().redirect_request(req, fp, code, msg, headers, newurl)


OPENER = build_opener(GuardedRedirect)

BLANK_PX = ("data:image/gif;base64,R0lGODlhAQABAIAAAAAAAP///yH5BAEAAAAALAAAAAABAAE"
            "AAAIBRAA7")
PLACEHOLDER = ("data:image/svg+xml," + quote(
    '<svg xmlns="http://www.w3.org/2000/svg" width="96" height="96">'
    '<rect width="96" height="96" rx="8" fill="#21262d"/>'
    '<circle cx="48" cy="36" r="17" fill="#484f58"/>'
    '<path d="M12 84c6-18 21-27 36-27s30 9 36 27" fill="#484f58"/></svg>',
    safe=""))


def http_get(url):
    parts = urlparse(url)
    if parts.scheme not in ("http", "https"):
        raise ValueError("поддерживаются только http и https")
    if is_private_host(parts.hostname):
        raise ValueError("закрытый адрес")
    req = Request(url, headers={
        "User-Agent": UA,
        "Accept": "text/html,application/xhtml+xml,application/xml;q=0.9,"
                  "text/css,*/*;q=0.8",
        "Accept-Language": "ru-RU,ru;q=0.9,en;q=0.8",
        "Accept-Encoding": "identity",
    })
    with OPENER.open(req, timeout=25) as resp:
        data = resp.read(MAX_FETCH + 1)
        return (resp.geturl(), dict(resp.headers), data,
                getattr(resp, "status", None) or resp.getcode())


def charset_of(header):
    m = re.search(r"charset=([\w-]+)", header or "", re.I)
    return m.group(1) if m else "utf-8"


# --- браузер: переписывание URL ---------------------------------------------

URL_ATTRS = {"href", "src", "action", "poster", "formaction", "background",
             "cite", "longdesc", "data-src", "data-href"}
RESOURCE_RELS = {"stylesheet", "icon", "modulepreload", "preload", "manifest",
                 "mask-icon", "apple-touch-icon", "prefetch", "preconnect",
                 "dns-prefetch"}


def map_url(base, url, resource=False):
    """Локальный URL для браузера; для мёртвого хоста — оригинал (или пиксель)."""
    raw = (url or "").strip()
    if not raw or raw.startswith(("#", "data:", "blob:", "javascript:",
                                  "mailto:", "tel:", "about:", "file:",
                                  "chrome:", "/browse?u=")):
        return url
    absu = urljoin(base, raw)
    parts = urlparse(absu)
    if parts.scheme not in ("http", "https"):
        return url
    host = parts.hostname or ""
    if is_private_host(host):
        return url
    if host_alive(host):
        return "/browse?u=" + quote(absu, safe="%")
    return BLANK_PX if resource else absu


def map_srcset(base, value):
    out = []
    for candidate in value.split(","):
        bits = candidate.split()
        if bits:
            bits[0] = map_url(base, bits[0], resource=True)
            out.append(" ".join(bits))
    return ", ".join(out)


def rewrite_css(text, base):
    def css_url(match):
        return 'url("' + map_url(base, match.group(1), resource=True) + '")'

    text = re.sub(r"(@import\s+)([\"'])(.*?)\2",
                  lambda m: m.group(1) + m.group(2)
                  + map_url(base, m.group(3), resource=True) + m.group(2),
                  text, flags=re.I)
    return re.sub(r"url\(\s*[\"']?([^\"')]+)[\"']?\s*\)", css_url, text,
                  flags=re.I)


class ProxyParser(HTMLParser):
    """Переписывает ссылки на /browse, режет недоступный CSS/JS, чинит img."""

    def __init__(self, base):
        super().__init__(convert_charrefs=False)
        self.base = base
        self.out = []
        self.assets = []
        self.drop_script = False
        self.in_style = False

    @staticmethod
    def render(tag, attrs, slash):
        parts = ["<" + tag]
        for name, value in attrs:
            if value is None:
                parts.append(" " + name)
            else:
                parts.append(" " + name + '="' + html.escape(value, quote=True)
                             + '"')
        parts.append(" />" if slash else ">")
        return "".join(parts)

    def fix_attrs(self, tag, attrs, dead_img=False):
        out = []
        onerror = False
        for name, value in attrs:
            key = (name or "").lower()
            if key == "integrity":
                continue
            if key == "onerror":
                onerror = True
            if value is not None and key in URL_ATTRS:
                value = map_url(self.base, value,
                                resource=tag not in ("a", "area", "form"))
            elif value is not None and key == "srcset":
                value = map_srcset(self.base, value)
            elif value is not None and key == "style":
                value = rewrite_css(value, self.base)
            out.append((name, value))
        if tag == "img" and not onerror:
            out.append(("onerror",
                        "this.onerror=null;this.src='" + PLACEHOLDER + "'"))
        return out

    def start(self, tag, attrs, slash):
        if self.drop_script:
            return
        low = {(k or "").lower(): v for k, v in attrs if k}
        if tag == "base":
            return
        if tag == "meta" and (low.get("http-equiv") or "").lower() == \
                "content-security-policy":
            return
        if tag == "script" and low.get("src"):
            absu = urljoin(self.base, low["src"])
            if not host_alive(urlparse(absu).hostname or ""):
                self.drop_script = True
                self.assets.append({"t": "js", "u": absu})
                return
        if tag == "link":
            rel = set((low.get("rel") or "").lower().split())
            href = low.get("href")
            if href and rel & RESOURCE_RELS:
                absu = urljoin(self.base, href)
                if not host_alive(urlparse(absu).hostname or ""):
                    if "stylesheet" in rel:
                        self.assets.append({"t": "css", "u": absu})
                    elif "modulepreload" in rel:
                        self.assets.append({"t": "js", "u": absu})
                    return
        if tag == "style":
            self.in_style = not slash
        self.out.append(self.render(tag, self.fix_attrs(tag, attrs), slash))

    def handle_starttag(self, tag, attrs):
        self.start(tag, attrs, False)

    def handle_startendtag(self, tag, attrs):
        self.start(tag, attrs, True)

    def handle_endtag(self, tag):
        if tag == "script" and self.drop_script:
            self.drop_script = False
            return
        if self.drop_script:
            return
        if tag == "style":
            self.in_style = False
        self.out.append("</" + tag + ">")

    def handle_data(self, data):
        if self.drop_script:
            return
        self.out.append(rewrite_css(data, self.base) if self.in_style else data)

    def handle_entityref(self, name):
        if not self.drop_script:
            self.out.append("&" + name + ";")

    def handle_charref(self, ref):
        if not self.drop_script:
            self.out.append("&#" + ref + ";")

    def handle_comment(self, data):
        if not self.drop_script:
            self.out.append("<!--" + data + "-->")

    def handle_decl(self, decl):
        self.out.append("<!" + decl + ">")

    def handle_pi(self, data):
        self.out.append("<?" + data + ">")

    def handle_unknown_decl(self, data):
        self.out.append("<![" + data + "]>")


RESTORE_JS = (
    "var css=A.filter(function(a){return a.t==='css'}),"
    "js=A.filter(function(a){return a.t==='js'});"
    "if(!A.length)return;"
    "function reach(u){return Promise.race(["
    "fetch(u,{mode:'no-cors',cache:'no-store'}).then(function(){return 1},"
    "function(){return 0}),"
    "new Promise(function(r){setTimeout(function(){r(0)},4000)})])}"
    "reach(css.length?css[0].u:js[0].u).then(function(ok){if(!ok)return;"
    "css.forEach(function(a){var l=document.createElement('link');"
    "l.rel='stylesheet';l.href=a.u;document.head.appendChild(l)});"
    "js.forEach(function(a){var s=document.createElement('script');"
    "s.src=a.u;s.defer=true;document.head.appendChild(s)})});"
)

FALLBACK_CSS = """
:root{--bg:#0d1117;--fg:#e6edf3;--muted:#9198a1;--border:#30363d;
--panel:#161b22;--link:#4493f8;--code:#161b22}
*{box-sizing:border-box}
html{background:var(--bg)}
body{margin:0;color:var(--fg);background:var(--bg);font:16px/1.5
-apple-system,BlinkMacSystemFont,"Segoe UI",Helvetica,Arial,sans-serif}
a{color:var(--link);text-decoration:none}
a:hover{text-decoration:underline}
p{margin:.8em 0}
h1,h2,h3,h4,h5,h6{margin:1em 0 .4em;font-weight:600;line-height:1.25}
h1,h2{border-bottom:1px solid var(--border);padding-bottom:.3em}
h1{font-size:2em}h2{font-size:1.5em}h3{font-size:1.25em}
ul,ol{padding-left:1.6em}li{margin:.25em 0}
code,pre,kbd,samp{font-family:ui-monospace,SFMono-Regular,Consolas,
"Liberation Mono",Menlo,monospace;font-size:85%}
code{background:var(--code);padding:.15em .4em;border-radius:6px}
pre{background:var(--code);border:1px solid var(--border);border-radius:6px;
padding:14px;overflow:auto;line-height:1.45}
pre code{background:none;padding:0;font-size:100%}
blockquote{margin:.8em 0;padding:0 1em;color:var(--muted);
border-left:.25em solid var(--border)}
table{border-collapse:collapse;margin:1em 0;max-width:100%;display:block;
overflow:auto}
th,td{border:1px solid var(--border);padding:6px 13px}
th{background:var(--panel);font-weight:600}
tr:nth-child(2n){background:#161b2266}
hr{border:0;border-top:1px solid var(--border);margin:24px 0}
img{max-width:100%;height:auto}
input,textarea,select,button{font:inherit;background:var(--panel);
color:var(--fg);border:1px solid var(--border);border-radius:6px;
padding:6px 12px}
button,input[type=submit]{background:#238636;border-color:#2ea043;color:#fff;
cursor:pointer}
header,nav,.AppHeader,.AppHeader-globalBar,.AppHeader-localBar{
background:var(--panel)!important;border-bottom:1px solid var(--border)}
.container,.container-lg,.container-md,.container-sm,
main,#repo-content-pjax-container,.repository-content{
max-width:1280px;margin:0 auto;padding:16px 24px}
.markdown-body>:first-child{margin-top:0}
.Label,.IssueLabel,span[class*="Label"]{display:inline-block;padding:0 8px;
font-size:12px;font-weight:500;line-height:22px;border-radius:2em;
background:#1f6feb26;color:#58a6ff;border:1px solid #1f6feb59}
.Box,.Box-row,.js-navigation-item,[class*="react-directory"]{
background:var(--panel);border:1px solid var(--border);border-radius:6px}
.js-navigation-item:hover,.Box-row:hover{background:#1f6feb1a}
footer{color:var(--muted);border-top:1px solid var(--border);
margin-top:32px;padding:24px}
small,.color-fg-muted,.text-small,.color-muted{color:var(--muted)}
::selection{background:#1f6feb55}
"""

IMAGE_EXT = {".png", ".jpg", ".jpeg", ".gif", ".webp", ".svg", ".ico",
             ".avif", ".bmp"}


def rewrite_html(text, base):
    m = re.search(r"<base\b[^>]*\bhref\s*=\s*[\"']([^\"']+)[\"']", text, re.I)
    if m:
        base = urljoin(base, m.group(1))
    text = re.sub(r"<base\b[^>]*>", "", text, count=1, flags=re.I)
    hosts = {(urlparse(base).hostname or "").lower()}
    for mm in re.finditer(r"(?:https?:)?//([A-Za-z0-9](?:[A-Za-z0-9.-]*"
                          r"[A-Za-z0-9])?)", text):
        hosts.add(mm.group(1).lower())
    hosts = [h for h in hosts if h and not is_private_host(h)]
    list(PROBE.map(host_alive, hosts))
    parser = ProxyParser(base)
    parser.feed(text)
    parser.close()
    out = "".join(parser.out)
    style = '<style id="mini-css">' + FALLBACK_CSS + "</style>"
    idx = out.lower().find("</head>")
    out = out[:idx] + style + out[idx:] if idx >= 0 else style + out
    if parser.assets:
        blob = json.dumps(parser.assets, separators=(",", ":")) \
            .replace("<", "\\u003c")
        snippet = "<script>(function(){var A=" + blob + ";" + RESTORE_JS \
            + "})()</script>"
        jdx = out.lower().find("</body>")
        out = out[:jdx] + snippet + out[jdx:] if jdx >= 0 else out + snippet
    return out


def synthetic(url, message):
    """Ответ, когда сайт или его ресурс недоступны из песочницы."""
    path = urlparse(url).path
    ext = os.path.splitext(path)[1].lower()
    if ext in IMAGE_EXT:
        return 200, "image/svg+xml", PLACEHOLDER.encode()
    if ext == ".css":
        return 200, "text/css; charset=utf-8", \
            "/* ресурс недоступен из песочницы */".encode()
    if ext in (".js", ".mjs"):
        return 200, "text/javascript; charset=utf-8", \
            "/* ресурс недоступен из песочницы */".encode()
    page = ("<!doctype html><html lang=\"ru\"><head><meta charset=\"utf-8\">"
            "<title>Сайт недоступен</title><style>" + FALLBACK_CSS
            + "</style></head><body><main><h1>Сайт недоступен</h1><p>"
            + html.escape(message) + "</p><p class=\"color-fg-muted\">"
            + html.escape(url) + "</p><p><a href=\"/net\">← К адресной "
            "строке</a> · <a href=\"/\">К панели</a></p></main></body></html>")
    return 200, "text/html; charset=utf-8", page.encode()


def browse(url):
    try:
        final, headers, data, code = http_get(url)
    except HTTPError as exc:
        try:
            data = exc.read(MAX_FETCH + 1)
        except Exception:  # noqa: BLE001
            data = b""
        final, headers, code = url, dict(exc.headers or {}), exc.code
    except Exception as exc:  # noqa: BLE001
        return synthetic(url, str(exc))
    encoding = (headers.get("Content-Encoding") or "").lower()
    if encoding == "gzip":
        try:
            data = gzip.decompress(data)
        except Exception:  # noqa: BLE001
            return synthetic(url, "не удалось распаковать ответ")
    elif encoding not in ("", "identity"):
        return synthetic(url, "неподдерживаемое сжатие: " + encoding)
    ctype = (headers.get("Content-Type") or "").split(";")[0].strip().lower()
    if not data:
        return code, ctype or "text/plain; charset=utf-8", data
    if ctype in ("text/html", "application/xhtml+xml"):
        text = data.decode(charset_of(headers.get("Content-Type")), "replace")
        return code, "text/html; charset=utf-8", \
            rewrite_html(text, final).encode("utf-8")
    if ctype == "text/css":
        text = data.decode(charset_of(headers.get("Content-Type")), "replace")
        return code, "text/css; charset=utf-8", \
            rewrite_css(text, final).encode("utf-8")
    return code, ctype or "application/octet-stream", data


# --- страницы ---------------------------------------------------------------

CSS = """
:root{--bg:#141414;--panel:#1e1e1e;--line:#2d2d2d;--ink:#e8e8e8;--mut:#9a9a9a;
--blue:#9ed2ff;--ok:#83eaba;--bad:#ff8d97;--warn:#ffd479;--edge:#33516e}
*{box-sizing:border-box}
body{margin:0;background:var(--bg);color:var(--ink);
font:15px/1.45 system-ui,-apple-system,"Segoe UI",sans-serif}
header{display:flex;gap:12px;align-items:center;flex-wrap:wrap;
padding:13px 20px;background:var(--panel);border-bottom:1px solid var(--line);
position:sticky;top:0;z-index:2}
h1{font-size:17px;margin:0;font-weight:650}
h2{font-size:13px;margin:0 0 10px;letter-spacing:.05em;text-transform:uppercase;
color:var(--mut);font-weight:600}
a{color:var(--blue);text-decoration:none}
a:hover{text-decoration:underline}
main{max-width:1140px;margin:0 auto;padding:18px 20px 48px;
display:grid;gap:16px}
section{background:var(--panel);border:1px solid var(--line);
border-radius:10px;padding:14px 16px;overflow-x:auto}
.pill{padding:3px 11px;border-radius:999px;font-size:13px;background:#263f5b;
color:var(--blue);white-space:nowrap}
.pill.p-ok{background:#153b32;color:var(--ok)}
.pill.p-warn{background:#4a3a1a;color:var(--warn)}
table{width:100%;border-collapse:collapse;font-size:14px}
td,th{padding:7px 8px;text-align:left;border-top:1px solid var(--line);
vertical-align:top}
tbody tr:first-child td{border-top:0}
.mono{font-family:ui-monospace,Consolas,monospace;font-size:13px}
.mut{color:var(--mut)}
.st{white-space:nowrap;font-weight:600}
.ok{color:var(--ok)}.bad{color:var(--bad)}.warn{color:var(--warn)}.idle{color:var(--mut)}
button{background:#263f5b;color:var(--blue);border:1px solid var(--edge);
border-radius:8px;padding:6px 15px;font:inherit;cursor:pointer}
button:hover{background:#2f5a80}
button:disabled{opacity:.5;cursor:wait}
#upd{font-size:12.5px;color:var(--mut);margin-left:auto}
pre{margin:0;white-space:pre-wrap;word-break:break-word;font-size:13.5px;
font-family:ui-monospace,Consolas,monospace}
.crumb{display:flex;gap:8px;flex-wrap:wrap;font-size:14px;margin-bottom:4px}
.size{color:var(--mut);font-size:12.5px}
"""

HEADER = """
<header>
  <h1>Testiii · панель</h1>
  <span class="pill" id="branch">…</span>
  <span class="pill" id="dirty">…</span>
  <span id="upd"></span>
  <button id="go">Обновить</button>
  <a href="/net">🌐 Сайты</a>
  <a href="/files">Файлы</a>
</header>
"""

SCRIPT = """
<script>
const SL='JavaScript1111/Testiii';
const $=id=>document.getElementById(id);
function esc(s){return String(s==null?'':s).replace(/[&<>"']/g,
 c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;'}[c]));}
function runState(r){
  if(r.status!=='completed') return ['⏳ '+esc(r.status),'warn'];
  const map={success:['✅ успех','ok'],failure:['❌ ошибка','bad'],
   cancelled:['🚫 отменено','idle'],timed_out:['⏱ таймаут','bad'],
   action_required:['⚠️ нужно действие','warn'],
   startup_failure:['❌ сбой запуска','bad'],skipped:['⏭ пропущено','idle'],
   neutral:['—','idle']};
  return map[r.conclusion]||[esc(r.conclusion||'—'),'warn'];
}
function prState(s){
  return s==='OPEN'?['🟢 открыт','ok']:s==='MERGED'?['🟣 слит','warn']
   :['⚪ закрыт','idle'];
}
async function load(){
  const btn=$('go'); btn.disabled=true; $('upd').textContent='обновление…';
  try{
    const d=await (await fetch('/api/status',{cache:'no-store'})).json();
    $('branch').textContent=d.git.branch;
    const n=d.git.dirty;
    $('dirty').textContent=n?('⚠ не закоммичено: '+n):'✔ дерево чистое';
    $('dirty').className='pill '+(n?'p-warn':'p-ok');
    $('commits').innerHTML=(d.git.commits||[]).map(c=>
      '<tr><td class="mono"><a target="_blank" rel="noopener" href="https://github.com/'
      +SL+'/commit/'+c.h+'">'+c.h+'</a></td><td>'+esc(c.s)
      +'</td><td class="mut">'+esc(c.d)+'</td></tr>').join('')
      ||'<tr><td colspan="3" class="mut">нет коммитов</td></tr>';
    if(d.runs&&d.runs.error){
      $('runs').innerHTML='<tr><td class="bad">gh: '+esc(d.runs.error)+'</td></tr>';
    }else{
      $('runs').innerHTML=(d.runs||[]).map(r=>{const[t,c]=runState(r);
        return '<tr><td class="st '+c+'">'+t+'</td><td>'+esc(r.displayTitle||r.name)
        +'<div class="mut">'+esc(r.name)+'</div></td><td class="mut">'
        +esc(r.headBranch||'')+'</td><td class="mut">'+esc(r.event||'')
        +'</td><td class="mut">'+esc((r.createdAt||'').replace('T',' ').slice(0,16))
        +'</td><td><a target="_blank" rel="noopener" href="https://github.com/'+SL
        +'/actions/runs/'+r.databaseId+'">запуск</a></td></tr>';}).join('')
        ||'<tr><td colspan="6" class="mut">запусков нет</td></tr>';
    }
    if(d.prs&&d.prs.error){
      $('prs').innerHTML='<tr><td class="bad">gh: '+esc(d.prs.error)+'</td></tr>';
    }else{
      $('prs').innerHTML=(d.prs||[]).map(p=>{const[t,c]=prState(p.state);
        return '<tr><td class="mono"><a target="_blank" rel="noopener" href="https://github.com/'
        +SL+'/pull/'+p.number+'">#'+p.number+'</a></td><td>'+esc(p.title)
        +'</td><td class="st '+c+'">'+t+'</td><td class="mut">'
        +esc(p.headRefName||'')+'</td><td class="mut">'
        +esc((p.updatedAt||'').replace('T',' ').slice(0,16))+'</td></tr>';}).join('')
        ||'<tr><td colspan="5" class="mut">PR нет</td></tr>';
    }
    $('upd').textContent='обновлено в '+d.at;
  }catch(e){$('upd').textContent='ошибка обновления: '+e;}
  btn.disabled=false;
}
$('go').onclick=load;
setInterval(load,10000);
load();
</script>
"""

DASH = ("<!doctype html><html lang=\"ru\"><head><meta charset=\"utf-8\">"
        "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
        "<title>Testiii · панель</title><style>" + CSS + "</style></head>"
        + HEADER + """
<main>
  <section><h2>CI — сборка и тесты</h2>
    <table><tbody id="runs"></tbody></table></section>
  <section><h2>Pull request</h2>
    <table><tbody id="prs"></tbody></table></section>
  <section><h2>Последние коммиты</h2>
    <table><tbody id="commits"></tbody></table></section>
</main>
""" + SCRIPT + "</html>")

NET = ("<!doctype html><html lang=\"ru\"><head><meta charset=\"utf-8\">"
       "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
       "<title>Testiii · сайты</title><style>" + CSS + """
body{display:flex;flex-direction:column;height:100vh;overflow:hidden}
.bar{display:flex;gap:10px;align-items:center;padding:10px 14px;
background:var(--panel);border-bottom:1px solid var(--line);
position:static;flex-wrap:nowrap}
.bar input{flex:1;min-width:120px;background:#141414;color:var(--ink);
border:1px solid var(--edge);border-radius:8px;padding:7px 12px;
font:14px ui-monospace,Consolas,monospace}
.bar .mut{font-size:12px;white-space:nowrap;overflow:hidden;
text-overflow:ellipsis;max-width:340px}
#f{flex:1;border:0;width:100%;background:#0d1117}
</style></head><body>
<header class="bar">
  <a href="/">← Панель</a>
  <form id="go" style="display:flex;flex:1;gap:8px">
    <input id="addr" spellcheck="false"
      value="https://github.com/JavaScript1111/Testiii">
    <button>Открыть</button>
  </form>
  <a href="#" id="newtab">Вкладкой</a>
  <span class="mut">страницы идут через песочницу; если CDN сайта
недоступен, включается встроенный стиль</span>
</header>
<iframe id="f" name="f"
  src="/browse?u=https%3A%2F%2Fgithub.com%2FJavaScript1111%2FTestiii"></iframe>
<script>
var f=document.getElementById('f'),a=document.getElementById('addr');
document.getElementById('go').onsubmit=function(e){e.preventDefault();go();};
function go(){var v=a.value.trim();
if(!/^https?:\\/\\//i.test(v))v='https://'+v;
f.src='/browse?u='+encodeURIComponent(v);}
document.getElementById('newtab').onclick=function(e){
e.preventDefault();window.open(f.src,'_blank');};
setInterval(function(){try{
var m=/[?&]u=([^&]+)/.exec(f.contentWindow.location.href);
if(m){var u=decodeURIComponent(m[1]);if(u!==a.value)a.value=u;}
}catch(e){}},800);
</script></body></html>""")


def human(size):
    if size < 1024:
        return f"{size} Б"
    if size < 1048576:
        return f"{size / 1024:.1f} КБ"
    return f"{size / 1048576:.1f} МБ"


def page(title, body):
    return ("<!doctype html><html lang=\"ru\"><head><meta charset=\"utf-8\">"
            "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
            "<title>" + html.escape(title) + "</title><style>" + CSS
            + "</style></head>" + body + "</html>")


def safe_target(rel):
    target = (ROOT / rel).resolve() if rel else ROOT
    try:
        inside = target.relative_to(ROOT)
    except ValueError:
        return None
    if ".git" in inside.parts:
        return None
    return target, inside


def files_page(rel):
    got = safe_target(rel)
    if not got:
        return 403, page("Testiii · отказ", HEADER.replace('id="branch">…',
                         'id="branch">доступ закрыт').replace('id="dirty">…', '')
                         + '<main><section><h2>403</h2><p class="mut">'
                           'Путь вне репозитория или внутри .git.</p>'
                           '<p><a href="/files">К корню</a> · <a href="/">К панели</a>'
                           '</p></section></main></html>')
    target, inside = got
    rel_posix = inside.as_posix()
    if rel_posix == ".":
        rel_posix = ""
    head = ('<header><h1>Testiii · файлы</h1>'
            '<a href="/">← Панель</a>'
            '<a href="/net">🌐 Сайты</a>'
            '<span class="mut" style="margin-left:auto">python3 webui.py</span>'
            '</header><main><section>')
    if not target.exists():
        return 404, page("Testiii · нет файла", head
                         + '<h2>404</h2><p class="mut">Нет такого пути.</p>'
                           '<p><a href="/files">К корню</a></p></section></main></html>')
    if target.is_dir():
        parent = str(Path(rel_posix).parent) if rel_posix else ""
        if parent == ".":
            parent = ""
        crumb = ['<a href="/files">корень</a>']
        acc = ""
        for part in [p for p in rel_posix.split("/") if p]:
            acc = f"{acc}/{part}" if acc else part
            crumb.append(f'<a href="/files?path={quote(acc)}">{html.escape(part)}</a>')
        rows = []
        if parent or rel_posix:
            rows.append(f'<tr><td colspan="2"><a href="/files?path={quote(parent)}">'
                        "⬅ вверх</a></td></tr>")
        try:
            entries = sorted((p for p in target.iterdir() if p.name != ".git"),
                             key=lambda p: (p.is_file(), p.name.lower()))
        except PermissionError:
            entries = []
        for entry in entries:
            name = html.escape(entry.name)
            link = quote(f"{rel_posix}/{entry.name}" if rel_posix else entry.name)
            if entry.is_dir():
                rows.append(f'<tr><td>📁 <a href="/files?path={link}">{name}/</a>'
                            '</td><td class="size"></td></tr>')
            else:
                try:
                    size = human(entry.stat().st_size)
                except OSError:
                    size = "?"
                rows.append(f'<tr><td>📄 <a href="/files?path={link}">{name}</a>'
                            f'</td><td class="size">{size}</td></tr>')
        body = (head + '<div class="crumb">' + " / ".join(crumb) + "</div>"
                + "<table><tbody>" + "".join(rows)
                + '</tbody></table><p class="mut">Файлы читаются из рабочего '
                  'дерева ветки.</p></section></main></html>')
        return 200, page("Testiii · файлы", body)
    try:
        raw = target.read_bytes()
    except OSError as exc:
        return 404, page("Testiii · ошибка", head + "<h2>Ошибка</h2><p class=mut>"
                         + html.escape(str(exc)) + "</p></section></main></html>")
    total = len(raw)
    shown = raw[:MAX_VIEW]
    truncated = total > MAX_VIEW
    binary = b"\0" in shown[:8192]
    parent = str(Path(rel_posix).parent) if rel_posix else ""
    if parent == ".":
        parent = ""
    if binary:
        content = f"Двоичный файл, {human(total)}. Просмотр не показывается."
    else:
        content = shown.decode("utf-8", errors="replace")
        if truncated:
            content += f"\n… обрезано, показано {human(MAX_VIEW)} из {human(total)}"
    body = (head + f'<div class="crumb"><a href="/files?path={quote(parent)}">'
            '⬅ каталог</a> <span class="mut">' + html.escape(rel_posix)
            + f'</span> <span class="size">{human(total)}</span></div><pre>'
            + html.escape(content) + "</pre></section></main></html>")
    return 200, page(f"Testiii · {target.name}", body)


def payload(code, text):
    return code, "text/plain; charset=utf-8", text.encode("utf-8")


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *_args):
        pass

    def _send(self, code, ctype, body, cache="no-store"):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", cache)
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):  # noqa: N802 — имя базового класса
        try:
            url = urlparse(self.path)
            if url.path == "/":
                self._send(200, "text/html; charset=utf-8", DASH.encode("utf-8"))
            elif url.path == "/api/status":
                body = json.dumps(status(), ensure_ascii=False).encode("utf-8")
                self._send(200, "application/json; charset=utf-8", body)
            elif url.path == "/files":
                rel = parse_qs(url.query).get("path", [""])[0]
                code, text = files_page(rel)
                self._send(code, "text/html; charset=utf-8", text.encode("utf-8"))
            elif url.path == "/net":
                self._send(200, "text/html; charset=utf-8", NET.encode("utf-8"))
            elif url.path == "/browse":
                target = parse_qs(url.query).get("u", [""])[0]
                if not target:
                    code, text = payload(400, "нет параметра u")
                    self._send(code, "text/plain; charset=utf-8", text)
                    return
                code, ctype, body = browse(target)
                cache = "no-store" if ctype.startswith("text/html") \
                    else "private, max-age=300"
                self._send(code, ctype, body, cache)
            else:
                code, ctype, body = payload(404, "не найдено")
                self._send(code, ctype, body)
        except BrokenPipeError:
            pass
        except Exception as exc:  # noqa: BLE001 — ответ вместо падения сервера
            code, ctype, body = payload(500, f"ошибка: {exc}")
            self._send(code, ctype, body)


if __name__ == "__main__":
    server = ThreadingHTTPServer(("0.0.0.0", PORT), Handler)
    print(f"webui: http://0.0.0.0:{PORT}/", flush=True)
    server.serve_forever()
