#!/usr/bin/env python3
"""Serve sim/web without caching; optionally relay OpenAI requests locally.
Usage: python3 sim/serve.py [port]
Optional: OPENAI_API_KEY and OPENAI_MODEL (defaults to gpt-4o-mini).
With a key configured the server listens only on 127.0.0.1.
"""
import functools
import http.server
import json
import os
import sys
import urllib.error
import urllib.request

OPENAI_URL = "https://api.openai.com/v1/chat/completions"
MAX_BODY = 16384
MAX_REPLY = 32768


class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        return None


def request_openai(key, model, messages):
    payload = json.dumps({
        "model": model,
        "messages": messages,
        "max_completion_tokens": 200,
        "stream": False,
        "store": False,
    }).encode()
    req = urllib.request.Request(
        OPENAI_URL, data=payload, method="POST",
        headers={"Authorization": "Bearer " + key, "Content-Type": "application/json"},
    )
    try:
        with urllib.request.build_opener(NoRedirect()).open(req, timeout=30) as resp:
            raw = resp.read(MAX_REPLY + 1)
        if len(raw) > MAX_REPLY:
            return 502, {"error": "Ответ OpenAI слишком большой"}
        data = json.loads(raw)
        reply = data["choices"][0]["message"]["content"]
        if not isinstance(reply, str) or not reply.strip():
            return 502, {"error": "Пустой ответ OpenAI"}
        return 200, {"choices": [{"message": {"content": reply}}]}
    except urllib.error.HTTPError as error:
        # Never forward upstream diagnostics or credentials to the browser.
        code = error.code
        error.close()
        return (code if 400 <= code <= 599 else 502), {"error": "OpenAI отклонил запрос"}
    except (OSError, ValueError, TypeError, KeyError, IndexError):
        return 502, {"error": "Не удалось получить ответ от OpenAI"}


def valid_messages(data):
    if not isinstance(data, dict):
        return None
    messages = data.get("messages")
    if not isinstance(messages, list) or len(messages) not in (2, 4, 6):
        return None
    for i, message in enumerate(messages):
        role = "system" if i == 0 else "user" if i % 2 else "assistant"
        if not isinstance(message, dict) or message.get("role") != role:
            return None
        text = message.get("content")
        if not isinstance(text, str) or not text.strip() or len(text) > 1024:
            return None
    return [{"role": m["role"], "content": m["content"]} for m in messages]


class NoCache(http.server.SimpleHTTPRequestHandler):
    def end_headers(self):
        self.send_header("Cache-Control", "no-store")
        super().end_headers()

    def send_json(self, code, data):
        body = json.dumps(data, ensure_ascii=False).encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def local_origin(self, require_origin=False):
        port = self.server.server_port
        host = self.headers.get("Host", "")
        if host not in (f"127.0.0.1:{port}", f"localhost:{port}"):
            return False
        origin = self.headers.get("Origin")
        return origin == "http://" + host if require_origin or origin else True

    def do_GET(self):
        if self.path != "/api/openai/status":
            return super().do_GET()
        if not self.local_origin():
            return self.send_json(403, {"error": "Только локальный симулятор"})
        self.send_json(200, {"configured": bool(self.server.openai_key)})

    def do_POST(self):
        if self.path != "/api/openai/chat/completions":
            return self.send_json(404, {"error": "Неизвестный маршрут"})
        if not self.local_origin(require_origin=True):
            return self.send_json(403, {"error": "Только локальный симулятор"})
        if not self.server.openai_key:
            return self.send_json(503, {"error": "OPENAI_API_KEY не задан"})
        if self.headers.get_content_type() != "application/json":
            return self.send_json(415, {"error": "Нужен JSON"})
        try:
            n = int(self.headers.get("Content-Length", "0"))
        except ValueError:
            n = 0
        if n <= 0 or n > MAX_BODY:
            return self.send_json(413, {"error": "Недопустимый размер запроса"})
        try:
            messages = valid_messages(json.loads(self.rfile.read(n)))
        except (ValueError, UnicodeError):
            messages = None
        if messages is None:
            return self.send_json(400, {"error": "Некорректные сообщения"})
        code, result = request_openai(self.server.openai_key, self.server.openai_model, messages)
        self.send_json(code, result)


def make_server(port, key="", model="gpt-4o-mini"):
    root = os.path.join(os.path.dirname(os.path.abspath(__file__)), "web")
    # Keep the existing LAN simulator behavior when no OpenAI secret is configured.
    bind = "127.0.0.1" if key else ""
    server = http.server.ThreadingHTTPServer((bind, port), functools.partial(NoCache, directory=root))
    server.openai_key = key
    server.openai_model = model
    return server


if __name__ == "__main__":
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 8466
    key = os.environ.get("OPENAI_API_KEY", "").strip()
    model = os.environ.get("OPENAI_MODEL", "").strip() or "gpt-4o-mini"
    with make_server(port, key, model) as server:
        server.serve_forever()
