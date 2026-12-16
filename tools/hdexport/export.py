"""Build and install Half Luck for the Wii from files you own.

    python tools/hdexport/export.py --rom <your N64 ROM (.z64)> \
        --source <your remaster download: the .zip, the package in it, or the
                  extracted folder> --dest <root of the Wii SD card / USB stick> \
        [--cheats] [--levels] [--fps] [--n64pad]

Or start tools/hdexport/wizard.py for the same thing with a window.

What it does
  1. Opens your remaster download (zip -> package -> files).
  2. Prepares textures and models from those files (extract/, run against the
     decomp's own tables and assets).
  3. Repeats, in order, the steps the release HD files were built with
     (tools/hdexport/chain): textures, levels, props, characters, weapons,
     pickups, the N64/HD pairing, the per-level object passes, watch and cuffs,
     level fixes, multiplayer, intro, music and sound effects.
  4. Installs everything to <dest>/apps/halfluck: boot.dol, meta.xml, icon.png,
     your ROM, the HD files, and the option files you picked (cheats, fps).

Other options
  --decomp     the decomp checkout scripts/setup-decomp.sh prepared (default ./decomp)
  --dol        the boot.dol to install (default port/halfluck.dol)
  --xex        an unencrypted default.xex, when the one in the download is
               encrypted: props, weapons and fog are read from it
  --work       scratch folder (default ./hdexport-work, about 6 GB)
  --ffmpeg     ffmpeg for the audio steps (default: ffmpeg on PATH, else Docker)
  --remaster, --hdassets  an already extracted remaster folder / prepared assets,
               instead of --source
  --out        where the HD files go (default <dest>/apps/halfluck)
  --reference  an earlier install folder to compare the HD files with
Nothing read or written here belongs in this repository.
"""
import argparse
import hashlib
import os
import shutil
import subprocess
import sys
import time
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
sys.path.insert(0, str(HERE))
import common  # noqa: E402
os.environ.setdefault('HALFLUCK_UPSTREAM', str(REPO / 'upstream/names.json'))
import gamecode  # noqa: E402

ROM_SHA1 = 'abe01e4aeb033b6c0836819f549c791b26cfde83'
# The remaster release: its console package (content id, and SHA-1 of the whole file)
PACKAGE_ID = '30BA92710985645EF623D4A6BA9E8EFFAEC62617'
PACKAGE_SHA1 = 'cdf32c739b5349bc03b53efd89a26a2ca8e8d970'


XEX_NOTE = ('the default.xex in the download is encrypted. Give --xex (installer, Advanced: '
            '"Unencrypted default.xex"): an unencrypted default.xex is required for the HD '
            'props, the HD weapons in hand, player items and fog.')


def xex_encrypted(path):
    """True if an XEX2 executable is encrypted (file-format descriptor, key 0x3FF)."""
    data = Path(path).read_bytes()[:0x10000]
    if data[:4] != b'XEX2':
        raise SystemExit(f'{path} is not an executable of the supported title')
    for i in range(int.from_bytes(data[0x14:0x18], 'big')):
        key = int.from_bytes(data[0x18 + i * 8:0x1C + i * 8], 'big')
        if key == 0x3FF:
            fmt = int.from_bytes(data[0x1C + i * 8:0x20 + i * 8], 'big')
            return int.from_bytes(data[fmt + 4:fmt + 6], 'big') != 0
    return True


def verify_package(path):
    """Refuse anything but the supported release package."""
    with open(path, 'rb') as f:
        head = f.read(0x400)
        if head[:4] != b'LIVE' or head[0x32C:0x340].hex().upper() != PACKAGE_ID:
            raise SystemExit(f'{path} is not the supported release package')
        f.seek(0)
        h = hashlib.sha1()
        for block in iter(lambda: f.read(1 << 20), b''):
            h.update(block)
    if h.hexdigest() != PACKAGE_SHA1:
        raise SystemExit(f'{path}: the release package is damaged (SHA-1 does not match)')
    log('    remaster release verified (SHA-1 matches)')
