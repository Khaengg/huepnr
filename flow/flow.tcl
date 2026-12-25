# Netlist to GDSII.
#
#   huepnr -exit flow/flow.tcl <platform> <design> ?name=value ...?
#
# <platform> is a folder under platforms/ (or a path), <design> a folder under examples/ (or a path)
# that holds <platform>.tcl. Settings from that file can be overridden on the command line:
#
#   huepnr -exit flow/flow.tcl sky130hd spi utilization=50 from=cts to=route
#
# Stages: floorplan place cts route finish. Every stage leaves a DEF, so a later run can start in the middle.

set root [file dirname [file dirname [file normalize [info script]]]]

# ---------------------------------------------------------------- helpers

proc stage {name body} {
  global cfg stages
  set i [lsearch $stages $name]
  if {$i < [lsearch $stages $cfg(from)] || $i > [lsearch $stages $cfg(to)]} return
  puts "\n==== $name ===="
  set t0 [clock milliseconds]
  uplevel #0 $body
  puts [format "==== %s done in %.1f s" $name [expr {([clock milliseconds] - $t0) / 1000.0}]]
}

proc setup_design {} {
  global cfg pdk
  read_sdc $cfg(sdc)
  set_dont_use $pdk(dont_use)
  pdk_wire_rc
  pdk_routing
}

# Every later step changes the delays a little, so aim for 0.5% of the shortest period more than needed.
proc spare {} {
  set t {}
  foreach c [all_clocks] { lappend t [get_property $c period] }
  return [expr {[llength $t] ? 0.005 * [lindex [lsort -real $t] 0] : 0}]
}

proc fix_setup {} {
  global cfg
  set m [expr {$cfg(setup_margin) eq "" ? [spare] : $cfg(setup_margin)}]
  repair_timing -setup -setup_margin $m -slew_margin $cfg(slew_margin) -cap_margin $cfg(cap_margin)
}

proc fix_hold {} {
  global cfg
  repair_timing -hold -hold_margin $cfg(hold_margin) -slew_margin $cfg(slew_margin) -cap_margin $cfg(cap_margin)
}

# Repairs what extraction brings to light on the routed design. Few cells change, and only their nets
# are routed again.
proc fix_routed {} {
  global cfg pdk
  set margin [spare]
  set last {}
  for {set k 1} {$k <= $cfg(post_route_passes)} {incr k} {
    set setup [worst_slack -max]
    set hold [worst_slack -min]
    set drv [drv_violations]
    if {$setup >= 0 && $hold >= 0 && !$drv} break
    set now [list [expr {min($setup, 0)}] [expr {min($hold, 0)}] $drv]
    if {$now eq $last} break
    set last $now
    remove_fillers
    if {$drv} { repair_design }
    if {$setup < 0} { repair_timing -setup -post_route -setup_margin $margin }
    if {$hold < 0} { repair_timing -hold -post_route -hold_margin $margin }
    detailed_placement
    filler_placement $pdk(fillers)
    detailed_route -changed -droute_end_iter $cfg(route_iterations)
    repair_antennas $pdk(diode) -ratio_margin $cfg(antenna_margin)
    extract_parasitics
    timing_note "after post-route fix $k"
  }
}

proc timing_note {when} {
  puts [format "%-24s setup WNS %8.3f TNS %10.3f   hold WNS %8.3f TNS %8.3f   area %.0f um2" $when \
    [worst_slack -max] [total_negative_slack -max] [worst_slack -min] [total_negative_slack -min] [design_area]]
}

proc save {name} {
  global cfg
  write_def $cfg(out)/$name.def
}

# ---------------------------------------------------------------- settings

if {[llength $argv] < 2} { puts "usage: huepnr -exit flow/flow.tcl <platform> <design> ?name=value ...?"; exit 1 }
lassign $argv platform design
set pdk(dir) [expr {[file isdirectory $platform] ? [file normalize $platform] : "$root/platforms/$platform"}]
source $pdk(dir)/platform.tcl

set stages {floorplan place cts route finish}
array set cfg {
  from floorplan to finish
  utilization {} aspect_ratio 1.0 die_area {} core_area {} core_space {}
  density {} density_addon 0.20
  timing_driven 1 routability_driven 1
  setup_margin {} hold_margin 0.0
  slew_margin 10 cap_margin 10
  route_iterations 64 post_route_passes 3 antenna_margin 5
  gds 1 pictures 1
  lefs {} libs {} gds_files {}
  macros {} macro_halo 2.0
}
set cfg(dir) [expr {[file isdirectory $design] ? [file normalize $design] : "$root/examples/$design"}]
source $cfg(dir)/$pdk(name).tcl
foreach a [lrange $argv 2 end] {
  if {![regexp {^(\w+)=(.*)$} $a -> k v]} { puts "expected name=value, got $a"; exit 1 }
  set cfg($k) $v
}
foreach k {utilization core_space} { if {$cfg($k) eq ""} { set cfg($k) $pdk($k) } }
if {![info exists cfg(out)]} { set cfg(out) results/$pdk(name)/[file tail $cfg(dir)] }
file mkdir $cfg(out)
puts "platform $pdk(name), design $cfg(top), results in $cfg(out)"

