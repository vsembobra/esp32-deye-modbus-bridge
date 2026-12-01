"""Settings migration across the Full layout change and network updates."""
import json
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import sys
import tempfile
import threading
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from tools.fs_migrate import USER_FILES, prepare_data_dir, read_user_files  # noqa: E402
from tools.ota_upload import OtaError, update  # noqa: E402


class FakeFlash:
    """Partition contents behind the SerialDevice.read() interface."""
    def __init__(self, offset, image):
        self.offset, self.image, self.reads = offset, image, 0

    def read(self, offset, size):
        self.reads += 1
        start = offset - self.offset
        return self.image[start:start + size]


class MigrationTests(unittest.TestCase):
    def make_fs(self, files, size=0x570000):
        from littlefs import LittleFS
        fs = LittleFS(block_size=4096, block_count=size // 4096)
        fs.mkdir("profiles")
        with fs.open("profiles/deye_p3.json", "wb") as handle:
            handle.write(b"x" * 100000)
        for name, content in files.items():
            with fs.open(name, "wb") as handle:
                handle.write(content)
        return bytes(fs.context.buffer)

    def test_reads_only_user_files_on_demand(self):
        files = {"config.json": b'{"wifi":{"ssid":"home"}}', "automation.json": b"[]",
                 "inputs.json": b"[]"}
        flash = FakeFlash(0x290000, self.make_fs(files))
        found, blocks = read_user_files(flash, 0x290000, 0x570000, log=lambda *_: None)
        self.assertEqual(found, files)
        self.assertLess(blocks, 16)  # not the 25 blocks of the profile, not the whole partition
        self.assertEqual(blocks, flash.reads)

    def test_data_dir_contains_bundled_files_and_preserved_settings(self):
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "src"
            (source / "profiles").mkdir(parents=True)
            (source / "profiles/p.json").write_text("{}")
            target = prepare_data_dir(source, Path(tmp) / "dst", {"config.json": b"{}"})
            self.assertTrue((target / "profiles/p.json").is_file())
            self.assertEqual((target / "config.json").read_bytes(), b"{}")
        self.assertIn("devices.json", USER_FILES)


class Handler(BaseHTTPRequestHandler):
    state = {}

    def log_message(self, *args):
        pass

    def reply(self, code, payload, cookie=None):
        body = json.dumps(payload).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        if cookie:
            self.send_header("Set-Cookie", f"dg_session={cookie}; Path=/; HttpOnly")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def authorized(self):
        return "dg_session=token" in (self.headers.get("Cookie") or "")

    def do_GET(self):
        s = self.state
        if not self.authorized():
            return self.reply(401, {"ok": False, "error": "login_required"})
        s["polls"] += 1
        rebooted = s["uploaded"] and s["polls"] > 2
        return self.reply(200, {"ok": True, "uptime_s": 5 if rebooted else 1000,
                                "firmware": {"version": "new" if rebooted else "old",
                                             "slot": "app1" if rebooted else "app0",
                                             "pending_verification": rebooted}})

    def do_POST(self):
        s = self.state
        body = self.rfile.read(int(self.headers.get("Content-Length", 0)))
        if self.path == "/api/login":
            data = json.loads(body)
            if data != {"user": "admin", "password": s["password"]}:
                return self.reply(401, {"ok": False, "error": "wrong user name or password"})
            return self.reply(200, {"ok": True, "logged_in": True, "must_change": s["must_change"]},
                              cookie="token")
        if self.path == "/api/firmware":
            if not self.authorized():
                return self.reply(401, {"ok": False, "error": "login_required"})
            s["uploaded"] = s["firmware"] in body and b'name="firmware"' in body
            return self.reply(200 if s["uploaded"] else 400, {"ok": s["uploaded"]})
        return self.reply(404, {"ok": False})


class OtaUploadTests(unittest.TestCase):
    def setUp(self):
        Handler.state = {"password": "s3cret-pass", "must_change": False, "uploaded": False,
                         "polls": 0, "firmware": b"\xe9" + b"\x01" * 3000}
        self.server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        self.addCleanup(self.server.server_close)
        self.addCleanup(self.server.shutdown)
        self.host = f"127.0.0.1:{self.server.server_address[1]}"
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.firmware = Path(self.tmp.name) / "firmware.bin"
        self.firmware.write_bytes(Handler.state["firmware"])

    def test_upload_and_wait_for_the_new_firmware(self):
        status = update(self.host, self.firmware, "admin", "s3cret-pass", log=lambda *_: None,
                        reboot_timeout=10, poll=0.01)
        self.assertTrue(Handler.state["uploaded"])
        self.assertEqual(status["slot"], "app1")

    def test_wrong_password_and_default_password_are_reported(self):
        with self.assertRaisesRegex(OtaError, "wrong"):
            update(self.host, self.firmware, "admin", "nope", log=lambda *_: None)
        Handler.state["must_change"] = True
        with self.assertRaisesRegex(OtaError, "default password"):
            update(self.host, self.firmware, "admin", "s3cret-pass", log=lambda *_: None)
        self.assertFalse(Handler.state["uploaded"])

    def test_non_firmware_file_is_rejected_locally(self):
        self.firmware.write_bytes(b"PK\x03\x04 not a firmware")
        with self.assertRaises(OtaError):
            update(self.host, self.firmware, "admin", "s3cret-pass", log=lambda *_: None)


if __name__ == "__main__":
    unittest.main()
