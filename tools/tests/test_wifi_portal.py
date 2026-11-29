"""Execute the shipped setup page's JavaScript with a controlled browser DOM."""
import json
from pathlib import Path
import re
import shutil
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[2]


class WifiPortalTests(unittest.TestCase):
    @unittest.skipUnless(shutil.which("node"), "Node.js is needed for portal behavior verification")
    def test_saved_settings_allow_retry_and_router_selection(self):
        header = (ROOT / "components/captive_portal/wifi_only_index.h").read_text()
        script = re.search(r"<script>(.*?)</script>", header, re.S).group(1)
        harness = """
import vm from 'node:vm';
import assert from 'node:assert/strict';
const elements = {
  setup: {hidden:false}, status:{textContent:''},
  networks:{children:[],appendChild(child){this.children.push(child);}},
};
const document = {getElementById(id){return elements[id];},createElement(){return {};}};
vm.runInNewContext(SCRIPT, {document, URLSearchParams, location:{search:'?save'},
  fetch:async()=>({json:async()=>({aps:[{}, {ssid:'Home Wi-Fi'}]})})});
await new Promise(resolve=>setImmediate(resolve));
assert.equal(elements.setup.hidden,false,'Keep the setup form available if the saved password was wrong');
assert.equal(elements.networks.children[0]?.value,'Home Wi-Fi');
""".replace("SCRIPT", json.dumps(script))
        p = subprocess.run([shutil.which("node"), "--input-type=module"],
                           input=harness, text=True, capture_output=True)
        self.assertEqual(p.returncode, 0, p.stderr)


if __name__ == "__main__":
    unittest.main()
