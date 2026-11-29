"""Noggit mapping tools over the MCP stdio transport. Requires Python 3.9+."""

import argparse
import base64
import json
import math
from pathlib import Path
import re
import socket
import sys
import time
import uuid


VERSIONS = ("2025-11-25", "2025-06-18")
ROLES = ("all", "inspect", "camera", "objects", "water", "lighting", "terrain", "scripts")
MAX_REQUEST = 64 * 1024
MAX_REPLY = 16 * 1024 * 1024


def encode(value):
    return json.dumps(value, separators=(",", ":"), allow_nan=False).encode("utf-8") + b"\n"


def decode(data):
    def reject_constant(value):
        raise ValueError("Invalid JSON number")

    return json.loads(data.decode("utf-8"), parse_constant=reject_constant)


def validate(value, schema, path="arguments"):
    """Validate the JSON Schema types and constraints used in tools.json."""
    if "anyOf" in schema:
        for choice in schema["anyOf"]:
            try:
                validate(value, choice, path)
                return
            except ValueError:
                continue
        raise ValueError(f"{path} does not match any supported format")
    kind = schema.get("type")
    if kind == "object":
        if not isinstance(value, dict):
            raise ValueError(f"{path} must be an object")
        for key in schema.get("required", []):
            if key not in value:
                raise ValueError(f"{path}.{key} is required")
        properties = schema.get("properties", {})
        for key, member in value.items():
            if key in properties:
                validate(member, properties[key], f"{path}.{key}")
            elif schema.get("additionalProperties") is False:
                raise ValueError(f"Unknown argument {path}.{key}")
            elif isinstance(schema.get("additionalProperties"), dict):
                validate(member, schema["additionalProperties"], f"{path}.{key}")
    elif kind == "array":
        if not isinstance(value, list):
            raise ValueError(f"{path} must be an array")
        if not schema.get("minItems", 0) <= len(value) <= schema.get("maxItems", MAX_REQUEST):
            raise ValueError(f"{path} has an invalid length")
        for index, member in enumerate(value):
            validate(member, schema["items"], f"{path}[{index}]")
    elif kind in ("number", "integer"):
        if type(value) not in (int, float) or (isinstance(value, float) and not math.isfinite(value)):
            raise ValueError(f"{path} must be a finite number")
        if kind == "integer" and isinstance(value, float) and not value.is_integer():
            raise ValueError(f"{path} must be an integer")
        if value < schema.get("minimum", -math.inf) or value > schema.get("maximum", math.inf):
            raise ValueError(f"{path} is outside the allowed range")
        if value <= schema.get("exclusiveMinimum", -math.inf) or value >= schema.get("exclusiveMaximum", math.inf):
            raise ValueError(f"{path} is outside the allowed range")
    elif kind == "string":
        if not isinstance(value, str):
            raise ValueError(f"{path} must be a string")
        if not schema.get("minLength", 0) <= len(value) <= schema.get("maxLength", MAX_REQUEST):
            raise ValueError(f"{path} has an invalid length")
        if "pattern" in schema and not re.search(schema["pattern"], value):
            raise ValueError(f"{path} has an invalid format")
    elif kind == "boolean" and not isinstance(value, bool):
        raise ValueError(f"{path} must be a boolean")
    if "enum" in schema and value not in schema["enum"]:
        raise ValueError(f"{path} must be one of {schema['enum']}")


