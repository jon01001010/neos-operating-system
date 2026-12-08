// tests/pipeline/parts_want.js CARRY.wasm: the answers parts_carry.wat's functions give,
// run by node's own WebAssembly, as a WANT file for piperun (parts.sh)
const fs=require('fs');
const m=new WebAssembly.Instance(new WebAssembly.Module(fs.readFileSync(process.argv[2]))).exports;
const L=[];
const fb=(f)=>{const b=Buffer.alloc(4);b.writeFloatLE(f);return b.readInt32LE(0);};
for (const x of [-5,0,3,10,11,99]) L.push(`i under_block ${x} = ${m.under_block(x)}`);
for (const x of [0,1,5,40]) L.push(`i under_loop ${x} = ${m.under_loop(x)}`);
for (const [x,y] of [[-3,10],[4,10],[0,0],[-100,-1]]) L.push(`i if_res ${x} ${y} = ${m.if_res(x,y)}`);
for (const x of [-2.5,0,1.25,3]) L.push(`f float_carry ${x} = ${fb(m.float_carry(x))}`);
for (const x of [0n,1n,-1n,0x123456789an]) L.push(`l i64_carry ll ${x} = ${BigInt.asIntN(64,m.i64_carry(x))}`);
for (const k of [0,1,2,3,7,-1]) L.push(`i table_vals ${k} = ${m.table_vals(k)}`);
console.log(L.join('\n'));
