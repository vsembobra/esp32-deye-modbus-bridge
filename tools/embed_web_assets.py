"""Embed the built Full UI without replacing users' LittleFS on app updates."""
import argparse
import gzip
import io
import json
import os
from pathlib import Path
import tempfile

MIMES = {'.html': 'text/html', '.js': 'text/javascript', '.css': 'text/css',
         '.svg': 'image/svg+xml', '.png': 'image/png', '.ico': 'image/x-icon'}


def render_header(root):
    if not (root / 'index.html').is_file():
        raise ValueError('Build the web UI first: missing www/index.html')
    lines = ['// Generated at build time by tools/embed_web_assets.py.', '#pragma once',
             '#include <cstddef>', '#include <cstdint>', '#include <cstring>',
             'namespace embeddedWeb {',
             'struct Asset { const char* path; const char* mime; const uint8_t* data; size_t size; };']
    files = sorted(path for path in root.rglob('*') if path.is_file() and not path.name.startswith('.'))
    for index, path in enumerate(files):
        buffer = io.BytesIO()
        # GzipFile fixes the platform byte too; no filename or timestamp enters
        # the image, so separate builds of the same www tree are identical.
        with gzip.GzipFile(fileobj=buffer, mode='wb', mtime=0, filename='') as stream:
            stream.write(path.read_bytes())
        data = buffer.getvalue()
        lines.append(f'static const uint8_t asset{index}[] = {{')
        for start in range(0, len(data), 24):
            lines.append('  ' + ','.join(f'0x{byte:02x}' for byte in data[start:start + 24]) + ',')
        lines.append('};')
    lines.append('static const Asset assets[] = {')
    for index, path in enumerate(files):
        url = '/' + path.relative_to(root).as_posix()
        mime = MIMES.get(path.suffix, 'application/octet-stream')
        lines.append(f'  {{{json.dumps(url)}, {json.dumps(mime)}, asset{index}, sizeof(asset{index})}},')
    lines += ['};', 'inline const Asset* find(const char* path) {',
              '  if (!std::strcmp(path, "/")) path = "/index.html";',
              '  for (const auto& asset : assets)',
              '    if (!std::strcmp(path, asset.path)) return &asset;',
              '  return nullptr;', '}', '}  // namespace embeddedWeb', '']
    return '\n'.join(lines)


def generate(root):
    output = root / 'firmware/src/WebAssets.generated.h'
    data = render_header(root / 'firmware/data/www')
    if output.exists() and output.read_text() == data:
        return
    with tempfile.NamedTemporaryFile(mode='w', dir=output.parent, delete=False) as file:
        temporary = Path(file.name)
        file.write(data)
    try:
        os.replace(temporary, output)
    finally:
        temporary.unlink(missing_ok=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--check', action='store_true')
    args = parser.parse_args()
    project = Path(__file__).resolve().parents[1]
    if args.check:
        output = project / 'firmware/src/WebAssets.generated.h'
        if not output.exists() or output.read_text() != render_header(project / 'firmware/data/www'):
            raise SystemExit('Embedded UI is stale; run tools/embed_web_assets.py')
    else:
        generate(project)
else:
    try:
        Import('env')  # provided by PlatformIO/SCons for the pre-build hook
    except NameError:
        pass  # ordinary import from the host tests
    else:
        generate(Path(env.subst('$PROJECT_DIR')).parent)
