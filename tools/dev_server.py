#!/usr/bin/env python3
"""Local UI dev harness: static production UI + synthetic read-only Modbus data."""
import ast
import json
import os
import sys
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
WWW = ROOT / "firmware" / "data" / "www"
PROFILE = sys.argv[2] if len(sys.argv) > 2 else "deye_p3"
prof = json.loads((ROOT / "firmware" / "data" / "profiles" / f"{PROFILE}.json").read_text())
FLOW_VALS = {
    "pv_power_sensor": 0, "grid_power_sensor": 14, "load_power_sensor": 807,
    "battery_power_sensor": 849, "battery_sensor": 81,
}
items = []
for it in prof["items"]:
    o = {k: it[k] for k in ("key", "name", "group") if k in it}
    o["platform"] = it.get("platform", "sensor")
    o["writable"] = it.get("writable", False)
    if it.get("uom"):
        o["uom"] = it["uom"]
    if it.get("lookup"):
        o["options"] = [l["v"] for l in it["lookup"] if "k" in l]
    if o["platform"] == "binary_sensor":
        o["value"] = 1
    elif o["platform"] == "select":
        o["text"] = (o.get("options") or ["?"])[0]
    elif o["platform"] == "time":
        o["text"] = "00:00"
    elif o["platform"] == "datetime":
        o["text"] = "2026-11-11 00:00:00"
    else:
        o["value"] = FLOW_VALS.get(it["key"], 0)
    items.append(o)

STATE = {"ok": True, "uptime_s": 100, "ap_mode": True, "ip": "192.168.4.1",
         "heap": 170000, "time_source": "inverter",
         "firmware": {"version": "mock-1.0", "built": "Dec  1 2026 12:00:00", "slot": "app0",
                      "pending_verification": False, "rolled_back": False,
                      "previous_available": True, "uploading": False},
         "inverters": [{"name": "Inverter", "addr": 1, "profile": PROFILE,
                        "online": True, "items": len(items)}]}
ITEMS = {"ok": True, "profile": PROFILE, "name": "Inverter",
         "layout": prof.get("layout"), "flow": prof.get("flow"), "items": items}
DEVICES = []
INPUTS = []
RULES = []
CONFIG = {"wifi": {"ssid": "HomeNet", "pass": ""},
          "rs485": {"tx": 17, "rx": 18, "de": 8, "baud": 9600},
          "inverters": [{"name": "Inverter", "addr": 1, "profile": PROFILE, "variant": 0}]}
MIME = {".html": "text/html", ".js": "text/javascript", ".css": "text/css",
        ".svg": "image/svg+xml", ".png": "image/png"}


def source_values():
    result = {it["key"]: it.get("text", it.get("value")) for it in ITEMS["items"]}
    result.update({i["id"]: bool(i.get("state")) for i in INPUTS if i.get("known", True)})
    return result


def eval_node(node, values):
    """Small Python-AST evaluator used only by the local development mock."""
    if isinstance(node, ast.Expression):
        return eval_node(node.body, values)
    if isinstance(node, ast.Constant) and isinstance(node.value, (int, float, str, bool)):
        return node.value
    if isinstance(node, ast.Name):
        if node.id in ("true", "false"):
            return node.id == "true"
        if node.id not in values:
            raise ValueError(f"unknown variable: {node.id}")
        return values[node.id]
    if isinstance(node, ast.UnaryOp) and isinstance(node.op, ast.Not):
        value = eval_node(node.operand, values)
        return None if value is None else not bool(value)
    if isinstance(node, ast.BoolOp):
        vals = [eval_node(v, values) for v in node.values]
        if isinstance(node.op, ast.And):
            if any(v is not None and not bool(v) for v in vals):
                return False
            return None if any(v is None for v in vals) else True
        if any(v is not None and bool(v) for v in vals):
            return True
        return None if any(v is None for v in vals) else False
    if isinstance(node, ast.Compare) and len(node.ops) == 1:
        left, right = eval_node(node.left, values), eval_node(node.comparators[0], values)
        if left is None or right is None:
            return None
        op = node.ops[0]
        if isinstance(op, ast.Eq): return left == right
        if isinstance(op, ast.NotEq): return left != right
        if isinstance(op, ast.Lt): return left < right
        if isinstance(op, ast.LtE): return left <= right
        if isinstance(op, ast.Gt): return left > right
        if isinstance(op, ast.GtE): return left >= right
    raise ValueError("unsupported expression")


# Login emulation. Off by default so UI checks need no session; the browser
# check switches it on with POST /api/__mock_auth {"enforce": true}.
AUTH = {"enforce": False, "user": "admin", "password": "admin", "must_change": True, "tokens": set()}