HUD_DROP = (0x08B7, 0x08B8, 0x08BC)      # remaster HUD art that does not fit the N64 HUD
FINAL_DROP = (0x05E5,)                   # bg/water2: brown remaster sea on Frigate
WINDOWS = (('window', 'window'), ('window_cor11', 'windowcor11'),
           ('window_lib_lg1', 'windowliblg1'), ('window_lib_sm1', 'windowlibsm1'))
# Folders the chain steps read their "current build" from: all are the one
# growing build folder, filled step by step.
BASES = ('campaign-gx-facility-head', 'campaign-paired-verified', 'campaign-runway-surface-objects',
         'campaign-bunker-silo-final', 'campaign-coverage-test', 'campaign-complete-watch-depth',
         'campaign-geometry-verified-final', 'campaign-intro-verified')
OVERLAY_DECALS = ('facility.gwl',)
RELEASE_FILES = ('*.gwl', 'fog.bin', 'textures.gxt', 'hdsfx.gwa', 'hdmusic/*.pcm')


def log(*a):
    print(*a, flush=True)


def is_link(p):
    p = Path(p)
    return p.is_symlink() or (hasattr(os.path, 'isjunction') and os.path.isjunction(p))


def remove(p):
    """Delete p; links (junctions) are removed without touching what they point at."""
    p = Path(p)
    if is_link(p):
        os.rmdir(p) if os.name == 'nt' and p.is_dir() else os.unlink(p)
    elif p.is_dir():
        for child in p.iterdir():
            remove(child)
        p.rmdir()
    elif p.exists():
        p.unlink()


def link(dst, src):
    """dst becomes a directory link to src (a junction on Windows)."""
    dst, src = Path(dst), Path(src).resolve()
    if is_link(dst) or dst.exists():
        remove(dst)
    dst.parent.mkdir(parents=True, exist_ok=True)
    if os.name == 'nt':
        subprocess.run(['cmd', '/c', 'mklink', '/J', str(dst), str(src)], check=True,
                       stdout=subprocess.DEVNULL)
    else:
        os.symlink(src, dst, target_is_directory=True)


