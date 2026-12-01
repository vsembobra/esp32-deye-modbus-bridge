"""The app's compressed UI must exactly match the independently built www tree."""
import gzip
from pathlib import Path
import re
import tempfile
import unittest


class EmbeddedWebAssetsTest(unittest.TestCase):
    def test_embedded_data_roundtrips_and_generation_is_deterministic(self):
        from tools.embed_web_assets import render_header
        root = Path(__file__).resolve().parents[2] / 'firmware/data/www'
        result = render_header(root)
        self.assertEqual(result, render_header(root))
        arrays = re.findall(r'asset\d+\[\] = \{(.*?)\};', result, re.S)
        files = sorted(path for path in root.rglob('*') if path.is_file() and not path.name.startswith('.'))
        self.assertEqual(len(arrays), len(files))
        for array, file in zip(arrays, files):
            raw = bytes(int(value, 16) for value in re.findall(r'0x([0-9a-f]{2})', array))
            self.assertEqual(gzip.decompress(raw), file.read_bytes())
            self.assertIn('/' + file.relative_to(root).as_posix(), result)

    def test_missing_index_cannot_generate_an_unusable_app(self):
        from tools.embed_web_assets import render_header
        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaises(ValueError):
                render_header(Path(tmp))


if __name__ == '__main__':
    unittest.main()
