// Testbench for nb_max (computed by nb2verilog.js from test_if.nb)
`timescale 1ns/1ps

module tb_max;
  reg         clk = 0;
  reg         rst = 1;
  reg         start = 0;
  wire        done;
  wire [31:0] result;
  reg  [31:0] a, b;

  nb_max u (
    .clk(clk), .rst(rst), .start(start),
    .done(done), .result(result),
    .arg0_in(a), .arg1_in(b)
  );

  always #5 clk = ~clk;

  integer pass = 0, fail = 0;

  task run_one(input [31:0] aa, input [31:0] bb, input [31:0] expected);
    begin
      @(posedge clk); a <= aa; b <= bb; start <= 1;
      @(posedge clk); start <= 0;
      // Wait up to 50 cycles for done
      begin : wait_loop
        integer t;
        for (t = 0; t < 50; t = t + 1) begin
          @(posedge clk);
          if (done) disable wait_loop;
        end
      end
      if (result === expected) begin
        $display("PASS  max(%0d, %0d) = %0d", $signed(aa), $signed(bb), $signed(result));
        pass = pass + 1;
      end else begin
        $display("FAIL  max(%0d, %0d) = %0d  (expected %0d)",
                 $signed(aa), $signed(bb), $signed(result), $signed(expected));
        fail = fail + 1;
      end
    end
  endtask

  initial begin
    #20 rst = 0;
    #10;
    run_one(32'd3,  32'd5,  32'd5);
    run_one(32'd5,  32'd3,  32'd5);
    run_one(32'd7,  32'd7,  32'd7);
    run_one(-32'd2, 32'd1,  32'd1);
    run_one(-32'd5, -32'd9, -32'd5);
    run_one(32'd0,  32'd0,  32'd0);
    $display("Result: %0d passed, %0d failed", pass, fail);
    $finish;
  end
endmodule
