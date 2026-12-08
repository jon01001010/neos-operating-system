// divmod(a,b) = (a/b)*100 + (a%b)
`timescale 1ns/1ps

module tb_divmod;
  reg clk = 0; reg rst = 1; reg start = 0;
  wire done; wire [31:0] result;
  reg [31:0] a, b;

  nb_divmod u (
    .clk(clk), .rst(rst), .start(start), .done(done), .result(result),
    .arg0_in(a), .arg1_in(b)
  );

  always #5 clk = ~clk;
  integer pass = 0, fail = 0;

  task run_one(input [31:0] aa, input [31:0] bb, input [31:0] expected);
    begin
      @(posedge clk); a <= aa; b <= bb; start <= 1;
      @(posedge clk); start <= 0;
      begin : wait_loop
        integer t;
        for (t = 0; t < 200; t = t + 1) begin
          @(posedge clk);
          if (done) disable wait_loop;
        end
      end
      if (result === expected) begin
        $display("PASS  divmod(%0d,%0d) = %0d", $signed(aa), $signed(bb), $signed(result));
        pass = pass + 1;
      end else begin
        $display("FAIL  divmod(%0d,%0d) = %0d  (expected %0d)",
                 $signed(aa), $signed(bb), $signed(result), $signed(expected));
        fail = fail + 1;
      end
    end
  endtask

  initial begin
    #20 rst = 0;
    #10;
    run_one(32'd17, 32'd5, 32'd302);   // 17/5=3, 17%5=2 -> 3*100+2=302
    run_one(32'd100, 32'd10, 32'd1000); // 10*100+0
    run_one(32'd7, 32'd3, 32'd201);    // 2*100+1
    run_one(32'd1, 32'd1, 32'd100);    // 1*100+0
    $display("Result: %0d passed, %0d failed", pass, fail);
    $finish;
  end
endmodule
