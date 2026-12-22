"""Turns the server's coding table (src/wire/compact/table.bin) into table.inc. Run it after the server made a new one."""
import pathlib
import struct
import sys

source = pathlib.Path(sys.argv[1]).read_bytes()
values = struct.unpack(f"<{len(source) // 2}H", source)
UNSEEN = 32768
lines = ["// Made by make_table.py from BattleCat-Server's table.bin.",
         "#define U8 32768, 32768, 32768, 32768, 32768, 32768, 32768, 32768,",
         "#define U64 U8 U8 U8 U8 U8 U8 U8 U8", "#define U512 U64 U64 U64 U64 U64 U64 U64 U64"]
line, at = "", 0
while at < len(values):
    run = 0
    while at + run < len(values) and values[at + run] == UNSEEN:
        run += 1
    size = next((size for size in (512, 64, 8) if run >= size), 1)
    word = f"U{size}" if size > 1 else f"{values[at]},"
    if len(line) + len(word) > 118:
        lines.append(line)
        line = ""
    line += word if not line else " " + word
    at += size
lines += [line, "#undef U512", "#undef U64", "#undef U8"]
pathlib.Path(__file__).with_name("table.inc").write_text("\n".join(lines) + "\n", newline="\n")
