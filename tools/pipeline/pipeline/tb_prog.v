// tb_prog.v — Verilog testbench for the Python-derived prog.v.
//
// Exercises four functions that don't need recursion or memory ops:
//   sq(5)             == 25
//   sum_range(1,10)   == 55
//   gcd(48, 18)       == 6
//   classify(0)       == 0
//   classify(7)       == 1
//   classify(-3)      == -1
//
// Each runs through nb2verilog-generated handshake protocol. Prints
// PASS or FAIL per case. Six PASSes means the Verilog computes the
// same values that nbrun and Python compute.

`timescale 1ns/1ps

module tb_prog;
  reg clk = 0;
  reg rst = 1;

  // Wires for each DUT
  reg start_sq = 0, start_sum = 0, start_gcd = 0, start_classify = 0;
  reg [31:0] sq_a0, sum_a0, sum_a1, gcd_a0, gcd_a1, classify_a0;
  wire done_sq, done_sum, done_gcd, done_classify;
  wire [31:0] res_sq, res_sum, res_gcd, res_classify;

  nb_sq        u_sq        (.clk(clk), .rst(rst), .start(start_sq),
                            .done(done_sq), .result(res_sq), .arg0_in(sq_a0));
  nb_sum_range u_sum_range (.clk(clk), .rst(rst), .start(start_sum),
                            .done(done_sum), .result(res_sum),
                            .arg0_in(sum_a0), .arg1_in(sum_a1));
  nb_gcd       u_gcd       (.clk(clk), .rst(rst), .start(start_gcd),
                            .done(done_gcd), .result(res_gcd),
                            .arg0_in(gcd_a0), .arg1_in(gcd_a1));
  nb_classify  u_classify  (.clk(clk), .rst(rst), .start(start_classify),
                            .done(done_classify), .result(res_classify),
                            .arg0_in(classify_a0));

  // Clock
  always #5 clk = ~clk;

  integer passes = 0;
  integer fails = 0;

  // Helpers
  task drive_sq(input [31:0] x, input [31:0] want);
    begin
      @(posedge clk);
      sq_a0 <= x;
      start_sq <= 1;
      @(posedge clk);
      start_sq <= 0;
      wait (done_sq == 1);
      @(posedge clk);
      if (res_sq === want) begin
        $display("sq(%0d) = %0d   PASS", x, res_sq);
        passes = passes + 1;
      end else begin
        $display("FAIL: sq(%0d) = %0d, expected %0d", x, res_sq, want);
        fails = fails + 1;
      end
      @(posedge clk);
    end
  endtask

  task drive_sum(input [31:0] a, input [31:0] b, input [31:0] want);
    begin
      @(posedge clk);
      sum_a0 <= a;
      sum_a1 <= b;
      start_sum <= 1;
      @(posedge clk);
      start_sum <= 0;
      wait (done_sum == 1);
      @(posedge clk);
      if (res_sum === want) begin
        $display("sum_range(%0d,%0d) = %0d   PASS", a, b, res_sum);
        passes = passes + 1;
      end else begin
        $display("FAIL: sum_range(%0d,%0d) = %0d, expected %0d", a, b, res_sum, want);
        fails = fails + 1;
      end
      @(posedge clk);
    end
  endtask

  task drive_gcd(input [31:0] a, input [31:0] b, input [31:0] want);
    begin
      @(posedge clk);
      gcd_a0 <= a;
      gcd_a1 <= b;
      start_gcd <= 1;
      @(posedge clk);
      start_gcd <= 0;
      wait (done_gcd == 1);
      @(posedge clk);
      if (res_gcd === want) begin
        $display("gcd(%0d,%0d) = %0d   PASS", a, b, res_gcd);
        passes = passes + 1;
      end else begin
        $display("FAIL: gcd(%0d,%0d) = %0d, expected %0d", a, b, res_gcd, want);
        fails = fails + 1;
      end
      @(posedge clk);
    end
  endtask

  task drive_classify(input [31:0] x, input signed [31:0] want);
    begin
      @(posedge clk);
      classify_a0 <= x;
      start_classify <= 1;
      @(posedge clk);
      start_classify <= 0;
      wait (done_classify == 1);
      @(posedge clk);
      if (res_classify === want[31:0]) begin
        $display("classify(%0d) = %0d   PASS", $signed(x), $signed(res_classify));
        passes = passes + 1;
      end else begin
        $display("FAIL: classify(%0d) = %0d, expected %0d",
                 $signed(x), $signed(res_classify), want);
        fails = fails + 1;
      end
      @(posedge clk);
    end
  endtask

  // Watchdog
  initial begin
    #500000;
    $display("FAIL: timeout");
    $finish;
  end

  initial begin
    #20 rst = 0;
    drive_sq(32'd5, 32'd25);
    drive_sum(32'd1, 32'd10, 32'd55);
    drive_gcd(32'd48, 32'd18, 32'd6);
    drive_classify(32'd0, 32'd0);
    drive_classify(32'd7, 32'd1);
    drive_classify(-3, -1);
    $display("verilog-results: %0d pass, %0d fail", passes, fails);
    $finish;
  end
endmodule
