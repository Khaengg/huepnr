# Single-cycle RV32I processor on Nangate45.
set cfg(top)         riscv
set cfg(netlist)     $cfg(dir)/netlist/nangate45.v
set cfg(sdc)         $cfg(dir)/nangate45.sdc
set cfg(utilization) 60
