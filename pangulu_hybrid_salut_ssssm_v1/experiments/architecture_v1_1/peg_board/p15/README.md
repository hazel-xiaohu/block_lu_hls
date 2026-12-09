# Four-PEG P15 board interface

The A53 app reads the version-2 PBFA matrix image and successor graph from FAT on SD. It loads the PL predecessor table, observes the assigned GID of each PEG, and lowers the parent into 64×64 children. Four cooperative A53 contexts keep outstanding children on different PEGs independent. Numerical factorization runs on the PEGs. After each final child ACK the A53 validates the returned CSC pointers/rows and unpacks the factors for dependent work.

The target of a compatible SSSSM group stays in its PEG until the group ends. Source commands use an individual child descriptor. The first board runtime prepares child images when a parent has an owner. The speculative parent target prefetch and cross-child joined source lists are disabled in this build. Wall time includes the A53 preparation and descriptor DMA.

## SD input and output

Place `pb_flat.bin` on the first FAT partition, optionally with `pb_gold.bin`. The ELF checks directories `M2`, `ADD20`, `M9` and the root. It runs every location containing an input. Each run writes the four factor lanes in the original order to `pb_out.bin` in the same directory and reports the per-PEG child counts on UART0. A supplied gold file enables word-for-word comparison. The checked-in board cases are in `artifacts/architecture_v1_1/peg_board/cases`. The ABI has up to 285 parent tasks and three predecessor GIDs per parent. Test output uses the same 64-bit index/value lane records as the matrix image.

To run another Matrix Market input, generate the version-2 image on the host. For example, the full 400-row g20 regression used a parent block size of 128. The PEG tile size remains 64. Place the generated `pb_flat.bin` in the root of the FAT volume and remove or replace any previous `pb_gold.bin` there. The ELF reads the DAG from the image; no separate parent or micro-op file is required on the card.

```bash
host_adapter/build/mtx_to_flat_abi g20.mtx pb_flat.bin 128 identity
```

## Register map

The DAG controller is at 0xA0000000. Its registers are documented in peg_board_control.sv. The descriptor frontend is at 0xA1000000. PEG p has its own 256-byte page at offset 256 × p. All MMIO registers are 32 bits.

| Offset | Register |
|---|---|
| 0x00 | Read child state in bits 2:0 (idle, fill, launch, run, ACK, fault = 0 to 5), PEG busy in bit 8, shared descriptor DMA busy in bit 9, owner GID in bits 24:16 |
| 0x04, 0x08 | Descriptor DDR address low and high, 32-byte aligned |
| 0x0c | Number of 32-byte descriptor beats |
| 0x10 | Parent GID, compared against the live owner |
| 0x14 | Write 1 to submit or 2 to retire the parent |
| 0x18 | Read ABI signature 0x50454734 |

The pool master uses HP0. Source data and descriptor reads share HP1 through SmartConnect. Descriptor bursts contain up to 16 beats and stop at 4 KiB boundaries. Header 0 holds magic, opcode, GID, target ID, extents, epsilon and command count. Header 1 holds target input, target output, upper-factor output and source DDR addresses. Header 2 holds the four engine step counts and successor fields. The payload contains 64 column records, 512 U-value beats for TSTRF, the source commands and the four step lists. The encoder is descriptor_image.hpp. Each PEG owns its tables through ACK.

## Build and test

From the repository root, use a new work directory on local disk. The flow uses Vivado and Vitis 2022.2 and the existing P15 DDR/UART0/SD1 configuration.

```bash
b=experiments/architecture_v1_1/peg_board
bash "$b/build_core.sh" /tmp/peg4-new board
bash "$b/p15/run_board_xsim.sh" /tmp/peg4-new artifacts/architecture_v1_1/unified_update_issue /tmp/peg4-sim
bash "$b/p15/release.sh" /tmp/peg4-new /path/to/delivery
```

The board build defaults to a 150 MHz request. Set `PEG_BOARD_PL_MHZ=85` when creating a fresh project to select the P15 PLL divider that produces 82.050461 MHz. `PEG_BOARD_REFERENCE_DCP` optionally supplies an earlier physical checkpoint for incremental implementation. Each project generates its own PS configuration, routed design and XSA. The release script checks routed timing, the clock and both MMIO pages in the hardware handoff, and the bitstream embedded in the XSA before building the BSP and ELF.

Initialize the PS from the delivered XSA before starting the A53 application. For JTAG use the platform's PS initialization, and for SD boot generate the FSBL from that same XSA. The PS programs the PL0 clock divider during initialization. Programming the FPGA bitstream alone leaves the existing PS clock setting in effect.

Review system_timing.rpt and system_route.rpt for the implemented image. XSim replaces the PS bus endpoints with an AXI memory model and runs the same descriptor control, tables, array, source adapter and commit logic as the hardware top.

### Fresh Git checkout

With Vivado 2022.2, generate the three project-specific floating-point simulation wrappers once. Run from the `pangulu_hybrid_salut_ssssm_v1` directory, with a new scratch project path.

```bash
vivado -mode batch -source experiments/architecture_v1_1/peg_board/p15/generate_sim_wrappers.tcl -tclargs /tmp/peg_fp_wrappers
```

The board build and XSim scripts use the lab's tool environment scripts in `/output/xilinx_compat` and `/output/x11_display`. On another host point those setup lines at its Vivado/Vitis 2022.2 environment. Supply your own PBFA inputs and golden output for matrix regressions.
