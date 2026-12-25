# Rows that are nearly full: wide cells find a place only after smaller ones moved into the gaps of other rows.
source [file dirname [info script]]/util.tcl
load_netlist sky130hd spi spi
initialize_floorplan -utilization 95 -core_space 2 -site $pdk(site)
pdk_floorplan
global_placement -place_ios -hor_layers $pdk(io_hor) -ver_layers $pdk(io_ver)
detailed_placement
same "problems after detailed_placement" [check_placement] 0
improve_placement
same "problems after improve_placement" [check_placement] 0
finish