def reset_auth(enforce):
    AUTH.update({"enforce": enforce, "user": "admin", "password": "admin",
                 "must_change": True, "tokens": set()})


class H(BaseHTTPRequestHandler):
    def _json(self, obj, status=200, cookie=None):
        body = json.dumps(obj).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        if cookie is not None:
            self.send_header("Set-Cookie", f"dg_session={cookie}; Path=/; HttpOnly; SameSite=Strict"
                             + ("" if cookie else "; Max-Age=0"))
        self.end_headers()
        self.wfile.write(body)

    def _token(self):
        for part in (self.headers.get("Cookie") or "").split(";"):
            name, _, value = part.strip().partition("=")
            if name == "dg_session": return value
        return ""

    def _session(self, cookie=None):
        if not AUTH["enforce"]:
            return self._json({"ok": True, "logged_in": True, "must_change": False, "user": "admin"})
        logged = self._token() in AUTH["tokens"] if cookie is None else bool(cookie)
        return self._json({"ok": True, "logged_in": logged,
                           "must_change": logged and AUTH["must_change"],
                           **({"user": AUTH["user"]} if logged else {})}, cookie=cookie)

    def _guard(self, path):
        """Same rules as the firmware middleware; returns True when answered."""
        if not AUTH["enforce"] or not path.startswith("/api/"): return False
        if path in ("/api/session", "/api/login", "/api/__mock_auth"): return False
        if self._token() not in AUTH["tokens"]:
            self._json({"ok": False, "error": "login_required"}, 401); return True
        if AUTH["must_change"] and path not in ("/api/password", "/api/logout"):
            self._json({"ok": False, "error": "password_change_required"}, 403); return True
        return False

    def do_GET(self):
        path = self.path.split("?")[0]
        if self._guard(path): return
        if path == "/api/session": return self._session()
        if path == "/api/state": return self._json(STATE)
        if path == "/api/items": return self._json(ITEMS)
        if path == "/api/profiles": return self._json(["deye_hybrid", "deye_p3"])
        if path == "/api/wifiscan":
            return self._json({"ok": True, "running": False, "networks": [
                {"ssid": "HomeNet", "rssi": -48, "secure": True},
                {"ssid": "HomeNet-5G", "rssi": -61, "secure": True},
                {"ssid": "Guest", "rssi": -75, "secure": False}]})
        if path == "/api/devices": return self._json({"ok": True, "devices": DEVICES})
        if path == "/api/inputs": return self._json({"ok": True, "inputs": INPUTS})
        if path == "/api/automation": return self._json({"ok": True, "rules": RULES})
        if path == "/api/config":
            return self._json({"ok": True, "config": CONFIG})
        f = WWW / ("index.html" if path == "/" else path.lstrip("/"))
        if not f.is_file(): f = WWW / "index.html"
        body = f.read_bytes()
        self.send_response(200)
        self.send_header("Content-Type", MIME.get(f.suffix, "application/octet-stream"))
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_POST(self):
        global DEVICES, INPUTS, RULES, CONFIG
        path = self.path.split("?")[0]
        n = int(self.headers.get("Content-Length", 0))
        raw = self.rfile.read(n)
        try: body = json.loads(raw or b"{}")
        except Exception: body = {}
        if self._guard(path): return
        if path == "/api/firmware":
            # Real firmware streams the file into the inactive slot and reboots.
            ok = b'name="firmware"' in raw and b"\xe9" in raw
            return self._json({"ok": ok, "rebooting": ok} if ok else
                              {"ok": False, "error": "not an ESP32 application image"}, 200 if ok else 400)
        if path == "/api/firmware-previous":
            return self._json({"ok": True})
        if path == "/api/__mock_auth":
            reset_auth(bool(body.get("enforce")))
            return self._json({"ok": True})
        if path == "/api/login":
            if body.get("user") != AUTH["user"] or body.get("password") != AUTH["password"]:
                return self._json({"ok": False, "error": "wrong user name or password"}, 401)
            token = os.urandom(16).hex()
            AUTH["tokens"].add(token)
            return self._session(cookie=token)
        if path == "/api/logout":
            AUTH["tokens"].discard(self._token())
            return self._session(cookie="")
        if path == "/api/password":
            if body.get("current") != AUTH["password"]:
                return self._json({"ok": False, "error": "current password is wrong"}, 400)
            if len(body.get("password") or "") < 8 or body.get("password") == "admin":
                return self._json({"ok": False, "error": "password must be 8-64 characters"}, 400)
            AUTH.update({"user": body.get("user") or "admin", "password": body["password"],
                         "must_change": False, "tokens": set()})
            token = os.urandom(16).hex()
            AUTH["tokens"].add(token)
            return self._session(cookie=token)
        if path == "/api/profile-recommendation":
            # Real firmware answers 202 and finishes the job on its worker task.
            return self._json({"ok": True, "done": True, "success": True, "data": {
                "addr": body.get("addr"), "profile": "deye_p3", "variant": 1, "device_type": 6}})
        if path == "/api/config":
            CONFIG = body
            return self._json({"ok": True})
        if path == "/api/read":
            return self._json({"ok": True, "done": True, "req": body.get("req")})
        if path == "/api/expression":
            expression = body.get("expression", "")
            try:
                expression = expression.replace("&&", " and ").replace("||", " or ")
                expression = expression.replace("!=", "@").replace("!", " not ").replace("@", "!=")
                value = eval_node(ast.parse(expression, mode="eval"), source_values())
            except Exception as exc:
                return self._json({"ok": False, "error": str(exc)}, 400)
            state = "UNKNOWN" if value is None else "TRUE" if bool(value) else "FALSE"
            return self._json({"ok": True, "state": state})
        if path == "/api/inputs":
            INPUTS = [{**i, "known": i.get("known", True), "state": i.get("state", False)}
                      for i in body.get("inputs", [])]
            return self._json({"ok": True})
        if path == "/api/devices":
            DEVICES = [{**d, "known": d.get("known", True), "on": d.get("on", False)}
                       for d in body.get("devices", [])]
            return self._json({"ok": True})
        if path == "/api/device":
            for device in DEVICES:
                if device["id"] == body.get("id"): device["on"] = body.get("on", False)
            return self._json({"ok": True, "done": True, "success": True})
        if path == "/api/automation/validate":
            rule = body.get("rule") or {}
            if not rule.get("expression"):
                return self._json({"ok": False, "error": "expression is empty"}, 400)
            by_key = {it["key"]: it for it in ITEMS["items"]}
            actions = []
            for branch, key in (("true", "on_true"), ("false", "on_false")):
                for a in rule.get(key) or []:
                    if a.get("type") == "write":
                        item = by_key.get(a.get("key"), {})
                        actions.append({"branch": branch, "type": "write", "key": a.get("key"),
                                        "name": item.get("name"), "uom": item.get("uom"),
                                        "value": a.get("value"),
                                        "current": item.get("value", item.get("text"))})
                    else:
                        actions.append({"branch": branch, "type": "device", "id": a.get("id"),
                                        "on": a.get("on", False)})
            return self._json({"ok": True, "mode": rule.get("mode", "event"), "actions": actions})
        if path == "/api/automation/check-profile":
            report = [{"name": r.get("name"), "ok": i != 0,
                       **({} if i else {"error": "grid_max_export_power_number: unknown or read-only write target"})}
                      for i, r in enumerate(RULES)]
            return self._json({"ok": True, "done": True, "success": True, "data": {
                "profile": body.get("profile"), "variant": body.get("variant"), "rules": report}})
        if path == "/api/automation":
            RULES = [{**r, "mode": r.get("mode", "event"),
                      "state": r.get("state", "UNKNOWN"),
                      "phase": r.get("phase", "BASELINE"),
                      "confirmed_state": r.get("confirmed_state", "UNKNOWN"),
                      "remaining_s": r.get("remaining_s", 0)} for r in body.get("rules", [])]
            # Same non-fatal check as the firmware: one target, several rules.
            owners = {}
            for r in RULES:
                if r.get("enabled", True) is False: continue
                seen = set()
                for a in (r.get("on_true") or []) + (r.get("on_false") or []):
                    target = (f"parameter {a.get('key')}" if a.get("type") == "write"
                              else f"relay {a.get('id')}")
                    if target not in seen:
                        seen.add(target); owners.setdefault(target, []).append(r.get("name"))
            warnings = [f"{t} is controlled by several rules: {', '.join(n)}"
                        for t, n in owners.items() if len(n) > 1]
            return self._json({"ok": True, "warnings": warnings})
        if path == "/api/write":
            key, value = body.get("key"), body.get("value")
            for it in ITEMS["items"]:
                if it["key"] == key:
                    if it["platform"] in ("select", "time", "datetime"):
                        it["text"] = value
                        it.pop("value", None)
                    else: it["value"] = value
            print(f"mock write: {key} = {value!r}")
            return self._json({"ok": True, "done": True, "success": True})
        if path == "/api/log":
            print("UI:", body.get("msg"))
            return self._json({"ok": True})
        self._json({"ok": True})

    def log_message(self, *args):
        pass


if __name__ == "__main__":
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 7100
    print(f"mock UI on http://localhost:{port} (profile {PROFILE})")
    ThreadingHTTPServer(("127.0.0.1", port), H).serve_forever()
