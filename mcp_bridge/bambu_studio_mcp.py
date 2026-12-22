#!/usr/bin/env python3
"""
MCP (Model Context Protocol) stdio server that connects any AI client
(Antigravity, Claude Desktop, Cursor, etc.) to BambuStudio-MCP's embedded
HTTP/JSON-RPC server (127.0.0.1:18765).

Uses only Python standard library. If Bambu Studio is not running yet,
it can auto-launch it in hidden mode (BAMBU_MCP_HIDDEN=1).
"""

import json
import os
import subprocess
import sys
import time
import urllib.error
import urllib.request
from typing import Any, Dict, List

MCP_PORT = int(os.environ.get("BAMBU_MCP_PORT", "18765"))
BASE_URL = f"http://127.0.0.1:{MCP_PORT}"
DEFAULT_EXE = os.environ.get(
    "BAMBU_STUDIO_EXE",
    r"C:\Program Files\Bambu Studio\bambu-studio.exe",
)


def is_server_alive() -> bool:
    try:
        req = urllib.request.Request(f"{BASE_URL}/health", method="GET")
        with urllib.request.urlopen(req, timeout=1.5) as resp:
            return resp.status == 200
    except Exception:
        return False


def ensure_bambu_running(hidden: bool = True) -> None:
    if is_server_alive():
        return
    if not os.path.exists(DEFAULT_EXE):
        raise RuntimeError(
            f"Bambu Studio executable not found at {DEFAULT_EXE}. "
            "Set BAMBU_STUDIO_EXE or start BambuStudio-MCP manually."
        )
    env = os.environ.copy()
    if hidden:
        env["BAMBU_MCP_HIDDEN"] = "1"
    env["BAMBU_MCP_PORT"] = str(MCP_PORT)
    subprocess.Popen(
        [DEFAULT_EXE],
        env=env,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        creationflags=getattr(subprocess, "DETACHED_PROCESS", 0),
    )
    deadline = time.time() + 30.0
    while time.time() < deadline:
        if is_server_alive():
            return
        time.sleep(0.5)
    raise RuntimeError("Timed out waiting for BambuStudio-MCP embedded server.")


def call_bambu(method: str, params: Dict[str, Any] | None = None) -> Dict[str, Any]:
    ensure_bambu_running(hidden=True)
    payload = json.dumps({"method": method, "params": params or {}}).encode("utf-8")
    req = urllib.request.Request(
        f"{BASE_URL}/rpc",
        data=payload,
        headers={"Content-Type": "application/json"},
        method="POST",
    )
    try:
        with urllib.request.urlopen(req, timeout=60) as resp:
            return json.loads(resp.read().decode("utf-8"))
    except urllib.error.HTTPError as e:
        body = e.read().decode("utf-8", errors="replace")
        return {"ok": False, "error": f"HTTP {e.code}: {body}"}


