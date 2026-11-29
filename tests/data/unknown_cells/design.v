// The cells UBUF, UDFF, UAND and UMYST are defined nowhere: loaded with
// unknown designs allowed, each becomes an unknown cell whose pins have no
// direction. UBB is declared with ports and no contents: a user black box.
module UBB(input a, output y);
endmodule

module sub(input i, output o);
  UBUF u_in (.A(i), .X(o));
endmodule

module top(input a, input b, input clk, output y, output z, output w, output v, output q);
  wire n1, n2, n3;
  UBUF u0 (.A(a), .X(n1));
  UBUF u1 (.A(n1), .X(n2));
  UDFF f0 (.D(n2), .CK(clk), .Q(n3));
  UAND g0 (.A(n3), .B(b), .Y(y));
  UAND g1 (.A(b), .B(n2), .Y(v));
  UBB  bb (.a(n3), .y(z));
  sub  s0 (.i(b), .o(w));
  UMYST m0 (.P(a));
  UMYST m1 (.P(q));
endmodule
