module counter(input logic clk, input logic rst, output logic [3:0] count);
  always_ff @(posedge clk) count <= rst ? 4'd0 : count + 4'd1;
endmodule

module waves_top(input logic clk, input logic rst, output logic [3:0] out, output logic odd);
  logic [3:0] count;
  counter u_count(.clk(clk), .rst(rst), .count(count));
  if (1) begin : gen_out
    logic [3:0] held;
    always_ff @(posedge clk) held <= count;
    assign out = held;
  end
  assign odd = ^count;
endmodule
