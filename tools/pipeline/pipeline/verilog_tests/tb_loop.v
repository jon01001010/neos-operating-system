// Testbench for test_loop.nb — sum_to(n) = 1+2+...+n
`timescale 1ns/1ps

module tb_loop;
  reg         clk = 0;
  reg         rst = 1;
  reg         start = 0;
  wire        done;
  wire [31:0] result;
  reg  [31:0] n;

  nb_sum_to u (
    .clk(clk), .rst(rst), .start(start),
    .done(done), .result(result),
    .arg0_in(n)
  );

  always #5 clk = ~clk;

  integer pass = 0, fail = 0;

  task run_one(input [31:0] nn, input [31:0] expected);
    begin
      @(posedge clk); n <= nn; start <= 1;
      @(posedge clk); start <= 0;
      begin : wait_loop
        integer t;
        for (t = 0; t < 5000; t = t + 1) begin
          @(posedge clk);
          if (done) disable wait_loop;
        end
      end
      if (result === expected) begin
        $display("PASS  sum_to(%0d) = %0d", $signed(nn), $signed(result));
        pass = pass + 1;
      end else begin
        $display("FAIL  sum_to(%0d) = %0d  (expected %0d)",
                 $signed(nn), $signed(result), $signed(expected));
        fail = fail + 1;
      end
    end
  endtask

  initial begin
    #20 rst = 0;
    #10;
    run_one(32'd0,  32'd0);
    run_one(32'd1,  32'd1);
    run_one(32'd5,  32'd15);   // 1+2+3+4+5
    run_one(32'd10, 32'd55);
    run_one(32'd100, 32'd5050);
    $display("Result: %0d passed, %0d failed", pass, fail);
    $finish;
  end
endmodule
