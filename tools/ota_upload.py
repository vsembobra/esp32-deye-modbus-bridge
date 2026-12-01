"""Firmware update over the network: log in, upload firmware.bin, wait for
the gateway to come back with the new version."""
from __future__ import annotations

from http.cookiejar import CookieJar
import json
from pathlib import Path
import time
import urllib.error
import urllib.request
import uuid


class OtaError(RuntimeError):
    pass


class Gateway:
    def __init__(self, host: str, timeout: float = 15):
        self.base = host.rstrip("/") if host.startswith(("http://", "https://")) else f"http://{host}"
        self.timeout = timeout
        self.opener = urllib.request.build_opener(urllib.request.HTTPCookieProcessor(CookieJar()))

    def call(self, path: str, body: bytes | None = None, content_type: str = "application/json",
             timeout: float | None = None) -> dict:
        request = urllib.request.Request(self.base + path, data=body, method="POST" if body is not None else "GET")
        if body is not None:
            request.add_header("Content-Type", content_type)
        try:
            with self.opener.open(request, timeout=timeout or self.timeout) as response:
                return json.loads(response.read() or b"{}")
        except urllib.error.HTTPError as error:
            try:
                message = json.loads(error.read()).get("error")
            except (ValueError, AttributeError):
                message = None
            raise OtaError(message or f"HTTP {error.code}") from None

    def login(self, user: str, password: str) -> None:
        session = self.call("/api/login", json.dumps({"user": user, "password": password}).encode())
        if session.get("must_change"):
            raise OtaError("the gateway still uses the default password: set your own in the web UI first")

    def state(self) -> dict:
        return self.call("/api/state")

    def upload(self, firmware: bytes, name: str = "firmware.bin") -> dict:
        boundary = uuid.uuid4().hex
        body = (f"--{boundary}\r\nContent-Disposition: form-data; name=\"firmware\"; "
                f"filename=\"{name}\"\r\nContent-Type: application/octet-stream\r\n\r\n").encode()
        body += firmware + f"\r\n--{boundary}--\r\n".encode()
        return self.call("/api/firmware", body, f"multipart/form-data; boundary={boundary}", timeout=300)


def update(host: str, firmware_path: Path, user: str, password: str, log=print,
           reboot_timeout: float = 180, poll: float = 2.0) -> dict:
    """Returns the firmware status reported by the gateway after the reboot."""
    firmware = Path(firmware_path).read_bytes()
    if not firmware or firmware[0] != 0xE9:
        raise OtaError(f"{firmware_path} does not look like an ESP32 firmware image")
    gateway = Gateway(host)
    gateway.login(user, password)
    before = gateway.state()
    log(f"Gateway {host}: version {before.get('firmware', {}).get('version', '?')}, "
        f"slot {before.get('firmware', {}).get('slot', '?')}")
    log(f"Uploading {len(firmware)} bytes…")
    gateway.upload(firmware, Path(firmware_path).name)
    log("The gateway accepted and verified the image, rebooting…")
    deadline = time.monotonic() + reboot_timeout
    time.sleep(min(5.0, poll * 2))
    while time.monotonic() < deadline:
        try:
            after = gateway.state()
            if after.get("uptime_s", 1 << 30) < before.get("uptime_s", 0) or \
               after.get("firmware", {}).get("slot") != before.get("firmware", {}).get("slot"):
                return after.get("firmware", {})
        except (OtaError, OSError):
            pass  # still rebooting
        time.sleep(poll)
    raise OtaError("the gateway did not come back after the reboot; check it locally")
