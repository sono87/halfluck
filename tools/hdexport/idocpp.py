"""Preprocesses the two decomp sources whose macros only the SGI (IDO) cpp accepts.

The decomp's tools/wii_ido_preprocess.sh runs IDO's cpp in Docker. This does the
same with pcpp (pure Python, vendored in vendor/pcpp, BSD license), made as
lenient as SGI cpp: a macro called with too few arguments gets empty ones and
extra arguments are dropped. The output compiles to the same bytes as IDO's.

    python idocpp.py <decomp folder> <output folder>
"""
import io
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent / 'vendor'))
import pcpp.preprocessor as _pp  # noqa: E402

FLAGS_I = ('.', 'include', 'include/ultra64', 'include/PR', 'src', 'src/game', 'src/inflate')
DEFINES = ('__sgi', '_LANGUAGE_C', 'VERSION_US', 'LANG_US', 'REFRESH_NTSC', 'LEFTOVERDEBUG',
           'LEFTOVERSPECTRUM', 'BUGFIX_R0', 'TARGET_N64', 'TARGET_WII')


def _lenient_preprocessor():
    """pcpp's Preprocessor with SGI cpp's handling of argument counts."""
    src = Path(_pp.__file__).read_text(encoding='utf-8').replace('\r\n', '\n')
    strict = "and len(args) !=  len(m.arglist)):"
    fill = ("                                    while len(args) < len(m.arglist):\n"
            "                                        args.append([])\n")
    assert src.count(strict) == 1 and src.count(fill) == 1, 'unexpected pcpp version'
    src = src.replace(strict, "and False):").replace(
        fill, fill + "                                    del args[len(m.arglist):]\n")
    ns = dict(_pp.__dict__)
    exec(compile(src, _pp.__file__, 'exec'), ns)
    return ns['Preprocessor']


Preprocessor = _lenient_preprocessor()


class _Quiet(Preprocessor):
    def on_error(self, file, line, msg):          # IDO only warns, as here
        self.return_code = 0

    def on_include_not_found(self, is_malformed, is_system_include, curdir, includepath):
        raise SystemExit(f'idocpp: include not found: {includepath}')


def preprocess(text, name, root):
    p = _Quiet()
    p.line_directive = None
    p.compress = 0
    for d in FLAGS_I:
        p.add_path(str(Path(root) / d))
    for d in DEFINES:
        p.define(f'{d} 1')
    p.parse(text, name)
    out = io.StringIO()
    p.write(out)
    return out.getvalue()


# chraidata.c: PRINT("text") becomes AI_PRINT,'t','e','x','t','\0', (the sed in
# wii_ido_preprocess.sh, line by line, with the same greedy matches)
_LOOP = re.compile(r'PRINT\("(.+)(.)"')
_STEPS = (
    (re.compile(r'(PRINT\(.*)\'\\\',\'(.)\'(.*)\)'), lambda m: f"{m[1]}'\\{m[2]}'{m[3]})"),
    (re.compile(r'(PRINT\()"(.)"(.*)\)'), lambda m: f"{m[1]}'{m[2]}'{m[3]})"),
    (re.compile(r'PRINT\((.*)\)'), lambda m: f"PRINT({m[1]},'\\0',)"),
    (re.compile(r'PRINT\((.*)\)'), lambda m: f"AI_PRINT,{m[1]}"),
)


def _print_strings(line):
    while True:
        line, n = _LOOP.subn(lambda m: f'PRINT("{m[1]}",\'{m[2]}\'', line)
        if not n:
            break
    for rx, fn in _STEPS:
        line = rx.sub(fn, line)
    return line


def run(decomp, out):
    decomp, out = Path(decomp), Path(out)
    out.mkdir(parents=True, exist_ok=True)
    chr_src = (decomp / 'src/game/chraidata.c').read_text(encoding='latin-1')
    chr_src = ''.join(_print_strings(x) for x in chr_src.splitlines(keepends=True))
    jobs = (('chraidata.i', chr_src, 'chraidata.c'),
            ('pobjdata.i', (decomp / 'src/game/pobjdata.c').read_text(encoding='latin-1'),
             str(decomp / 'src/game/pobjdata.c')))
    for target, text, name in jobs:
        (out / target).write_text(preprocess(text, name, decomp), encoding='latin-1', newline='\n')


if __name__ == '__main__':
    run(sys.argv[1], sys.argv[2])
