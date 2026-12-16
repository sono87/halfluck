"""Everything the installer needs besides the HD assets, done without help:

  decomp   the public decomp sources at the pinned commit, with the assets
           unpacked from the user's own ROM (romextract.py) and the Wii patches
           applied; the two sources only SGI cpp understands are preprocessed
           in Python (idocpp.py). No N64 build, no Docker.
  dol      port/halfluck.dol, built with devkitPPC: devkitPro's own shell on
           Windows, DEVKITPPC elsewhere
  ffmpeg   the audio converter: ffmpeg on PATH (or the one given)

Each step is skipped when its result is already there. Needs git, devkitPPC
and ffmpeg.
"""
import os
import shutil
import subprocess
from pathlib import Path

DEVKITPRO_URL = 'https://devkitpro.org/wiki/Getting_Started'
FFMPEG_URL = 'https://ffmpeg.org/download.html'


def upstream(repo, key):
    """A name kept in upstream/names.json (not published)."""
    import json
    return json.loads((repo / 'upstream/names.json').read_text(encoding='utf-8'))[key]


def _run(cmd, log, cwd=None, quiet=False):
    log('    $ ' + ' '.join(str(c) for c in cmd)[:200])
    r = subprocess.run([str(c) for c in cmd], cwd=cwd, stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT, text=True, encoding='utf-8', errors='replace')
    if r.returncode:
        log(r.stdout[-3000:])
        raise SystemExit(f'failed: {" ".join(str(c) for c in cmd)[:200]}')
    return r.stdout


def need(tool, why):
    if not shutil.which(tool):
        raise SystemExit(f'{tool} is not installed; it is needed {why}. Install it and try again.')


def decomp_ready(repo, decomp):
    patched = all((decomp / ('.' + patch)).exists() and (decomp / ('.' + patch)).read_bytes()
                  == (repo / 'patches' / patch).read_bytes().replace(b'\r\n', b'\n')
                  for patch in upstream(repo, 'patches'))   # a newer patch: set the decomp up again
    return ((decomp / 'assets/obseg/ob__ob_end.seg').exists() and (decomp / 'assets/obseg/prop').is_dir()
            and any((repo / 'port/game/pre').glob('*.i')) and patched)


def ensure_decomp(repo, decomp, rom, log):
    if decomp_ready(repo, decomp):
        log('    decomp already built')
        return
    need('git', 'to fetch the decomp sources')
    import idocpp
    import romextract
    commit = (repo / 'patches/DECOMP_COMMIT').read_text().strip()
    if not (decomp / '.git').exists():
        _run(['git', '-c', 'core.autocrlf=false', 'clone', upstream(repo, 'decomp_repo'), decomp], log)
    _run(['git', 'config', 'core.autocrlf', 'false'], log, cwd=decomp)   # LF files, also from git apply
    _run(['git', 'checkout', '-q', '-f', commit], log, cwd=decomp)
    shutil.copy2(rom, decomp / 'baserom.u.z64')
    log('    unpacking the assets from your ROM')
    romextract.extract(decomp, log)
    for patch in upstream(repo, 'patches'):
        p = decomp / ('.' + patch)          # LF copy: a Windows checkout may have made it CRLF
        text = (repo / 'patches' / patch).read_bytes().replace(b'\r\n', b'\n')
        p.write_bytes(text)
        lines = text.decode('utf-8', 'replace').split('\n')
        for prev, line in zip(lines, lines[1:]):     # files the patch creates: start clean
            if prev == '--- /dev/null' and line.startswith('+++ b/'):
                (decomp / line[6:]).unlink(missing_ok=True)
        if subprocess.run(['git', 'apply', '--check', p], cwd=decomp, capture_output=True).returncode == 0:
            _run(['git', 'apply', p], log, cwd=decomp)
    log('    preprocessing the AI and prop tables')
    idocpp.run(decomp, repo / 'port/game/pre')
    log('    decomp ready')


def devkitpro_bash():
    """devkitPro's MSYS2 bash on Windows, if installed."""
    if os.name != 'nt':
        return None
    roots = [os.environ.get('DEVKITPRO_WIN', '')] + [f'{d}:/devkitPro' for d in 'CDEFG']
    for root in roots:
        b = Path(root) / 'msys2/usr/bin/bash.exe' if root else None
        if b and b.exists():
            return str(b)
    return None


def ensure_dol(repo, decomp, log):
    dol = repo / 'port/halfluck.dol'
    srcs = [p for d in ('port/source', 'port/ultra', 'port/gfx', 'port/game', 'port/tools', 'upstream', 'patches') for p in (repo / d).rglob('*')
            if p.is_file() and '__pycache__' not in p.parts]
    if dol.exists() and all(p.stat().st_mtime <= dol.stat().st_mtime for p in srcs):
        log('    boot.dol up to date')
        return dol
    if not dol.exists():                 # a half build may hold another toolchain's paths
        shutil.rmtree(repo / 'port/build', ignore_errors=True)
    msys = devkitpro_bash()
    if msys:
        # devkitPro's own shell on Windows (it sets DEVKITPPC); paths in MSYS form
        def m(p):
            p = Path(p).resolve().as_posix()
            return f'/{p[0].lower()}{p[2:]}' if p[1:2] == ':' else p
        _run([msys, '-lc', f'make -C "{m(repo / "port")}" DECOMP="{m(decomp)}" '
                           f'PYTHON="{m(os.sys.executable)}" -j{os.cpu_count() or 4}'], log)
    elif os.name != 'nt' and os.environ.get('DEVKITPPC') and shutil.which('make'):
        _run(['make', '-C', repo / 'port', f'DECOMP={decomp.as_posix()}',
              f'PYTHON={os.sys.executable}', f'-j{os.cpu_count() or 4}'], log)
    else:
        raise SystemExit(f'devkitPPC is not installed; it builds boot.dol. Get it from {DEVKITPRO_URL}')
    if not dol.exists():
        raise SystemExit('boot.dol was not built')
    log(f'    boot.dol built ({dol.stat().st_size:,} bytes)')
    return dol


def ffmpeg_tool(log, given=''):
    """The audio converter: the given program, or ffmpeg on PATH."""
    if given:
        return given
    if shutil.which('ffmpeg'):
        return 'ffmpeg'
    raise SystemExit(f'ffmpeg is not installed; it converts the music. Get it from {FFMPEG_URL}')
