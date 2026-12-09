"""Use the exact Vivado-emitted XSA member as the standalone programming file."""
from pathlib import Path
import sys
from zipfile import ZipFile


def fields(data):
    def number(offset, size):
        return int.from_bytes(data[offset:offset + size], "big")

    pos = 2 + number(0, 2)
    if number(pos, 2) != 1:
        raise ValueError("invalid bitfile header")
    pos += 2
    result = {}
    for tag in b"abcde":
        if data[pos] != tag:
            raise ValueError("invalid bitfile field order")
        width = 4 if tag == ord("e") else 2
        length = number(pos + 1, width)
        pos += 1 + width
        result[tag] = data[pos:pos + length]
        pos += length
    if pos != len(data):
        raise ValueError("invalid bitfile length")
    return result


archive, target = map(Path, sys.argv[1:])
with ZipFile(archive) as bundle:
    member, = (name for name in bundle.namelist() if name.endswith(".bit"))
    bit = bundle.read(member)
new = fields(bit)
if target.exists():
    old = fields(target.read_bytes())
    # Independently emitted headers may have different dates/times (c, d).
    if any(new[tag] != old[tag] for tag in b"abe"):
        raise ValueError("XSA and standalone bit disagree on design, part or configuration")
temp = target.with_suffix(".bit.tmp")
temp.write_bytes(bit)
temp.replace(target)
print(f"PEG_BIT_VERIFIED bytes={len(bit)} member={member}")
