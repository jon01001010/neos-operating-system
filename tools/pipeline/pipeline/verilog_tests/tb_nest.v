`timescale 1ns/1ps
module tb;
  reg clk=0,rst=1,start=0; reg [31:0] a,p,q; wire done; wire [31:0] result;
  integer pass=0,fail=0;
  nb_nest dut(.clk(clk),.rst(rst),.start(start),.done(done),.result(result),.arg0_in(a),.arg1_in(p),.arg2_in(q));
  always #5 clk=~clk;
  task run; input [31:0] av,pv,qv,exp; begin
    @(negedge clk); a=av;p=pv;q=qv; rst=0; start=1;
    @(negedge clk); start=0; wait(done); @(negedge clk);
    if(result===exp) begin pass=pass+1; $display("PASS nest(%0d,%0d,%0d)=%0d",av,pv,qv,result); end
    else begin fail=fail+1; $display("FAIL nest(%0d,%0d,%0d)=%0d exp %0d",av,pv,qv,result,exp); end
  end endtask
  initial begin
    @(negedge clk); rst=1; @(negedge clk); @(negedge clk);
    run(5,1,1, 16);   // a + 1 + 10 = 5+1+10
    run(5,1,0, 17);   // a + 2 + 10
    run(5,0,0, 18);   // a + 3 + 10 (p false)
    run(5,0,1, 18);   // p false -> +3 regardless of q
    $display("nest-results: %0d pass, %0d fail",pass,fail); $finish;
  end
endmodule
