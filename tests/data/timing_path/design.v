// The design of tests/data/timing_path_protocol_cases.json: a path from a
// register through a module, a gate beside it and a bus to another
// register. Its cells are in cells.lib.
module stage(input i, output o);
  INV \g/1 (.A(i), .Y(o));
endmodule

module top(input clk, input a, output [1:0] q, output y);
  wire w0, w1, w2;
  wire [1:0] b;
  DFF r0(.CK(clk), .D(a), .Q(w0));
  stage u_s(.i(w0), .o(w1));
  NAND2 u_n(.A(w1), .B(a), .Y(b[1]));
  INV u_v(.A(b[1]), .Y(w2));
  DFF r1(.CK(clk), .D(w2), .Q(q[0]));
  INV u_o(.A(w0), .Y(y));
  assign q[1] = a;
endmodule
