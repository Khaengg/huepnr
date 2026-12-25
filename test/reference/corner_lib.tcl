# Makes the library of a corner for the tests: the cells of a netlist with all delays and constraints
# times a factor. Plain Tcl, used by HuePnR and by OpenSTA.
proc corner_lib {in out name factor netlist} {
  set f [open $netlist]; set v [read $f]; close $f
  foreach c [regexp -all -inline {[A-Z][A-Z0-9]*_X[0-9]+} $v] { set used($c) 1 }
  set f [open $in]
  set o [open $out w]
  set keep 1
  set scale 0
  while {[gets $f line] >= 0} {
    if {[regexp {^\s*library\s*\(} $line]} { set line "library ($name) \{" }
    if {[regexp {^\s*cell\s*\((\w+)\)} $line -> c]} { set keep [info exists used($c)] }
    if {!$keep} continue
    if {[regexp {^\s*(\w+)\s*\([^)]*\)\s*\{} $line -> group]} { set scale [regexp {^(cell_rise|cell_fall|rise_constraint|fall_constraint)$} $group] }
    if {$scale && [string match {*"*} $line] && ![string match *index_* $line]} {
      regsub -all {[-0-9.]+} $line {[expr {& * $factor}]} line
      set line [subst -nobackslashes $line]
    }
    puts $o $line
  }
  if {!$keep} { puts $o "\}" }
  close $f
  close $o
}
