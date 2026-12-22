import base64
from io import BytesIO
import json
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
from threading import Thread
import unittest
from unittest.mock import Mock, call

from server import Editor, MAX_REQUEST, Server, encode, flight_pose, orbit_pose, validate


class FileDataIdAssignments(unittest.TestCase):
    def test_save_accepts_full_unsigned_range(self):
        tools = json.loads(Path(__file__).with_name("tools.json").read_text(encoding="utf-8"))
        for spec in (t for t in tools if t["name"] in {"save_map", "save_selected_tiles"}):
            def check(value):
                validate({"file_data_ids": {"world/maps/test/test_1_2_tex0.adt": value}}, spec["inputSchema"])

            check(4294967295)
            for invalid in (0, -1, 4294967296, 1.5, True, "42"):
                with self.subTest(tool=spec["name"], invalid=invalid), self.assertRaises(ValueError):
                    check(invalid)


def tool(name, role, properties):
    return {"name": name, "description": name, "roles": [role], "inputSchema": {
        "type": "object", "properties": properties, "required": list(properties), "additionalProperties": False}}


TOOLS = [tool("render", "inspect", {}), tool("place_model", "objects", {
    "position": {"type": "array", "items": {"type": "number"}, "minItems": 3, "maxItems": 3}})]


def request(method, params=None, request_id=17):
    return {"jsonrpc": "2.0", "id": request_id, "method": method, "params": params or {}}


