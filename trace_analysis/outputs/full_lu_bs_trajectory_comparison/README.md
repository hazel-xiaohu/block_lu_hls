# Complete-LU OC/SN/SL/BRJ sweep across B=S

This directory contains the complete-LU cache-traffic comparison for:

- `B=S=256`, `512`, and `1024`;
- 32-B and 64-B cache lines;
- OC, SN, SL, and BRJ trajectories;
- cache capacities from 32 KiB through 32 MiB.

The aggregate table has 240 rows (`3 B/S values × 2 cache-line sizes × 4 methods × 10 capacities`).
Each trajectory covers the same 1,274,283,154 complete-LU atomic events.

## Files

- `full_lu_oc_sn_sl_brj_bs_traffic.csv`: normalized aggregate data, with traffic in GiB and traffic amplification.
- `complete_lu_bs_trajectory_facets.png/pdf`: six-panel view, split by B=S and cache-line size.
- `complete_lu_bs_trajectory_by_method.png/pdf`: direct comparison of B=S values for each trajectory.

The plotted traffic includes cache-line fills and dirty writebacks under the fully associative write-back/write-allocate LRU model.
