"""Local relay contracts; use only mock HTTP and dummy credentials."""
import http.client
import json
import pathlib
import sys
import threading
import unittest
from unittest.mock import patch

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / "sim"))
import serve

MESSAGES = [{"role": "system", "content": "Ты Пип"}, {"role": "user", "content": "Привет"}]


class RelayTest(unittest.TestCase):
    def setUp(self):
        self.server = serve.make_server(0, "fake-key", "gpt-4o-mini")
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()
        self.host = f"127.0.0.1:{self.server.server_port}"

    def tearDown(self):
        self.server.shutdown()
        self.server.server_close()
        self.thread.join()

    def send(self, method, path, body=None, origin=None, host=None):
        headers = {"Host": host or self.host}
        if origin is not None:
            headers["Origin"] = origin
        if body is not None:
            headers["Content-Type"] = "application/json"
            body = json.dumps(body).encode()
        with_conn = http.client.HTTPConnection("127.0.0.1", self.server.server_port, timeout=3)
        try:
            with_conn.request(method, path, body=body, headers=headers)
            res = with_conn.getresponse()
            return res.status, json.loads(res.read())
        finally:
            with_conn.close()

    def test_status(self):
        self.assertEqual(self.send("GET", "/api/openai/status"), (200, {"configured": True}))
        self.assertEqual(self.send("GET", "/api/openai/status", host="untrusted.invalid")[0], 403)

    def test_post_access_and_validation(self):
        path = "/api/openai/chat/completions"
        origin = "http://" + self.host
        with patch.object(serve, "request_openai", return_value=(200, {"choices": [{"message": {"content": "Привет!"}}]})) as call:
            self.assertEqual(self.send("POST", path, {"messages": MESSAGES})[0], 403)
            self.assertEqual(self.send("POST", path, {"messages": MESSAGES}, "https://other.invalid")[0], 403)
            self.assertEqual(self.send("POST", path, {"messages": [{"role": "user", "content": "x"}]}, origin)[0], 400)
            call.assert_not_called()
            self.assertEqual(self.send("POST", path, {"messages": MESSAGES, "model": "untrusted"}, origin)[0], 200)
            call.assert_called_once_with("fake-key", "gpt-4o-mini", MESSAGES)
            self.server.openai_key = ""
            self.assertEqual(self.send("POST", path, {"messages": MESSAGES}, origin)[0], 503)

    def test_upstream_request(self):
        with patch.object(serve.urllib.request, "build_opener") as build:
            res = build.return_value.open.return_value.__enter__.return_value
            res.read.return_value = b'{"choices":[{"message":{"content":"hi"}}]}'
            code, data = serve.request_openai("fake-key", "gpt-4o-mini", MESSAGES)
            self.assertEqual((code, data), (200, {"choices": [{"message": {"content": "hi"}}]}))
            req = build.return_value.open.call_args.args[0]
            self.assertEqual(req.full_url, serve.OPENAI_URL)
            self.assertEqual(req.get_header("Authorization"), "Bearer fake-key")
            payload = json.loads(req.data)
            self.assertEqual(payload["model"], "gpt-4o-mini")
            self.assertEqual(payload["messages"], MESSAGES)
            self.assertEqual(payload["max_completion_tokens"], 200)
            self.assertFalse(payload["stream"])
            self.assertFalse(payload["store"])
            self.assertNotIn("thinking", payload)
            self.assertIsInstance(build.call_args.args[0], serve.NoRedirect)
            res.read.return_value = b"invalid"
            self.assertEqual(serve.request_openai("fake-key", "gpt-4o-mini", MESSAGES)[0], 502)


if __name__ == "__main__":
    unittest.main()
