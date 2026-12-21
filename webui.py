#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Локальная веб-панель репозитория: ветка, коммиты, CI, PR и файлы.

Веб-GitHub грузится медленно и не даёт привычного управления: python3
webui.py поднимает панель на 0.0.0.0:8080. git и gh опрашиваются с кэшем
8 секунд, страница обновляется сама каждые 10 секунд.
"""
import html
import json
import os
import subprocess
import threading
import time
from concurrent.futures import ThreadPoolExecutor
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, quote, urlparse

ROOT = Path(__file__).resolve().parent
SLUG = "JavaScript1111/Testiii"
PORT = int(os.environ.get("WEBUI_PORT", "8080"))
TTL = 8.0
MAX_VIEW = 400_000

_lock = threading.Lock()
_cache = {}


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
        content = (f"Двоичный файл, {human(total)}. Просмотр не показывается.")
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

    def _send(self, code, ctype, body):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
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
