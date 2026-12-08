// The design of tests/data/constant_protocol_cases.json: nets driven by
// structural constants (an assign of 1'b0, 1'b1, 1'bx, 1'bz), reached
// through named aliases, bus bits and a module port, next to an undriven
// net and an ordinary driven one.
module INV(input A, output Y);
endmodule

module RCV(input A, output Y);
endmodule

module DRV(input A, output Y);
endmodule

module tie_hi(output o);
  assign o = 1'b1;
endmodule

module top(input a, output y0, output y1, output y2, output y3, output y4,
           output [1:0] yb);
  wire mask;
  wire hi;
  wire ux;
  wire uz;
  wire floating;
  wire sub_o;
  wire [1:0] m;
  wire d;
  assign mask = 1'b0;
  assign hi = 1'b1;
  assign ux = 1'bx;
  assign uz = 1'bz;
  assign m = 2'b10;
  INV inv0(.A(mask), .Y(y0));
  RCV r1(.A(hi), .Y(y1));
  RCV r2(.A(hi), .Y(y2));
  RCV rx(.A(ux), .Y());
  RCV rz(.A(uz), .Y());
  RCV ru(.A(floating), .Y());
  tie_hi ts(.o(sub_o));
  RCV rs(.A(sub_o), .Y(y3));
  RCV rb0(.A(m[0]), .Y(yb[0]));
  RCV rb1(.A(m[1]), .Y(yb[1]));
  DRV drv(.A(a), .Y(d));
  RCV rd(.A(d), .Y(y4));
endmodule
