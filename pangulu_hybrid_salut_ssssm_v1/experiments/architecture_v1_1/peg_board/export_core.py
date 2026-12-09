"""Flatten the verified PEG cluster interfaces for Vivado block-design integration."""
import re
import sys
from pathlib import Path


def interface_ports(text, name, modport):
    body = text.split(f"interface {name};", 1)[1].split("endinterface", 1)[0]
    ports = {}
    for width, names in re.findall(r"logic\s*((?:\[[^\]]+\]\s*)*)\s*([^;]+);", body):
        for ident in names.split(","):
            ports[ident.strip()] = width.strip()
    directions = re.search(rf"modport {modport}\((.*?)\);", body, re.S)[1]
    result = []
    for d, group in re.findall(r"(input|output)\s+(.+?)(?=,\s*(?:input|output)\b|$)", directions, re.S):
        for token in group.split(","):
            ident = token.strip()
            result.append((ident, ports[ident], d))
    if len(result) != len(set(x[0] for x in result)):
        raise ValueError(f"duplicate ports in {name}")
    return result


def export(rtl, out, with_ddr=False):
    links = (rtl / "peg_link.sv").read_text()
    cluster = (rtl / "cluster.sv").read_text()
    declarations = ["input logic clk, rst, dag_clear, dag_write",
                    "input logic [8:0] dag_index", "input logic [26:0] dag_parents"]
    start = cluster.index("    output logic [8:0] next_gid")
    declarations += [cluster[start:cluster.index("\n);",start)].strip()]
    assignments = []
    if with_ddr:
        declarations[:2] = ["input logic clk, resetn",
            "input logic [7:0] cfg_awaddr,cfg_araddr",
            "input logic cfg_awvalid,cfg_wvalid,cfg_arvalid,cfg_bready,cfg_rready",
            "input logic [31:0] cfg_wdata", "input logic [3:0] cfg_wstrb",
            "output wire cfg_awready,cfg_wready,cfg_arready,cfg_bvalid,cfg_rvalid",
            "output wire [1:0] cfg_bresp,cfg_rresp", "output wire [31:0] cfg_rdata"]
        declarations.remove("input logic [26:0] dag_parents")
        assignments += ["wire rst,dag_clear,dag_write; wire [8:0] dag_index; wire [26:0] dag_parents;",
            "peg_board_control #(.P(P),.MAX_TASKS(N)) control(.clk,.resetn,.array_rst(rst),",
            ".dag_clear,.dag_write,.dag_index,.dag_parents,.array_done(done),",
            ".array_fault(error | source_fault),.child_ack(pe_tile_done),",
            ".child_accept(pe_tile_valid & pe_tile_ready),",
            ", ".join(f".{n}(cfg_{n})" for n in
            "awaddr araddr awvalid wvalid arvalid bready rready wdata wstrb awready wready arready bvalid rvalid bresp rresp rdata".split()) + ");"]

    source_signals = []
    if with_ddr:
        declarations += ["input logic [P-1:0][63:0] source_base",
                         "output wire source_fault, source_arvalid, source_rready",
                         "output wire [63:0] source_araddr",
                         "input wire source_arready, source_rvalid, source_rlast",
                         "input wire [1:0] source_rresp", "input wire [255:0] source_rdata",
                         "output wire [7:0] source_arlen", "output wire [2:0] source_arsize",
                         "output wire [1:0] source_arburst"]
    for name, modport, interface, prefix, per_peg in (
        ("peg_link","control","link[p]","pe_",True),
        ("pool_link","master","pool","pool_",False),
    ):
        if per_peg:
            assignments.append("for (genvar p=0; p<P; p++) begin : pe_control")
        for signal, width, direction in interface_ports(links, name, modport):
            if with_ddr and not per_peg and signal.startswith(("req_", "resp_")):
                source_signals.append(f".{signal}(pool.{signal})")
                continue
            declarations.append(f"{direction} wire {('[P-1:0]' if per_peg else '')}{width} {prefix}{signal}")
            external = prefix + signal + ("[p]" if per_peg else "")
            internal = interface + "." + signal
            lhs,rhs = (internal,external) if direction == "input" else (external,internal)
            assignments.append(f"    assign {lhs} = {rhs};")
        if per_peg:
            assignments.append("end")
    module_name = "peg_cluster_mem" if with_ddr else "peg_cluster_core"
    if with_ddr:
        assignments += ["assign source_arlen=0; assign source_arsize=5; assign source_arburst=1;",
                        "peg_source_ddr #(.P(P)) source_service(.clk,.rst,.base(source_base),",
                        ", ".join(source_signals) + ",",
                        ".fault(source_fault),.arvalid(source_arvalid),.arready(source_arready),",
                        ".araddr(source_araddr),.rvalid(source_rvalid),.rready(source_rready),",
                        ".rlast(source_rlast),.rresp(source_rresp),.rdata(source_rdata));"]
    header = f"module {module_name} #(parameter P=8, N=285)(\n    "
    out.write_text(header + ",\n    ".join(declarations) + "\n);\n    peg_link link[P]();\n"
                   "    pool_link pool();\n" + "\n".join(assignments)
                   + "\n    m9_peg_cluster #(.P(P),.N(N)) array(.*);\nendmodule\n")


if __name__ == "__main__":
    export(Path(sys.argv[1]), Path(sys.argv[2]), "--source-ddr" in sys.argv[3:])
