from pathlib import Path
import sys

source, target = map(Path, sys.argv[1:])
code = source.read_text()
old = "    replay_recorded_ramrom_at_address(ramrom_table[randomGetNext() % i].fdata);"
assert code.count(old) == 1
target.write_text(code.replace(old, """    {
        extern int wii_test_intro_replay;
        int replay = wii_test_intro_replay;
        if (replay < 0 || replay >= i) replay = randomGetNext() % i;
        replay_recorded_ramrom_at_address(ramrom_table[replay].fdata);
    }"""))
