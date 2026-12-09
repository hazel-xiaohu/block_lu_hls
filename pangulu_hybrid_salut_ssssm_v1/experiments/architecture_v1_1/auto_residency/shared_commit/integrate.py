"""Move the two HLS commit_stream call sites to one physical instance per PEG.

The DMA FSMs still own private Load state, present RAM, AXI adapters and the
HLS start/continue handshakes. fixed_dma is latched at dispatch in the tile
and stays stable through the response. Sharing adds no FSM or pipeline stage.
Run after applying the selected Load and GETRF writer integrations.
"""
from pathlib import Path
import re
import sys


def replace_once(text, old, new):
    if text.count(old) != 1:
        raise ValueError(f"Expected exactly one {old!r}")
    return text.replace(old, new)


def integrate(normal, fixed, tile, output):
    names = ("tile_io", "tstrf_io")
    dirs = (normal, fixed)
    engines = [(path / f"{name}_commit_stream.v").read_text()
               for path, name in zip(dirs, names)]
    if engines[0].replace("tile_io_", "") != engines[1].replace("tstrf_io_", ""):
        raise ValueError("The two HLS commit engines differ")
    ports = {port: (direction, width or "") for direction, width, port in
             re.findall(r"^(input|output)\s+(\[\d+:\d+\])?\s*(\w+);", engines[0], re.M)}
    # The selected DMA's handshake and RAM must see the same cycle as before.
    # Unqualified done/ready can latch in an idle HLS parent, so isolate strobes.
    strobes = {"ap_done", "ap_ready", "from_pe_read", "additions_write", "nfill_ap_vld"}
    clock_reset = {"ap_clk": ("ap_clk", "clk"), "ap_rst": ("ap_rst_n_inv", "rst")}
    constants = {}
    wires, connections = [], []
    tile_text = tile.read_text()
    parents = {}
    for idx, (name, path, instance, owner) in enumerate(zip(
            names, dirs, ("dma", "fixed_io"), ("normal", "fixed"))):
        parent = (path / f"{name}.v").read_text()
        match = re.search(rf"^{name}_commit_stream grp_commit_stream_\w+\((.*?)\n\);",
                          parent, re.M | re.S)
        if not match:
            raise ValueError(f"{name}: missing HLS commit instance")
        actual = dict(re.findall(r"\.(\w+)\(([^()]*)\)", match[1]))
        if actual.keys() != ports.keys():
            raise ValueError(f"{name}: unexpected HLS commit port list")
        extra, decl, assignments, binding = [], [], [], []
        for port, (direction, width) in ports.items():
            arg = actual[port]
            shared = f"commit_{port}"
            local = f"{owner}_{shared}"
            if port in clock_reset:
                expected, signal = clock_reset[port]
                if arg != expected:
                    raise ValueError(f"{name}: unexpected clock/reset at {port}")
                if idx == 0:
                    connections.append(f".{port}({signal})")
                continue
            if direction == "input" and idx == 0 and "'" in arg:
                constants[port] = arg
            if port in constants:
                if arg != constants[port]:
                    raise ValueError(f"{name}: inconsistent constant at {port}")
                if idx == 0:
                    connections.append(f".{port}({arg})")
                continue
            if direction == "input" and "'" in arg:
                raise ValueError(f"{name}: expected signal at {port}")
            # An unused HLS output occurs only in its wire declaration and instance.
            unused = direction == "output" and parent.count(arg) == 2
            if idx == 0:
                wires.append(f"wire {width} {shared};")
                connections.append(f".{port}({shared})")
            if direction == "input":
                wires.append(f"wire {width} {local};")
                binding.append(f".{shared}({local})")
                decl.append(f"output {width} {shared};")
                assignments.append(f"assign {shared} = {arg};")
                if idx == 1:
                    wires.append(f"assign {shared} = fixed_dma ? {local} : normal_{shared};")
            elif unused:
                continue
            else:
                active = "fixed_dma" if idx else "!fixed_dma"
                if port in strobes or port.endswith(("VALID", "READY", "_ce0", "_ce1", "_we0", "_we1")):
                    binding.append(f".{shared}({active} && {shared})")
                elif port == "ap_idle":
                    binding.append(f".{shared}(!({active}) || {shared})")
                else:
                    binding.append(f".{shared}({shared})")
                decl.append(f"input {width} {shared};")
                assignments.append(f"assign {arg} = {shared};")
            extra.append(shared)
        parent = parent[:match.start()] + "\n".join(assignments) + parent[match.end():]
        anchor = f"module {name} ("
        parent = replace_once(parent, anchor, f"module {name}_shared (\n        " +
                              ",\n        ".join(extra) + ",")
        parent = replace_once(parent, "input   ap_clk;", "\n".join(decl) + "\ninput   ap_clk;")
        parents[name] = parent
        tile_text = replace_once(tile_text, f"{name} {instance}(",
                                 f"{name}_shared {instance}(\n        " +
                                 ",\n        ".join(binding) + ",\n        ")
    # Insert after fixed_dma is declared, before either caller is instantiated.
    anchor = "    tile_io_shared dma("
    block = "\n".join("    " + line for line in wires)
    block += "\n    tile_io_commit_stream shared_commit(\n        "
    block += ",\n        ".join(connections) + "\n    );\n"
    tile_text = replace_once(tile_text, anchor, block + anchor)
    output.mkdir(exist_ok=True)
    for name, parent in parents.items():
        (output / f"{name}_shared.v").write_text(parent)
    tile.write_text(tile_text)


if __name__ == "__main__":
    integrate(Path(sys.argv[1]), Path(sys.argv[2]), Path("ssssm_memory_tile.sv"), Path("shared_io"))
