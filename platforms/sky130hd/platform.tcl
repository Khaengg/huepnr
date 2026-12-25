# SkyWater 130 nm, high density standard cells (sky130_fd_sc_hd).
# Lengths in um, resistance in kohm (per um for wires, per cut for vias), capacitance in pF/um.

set pdk(name)       sky130hd
set pdk(lefs)       [list $pdk(dir)/lef/sky130_fd_sc_hd.tlef \
                          $pdk(dir)/lef/sky130_fd_sc_hd_merged.lef]
set pdk(libs)       [list $pdk(dir)/lib/sky130_fd_sc_hd__tt_025C_1v80.lib]
set pdk(gds)        [list $pdk(dir)/gds/sky130_fd_sc_hd.gds]
set pdk(gds_map)    $pdk(dir)/gds.map
set pdk(rcx_rules)  $pdk(dir)/rcx.rules

set pdk(site)       unithd
set pdk(dont_use)   {*probe* *lpflow* *__fill_* *__tap* *__diode* *__decap*}
set pdk(fillers)    {sky130_fd_sc_hd__fill_8 sky130_fd_sc_hd__fill_4 sky130_fd_sc_hd__fill_2 sky130_fd_sc_hd__fill_1}
set pdk(tie_high)   sky130_fd_sc_hd__conb_1/HI
set pdk(tie_low)    sky130_fd_sc_hd__conb_1/LO
set pdk(diode)      sky130_fd_sc_hd__diode_2

set pdk(io_hor)     met3
set pdk(io_ver)     met2
set pdk(signal)     met1-met5
set pdk(clock)      met3-met5
set pdk(core_space) 2.0
set pdk(utilization) 45

proc pdk_tracks {} {
  make_tracks li1  -x_offset 0.23 -x_pitch 0.46 -y_offset 0.17 -y_pitch 0.34
  make_tracks met1 -x_offset 0.17 -x_pitch 0.34 -y_offset 0.17 -y_pitch 0.34
  make_tracks met2 -x_offset 0.23 -x_pitch 0.46 -y_offset 0.23 -y_pitch 0.46
  make_tracks met3 -x_offset 0.34 -x_pitch 0.68 -y_offset 0.34 -y_pitch 0.68
  make_tracks met4 -x_offset 0.46 -x_pitch 0.92 -y_offset 0.46 -y_pitch 0.92
  make_tracks met5 -x_offset 1.70 -x_pitch 3.40 -y_offset 1.70 -y_pitch 3.40
}

proc pdk_tapcells {} {
  tapcell -distance 14 -tapcell_master sky130_fd_sc_hd__tapvpwrvgnd_1
}

proc pdk_floorplan {} {
  pdk_tracks
  pdk_tapcells
}

# Rails on met1, vertical straps on met4, horizontal straps on met5.
# The strap pitch shrinks on small cores so that every rail still meets both nets.
# Two straps of each net at least, on a grid of 0.02 um.
proc pitch_for {core pitch} {
  if {$pitch > $core / 2.0} { return [expr {floor($core / 2.0 / 0.02) * 0.02}] }
  return $pitch
}

proc pdk_power_grid {core_w core_h} {
  add_global_connection -net VDD -pin_pattern {^VPWR$} -power
  add_global_connection -net VDD -pin_pattern {^VPB$}
  add_global_connection -net VSS -pin_pattern {^VGND$} -ground
  add_global_connection -net VSS -pin_pattern {^VNB$}
  global_connect
  set_voltage_domain -name CORE -power VDD -ground VSS
  define_pdn_grid -name grid -voltage_domains CORE -pins met5
  set px [pitch_for $core_w 27.14]
  set py [pitch_for $core_h 27.20]
  add_pdn_stripe  -grid grid -layer met1 -width 0.48 -followpins
  add_pdn_stripe  -grid grid -layer met4 -width 1.60 -pitch $px -offset [expr {$px / ($px < 27.14 ? 4 : 2)}]
  add_pdn_stripe  -grid grid -layer met5 -width 1.60 -pitch $py -offset [expr {$py / ($py < 27.20 ? 4 : 2)}]
  add_pdn_connect -grid grid -layers {met1 met4}
  add_pdn_connect -grid grid -layers {met4 met5}
  pdngen
}

proc pdk_wire_rc {} {
  set_layer_rc -layer li1  -resistance 7.176e-02   -capacitance 1.499e-04
  set_layer_rc -layer met1 -resistance 1.20565e-03 -capacitance 1.72375e-04
  set_layer_rc -layer met2 -resistance 1.22132e-03 -capacitance 1.36233e-04
  set_layer_rc -layer met3 -resistance 1.66281e-04 -capacitance 2.14962e-04
  set_layer_rc -layer met4 -resistance 1.68093e-04 -capacitance 1.48128e-04
  set_layer_rc -layer met5 -resistance 1.83558e-05 -capacitance 1.54087e-04
  set_layer_rc -via mcon   -resistance 9.249146e-3
  set_layer_rc -via via    -resistance 4.5e-3
  set_layer_rc -via via2   -resistance 3.368786e-3
  set_layer_rc -via via3   -resistance 0.376635e-3
  set_layer_rc -via via4   -resistance 0.00580e-3
  # Mix of the layers that signals use, at 30% track usage; fitted to extracted designs.
  set_wire_rc -signal -resistance 7.7e-04 -capacitance 1.68e-04
  set_wire_rc -clock  -layer met3
}

proc pdk_routing {} {
  global pdk
  set_routing_layers -signal $pdk(signal) -clock $pdk(clock)
  set_global_routing_layer_adjustment met1-met5 0.2
}
