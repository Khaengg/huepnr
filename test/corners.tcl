# Two library corners at the same time, a driving cell in front of the clock port.
# reference/corners.tcl made the expected numbers with OpenSTA 2.5.
source [file dirname [info script]]/util.tcl
set ref $root/test/reference
source $ref/corner_lib.tcl
load_platform nangate45 0
define_corners slow fast
foreach {c factor} {slow 1.3 fast 0.7} {
  corner_lib $pdk(libs) [scratch corner_$c.lib] $c $factor $root/examples/gcd/netlist/nangate45.v
  read_liberty -corner $c [scratch corner_$c.lib]
}
read_verilog $root/examples/gcd/netlist/nangate45.v
link_design gcd
read_sdc $ref/corners.sdc
foreach c {slow fast} {
  foreach mm {max min} {
    redirect -variable text { report_checks -corner $c -path_delay $mm -format end -digits 6 -group_count 1000 }
    foreach line [split $text \n] {
      if {[regexp {^\S+ +(\S+) +(-?[0-9.]+) *$} $line -> pin slack]} { set got($c,$mm,$pin) $slack }
    }
  }
}
set worst 0
foreach line [split [string trim [text_of $ref/corners.txt]] \n] {
  lassign $line c mm pin want
  if {![info exists got($c,$mm,$pin)]} { check "no slack for $pin, $c $mm" 0; continue }
  near "$c $mm slack of $pin" $got($c,$mm,$pin) $want 0.00002
  set worst [expr {max($worst, abs($got($c,$mm,$pin) - $want))}]
  set least($mm) [expr {[info exists least($mm)] ? min($least($mm), $want) : $want}]
}
puts "largest difference to OpenSTA $worst ns"
near "worst setup slack over the corners" [worst_slack -max] $least(max) 0.00002
near "worst hold slack over the corners" [worst_slack -min] $least(min) 0.00002
fails "an unknown corner" { report_checks -corner typical }
finish
