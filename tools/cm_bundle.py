"""Stages the Content Manager as a folder that runs without an installed Python:

  python -I tools/cm_bundle.py <out folder> [--exe build-win/f1ce_content_manager.exe] [--python 3.13.5]

<out folder>/
  f1ce_content_manager.exe
  cm_tools/        cm_backend.py, season_pack.py and the modules it imports, wad_names.txt, blender_decals.py
  python/          the official embeddable Python for Windows (python.org, downloaded once into tools/.cache/)

Copy the folder's contents next to the launcher (the program opens its own folder's MODS / PLAYER_HELMETS), or zip
it. Linux / Steam Deck: the program uses the system's python3 (SteamOS has one), so only the exe and cm_tools/.
"""
import argparse
import hashlib
import io
import shutil
import sys
import urllib.request
import zipfile
from pathlib import Path

TOOLS = Path(__file__).resolve().parent
FILES = ['cm_backend.py', 'season_pack.py', 'sg.py', 'gtf.py', 'entities.py', 'dynamics.py', 'wad.py', 'wad_names.txt',
         'blender_decals.py']
DEFAULT_PYTHON = '3.13.5'


def embeddable(version):
    """The zip of the embeddable Python (cached in tools/.cache)."""
    name = f'python-{version}-embed-amd64.zip'
    cached = TOOLS / '.cache' / name
    if not cached.exists():
        url = f'https://www.python.org/ftp/python/{version}/{name}'
        print(f'downloading {url}')
        with urllib.request.urlopen(url, timeout=120) as r:
            data = r.read()
        cached.parent.mkdir(exist_ok=True)
        cached.write_bytes(data)
    data = cached.read_bytes()
    print(f'{name}: {len(data) // 1024} KB, sha256 {hashlib.sha256(data).hexdigest()}')
    return data


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument('out')
    ap.add_argument('--exe', default=str(TOOLS.parent / 'build-win' / 'f1ce_content_manager.exe'))
    ap.add_argument('--python', default=DEFAULT_PYTHON, help='embeddable Python version (Windows)')
    ap.add_argument('--no-python', action='store_true', help='Linux: the system python3 is used')
    a = ap.parse_args(argv)
    out = Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    exe = Path(a.exe)
    if not exe.exists():
        sys.exit(f'{exe} is missing: build the f1ce_content_manager target first')
    shutil.copy2(exe, out / exe.name)
    tools = out / 'cm_tools'
    if tools.exists():
        shutil.rmtree(tools)
    tools.mkdir()
    for f in FILES:
        shutil.copy2(TOOLS / f, tools / f)
    if not a.no_python:
        py = out / 'python'
        if py.exists():
            shutil.rmtree(py)
        with zipfile.ZipFile(io.BytesIO(embeddable(a.python))) as z:
            z.extractall(py)
        if not (py / 'pythonw.exe').exists():
            sys.exit('the embeddable Python has no pythonw.exe')
    size = sum(f.stat().st_size for f in out.rglob('*') if f.is_file())
    print(f'{out}: {size // (1024 * 1024)} MB')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