class Editor:
    def __init__(self, path):
        self.path = path
        self.identity = None
        try:
            self.descriptor()
        except FileNotFoundError:
            pass  # Clients may discover the tools before a mapper opens a map.

    def descriptor(self):
        with self.path.open("rb") as file:
            data = file.read(8193)
        if len(data) > 8192:
            raise ValueError("Invalid Noggit session descriptor")
        try:
            values = decode(data)
            host, port = values["host"], values["port"]
            token, session = values["token"], values["mapSession"]
            if (host != "127.0.0.1" or type(port) is not int or not 1 <= port <= 65535
                    or not isinstance(token, str) or not token
                    or not isinstance(session, str) or not session):
                raise ValueError
        except (ValueError, KeyError, TypeError, RecursionError):
            raise ValueError("Invalid Noggit session descriptor") from None
        identity = (host, port, token, session)
        if self.identity is not None and identity != self.identity:
            raise ValueError("The active map session changed. Reconnect this MCP server to the intended map.")
        self.identity = identity
        return identity

    def call(self, name, arguments):
        try:
            host, port, token, session = self.descriptor()
            connection = socket.create_connection((host, port), timeout=5)
        except OSError as error:
            raise ValueError("Cannot connect. Open the map, enable the mapping session, and check --session.") from error
        request_id = str(uuid.uuid4())
        request = {"token": token, "mapSession": session, "id": request_id, "tool": name, "arguments": arguments}
        with connection:
            connection.settimeout(60)
            wire = encode(request)
            if len(wire) > MAX_REQUEST:
                raise ValueError("Request exceeds the editor's size limit")
            try:
                connection.sendall(wire)
                with connection.makefile("rb") as stream:
                    line = stream.readline(MAX_REPLY + 1)
                if len(line) > MAX_REPLY or not line.endswith(b"\n"):
                    raise OSError("Incomplete or oversized editor reply")
                reply = decode(line)
                if not isinstance(reply, dict) or reply.get("id") != request_id or type(reply.get("ok")) is not bool:
                    raise OSError("Invalid editor reply")
            except (OSError, ValueError, RecursionError) as error:
                raise ValueError(f"Lost a valid reply for {name} ({request_id}). Inspect the map before retrying.") from error
        if not reply["ok"]:
            raise ValueError(str(reply.get("error", "The editor rejected the operation")))
        result = reply.get("result")
        if not isinstance(result, dict):
            raise ValueError("Invalid editor result. Inspect the map before retrying.")
        if name == "render_views":
            frames = result.get("views")
            if not isinstance(frames, list) or len(frames) != 5:
                raise ValueError("Expected five named views from the editor")
            content = []
            for frame, direction in zip(frames, ("north", "east", "south", "west", "top")):
                if not isinstance(frame, dict) or frame.get("name") != direction:
                    raise ValueError("Unexpected view in survey response")
                image, metadata = image_parts(frame)
                content.extend([metadata, image])
            return {"content": content}
        if result.get("mimeType") == "image/png":
            image, metadata = image_parts(result)
            return {"content": [image, metadata] if metadata else [image]}
        return tool_result(result)


def image_parts(frame):
    data = frame.get("data")
    if (frame.get("mimeType") != "image/png" or not isinstance(data, str)
            or not base64.b64decode(data, validate=True).startswith(b"\x89PNG\r\n\x1a\n")):
        raise ValueError("Invalid PNG from the viewport")
    details = {k: v for k, v in frame.items() if k not in ("mimeType", "data")}
    label = {"type": "text", "text": json.dumps(details, ensure_ascii=False)} if details else None
    return {"type": "image", "mimeType": "image/png", "data": data}, label


def tool_result(data):
    return {"structuredContent": data, "content": [{"type": "text", "text": json.dumps(data, ensure_ascii=False)}]}


def camera_pose(info):
    return {"position": info["camera"], "yaw": info["yaw"], "pitch": info["pitch"]}


def orbit_pose(target, distance, azimuth, elevation):
    # Azimuth locates the eye around the target, from +Z toward +X.
    # Noggit looks along +Z at yaw zero; positive pitch looks down.
    angle, tilt = math.radians(azimuth), math.radians(elevation)
    horizontal = distance * math.cos(tilt)
    x, y, z = target
    return {"position": [x + horizontal * math.sin(angle), y + distance * math.sin(tilt),
                         z + horizontal * math.cos(angle)],
            "yaw": azimuth % 360 - 180, "pitch": elevation}


def flight_pose(pose, args):
    yaw = (pose["yaw"] + args.get("yaw_delta", 0) + 180) % 360 - 180
    pitch = max(-80, min(80, pose["pitch"] + args.get("pitch_delta", 0)))
    angle, tilt = math.radians(yaw), math.radians(pitch)
    forward, right = args.get("forward", 0), args.get("right", 0)
    horizontal = forward * math.cos(tilt)
    x, y, z = pose["position"]
    return {"position": [x + horizontal * math.sin(angle) - right * math.cos(angle),
                         y - forward * math.sin(tilt) + args.get("up", 0),
                         z + horizontal * math.cos(angle) + right * math.sin(angle)],
            "yaw": yaw, "pitch": pitch}


def rpc_error(request_id, code, message):
    return {"jsonrpc": "2.0", "id": request_id, "error": {"code": code, "message": message}}