class Run:
    def __init__(self, a):
        self.a = a
        self.W = a.work.resolve()
        self.w = self.W / 'work'
        self.app = self.W / 'app'
        self.steps = self.W / 'steps'

    # -------------------------------------------------------------- helpers
    def py(self, script, *args, cwd=None):
        cmd = [sys.executable, str(script), *map(str, args)]
        r = subprocess.run(cmd, cwd=cwd or self.W, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           text=True, encoding='utf-8', errors='replace',
                           env=dict(os.environ, PYTHONIOENCODING='utf-8'))
        name = Path(script).stem
        (self.W / 'logs').mkdir(exist_ok=True)
        (self.W / 'logs' / f'{name}.log').write_text(r.stdout, encoding='utf-8')
        if r.returncode:
            log(r.stdout[-3000:])
            raise SystemExit(f'step {name} failed (log: {self.W / "logs" / (name + ".log")})')
        tail = [l for l in r.stdout.splitlines() if l.strip()]
        if tail:
            log('   ', tail[-1][:160])

    def step(self, name, *args, **kw):
        self.py(self.steps / f'{name}.py', *args, **kw)

    def merge(self, folder, *patterns):
        for pattern in patterns or ('*.gwl',):
            for f in sorted((self.w / folder).glob(pattern)):
                shutil.copy2(f, self.app / f.name)

    def ffmpeg(self, folder, script):
        tool = self.a.ffmpeg = gamecode.ffmpeg_tool(log, self.a.ffmpeg)
        if tool.startswith('docker:'):
            subprocess.run(['docker', 'run', '--rm', '-v', f'{folder}:/a', tool[7:], 'sh', '-c',
                            'set -e; ' + script('/a', 'ffmpeg')], check=True)
        else:
            sh = shutil.which('bash') or 'sh'
            subprocess.run([sh, '-c', 'set -e; ' + script(Path(folder).as_posix(), tool)], check=True)

    # -------------------------------------------------------------- stages
    def gamecode(self):
        a = self.a
        if hashlib.sha1(a.rom.read_bytes()).hexdigest() != ROM_SHA1:
            raise SystemExit('--rom is not the US cartridge (sha1 abe01e4a...)')
        gamecode.ensure_decomp(REPO, a.decomp, a.rom, log)
        if not a.dol:
            a.dol = gamecode.ensure_dol(REPO, a.decomp, log)

    def source(self):
        if not getattr(self.a, 'extract', None):
            self.a.extract = tool_root(self.a)
        """Resolve --source into an extracted folder and the prepared assets."""
        a = self.a
        self.W.mkdir(parents=True, exist_ok=True)
        if a.source and not a.remaster:
            src = a.source.resolve()
            if src.is_dir() and (src / 'files').is_dir():
                a.remaster = src
            else:
                tree = self.W / 'remaster-files'
                stamp = f'{src} {src.stat().st_size} {int(src.stat().st_mtime)}'
                if (tree / '.done').exists() and (tree / '.done').read_text() == stamp:
                    log('    remaster files already extracted')
                else:
                    import stfs
                    remove(tree)
                    package = src
                    if zipfile.is_zipfile(src):
                        with zipfile.ZipFile(src) as z:
                            big = max(z.infolist(), key=lambda i: i.file_size)
                            package = self.W / 'package.tmp'
                            log(f'    unzipping {Path(big.filename).name} ({big.file_size // 2**20} MB)')
                            with z.open(big) as fi, open(package, 'wb') as fo:
                                shutil.copyfileobj(fi, fo, 1 << 20)
                    verify_package(package)
                    n = stfs.Stfs(package).extract_all(tree)
                    if package != src:
                        package.unlink()
                    (tree / '.done').write_text(stamp)
                    log(f'    {n} files extracted')
                a.remaster = tree
        if not a.remaster:
            raise SystemExit('give --source (or --remaster)')
        if a.xex and xex_encrypted(a.xex):
            raise SystemExit(f'{a.xex} is encrypted; --xex needs an unencrypted default.xex')
        if not a.xex and xex_encrypted(a.remaster / 'default.xex'):
            raise SystemExit(XEX_NOTE)
        if not a.hdassets:
            out = self.W / 'prepared-assets'
            code = hashlib.sha1(b''.join(f.read_bytes() for f in sorted((HERE / 'extract').rglob('*'))
                                         if f.is_file() and '__pycache__' not in f.parts)).hexdigest()
            stamp = f'{a.remaster} {code} {a.xex}'
            if (out / '.done').exists() and (out / '.done').read_text() == stamp:
                log('    assets already prepared')
            else:
                remove(out)
                self.py(HERE / 'prepare_assets.py', '--root', a.extract, '--tree', a.remaster,
                        '--rom', a.rom, '--out', out, '--scratch', self.W / 'prepare-scratch',
                        *(['--xex', a.xex] if a.xex else []))
                remove(self.W / 'prepare-scratch')
                (out / '.done').write_text(stamp)
            a.hdassets = out

    def prepare(self):
        a = self.a
        rom = a.rom.read_bytes()
        if hashlib.sha1(rom).hexdigest() != ROM_SHA1:
            raise SystemExit('--rom is not the US cartridge (sha1 abe01e4a...)')
        for need in (a.hdassets / 'texpacks/remaster', a.hdassets / 'worldassets/remaster/background',
                     a.remaster / 'files', a.remaster / 'music.xwb', a.remaster / 'sfx.xwb',
                     a.extract / 'tools/worldasset/prepare.py', a.decomp / 'assets/obseg/prop'):
            if not need.exists():
                raise SystemExit(f'missing input: {need}')
        if a.fresh:
            for sub in ('work', 'app', 'steps', 'outputs', 'logs'):
                remove(self.W / sub)
        for d in (self.w, self.app, self.steps, self.W / 'outputs'):
            d.mkdir(parents=True, exist_ok=True)
        tokens = {'@CHAIN@': self.W.as_posix(), '@HDASSETS@': a.hdassets.resolve().as_posix(),
                  '@DECOMP@': a.decomp.resolve().as_posix(),
                  '@UPSTREAM@': Path(os.environ['HALFLUCK_UPSTREAM']).resolve().as_posix()}

        def stage(src, dst):
            text = src.read_text(encoding='utf-8')
            for k, v in tokens.items():
                text = text.replace(k, v)
            dst.write_text(text, encoding='utf-8')
        for f in (HERE / 'chain').glob('*.py'):
            stage(f, self.w / 'levelboot.py' if f.name == 'levelboot.py' else self.steps / f.name)
        (self.w / 'pc-hd').mkdir(exist_ok=True)
        for f in (HERE / 'chain/pc-hd').iterdir():
            if f.is_dir():                      # __pycache__ and the like
                continue
            if f.suffix == '.py':
                stage(f, self.w / 'pc-hd' / f.name)
            else:
                shutil.copy2(f, self.w / 'pc-hd' / f.name)
        link(self.w / 'retail-tools/extract', a.extract)
        link(self.w / 'retail-paired-source', a.remaster)
        link(self.w / 'pc-hd-input/Bean/files', a.remaster / 'files')
        link(self.w / 'campaign-hd/port', REPO / 'port')
        src = self.w / 'retail-source'
        for rel in (REPO / 'upstream/retail_subset.txt').read_text().split():
            (src / rel).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(a.remaster / rel, src / rel)
        shutil.copy2(a.remaster / 'default.xex', src / 'default.xex')
        (self.app / 'rom.z64').write_bytes(rom)
        for base in BASES:
            link(self.w / base / 'sdroot/apps/halfluck', self.app)
        (self.w / 'campaign-hd/bundles').mkdir(parents=True, exist_ok=True)

    def textures(self):
        import base_textures
        w = self.w
        (w / 'textures-161.gxt').write_bytes(common.write_gxt(base_textures.build(self.a.hdassets / 'texpacks/remaster')))
        log('    161 base textures')
        self.step('build-enhanced-pack', w / 'textures-all.gxt')
        self.py(w / 'pc-hd/build_gx_verified.py')
        live = w / 'campaign-audit-live-0/sdroot/apps/halfluck'
        live.mkdir(parents=True, exist_ok=True)
        shutil.copy2(w / 'pc-hd-new.gxt', live / 'textures.gxt')
        self.step('build-retail-textures')
        base = common.read_gxt((w / 'pc-hd-new.gxt').read_bytes())
        retail = common.read_gxt((w / 'campaign-hd/retail-textures.gxt').read_bytes())
        for line in (HERE / 'expanded_texture_ids.txt').read_text().split():
            base[int(line, 16)] = retail[int(line, 16)]
        expanded = w / 'campaign-audit-expanded-live-0/sdroot/apps/halfluck'
        expanded.mkdir(parents=True, exist_ok=True)
        (expanded / 'textures.gxt').write_bytes(common.write_gxt(base))
        self.step('build-retail-textures-next')
        final = common.read_gxt((w / 'campaign-hd/retail-textures.gxt').read_bytes())
        for key in HUD_DROP:
            final.pop(key, None)
        (self.app / 'textures.gxt').write_bytes(common.write_gxt(final))
        log(f'    textures.gxt: {len(final)} textures')

    def worlds(self):
        common.port_tools()
        import build_dam_world as world
        n = 0
        for f in sorted((self.a.hdassets / 'worldassets/remaster/background').glob('*.slwa')):
            try:
                (self.app / (f.stem + '.gwl')).write_bytes(world.build(f))
                n += 1
            except Exception as exc:  # a background this port does not draw
                log('    level', f.stem, 'skipped:', exc)
        log(f'    {n} levels')
        # Stage fog colour and distance, derived from the user's own executable.
        env = self.a.hdassets / 'worldassets/remaster/environment.slen'
        if env.is_file():
            shutil.copy2(env, self.app / 'fog.bin')
            log('    stage fog table installed')

    def models(self):
        w, a = self.w, self.a
        common.port_tools()
        sys.path.insert(0, str(a.extract / 'tools/worldasset'))
        import prepare
        import build_dam_props as props
        out = w / 'retail-converted'
        for item, source in WINDOWS:
            prepare.convert_prop(item, source, str(w / 'retail-source'), str(out))
        (out / 'remaster/background').mkdir(parents=True, exist_ok=True)
        shutil.copy2(a.hdassets / 'worldassets/remaster/background/temple.slwa', out / 'remaster/background')
        bundles = w / 'campaign-hd/bundles'
        (bundles / 'dam-props.gwl').write_bytes(
            props.build(a.hdassets / 'worldassets', a.decomp / 'assets/obseg/prop'))
        self.step('build-campaign-model-inventory')
        self.step('build-campaign-model-inventory', '--glass-only')
        self.step('add-retail-pickups')
        shutil.copytree(w / 'pickups', self.app, dirs_exist_ok=True)
        for f in bundles.glob('a??.gwl'):
            shutil.copy2(f, self.app / f.name)

    def paired(self):
        self.step('paired-wii-assets')
        self.merge('campaign-paired-assets')

    def runway(self):
        self.step('runway-assets')
        self.merge('campaign-runway-surface-assets', '*.gwl', 'textures.gxt')

    def bunker(self):
        self.step('next-level-assets')
        self.merge('campaign-bunker-silo-assets')

    def coverage(self):
        self.step('coverage-csv')
        self.step('coverage-assets')
        self.merge('campaign-coverage-assets')

    def complete(self):
        for s in ('complete-watch-assets', 'complete-tail-assets', 'complete-monitors'):
            self.step(s)
        self.merge('campaign-complete-assets', '*.gwl', 'textures.gxt')

    def fixes(self):
        self.step('build-watch-cuffs')
        self.step('fix-wii-scene-banks', cwd=self.steps)
        self.merge('campaign-hd-cuffs-assets')
        self.merge('campaign-geometry-fixes')

    def multiplayer(self):
        self.step('multiplayer-arenas', cwd=self.steps)
        self.step('multiplayer-arenas', 'multitemple', cwd=self.steps)
        self.step('multiplayer-models', cwd=self.steps)
        self.merge('campaign-multiplayer-assets')

    def intro(self):
        for s in ('wii-intro-assets', 'wii-cast-assets', 'wii-cast-props'):
            self.step(s, cwd=self.steps)
        self.merge('campaign-intro-cast-assets')

    def audio(self):
        w, a = self.w, self.a
        audio = w / 'campaign-remaster-audio'
        (audio / 'banks').mkdir(parents=True, exist_ok=True)
        (audio / 'decoded').mkdir(exist_ok=True)
        for n in ('music.xwb', 'music.xsb', 'sfx.xwb', 'sfx.xsb'):
            shutil.copy2(a.remaster / n, audio / 'banks' / n)
        self.step('wii-remaster-music', 'export', audio / 'banks/music.xwb', audio / 'xma', cwd=self.steps)
        self.ffmpeg(audio, lambda d, f: f'for src in {d}/xma/*.xma; do name=${{src##*/}}; '
                    f'{f} -y -v error -i "$src" -ar 24000 -f s16be "{d}/decoded/${{name%.xma}}.pcm"; done')
        self.step('wii-remaster-music', 'pack', audio / 'banks/music.xwb', audio / 'decoded', audio / 'hdmusic',
                  cwd=self.steps)
        sfx = w / 'campaign-remaster-sfx'
        self.step('wii-remaster-sfx', 'prepare', cwd=self.steps)
        (sfx / 'encoded').mkdir(parents=True, exist_ok=True)
        self.ffmpeg(sfx, lambda d, f: f'for src in {d}/source/*.s16; do name=${{src##*/}}; '
                    f'{f} -y -v error -f s16be -ar 44100 -ac 1 -i "$src" -ar 22050 -c:a adpcm_ima_wav '
                    f'-block_size 128 "{d}/encoded/${{name%.s16}}.wav"; done')
        self.step('wii-remaster-sfx', 'pack', cwd=self.steps)
        shutil.copy2(sfx / 'hdsfx.gwa', self.app / 'hdsfx.gwa')
        if (self.app / 'hdmusic').exists():
            remove(self.app / 'hdmusic')
        shutil.copytree(audio / 'hdmusic', self.app / 'hdmusic')

    def finish(self):
        tex = common.read_gxt((self.app / 'textures.gxt').read_bytes())
        for key in FINAL_DROP:
            tex.pop(key, None)
        (self.app / 'textures.gxt').write_bytes(common.write_gxt(tex))
        # Coplanar opaque overlays fight in GX's fixed-point depth on a Wii:
        # give them a decal copy that is drawn on top with a depth bias.
        # Facility only until the other levels are checked on a Wii.
        common.port_tools()
        import gwl_overlays
        for f in sorted(self.app.glob('*.gwl')):
            if f.name in OVERLAY_DECALS and f.read_bytes()[:4] == b'GWLV':
                n = gwl_overlays.process(f)
                if n:
                    log(f'    {f.name}: {n} overlay triangles as decals')
        out = self.a.out
        out.mkdir(parents=True, exist_ok=True)
        n = 0
        for pattern in RELEASE_FILES:
            for f in sorted(self.app.glob(pattern)):
                dst = out / f.relative_to(self.app)
                dst.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(f, dst)
                n += 1
        log(f'    {n} files in {out}')

    def install(self):
        a, out = self.a, self.a.out
        dol = a.dol or REPO / 'port' / 'halfluck.dol'
        if not dol.exists():
            raise SystemExit(f'no boot.dol at {dol}')
        shutil.copy2(dol, out / 'boot.dol')
        for name in ('meta.xml', 'icon.png'):
            if (REPO / 'meta' / name).exists():
                shutil.copy2(REPO / 'meta' / name, out / name)
        shutil.copy2(a.rom, out / 'rom.z64')
        for flag, name in (('cheats', 'cheats'), ('levels', 'alllevels'), ('fps', 'fps'), ('n64pad', 'n64layout')):
            f = out / name
            if getattr(a, flag):
                f.write_bytes(b'')
            elif f.exists():
                f.unlink()
        on = [f for f in ('cheats', 'levels', 'fps', 'n64pad') if getattr(a, f)]
        log(f'    installed in {out}' + (f' with {", ".join(on)}' if on else ''))


