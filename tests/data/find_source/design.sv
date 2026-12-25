module alu(input logic [7:0] a, b, input logic sel,
           output logic [7:0] y);
  logic [7:0] sum;
  assign sum = a + b;
  always_comb begin
    if (sel) y = sum;
    else
      y = a & ~b;
  end
endmodule
module top(input logic clk, rst, input logic [7:0] x, z, output logic [7:0] q, output logic any);
  logic [7:0] r;
  logic [7:0] p;
  alu u_alu(.a(x), .b(z), .sel(rst), .y(r));
  alu u_alu2(.a(z), .b(x), .sel(rst), .y(p));
  always_ff @(posedge clk) begin
    if (rst) q <= '0;
    else q <= r ^ p;
    any <= |r;
  end
endmodule
