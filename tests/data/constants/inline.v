module sink(input A);
endmodule

module bus_sink(input [3:0] A);
endmodule

module block(input A);
  sink inside_sink(.A(A));
endmodule

module inline_top(input dynamic_bit);
  wire mask;
  assign mask = 1'b0;
  sink named_sink(.A(mask));
  sink zero_sink(.A(1'b0));
  sink one_sink_a(.A(1'b1));
  sink one_sink_b(.A(1'b1));
  bus_sink mixed_bus(.A({1'bx, 1'bz, 1'b0, dynamic_bit}));
  bus_sink tied_bus(.A(4'b10xz));
  block nested(.A(1'b1));
endmodule