STAGES = ('gamecode', 'source', 'prepare', 'textures', 'worlds', 'models', 'paired', 'runway', 'bunker', 'coverage',
          'complete', 'fixes', 'multiplayer', 'intro', 'audio', 'finish', 'install')
TITLES = {
    'gamecode': 'Game code: decomp and boot.dol built from your ROM',
    'source': 'Remaster files opened and prepared',
    'prepare': 'Inputs checked, work folder ready',
    'textures': 'Textures',
    'worlds': 'Levels',
    'models': 'Props, characters, weapons, pickups',
    'paired': 'Dam N64/HD pairing, hats, heads',
    'runway': 'Runway and Surface objects',
    'bunker': 'Bunker and Silo objects',
    'coverage': 'Remaining props and weapons',
    'complete': 'Watch, monitors, last models',
    'fixes': 'Watch cuffs, Dam and Facility fixes',
    'multiplayer': 'Multiplayer arenas and models',
    'intro': 'Intro and cast',
    'audio': 'Music and sound effects',
    'finish': 'HD files written',
    'install': 'Installed on the SD card / USB stick',
}


def release_check(out):
    """[(name, state)] of the HD files against the release fingerprint (release_sha1.txt)."""
    result = []
    for line in (HERE / 'release_sha1.txt').read_text().splitlines():
        digest, name = line.split('  ', 1)
        f = out / name
        if not f.exists():
            result.append((name, 'missing'))
        else:
            result.append((name, 'same' if hashlib.sha1(f.read_bytes()).hexdigest() == digest else 'different'))
    return result


