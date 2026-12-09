"""One SSSSM update inserts -6 at (3,1) in a previously empty target."""
from pathlib import Path

gid = 160001
case = 3001


def words(file, values):
    Path(file).write_text("".join(f"{v:x}\n" for v in values))


words(f"{gid}.map", range(64))
words(f"{gid}.identity", [0])
Path(f"{gid}.left").write_text("0 3 0 40000000\n")
Path(f"{gid}.plan").write_text("0 2 8\n")
for pe in range(4):
    Path(f"{gid}.op{pe}").write_text("0 1 40400000 8\n" if pe == 1 else "")
value = 0xc0c00000
words(f"io_{case}.input", [0] * 9)
ptr = [0, 0] + [1] * 63
header = [sum(v << (32 * i) for i, v in enumerate(ptr[j:j+8])) for j in range(0, 65, 8)]
words(f"io_{case}.output", header + [value << 32 | 3])
stripes = [0] * 512
stripes[1] = value << 96
words(f"io_{case}.ref", stripes)
words(f"io_{case}.fills", [value << 32 | 1 << 16 | 3])
with Path("io_cases.txt").open("a") as cases:
    cases.write(f"{case} {gid} 2 9 10 1 0 0 0\n")
