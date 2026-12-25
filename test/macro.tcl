# A design with two memories: macro placement, cut rows, straps in the channel between the
# macros, routing to pins that touch the obstructions of the macro.
source [file dirname [info script]]/util.tcl
set mem $root/examples/hist/macros/fakeram45_256x32
load_platform nangate45
read_lef $mem.lef
read_liberty $mem.lib
read_verilog $root/examples/hist/netlist/nangate45.v
link_design hist
read_sdc $root/examples/hist/nangate45.sdc
set_dont_use $pdk(dont_use)
pdk_wire_rc
pdk_routing
initialize_floorplan -die_area {0 0 196.08 72.8} -core_area {1.9 1.4 194.18 71.4} -site $pdk(site)
pdk_tracks
lassign [core_area] a b c d
place_macro -macro_name mem1 -location [list $a [expr {$b + 2.8}]] -orientation MY
place_macro -macro_name mem0 -location [list [expr {$a + 113.62}] [expr {$b + 2.8}]]
fails "a macro that does not exist" {place_macro -macro_name nothing -location {0 0}}
cut_rows -halo_width_x 2 -halo_width_y 2
pdk_tapcells
pdk_power_grid [expr {$c - $a}] [expr {$d - $b}]
same "problems of the power grid" [check_power_grid] 0
insert_tiecells $pdk(tie_high)
insert_tiecells $pdk(tie_low)

global_placement -place_ios -hor_layers $pdk(io_hor) -ver_layers $pdk(io_ver) -timing_driven
estimate_parasitics -placement
repair_design
detailed_placement
same "placement" [check_placement] 0
clock_tree_synthesis
set_propagated_clock [all_clocks]
detailed_placement
estimate_parasitics -placement
repair_timing -hold
detailed_placement
same "placement after the clock tree" [check_placement] 0
filler_placement $pdk(fillers)
global_route
detailed_route
same "routing violations" [check_drc] 0
same "open nets" [check_routes] 0
extract_parasitics -ext_model_file $pdk(rcx_rules)
repair_design
same "limits violated" [drv_violations -max_capacitance] 0
finish