class MappingProtocolTests(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.path = Path(scratch.name) / "session.json"
        self.listener = socket.socket()
        self.addCleanup(self.listener.close)
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen()
        self.listener.settimeout(4)
        self.descriptor = {"host": "127.0.0.1", "port": self.listener.getsockname()[1],
                           "mapSession": "map-A", "token": "private-test-token"}
        self.path.write_text(json.dumps(self.descriptor), encoding="utf-8")
        self.requests = []

    def launch_editor(self, result=None, close_early=False, wrong_id=False):
        def serve():
            with self.listener.accept()[0] as connection:
                connection.settimeout(4)
                with connection.makefile("rb") as stream:
                    message = json.loads(stream.readline())
                self.requests.append(message)
                if not close_early:
                    connection.sendall(encode({"id": "other" if wrong_id else message["id"],
                                               "ok": True, "result": result or {}}))

        worker = Thread(target=serve)
        worker.start()
        self.addCleanup(worker.join, 5)

    def initialize(self, role="all"):
        server = Server(Editor(self.path), TOOLS, role)
        msg = request("initialize", {"protocolVersion": "2025-06-18", "capabilities": {},
                                     "clientInfo": {"name": "test", "version": "1"}})
        self.assertEqual(server.handle(msg)["result"]["protocolVersion"], "2025-06-18")
        msg = {"jsonrpc": "2.0", "method": "notifications/initialized"}
        self.assertIsNone(server.handle(msg))
        return server

    def test_discovery_and_role_checks(self):
        server = self.initialize("inspect")
        names = [row["name"] for row in server.handle(request("tools/list"))["result"]["tools"]]
        self.assertEqual(names, ["render"])
        self.assertEqual(server.handle(request("tools/call", {"name": "place_model"}))["error"]["code"], -32602)
        writer = self.initialize("objects")
        self.assertEqual(len(writer.handle(request("tools/list"))["result"]["tools"]), 2)
        args = {"position": [0, True, 0]}
        self.assertTrue(writer.handle(request("tools/call", {"name": "place_model", "arguments": args}))["result"]["isError"])
        self.assertIsNone(writer.handle({"jsonrpc": "2.0", "method": "tools/call", "params": {"name": "place_model"}}))
        self.assertFalse(self.requests)

    def test_model_response_matches_editor_request(self):
        server = self.initialize()
        self.launch_editor({"uid": 1010})
        args = {"position": [1, 2, 3]}
        response = server.handle(request("tools/call", {"name": "place_model", "arguments": args}, "model-1"))
        self.assertEqual(response["id"], "model-1")
        self.assertEqual(response["result"]["structuredContent"], {"uid": 1010})
        received = self.requests[0]
        self.assertEqual(received["arguments"], args)
        self.assertEqual(received["mapSession"], self.descriptor["mapSession"])
        self.assertEqual(received["token"], self.descriptor["token"])
        self.assertNotEqual(received["id"], response["id"])
        self.assertNotIn(self.descriptor["token"], json.dumps(response))

    def test_server_process_published_catalog_and_render(self):
        png = base64.b64encode(b"\x89PNG\r\n\x1a\nframe").decode("ascii")
        self.launch_editor({"mimeType": "image/png", "data": png})
        messages = [
            request("initialize", {"protocolVersion": "2025-11-25", "clientInfo": {"name": "smoke", "version": "1"},
                                   "capabilities": {}}),
            {"jsonrpc": "2.0", "method": "notifications/initialized"},
            request("tools/list", request_id=2),
            request("tools/call", {"name": "render_view", "arguments": {"max_size": 320}}, 3),
        ]
        process = subprocess.run([sys.executable, "-B", str(Path(__file__).with_name("server.py")),
                                  "--session", self.path, "--role", "inspect"],
                                 input=b"".join(encode(msg) for msg in messages), capture_output=True,
                                 timeout=8, check=True)
        replies = [json.loads(line) for line in process.stdout.splitlines()]
        self.assertEqual([r["id"] for r in replies], [17, 2, 3])
        names = {t["name"] for t in replies[1]["result"]["tools"]}
        self.assertIn("render_view", names)
        self.assertIn("inspect_terrain", names)
        self.assertNotIn("place_model", names)
        self.assertEqual(replies[2]["result"]["content"][0]["data"], png)
        self.assertEqual(self.requests[0]["tool"], "render_view")

    def test_inspect_terrain_batch(self):
        catalog = json.loads(Path(__file__).with_name("tools.json").read_text(encoding="utf8"))
        server = Server(Mock(), catalog, "inspect")
        server.phase = "ready"
        positions = [[100 + i, 0, 150] for i in range(200)]
        def inspect(points):
            return server.handle(request("tools/call", {"name": "inspect_terrain",
                                 "arguments": {"positions": points}}))["result"]
        for invalid in ([], positions + [positions[0]], [[1, 2]], [[1, False, 3]]):
            self.assertTrue(inspect(invalid)["isError"])
        server.editor.call.assert_not_called()
        inspect(positions)
        server.editor.call.assert_called_once_with("inspect_terrain", {"positions": positions})

    def test_viewport_image(self):
        server = self.initialize("water")
        png = base64.b64encode(b"\x89PNG\r\n\x1a\nfixture").decode("ascii")
        self.launch_editor({"mimeType": "image/png", "data": png, "width": 320})
        content = server.handle(request("tools/call", {"name": "render"}))["result"]["content"]
        self.assertEqual(content[0], {"type": "image", "mimeType": "image/png", "data": png})
        self.assertEqual(json.loads(content[1]["text"]), {"width": 320})

    def bridge(self, role):
        catalog = json.loads(Path(__file__).with_name("tools.json").read_text(encoding="utf8"))
        server = Server(Mock(), catalog, role)
        server.phase = "ready"
        def invoke(tool_name, **args):
            return server.handle(request("tools/call", {"name": tool_name, "arguments": args}))["result"]
        return server, invoke

    def test_browser_links_follow_role(self):
        for role, expected in (("inspect", ["view"]), ("terrain", ["assistant", "view", "editor"])):
            server, invoke = self.bridge(role)
            def legacy(name, _):
                if name == "browser_links":
                    raise ValueError("Unknown mapping tool.")
                return {"structuredContent": {"url": name}}
            server.editor.call.side_effect = legacy
            links = invoke("browser_links")["structuredContent"]
            self.assertEqual(list(links), expected)
            self.assertEqual(len(server.editor.call.call_args_list), len(expected) + 1)
        server, invoke = self.bridge("inspect")
        self.assertTrue(invoke("browser_links", views=["assistant"])["isError"])
        server.editor.call.assert_not_called()
        invoke("browser_links", views=["view"])
        server.editor.call.assert_called_once_with("browser_links", {"views":["view"]})

    def test_edit_preview_and_receipt_forwarding(self):
        server, invoke = self.bridge("terrain")
        operation = "f593e01d-aad1-42b5-8bf4-1331aec2fe91"
        server.editor.call.side_effect = [
            {"structuredContent": {"operation_id": operation, "applied": False}},
            {"structuredContent": {"operation_id": operation, "applied": True}},
        ]
        args = {"branches": [[[1, 2, 3], {"position": [4, 5, 6], "width": 5}]], "surface": 2403613}
        self.assertEqual(invoke("draw_road", **args)["structuredContent"]["operation_id"], operation)
        self.assertTrue(invoke("draw_road", operation_id=operation)["structuredContent"]["applied"])
        self.assertEqual(server.editor.call.call_args_list, [call("draw_road", args),
                                                             call("draw_road", {"operation_id": operation})])

    def test_frame_batch_forwards_camera_with_command(self):
        server, invoke = self.bridge("inspect")
        args = {"camera": "assistant", "view_id": "b" * 64, "points": [[0.2, 0.7]], "objects": True}
        invoke("pick_frame_points", **args)
        server.editor.call.assert_called_once_with("pick_frame_points", args)

    def test_five_views_are_one_request_with_named_pngs(self):
        catalog = json.loads(Path(__file__).with_name("tools.json").read_text(encoding="utf8"))
        server = Server(Editor(self.path), catalog, "inspect")
        server.phase = "ready"
        names = ["north", "east", "south", "west", "top"]
        png = base64.b64encode(b"\x89PNG\r\n\x1a\nsurvey").decode("ascii")
        self.launch_editor({"views": [{"name": name, "mimeType": "image/png", "data": png} for name in names]})
        args = {"target": [100, 30, 500], "distance": 400, "visibility": {"terrain": False}, "only_uids": [42]}
        result = server.handle(request("tools/call", {"name": "render_views", "arguments": args}))["result"]
        frames = result["content"]
        self.assertEqual([json.loads(entry["text"])["name"] for entry in frames[::2]], names)
        self.assertEqual([entry["data"] for entry in frames[1::2]], [png] * 5)
        self.assertEqual(len(self.requests), 1)
        self.assertEqual(self.requests[0]["tool"], "render_views")
        self.assertEqual(self.requests[0]["arguments"], args)

    def test_visibility_is_scoped_to_render(self):
        server, invoke = self.bridge("inspect")
        filters = {"visibility": {"m2": False}, "hide_uids": [1]}
        invoke("render_view", **filters)
        server.editor.call.assert_called_once_with("side_filtered_render_view", filters)
        server.editor.call.reset_mock()
        self.assertTrue(invoke("render_view", camera="editor", **filters)["isError"])
        self.assertTrue(invoke("get_minimap", tiles=[0, 1, 64, 1])["isError"])
        server.editor.call.assert_not_called()
        invoke("get_minimap", mode="scene", tiles=[31, 31, 31, 32], **filters)
        server.editor.call.assert_called_once_with("get_minimap", {"mode":"scene", "tiles":[31,31,31,32], **filters})

    def test_texture_path_spray_and_inclined_height_dispatch(self):
        server, invoke = self.bridge("terrain")
        path = {"shape":"ellipse", "center":[300, 0, 350], "radii":[50, 70], "spacing":3}
        spray = {"count":2, "pattern":"rim", "spread":2, "seed":42}
        brush = {"texture":"tileset/sample.blp", "radius":4}
        self.assertTrue(invoke("paint_texture", **brush, path=path, position=[1, 2, 3])["isError"])
        server.editor.call.assert_not_called()
        invoke("paint_texture", **brush, path=path, spray=spray, preview=True)
        server.editor.call.assert_called_once_with("apply_pattern_brush", {
            "path":path, "spray":spray, "preview":True, "brush":dict(brush, kind="texture")})
        server.editor.call.reset_mock()
        invoke("sculpt_terrain", mode="flatten", position=[1, 2, 3], radius=8, height=10, tilt_degrees=5)
        server.editor.call.assert_called_once_with("apply_pattern_brush", {
            "positions":[[1,2,3]], "preview":False, "brush":{"kind":"flatten", "radius":8, "height":10, "tilt_degrees":5}})

    def test_texture_selection_and_frame_stroke(self):
        server, invoke = self.bridge("terrain")
        frame = {"view_id": "0"*64, "points": [[.5, .5], [.6, .5]]}
        self.assertTrue(invoke("paint_texture", frame=frame, radius=5)["isError"])
        self.assertTrue(invoke("paint_texture", frame=frame, position=[0,0,0], radius=5)["isError"])
        self.assertTrue(invoke("paint_texture", frame=dict(frame, points=[[1.01,0]]), radius=5)["isError"])
        server.editor.call.assert_not_called()
        tex = "tileset/zone/dirt.blp"
        server.editor.call.return_value = {"structuredContent": {"texture": tex}}
        invoke("select_texture", texture=tex)
        invoke("paint_texture", frame=frame, radius=5, preview=True)
        self.assertEqual(server.editor.call.call_args_list, [
            call("select_texture", {"texture": tex}),
            call("apply_brush", {"frame": frame, "brush": {"kind":"texture","texture":tex,"radius":5}, "preview":True})])
        second, invoke_other = self.bridge("terrain")
        self.assertTrue(invoke_other("paint_texture", frame=frame, radius=5)["isError"])
        second.editor.call.assert_not_called()

    def test_lua_preview_restart_and_failed_replacement(self):
        server, invoke = self.bridge("scripts")
        source = "return function(x,y,z,r,n) return {{kind='raise',x=x,y=y,z=z,radius=r,amount=n}} end"
        args = dict(name="lift", position=[10,5,12], radius=8)
        invoke("add_script", name="lift", source=source)
        self.assertTrue(invoke("add_script", name="lift", source=source)["isError"])
        invoke("run_script", **args, preview=True)
        invoke("run_script", **args)
        server.editor.call.side_effect = ValueError("invalid source")
        self.assertTrue(invoke("restart_script", name="lift", source="bad")["isError"])
        self.assertTrue(invoke("run_script", **args)["isError"])
        server.editor.call.side_effect = None
        self.assertEqual(invoke("list_scripts")["structuredContent"]["scripts"], [{"name":"lift","next_stroke":2}])
        invoke("restart_script", name="lift")
        invoke("run_script", **args)
        self.assertEqual(server.editor.call.call_args, call("run_brush_script",
                         {"positions":[args["position"]], "source":source, "radius":8, "stroke":1}))

    def test_water_preserves_single_dab_and_batches_strokes(self):
        server, invoke = self.bridge("water")
        args = {"height":4, "radius":3, "liquid_id":1}
        invoke("paint_water", position=[10,0,10], **args)
        server.editor.call.assert_called_with("paint_water", dict(args, position=[10,0,10]))
        positions = [[10,0,10],[12,0,10]]
        invoke("paint_water", positions=positions, **args)
        server.editor.call.assert_called_with("apply_brush",
            {"brush":dict(args, kind="water"), "positions":positions, "preview":False})

    def test_replaced_descriptor_rejected_before_writing(self):
        server = self.initialize()
        self.descriptor["mapSession"] = "map-B"
        self.path.write_text(json.dumps(self.descriptor), encoding="utf-8")
        result = server.handle(request("tools/call", {"name": "render"}))["result"]
        self.assertTrue(result["isError"])
        self.assertIn("map session changed", result["content"][0]["text"])

    def test_disconnected_editor_does_not_replay(self):
        server = self.initialize()
        self.launch_editor(close_early=True)
        result = server.handle(request("tools/call", {"name": "place_model", "arguments": {"position": [1, 2, 3]}}))
        self.assertTrue(result["result"]["isError"])
        self.assertIn("before retrying", result["result"]["content"][0]["text"])
        self.assertEqual(len(self.requests), 1)

    def test_wrong_reply_id(self):
        server = self.initialize()
        self.launch_editor(wrong_id=True)
        self.assertTrue(server.handle(request("tools/call", {"name": "render"}))["result"]["isError"])

    def test_non_local_descriptor(self):
        self.descriptor["host"] = "192.0.2.1"
        self.path.write_text(json.dumps(self.descriptor), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "Invalid Noggit session"):
            Editor(self.path)

    def test_bad_frame_recovery_and_eof(self):
        server = Server(Editor(self.path), TOOLS, "all")
        source = BytesIO(b'[]\n{broken\n' + b'x' * (MAX_REQUEST + 20) + b'\n'
                         + encode(request("tools/list")) + encode(request("ping")))
        out = BytesIO()
        server.run(source, out)
        replies = [json.loads(line) for line in out.getvalue().splitlines()]
        self.assertEqual([x["error"]["code"] for x in replies[:-1]], [-32600, -32700, -32600, -32002])
        self.assertEqual(replies[-1]["result"], {})


class CameraTests(unittest.TestCase):
    def setUp(self):
        self.origin = {"position": [150, 18, 100], "yaw": 0, "pitch": 0}
        self.pose = self.origin
        self.editor_pose = dict(self.origin, yaw=30)
        self.catalog = json.loads(Path(__file__).with_name("tools.json").read_text(encoding="utf8"))
        self.editor = Mock()
        self.server = Server(self.editor, self.catalog, "camera")
        self.server.phase = "ready"
        self.frames = 0
        self.capture_error = None
        self.editor.call.side_effect = self.dispatch

    def dispatch(self, name, args):
        if name in ("render_view", "map_info", "set_camera"):
            if name == "set_camera":
                self.assertEqual(args["if_camera"], self.editor_pose)
                self.editor_pose = {k: args[k] for k in ("position", "yaw", "pitch")}
            if name == "render_view":
                return {"content": [{"type": "image", "data": "editor"}]}
            return {"structuredContent": {"camera": self.editor_pose["position"], "yaw": self.editor_pose["yaw"], "pitch": self.editor_pose["pitch"]}}
        self.assertTrue(name.startswith("side_"))
        name = name[5:]
        if name == "set_camera":
            self.assertEqual(args["if_camera"], self.pose)
            self.pose = {k: args[k] for k in ("position", "yaw", "pitch")}
        elif name == "render_view":
            self.frames += 1
            if self.capture_error:
                self.capture_error()
            return {"content": [{"type": "image", "data": str(self.frames)}]}
        else:
            self.assertEqual(name, "map_info")
        return {"structuredContent": {"camera": self.pose["position"], "yaw": self.pose["yaw"], "pitch": self.pose["pitch"]}}

    def test_camera_axes_and_roles(self):
        target = [100, 18, 100]
        self.assertEqual(orbit_pose(target, 50, 90, 0), dict(self.origin, yaw=-90))
        high = orbit_pose(target, 50, 0, 30)
        self.assertAlmostEqual(high["position"][1], 43)
        self.assertEqual(high["pitch"], 30)
        self.assertEqual(flight_pose(self.origin, {"forward": 10, "right": 3, "up": 2})["position"], [147, 20, 110])
        self.assertEqual(flight_pose(self.origin, {"forward": 10, "yaw_delta": 90})["position"], [160, 18, 100])
        self.assertEqual(flight_pose(self.origin, {"pitch_delta": 140})["pitch"], 80)
        for name in ("place_model", "paint_water", "save_map", "update_light"):
            self.assertNotIn(name, self.server.tools)
        read_only = Server(self.editor, self.catalog, "inspect")
        for name in ("fly_camera", "orbit_camera", "inspect_camera_views", "browser_camera_view", "set_camera"):
            self.assertIn(name, self.server.tools)
            self.assertNotIn(name, read_only.tools)

    def survey(self):
        return self.server.handle(request("tools/call", {"name": "inspect_camera_views", "arguments": {
            "target": [100, 10, 100], "distance": 30}}))["result"]

    def test_three_views_and_restore(self):
        editor_start = self.editor_pose.copy()
        result = self.survey()["content"]
        self.assertEqual(sum(item["type"] == "image" for item in result), 3)
        self.assertTrue(json.loads(result[-1]["text"])["restored"])
        self.assertEqual(self.pose, self.origin)
        self.assertEqual(self.editor_pose, editor_start)
        self.assertFalse(any(call.args[0] == "set_camera" for call in self.editor.call.call_args_list))

    def test_model_selection_and_explicit_shared_flight(self):
        self.editor.call.side_effect = None
        self.server.call_tool("select_model", {"uid": 42})
        self.editor.call.assert_called_with("side_select_model", {"uid": 42})
        self.server.call_tool("select_model", {"camera": "editor", "uid": 42})
        self.editor.call.assert_called_with("select_model", {"uid": 42})
        readonly = Server(self.editor, self.catalog, "inspect")
        self.assertNotIn("select_model", readonly.tools)
        self.assertNotIn("clear_model_selection", readonly.tools)
        self.editor.call.side_effect = self.dispatch
        self.server.call_tool("fly_camera", {"camera": "editor", "up": 5})
        self.assertEqual(self.editor_pose["position"][1], 23)
        self.assertEqual(self.pose, self.origin)

    def test_capture_failure_and_manual_intervention(self):
        def fail():
            raise ValueError("capture failed")
        self.capture_error = fail
        self.assertTrue(self.survey()["isError"])
        self.assertEqual(self.pose, self.origin)
        manual_pose = dict(self.origin, yaw=78)
        def interrupt():
            self.pose = manual_pose
        self.capture_error = interrupt
        self.assertTrue(self.survey()["isError"])
        self.assertEqual(self.pose, manual_pose)


if __name__ == "__main__":
    unittest.main()
