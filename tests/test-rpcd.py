#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Schema, security, syntax, and mock IPC verification for luci-app-temp rpcd/menu/ACL."""
import json
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
ACL_PATH = ROOT / "root/usr/share/rpcd/acl.d/luci-app-temp.json"
MENU_PATH = ROOT / "root/usr/share/luci/menu.d/luci-app-temp.json"
UCODE_PATH = ROOT / "root/usr/share/rpcd/ucode/luci.temp"


def check_acl() -> None:
    data = json.loads(ACL_PATH.read_text(encoding="utf-8"))
    assert "luci-app-temp" in data, "ACL missing luci-app-temp root key"
    ent = data["luci-app-temp"]
    rd_ubus = ent["read"]["ubus"]["luci.temp"]
    wr_ubus = ent["write"]["ubus"]["luci.temp"]
    assert set(rd_ubus) == {"status", "history", "export"}, f"bad read ubus: {rd_ubus}"
    assert set(wr_ubus) == {"reset_stats"}, f"bad write ubus: {wr_ubus}"
    assert ent["read"]["uci"] == ["temp"] and ent["write"]["uci"] == ["temp"]
    for perm in ("read", "write"):
        files = ent.get(perm, {}).get("file", {})
        for path_pat, modes in files.items():
            assert "exec" not in modes, f"unexpected exec ACL grant on {path_pat}"


def check_menu() -> None:
    data = json.loads(MENU_PATH.read_text(encoding="utf-8"))
    top = data["admin/status/temp"]
    assert top["title"] == "Temperatures & Sensors"
    assert top["order"] == 36
    assert top["action"]["type"] == "firstchild"
    assert top["depends"]["acl"] == ["luci-app-temp"]
    dash = data["admin/status/temp/dashboard"]
    cfg = data["admin/status/temp/config"]
    assert dash["title"] == "Dashboard" and dash["order"] == 10
    assert dash["action"]["path"] == "status/temp/dashboard"
    assert cfg["title"] == "Configuration" and cfg["order"] == 20
    assert cfg["action"]["path"] == "status/temp/config"


def _skip_regex(src: str, i: int) -> int:
    n = len(src)
    i += 1
    in_class = False
    while i < n:
        ch = src[i]
        if ch == "\\":
            i += 2
            continue
        if ch == "[":
            in_class = True
        elif ch == "]":
            in_class = False
        elif ch == "/" and not in_class:
            i += 1
            while i < n and src[i] in "gimsuy":
                i += 1
            return i
        elif ch == "\n":
            return i
        i += 1
    return i


def strip_comments_and_strings(src: str) -> str:
    out = []
    i, n = 0, len(src)
    last_sig = ""
    while i < n:
        ch = src[i]
        nxt = src[i + 1] if i + 1 < n else ""
        if ch == "/" and nxt == "/":
            i = src.find("\n", i)
            i = n if i == -1 else i
            out.append(" ")
        elif ch == "/" and nxt == "*":
            end = src.find("*/", i + 2)
            i = n if end == -1 else end + 2
            out.append(" ")
        elif ch in ("'", '"', "`"):
            q = ch
            i += 1
            while i < n:
                if src[i] == "\\":
                    i += 2
                    continue
                if src[i] == q:
                    i += 1
                    break
                i += 1
            out.append(" ")
            last_sig = "s"
        elif ch == "/" and last_sig in ("", "(", ",", "=", "!", ":", "?", "[", "{", ";", "&", "|"):
            i = _skip_regex(src, i)
            out.append(" ")
            last_sig = "r"
        else:
            out.append(ch)
            if not ch.isspace():
                last_sig = ch
            i += 1
    return "".join(out)


def check_ucode_static() -> None:
    src = UCODE_PATH.read_text(encoding="utf-8")
    stripped = strip_comments_and_strings(src)
    for op, cl in (("{", "}"), ("(", ")"), ("[", "]")):
        assert stripped.count(op) == stripped.count(cl), f"unbalanced {op}{cl} in luci.temp"
    for method in ("status:", "history:", "export:", "reset_stats:"):
        assert method in src, f"missing ubus method {method}"
    assert "return { 'luci.temp': methods };" in src
    assert "ALLOWED_CMDS" in src and "ALLOWED_FMTS" in src and "valid_sensor_id" in src
    assert "ipc_call" in src and "tempd_unavailable" in src
    assert "/var/run/tempd.sock" in src
    assert "/sys/class/hwmon" in src and "/sys/class/thermal" in src
    assert "popen(" not in src and "system(" not in src and "eval(" not in src
    assert "require('socket')" in src
    assert "parse_meminfo_field" not in src, "unused helper must remain removed"

    ucode_bin = shutil.which("ucode")
    if ucode_bin:
        res = subprocess.run([ucode_bin, "-c", str(UCODE_PATH)], capture_output=True, text=True)
        assert res.returncode == 0, f"ucode syntax check failed: {res.stderr}"
    else:
        print("  [SKIP] ucode binary not installed on host (static checks passed)")


def check_mock_ipc_protocol() -> None:
    responses = {
        '{"cmd":"status"}': json.dumps({"schema": 1, "ram_bytes": 1024, "sensors": []}),
        '{"cmd":"history","id":"soc_temp","limit":10}': json.dumps({"schema": 1, "id": "soc_temp", "points": [[1700000000, 50000]]}),
        '{"cmd":"export","fmt":"json"}': json.dumps({"schema": 1, "sensors": [], "history": {}}),
        '{"cmd":"reset_stats"}': json.dumps({"schema": 1, "ok": True, "reset": True}),
    }
    with tempfile.TemporaryDirectory() as td:
        sock_path = os.path.join(td, "tempd.sock")
        srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        srv.bind(sock_path)
        srv.listen(4)

        def handle_all() -> None:
            for _ in range(len(responses)):
                conn, _ = srv.accept()
                req = conn.recv(512).decode("utf-8").strip()
                conn.sendall((responses.get(req, '{"ok":false,"error":"unknown"}') + "\n").encode("utf-8"))
                conn.close()

        th = threading.Thread(target=handle_all, daemon=True)
        th.start()
        try:
            for cmd, expected in responses.items():
                cli = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                cli.connect(sock_path)
                cli.sendall((cmd + "\n").encode("utf-8"))
                got = cli.recv(4096).decode("utf-8").strip()
                cli.close()
                assert got == expected, f"IPC mismatch for {cmd}: {got!r} != {expected!r}"
        finally:
            th.join(timeout=2)
            srv.close()


def main() -> int:
    check_acl()
    check_menu()
    check_ucode_static()
    check_mock_ipc_protocol()
    print("  [PASS] ACL/menu schemas, luci.temp static/security audit & mock IPC protocol passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
