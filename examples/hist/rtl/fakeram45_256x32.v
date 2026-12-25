// Interface of the memory macro. The body is only for simulation.
(* blackbox *)
module fakeram45_256x32 (
  output reg [31:0] rd_out,
  input      [7:0]  addr_in,
  input             we_in,
  input      [31:0] wd_in,
  input      [31:0] w_mask_in,
  input             clk,
  input             ce_in
);
`ifdef SIMULATION
  reg [31:0] mem [0:255];
  always @(posedge clk) if (ce_in) begin
    if (we_in) mem[addr_in] <= (wd_in & w_mask_in) | (mem[addr_in] & ~w_mask_in);
    else rd_out <= mem[addr_in];
  end
`endif
endmodule
