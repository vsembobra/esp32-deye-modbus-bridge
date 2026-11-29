#!/usr/bin/env python3
"""Render the production UI against the mock API and save desktop/mobile shots."""
import subprocess
import sys
import tempfile
import threading
from http.server import ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import dev_server  # noqa: E402

CHROME = "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome"
OUT = ROOT / "artifacts"
OUT.mkdir(exist_ok=True)

server = ThreadingHTTPServer(("127.0.0.1", 0), dev_server.H)
thread = threading.Thread(target=server.serve_forever, daemon=True)
thread.start()
url = f"http://127.0.0.1:{server.server_address[1]}/"
try:
    for name, size in (("desktop", "1200,900"), ("mobile", "390,844")):
        target = OUT / f"ui-{name}.png"
        with tempfile.TemporaryDirectory() as profile:
            subprocess.run([
                CHROME, "--headless=new", "--disable-gpu", "--no-sandbox",
                "--no-proxy-server", "--hide-scrollbars", "--force-device-scale-factor=1",
                f"--user-data-dir={profile}", f"--window-size={size}",
                "--virtual-time-budget=3000", f"--screenshot={target}", url,
            ], check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
               timeout=30)
        print(target)
finally:
    server.shutdown()
    server.server_close()
    thread.join()
