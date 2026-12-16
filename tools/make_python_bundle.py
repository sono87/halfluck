"""Builds python/ next to Install.bat: a private Python for the installer (Windows).

    python tools/make_python_bundle.py

Run it with the 64-bit python.org Python whose version the bundle should have:
the official embeddable zip of that version is downloaded from python.org, Tk is
copied from this Python (the embeddable zip has none), and Pillow and NumPy are
installed into it as wheels. Install.bat then uses python/python.exe, so the
person installing needs no Python of their own.
"""
import io
import shutil
import subprocess
import sys
import urllib.request
import zipfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
OUT = REPO / 'python'
PACKAGES = ('pillow', 'numpy')
SITECUSTOMIZE = """\
import os
import sys

# python.exe script.py: the script's folder comes first, as in a normal install
# (a ._pth file also sets the isolated flag, so -I cannot be told apart here)
if sys.argv and sys.argv[0] not in ('', '-c', '-m') and os.path.isfile(sys.argv[0]):
    sys.path.insert(0, os.path.dirname(os.path.abspath(sys.argv[0])))
"""


def main():
    if sys.platform != 'win32' or sys.maxsize < 2**32:
        raise SystemExit('run this with 64-bit Python on Windows')
    v = '.'.join(map(str, sys.version_info[:3]))
    base = Path(sys.base_prefix)
    url = f'https://www.python.org/ftp/python/{v}/python-{v}-embed-amd64.zip'
    print('downloading', url)
    data = urllib.request.urlopen(url).read()
    shutil.rmtree(OUT, ignore_errors=True)
    zipfile.ZipFile(io.BytesIO(data)).extractall(OUT)

    # Tk: the embeddable zip leaves it out
    for dll in ('_tkinter.pyd', 'tcl86t.dll', 'tk86t.dll', 'zlib1.dll'):
        if (base / 'DLLs' / dll).exists():
            shutil.copy2(base / 'DLLs' / dll, OUT / dll)
    shutil.copytree(base / 'Lib/tkinter', OUT / 'Lib/tkinter',
                    ignore=shutil.ignore_patterns('__pycache__', 'test*'))
    shutil.copytree(base / 'tcl', OUT / 'tcl', ignore=shutil.ignore_patterns('*.lib', '*.sh', 'nmake'))

    site = OUT / 'Lib/site-packages'
    subprocess.run([sys.executable, '-m', 'pip', 'install', '--quiet', '--target', str(site),
                    '--only-binary=:all:', '--platform', 'win_amd64',
                    '--python-version', f'{sys.version_info[0]}.{sys.version_info[1]}', *PACKAGES],
                   check=True)

    pth = next(OUT.glob('python*._pth'))
    lines = [x for x in pth.read_text().splitlines() if x.strip() and x.strip() != '#import site']
    pth.write_text('\n'.join(lines + ['Lib', 'Lib/site-packages', 'import site']) + '\n')
    # A ._pth file also drops the script's own folder from sys.path, which the
    # installer's scripts need for their sibling modules: put it back.
    (OUT / 'Lib/sitecustomize.py').write_text(SITECUSTOMIZE)

    r = subprocess.run([str(OUT / 'python.exe'), '-c',
                        'import tkinter, PIL, numpy; tkinter.Tcl(); print("ok")'],
                       capture_output=True, text=True)
    if r.stdout.strip() != 'ok':
        raise SystemExit('the bundle does not work:\n' + r.stderr)
    size = sum(f.stat().st_size for f in OUT.rglob('*') if f.is_file())
    print(f'python/ ready: Python {v} with Tk, {", ".join(PACKAGES)} ({size / 2**20:.0f} MB)')


if __name__ == '__main__':
    main()
