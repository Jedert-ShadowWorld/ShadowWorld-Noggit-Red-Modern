"""CTest integration of the MCP stdio server with the production Qt transport."""

import base64
from contextlib import contextmanager
import json
from pathlib import Path
import socket
import struct
import subprocess
import sys
import tempfile
import unittest
import uuid
from urllib.error import HTTPError, URLError
from urllib.parse import urlencode, urlsplit
from urllib.request import build_opener, ProxyHandler, Request
import time


FIXTURE = Path(sys.argv.pop(1)).resolve()
SERVER = Path(__file__).resolve().parents[1] / "tools/mapping-mcp/server.py"


def raw_call(session, tool, **overrides):
    req = {"id": str(uuid.uuid4()), "tool": tool, "arguments": {},
           "token": session["token"], "mapSession": session["mapSession"], **overrides}
    with socket.create_connection((session["host"], session["port"]), timeout=3) as sock:
        sock.sendall(json.dumps(req).encode() + b"\n")
        with sock.makefile("rb") as stream:
            line = stream.readline()
            if tool != "quit_fixture":
                return json.loads(line)


@contextmanager
def editor(path):
    with subprocess.Popen([FIXTURE, path], stdout=subprocess.PIPE) as proc:
        try:
            if proc.stdout.readline().strip() != b"ready":
                raise RuntimeError("Qt fixture failed to start")
            session = json.loads(path.read_text(encoding="utf-8"))
            yield session
            raw_call(session, "quit_fixture")
            if proc.wait(timeout=3) != 0 or path.exists():
                raise RuntimeError("Qt fixture did not close its session")
        finally:
            if proc.poll() is None:
                proc.kill()


@contextmanager
def mcp(path, role="inspect"):
    with subprocess.Popen([sys.executable, "-B", SERVER, "--session", path, "--role", role],
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, encoding="utf-8") as proc:
        def request(method, params, req_id=1):
            message = {"jsonrpc": "2.0", "method": method, "params": params}
            if req_id is not None:
                message["id"] = req_id
            proc.stdin.write(json.dumps(message) + "\n")
            proc.stdin.flush()
            if req_id is not None:
                reply = json.loads(proc.stdout.readline())
                if reply.get("id") != req_id:
                    raise RuntimeError("Unexpected MCP reply ID")
                return reply["result"]

        try:
            request("initialize", {"protocolVersion": "2025-11-25", "capabilities": {},
                                   "clientInfo": {"name": "qt-integration", "version": "1"}})
            request("notifications/initialized", {}, None)
            yield request
        finally:
            proc.stdin.close()
            if proc.wait(timeout=3) != 0:
                raise RuntimeError("MCP server did not shut down cleanly")


