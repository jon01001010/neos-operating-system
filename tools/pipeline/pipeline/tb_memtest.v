`timescale 1ns/1ps
module tb_memtest;
  reg clk = 0;
  reg rst = 1;
  reg start = 0;
  reg [31:0] arg0_in = 0;
  wire done;
  wire [31:0] result;
  nb_memtest_sum_n dut (.clk(clk), .rst(rst), .start(start), .done(done), .result(result), .arg0_in(arg0_in));
  always #5 clk = ~clk;

  integer passes = 0;
  integer fails = 0;

  task run_case(input [31:0] n, input [31:0] want);
    begin
      @(posedge clk);
      arg0_in <= n;
      start <= 1;
      @(posedge clk);
      start <= 0;
      wait (done == 1);
      @(posedge clk);
      if (result === want) begin
        $display("memtest_sum_n(%0d) = %0d   PASS", n, result);
        passes = passes + 1;
      end else begin
        $display("FAIL: memtest_sum_n(%0d) = %0d, expected %0d", n, result, want);
        fails = fails + 1;
      end
      @(posedge clk);
      @(posedge clk);
    end
  endtask

  initial begin #500000; $display("FAIL: timeout"); $finish; end
  initial begin
    #20 rst = 0;
    run_case(32'd1, 32'd1);
    run_case(32'd5, 32'd15);
    run_case(32'd10, 32'd55);
    $display("memtest-results: %0d pass, %0d fail", passes, fails);
    $finish;
  end
endmodule
