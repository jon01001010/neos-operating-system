// Testbench for test_chain.nb
//   inc(x)   = x + 1
//   dbl(x)   = x * 2
//   chain(x) = inc(dbl(inc(x))) = ((x+1)*2)+1 = 2x + 3
`timescale 1ns/1ps

module tb_chain;
  reg         clk = 0;
  reg         rst = 1;
  reg         start = 0;
  wire        done;
  wire [31:0] result;
  reg  [31:0] x;

  nb_chain u (
    .clk(clk), .rst(rst), .start(start),
    .done(done), .result(result),
    .arg0_in(x)
  );

  always #5 clk = ~clk;

  integer pass = 0, fail = 0;

  task run_one(input [31:0] xx, input [31:0] expected);
    begin
      @(posedge clk); x <= xx; start <= 1;
      @(posedge clk); start <= 0;
      begin : wait_loop
        integer t;
        for (t = 0; t < 200; t = t + 1) begin
          @(posedge clk);
          if (done) disable wait_loop;
        end
      end
      if (result === expected) begin
        $display("PASS  chain(%0d) = %0d", $signed(xx), $signed(result));
        pass = pass + 1;
      end else begin
        $display("FAIL  chain(%0d) = %0d  (expected %0d)",
                 $signed(xx), $signed(result), $signed(expected));
        fail = fail + 1;
      end
    end
  endtask

  initial begin
    #20 rst = 0;
    #10;
    run_one(32'd0,  32'd3);   // 2*0+3
    run_one(32'd1,  32'd5);   // 2*1+3
    run_one(32'd5,  32'd13);  // 2*5+3
    run_one(32'd10, 32'd23);  // 2*10+3
    run_one(-32'd2, -32'd1);  // 2*-2+3
    $display("Result: %0d passed, %0d failed", pass, fail);
    $finish;
  end
endmodule
