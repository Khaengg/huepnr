# Hướng dẫn dùng HuePnR

HuePnR là phần mềm Place and Route viết từ đầu bằng C++17: đọc netlist cổng cùng LEF, Liberty, SDC rồi
làm floorplan, power grid, placement, clock tree, routing, sửa timing, trích RC và ghi GDS. Tên lệnh đặt
theo OpenROAD và OpenSTA, nhưng mã nguồn không lấy từ hai phần mềm đó.

Phần mềm này để học, thử nghiệm và làm thiết kế nhỏ trên PDK mở. Nó **không phải** công cụ sign-off. Xem
phần [Giới hạn](#8-giới-hạn) trước khi tin một con số.

## 1. Cài đặt

Đã thử trên Ubuntu 24.04. Cần trình biên dịch C++17, `make` và Tcl 8.6.

```bash
sudo apt install g++ make tcl-dev
make -j            # ra file build/huepnr
make test          # khoảng 5 giây, dòng cuối phải là "all tests passed"
```

Không cần cài thêm PDK: thư mục `platforms/` đã có Nangate45 và SKY130HD.

## 2. Chạy thử

```bash
build/huepnr -exit flow/flow.tcl sky130hd gcd
```

Mất một, hai giây. Kết quả nằm trong `results/sky130hd/gcd/`. Mở `layout.html` bằng trình duyệt để xem
layout, đọc `timing.rpt` để xem timing.

Lệnh chung là `flow.tcl <platform> <thiết kế> [tên=giá trị ...]`. Vài ví dụ:

```bash
build/huepnr -exit flow/flow.tcl nangate45 riscv32i
build/huepnr -exit flow/flow.tcl sky130hd cordic utilization=60 out=/tmp/cordic60
build/huepnr -exit flow/flow.tcl sky130hd cordic from=cts to=route out=/tmp/cordic60
```

Tám thiết kế mẫu: `gcd`, `spi`, `uart`, `cordic`, `aes`, `picorv32`, `riscv32i`, và `hist` (có hai macro
SRAM, chỉ có trên Nangate45).

## 3. Đọc log

Sau mỗi bước flow in một dòng tóm tắt như sau:

```
placed                   setup WNS   -0.021 TNS     -0.021   hold WNS    0.458 TNS    0.000   area 2765 um2
after clock tree         setup WNS   -0.040 TNS     -0.040   hold WNS    0.458 TNS    0.000   area 2818 um2
repaired                 setup WNS    0.015 TNS      0.000   hold WNS    0.450 TNS    0.000   area 2816 um2
```

- **WNS** ở đây là slack xấu nhất, có thể dương. Dương hoặc bằng 0 là đạt.
- **TNS** là tổng các slack âm của mọi endpoint. Bằng 0 nghĩa là không còn đường nào vi phạm.
- **area** là tổng diện tích cell. Nó tăng sau các bước sửa timing vì cell to lên và có thêm buffer.

So sánh từng dòng với dòng trước nó để biết bước nào làm timing xấu đi. Đó là cách debug nhanh nhất.

Dòng có dạng `[INFO CTS-0012] ...` gồm mức độ, tên khối và mã số. `WARNING` nên đọc, `ERROR` thì flow dừng.

## 4. Từng bước của flow

| Bước | Lệnh chính | Làm gì | Nên nhìn vào đâu |
|---|---|---|---|
| floorplan | `initialize_floorplan`, `tapcell`, `pdngen` | die, core, row, track, tap cell, power grid | utilization, dòng `power grid check` |
| place | `global_placement`, `repair_design`, `repair_timing -setup`, `detailed_placement` | đặt cell, sửa slew/cap, sửa setup | HPWL, WNS trước và sau sửa |
| cts | `clock_tree_synthesis`, `repair_timing -hold` | cây clock, sửa setup rồi hold | latency, skew, số buffer |
| route | `global_route`, `detailed_route`, `repair_antennas` | đi dây thật | overflow, số violation qua từng vòng |
| finish | `extract_parasitics`, sửa timing sau route, ghi file | RC từ dây thật, kiểm tra cuối | dòng `final`, `drc.rpt` |

Vì sao có thứ tự này: mỗi bước cần thông tin mà bước trước tạo ra. Chưa đặt cell thì chưa biết dây dài bao
nhiêu; chưa có cây clock thì chưa biết skew nên chưa sửa hold được; chưa đi dây thật thì RC chỉ là ước
lượng. Bên trong từng khối làm gì thì đọc [DESIGN.md](DESIGN.md).

**Tên lệnh gần tương đương ở tool khác.** Bảng này để dễ nhớ, không phải tương đương một đối một. Innovus ghi
theo Stylus. Phiên bản khác nhau thì option khác nhau, hãy kiểm tra bằng `-help` hoặc `man` trên máy mình.

| HuePnR | Innovus (Stylus) | ICC2 |
|---|---|---|
| `read_lef`, `read_liberty` | `read_physical`, `read_mmmc` | `create_lib` (NDM) |
| `read_verilog`, `link_design` | `read_netlist`, `init_design` | `read_verilog`, `link_block` |
| `initialize_floorplan` | `create_floorplan` | `initialize_floorplan` |
| `add_pdn_stripe`, `pdngen` | `add_stripes`, `route_special` | `create_pg_mesh_pattern`, `compile_pg` |
| `global_placement` + `repair_timing` | `place_opt_design` | `place_opt` |
| `clock_tree_synthesis` | `ccopt_design` | `clock_opt` |
| `global_route`, `detailed_route` | `route_design` | `route_auto` |
| `repair_timing -post_route` | `opt_design -post_route` | `route_opt` |
| `extract_parasitics`, `write_spef` | `extract_rc`, `write_parasitics` | `write_parasitics` |
| `report_checks` | `report_timing` | `report_timing` |
| `check_placement`, `check_drc` | `check_place`, `check_drc` | `check_legality`, `check_routes` |

## 5. Dùng shell

Chạy `build/huepnr` không có tham số để vào shell Tcl. `help` liệt kê lệnh, `help repair*` cho xem cách dùng
các lệnh khớp tên. Mở lại một kết quả đã chạy:

```tcl
set pdk(dir) platforms/sky130hd
source $pdk(dir)/platform.tcl
foreach f $pdk(lefs) { read_lef $f }
foreach f $pdk(libs) { read_liberty $f }
read_def  results/sky130hd/gcd/final.def
read_sdc  results/sky130hd/gcd/final.sdc
read_spef results/sky130hd/gcd/final.spef

report_checks -path_delay max -fields {slew cap}
report_checks -path_delay min
report_clock_skew
report_check_types -max_slew -max_capacitance -violators
```

Đọc một đường timing theo thứ tự: launch clock tới flop đầu, qua data path, rồi so với capture clock ở flop
cuối. `full_clock_expanded` in cả hai đường clock:

```tcl
report_checks -format full_clock_expanded -fields {slew cap net}
```

Object lấy bằng `get_cells`, `get_pins`, `get_nets`, `get_ports`, `get_clocks`, thuộc tính lấy bằng
`get_property`. Ví dụ in 5 flop có slack setup xấu nhất:

```tcl
set rows {}
foreach p [all_registers -data_pins] {
  set s [get_property $p slack_max]
  if {$s ne "INF"} { lappend rows [list $s [get_full_name $p]] }
}
foreach r [lrange [lsort -real -index 0 $rows] 0 4] { puts $r }
```

## 6. Xem layout

`layout.html` chứa sẵn layout, chỉ cần trình duyệt. Cuộn chuột để phóng to, kéo để di chuyển, bấm vào cell,
net hoặc port để xem thông tin. Bên phải là tab Timing (chọn đường, bấm từng stage để thấy nó nằm đâu trên
layout), Object và Report. Bên trái bật tắt lớp, clock tree và chọn Heat map: mật độ cell, độ dày dây, sụt
áp. Trong shell có thể tự tạo bằng `write_html file.html` hoặc `save_image file.png`.

## 7. Bài tập gợi ý

Mỗi bài đổi một thứ rồi so kết quả. Hãy đoán trước, chạy sau, rồi giải thích chỗ đoán sai.

<!-- exercises -->

## 8. Giới hạn

- Chỉ có NLDM, derate chung cho cả thiết kế. Không có AOCV, POCV, LVF, không phân tích crosstalk.
- Nhiều corner Liberty chạy cùng lúc được, nhưng dùng chung một bộ RC.
- Latch không mượn thời gian. Clock gating chỉ kiểm tra ở ICG cell, không suy ra trên cổng AND/OR.
- Macro phải tự đặt bằng `place_macro`. Chỉ đặt được cell cao một row.
- Router kiểm tra các rule mà hai PDK ở đây dùng. LEF có rule khác thì lúc đọc sẽ có cảnh báo `LEF-0003`.
- Sụt áp là static, dòng điện ước lượng từ activity giả định.
- Chưa có metal fill, useful skew, tái cấu trúc logic.

Danh sách đầy đủ ở [DESIGN.md](DESIGN.md#limits). Trước khi mang đi sản xuất thì phải kiểm tra lại bằng deck
của foundry và công cụ sign-off.

## 9. Đưa thiết kế của mình vào

1. Tổng hợp RTL ra netlist cổng, một file Verilog, dùng cell của platform. Có Yosys thì tham khảo
   `flow/synth.sh`; dùng Design Compiler cũng được.
2. Viết file SDC.
3. Tạo thư mục có `<platform>.tcl` như trong [examples/README.md](../examples/README.md#your-own-design).
4. Chạy `build/huepnr -exit flow/flow.tcl sky130hd đường/dẫn/thư/mục`.

Lần đầu nên để utilization thấp (40 tới 50) và chu kỳ clock rộng. Chạy trơn tru rồi mới siết dần từng thứ.

## 10. Khi gặp lỗi

| Hiện tượng | Thường là do | Cách kiểm tra |
|---|---|---|
| `No paths found.`, slack `INF` | chưa có `create_clock`, hoặc sai tên port nên lệnh trong SDC không bắt được gì | cảnh báo `TCL-0001 object ... was not found`, `report_clocks` |
| WNS âm rất lớn ngay ở dòng `zero wire load` | constraint hoặc netlist, không phải placement | `report_checks`, xem lại chu kỳ và I/O delay |
| Overflow nhiều, detailed route không về 0 | utilization cao, macro chừa khe hẹp | giảm `utilization`, xem bản đồ độ dày dây trong `layout.html` |
| Hold vi phạm nhiều ở đường in2reg | input delay min nhỏ hơn latency của clock | `report_checks -path_delay min`, `report_clock_skew` |
| `WARNING TCL-0002` | option được nhận cho tương thích nhưng không có tác dụng | `help <lệnh>` |
| `WARNING SDC-0006` | constraint chưa hỗ trợ, **đã bị bỏ qua** | đọc lại xem kết quả có còn ý nghĩa không |

## 11. Đọc mã nguồn

Mỗi khối là một thư mục trong `src/`, dài từ vài trăm tới khoảng hai nghìn dòng. Nên bắt đầu từ khối
nhỏ và dễ thấy kết quả: `cts/` (cây clock), rồi `dpl/` (đặt hợp lệ), `gpl/` (đặt toàn cục), sau đó mới tới
`sta/` và `drt/`. Đọc file `.h` trước, rồi đọc song song với phần tương ứng trong [DESIGN.md](DESIGN.md).
