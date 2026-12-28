// One instance of each cell of cells.lib, every input on a, b or c.
module top(a, b, c, y0, y1, y2, z2, y3, z3, y4, z4);
  input a, b, c;
  output y0, y1, y2, z2, y3, z3, y4, z4;
  M0 u0(.P(a), .Q(b), .R(c), .Y(y0));
  M1 u1(.P(a), .Q(b), .R(c), .Y(y1));
  HA u2(.P(a), .Q(b), .Y(y2), .Z(z2));
  FA u3(.P(a), .Q(b), .R(c), .Y(y3), .Z(z3));
  X2 u4(.P(a), .Q(b), .Y(y4), .Z(z4));
endmodule
