// Histogram of 8-bit samples with two memories that take turns.
//
// One memory counts the samples of the current frame, one sample every two clock cycles: read the
// bin, write it back plus one. Meanwhile the other memory sends out the counts of the frame before
// and is cleared on the way. in_last ends a frame; the memories change roles when both are done.
module hist (
  input             clk,
  input             rst_n,
  input             in_valid,
  output            in_ready,
  input      [7:0]  in_data,
  input             in_last,
  output reg        out_valid,
  output reg [7:0]  out_bin,
  output reg [31:0] out_count,
  output reg        out_last
);
  localparam CLEAR = 2'd0, READ = 2'd1, WRITE = 2'd2, WAIT = 2'd3;

  reg  [1:0] state;      // of the counting side
  reg        side;       // memory that counts
  reg  [7:0] bin;        // bin of the sample in flight, or the bin to clear after reset
  reg        last;       // the sample in flight ends the frame
  reg        dump_busy;
  reg        dump_write; // second cycle of a bin: send the count and clear it
  reg  [7:0] dump_bin;

  wire [31:0] q0, q1;
  wire [31:0] count_q = side ? q1 : q0;
  wire [31:0] dump_q  = side ? q0 : q1;

  assign in_ready = state == READ;
  wire take = in_ready && in_valid;
  wire swap = state == WAIT && !dump_busy;

  // Counting side.
  wire        count_ce   = take || state == WRITE;
  wire        count_we   = state == WRITE;
  wire [7:0]  count_addr = state == WRITE ? bin : in_data;
  wire [31:0] count_d    = count_q + 32'd1;

  // Sending side.
  wire        dump_ce = dump_busy;
  wire        dump_we = dump_write;

  wire        clear = state == CLEAR;
  wire        ce0 = clear || (side ? dump_ce : count_ce);
  wire        ce1 = clear || (side ? count_ce : dump_ce);
  wire        we0 = clear || (side ? dump_we : count_we);
  wire        we1 = clear || (side ? count_we : dump_we);
  wire [7:0]  a0  = clear ? bin : side ? dump_bin : count_addr;
  wire [7:0]  a1  = clear ? bin : side ? count_addr : dump_bin;
  wire [31:0] d0  = clear || side ? 32'd0 : count_d;
  wire [31:0] d1  = clear || !side ? 32'd0 : count_d;

  fakeram45_256x32 mem0 (.clk(clk), .ce_in(ce0), .we_in(we0), .addr_in(a0), .wd_in(d0), .w_mask_in(32'hffffffff), .rd_out(q0));
  fakeram45_256x32 mem1 (.clk(clk), .ce_in(ce1), .we_in(we1), .addr_in(a1), .wd_in(d1), .w_mask_in(32'hffffffff), .rd_out(q1));

  always @(posedge clk or negedge rst_n) begin
    if (!rst_n) begin
      state <= CLEAR; side <= 1'b0; bin <= 8'd0; last <= 1'b0;
      dump_busy <= 1'b0; dump_write <= 1'b0; dump_bin <= 8'd0;
      out_valid <= 1'b0; out_bin <= 8'd0; out_count <= 32'd0; out_last <= 1'b0;
    end else begin
      case (state)
        CLEAR: begin
          bin <= bin + 8'd1;
          if (bin == 8'd255) state <= READ;
        end
        READ: if (in_valid) begin
          bin <= in_data;
          last <= in_last;
          state <= WRITE;
        end
        WRITE: state <= last ? WAIT : READ;
        WAIT: if (!dump_busy) begin
          side <= !side;
          state <= READ;
        end
      endcase

      out_valid <= 1'b0;
      if (swap) begin
        dump_busy <= 1'b1;
        dump_write <= 1'b0;
        dump_bin <= 8'd0;
      end else if (dump_busy) begin
        dump_write <= !dump_write;
        if (dump_write) begin
          out_valid <= 1'b1;
          out_bin <= dump_bin;
          out_count <= dump_q;
          out_last <= dump_bin == 8'd255;
          dump_bin <= dump_bin + 8'd1;
          if (dump_bin == 8'd255) dump_busy <= 1'b0;
        end
      end
    end
  end
endmodule
