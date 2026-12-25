# Where a diode is not enough, the net changes to a higher layer near the gate. Here the rule of met3 is
# strict, and a diode does not help at all.
source [file dirname [info script]]/util.tcl
routed_gcd antenna_layer.tlef {
  same "layers with a stricter rule" [regsub {(LAYER met3\n.*?SIDEAREARATIO PWL) [^;]*;} $lef {\1 ( ( 0 60 ) ( 22.5 60 ) ) ;} lef] 1
}
set before [check_antennas]
check "violations before the repair: $before" [expr {$before > 5}]
same "violations after the repair" [repair_antennas $pdk(diode)] 0
same "violations found by the check" [check_antennas] 0
same "routing violations" [check_drc] 0
same "open nets" [check_routes] 0
same "diodes" [llength [get_cells -quiet ANTENNA_*]] 0
finish
