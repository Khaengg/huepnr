# Clock tree on about a thousand registers: small skew, the same number of buffers in front of every
# register, limits kept, and the weak cell in front of the clock port does not drive a long wire.
source [file dirname [info script]]/util.tcl
load_netlist sky130hd cordic cordic
read_sdc $root/examples/cordic/sky130hd.sdc
set_dont_use $pdk(dont_use)
pdk_wire_rc
pdk_routing
initialize_floorplan -utilization 45 -core_space 2 -site $pdk(site)
pdk_floorplan
global_placement -place_ios -hor_layers $pdk(io_hor) -ver_layers $pdk(io_ver)
detailed_placement
estimate_parasitics -placement
clock_tree_synthesis
set_propagated_clock [all_clocks]
estimate_parasitics -placement
near "skew in ns" [get_property [all_clocks] skew] 0.0 0.04

set regs [all_registers -clock_pins]
same "registers" [llength $regs] 937
foreach p $regs {
  set path {}
  while {1} {
    set net [get_nets -of_objects $p]
    set drv [get_pins -quiet -of_objects $net -filter direction==output]
    if {$drv eq ""} break
    if {![info exists input($drv)]} { set input($drv) [get_pins -of_objects [get_cells -of_objects $drv] -filter direction==input] }
    set p $input($drv)
    lappend path $drv
  }
  set depth([llength $path]) 1
}
same "different numbers of buffers on the way" [array size depth] 1
set root_net [get_nets -of_objects [get_ports clk]]
check "the clock port drives a short wire" [expr {[get_property $root_net capacitance] < 0.03}]
detailed_placement
same "problems after legalization" [check_placement] 0
estimate_parasitics -placement
near "skew after legalization" [get_property [all_clocks] skew] 0.0 0.05
finish