TOOLS: List[Dict[str, Any]] = [
    {
        "name": "get_app_info",
        "description": "Get Bambu Studio status, active presets, project name, and plate info.",
        "inputSchema": {"type": "object", "properties": {}},
    },
    {
        "name": "window_control",
        "description": "Show or hide the Bambu Studio main window.",
        "inputSchema": {
            "type": "object",
            "properties": {"show": {"type": "boolean", "description": "True to show, False to hide"}},
            "required": ["show"],
        },
    },
    {
        "name": "load_file",
        "description": "Load a 3D model or project (.stl, .3mf, .step) onto the plate.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "path": {"type": "string", "description": "Full local path to the file"},
                "clear": {"type": "boolean", "description": "Clear existing objects first", "default": False},
            },
            "required": ["path"],
        },
    },
    {
        "name": "clear_plate",
        "description": "Remove all objects from the current model.",
        "inputSchema": {"type": "object", "properties": {}},
    },
    {
        "name": "arrange",
        "description": "Auto-arrange all objects on the build plate.",
        "inputSchema": {"type": "object", "properties": {}},
    },
    {
        "name": "get_objects",
        "description": "List all objects, volumes, bounding boxes, and paint status on the plate.",
        "inputSchema": {"type": "object", "properties": {}},
    },
    {
        "name": "paint_object",
        "description": "Paint a model volume with a specific filament/extruder (0-based): all facets, height_range (z_min..z_max), volume_extruder, or clear.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "object_idx": {"type": "integer", "default": 0},
                "volume_idx": {"type": "integer", "default": 0},
                "extruder_idx": {"type": "integer", "description": "0-based filament index", "default": 0},
                "mode": {"type": "string", "enum": ["all", "height_range", "volume_extruder", "clear"], "default": "all"},
                "z_min": {"type": "number"},
                "z_max": {"type": "number"},
            },
        },
    },
    {
        "name": "get_presets",
        "description": "Get currently selected printer, print process, and filament presets.",
        "inputSchema": {"type": "object", "properties": {}},
    },
    {
        "name": "set_config_option",
        "description": "Modify any print, filament, or printer setting (e.g. sparse_infill_density='20%', layer_height='0.2', enable_support='1').",
        "inputSchema": {
            "type": "object",
            "properties": {
                "target": {"type": "string", "enum": ["print", "filament", "printer"], "default": "print"},
                "key": {"type": "string"},
                "value": {"type": ["string", "number", "boolean"]},
            },
            "required": ["key", "value"],
        },
    },
    {
        "name": "slice",
        "description": "Start slicing the current plate.",
        "inputSchema": {"type": "object", "properties": {}},
    },
    {
        "name": "get_slice_result",
        "description": "Get slicing status, estimated print time, filament weight (grams) and length (meters) per filament.",
        "inputSchema": {"type": "object", "properties": {}},
    },
    {
        "name": "export_3mf",
        "description": "Export the current project/sliced plate to a .3mf file.",
        "inputSchema": {
            "type": "object",
            "properties": {"path": {"type": "string"}},
            "required": ["path"],
        },
    },
    {
        "name": "print_plate",
        "description": "Send the sliced plate to the connected Bambu printer via Bambu Studio (works with Bambu Cloud without LAN mode).",
        "inputSchema": {
            "type": "object",
            "properties": {"plate_idx": {"type": "integer", "default": -1}},
        },
    },
    {
        "name": "get_printer_status",
        "description": "Get live printer status, progress %, remaining time, layer, errors, camera state, and AMS trays.",
        "inputSchema": {"type": "object", "properties": {}},
    },
    {
        "name": "printer_control",
        "description": "Control the connected printer: pause, resume, abort, set_bed_temp, set_nozzle_temp, ams_select_tray, ams_refresh_rfid, camera_record, camera_timelapse.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "action": {
                    "type": "string",
                    "enum": [
                        "pause",
                        "resume",
                        "abort",
                        "set_bed_temp",
                        "set_nozzle_temp",
                        "ams_select_tray",
                        "ams_refresh_rfid",
                        "camera_record",
                        "camera_timelapse",
                    ],
                },
                "value": {"type": ["integer", "number"]},
                "tray_id": {"type": "string"},
                "on": {"type": "boolean"},
            },
            "required": ["action"],
        },
    },
]


def send_response(msg_id: Any, result: Any = None, error: Dict[str, Any] | None = None) -> None:
    resp: Dict[str, Any] = {"jsonrpc": "2.0", "id": msg_id}
    if error is not None:
        resp["error"] = error
    else:
        resp["result"] = result
    sys.stdout.write(json.dumps(resp) + "\n")
    sys.stdout.flush()


def main() -> None:
    for raw_line in sys.stdin:
        line = raw_line.strip()
        if not line:
            continue
        try:
            req = json.loads(line)
        except json.JSONDecodeError:
            continue

        msg_id = req.get("id")
        method = req.get("method", "")
        params = req.get("params") or {}

        if method == "initialize":
            send_response(
                msg_id,
                {
                    "protocolVersion": "2024-11-05",
                    "capabilities": {"tools": {}},
                    "serverInfo": {"name": "bambu-studio-mcp", "version": "1.0.0"},
                },
            )
        elif method == "notifications/initialized":
            continue
        elif method == "tools/list":
            send_response(msg_id, {"tools": TOOLS})
        elif method == "tools/call":
            tool_name = params.get("name", "")
            args = params.get("arguments") or {}
            try:
                data = call_bambu(tool_name, args)
                send_response(
                    msg_id,
                    {
                        "content": [{"type": "text", "text": json.dumps(data, ensure_ascii=False, indent=2)}],
                        "isError": not data.get("ok", True),
                    },
                )
            except Exception as exc:
                send_response(
                    msg_id,
                    {
                        "content": [{"type": "text", "text": str(exc)}],
                        "isError": True,
                    },
                )
        elif msg_id is not None:
            send_response(msg_id, error={"code": -32601, "message": f"Method not found: {method}"})


if __name__ == "__main__":
    main()
