# Diodes repair antenna violations. A small design has none, so this one gets rules that are ten times
# as strict as those of SKY130.
source [file dirname [info script]]/util.tcl
routed_gcd antenna.tlef {
  same "layers with a stricter rule" [regsub -all {SIDEAREARATIO PWL \( \( 0 400 \) \( 0.0125 400 \)} $lef {SIDEAREARATIO PWL ( ( 0 40 ) ( 0.0125 40 )} lef] 5
}
set before [check_antennas]
check "violations before the repair: $before" [expr {$before > 5}]
same "violations after the repair" [repair_antennas $pdk(diode) -ratio_margin 10] 0
same "violations found by the check" [check_antennas] 0
same "routing violations" [check_drc] 0
same "open nets" [check_routes] 0
same "problems of the placement" [check_placement] 0
check "diodes were used" [expr {[llength [get_cells ANTENNA_*]] > 5}]
fails "a margin of 100%" {repair_antennas $pdk(diode) -ratio_margin 100}
finish
