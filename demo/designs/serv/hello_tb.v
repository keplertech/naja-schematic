// SERV running its own hello_uart program from a small memory, for the live
// demo's waveforms: hello.vcd.gz, next to this file, is what it dumps.
//
// The program sends "Hi, I'm Servant!" one bit at a time on bit 0 of a
// memory-mapped output (uart_tx here); the trace holds the first two
// characters. To make it again, with SERV's sources (demo/designs.toml pins
// the commit) and its sw/hello_uart.hex in the current directory:
//
//   iverilog -g2012 -s hello_tb -o hello.vvp hello_tb.v serv_*.v
//   vvp hello.vvp && gzip -9n hello.vcd
`timescale 1ns / 1ns
module hello_tb;
  reg         clk = 0, rst = 1;
  wire [31:0] ibus_adr, dbus_adr, dbus_dat;
  wire        ibus_cyc, dbus_cyc, dbus_we;
  wire [3:0]  dbus_sel;
  reg  [31:0] ibus_rdt = 0, dbus_rdt = 0;
  reg         ibus_ack = 0, dbus_ack = 0;
  reg         uart_tx = 1;
  reg  [31:0] memory [0:31];
  integer     i;

  serv_rf_top serv_rf_top (
    .clk(clk), .i_rst(rst), .i_timer_irq(1'b0),
    .o_ibus_adr(ibus_adr), .o_ibus_cyc(ibus_cyc), .i_ibus_rdt(ibus_rdt), .i_ibus_ack(ibus_ack),
    .o_dbus_adr(dbus_adr), .o_dbus_dat(dbus_dat), .o_dbus_sel(dbus_sel), .o_dbus_we(dbus_we),
    .o_dbus_cyc(dbus_cyc), .i_dbus_rdt(dbus_rdt), .i_dbus_ack(dbus_ack),
    .o_ext_rs1(), .o_ext_rs2(), .o_ext_funct3(), .i_ext_rd(32'd0), .i_ext_ready(1'b0),
    .o_mdu_valid());

  always #5 clk = ~clk;

  always @(posedge clk) begin
    ibus_ack <= ibus_cyc & ~ibus_ack;
    ibus_rdt <= memory[ibus_adr[6:2]];
    dbus_ack <= dbus_cyc & ~dbus_ack;
    dbus_rdt <= memory[dbus_adr[6:2]];
    if (dbus_cyc & dbus_we & ~dbus_ack & dbus_adr[31:28] == 4'h4) begin
      uart_tx <= dbus_dat[0];
      $display("%0t uart_tx = %b", $time, dbus_dat[0]);
    end
  end

  initial begin
    for (i = 0; i < 32; i = i + 1) memory[i] = 32'd0;
    $readmemh("hello_uart.hex", memory, 0, 23);
    $dumpfile("hello.vcd");
    $dumpvars(1, hello_tb);
    $dumpvars(0, serv_rf_top);
    #42 rst = 0;
    #68000 $finish;
  end
endmodule
