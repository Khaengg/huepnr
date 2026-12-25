// Sends random frames and compares every bin with a model.
// iverilog -DSIMULATION -o hist_tb rtl/*.v && ./hist_tb
`timescale 1ns/1ps
module hist_tb;
  reg clk = 0, rst_n = 0, in_valid = 0, in_last = 0;
  reg [7:0] in_data = 0;
  wire in_ready, out_valid, out_last;
  wire [7:0] out_bin;
  wire [31:0] out_count;
  hist dut (.*);
  always #0.5 clk = ~clk;

  integer model [0:3][0:255];
  integer f, i, n, seed = 1, sent, got = 0, frame = 0, errors = 0;

  // Checker: frames come out in order, bins from 0 to 255.
  always @(posedge clk) if (rst_n && out_valid) begin
    if (out_bin !== got[7:0] || out_count !== model[frame][out_bin] || out_last !== (got == 255)) begin
      errors = errors + 1;
      if (errors < 10) $display("frame %0d bin %0d: got bin %0d count %0d, expected %0d", frame, got, out_bin, out_count, model[frame][got]);
    end
    got = got + 1;
    if (got == 256) begin got = 0; frame = frame + 1; end
  end

  initial begin
    for (f = 0; f < 4; f = f + 1) for (i = 0; i < 256; i = i + 1) model[f][i] = 0;
    repeat (4) @(negedge clk);
    rst_n = 1;
    for (f = 0; f < 4; f = f + 1) begin
      n = 1 + $urandom(seed) % 900;   // short frames have to wait for the frame before
      for (sent = 0; sent < n;) begin
        @(negedge clk);
        in_valid = $urandom % 4 != 0;
        in_data = f == 0 ? $urandom : $urandom % 16;
        in_last = sent == n - 1;
        #0.1;
        if (in_valid && in_ready) begin model[f][in_data] = model[f][in_data] + 1; sent = sent + 1; end
      end
      @(negedge clk) in_valid = 0;
    end
    repeat (3000) @(negedge clk);
    if (errors == 0 && frame == 4) $display("PASS: %0d frames", frame);
    else $display("FAIL: %0d errors, %0d frames", errors, frame);
    $finish;
  end
endmodule
