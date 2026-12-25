# Writes docs/COMMANDS.md from the built-in help. Run from the top folder:
#   build/huepnr -exit tools/commands.tcl
set out [open docs/COMMANDS.md w]
puts $out "# Commands

Made with \`build/huepnr -exit tools/commands.tcl\` from the built-in help. In the shell, \`help\` lists the
commands and \`help <pattern>\` shows the options of the commands that match.

Options can be shortened as long as they stay unique. Options in square brackets are optional, and
\`value\` stands for the argument of an option. Lengths are in um; times, capacitances and resistances
are in the units of the first Liberty file. Objects can be given by name or as the result of
\`get_cells\`, \`get_pins\`, \`get_ports\`, \`get_nets\` and \`get_clocks\`.

Many commands and options have the names that OpenROAD and OpenSTA use, so that scripts look familiar.
Options that are accepted only to keep such scripts running are listed under *without effect*; the
shell prints a warning when a script uses one."
redirect -variable all { help }
foreach line [split [string trim $all] \n] {
  if {![string match " *" $line]} { puts $out "\n## [string toupper $line 0 0]"; continue }
  set cmd [lindex $line 0]
  redirect -variable text "help $cmd"
  puts $out "\n### `$cmd`\n"
  foreach l [split [string trim $text] \n] {
    set l [string trim $l]
    if {[regexp {^usage: (.*)$} $l -> u]} {
      puts $out "\n```\n$u\n```"
    } elseif {[regexp {^accepted without effect: *(.*)$} $l -> u]} {
      puts $out "\nWithout effect: `[join $u {`, `}]`"
    } elseif {[regexp {^\S+ - (.*)$} $l -> u]} {
      puts $out "[string toupper $u 0 0]."
    }
  }
}
close $out
