# Helpers for the regression tests. Every test sources this file first and ends with "finish".
set root [file dirname [file dirname [file normalize [info script]]]]
set failures 0
set checks 0

proc check {what ok} {
  global failures checks
  incr checks
  if {!$ok} { incr failures; puts "  FAILED: $what" }
}
proc same {what got want} { check "$what: got $got, expected $want" [expr {$got eq $want}] }
proc near {what got want tol} { check "$what: got $got, expected $want +- $tol" [expr {abs($got - $want) <= $tol}] }
proc fails {what script} { check "$what should be an error" [catch {uplevel #0 $script}] }

proc load_platform {name {libs 1}} {
  global pdk root
  array unset pdk
  set pdk(dir) $root/platforms/$name
  uplevel #0 source $pdk(dir)/platform.tcl
  foreach f $pdk(lefs) { read_lef $f }
  if {$libs} { foreach f $pdk(libs) { read_liberty $f } }
}
proc load_netlist {platform design top} {
  global root
  load_platform $platform
  read_verilog $root/examples/$design/netlist/$platform.v
  link_design $top
}
proc scratch {name} {
  set dir [expr {[info exists ::env(HUEPNR_TMP)] ? $::env(HUEPNR_TMP) : "/tmp/huepnr_test"}]
  file mkdir $dir
  return $dir/$name
}
proc text_of {file} { set f [open $file]; set t [read $f]; close $f; return $t }
proc finish {} {
  global failures checks
  if {$failures} { puts "$failures of $checks checks failed"; exit 1 }
  puts "$checks checks passed"
  exit 0
}
