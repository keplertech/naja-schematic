// One instance of each cell of cells.lib, every input on a, b or c.
module top(a, b, c, y0, y1, y2, y3, y4, y5, y6);
  input a, b, c;
  output y0, y1, y2, y3, y4, y5, y6;
  G0 u0(.A(a), .B(b), .Y(y0));
  G1 u1(.A(a), .B(b), .Y(y1));
  G2 u2(.A(a), .B(b), .Y(y2));
  G3 u3(.A(a), .B(b), .Y(y3));
  G4 u4(.A(a), .B(b), .C(c), .Y(y4));
  G5 u5(.A(a), .B(b), .C(c), .Y(y5));
  G6 u6(.A(a), .Y(y6));
endmodule
