// Greatest common divisor by repeated subtraction (Euclid).
//
// A pair is taken when in_valid and in_ready are high. The result is held on out with out_valid
// until out_ready is high.
module gcd #(
  parameter W = 16
) (
  input              clk,
  input              rst_n,
  input              in_valid,
  output             in_ready,
  input  [W-1:0]     in_a,
  input  [W-1:0]     in_b,
  output reg         out_valid,
  input              out_ready,
  output [W-1:0]     out
);
  reg [W-1:0] a, b;
  reg         busy;

  wire         swap = a < b;
  wire         done = b == {W{1'b0}};
  wire [W-1:0] diff = a - b;

  assign in_ready = !busy && !out_valid;
  assign out      = a;

  always @(posedge clk or negedge rst_n) begin
    if (!rst_n) begin
      a         <= {W{1'b0}};
      b         <= {W{1'b0}};
      busy      <= 1'b0;
      out_valid <= 1'b0;
    end else begin
      if (in_valid && in_ready) begin
        a    <= in_a;
        b    <= in_b;
        busy <= 1'b1;
      end else if (busy) begin
        if (done) begin
          busy      <= 1'b0;
          out_valid <= 1'b1;
        end else if (swap) begin
          a <= b;
          b <= a;
        end else begin
          a <= diff;
        end
      end else if (out_valid && out_ready) begin
        out_valid <= 1'b0;
      end
    end
  end
endmodule