def compare(out, reference):
    """[(name, 'same'|'different'|'missing'|'extra')] for the release files."""
    names = set()
    for root in (out, reference):
        for pattern in RELEASE_FILES:
            names |= {p.relative_to(root).as_posix() for p in root.glob(pattern)}
    result = []
    for name in sorted(names):
        a, b = out / name, reference / name
        if not b.exists():
            result.append((name, 'extra'))
        elif not a.exists():
            result.append((name, 'missing'))
        else:
            result.append((name, 'same' if a.read_bytes() == b.read_bytes() else 'different'))
    return result


def tool_root(a):
    """The preparation code (extract/) laid out next to the decomp it reads."""
    root = a.work / 'extract'
    remove(root)
    shutil.copytree(HERE / 'extract', root, ignore=shutil.ignore_patterns('__pycache__'))
    for sub in ('src', 'assets', 'scripts'):
        link(root / sub, a.decomp / sub)
    return root


def parser():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--rom', type=Path, required=True)
    ap.add_argument('--source', type=Path, help='remaster download: zip, package or extracted folder')
    ap.add_argument('--dest', type=Path, help='root of the SD card or USB stick')
    ap.add_argument('--cheats', action='store_true', help='unlock every cheat-menu cheat')
    ap.add_argument('--levels', action='store_true', help='open every level and difficulty')
    ap.add_argument('--fps', action='store_true', help='show the frame counter')
    ap.add_argument('--n64pad', action='store_true', help='N64 trigger layout (Switch Online N64 pad on a GC adapter)')
    ap.add_argument('--decomp', type=Path, default=REPO / 'decomp')
    ap.add_argument('--dol', type=Path)
    ap.add_argument('--xex', type=Path, help='an unencrypted default.xex, if the one in --source is encrypted')
    ap.add_argument('--remaster', type=Path)
    ap.add_argument('--hdassets', type=Path)
    ap.add_argument('--out', type=Path)
    ap.add_argument('--work', type=Path, default=Path('hdexport-work'))
    ap.add_argument('--ffmpeg', default='', help='ffmpeg program or docker:<image> (default: '
                    'ffmpeg on PATH, else a Docker image built on first use)')
    ap.add_argument('--reference', type=Path)
    ap.add_argument('--from', dest='start', choices=STAGES, default='gamecode')
    ap.add_argument('--fresh', action='store_true', help='empty the work folder first (keeps the '
                    'extracted remaster files and prepared assets)')
    return ap


