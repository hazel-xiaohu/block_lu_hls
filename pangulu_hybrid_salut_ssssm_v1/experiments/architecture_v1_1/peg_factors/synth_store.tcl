open_project factor_store
set_top factor_csc_store
add_files $::env(FACTOR_SRC)/factor_csc_store.cpp
open_solution sol -flow_target vivado
set_part xczu15eg-ffvb1156-2-i
create_clock -period 6.667
config_compile -pipeline_loops 0
csynth_design
exit
