"""Exercise the actual UI store with server-derived GPIO recovery metadata."""
import json
from pathlib import Path
import re
import shutil
import subprocess
import unittest


class AutomationStoreTest(unittest.TestCase):
    @unittest.skipUnless(shutil.which('node'), 'Node.js needed for UI-store verification')
    def test_rule_save_loads_normalized_recovery_status(self):
        source = (Path(__file__).resolve().parents[2] / 'web/src/store.js').read_text()
        source = re.sub(r"import \{ signal \} from '@preact/signals';", 'const signal = value => ({value});', source)
        source = re.sub(r'^export ', '', source, flags=re.M)
        harness = '''
import vm from 'node:vm';
import assert from 'node:assert/strict';
const calls = [];
const context = vm.createContext({setTimeout, clearTimeout,
  fetch:async(path, options)=>{
    calls.push([path, options?.method || 'GET']);
    const body = options?.method==='POST' ? {ok:true} :
      {ok:true,rules:[{name:'GPIO',gpio_level:true,restore_pending:true}]};
    return {ok:true,text:async()=>JSON.stringify(body)};
  }});
vm.runInContext(SOURCE, context);
await context.saveRules([{name:'GPIO',expression:'gpio_4'}]);
assert.equal(calls.filter(c=>c[0]==='/api/automation' && c[1]==='GET').length,1);
assert.equal(vm.runInContext('rules.value[0].gpio_level', context),true);
assert.equal(vm.runInContext('rules.value[0].restore_pending', context),true);
'''.replace('SOURCE', json.dumps(source))
        result = subprocess.run([shutil.which('node'), '--input-type=module'], input=harness,
                                text=True, capture_output=True)
        self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == '__main__':
    unittest.main()