class MappingEndpointTests(unittest.TestCase):
    def test_browser_control_url(self):
        http = build_opener(ProxyHandler({}))
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "session.json"
            with editor(path), mcp(path, "camera") as request:
                def tool_url(name):
                    return request("tools/call", {"name": name})["structuredContent"]["url"]

                readonly = tool_url("browser_view")
                control = tool_url("browser_camera_view")
                side = tool_url("browser_side_view")
                with http.open(side, timeout=3) as page:
                    self.assertIn(b'data-side="on"', page.read())
                with http.open(side + "frame", timeout=3) as frame:
                    side_id = frame.headers["X-Noggit-View"]
                    self.assertEqual(frame.headers["X-Noggit-Map"], "Side")
                side_origin = "http://" + urlsplit(side).netloc
                for action in ("select", "right"):
                    cmd = urlencode({"command": json.dumps({"action": action, "view_id": side_id, "u": .5, "v": .5})})
                    with http.open(Request(side + "camera?" + cmd, method="POST", headers={"Origin": side_origin}), timeout=3) as result:
                        if action == "select":
                            self.assertEqual(json.load(result)["model"]["uid"], 42)
                self.assertNotEqual(readonly, control)
                with http.open(control, timeout=3) as page:
                    self.assertIn(b'<html lang="ru" data-navigation="on">', page.read())
                with http.open(readonly, timeout=3) as page:
                    self.assertIn(b'<html lang="ru" data-navigation="off">', page.read())
                origin = "http://" + urlsplit(control).netloc
                query = urlencode({"command": json.dumps({"view_id": "a" * 64, "action": "left"})})
                def gesture(url, origin):
                    return Request(url + "camera?" + query, method="POST", headers={"Origin": origin})

                for url, sender, code in [(readonly, origin, 405), (control, "http://elsewhere.test", 403)]:
                    with self.assertRaises(HTTPError) as error:
                        http.open(gesture(url, sender), timeout=3)
                    self.assertEqual(error.exception.code, code)
                with http.open(gesture(control, origin), timeout=3) as reply:
                    self.assertEqual(json.load(reply)["action"], "left")
                with self.assertRaises(HTTPError) as stale:
                    http.open(gesture(control, origin), timeout=3)
                self.assertEqual(stale.exception.code, 409)

    def test_browser_live_view_and_terrain_pick(self):
        http = build_opener(ProxyHandler({}))
        with tempfile.TemporaryDirectory() as temp:
            descriptor = Path(temp) / "session.json"
            with editor(descriptor) as session, mcp(descriptor) as request:
                def viewer():
                    return request("tools/call", {"name": "browser_view"})["structuredContent"]["url"]

                url = viewer()
                self.assertEqual(viewer(), url)
                self.assertEqual(urlsplit(url).hostname, "127.0.0.1")
                with http.open(url, timeout=3) as page:
                    self.assertIn(b'id="frame"', page.read())
                    self.assertEqual(page.headers["Cache-Control"], "no-store")
                with http.open(url + "frame", timeout=3) as frame:
                    view = frame.headers["X-Noggit-View"]
                    body = frame.read()
                    self.assertEqual(frame.headers["X-Noggit-Map"], "Test%20Map")
                    self.assertEqual(frame.headers.get_content_type(), "image/jpeg")
                    self.assertTrue(body.startswith(b"\xff\xd8"))
                query = urlencode({"u": .25, "v": .75, "view_id": view})
                with http.open(url + "pick?" + query, timeout=3) as hit:
                    self.assertEqual(json.load(hit)["position"], [.25, 12, .75])
                raw_call(session, "rotate_camera")
                with self.assertRaises(HTTPError) as stale:
                    http.open(url + "pick?" + query, timeout=3)
                self.assertEqual(stale.exception.code, 409)
                time.sleep(.2)
                with http.open(url + "frame", timeout=3) as frame:
                    self.assertNotEqual(frame.headers["X-Noggit-View"], view)
                    self.assertNotEqual(frame.read(), body)
                for target, status in [(Request(url, method="POST"), 405),
                                       (Request(url, headers={"Host": "other.test"}), 403),
                                       (url + "place_model", 404),
                                       (url + "pick?u=-1&v=0&view_id=" + view, 400)]:
                    with self.assertRaises(HTTPError) as error:
                        http.open(target, timeout=3)
                    self.assertEqual(error.exception.code, status)
                raw_call(session, "stop_browser")
                with self.assertRaises(URLError):
                    http.open(url + "frame", timeout=3)
                self.assertNotEqual(viewer(), url)

    def test_authenticated_dispatch_render_and_rotation(self):
        with tempfile.TemporaryDirectory() as temp:
            descriptor = Path(temp) / ".noggit" / "session.json"
            with mcp(descriptor) as request:
                names = {row["name"] for row in request("tools/list", {})["tools"]}
                self.assertIn("render_view", names)
                self.assertNotIn("place_model", names)
                with editor(descriptor) as first:
                    first_id = str(uuid.uuid4())
                    self.assertFalse(raw_call(first, "map_info", token="stale", id=first_id)["ok"])
                    self.assertFalse(raw_call(first, "map_info", mapSession="stale", id=first_id)["ok"])
                    self.assertEqual(raw_call(first, "map_info", id=first_id)["result"], {"calls": 1})
                    self.assertFalse(raw_call(first, "map_info", id=first_id)["ok"])
                    self.assertEqual(request("tools/call", {"name": "map_info"})["structuredContent"], {"calls": 2})
                    result = request("tools/call", {"name": "render_view", "arguments": {"max_size": 320}})
                    image, metadata = result["content"]
                    self.assertEqual((image["type"], image["mimeType"]), ("image", "image/png"))
                    data = base64.b64decode(image["data"], validate=True)
                    self.assertEqual(data[:8], b"\x89PNG\r\n\x1a\n")
                    self.assertEqual(struct.unpack(">II", data[16:24]), (2, 1))
                    self.assertEqual(json.loads(metadata["text"]), {"width": 2, "height": 1})
                with editor(descriptor) as second:
                    for key in ("mapSession", "token"):
                        self.assertNotEqual(first[key], second[key])
                    stale = request("tools/call", {"name": "map_info"})
                    self.assertTrue(stale["isError"])
                    self.assertIn("session changed", stale["content"][0]["text"])
                    self.assertFalse(raw_call(second, "map_info", token=first["token"])["ok"])
                    with mcp(descriptor) as fresh_request:
                        fresh = fresh_request("tools/call", {"name": "map_info"})
                        self.assertEqual(fresh["structuredContent"], {"calls": 1})


if __name__ == "__main__":
    unittest.main()
