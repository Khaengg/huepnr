# Writes corners.txt with OpenSTA. Run it in this directory: sta -no_init -exit corners.tcl
# Lines: corner, max or min, end point, slack.
set here [pwd]
set root [file dirname [file dirname $here]]
set tmp [exec mktemp -d]
source $here/corner_lib.tcl
set netlist $root/examples/gcd/netlist/nangate45.v
define_corners slow fast
foreach {c factor} {slow 1.3 fast 0.7} {
  corner_lib $root/platforms/nangate45/lib/NangateOpenCellLibrary_typical.lib $tmp/$c.lib $c $factor $netlist
  read_liberty -corner $c $tmp/$c.lib
}
read_verilog $netlist
link_design gcd
read_sdc $here/corners.sdc
set f [open $here/corners.txt w]
foreach c {slow fast} {
  foreach mm {max min} {
    report_checks -corner $c -path_delay $mm -format end -digits 6 -group_count 1000 > $tmp/report
    set r [open $tmp/report]
    while {[gets $r line] >= 0} {
      if {[regexp {^(\S+) .* (-?[0-9.]+) \((MET|VIOLATED)\)} $line -> pin slack]} { puts $f "$c $mm $pin $slack" }
    }
    close $r
  }
}
close $f
file delete -force $tmp
