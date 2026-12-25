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
# Places and routes gcd in SKY130 with a changed technology LEF: $edit works on its text in the variable lef.
proc routed_gcd {name edit} {
  global pdk root
  array unset pdk
  set pdk(dir) $root/platforms/sky130hd
  uplevel #0 source $pdk(dir)/platform.tcl
  lassign $pdk(lefs) tech cells
  set lef [text_of $tech]
  eval $edit
  set f [open [scratch $name] w]
  puts $f $lef
  close $f
  read_lef [scratch $name]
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
