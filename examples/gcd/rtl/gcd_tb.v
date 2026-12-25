// Compares the hardware with a software GCD for random pairs.
`timescale 1ns/1ps
module gcd_tb;
  reg         clk = 0, rst_n = 0, in_valid = 0, out_ready = 1;
  reg  [15:0] in_a = 0, in_b = 0;
  wire        in_ready, out_valid;
  wire [15:0] out;
  integer     i, errors = 0;
  reg  [15:0] x, y, t;

  gcd dut (.clk(clk), .rst_n(rst_n), .in_valid(in_valid), .in_ready(in_ready), .in_a(in_a), .in_b(in_b),
           .out_valid(out_valid), .out_ready(out_ready), .out(out));

  always #5 clk = ~clk;

  initial begin
    repeat (3) @(negedge clk);
    rst_n = 1;
    for (i = 0; i < 200; i = i + 1) begin
      @(negedge clk);
      in_a = $random; in_b = $random; in_a = in_a >> 4; in_b = in_b >> 4;
      if (i == 0) in_b = 0;
      if (i == 1) begin in_a = 0; in_b = 7; end
      in_valid = 1;
      while (!in_ready) @(negedge clk);
      @(negedge clk) in_valid = 0;
      while (!out_valid) @(negedge clk);
      x = in_a; y = in_b;
      while (y != 0) begin t = x % y; x = y; y = t; end
      if (out !== x) begin errors = errors + 1; $display("gcd(%0d, %0d) = %0d, expected %0d", in_a, in_b, out, x); end
    end
    if (errors == 0) $display("PASS: 200 pairs"); else $display("FAIL: %0d wrong results", errors);
    $finish;
  end
endmodule
