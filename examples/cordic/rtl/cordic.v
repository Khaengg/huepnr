// Pipelined CORDIC in rotation mode: sine and cosine of an angle, one result per clock.
//
// angle   signed, 2^15 = pi (so -32768..32767 covers -pi..pi)
// cosine  signed, 1.0 = 2^14
// sine    signed, 1.0 = 2^14
//
// Latency is 18 clocks: one for the quadrant, sixteen rotations and one for rounding. Results are
// within three units in the last place (see cordic_tb.v).
module cordic (
  input                    clk,
  input                    rst_n,
  input                    in_valid,
  input  signed [15:0]     angle,
  output reg               out_valid,
  output reg signed [15:0] cosine,
  output reg signed [15:0] sine
);
  localparam N = 16;   // rotations
  localparam W = 19;   // data path: 16 bits, one for growth, two guard bits
  localparam A = 20;   // angle path: 16 bits and four guard bits

  // Product of cos(atan(2^-i)), scaled so that the result is 1.0 = 2^14 with two guard bits.
  localparam signed [W-1:0] GAIN = 19'sd39797;

  // atan(2^-i) with 2^19 = pi.
  function signed [A-1:0] atan;
    input integer i;
    case (i)
      0:  atan = 20'sd131072;
      1:  atan = 20'sd77376;
      2:  atan = 20'sd40884;
      3:  atan = 20'sd20753;
      4:  atan = 20'sd10417;
      5:  atan = 20'sd5213;
      6:  atan = 20'sd2607;
      7:  atan = 20'sd1304;
      8:  atan = 20'sd652;
      9:  atan = 20'sd326;
      10: atan = 20'sd163;
      11: atan = 20'sd81;
      12: atan = 20'sd41;
      13: atan = 20'sd20;
      14: atan = 20'sd10;
      default: atan = 20'sd5;
    endcase
  endfunction

  reg signed [W-1:0] x [0:N];
  reg signed [W-1:0] y [0:N];
  reg signed [A-1:0] z [0:N];
  reg [N:0]          valid;

  // Angles beyond a quarter turn start from the opposite axis: rotate by +-pi/2 first.
  wire signed [A-1:0] full = {angle, 4'b0000};
  wire                far  = angle[15] ^ angle[14];

  always @(posedge clk or negedge rst_n) begin
    if (!rst_n) begin
      x[0] <= 0; y[0] <= 0; z[0] <= 0; valid[0] <= 1'b0;
    end else begin
      valid[0] <= in_valid;
      x[0]     <= far ? {W{1'b0}} : GAIN;
      y[0]     <= far ? (angle[15] ? -GAIN : GAIN) : {W{1'b0}};
      z[0]     <= far ? (angle[15] ? full + 20'sd262144 : full - 20'sd262144) : full;
    end
  end

  genvar i;
  generate
    for (i = 0; i < N; i = i + 1) begin : stage
      wire                neg = z[i][A-1];
      wire signed [W-1:0] xs  = x[i] >>> i;
      wire signed [W-1:0] ys  = y[i] >>> i;
      always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
          x[i+1] <= 0; y[i+1] <= 0; z[i+1] <= 0; valid[i+1] <= 1'b0;
        end else begin
          valid[i+1] <= valid[i];
          x[i+1]     <= neg ? x[i] + ys : x[i] - ys;
          y[i+1]     <= neg ? y[i] - xs : y[i] + xs;
          z[i+1]     <= neg ? z[i] + atan(i) : z[i] - atan(i);
        end
      end
    end
  endgenerate

  // Round off the guard bits.
  wire signed [W-1:0] xr = x[N] + 19'sd2;
  wire signed [W-1:0] yr = y[N] + 19'sd2;
  always @(posedge clk or negedge rst_n) begin
    if (!rst_n) begin
      out_valid <= 1'b0; cosine <= 16'sd0; sine <= 16'sd0;
    end else begin
      out_valid <= valid[N];
      cosine    <= xr[W-2:2];
      sine      <= yr[W-2:2];
    end
  end
endmodule
