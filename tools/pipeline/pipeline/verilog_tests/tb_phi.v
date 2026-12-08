`timescale 1ns/1ps
module tb;
  reg clk=0, rst=1, start=0; reg [31:0] a,c;
  wire done; wire [31:0] result; integer pass=0, fail=0;
  nb_phi dut(.clk(clk),.rst(rst),.start(start),.done(done),.result(result),
              .arg0_in(a),.arg1_in(c));
  always #5 clk=~clk;
  task run; input [31:0] av,cv,exp; begin
    @(negedge clk); a=av;c=cv; rst=0; start=1;
    @(negedge clk); start=0; wait(done); @(negedge clk);
    if(result===exp) begin pass=pass+1; $display("PASS phi(%0d,%0d)=%0d",av,cv,result); end
    else begin fail=fail+1; $display("FAIL phi(%0d,%0d)=%0d exp %0d",av,cv,result,exp); end
  end endtask
  initial begin
    @(negedge clk); rst=1; @(negedge clk); @(negedge clk);
    run(5,1,16);
    run(5,0,26);
    $display("phi-results: %0d pass, %0d fail", pass, fail);
    $finish;
  end
endmodule
