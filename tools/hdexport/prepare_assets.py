"""Prepare the textures and every remaster world asset of the campaign straight
from an extracted remaster folder, on any OS.

    python prepare_assets.py --root <prepared extract/ root> --tree <extracted folder> \
        --rom <rom.z64> --out <output root> --scratch <folder>

The preparation code is in extract/ (export.py lays it out next to the
decomp it reads). Its readers expect an archive of the folder, so here the
"archive" is the folder itself and extracting a file is copying it.
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = 'Bean'      # the top folder name the archive index uses


def log(*a):
    print(*a, flush=True)


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument('--root', type=Path, required=True)
    ap.add_argument('--tree', type=Path, required=True)
    ap.add_argument('--rom', type=Path, required=True)
    ap.add_argument('--out', type=Path, required=True)
    ap.add_argument('--scratch', type=Path, required=True)
    ap.add_argument('--xex', type=Path, help='an unencrypted default.xex, when the one in --tree is '
                    'encrypted (props, weapons and fog are read from it)')
    a = ap.parse_args(argv)
    tree, out, scratch = a.tree.resolve(), a.out.resolve(), a.scratch.resolve()
    xex = a.xex.resolve() if a.xex else None
    wa = a.root.resolve() / 'tools' / 'worldasset'
    tp = a.root.resolve() / 'tools' / 'texpack'
    scratch.mkdir(parents=True, exist_ok=True)
    stamps = scratch / 'stamps'
    stamps.mkdir(exist_ok=True)

    paths = sorted(ROOT + '\\' + str(p.relative_to(tree)).replace('/', '\\')
                   for p in tree.rglob('*') if p.is_file())
    index = stamps / 'source-index.txt'
    index.write_text('\n'.join(paths) + '\n', encoding='utf-8')

    def copy_listed(dest, listfile):
        for line in Path(listfile).read_text(encoding='utf-8-sig').split('\n'):
            line = line.strip()
            if not line:
                continue
            rel = line.split('\\', 1)[1].replace('\\', '/')
            dst = Path(dest) / line.replace('\\', '/')
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(xex if (rel == 'default.xex' and xex) else tree / rel, dst)
        return 0

    # textures
    log('textures: remaster pack')
    r = subprocess.run([sys.executable, str(tp / 'prepare.py'), 'remaster', '--tree', str(tree),
                        '--out', str(out / 'texpacks')])
    if r.returncode:
        return r.returncode

    sys.path.insert(0, str(wa))
    import campaign
    import stagechars
    import stageprops
    import viewmodels
    import xexenv
    stagechars.sevenzip_extract = lambda _sz, _archive, dest, listfile: copy_listed(dest, listfile)

    import contextlib
    import io
    buf = io.StringIO()
    with contextlib.redirect_stdout(buf):
        campaign.main(['plan', '--index', str(index)])
    plan = json.loads(buf.getvalue())
    world = out / 'worldassets'
    targets = [('background', b) for b in plan['backgrounds']] + [('skydome', s) for s in plan['skydomes']]
    log(f"world assets: {len(plan['stages'])} stages, {len(plan['backgrounds'])} levels, "
        f"{len(plan['skydomes'])} skies")
    for cls, item in targets:
        wanted = [p for p in paths if p.endswith(('.bin', '.rba')) and f'\\{cls}\\{item}\\' in p
                  and p[:p.rindex('\\')].endswith(f'\\{cls}\\{item}')]
        work = scratch / f'{cls}-{item}'
        lst = stamps / f'include-{cls}-{item}.txt'
        lst.write_text('\n'.join(sorted(set(wanted))) + '\n', encoding='ascii')
        copy_listed(work, lst)
        log(f'  {cls}/{item}')
        r = subprocess.run([sys.executable, str(wa / 'prepare.py'), cls, '--item', item, '--tree', str(work),
                            '--out', str(world), '--rom', str(a.rom)], stdout=subprocess.DEVNULL)
        shutil.rmtree(work, ignore_errors=True)
        if r.returncode:
            log(f'  {cls}/{item} failed')
            return r.returncode
    common = ['--index', str(index), '--archive', 'source', '--sevenzip', '7z', '--out', str(world),
              '--stamps', str(stamps), '--stamp', 'wizard']
    for n, lv in enumerate(plan['stages'], 1):
        log(f'  [{n}/{len(plan["stages"])}] {lv}: characters, player items, props')
        with contextlib.redirect_stdout(io.StringIO()):
            stagechars.main(['prepare', '--level', lv, *common, '--scratch', str(stamps / 'characters'),
                             '--report', str(stamps / f'characters-{lv}.json')])
            viewmodels.main(['prepare', '--level', lv, '--player', *common,
                             '--scratch', str(stamps / 'player'), '--rom', str(a.rom)])
            stageprops.main(['prepare', '--level', lv, *common,
                             '--scratch', str(stamps / 'props'), '--rom', str(a.rom)])
    xexenv.main(['--xex', str(xex or tree / 'default.xex'), '--out', str(world)])
    log('asset preparation done')
    return 0


if __name__ == '__main__':
    sys.exit(main())
