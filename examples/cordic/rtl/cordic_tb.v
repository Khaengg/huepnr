// Sweeps the angle and compares with $sin and $cos.
`timescale 1ns/1ps
module cordic_tb;
  reg                clk = 0, rst_n = 0, in_valid = 0;
  reg  signed [15:0] angle = 0;
  wire               out_valid;
  wire signed [15:0] cosine, sine;
  integer            k, n = 0;
  real               a, ec, es, worst = 0;
  reg  signed [15:0] sent [0:4095];

  cordic dut (.clk(clk), .rst_n(rst_n), .in_valid(in_valid), .angle(angle), .out_valid(out_valid), .cosine(cosine), .sine(sine));

  always #5 clk = ~clk;

  always @(negedge clk) if (out_valid) begin
    a  = sent[n] * 3.14159265358979 / 32768.0;
    ec = cosine - 16384.0 * $cos(a); if (ec < 0) ec = -ec;
    es = sine   - 16384.0 * $sin(a); if (es < 0) es = -es;
    if (ec > worst) worst = ec;
    if (es > worst) worst = es;
    n = n + 1;
  end

  initial begin
    repeat (3) @(negedge clk);
    rst_n = 1;
    for (k = 0; k < 4096; k = k + 1) begin
      @(negedge clk);
      angle = -32768 + 16 * k + (k % 13);
      sent[k] = angle;
      in_valid = 1;
    end
    @(negedge clk) in_valid = 0;
    repeat (40) @(negedge clk);
    if (n == 4096 && worst < 4.0) $display("PASS: %0d angles, largest error %.2f of 16384", n, worst);
    else $display("FAIL: %0d results, largest error %.2f of 16384", n, worst);
    $finish;
  end
endmodule
