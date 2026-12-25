# Routing, extraction, repair on the routed design, SPEF and results that do not depend on the
# number of threads.
source [file dirname [info script]]/util.tcl
load_netlist nangate45 gcd gcd
read_sdc $root/examples/gcd/nangate45.sdc
set_dont_use $pdk(dont_use)
pdk_wire_rc
pdk_routing
initialize_floorplan -utilization 60 -core_space 2 -site $pdk(site)
pdk_floorplan
lassign [core_area] a b c d
pdk_power_grid [expr {$c - $a}] [expr {$d - $b}]
global_placement -place_ios -hor_layers $pdk(io_hor) -ver_layers $pdk(io_ver) -timing_driven
detailed_placement
improve_placement
clock_tree_synthesis
set_propagated_clock [all_clocks]
detailed_placement
filler_placement $pdk(fillers)
write_def [scratch placed.def]
foreach threads {1 4} {
  set_thread_count $threads
  read_def [scratch placed.def]
  global_route
  detailed_route
  same "violations with $threads threads" [check_drc] 0
  same "open nets with $threads threads" [check_routes] 0
  write_def [scratch routed$threads.def]
}
same "routes with 1 and 4 threads" [text_of [scratch routed4.def]] [text_of [scratch routed1.def]]

extract_parasitics -ext_model_file $pdk(rcx_rules)
set wns [worst_slack -max]
set tns [total_negative_slack -max]
write_spef [scratch r.spef]
estimate_parasitics -placement
read_spef [scratch r.spef]
near "slack from SPEF" [worst_slack -max] $wns 0.0005
near "incremental timing" [check_incremental_timing] 0 1e-6

# Make a routed design a little too slow, then repair it.
set period [expr {[get_property [all_clocks] period] - $wns - 0.03}]
create_clock -name clk -period $period [get_ports clk]
set_propagated_clock [all_clocks]
set wns [worst_slack -max]
check "violations before the repair" [expr {$wns < 0}]
remove_fillers
repair_timing -setup -post_route
detailed_placement
filler_placement $pdk(fillers)
detailed_route -changed
same "violations after the repair" [check_drc] 0
same "open nets after the repair" [check_routes] 0
same "placement after the repair" [check_placement] 0
extract_parasitics
check "slack is better: $wns, now [worst_slack -max]" [expr {[worst_slack -max] > $wns}]
same "nothing left to route" [detailed_route -changed] 0
finish
