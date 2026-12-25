#!/bin/bash
# Synthesizes an example with Yosys and writes examples/<design>/netlist/<platform>.v
#
#   flow/synth.sh <platform> <design> [clock period in ps]
#
# The netlists of all examples are in the repository already, so Yosys is needed only to change a
# design. The folder <design> has a file synth.cfg with the top module, the sources, the clock period
# given to ABC for every platform, and optionally the kind of mapping (map=speed or map=area).
set -e
root=$(cd "$(dirname "$0")/.." && pwd)
[ $# -ge 2 ] || { sed -n '2,9p' "$0" | cut -c3-; exit 1; }
platform=$1
dir=$2
[ -d "$dir" ] || dir=$root/examples/$2
command -v yosys > /dev/null || { echo "yosys is not installed"; exit 1; }

top= files= include= defines= map=
declare -A period
. "$dir/synth.cfg"
ps=${3:-${period[$platform]}}

case $platform in
  nangate45) driver=BUF_X4 load=3.898 hi="LOGIC1_X1 Z" lo="LOGIC0_X1 Z"
    skip='^(CLKBUF_|AOI211_X1|OAI211_X1|FILLCELL_|TAPCELL_|ANTENNA_)' ;;
  sky130hd) driver=sky130_fd_sc_hd__buf_4 load=20 hi="sky130_fd_sc_hd__conb_1 HI" lo="sky130_fd_sc_hd__conb_1 LO"
    skip='__(bufbuf|bufinv|clkbuf|clkdlybuf|clkinv|dlygate|dlymetal|edf|lpflow|probe|decap|diode|fill|tap)' ;;
  *) echo "no synthesis settings for $platform"; exit 1 ;;
esac

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
lib=$(ls "$root/platforms/$platform/lib/"*.lib | head -1)
# Yosys and ABC see only the cells they may use.
awk -v skip="$skip" '
  /^[ \t]*cell[ \t]*\(/ { n = $0; sub(/^[^(]*\([ \t"]*/, "", n); sub(/[ \t"]*\).*/, "", n); drop = n ~ skip; depth = 0; on = 1 }
  { if (on) { line = $0; o = gsub(/\{/, "{", line); c = gsub(/\}/, "}", line); depth += o - c; if (!drop) print; if (depth <= 0 && o + c > 0) { on = 0; drop = 0 } } else print }
' "$lib" > "$work/synth.lib"
# Technology mapping: "speed" suits long carry chains, "area" makes smaller netlists with less wire.
case ${map:-area} in
  speed) script='+strash;dch;map,-B,0.9' ;;
  area) script='+&get,-n;&st;&dch;&nf;&put' ;;
  *) echo "map has to be speed or area"; exit 1 ;;
esac
script="$script;buffer,-c;topo;upsize,{D};dnsize,{D};stime,-p"
printf 'set_driving_cell %s\nset_load %s [all_outputs]\n' $driver $load > "$work/abc.constr"

mkdir -p "$dir/netlist"
out=$(cd "$dir" && pwd)/netlist/$platform.v
cd "$dir"
inc=; for i in $include; do inc="$inc -I$i"; done
yosys -q -p "
  read_verilog -sv $inc $defines $files
  hierarchy -check -top $top
  synth -top $top -flatten
  opt
  dfflibmap -liberty $work/synth.lib
  opt
  abc -script $script -D $ps -constr $work/abc.constr -liberty $work/synth.lib
  setundef -zero
  splitnets
  opt_clean -purge
  hilomap -singleton -hicell $hi -locell $lo
  opt_clean -purge
  tee -o $work/stat stat -liberty $work/synth.lib
  write_verilog -noattr -noexpr -nohex -nodec $out" > "$work/log" 2>&1 || { tail -5 "$work/log"; exit 1; }
grep -E "Number of cells|Chip area| cells$" "$work/stat" | tail -2
echo "wrote $out"
