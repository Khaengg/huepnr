# Setup and hold slack of every endpoint of a small design with derates, two clocks and path
# exceptions. reference/sta.tcl made the expected numbers with OpenSTA 2.5.
source [file dirname [info script]]/util.tcl
load_netlist nangate45 gcd gcd
read_sdc $root/test/reference/sta.sdc
set worst 0
foreach line [split [string trim [text_of $root/test/reference/sta.txt]] \n] {
  lassign $line pin setup hold
  set obj [expr {[string match */* $pin] ? [get_pins $pin] : [get_ports $pin]}]
  foreach {name want} [list slack_max $setup slack_min $hold] {
    set got [get_property $obj $name]
    if {$got eq $want} { check "" 1; continue }
    near "$name of $pin" $got $want 0.0002
    set worst [expr {max($worst, abs($got - $want))}]
  }
}
puts "largest difference to OpenSTA: $worst ns"
near "incremental timing" [check_incremental_timing] 0 1e-6
finish
