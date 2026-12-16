from pathlib import Path
import sys

source, target = map(Path, sys.argv[1:])
code = source.read_text()
mark = "    lastDmaPtr = NULL;"
assert code.count(mark) == 1
target.write_text(code.replace(mark, """
    /* A_LOADBUFF decodes this bank address directly in the Wii audio shim. */
    if (((u32)addr & 0xff000000u) == 0xf0000000u)
        return addr;

    lastDmaPtr = NULL;"""))