class Server:
    def __init__(self, editor, tools, role):
        self.editor = editor
        self.tools = {tool["name"]: {k: v for k, v in tool.items() if k != "roles"}
                      for tool in tools if role == "all" or "inspect" in tool["roles"] or role in tool["roles"]}
        self.phase = "new"
        self.texture = None
        self.scripts = {}

    def current_pose(self, prefix):
        return camera_pose(self.editor.call(prefix + "map_info", {})["structuredContent"])

    def change_pose(self, prefix, pose, previous):
        actual = self.editor.call(prefix + "set_camera", {**pose, "if_camera": previous})["structuredContent"]
        return camera_pose(actual)

    def ready_frame(self, prefix, size):
        deadline = time.monotonic() + 6
        while True:
            try:
                return self.editor.call(prefix + "render_view", {"max_size": size, "require_ready": not prefix})["content"]
            except ValueError as error:
                loading = str(error).startswith(("Scene assets are loading.", "The frame requested additional assets."))
                if not loading or time.monotonic() >= deadline:
                    raise
                time.sleep(0.2)

    def inspect_views(self, args, original, prefix):
        target, distance = args["target"], args["distance"]
        views = args.get("views", [{"azimuth": a, "elevation": 30} for a in (0, 120, 240)])
        frames = []
        previous = original
        try:
            for index, view in enumerate(views, 1):
                if self.current_pose(prefix) != previous:
                    raise ValueError("Another participant moved the camera. Inspection stopped.")
                pose = orbit_pose(target, distance, view["azimuth"], view["elevation"])
                previous = self.change_pose(prefix, pose, previous)
                image = self.ready_frame(prefix, args.get("max_size", 640))
                if self.current_pose(prefix) != previous:
                    raise ValueError("The camera moved during capture. Inspect the current view.")
                label = {"view": index, "target": target, **view, "camera": previous}
                frames.append({"type": "text", "text": json.dumps(label)})
                frames.extend(image)
        finally:
            # On older editors the preliminary read also detects manual movement.
            current = self.current_pose(prefix)
            if previous != original and current == previous:
                current = self.change_pose(prefix, original, previous)
        frames.append({"type": "text", "text": json.dumps({"restored": current == original, "return_to": original})})
        return {"content": frames}

    def brush_target(self, args, allow_path=False):
        choices = ("position", "positions", "frame", "path") if allow_path else ("position", "positions", "frame")
        sources = [key for key in choices if key in args]
        if len(sources) != 1:
            raise ValueError("Specify exactly one brush target: " + ", ".join(choices))
        source = sources[0]
        value = args.pop(source)
        if source in ("frame", "path"):
            return {source: value}
        return {"positions": [value] if source == "position" else value}

    def paint(self, name, args):
        target = self.brush_target(args, allow_path=name == "paint_texture")
        if "spray" in args:
            target["spray"] = args.pop("spray")
        preview = args.pop("preview", False)
        if name == "paint_texture":
            args["kind"] = "texture"
            args.setdefault("texture", self.texture)
            if not args["texture"]:
                raise ValueError("Select a texture first or pass its tileset path.")
        elif name == "paint_water":
            args["kind"] = "water"
        else:
            args["kind"] = args.pop("mode")
        patterned = "path" in target or "spray" in target or "tilt_degrees" in args or "orientation_degrees" in args
        command = "apply_pattern_brush" if patterned else "apply_brush"
        return self.editor.call(command, {**target, "brush": args, "preview": preview})

    def script_tool(self, name, args):
        if name == "list_scripts":
            return tool_result({"scripts": [{"name": key, "next_stroke": value[1]}
                                            for key, value in self.scripts.items()]})
        key = args.pop("name")
        if key not in self.scripts and name != "add_script":
            raise ValueError("Unknown brush script for this MCP connection.")
        if name in ("add_script", "restart_script"):
            if name == "add_script" and key in self.scripts:
                raise ValueError("Name already in use. Use restart_script to replace the source.")
            if key not in self.scripts and len(self.scripts) >= 64:
                raise ValueError("This connection already has 64 registered brushes.")
            source = args["source"] if "source" in args else self.scripts[key][0]
            self.editor.call("check_brush_script", {"source": source})
            self.scripts[key] = (source, 1)
            return tool_result({"name": key, "next_stroke": 1})
        target = self.brush_target(args)
        source, stroke = self.scripts[key]
        result = self.editor.call("run_brush_script", dict(args, **target, source=source, stroke=stroke))
        if not args.get("preview"):
            self.scripts[key] = (source, stroke + 1)
        return result

    def call_tool(self, name, args):
        args = dict(args)
        if name == "browser_links":
            available = {view: tool for view, tool in (("assistant", "browser_side_view"), ("view", "browser_view"),
                                                       ("editor", "browser_camera_view")) if tool in self.tools}
            views = list(dict.fromkeys(args.get("views", available)))
            if any(view not in available for view in views):
                raise ValueError("Requested browser view is unavailable for this role.")
            try:
                return self.editor.call("browser_links", {"views": views})
            except ValueError as error:
                if str(error) != "Unknown mapping tool.":
                    raise
            return tool_result({view: self.editor.call(available[view], {})["structuredContent"]["url"] for view in views})
        if name == "select_texture":
            result = self.editor.call(name, args)
            self.texture = result["structuredContent"]["texture"]
            return result
        if name in ("add_script", "restart_script", "list_scripts", "run_script"):
            return self.script_tool(name, args)
        if name in ("paint_texture", "sculpt_terrain") or (name == "paint_water" and
                ("position" not in args or {"positions", "frame", "preview"}.intersection(args))):
            return self.paint(name, args)
        if name in ("render_views", "get_minimap", "pick_frame_points"):
            return self.editor.call(name, args)
        filters = name == "render_view" and any(key in args for key in ("visibility", "hide_uids", "only_uids"))
        source = args.pop("camera", "assistant" if filters or name in ("inspect_camera_views", "select_model") else "editor")
        if filters and source != "assistant":
            raise ValueError("Rendering with visibility filters requires the independent assistant camera")
        if filters:
            return self.editor.call("side_filtered_render_view", args)
        # A distinct wire command makes older editors reject independent navigation.
        prefix = "side_" if source == "assistant" else ""
        if name not in ("orbit_camera", "fly_camera", "inspect_camera_views"):
            return self.editor.call(prefix + name, args)
        original = self.current_pose(prefix)
        if name == "inspect_camera_views":
            return self.inspect_views(args, original, prefix)
        if name == "orbit_camera":
            pose = orbit_pose(args["target"], args["distance"], args["azimuth"], args["elevation"])
        else:
            if not any(args.values()):
                raise ValueError("Provide a movement or rotation.")
            pose = flight_pose(original, args)
        return tool_result({"camera": self.change_pose(prefix, pose, original), "return_to": original, "camera_source": source})

    def handle(self, request):
        if not isinstance(request, dict) or request.get("jsonrpc") != "2.0" or not isinstance(request.get("method"), str):
            return rpc_error(None, -32600, "Expected a JSON-RPC 2.0 request")
        method = request["method"]
        if "id" not in request:
            if method == "notifications/initialized" and self.phase == "negotiated":
                self.phase = "ready"
            return None  # Notifications have no reply and cannot invoke editing commands.
        request_id = request["id"]
        if type(request_id) not in (str, int):
            return rpc_error(None, -32600, "Invalid request id")
        params = request.get("params", {})
        if not isinstance(params, dict):
            return rpc_error(request_id, -32602, "Expected named parameters")
        if method == "ping":
            result = {}
        elif method == "initialize":
            version = params.get("protocolVersion")
            client = params.get("clientInfo")
            if (self.phase != "new" or not isinstance(version, str) or not isinstance(client, dict)
                    or not isinstance(client.get("name"), str) or not isinstance(client.get("version"), str)
                    or not isinstance(params.get("capabilities"), dict)):
                return rpc_error(request_id, -32602, "Invalid initialization")
            self.phase = "negotiated"
            result = {"protocolVersion": version if version in VERSIONS else VERSIONS[0],
                      "capabilities": {"tools": {}}, "serverInfo": {"name": "noggit-mapping", "version": "1.2.0"}}
        elif self.phase != "ready":
            return rpc_error(request_id, -32002, "Initialize the MCP connection first")
        elif method == "tools/list":
            if params.get("cursor") is not None:
                return rpc_error(request_id, -32602, "Unknown cursor")
            result = {"tools": list(self.tools.values())}
        elif method == "tools/call":
            name = params.get("name")
            args = params.get("arguments", {})
            if not isinstance(name, str) or name not in self.tools:
                return rpc_error(request_id, -32602, "Unknown tool for this role")
            if not isinstance(args, dict):
                return rpc_error(request_id, -32602, "Expected an arguments object")
            try:
                validate(args, self.tools[name]["inputSchema"])
                result = self.call_tool(name, args)
            except (ValueError, RecursionError) as error:
                result = {"isError": True, "content": [{"type": "text", "text": str(error)}]}
        else:
            return rpc_error(request_id, -32601, "Method not found")
        return {"jsonrpc": "2.0", "id": request_id, "result": result}

    def run(self, source, output):
        while line := source.readline(MAX_REQUEST + 1):
            if len(line) > MAX_REQUEST:
                while line and not line.endswith(b"\n"):
                    line = source.readline(MAX_REQUEST + 1)
                response = rpc_error(None, -32600, "Request is too large")
            else:
                try:
                    request = decode(line)
                except (ValueError, RecursionError):
                    response = rpc_error(None, -32700, "Invalid JSON")
                else:
                    response = self.handle(request)
            if response is not None:
                output.write(encode(response))
                output.flush()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--session", required=True, type=Path, help="JSON descriptor created by the open Noggit map")
    parser.add_argument("--role", choices=ROLES, default="all", help="Mapping tools available to this client")
    args = parser.parse_args()
    try:
        tools = json.loads(Path(__file__).with_name("tools.json").read_text(encoding="utf-8"))
        Server(Editor(args.session), tools, args.role).run(sys.stdin.buffer, sys.stdout.buffer)
    except BrokenPipeError:
        pass
    except (OSError, ValueError, KeyError) as error:
        parser.exit(1, f"Noggit MCP: {error}\n")


if __name__ == "__main__":
    main()
