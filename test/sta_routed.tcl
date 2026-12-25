# Slack per edge on a routed design with a clock tree: reference pins, latencies that a delay
# includes, exceptions for one edge, recovery and removal, derates with CRPR, SPEF.
# reference/routed.tcl made the expected numbers with OpenSTA 2.5.
source [file dirname [info script]]/util.tcl
set ref $root/test/reference
load_platform sky130hd
read_verilog $ref/routed.v
link_design gcd

proc compare {file tol} {
  global ref
  set worst 0
  foreach line [split [string trim [text_of $ref/$file]] \n] {
    set pin [lindex $line 0]
    set obj [expr {[string match */* $pin] ? [get_pins $pin] : [get_ports $pin]}]
    foreach name {slack_max_rise slack_max_fall slack_min_rise slack_min_fall} want [lrange $line 1 end] {
      set got [get_property $obj $name]
      if {$got eq $want} { check "" 1; continue }
      if {$got eq "INF" || $want eq "INF"} { check "$file: $name of $pin is $got, expected $want" 0; continue }
      near "$file: $name of $pin" $got $want $tol
      set worst [expr {max($worst, abs($got - $want))}]
    }
  }
  puts "$file: largest difference to OpenSTA $worst ns"
}
read_sdc $ref/routed.sdc
compare routed.txt 0.0002
near "incremental timing" [check_incremental_timing] 0 1e-6
read_sdc $ref/routed_ocv.sdc
compare routed_ocv.txt 0.0002
read_spef $ref/routed.spef
compare routed_spef.txt 0.02
compare routed_arnoldi.txt 0.003
near "incremental timing" [check_incremental_timing] 0 1e-6
finish
