#!/usr/bin/env bash
set -euo pipefail
src=$(cd "$(dirname "$0")" && pwd)
root=$(realpath "$src/../../../..")
bsp=$(realpath "${1:?exported standalone_domain}")
out=$(realpath -m "${2:?output elf}")
aarch64-none-elf-g++ -std=gnu++20 -mcpu=cortex-a53 -march=armv8-a+crc -mstrict-align -O2 -g \
    -ffunction-sections -fdata-sections -ffp-contract=off -Wall -Wextra \
    -I"$bsp/bspinclude/include" -I"$root/artifacts/architecture_v1_1/gid284_full_csc44_verified" \
    -I"$src/../../m9_peg8" -I"$src/../../auto_residency" \
    "$src/main.cpp" "$src/context.S" -L"$bsp/bsplib/lib" \
    -Wl,--gc-sections,-Map,"$out.map" -Wl,--defsym,_HEAP_SIZE=0x50000000,--defsym,_STACK_SIZE=0x100000 \
    -Wl,-T,"$root/vitis/manual_app/lscript.ld" -Wl,-u,_write,-u,_read,-u,_sbrk,-u,_close,-u,_fstat,-u,_isatty,-u,_lseek -Wl,--start-group -lxilffs -lxil -lstdc++ -lm -lgcc -lc -Wl,--end-group \
    -o "$out"
aarch64-none-elf-readelf -hlW "$out" >"$out.layout.txt"
