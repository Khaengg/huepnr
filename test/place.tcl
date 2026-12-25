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
# This core is a little too narrow for the last strap.
write_def [scratch grid.def]
set straps 0
foreach {all layer w x y} [regexp -all -inline {NEW (met[45]) (\d+) \+ SHAPE STRIPE \( (\d+) (\d+) \) \( [*\d]} [text_of [scratch grid.def]]] {
  set at [expr {($layer eq "met4" ? $x : $y) / 1000.0}]
  set half [expr {$w / 2000.0}]
  lassign [expr {$layer eq "met4" ? [list $a $c] : [list $b $d]}] low high
  check "$layer strap at $at inside $low to $high" [expr {$at - $half > $low - 1e-6 && $at + $half < $high + 1e-6}]
  incr straps
}
check "number of straps: $straps" [expr {$straps >= 8}]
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

# Long wires are cut. The extent of a net is a lower bound of its length.
proc widest_net {} {
  set m 0
  foreach n [get_nets *] {
    if {[get_property $n full_name] eq "clk"} continue
    set x {}
    set y {}
    foreach p [concat [get_pins -quiet -of_objects $n] [get_ports -quiet -of_objects $n]] {
      lassign [get_property $p bbox] a b c d
      lappend x [expr {($a + $c) / 2}]
      lappend y [expr {($b + $d) / 2}]
    }
    if {[llength $x] < 2} continue
    set x [lsort -real $x]
    set y [lsort -real $y]
    set w [expr {[lindex $x end] - [lindex $x 0] + [lindex $y end] - [lindex $y 0]}]
    if {$w > $m} { set m $w }
  }
  return $m
}
check "nets wider than 20 um before: [widest_net]" [expr {[widest_net] > 25}]
repair_design -max_wire_length 20
check "widest net after repair_design -max_wire_length 20: [widest_net]" [expr {[widest_net] <= 21}]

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
