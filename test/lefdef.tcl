# DEF written, read and written again has to be identical, with routes and power grid.
source [file dirname [info script]]/util.tcl
load_netlist sky130hd spi spi
initialize_floorplan -utilization 40 -core_space 2 -site $pdk(site)
pdk_floorplan
proc pitch_for {core pitch} { expr {min($pitch, floor($core / 2.0 / 0.02) * 0.02)} }
lassign [core_area] a b c d
pdk_power_grid [expr {$c - $a}] [expr {$d - $b}]
global_placement -place_ios -hor_layers $pdk(io_hor) -ver_layers $pdk(io_ver)
detailed_placement
pdk_routing
global_route
detailed_route
write_def [scratch one.def]
same "violations" [check_drc] 0
read_def [scratch one.def]
write_def [scratch two.def]
same "second DEF" [text_of [scratch two.def]] [text_of [scratch one.def]]
same "violations after reading" [check_drc] 0
finish