foreach f [concat $pdk(lefs) $cfg(lefs)] { read_lef $f }
foreach f [concat $pdk(libs) $cfg(libs)] { read_liberty $f }

# A run that starts in the middle picks up the DEF of the stage before.
if {$cfg(from) ne "floorplan"} {
  read_def $cfg(out)/[lindex $stages [expr {[lsearch $stages $cfg(from)] - 1}]].def
  setup_design
  if {[lsearch $stages $cfg(from)] > [lsearch $stages cts]} { set_propagated_clock [all_clocks] }
}

# ---------------------------------------------------------------- flow

stage floorplan {
  read_verilog $cfg(netlist)
  link_design $cfg(top)
  setup_design
  if {$cfg(die_area) ne ""} {
    initialize_floorplan -die_area $cfg(die_area) -core_area $cfg(core_area) -site $pdk(site)
  } else {
    initialize_floorplan -utilization $cfg(utilization) -aspect_ratio $cfg(aspect_ratio) -core_space $cfg(core_space) -site $pdk(site)
  }
  pdk_tracks
  lassign [core_area] lx ly hx hy
  # Macros, with x and y from the lower left corner of the core.
  foreach m $cfg(macros) {
    lassign $m name x y orient
    place_macro -macro_name $name -location [list [expr {$lx + $x}] [expr {$ly + $y}]] \
      -orientation [expr {$orient eq "" ? "R0" : $orient}]
  }
  if {[llength $cfg(macros)]} { cut_rows -halo_width_x $cfg(macro_halo) -halo_width_y $cfg(macro_halo) }
  pdk_tapcells
  pdk_power_grid [expr {$hx - $lx}] [expr {$hy - $ly}]
  insert_tiecells $pdk(tie_high)
  insert_tiecells $pdk(tie_low)
  timing_note "zero wire load"
  save floorplan
}

stage place {
  set opt [list -place_ios -hor_layers $pdk(io_hor) -ver_layers $pdk(io_ver) -density_lb_addon $cfg(density_addon)]
  if {$cfg(density) ne ""} { lappend opt -density $cfg(density) }
  if {$cfg(timing_driven)} { lappend opt -timing_driven }
  if {$cfg(routability_driven)} { lappend opt -routability_driven }
  global_placement {*}$opt
  estimate_parasitics -placement
  timing_note "global placement"
  repair_design -slew_margin $cfg(slew_margin) -cap_margin $cfg(cap_margin)
  timing_note "after repair_design"
  fix_setup
  timing_note "after repair_timing"
  detailed_placement
  if {$cfg(routability_driven)} { improve_placement -routability_driven } else { improve_placement }
  check_placement
  estimate_parasitics -placement
  timing_note "placed"
  save place
}

stage cts {
  estimate_parasitics -placement
  clock_tree_synthesis
  set_propagated_clock [all_clocks]
  detailed_placement
  estimate_parasitics -placement
  report_clock_skew
  timing_note "after clock tree"
  fix_setup
  fix_hold
  detailed_placement
  check_placement
  estimate_parasitics -placement
  timing_note "repaired"
  save cts
}

stage route {
  filler_placement $pdk(fillers)
  global_route
  estimate_parasitics -global_routing
  timing_note "global route"
  detailed_route -droute_end_iter $cfg(route_iterations) -output_drc $cfg(out)/route_drc.rpt
  repair_antennas $pdk(diode) -ratio_margin $cfg(antenna_margin)
  save route
}

stage finish {
  extract_parasitics -ext_model_file $pdk(rcx_rules)
  timing_note "extracted"
  fix_routed
  check_placement
  check_routes
  puts "routing violations: [check_drc -output_file $cfg(out)/drc.rpt]"
  timing_note "final"
  write_spef    $cfg(out)/final.spef
  write_def     $cfg(out)/final.def
  write_verilog $cfg(out)/final.v
  write_sdc     $cfg(out)/final.sdc
  if {$cfg(gds)} { write_gds -layer_map $pdk(gds_map) -merge [concat $pdk(gds) $cfg(gds_files)] $cfg(out)/final.gds }
  redirect -file $cfg(out)/timing.rpt {
    report_timing_summary
    report_checks -path_delay max -fields {slew cap net} -digits 3
    report_checks -path_delay min -fields {slew cap net} -digits 3
    report_check_types -violators -max_slew -max_capacitance -max_fanout
    report_clock_skew
  }
  redirect -file $cfg(out)/design.rpt { report_design_area; report_cell_usage; report_power; report_wire_length }
  report_check_types -max_slew -max_capacitance -max_fanout
  report_power
  foreach net {VDD VSS} { check_power_grid -net $net }
  redirect -file $cfg(out)/ir_drop.rpt { foreach net {VDD VSS} { analyze_power_grid -net $net } }
  if {$cfg(pictures)} {
    write_html $cfg(out)/layout.html
    save_image $cfg(out)/layout.png
  }
  write_metrics $cfg(out)/metrics.json
}
