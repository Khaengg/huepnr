# Diodes repair antenna violations. A small design has none, so this one gets rules that are ten times
# as strict as those of SKY130.
source [file dirname [info script]]/util.tcl
set pdk(dir) $root/platforms/sky130hd
source $pdk(dir)/platform.tcl
lassign $pdk(lefs) tech cells
set lef [text_of $tech]
same "layers with a stricter rule" [regsub -all {SIDEAREARATIO PWL \( \( 0 400 \) \( 0.0125 400 \)} $lef {SIDEAREARATIO PWL ( ( 0 40 ) ( 0.0125 40 )} lef] 5
set f [open [scratch strict.tlef] w]
puts $f $lef
close $f
read_lef [scratch strict.tlef]
read_lef $cells
foreach f $pdk(libs) { read_liberty $f }
read_verilog $root/examples/gcd/netlist/sky130hd.v
link_design gcd
read_sdc $root/examples/gcd/sky130hd.sdc
set_dont_use $pdk(dont_use)
pdk_wire_rc
pdk_routing
initialize_floorplan -utilization 45 -core_space 2 -site $pdk(site)
pdk_floorplan
lassign [core_area] a b c d
pdk_power_grid [expr {$c - $a}] [expr {$d - $b}]
global_placement -place_ios -hor_layers $pdk(io_hor) -ver_layers $pdk(io_ver)
detailed_placement
filler_placement $pdk(fillers)
global_route
detailed_route
set before [check_antennas]
check "violations before the repair: $before" [expr {$before > 5}]
same "violations after the repair" [repair_antennas $pdk(diode) -ratio_margin 10] 0
same "violations found by the check" [check_antennas] 0
same "routing violations" [check_drc] 0
same "open nets" [check_routes] 0
same "problems of the placement" [check_placement] 0
fails "a margin of 100%" {repair_antennas $pdk(diode) -ratio_margin 100}
finish