def main(argv=None):
    ap = parser()
    a = ap.parse_args(argv)
    for key, value in vars(a).items():          # steps run in other folders
        if isinstance(value, Path):
            setattr(a, key, value.resolve())
    if not a.out:
        if not a.dest:
            ap.error('give --dest (or --out)')
        a.out = a.dest / 'apps' / 'halfluck'
    run = Run(a)
    if STAGES.index(a.start) > STAGES.index('source'):
        run.source()
    started = time.time()
    for i, name in enumerate(STAGES[STAGES.index(a.start):], STAGES.index(a.start) + 1):
        t = time.time()
        log(f'[{i}/{len(STAGES)}] {TITLES[name]}')
        getattr(run, name)()
        log(f'    done in {time.time() - t:.0f} s')
    log(f'finished in {(time.time() - started) / 60:.1f} min')
    result = release_check(a.out)
    same = sum(s == 'same' for _, s in result)
    log(f'release check: {same} of {len(result)} HD files identical to the release')
    for name, state in result:
        if state != 'same':
            log(f'    {state}: {name}')
    if a.reference:
        result = compare(a.out, a.reference)
        same = sum(s == 'same' for _, s in result)
        log(f'compare: {same} of {len(result)} files identical to {a.reference}')
        for name, state in result:
            if state != 'same':
                log(f'    {state}: {name}')


if __name__ == '__main__':
    main()
