# The GDSII writer: units, structures and references of a routed design. The cells of Nangate45 are drawn on a
# finer grid (0.1 nm) than the one of the design (0.5 nm).
source [file dirname [info script]]/util.tcl

# Reads a GDSII file into the array g: units (hex), names of the structures, and for each of them its
# references, texts and bytes.
proc read_gds {file g_name} {
  upvar $g_name g
  array unset g
  set f [open $file rb]
  set data [read $f]
  close $f
  set i 0
  set g(names) {}
  while {[binary scan $data @${i}Sucu n type] == 2 && $n >= 4} {
    set body [string range $data $i+4 [expr {$i + $n - 1}]]
    incr i $n
    switch $type {
      3 { binary scan $body H* g(units) }
      6 {
        set s [string trimright $body \0]
        set begin $i
        lappend g(names) $s
        set g(refs,$s) {}
        set g(texts,$s) {}
      }
      7 { set g(bytes,$s) [string range $data $begin $i-5] }
      18 { lappend g(refs,$s) [string trimright $body \0] }
      25 { lappend g(texts,$s) [string trimright $body \0] }
    }
  }
}

load_netlist nangate45 gcd gcd
read_sdc $root/examples/gcd/nangate45.sdc
initialize_floorplan -utilization 50 -core_space 1 -site $pdk(site)
pdk_floorplan
lassign [core_area] a b c d
pdk_power_grid [expr {$c - $a}] [expr {$d - $b}]
global_placement -place_ios -hor_layers $pdk(io_hor) -ver_layers $pdk(io_ver)
detailed_placement
filler_placement $pdk(fillers)
global_route
detailed_route
write_gds -layer_map $pdk(gds_map) -merge $pdk(gds) [scratch gcd.gds]
read_gds [scratch gcd.gds] g
read_gds [lindex $pdk(gds) 0] lib

same "units" $g(units) $lib(units)
same "structures with the same name" [expr {[llength $g(names)] - [llength [lsort -unique $g(names)]]}] 0
set cells [get_cells *]
set count 0
foreach r $g(refs,gcd) { if {[info exists lib(bytes,$r)]} { incr count } }
same "references to library cells" $count [llength $cells]
set lost 0
foreach s $g(names) { foreach r $g(refs,$s) { if {![info exists g(bytes,$r)]} { incr lost } } }
same "references without a structure" $lost 0
set changed 0
foreach s $g(names) { if {[info exists lib(bytes,$s)] && $lib(bytes,$s) ne $g(bytes,$s)} { incr changed } }
same "library cells that differ from the library" $changed 0
set missing 0
foreach p [get_ports *] { if {[get_property $p full_name] ni $g(texts,gcd)} { incr missing } }
same "ports without a label" $missing 0
finish
