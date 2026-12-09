open_project tstrf_dma
set_top tstrf_io
add_files $::env(FACTOR_SRC)/tstrf_io.cpp -cflags "-I$::env(FROZEN_DMA_HLS)"
open_solution sol -flow_target vivado
set_part xczu15eg-ffvb1156-2-i
create_clock -period 6.667
config_compile -pipeline_loops 0
csynth_design
exit
