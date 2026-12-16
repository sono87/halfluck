"""Make every enum in the decomp signed under TARGET_WII.

IDO gives every enum type `int`; GCC gives an enum whose values are all
non-negative `unsigned int`.  Decomp code is full of loops such as
`for (d = DIFFICULTY_TOP; d >= DIFFICULTY_AGENT; d--)` that never end once
the enum is unsigned.  Inserting `__ENUMSIGNED_n = -1,` as the first
enumerator makes GCC pick `int` and keeps every value unchanged (the next
implicit value is still 0).  Enums holding values above INT_MAX are left
alone (they would become 64-bit) and reported.

Idempotent: enums already carrying the marker are skipped.
usage: python -I sign_enums.py <decomp-root>
"""
import os
import re
import sys
import zlib

ENUM_RE = re.compile(r'\benum\b(\s+\w+)?\s*\{')
BIG_RE = re.compile(r'0[xX][89A-Fa-f][0-9A-Fa-f]{7}\b|<<\s*31\b|BITFLAG\s*\(\s*31\s*\)|\b2147483648\b|\b4294967295\b')
MARK = '__ENUMSIGNED_'


def in_comment(text, pos):
    line_start = text.rfind('\n', 0, pos) + 1
    if '//' in text[line_start:pos]:
        return True
    last_open = text.rfind('/*', 0, pos)
    return last_open != -1 and text.rfind('*/', 0, pos) < last_open


def process(path, tag):
    with open(path, newline='') as f:
        text = f.read()
    out, pos, n, skipped = [], 0, 0, []
    for m in ENUM_RE.finditer(text):
        if in_comment(text, m.start()):
            continue
        end = text.find('}', m.end())
        body = text[m.end():end]
        if MARK in body:
            continue
        if BIG_RE.search(body):
            skipped.append((m.group(1) or '(anon)').strip())
            continue
        out.append(text[pos:m.end()])
        out.append('\n#ifdef TARGET_WII\n    %s%s_%d = -1, /* keep the enum signed like IDO */\n#endif\n'
                   % (MARK, tag, n))
        pos = m.end()
        n += 1
    if n:
        out.append(text[pos:])
        with open(path, 'w', newline='') as f:
            f.write(''.join(out))
    return n, skipped


def main(root):
    total = 0
    for sub in ('src', 'include'):
        for d, _, files in os.walk(os.path.join(root, sub)):
            for fn in files:
                if not fn.endswith(('.h', '.c')):
                    continue
                p = os.path.join(d, fn)
                tag = '%08x' % (zlib.crc32(os.path.relpath(p, root).replace('\\', '/').encode()) & 0xFFFFFFFF)
                n, skipped = process(p, tag)
                total += n
                if n or skipped:
                    print('%s: %d signed%s' % (os.path.relpath(p, root), n,
                                               (', skipped ' + ', '.join(skipped)) if skipped else ''))
    print('total', total)


if __name__ == '__main__':
    main(sys.argv[1])
