# Placement, buffering, clock tree and hold repair: the result is legal and timing gets better.
source [file dirname [info script]]/util.tcl
load_netlist sky130hd uart uart
read_sdc $root/examples/uart/sky130hd.sdc
set_dont_use $pdk(dont_use)
pdk_wire_rc
pdk_routing
initialize_floorplan -utilization 45 -core_space 2 -site $pdk(site)
pdk_floorplan
lassign [core_area] a b c d
pdk_power_grid [expr {$c - $a}] [expr {$d - $b}]
same "power grid problems" [expr {[check_power_grid -net VDD] + [check_power_grid -net VSS]}] 0
global_placement -place_ios -hor_layers $pdk(io_hor) -ver_layers $pdk(io_ver) -timing_driven
estimate_parasitics -placement
detailed_placement
same "problems after legalization" [check_placement] 0
improve_placement
same "problems after detailed placement" [check_placement] 0

# A net with too much load gets buffers.
set_max_fanout 6 [current_design]
check "fanout violations before" [expr {[drv_violations -max_fanout] > 0}]
repair_design
same "limit violations" [drv_violations] 0

clock_tree_synthesis
set_propagated_clock [all_clocks]
detailed_placement
estimate_parasitics -placement
near "skew" [get_property [all_clocks] skew] 0.0 0.08

# Hold repair with a large uncertainty must not cost setup.
set_clock_uncertainty -hold 0.5 [all_clocks]
set before [violating_endpoint_count -min]
check "hold violations before" [expr {$before > 0}]
set setup [worst_slack -max]
repair_timing -hold
same "hold violations" [violating_endpoint_count -min] 0
check "setup did not get worse: $setup, now [worst_slack -max]" [expr {[worst_slack -max] >= min($setup, 0) - 1e-4}]
detailed_placement
same "problems at the end" [check_placement] 0
near "incremental timing" [check_incremental_timing] 0 1e-6
# Pins stay away from excluded parts of the boundary.
place_pins -hor_layers $pdk(io_hor) -ver_layers $pdk(io_ver) -exclude left:* -exclude right:*
lassign [die_area] x0 y0 x1 y1
set side 0
foreach p [concat [all_inputs] [all_outputs]] {
  lassign [get_property $p bbox] a b c d
  if {$b > $y0 + 0.001 && $d < $y1 - 0.001} { incr side }
}
same "pins on the excluded sides" $side 0
fails "an unknown side" {place_pins -hor_layers $pdk(io_hor) -ver_layers $pdk(io_ver) -exclude middle:*}
finish
