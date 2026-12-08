const fs=require('fs');const src=fs.readFileSync(process.argv[2],'utf8');
let pos=0,out='';const len=src.length;
const constants={},globalVars={},globalTypes={},structDefs={};
const floatConsts={}; // tracks which constants are float-valued
const globalInits=[]; // {addr, type, value} for initialized globals
let gcount=0,localVarTypes={},paramVarTypes={};
const funcRetTypes={};
const funcParamTypes={}; // funcName → ['i32','f64',...] for per-arg coercion at call sites
// Host function return types (from NEos HOST_API — 94 returning functions)
const HOST_RETURNS={'host_action_pressed':'i32','host_audio_sample_load':'i32','host_call':'f64','host_cam_copy':'i32','host_cam_height':'i32','host_cam_open':'i32','host_cam_ready':'i32','host_cam_width':'i32','host_capture_canvas':'i32','host_crypto_random':'i32','host_drag_dx':'i32','host_drag_dy':'i32','host_dragging':'i32','host_eval_current_node':'i32','host_eval_done':'i32','host_eval_is_breakpoint':'i32','host_eval_is_running':'i32','host_eval_remaining':'i32','host_eval_step':'i32','host_eval_step_count':'i32','host_eval_trace_count':'i32','host_eval_trace_node':'i32','host_eval_trace_step':'i32','host_eval_trace_type':'i32','host_eval_var_count':'i32','host_eval_var_int':'i32','host_eval_var_name_len':'i32','host_eval_var_name_ptr':'i32','host_eval_var_str_len':'i32','host_eval_var_str_ptr':'i32','host_eval_var_type':'i32','host_gamepad_axis':'f32','host_gamepad_button':'i32','host_gamepad_connected':'i32','host_gamepad_count':'i32','host_gamepad_name_len':'i32','host_gamepad_name_ptr':'i32','host_key_down':'i32','host_key_pressed':'i32','host_load':'i32','host_midi_device_count':'i32','host_midi_device_name_len':'i32','host_midi_device_name_ptr':'i32','host_mouse_btn':'i32','host_mouse_down':'i32','host_mouse_dx':'i32','host_mouse_dy':'i32','host_mouse_pressed':'i32','host_mouse_released':'i32','host_mouse_x':'i32','host_mouse_y':'i32','host_node_active':'i32','host_node_add':'i32','host_node_at':'i32','host_node_conn':'i32','host_node_conn_count':'i32','host_node_connect':'i32','host_node_count_all':'i32','host_node_find_entry':'i32','host_node_get_selected':'i32','host_node_group':'i32','host_node_id':'i32','host_node_label_len':'i32','host_node_label_ptr':'i32','host_node_selected':'i32','host_node_type':'i32','host_node_x':'f32','host_node_y':'f32','host_now':'f64','host_screen_h':'i32','host_screen_to_world_x':'f32','host_screen_to_world_y':'f32','host_screen_w':'i32','host_swipe':'i32','host_tap':'i32','host_tap_x':'i32','host_tap_y':'i32','host_text_op_count':'i32','host_text_op_label_len':'i32','host_text_op_label_ptr':'i32','host_text_op_row':'i32','host_text_op_type':'i32','host_time':'f64','host_type_color_b':'i32','host_type_color_g':'i32','host_type_color_r':'i32','host_type_icon':'i32','host_type_is_container':'i32','host_type_is_entry':'i32','host_type_is_inert':'i32','host_type_is_wall':'i32','host_view_get_zoom':'f32','host_world_to_screen_x':'i32','host_world_to_screen_y':'i32'};
for(let h in HOST_RETURNS)funcRetTypes[h]=HOST_RETURNS[h];
// Memory layout for static arrays
const staticArrays={}; // name -> {base, elemSize, count}
let nextStaticBase=parseInt(process.argv[3]||'0x100000'); // brick memory base from build-brick.sh
// String literal data segment
const stringLiterals={}; // content -> {addr, len}
let nextStringBase=0x1F00000; // high memory for string data

function peek(){return pos<len?src[pos]:'\0';}
function next(){return pos<len?src[pos++]:'\0';}
function skipWS(){while(pos<len&&' \t\n\r'.includes(src[pos]))pos++;}
function skipAll(){let g=0;while(g++<1000){skipWS();if(pos>=len)return;if(src[pos]==='/'&&src[pos+1]==='/'){while(pos<len&&src[pos]!=='\n')pos++;continue;}if(src[pos]==='/'&&src[pos+1]==='*'){pos+=2;while(pos<len-1&&!(src[pos]==='*'&&src[pos+1]==='/'))pos++;pos+=2;continue;}return;}}
function readIdent(){let w='';while(pos<len&&/[a-zA-Z0-9_]/.test(src[pos]))w+=src[pos++];return w;}
function readNum(){let neg=false;if(peek()==='-'){neg=true;pos++;}if(peek()==='0'&&(src[pos+1]==='x'||src[pos+1]==='X')){pos+=2;let v=0;while(pos<len&&/[0-9a-fA-F]/.test(src[pos])){v=v*16+parseInt(src[pos],16);pos++;}let r=neg?-v:v;return{valueOf(){return r;},toString(){return''+r;},_isFloat:false};}let v=0,isF=false;while(pos<len&&/[0-9]/.test(src[pos])){v=v*10+(src.charCodeAt(pos)-48);pos++;}if(peek()==='.'){isF=true;pos++;let f=0,d=1;while(/[0-9]/.test(peek())){f=f*10+(src.charCodeAt(pos)-48);d*=10;pos++;}v+=f/d;}if(peek()==='f'||peek()==='F'){isF=true;pos++;}let r=neg?-v:v;return{valueOf(){return r;},toString(){return''+r;},_isFloat:isF};}
let typeAliases={};
let pointeeSize={};
function isType(w){return['int','void','float','double','char','unsigned','signed','long','short','size_t','uint8_t','int8_t','uint16_t','int16_t','uint32_t','int32_t','uint64_t','int64_t','byte','boolean','FILE','size_t','dboolean'].includes(w)||structDefs[w]!==undefined||typeAliases[w]!==undefined;}
function isStructName(w){return structDefs[w]!==undefined;}
function isFloatType(w){return w==='float'||w==='double';}
function emitFieldOffset(off){if(off!==0)emitLn('push '+off+' add');}
function typedLoad(t){emitLn(t==='f64'?'dload':(t==='f32'?'fload':'load'));}
let pendingSpills=[];
let pendW=4; function wLoad(){emitLn(pendW===1?'load8':'load');pendW=4;}
function wStore(){emitLn(pendW===1?'store8':'store');pendW=4;}
function typedStore(t){emitLn(t==='f64'?'dstore':(t==='f32'?'fstore':'store'));}
function emit(s){out+=s;}
function emitLn(s){
  let sl=s.trimStart();
  if(/^(load|store|fload|fstore|load8|store8|load16|store16)\b/.test(sl)){out+='  // @mem\n';}
  out+='  '+s+'\n';
}
// ─── Cas9-style annotation flags ───
let currentFuncName='',currentFuncHasCalls=false;
// Block nesting context for break/continue
// Each entry: {type:'loop'|'switch'|'if'|'block', depth:N}
// depth counts how many wasm blocks deep from the current position
let breakStack=[]; // stack of {type, breakDepth, continueDepth}
function pushLoop(){breakStack.push({type:'loop'});}  // loop creates block+loop (2 levels)
function pushSwitch(){breakStack.push({type:'switch'});} // switch creates block (1 level)
function popBreakCtx(){breakStack.pop();}
function breakDepth(){
  // Find innermost loop or switch, count if-blocks between here and there
  // In wasm: break from loop = branch to the enclosing block (depth to the block)
  // break from switch = branch to the enclosing block (depth to the block)
  // The depth is always 1 for the immediately-enclosing switch/loop block
  // But we might be inside a case's if block, so add 1 for that
  return 1; // handled per-site now
}

function emitFlag(flag,detail){emit('  // '+flag+(detail?' — '+detail:'')+'\n');}
function expect(c){skipAll();if(peek()===c)pos++;}
function isConst(n){return constants[n]!==undefined;}
function isGlobal(n){return globalVars[n]!==undefined;}
function isStaticArray(n){return staticArrays[n]!==undefined;}
// Emit global access as memory load/store at the variable's address
function emitGlobalGet(n){let addr=globalVars[n];let gt=globalTypes[n]||'i32';emitLn('push '+addr);emitLn(gt==='f32'?'fload':'load');setET(gt);}
function emitGlobalSet(n){let addr=globalVars[n];let gt=globalTypes[n]||'i32';if(gt==='f32'){emitLn('set _valf');emitLn('push '+addr);emitLn('get _valf');emitLn('fstore');}else{emitLn('set _val');emitLn('push '+addr);emitLn('get _val');emitLn('store');}}

// Determine if a variable is float-typed
function vtype(name){
  if(paramVarTypes[name])return paramVarTypes[name];
  if(localVarTypes[name])return localVarTypes[name];
  if(globalTypes[name])return globalTypes[name];
  return'i32';
}
function isF(name){let t=vtype(name);return t==='f32'||t==='f64';}

// Return the "type" of the last expression emitted
// Simple heuristic tracking
let exprType='i32';
let lastDerefVar=null; // tracks the variable name in *ptr derefs for postfix ++/--
let curRetType='none';
function setET(t){exprType=t;}
function getET(){return exprType;}
function fop(op){return exprType==='f32'?'f'+op:(exprType==='f64'?'d'+op:op);} // fadd/dadd vs add
function typedOp(vname,op){let t=vtype(vname);return t==='f64'?'d'+op:(t==='f32'?'f'+op:op);}
function coerceIdx(){if(getET()==='f32'){emitLn('f2i');setET('i32');}if(getET()==='f64'){emitLn('d2i');setET('i32');}}
function coerce(targetType){if(targetType==='f32'&&getET()==='i32'){emitLn('i2f');setET('f32');}else if(targetType==='f32'&&getET()==='f64'){emitLn('d2f');setET('f32');}else if(targetType==='i32'&&getET()==='f32'){emitLn('f2i');setET('i32');}else if(targetType==='i32'&&getET()==='f64'){emitLn('d2i');setET('i32');}else if(targetType==='f64'&&getET()==='i32'){emitLn('i2d');setET('f64');}else if(targetType==='f64'&&getET()==='f32'){emitLn('f2d');setET('f64');}}

function scanLocals(sp){let locals=[],types={},structLocals=[],d=0;while(sp<len){if(src[sp]==='/'&&src[sp+1]==='*'){sp+=2;while(sp<len-1&&!(src[sp]==='*'&&src[sp+1]==='/'))sp++;sp+=2;continue;}if(src[sp]==='/'&&src[sp+1]==='/'){while(sp<len&&src[sp]!=='\n')sp++;continue;}if(src[sp]==='{')d++;if(src[sp]==='}'){d--;if(d<0)break;}if(/[a-zA-Z]/.test(src[sp])){let wp=sp,w='';while(wp<len&&/[a-zA-Z0-9_]/.test(src[wp]))w+=src[wp++];if(w==='const'){while(wp<len&&' \t\n\r'.includes(src[wp]))wp++;w='';while(wp<len&&/[a-zA-Z0-9_]/.test(src[wp]))w+=src[wp++];}
      if(w==='unsigned'||w==='signed'||w==='long'||w==='short'){while(wp<len&&' \t\n\r'.includes(src[wp]))wp++;let w2='';let wp2=wp;while(wp2<len&&/[a-zA-Z0-9_]/.test(src[wp2]))w2+=src[wp2++];if(w2==='int'||w2==='long'||w2==='short'||w2==='char'){wp=wp2;w=w2;}else if(w2===''){/* pointer star next: keep w */}else if(w2&&!isType(w2)){/* unsigned varname */}else{w=w2;wp=wp2;}}
      if(w==='union'){
        // Skip union body { ... } and read variable name
        while(wp<len&&src[wp]!=='{')wp++;if(wp<len)wp++;let ud2=1;while(wp<len&&ud2>0){if(src[wp]==='{')ud2++;if(src[wp]==='}'){ud2--;if(ud2===0){wp++;break;}}wp++;}
        while(wp<len&&' \t\n\r'.includes(src[wp]))wp++;let unm='';while(wp<len&&/[a-zA-Z0-9_]/.test(src[wp]))unm+=src[wp++];
        if(unm&&!locals.includes(unm)){locals.push(unm);types[unm]='i32';}
        while(wp<len&&src[wp]!==';')wp++;wp++;sp=wp;continue;
      }
      if(isType(w)){let vt=isFloatType(w)?'f32':'i32';if(w==='double')vt='f64';if(w==='char')vt='i32';while(wp<len&&' \t\n\r'.includes(src[wp]))wp++;let isPtr=false;while(wp<len&&src[wp]==='*'){isPtr=true;wp++;}while(wp<len&&' \t\n\r'.includes(src[wp]))wp++;if(isPtr)vt='i32';let nm='';while(wp<len&&/[a-zA-Z0-9_]/.test(src[wp]))nm+=src[wp++];if(nm&&!/^\d/.test(nm)&&!isType(nm)&&!locals.includes(nm)&&!isConst(nm)&&!isGlobal(nm)&&!isStaticArray(nm)){if(!isPtr&&structDefs[w]){structLocals.push({name:nm,size:structDefs[w].size});}else{if(isPtr&&structDefs[w])pointeeSize[nm]=structDefs[w].size;else if(isPtr&&w==='short')pointeeSize[nm]=2;else if(isPtr&&(w==='char'||w==='byte'))pointeeSize[nm]=1;locals.push(nm);types[nm]=vt;}}while(wp<len&&src[wp]!==';'&&src[wp]!=='\n'){if(src[wp]===','){wp++;while(wp<len&&' \t\n\r'.includes(src[wp]))wp++;let isPtr2=false;while(wp<len&&src[wp]==='*'){isPtr2=true;wp++;}while(wp<len&&' \t\n\r'.includes(src[wp]))wp++;let vt2=isPtr2?'i32':vt;let nm2='';while(wp<len&&/[a-zA-Z0-9_]/.test(src[wp]))nm2+=src[wp++];if(nm2&&!/^\d/.test(nm2)&&!isType(nm2)&&!locals.includes(nm2)&&!isConst(nm2)&&!isGlobal(nm2)&&!isStaticArray(nm2)){locals.push(nm2);types[nm2]=vt2;}}else{wp++;}}}sp=wp;}else sp++;}// Add implicit temporaries for struct compound assigns
if(!locals.includes('_addr')){locals.push('_addr');types['_addr']='i32';}
if(!locals.includes('_val')){locals.push('_val');types['_val']='i32';}
if(!locals.includes('_valf')){locals.push('_valf');types['_valf']='f32';}
if(!locals.includes('_sw')){locals.push('_sw');types['_sw']='i32';}
return{names:locals,types:types,structLocals:structLocals};}

// Precedence-climbing expression parser
// Prec levels: 1=|| 2=&& 3=| 4=^ 5=& 6=== != 7=< > <= >= 8=<< >> 9=+ - 10=* / %
function getOpPrec(){
  skipAll();if(pos>=len)return 0;let c=peek(),c2=src[pos+1]||'';
  if(c==='|'&&c2==='|')return 1;
  if(c==='&'&&c2==='&')return 2;
  if(c==='|'&&c2!=='=')return 3;
  if(c==='^'&&c2!=='=')return 4;
  if(c==='&'&&c2!=='='&&c2!=='&')return 5;
  if(c==='='&&c2==='=')return 6;
  if(c==='!'&&c2==='=')return 6;
  if(c==='<'&&c2==='=')return 7;
  if(c==='>'&&c2==='=')return 7;
  if(c==='<'&&c2==='<')return 8;
  if(c==='>'&&c2==='>')return 8;
  if(c==='<')return 7;
  if(c==='>')return 7;
  if(c==='+'&&c2==='+')return 0; // postfix/prefix ++, not binary
  if(c==='-'&&c2==='-')return 0; // postfix/prefix --, not binary
  if(c==='+'&&c2==='=')return 0; // compound +=, not binary
  if(c==='-'&&c2==='=')return 0; // compound -=, not binary
  if(c==='*'&&c2==='=')return 0; // compound *=
  if(c==='/'&&c2==='=')return 0; // compound /=
  if(c==='%'&&c2==='=')return 0; // compound %=
  if(c==='-'&&c2==='>')return 0;
  if(c==='+'||c==='-')return 9;
  if(c==='*'||c==='/'||c==='%')return 10;
  return 0;
}
function consumeOp(){
  skipAll();let c=peek(),c2=src[pos+1]||'';
  if((c==='='&&c2==='=')||(c==='!'&&c2==='=')||(c==='<'&&c2==='=')||(c==='>'&&c2==='=')||(c==='&'&&c2==='&')||(c==='|'&&c2==='|')||(c==='<'&&c2==='<')||(c==='>'&&c2==='>')){let op=c+c2;pos+=2;return op;}
  pos++;return c;
}
function emitBinOp(op,lt,rt){
  function promoteRight(){
    if(lt==='f64'&&rt==='i32'){emitLn('i2d');rt='f64';}
    else if(lt==='f64'&&rt==='f32'){emitLn('f2d');rt='f64';}
    else if(lt==='i32'&&rt==='f64'){emitLn('set _val');emitLn('i2d');emitLn('get _val');/* actually need: swap and convert left */}
    else if(lt==='f32'&&rt==='f64'){emitLn('set _val');emitLn('f2d');emitLn('get _val');/* swap and convert left */}
    else if(lt==='f32'&&rt!=='f32'&&rt!=='f64'){emitLn('i2f');rt='f32';}
    else if(lt!=='f32'&&lt!=='f64'&&rt==='f32'){emitLn('set _valf');emitLn('i2f');emitLn('get _valf');lt='f32';}
    // Promote i32,f64 or f32,f64 — left needs promotion, tricky with stack
    if(lt==='i32'&&rt==='f64'){/* left is under right on stack — use temp */}
    if(lt==='f32'&&rt==='f64'){/* left is under right on stack */}
  }
  function pickOp(i32op,f32op,f64op){
    if(lt==='f64'||rt==='f64')return f64op;
    if(lt==='f32'||rt==='f32')return f32op;
    return i32op;
  }
  function resultType(){if(lt==='f64'||rt==='f64')return'f64';if(lt==='f32'||rt==='f32')return'f32';return'i32';}
  if(op==='||'){emitLn('or');setET('i32');return;}
  if(op==='&&'){emitLn('and');setET('i32');return;}
  if(op==='|'){emitLn('or');setET('i32');return;}
  if(op==='^'){emitLn('xor');setET('i32');return;}
  if(op==='&'){emitLn('and');setET('i32');return;}
  if(op==='=='){promoteRight();emitLn(pickOp('eq','feq','deq'));setET('i32');return;}
  if(op==='!='){promoteRight();emitLn(pickOp('ne','fne','dne'));setET('i32');return;}
  if(op==='<='){promoteRight();emitLn(pickOp('le','fle','dle'));setET('i32');return;}
  if(op==='>='){promoteRight();emitLn(pickOp('ge','fge','dge'));setET('i32');return;}
  if(op==='<'){promoteRight();emitLn(pickOp('lt','flt','dlt'));setET('i32');return;}
  if(op==='>'){promoteRight();emitLn(pickOp('gt','fgt','dgt'));setET('i32');return;}
  if(op==='<<'){emitLn('shl');setET('i32');return;}
  if(op==='>>'){emitLn('shr');setET('i32');return;}
  if(op==='+'){promoteRight();let r=resultType();emitLn(pickOp('add','fadd','dadd'));setET(r);return;}
  if(op==='-'){promoteRight();let r=resultType();emitLn(pickOp('sub','fsub','dsub'));setET(r);return;}
  if(op==='*'){promoteRight();let r=resultType();emitLn(pickOp('mul','fmul','dmul'));setET(r);return;}
  if(op==='/'){promoteRight();let r=resultType();emitLn(pickOp('div','fdiv','ddiv'));setET(r);return;}
  if(op==='%'){emitLn('mod');setET('i32');return;}
}

function emitExpr(depth,minPrec){
  if(!depth)depth=0;if(!minPrec)minPrec=0;if(depth>50){setET('i32');return;}
  emitAtom(depth);
  while(true){
    skipAll();if(pos>=len)break;
    let ch=peek();
    // Handle postfix ++ and -- in expression context
    // This catches (*ptr)++ and similar patterns
    if(ch==='+'&&pos+1<len&&src[pos+1]==='+'&&lastDerefVar){
      pos+=2;
      // Stack has the loaded value from *ptr. We need to:
      // 1. Keep old value on stack (as expression result)
      // 2. Increment *ptr
      let dv=lastDerefVar;
      emitLn('set _val'); // save old value
      if(isGlobal(dv)){emitGlobalGet(dv);}else if(isConst(dv)){emitLn('push '+dv);}else{emitLn('get '+dv);}
      emitLn('set _addr');
      emitLn('get _addr');
      emitLn('load');
      emitLn('push 1');
      emitLn('add');
      emitLn('set _val'); // new val
      emitLn('get _addr');
      emitLn('get _val');
      emitLn('store');     // *ptr = old+1
      // push OLD value - 1 (we saved old, incremented, now push the pre-increment value)
      // Actually: _val now has new value. We need old = new-1
      emitLn('get _val');
      emitLn('push 1');
      emitLn('sub');
      setET('i32');
      lastDerefVar=null;
      continue;
    }
    if(ch==='-'&&pos+1<len&&src[pos+1]==='-'&&lastDerefVar){
      pos+=2;
      let dv=lastDerefVar;
      emitLn('set _val');
      if(isGlobal(dv)){emitGlobalGet(dv);}else if(isConst(dv)){emitLn('push '+dv);}else{emitLn('get '+dv);}
      emitLn('set _addr');
      emitLn('get _addr');
      emitLn('load');
      emitLn('push 1');
      emitLn('sub');
      emitLn('set _val');
      emitLn('get _addr');
      emitLn('get _val');
      emitLn('store');
      emitLn('get _val');
      emitLn('push 1');
      emitLn('add');
      setET('i32');
      lastDerefVar=null;
      continue;
    }
    if(ch==='?'&&minPrec<=1){pos++;skipAll();emitLn('if');emitExpr(depth+1,0);let tt=getET();expect(':');skipAll();
      if(tt==='f32'){emitLn('set _valf');emitLn('else');emitExpr(depth+1,0);let et=getET();if(et!=='f32')emitLn('i2f');emitLn('set _valf');emitLn('end');emitLn('get _valf');setET('f32');}
      else{emitLn('set _val');emitLn('else');emitExpr(depth+1,0);let et=getET();if(et==='f32')emitLn('f2i');emitLn('set _val');emitLn('end');emitLn('get _val');setET('i32');}
      continue;}
    let prec=getOpPrec();
    if(prec<minPrec||prec===0)break;
    let lt=getET();
    let op=consumeOp();
    emitExpr(depth+1,prec+1);
    let rt=getET();
    emitBinOp(op,lt,rt);
  }
}

function emitAtom(depth){
  if(!depth)depth=0;if(depth>50){setET('i32');return;}
  lastDerefVar=null; // clear deref tracking unless set by this atom
  skipAll();let ch=peek();let startPos=pos;
  if(/[0-9]/.test(ch)||(ch==='-'&&pos+1<len&&/[0-9]/.test(src[pos+1]))){let v=readNum();if(v._isFloat){emitLn('pushf '+v);setET('f32');}else{emitLn('push '+v);setET('i32');}skipAll();return;}
  if(ch==='('){
    // cast detection: ( typeword ** ) atom  -> no-op for i32 model (Cas9 @cast)
    {let cp=pos+1;while(cp<len&&' \t\n\r'.includes(src[cp]))cp++;
     let cw='';let cq=cp;while(cq<len&&/[a-zA-Z0-9_]/.test(src[cq]))cw+=src[cq++];
     let isTypeW=(cw==='byte'||cw==='boolean'||cw==='void'||isType(cw)||structDefs[cw]!==undefined);
     if(cw==='int64_t'||cw==='uint64_t'||cw==='long'&&false){}
     if(isTypeW&&(cw==='int64_t'||cw==='uint64_t')){let cr0=cq;while(cr0<len&&' \t\n\r'.includes(src[cr0]))cr0++;if(src[cr0]===')'){throw new Error('c2nb REFUSAL: 64-bit value cast needs i64 pair lowering (use fixedmath.nb or extend): ...'+src.substring(pos,pos+40));}}
     if(isTypeW){let cr=cq;while(cr<len&&' \t\n\r'.includes(src[cr]))cr++;
       let stars=0;while(cr<len&&src[cr]==='*'){stars++;cr++;while(cr<len&&' \t\n\r'.includes(src[cr]))cr++;}
       if(src[cr]===')'){pos=cr+1;skipAll();emitLn('// @cast '+cw+'*'.repeat(stars));emitAtom(depth+1);if(stars>0)pendW=(cw==='char'||cw==='byte'||cw==='uint8_t'||cw==='int8_t')?1:4;setET('i32');return;}}}
    pos++;skipAll();if(/[a-zA-Z]/.test(peek())){let sp=pos,w=readIdent();if(w==='const'){skipAll();w=readIdent();}if(w==='struct'){skipAll();w=readIdent();}if(isType(w)){let castTo=isFloatType(w)?'f32':'i32';if(w==='double')castTo='f64';if(w==='char')castTo='i32';skipAll();if(w==='unsigned'||w==='signed'||w==='long'||w==='short'){let w2=readIdent();if(w2==='int'||w2==='long'||w2==='short'||w2==='char'){castTo='i32';}else if(isType(w2)){castTo=isFloatType(w2)?'f32':'i32';if(w2==='double')castTo='f64';}skipAll();}while(peek()==='*'){pos++;castTo='i32';}skipAll();expect(')');emitAtom(depth+1);let from=getET();if(castTo==='f32'&&from==='i32'){emitLn('i2f');setET('f32');}else if(castTo==='f32'&&from==='f64'){emitLn('d2f');setET('f32');}else if(castTo==='i32'&&from==='f32'){emitLn('f2i');setET('i32');}else if(castTo==='i32'&&from==='f64'){emitLn('d2i');setET('i32');}else if(castTo==='f64'&&from==='i32'){emitLn('i2d');setET('f64');}else if(castTo==='f64'&&from==='f32'){emitLn('f2d');setET('f64');}skipAll();return;}pos=sp;}emitExpr(depth+1,0);skipAll();expect(')');skipAll();return;}
  if(ch==='!'){pos++;emitAtom(depth+1);emitLn('eqz');setET('i32');return;}
  if(ch==='+'&&pos+1<len&&src[pos+1]==='+'){pos+=2;let pw=readIdent();skipAll();
    if(((peek()==='-'&&pos+1<len&&src[pos+1]==='>')||(peek()==='.'&&/[a-zA-Z_]/.test(src[pos+1]||'')))){
      if(staticArrays[pw])emitLn('push '+staticArrays[pw].base);else if(isGlobal(pw))emitGlobalGet(pw);else emitLn('get '+pw);
      let lastW=4;
      while(((peek()==='-'&&pos+1<len&&src[pos+1]==='>')||(peek()==='.'&&/[a-zA-Z_]/.test(src[pos+1]||'')))){
        let wasArrow=(peek()==='-');if(wasArrow)pos+=2;else pos++;
        let fP=readIdent();let okP=false;
        for(let sP in structDefs){let gP=structDefs[sP].fields[fP];if(gP){emitFieldOffset(gP.offset);lastW=Math.min(gP.elemSize,4);okP=true;break;}}
        if(!okP)break;skipAll();
        if(peek()==='['){pos++;emitExpr(depth+1,0);coerceIdx();emitLn('push '+lastW);emitLn('mul');emitLn('add');expect(']');skipAll();}
        if(peek()==='-'&&src[pos+1]==='>')emitLn('load');
      }
      emitLn('set _addr');emitLn('get _addr');(lastW===1?emitLn('load8'):emitLn('load'));
      emitLn('push 1');emitLn('add');emitLn('set _val');
      emitLn('get _addr');emitLn('get _val');(lastW===1?emitLn('store8'):emitLn('store'));
      emitLn('get _val');setET('i32');skipAll();return;}
    let g=isGlobal(pw);if(g){emitGlobalGet(pw);emitLn('push 1');emitLn('add');emitGlobalSet(pw);emitGlobalGet(pw);}else{emitLn('get '+pw);emitLn('push 1');emitLn('add');emitLn('set '+pw);emitLn('get '+pw);}setET('i32');skipAll();return;}
  if(ch==='-'&&pos+1<len&&src[pos+1]==='-'&&/[a-zA-Z_]/.test(src[pos+2]||'')){pos+=2;let pw=readIdent();skipAll();
    if(((peek()==='-'&&pos+1<len&&src[pos+1]==='>')||(peek()==='.'&&/[a-zA-Z_]/.test(src[pos+1]||'')))){
      if(staticArrays[pw])emitLn('push '+staticArrays[pw].base);else if(isGlobal(pw))emitGlobalGet(pw);else emitLn('get '+pw);
      let lastW=4;
      while(((peek()==='-'&&pos+1<len&&src[pos+1]==='>')||(peek()==='.'&&/[a-zA-Z_]/.test(src[pos+1]||'')))){
        let wasArrow=(peek()==='-');if(wasArrow)pos+=2;else pos++;
        let fP=readIdent();let okP=false;
        for(let sP in structDefs){let gP=structDefs[sP].fields[fP];if(gP){emitFieldOffset(gP.offset);lastW=Math.min(gP.elemSize,4);okP=true;break;}}
        if(!okP)break;skipAll();
        if(peek()==='['){pos++;emitExpr(depth+1,0);coerceIdx();emitLn('push '+lastW);emitLn('mul');emitLn('add');expect(']');skipAll();}
        if(peek()==='-'&&src[pos+1]==='>')emitLn('load');
      }
      emitLn('set _addr');emitLn('get _addr');(lastW===1?emitLn('load8'):emitLn('load'));
      emitLn('push 1');emitLn('sub');emitLn('set _val');
      emitLn('get _addr');emitLn('get _val');(lastW===1?emitLn('store8'):emitLn('store'));
      emitLn('get _val');setET('i32');skipAll();return;}
    let g=isGlobal(pw);if(g){emitGlobalGet(pw);emitLn('push 1');emitLn('sub');emitGlobalSet(pw);emitGlobalGet(pw);}else{emitLn('get '+pw);emitLn('push 1');emitLn('sub');emitLn('set '+pw);emitLn('get '+pw);}setET('i32');skipAll();return;}
  if(ch==='*'){let pp=pos-1;while(pp>=0&&' \t\n\r'.includes(src[pp]))pp--;let pc=pp>=0?src[pp]:'';let isDeref='(,;={[<>!&|+\-*/%^?:'.includes(pc)||pp<0;if(!isDeref&&/[a-zA-Z_]/.test(pc)){let kend=pp+1,kstart=pp;while(kstart>0&&/[a-zA-Z_]/.test(src[kstart-1]))kstart--;let kw=src.substring(kstart,kend);if(['return','if','while','for','case','else'].includes(kw))isDeref=true;}if(isDeref){pos++;skipAll();let derefStart=pos;let dw='';if(/[a-zA-Z_]/.test(peek())){let dp=pos;while(dp<len&&/[a-zA-Z0-9_]/.test(src[dp]))dw+=src[dp++];}emitAtom(depth+1);wLoad();setET('i32');lastDerefVar=dw||null;skipAll();return;}}
  if(ch==='&'&&pos+1<len&&/[a-zA-Z_]/.test(src[pos+1])){pos++;let aw=readIdent();skipAll();if(staticArrays[aw]&&peek()!=='['&&peek()!=='.'&&!(peek()==='-'&&src[pos+1]==='>')){emitLn('push '+staticArrays[aw].base+' // @addr-of-region');setET('i32');return;}if(staticArrays[aw]&&((peek()==='.'&&/[a-zA-Z_]/.test(src[pos+1]||''))||(peek()==='-'&&src[pos+1]==='>'))){emitLn('push '+staticArrays[aw].base);while(((peek()==='-'&&pos+1<len&&src[pos+1]==='>')||(peek()==='.'&&/[a-zA-Z_]/.test(src[pos+1]||'')))){if(peek()==='-')pos+=2;else pos++;let fA=readIdent();let okA=false;for(let sA in structDefs){let gA=structDefs[sA].fields[fA];if(gA){emitFieldOffset(gA.offset);okA=true;break;}}if(!okA)break;skipAll();}setET('i32');skipAll();return;}if(peek()==='['){pos++;let arr=staticArrays[aw];if(arr){emitLn('push '+arr.base);emitExpr(depth+1,0);coerceIdx();emitLn('push '+arr.elemSize);emitLn('mul');emitLn('add');}else{if(isConst(aw))emitLn('push '+aw);else if(isGlobal(aw))emitGlobalGet(aw);else emitLn('get '+aw);emitExpr(depth+1,0);coerceIdx();emitLn('push 4');emitLn('mul');emitLn('add');}expect(']');
    // Handle .field or ->field after &arr[i]
    while((peek()==='.'&&/[a-zA-Z_]/.test(src[pos+1]||''))||(peek()==='-'&&src[pos+1]==='>')){
      if(peek()==='-')pos+=2;else pos++;
      let ff=readIdent();skipAll();
      let found=false;
      for(let sn in structDefs){if(structDefs[sn].fields[ff]){let fi=structDefs[sn].fields[ff];
        emitFieldOffset(fi.offset);
        // If this field is an inline array and followed by [idx], index into it
        if(fi.arrCount>1&&peek()==='['){pos++;emitExpr(depth+1,0);coerceIdx();emitLn('push '+fi.elemSize);emitLn('mul');emitLn('add');pendW=fi.elemSize;expect(']');skipAll();}
        found=true;break;}}
      if(!found)break;
    }
    setET('i32');}else{
    // &var — check if followed by -> or . (struct field access = use value, don't spill)
    let hasFieldAccess = (peek()==='.'&&/[a-zA-Z_]/.test(src[pos+1]||''))||(peek()==='-'&&pos+1<len&&src[pos+1]==='>');
    if(!hasFieldAccess&&!isConst(aw)&&!isGlobal(aw)&&!staticArrays[aw]){
      // Bare &var — spill local/param to temp memory and use address
      let spillAddr=nextStaticBase;nextStaticBase+=8; // 8 bytes for double support
      let vt=vtype(aw);
      pendingSpills.push({name:aw,addr:spillAddr,type:vt});
      emitLn('push '+spillAddr);
      if(vt==='f64'){emitLn('get '+aw);emitLn('dstore');}
      else if(vt==='f32'){emitLn('get '+aw);emitLn('fstore');}
      else{emitLn('get '+aw);emitLn('store');}
      emitLn('push '+spillAddr);
    } else {
      if(isConst(aw))emitLn('push '+aw);else if(isGlobal(aw))emitGlobalGet(aw);else emitLn('get '+aw);
    }
    // Handle &var->field or &var.field (address-of struct field)
    while((peek()==='.'&&/[a-zA-Z_]/.test(src[pos+1]||''))||(peek()==='-'&&pos+1<len&&src[pos+1]==='>')){
      if(peek()==='-')pos+=2;else pos++;
      let ff=readIdent();skipAll();
      let found=false;
      for(let sn in structDefs){if(structDefs[sn].fields[ff]){let fi=structDefs[sn].fields[ff];
        emitFieldOffset(fi.offset);
        if(fi.arrCount>1&&peek()==='['){pos++;emitExpr(depth+1,0);coerceIdx();emitLn('push '+fi.elemSize);emitLn('mul');emitLn('add');pendW=fi.elemSize;expect(']');skipAll();}
        found=true;break;}}
      if(!found)break;
    }
    setET('i32');}skipAll();return;}
  if(ch==='~'){pos++;emitAtom(depth+1);emitLn('push -1 xor');setET('i32');return;}
  if(ch==='-'){let pp=startPos-1;while(pp>=0&&' \t\n\r'.includes(src[pp]))pp--;let pc2=pp>=0?src[pp]:'';let isUnary=pp<0||';({[,=<>!&|+*/%^?:'.includes(pc2);if(!isUnary&&/[a-zA-Z_]/.test(pc2)){let kend=pp+1,kstart=pp;while(kstart>0&&/[a-zA-Z_]/.test(src[kstart-1]))kstart--;let kw=src.substring(kstart,kend);if(['return','if','while','for','case','else','do'].includes(kw))isUnary=true;}if(isUnary){pos++;if(/[0-9]/.test(peek())){let v=readNum();if(v._isFloat){emitLn('pushf '+(-v));setET('f32');}else{emitLn('push '+(-v));setET('i32');}}else{emitAtom(depth+1);if(getET()==='f32')emitLn('fneg');else{emitLn('set _val');emitLn('push 0');emitLn('get _val');emitLn('sub');}}skipAll();return;}}
  if(/[a-zA-Z_]/.test(ch)){let w=readIdent();skipAll();ch=peek();
    if(w==='sizeof'&&ch==='('){pos++;skipAll();let inner='';let d0=1;
      while(pos<len&&d0>0){let c3=src[pos];if(c3==='(')d0++;if(c3===')'){d0--;if(d0===0){pos++;break;}}inner+=c3;pos++;}
      inner=inner.trim();let sz=4;
      let isP=inner.includes('*');let base0=inner.replace(/[*\s]/g,'');
      if(staticArrays[base0]){sz=isP?staticArrays[base0].elemSize:(staticArrays[base0].elemSize*staticArrays[base0].count);}
      else if(isP)sz=4;
      else if(structDefs[base0])sz=structDefs[base0].size;
      else if(base0==='char'||base0==='byte')sz=1;
      else if(base0==='short')sz=2;
      else if(base0==='double')sz=8;
      else sz=4;
      emitLn('push '+sz+' // @sizeof '+inner);setET('i32');skipAll();return;}
    // embedded assignment: a = (b = expr) — value stays on stack via dup
    if(ch==='='&&src[pos+1]!=='='&&!isConst(w)&&!staticArrays[w]){pos++;skipAll();
      emitExpr(depth+1,0);emitLn('dup');
      if(isGlobal(w)){emitLn('set _val');emitLn('push '+globalVars[w]);emitLn('get _val');emitLn('store');}
      else emitLn('set '+w);
      setET('i32');skipAll();return;}
    if(ch==='('){pos++;skipAll();let argIdx=0;let fpt=funcParamTypes[w];if(peek()!==')'){do{emitExpr(depth+1,0);if(fpt&&fpt[argIdx]){coerce(fpt[argIdx]);}argIdx++;skipAll();if(peek()===',')pos++;else break;}while(true);}expect(')');if(localVarTypes[w]||paramVarTypes[w]||isGlobal(w)){emitFlag('@calli',w);if(isGlobal(w))emitGlobalGet(w);else (staticArrays[w]?emitLn('push '+staticArrays[w].base+' // @struct-local-base'):emitLn('get '+w));emitLn('calli');currentFuncHasCalls=true;}else{emitFlag('@call',w);emitLn('call '+w);currentFuncHasCalls=true;}while(pendingSpills.length){let ps=pendingSpills.pop();emitLn('// @spill-writeback '+ps.name);emitLn('push '+ps.addr);emitLn(ps.type==='f64'?'dload':(ps.type==='f32'?'fload':'load'));emitLn('set '+ps.name);}if(w==='host_now'||w==='host_time')setET('f64');else if(w==='fabsf'||w==='sqrtf'||w==='fminf'||w==='fmaxf'||w==='clampf'||w==='floorf'||w==='ceilf'||w.startsWith('rng_float')||w==='entity_x'||w==='entity_y'||w==='entity_w'||w==='entity_h')setET('f32');else if(funcRetTypes[w]==='f32')setET('f32');else if(funcRetTypes[w]==='f64')setET('f64');else setET('i32');skipAll();return;}
    if(ch==='['){pos++;let arr=staticArrays[w];if(arr){emitLn('push '+arr.base);emitExpr(depth+1,0);coerceIdx();emitLn('push '+arr.elemSize);emitLn('mul');emitLn('add');setET('i32');pendW=arr.elemSize;}else{if(isConst(w))emitLn('push '+w);else if(isGlobal(w))emitGlobalGet(w);else (staticArrays[w]?emitLn('push '+staticArrays[w].base+' // @struct-local-base'):emitLn('get '+w));emitExpr(depth+1,0);coerceIdx();let _ps=pointeeSize[w]||4;emitLn('push '+_ps);emitLn('mul');emitLn('add');if(_ps===1)pendW=1;else if(_ps===2)pendW=2;}expect(']');skipAll();
      if(peek()==='['){pos++;emitExpr(depth+1,0);coerceIdx();emitLn('push 4');emitLn('mul');emitLn('add');expect(']');}
      if((peek()==='-'&&pos+1<len&&src[pos+1]==='>')||(peek()==='.')){if(peek()==='-')pos+=2;else pos++;let f=readIdent();for(let sn in structDefs){if(structDefs[sn].fields[f]){let fi=structDefs[sn].fields[f];emitFieldOffset(fi.offset);skipAll();if(peek()==='='&&src[pos+1]!=='='){setET(fi.type);return;}
      // Check if field is an inline array (arrCount > 1) — don't load, use as base address
      if(fi.arrCount>1){
        // field is inline array: address = struct_base + field_offset (already on stack)
        // If followed by [idx], index into the array
        if(peek()==='['){pos++;emitExpr(depth+1,0);coerceIdx();emitLn('push '+fi.elemSize);emitLn('mul');emitLn('add');pendW=fi.elemSize;expect(']');skipAll();
          // Now we might have ->subfield or .subfield
          if((peek()==='-'&&pos+1<len&&src[pos+1]==='>')||(peek()==='.')){
            // Iterative field chain: handle arbitrary depth .field[idx].field[idx]...
            while((peek()==='.'&&/[a-zA-Z_]/.test(src[pos+1]||''))||(peek()==='-'&&pos+1<len&&src[pos+1]==='>')){
              if(peek()==='-')pos+=2;else pos++;
              let sf=readIdent();skipAll();
              let sfound=false;
              for(let sn2 in structDefs){if(structDefs[sn2].fields[sf]){let sf2=structDefs[sn2].fields[sf];
                emitFieldOffset(sf2.offset);skipAll();
                if(peek()==='='&&src[pos+1]!=='='){setET(sf2.type);return;}
                if(sf2.arrCount>1&&peek()==='['){pos++;emitExpr(depth+1,0);coerceIdx();emitLn('push '+sf2.elemSize);emitLn('mul');emitLn('add');pendW=sf2.elemSize;expect(']');skipAll();sfound=true;break;}
                if((peek()==='.'&&/[a-zA-Z_]/.test(src[pos+1]||''))||(peek()==='-'&&pos+1<len&&src[pos+1]==='>')){sfound=true;break;}
                typedLoad(sf2.type);setET(sf2.type);sfound=true;break;}}
              if(!sfound)break;
            }
            skipAll();return;}
          wLoad();setET('i32');skipAll();return;}
        setET('i32');skipAll();return;}
      typedLoad(fi.type);setET(fi.type);skipAll();
      // Handle field[idx] — field is a pointer, then indexed
      if(peek()==='['){pos++;emitExpr(depth+1,0);coerceIdx();emitLn('push 4');emitLn('mul');emitLn('add');expect(']');emitLn('load');setET('i32');skipAll();}
      break;}}skipAll();return;}
      wLoad();setET('i32');skipAll();return;}
    if((ch==='-'&&pos+1<len&&src[pos+1]==='>')||(ch==='.'&&/[a-zA-Z_]/.test(src[pos+1]||''))){if(ch==='-')pos+=2;else pos++;let f=readIdent();if(isConst(w))emitLn('push '+w);else if(isGlobal(w))emitGlobalGet(w);else (staticArrays[w]?emitLn('push '+staticArrays[w].base+' // @struct-local-base'):emitLn('get '+w));let em=false;for(let sn in structDefs){if(structDefs[sn].fields[f]){let fi=structDefs[sn].fields[f];emitFieldOffset(fi.offset);
      // Inline array field: don't load, use as base for indexing
      if(fi.arrCount>1){
        if(peek()==='['){pos++;emitExpr(depth+1,0);coerceIdx();emitLn('push '+fi.elemSize);emitLn('mul');emitLn('add');pendW=fi.elemSize;expect(']');skipAll();
          // Iterative sub-field chain for arbitrary depth
          while((peek()==='.'&&/[a-zA-Z_]/.test(src[pos+1]||''))||(peek()==='-'&&pos+1<len&&src[pos+1]==='>')){
            if(peek()==='-')pos+=2;else pos++;
            let sf=readIdent();skipAll();let sfound=false;
            for(let sn2 in structDefs){if(structDefs[sn2].fields[sf]){let sf2=structDefs[sn2].fields[sf];
              emitFieldOffset(sf2.offset);skipAll();
              if(peek()==='='&&src[pos+1]!=='='){setET(sf2.type);em=true;sfound=true;break;}
              if(sf2.arrCount>1&&peek()==='['){pos++;emitExpr(depth+1,0);coerceIdx();emitLn('push '+sf2.elemSize);emitLn('mul');emitLn('add');pendW=sf2.elemSize;expect(']');skipAll();sfound=true;break;}
              if(sf2.elemSize>4&&sf2.arrCount===1){sfound=true;break;}
              typedLoad(sf2.type);setET(sf2.type);em=true;sfound=true;break;}}
            if(!sfound||em)break;
          }
          if(!em){wLoad();setET('i32');}em=true;skipAll();break;}
        setET('i32');em=true;skipAll();break;}
      skipAll();
      {let _nx=(peek()==='-'&&pos+1<len&&src[pos+1]==='>')?2:((peek()==='.'&&/[a-zA-Z_]/.test(src[pos+1]||''))?1:0);
       if(_nx===0){typedLoad(fi.type);setET(fi.type);}
       else if(_nx===2){emitLn('load');}}
      em=true;
      // multi-hop chain continuation: ident->f->g->... (Cas9-transparent)
      while(((peek()==='-'&&pos+1<len&&src[pos+1]==='>')||(peek()==='.'&&/[a-zA-Z_]/.test(src[pos+1]||'')))){
        if(peek()==='-')pos+=2;else pos++;
        let f9=readIdent();let hit9=false;
        for(let s9 in structDefs){let g9=structDefs[s9].fields[f9];if(g9){
          emitFieldOffset(g9.offset);skipAll();
          if(peek()==='='&&src[pos+1]!=='='){setET(g9.type);hit9=true;break;}
          if(g9.arrCount>1&&peek()==='['){pos++;emitExpr(depth+1,0);coerceIdx();emitLn('push '+g9.elemSize);emitLn('mul');emitLn('add');pendW=g9.elemSize;expect(']');skipAll();
            if(!((peek()==='-'&&pos+1<len&&src[pos+1]==='>')||(peek()==='.'&&/[a-zA-Z_]/.test(src[pos+1]||'')))){wLoad();setET('i32');}
          } else if(g9.arrCount>1){setET('i32');}
          else {skipAll();
            let _nx9=(peek()==='-'&&pos+1<len&&src[pos+1]==='>')?2:((peek()==='.'&&/[a-zA-Z_]/.test(src[pos+1]||''))?1:0);
            if(_nx9===0){typedLoad(g9.type);setET(g9.type);}
            else if(_nx9===2){emitLn('load');}}
          hit9=true;break;}}
        if(!hit9)break;
        skipAll();
      }
      // Handle ->field++ and ->field-- (postfix on struct field as expression)
      if((peek()==='+'&&pos+1<len&&src[pos+1]==='+')||(peek()==='-'&&pos+1<len&&src[pos+1]==='-')){
        let isInc3=peek()==='+';pos+=2;
        // Stack has the loaded value. We need to:
        // 1. Keep old value as expression result
        // 2. Increment the field in memory
        // We need the address again. Re-emit the address calculation:
        emitLn('set _val'); // save old value
        if(isConst(w))emitLn('push '+w);else if(isGlobal(w))emitGlobalGet(w);else (staticArrays[w]?emitLn('push '+staticArrays[w].base+' // @struct-local-base'):emitLn('get '+w));
        emitFieldOffset(fi.offset);
        emitLn('set _addr');
        emitLn('get _addr');
        typedLoad(fi.type);
        emitLn('push 1');emitLn(isInc3?'add':'sub');
        if(fi.type==='f32'){emitLn('set _valf');emitLn('get _addr');emitLn('get _valf');emitLn('fstore');}
        else{let tv='_val';emitLn('set '+tv);emitLn('get _addr');emitLn('get '+tv);emitLn('store');}
        // But we saved the OLD value in _val, now we need to push it back.
        // Problem: we just overwrote _val with new value. 
        // Let me restructure: compute old-1 or old+1 then store, push old.
        // Actually simpler: old value = new value -/+ 1
        emitLn('get _addr');typedLoad(fi.type);
        emitLn('push 1');emitLn(isInc3?'sub':'add');
        setET(fi.type);em=true;skipAll();break;}
      // Handle ->field[idx]
      if(peek()==='['){pos++;emitExpr(depth+1,0);coerceIdx();emitLn('push 4');emitLn('mul');emitLn('add');expect(']');emitLn('load');setET('i32');skipAll();}
      break;}}if(!em){emitLn('// ->'+f);setET('i32');}skipAll();return;}
    // postfix ++ and --
    if(ch==='+'&&pos+1<len&&src[pos+1]==='+'){pos+=2;let g=isGlobal(w);if(g){emitGlobalGet(w);emitGlobalGet(w);emitLn('push 1');emitLn('add');emitGlobalSet(w);}else{(staticArrays[w]?emitLn('push '+staticArrays[w].base+' // @struct-local-base'):emitLn('get '+w));(staticArrays[w]?emitLn('push '+staticArrays[w].base+' // @struct-local-base'):emitLn('get '+w));emitLn('push 1');emitLn('add');emitLn('set '+w);}setET('i32');skipAll();return;}
    if(ch==='-'&&pos+1<len&&src[pos+1]==='-'){pos+=2;let g=isGlobal(w);if(g){emitGlobalGet(w);emitGlobalGet(w);emitLn('push 1');emitLn('sub');emitGlobalSet(w);}else{(staticArrays[w]?emitLn('push '+staticArrays[w].base+' // @struct-local-base'):emitLn('get '+w));(staticArrays[w]?emitLn('push '+staticArrays[w].base+' // @struct-local-base'):emitLn('get '+w));emitLn('push 1');emitLn('sub');emitLn('set '+w);}setET('i32');skipAll();return;}
    if(isConst(w)){if(floatConsts[w]){emitLn('pushf '+constants[w]);setET('f32');}else{emitLn('push '+w);setET('i32');}skipAll();return;}
    if(isGlobal(w)){emitGlobalGet(w);setET(globalTypes[w]||'i32');skipAll();return;}
    if(staticArrays[w]&&((peek()==='.'&&/[a-zA-Z_]/.test(src[pos+1]||''))||(peek()==='-'&&src[pos+1]==='>'))){
      emitLn('push '+staticArrays[w].base);
      while(((peek()==='-'&&pos+1<len&&src[pos+1]==='>')||(peek()==='.'&&/[a-zA-Z_]/.test(src[pos+1]||'')))){
        if(peek()==='-')pos+=2;else pos++;
        let f9=readIdent();let hit9=false;
        for(let s9 in structDefs){let g9=structDefs[s9].fields[f9];if(g9){
          emitFieldOffset(g9.offset);skipAll();
          if(peek()==='='&&src[pos+1]!=='='){setET(g9.type);return;}
          if(g9.arrCount>1&&peek()==='['){pos++;emitExpr(depth+1,0);coerceIdx();emitLn('push '+g9.elemSize);emitLn('mul');emitLn('add');pendW=g9.elemSize;expect(']');skipAll();
            if(!((peek()==='-'&&src[pos+1]==='>')||(peek()==='.'&&/[a-zA-Z_]/.test(src[pos+1]||'')))){wLoad();setET('i32');}
          } else if(!(((peek()==='-'&&pos+1<len&&src[pos+1]==='>')||(peek()==='.'&&/[a-zA-Z_]/.test(src[pos+1]||''))))){typedLoad(g9.type);setET(g9.type);}
          hit9=true;break;}}
        if(!hit9)break;
        skipAll();
      }
      skipAll();return;}
    if(staticArrays[w]){emitLn('push '+staticArrays[w].base+' // @array-decay '+w);setET('i32');skipAll();return;}
    if(funcRetTypes[w]!==undefined&&!localVarTypes[w]&&!paramVarTypes[w]&&!isGlobal(w)&&!isConst(w)){emitFlag('@funcref',w);emitLn('funcref '+w);setET('i32');skipAll();return;}
    (staticArrays[w]?emitLn('push '+staticArrays[w].base+' // @struct-local-base'):emitLn('get '+w));setET(vtype(w));skipAll();return;}
  if(ch==="'"){pos++;let c=next();if(c==='\\'){c=next();if(c==='n')c=String.fromCharCode(10);if(c==='t')c=String.fromCharCode(9);}expect("'");emitLn('push '+c.charCodeAt(0));setET('i32');skipAll();return;}
  if(ch==='"'){pos++;let s='';while(peek()!=='"'&&pos<len){if(peek()==='\\'){pos++;let ec=next();if(ec==='n')s+='\n';else if(ec==='t')s+='\t';else if(ec==='0')s+='\0';else if(ec==='r')s+='\r';else s+=ec;}else s+=next();}pos++;
    // Allocate string in data segment (deduplicate)
    if(!stringLiterals[s]){stringLiterals[s]={addr:nextStringBase,len:s.length};nextStringBase+=s.length+1;/* +1 for null terminator */}
    let sl=stringLiterals[s];
    emitLn('push '+sl.addr+' // str "'+s.replace(/\n/g,'\\n').replace(/\t/g,'\\t')+'"');setET('i32');skipAll();return;}
  if(pos===startPos)pos++;
}
function emitStmt(){
  skipAll();if(pos>=len)return;let ch=peek();
  if(ch===';'){pos++;return;}
  if(ch==='{'){pos++;while(pos<len){skipAll();if(peek()==='}'){pos++;return;}emitStmt();}return;}
  if(ch==='*'&&pos+1<len&&/[a-zA-Z_(]/.test(src[pos+1])){
    // deref-store: *a->b = v (field chain) or *(cast)(expr) = v (Cas9 @deref-store)
    let la=pos+1,chain='';let dd=0;
    while(la<len&&src[la]!==';'&&!(src[la]==='='&&src[la+1]!=='=')&&dd>=0){if(src[la]==='(')dd++;if(src[la]===')')dd--;chain+=src[la++];}
    let hasChain=(chain.includes('->')||/\.[a-zA-Z_]/.test(chain));
    let isParen=src[pos+1]==='(';
    if((hasChain||isParen)&&src[la]==='='&&src[la+1]!=='='){
      pos++;emitAtom(0);
      if(hasChain)emitLn('load'); // field chain yields field ADDRESS; load the pointer
      let dw2=pendW;pendW=4;
      emitLn('set _addr');skipAll();expect('=');
      emitExpr();emitLn('set _val');emitLn('get _addr');emitLn('get _val');
      emitLn(dw2===1?'store8':'store');expect(';');return;}
  }
  if(ch==='*'&&pos+1<len&&/[a-zA-Z_]/.test(src[pos+1])){pos++;let pw=readIdent();skipAll();if(peek()==='='){pos++;if(isConst(pw))emitLn('push '+pw);else if(isGlobal(pw))emitGlobalGet(pw);else emitLn('get '+pw);emitExpr();emitLn(getET()==='f32'?'fstore':'store');expect(';');return;}if((peek()==='+'&&src[pos+1]==='+')||(peek()==='-'&&src[pos+1]==='-')){
    // (*ptr)++ or (*ptr)-- as statement
    let isInc=peek()==='+';pos+=2;
    if(isConst(pw))emitLn('push '+pw);else if(isGlobal(pw))emitGlobalGet(pw);else emitLn('get '+pw);
    emitLn('set _addr');
    emitLn('get _addr');emitLn('load');emitLn('push 1');emitLn(isInc?'add':'sub');
    emitLn('set _val');emitLn('get _addr');emitLn('get _val');emitLn('store');
    expect(';');return;}if((peek()==='+'||peek()==='-')&&src[pos+1]==='='){let cop=peek();pos+=2;if(isConst(pw))emitLn('push '+pw);else if(isGlobal(pw))emitGlobalGet(pw);else emitLn('get '+pw);emitLn('set _addr');emitLn('get _addr');emitLn('load');emitExpr();emitLn(cop==='+'?'add':'sub');emitLn('set _val');emitLn('get _addr');emitLn('get _val');emitLn('store');expect(';');return;}}
  // Handle statement starting with `(` — could be (*ptr)++ or (cast)expr as statement
  if(ch==='('&&pos+1<len&&src[pos+1]==='*'){
    let sp0=pos;pos++;pos++;skipAll();
    let pw2='';if(/[a-zA-Z_]/.test(peek())){pw2=readIdent();}skipAll();
    if(peek()===')'){pos++;skipAll();
      if((peek()==='+'&&src[pos+1]==='+')||(peek()==='-'&&src[pos+1]==='-')){
        let isInc=peek()==='+';pos+=2;
        if(isConst(pw2))emitLn('push '+pw2);else if(isGlobal(pw2))emitGlobalGet(pw2);else emitLn('get '+pw2);
        emitLn('set _addr');emitLn('get _addr');emitLn('load');emitLn('push 1');emitLn(isInc?'add':'sub');
        emitLn('set _val');emitLn('get _addr');emitLn('get _val');emitLn('store');
        expect(';');return;
      }
      if(peek()==='='){ pos++;
        if(isConst(pw2))emitLn('push '+pw2);else if(isGlobal(pw2))emitGlobalGet(pw2);else emitLn('get '+pw2);
        {let _sw8=pendW;pendW=4;emitExpr();pendW=_sw8;}wStore();expect(';');return;
      }
      if((peek()==='+'||peek()==='-')&&src[pos+1]==='='){
        let cop=peek();pos+=2;
        if(isConst(pw2))emitLn('push '+pw2);else if(isGlobal(pw2))emitGlobalGet(pw2);else emitLn('get '+pw2);
        emitLn('set _addr');emitLn('get _addr');emitLn('load');emitExpr();emitLn(cop==='+'?'add':'sub');
        emitLn('set _val');emitLn('get _addr');emitLn('get _val');emitLn('store');
        expect(';');return;
      }
    }
    pos=sp0; // not a recognized pattern, fall through
  }
  if(!/[a-zA-Z_]/.test(ch)){pos++;return;}
  let w=readIdent();skipAll();ch=peek();
  if(w==='return'){skipAll();if(peek()!==';'){emitExpr();if(curRetType!=='none')coerce(curRetType);}emitLn('return');expect(';');return;}
  if(w==='if'){emitFlag('@branch','if');expect('(');emitExpr();if(getET()==='f32'){emitLn('pushf 0');emitLn('fne');}expect(')');emitLn('if');emitStmt();skipAll();let sp=pos;if(/[a-zA-Z]/.test(peek())){let w2=readIdent();if(w2==='else'){emitLn('else');emitStmt();emitLn('end');return;}pos=sp;}emitLn('end');return;}
  if(w==='while'){emitFlag('@loop','while');emitLn('block');emitLn('loop');breakStack.push({type:'loop',breakDepth:1,continueDepth:0});expect('(');emitExpr();if(getET()==='f32'){emitLn('pushf 0');emitLn('fne');}expect(')');emitLn('eqz');emitLn('branch 1');emitStmt();emitLn('jump 0');breakStack.pop();emitLn('end');emitLn('end');return;}
  if(w==='do'){emitFlag('@loop','do-while');emitLn('block');emitLn('loop');breakStack.push({type:'loop',breakDepth:1,continueDepth:0});emitStmt();skipAll();let dw=readIdent();if(dw==='while'){expect('(');emitExpr();if(getET()==='f32'){emitLn('pushf 0');emitLn('fne');}expect(')');}emitLn('branch 0');breakStack.pop();emitLn('end');emitLn('end');expect(';');return;}
  if(w==='for'){emitFlag('@loop','for');expect('(');emitStmt();skipAll();while(peek()===','){pos++;emitStmt();skipAll();}emitLn('block');emitLn('loop');breakStack.push({type:'loop',breakDepth:1,continueDepth:0});emitExpr();emitLn('eqz');emitLn('branch 1');expect(';');let ss=pos,d=0;while(pos<len){if(peek()==='(')d++;if(peek()===')'){if(d===0)break;d--;}pos++;}pos++;emitStmt();let sv=pos;pos=ss;if(peek()!==')'){emitExpr();if(getET&&getET()!=='none'){emitLn('drop');}}skipAll();while(peek()===','){pos++;skipAll();if(peek()!==')'){emitExpr();emitLn('drop');}skipAll();}pos=sv;emitLn('jump 0');breakStack.pop();emitLn('end');emitLn('end');return;}
  if(w==='break'){
    // Find the depth to the nearest loop or switch block
    let depth=1; // default: exit 1 block
    for(let bi=breakStack.length-1;bi>=0;bi--){
      if(breakStack[bi].type==='loop'){depth=breakStack[bi].breakDepth;break;}
      if(breakStack[bi].type==='switch'){depth=breakStack[bi].breakDepth;break;}
    }
    emitLn('jump '+depth);expect(';');return;}
  if(w==='continue'){
    let depth=0;
    for(let bi=breakStack.length-1;bi>=0;bi--){
      if(breakStack[bi].type==='loop'){depth=breakStack[bi].continueDepth;break;}
    }
    emitLn('jump '+depth);expect(';');return;}
  if(w==='switch'){emitFlag('@branch','switch');expect('(');emitExpr();emitLn('set _sw');expect(')');expect('{');emitLn('block');
    breakStack.push({type:'switch',breakDepth:0}); // base: jump 0 from block level exits switch
    let hasDefault=false;
    while(pos<len){skipAll();if(peek()==='}'){pos++;break;}
      let sp2=pos;let kw='';if(/[a-zA-Z]/.test(peek()))kw=readIdent();
      if(kw==='case'){skipAll();let cv;if(/[a-zA-Z_]/.test(peek())){let cn=readIdent();cv=constants[cn]!==undefined?constants[cn]:0;}else{cv=readNum();}expect(':');
        emitLn('get _sw');emitLn('push '+cv);emitLn('eq');emitLn('if');
        // Inside if: break needs to exit if(0) + block(1) = jump 1
        // Update breakStack depth for the if wrapper
        breakStack[breakStack.length-1].breakDepth=1;
        // Parse case body — use emitStmt for each statement
        while(pos<len){skipAll();if(peek()==='}')break;
          // Peek ahead for case/default keywords
          let sp3=pos;let nw='';if(/[a-zA-Z]/.test(peek()))nw=readIdent();
          if(nw==='case'||nw==='default'){pos=sp3;break;}
          pos=sp3;emitStmt();
        }
        breakStack[breakStack.length-1].breakDepth=0; // restore for between cases
        emitLn('end');continue;}
      if(kw==='default'){hasDefault=true;expect(':');
        // Default has no if wrapper: break = jump 0
        breakStack[breakStack.length-1].breakDepth=0;
        while(pos<len){skipAll();if(peek()==='}')break;
          let sp3=pos;let nw='';if(/[a-zA-Z]/.test(peek()))nw=readIdent();
          if(nw==='case'){pos=sp3;break;}
          pos=sp3;emitStmt();
        }
        continue;}
      // Unknown keyword at switch level — skip
      if(sp2===pos)pos++;
    }
    breakStack.pop();
    emitLn('end');
    // After switch block: if function returns non-void, wasm needs a fallthrough value
    if(curRetType!=='none'){
      if(curRetType==='f32')emitLn('pushf 0');
      else if(curRetType==='f64')emitLn('pushd 0');
      else emitLn('push 0');
    }
    return;}
  if(w==='const'){skipAll();w=readIdent();if(w==='unsigned'||w==='signed'){skipAll();w=readIdent();}}
  // Handle union declarations: union { type f1; type f2; } varname;
  if(w==='union'){skipAll();
    if(peek()==='{'){
      // Anonymous union — skip the body, find the variable name
      pos++;let ud=1;let ufields={};let uMaxSize=4;
      while(pos<len&&ud>0){
        if(peek()==='{')ud++;
        if(peek()==='}'){ud--;if(ud===0){pos++;break;}}
        // Parse union fields for type info
        skipAll();let uft='';if(/[a-zA-Z]/.test(peek())){uft=readIdent();}
        if(uft==='float'||uft==='double'||uft==='int'||uft==='unsigned'||uft==='char'){
          let uftype=uft==='float'?'f32':(uft==='double'?'f64':'i32');
          if(uft==='unsigned'){skipAll();readIdent();uftype='i32';}
          skipAll();while(peek()==='*'){pos++;skipAll();}
          let ufn='';if(/[a-zA-Z_]/.test(peek()))ufn=readIdent();
          if(ufn){ufields[ufn]=uftype;if(uft==='double')uMaxSize=8;}
          while(pos<len&&peek()!==';'&&peek()!=='}')pos++;
          if(peek()===';')pos++;
        } else {
          while(pos<len&&peek()!==';'&&peek()!=='}')pos++;
          if(peek()===';')pos++;
        }
      }
      skipAll();
      let uname='';if(/[a-zA-Z_]/.test(peek()))uname=readIdent();
      if(uname){
        // Allocate static memory for the union
        let uaddr=nextStaticBase;nextStaticBase+=uMaxSize;
        // Store as a static array so the variable holds the address
        emitLn('// union '+uname+' at 0x'+uaddr.toString(16)+' ('+uMaxSize+' bytes)');
        emitLn('push '+uaddr);
        emitLn('set '+uname);
        // Register union field types for later access
        if(!globalVars['__union_'+uname]){
          // Store field type info in a lookup
          for(let uf in ufields){
            // Register as pseudo-struct for field access
            if(!structDefs['__union_'+uname])structDefs['__union_'+uname]={fields:{},size:uMaxSize};
            structDefs['__union_'+uname].fields[uf]={offset:0,type:ufields[uf],elemSize:4,arrCount:1};
          }
        }
      }
      skipAll();if(peek()===';')pos++;
      return;
    }
    // Named union type — skip
    while(pos<len&&peek()!==';')pos++;pos++;return;
  }
  if(isType(w)){
    if(w==='unsigned'||w==='signed'||w==='long'||w==='short'){skipAll();let w2=readIdent();if(w2==='int'||w2==='long'||w2==='short'||w2==='char')w=w2;else if(isType(w2))w=w2;else{/* unsigned varname — w2 is the var name, treat as int decl */}}
    if(w==='const'){skipAll();w=readIdent();}
    let vt=isFloatType(w)?'f32':'i32';if(w==='double')vt='f64';if(w==='char')vt='i32';
    let elemSz=(w==='char')?1:4;
    skipAll();let isPtr=false;while(peek()==='*'){pos++;isPtr=true;elemSz=4;}skipAll();
    if(isPtr)vt='i32';
    let nm=readIdent();skipAll();
    if(peek()==='['){
      pos++;let csz='';while(pos<len&&peek()!==']')csz+=next();pos++;
      let cnt=constants[csz.trim()]||parseInt(csz)||16;
      if(!staticArrays[nm]){
        staticArrays[nm]={base:nextStaticBase,elemSize:elemSz,count:cnt};
        constants[nm+'_BASE']=nextStaticBase;
        constants[nm+'_SIZE']=elemSz;
        emitLn('// local array '+nm+' at 0x'+nextStaticBase.toString(16)+' ('+cnt+'x'+elemSz+')');
        emitLn('push '+nextStaticBase);
        emitLn('set '+nm);
        nextStaticBase+=elemSz*cnt;
      }
      while(pos<len&&peek()!==';')pos++;pos++;return;
    }
    if(peek()==='='){pos++;skipAll();
      // check for ternary
      let savedPos=pos;
      // parse the expression
      emitExpr();
      skipAll();
      if(peek()==='?'){
        // ternary: the condition is on stack
        pos++;skipAll();
        emitLn('if');
        emitExpr();
        if(isGlobal(nm))emitGlobalSet(nm);else emitLn('set '+nm);
        expect(':');skipAll();
        emitLn('else');
        emitExpr();
        if(isGlobal(nm))emitGlobalSet(nm);else emitLn('set '+nm);
        emitLn('end');
      }else{
        coerce(vtype(nm));
        if(isGlobal(nm))emitGlobalSet(nm);else emitLn('set '+nm);
      }
      expect(';');return;
    }
    expect(';');return;
  }
  // assignment
  if(ch==='='){pos++;emitExpr();skipAll();
    if(peek()==='?'){pos++;emitLn('if');emitExpr();if(isGlobal(w))emitGlobalSet(w);else emitLn('set '+w);expect(':');emitLn('else');emitExpr();if(isGlobal(w))emitGlobalSet(w);else emitLn('set '+w);emitLn('end');}
    else{coerce(vtype(w));if(isGlobal(w))emitGlobalSet(w);else emitLn('set '+w);}
    expect(';');return;}
  if(ch==='+'&&src[pos+1]==='='){pos+=2;emitFlag('@compound',w+' += ...');let g=isGlobal(w);if(g)emitGlobalGet(w);else (staticArrays[w]?emitLn('push '+staticArrays[w].base+' // @struct-local-base'):emitLn('get '+w));emitExpr();coerce(vtype(w));emitLn(typedOp(w,'add'));if(g)emitGlobalSet(w);else emitLn('set '+w);expect(';');return;}
  if(ch==='-'&&src[pos+1]==='='){pos+=2;emitFlag('@compound',w+' -= ...');let g=isGlobal(w);if(g)emitGlobalGet(w);else (staticArrays[w]?emitLn('push '+staticArrays[w].base+' // @struct-local-base'):emitLn('get '+w));emitExpr();coerce(vtype(w));emitLn(typedOp(w,'sub'));if(g)emitGlobalSet(w);else emitLn('set '+w);expect(';');return;}
  if(ch==='*'&&src[pos+1]==='='){pos+=2;emitFlag('@compound',w+' *= ...');let g=isGlobal(w);if(g)emitGlobalGet(w);else (staticArrays[w]?emitLn('push '+staticArrays[w].base+' // @struct-local-base'):emitLn('get '+w));emitExpr();coerce(vtype(w));emitLn(typedOp(w,'mul'));if(g)emitGlobalSet(w);else emitLn('set '+w);expect(';');return;}
  if(ch==='/'&&src[pos+1]==='='){pos+=2;emitFlag('@compound',w+' /= ...');let g=isGlobal(w);if(g)emitGlobalGet(w);else (staticArrays[w]?emitLn('push '+staticArrays[w].base+' // @struct-local-base'):emitLn('get '+w));emitExpr();coerce(vtype(w));emitLn(typedOp(w,'div'));if(g)emitGlobalSet(w);else emitLn('set '+w);expect(';');return;}
  if(ch==='+'&&src[pos+1]==='+'){pos+=2;let g=isGlobal(w);if(g){emitGlobalGet(w);emitLn('push 1');emitLn('add');emitGlobalSet(w);}else emitLn('get '+w+' push 1 add set '+w);expect(';');return;}
  if(ch==='-'&&src[pos+1]==='-'){pos+=2;let g=isGlobal(w);if(g){emitGlobalGet(w);emitLn('push 1');emitLn('sub');emitGlobalSet(w);}else emitLn('get '+w+' push 1 sub set '+w);expect(';');return;}
  if(ch==='^'&&src[pos+1]==='='){pos+=2;let g=isGlobal(w);if(g)emitGlobalGet(w);else (staticArrays[w]?emitLn('push '+staticArrays[w].base+' // @struct-local-base'):emitLn('get '+w));emitExpr();emitLn('xor');if(g)emitGlobalSet(w);else emitLn('set '+w);expect(';');return;}
  if(ch==='|'&&src[pos+1]==='='){pos+=2;let g=isGlobal(w);if(g)emitGlobalGet(w);else (staticArrays[w]?emitLn('push '+staticArrays[w].base+' // @struct-local-base'):emitLn('get '+w));emitExpr();emitLn('or');if(g)emitGlobalSet(w);else emitLn('set '+w);expect(';');return;}
  if(ch==='&'&&src[pos+1]==='='&&src[pos+2]!=='='){pos+=2;let g=isGlobal(w);if(g)emitGlobalGet(w);else (staticArrays[w]?emitLn('push '+staticArrays[w].base+' // @struct-local-base'):emitLn('get '+w));emitExpr();emitLn('and');if(g)emitGlobalSet(w);else emitLn('set '+w);expect(';');return;}
  if(ch==='<'&&src[pos+1]==='<'&&src[pos+2]==='='){pos+=3;let g=isGlobal(w);if(g)emitGlobalGet(w);else (staticArrays[w]?emitLn('push '+staticArrays[w].base+' // @struct-local-base'):emitLn('get '+w));emitExpr();emitLn('shl');if(g)emitGlobalSet(w);else emitLn('set '+w);expect(';');return;}
  if(ch==='>'&&src[pos+1]==='>'&&src[pos+2]==='='){pos+=3;let g=isGlobal(w);if(g)emitGlobalGet(w);else (staticArrays[w]?emitLn('push '+staticArrays[w].base+' // @struct-local-base'):emitLn('get '+w));emitExpr();emitLn('shr');if(g)emitGlobalSet(w);else emitLn('set '+w);expect(';');return;}
  if(ch==='%'&&src[pos+1]==='='){pos+=2;let g=isGlobal(w);if(g)emitGlobalGet(w);else (staticArrays[w]?emitLn('push '+staticArrays[w].base+' // @struct-local-base'):emitLn('get '+w));emitExpr();emitLn('mod');if(g)emitGlobalSet(w);else emitLn('set '+w);expect(';');return;}
  // function call as statement
  if(ch==='('){pos++;skipAll();let argIdx2=0;let fpt2=funcParamTypes[w];if(peek()!==')'){do{emitExpr();if(fpt2&&fpt2[argIdx2]){coerce(fpt2[argIdx2]);}argIdx2++;skipAll();if(peek()===',')pos++;else break;}while(true);}expect(')');if(localVarTypes[w]||paramVarTypes[w]||isGlobal(w)){emitFlag('@calli',w);if(isGlobal(w))emitGlobalGet(w);else (staticArrays[w]?emitLn('push '+staticArrays[w].base+' // @struct-local-base'):emitLn('get '+w));emitLn('calli');currentFuncHasCalls=true;}else{emitFlag('@call',w);emitLn('call '+w);currentFuncHasCalls=true;}while(pendingSpills.length){let ps=pendingSpills.pop();emitLn('// @spill-writeback '+ps.name);emitLn('push '+ps.addr);emitLn(ps.type==='f64'?'dload':(ps.type==='f32'?'fload':'load'));emitLn('set '+ps.name);}
    // Drop return value when call is used as statement (not expression)
    // We don't always know, but for non-void C functions, the return value must be dropped
    // Heuristic: if the function name doesn't start with host_ and isn't known void, drop
    {let frt=funcRetTypes[w];if(frt&&frt!=='none'){emitLn('drop');}}
    expect(';');return;}
  // struct->field assignment: e->x = expr;
  if(ch==='-'&&pos+1<len&&src[pos+1]==='>'){
    pos+=2;let f=readIdent();skipAll();
    if(peek()==='='){pos++;
      if(isConst(w))emitLn('push '+w);else if(isGlobal(w))emitGlobalGet(w);else (staticArrays[w]?emitLn('push '+staticArrays[w].base+' // @struct-local-base'):emitLn('get '+w));
      let em=false;
      for(let sn in structDefs){if(structDefs[sn].fields[f]){let fi=structDefs[sn].fields[f];emitFieldOffset(fi.offset);emitExpr();coerce(fi.type);typedStore(fi.type);em=true;break;}}
      if(!em){emitLn('// ->'+f+' = ???');emitExpr();emitLn('store');}
      expect(';');return;
    }
    if(peek()==='+'&&src[pos+1]==='='){pos+=2;
      if(isConst(w))emitLn('push '+w);else if(isGlobal(w))emitGlobalGet(w);else (staticArrays[w]?emitLn('push '+staticArrays[w].base+' // @struct-local-base'):emitLn('get '+w));
      for(let sn in structDefs){if(structDefs[sn].fields[f]){let fi=structDefs[sn].fields[f];
        emitFieldOffset(fi.offset);
        emitLn('set _addr');
        emitLn('get _addr');
        typedLoad(fi.type);
        emitExpr();
        emitLn(fi.type==='f32'?'fadd':'add');
        emitLn('set '+(fi.type==='f32'?'_valf':'_val'));
        emitLn('get _addr');
        emitLn('get '+(fi.type==='f32'?'_valf':'_val'));
        typedStore(fi.type);
        break;}}
      expect(';');return;
    }
    // handle -= *= /= on struct fields
    if((peek()==='-'||peek()==='*'||peek()==='/')&&src[pos+1]==='='){
      let cop=peek();pos+=2;
      if(isConst(w))emitLn('push '+w);else if(isGlobal(w))emitGlobalGet(w);else (staticArrays[w]?emitLn('push '+staticArrays[w].base+' // @struct-local-base'):emitLn('get '+w));
      for(let sn in structDefs){if(structDefs[sn].fields[f]){let fi=structDefs[sn].fields[f];
        let fops={'*':fi.type==='f32'?'fmul':'mul','-':fi.type==='f32'?'fsub':'sub','/':fi.type==='f32'?'fdiv':'div'};
        emitFieldOffset(fi.offset);
        emitLn('set _addr');
        emitLn('get _addr');
        typedLoad(fi.type);
        emitExpr();
        emitLn(fops[cop]);
        emitLn('set '+(fi.type==='f32'?'_valf':'_val'));
        emitLn('get _addr');
        emitLn('get '+(fi.type==='f32'?'_valf':'_val'));
        typedStore(fi.type);
        break;}}
      expect(';');return;
    }
    // Handle ->field++ and ->field-- as statement
    if((peek()==='+'&&src[pos+1]==='+')||(peek()==='-'&&src[pos+1]==='-')){
      let isInc4=peek()==='+';pos+=2;
      if(isConst(w))emitLn('push '+w);else if(isGlobal(w))emitGlobalGet(w);else (staticArrays[w]?emitLn('push '+staticArrays[w].base+' // @struct-local-base'):emitLn('get '+w));
      for(let sn in structDefs){if(structDefs[sn].fields[f]){let fi=structDefs[sn].fields[f];
        emitFieldOffset(fi.offset);
        emitLn('set _addr');
        emitLn('get _addr');
        typedLoad(fi.type);
        emitLn('push 1');emitLn(isInc4?'add':'sub');
        emitLn('set '+(fi.type==='f32'?'_valf':'_val'));
        emitLn('get _addr');
        emitLn('get '+(fi.type==='f32'?'_valf':'_val'));
        typedStore(fi.type);
        break;}}
      expect(';');return;
    }
  }
  // array element assignment: arr[i] = expr or arr[i].field = expr
  // OR bare field write: w.f = v / w->f = v (struct regions, pointer locals, globals)
  if(ch==='['||((ch==='.'&&/[a-zA-Z_]/.test(src[pos+1]||''))||(ch==='-'&&pos+1<len&&src[pos+1]==='>'))){
   if(ch==='['){
    pos++;
    let arr=staticArrays[w];
    if(arr){emitLn('push '+arr.base);emitExpr();coerceIdx();emitLn('push '+arr.elemSize);emitLn('mul');emitLn('add');pendW=arr.elemSize;}
    else{if(isConst(w))emitLn('push '+w);else if(isGlobal(w))emitGlobalGet(w);else (staticArrays[w]?emitLn('push '+staticArrays[w].base+' // @struct-local-base'):emitLn('get '+w));emitExpr();coerceIdx();let _ps=pointeeSize[w]||4;emitLn('push '+_ps);emitLn('mul');emitLn('add');if(_ps===1)pendW=1;else if(_ps===2)pendW=2;}
    expect(']');skipAll();
    // Handle 2D array: arr[y][x] = expr
    if(peek()==='['){
      pos++;
      emitExpr();
      emitLn('push 4');
      emitLn('mul');
      emitLn('add');
      expect(']');skipAll();
    }
   } else {
     if(staticArrays[w])emitLn('push '+staticArrays[w].base+' // @struct-local-base');
     else if(isGlobal(w))emitGlobalGet(w);
     else emitLn('get '+w);
   }
    // check ->field or .field — iterative chain for arbitrary depth
    if((peek()==='-'&&pos+1<len&&src[pos+1]==='>')||(peek()==='.')){
      // Iterative field chain: keep consuming .field and [idx] until we hit = or ++ or +=
      let curType = 'i32';
      let chainDone = false;
      while(!chainDone && ((peek()==='.'&&/[a-zA-Z_]/.test(src[pos+1]||''))||(peek()==='-'&&pos+1<len&&src[pos+1]==='>'))){
        if(peek()==='-')pos+=2;else pos++;
        let f=readIdent();skipAll();
        let fieldFound=false;
        for(let sn in structDefs){if(structDefs[sn].fields[f]){let fi=structDefs[sn].fields[f];
          emitFieldOffset(fi.offset);
          curType = fi.type;
          // If field is inline array, check for [idx]
          if(fi.arrCount>1&&peek()==='['){pos++;emitExpr();coerceIdx();emitLn('push '+fi.elemSize);emitLn('mul');emitLn('add');pendW=fi.elemSize;expect(']');skipAll();curType='i32';}
          // If field is inline struct (elemSize>4, not array), check for more chaining
          else if(fi.elemSize>4&&fi.arrCount===1){/* continue loop to next .field */}
          else {
            // Leaf field — check for assignment/compound/postfix/shift/field[idx]
            if(peek()==='='){pos++;emitExpr();coerce(fi.type);typedStore(fi.type);expect(';');return;}
            if((peek()==='+'||peek()==='-'||peek()==='*'||peek()==='/'||peek()==='|'||peek()==='&'||peek()==='^')&&src[pos+1]==='='){
              let cop2=peek();pos+=2;
              emitLn('set _addr');emitLn('get _addr');typedLoad(fi.type);emitExpr();
              let ops2={'+':'add','-':'sub','*':'mul','/':'div','|':'or','&':'and','^':'xor'};
              emitLn(fi.type==='f64'?'d'+ops2[cop2]:(fi.type==='f32'?'f'+ops2[cop2]:ops2[cop2]));
              emitLn('set '+(fi.type==='f32'?'_valf':'_val'));
              emitLn('get _addr');emitLn('get '+(fi.type==='f32'?'_valf':'_val'));
              typedStore(fi.type);expect(';');return;}
            if((peek()==='<'||peek()==='>')&&src[pos+1]===peek()&&src[pos+2]==='='){
              let cop3=peek()==='<'?'shl':'shr';pos+=3;
              emitLn('set _addr');emitLn('get _addr');typedLoad(fi.type);emitExpr();emitLn(cop3);
              emitLn('set _val');emitLn('get _addr');emitLn('get _val');typedStore(fi.type);
              expect(';');return;}
            if((peek()==='+'&&src[pos+1]==='+')||(peek()==='-'&&src[pos+1]==='-')){
              let isInc=peek()==='+';pos+=2;
              emitLn('set _addr');emitLn('get _addr');typedLoad(fi.type);
              if(fi.type==='f32'){emitLn('pushf 1');emitLn(isInc?'fadd':'fsub');}
              else{emitLn('push 1');emitLn(isInc?'add':'sub');}
              emitLn('set '+(fi.type==='f32'?'_valf':'_val'));
              emitLn('get _addr');emitLn('get '+(fi.type==='f32'?'_valf':'_val'));
              typedStore(fi.type);expect(';');return;}
            // Handle field[idx] — inline array or pointer
            if(peek()==='['){pos++;
              if(fi.arrCount>1){
                // Inline array: index directly
                emitExpr();coerceIdx();emitLn('push '+fi.elemSize);emitLn('mul');emitLn('add');pendW=fi.elemSize;expect(']');skipAll();
                // Check for sub-field
                if((peek()==='.'&&/[a-zA-Z_]/.test(src[pos+1]||''))||(peek()==='-'&&pos+1<len&&src[pos+1]==='>')){
                  // Continue the outer while loop for more field chaining
                  continue;
                }
                if(peek()==='='){let _sw8=pendW;pendW=4;pos++;emitExpr();let _et8=getET();pendW=_sw8;if(_et8==='f32')emitLn('fstore');else wStore();expect(';');return;}
                chainDone=true;
              } else {
                // Pointer field: load pointer, then index
                typedLoad(fi.type);
                emitExpr();coerceIdx();emitLn('push 4');emitLn('mul');emitLn('add');expect(']');skipAll();
                if(peek()==='='){let _sw8=pendW;pendW=4;pos++;emitExpr();let _et8=getET();pendW=_sw8;if(_et8==='f32')emitLn('fstore');else wStore();expect(';');return;}
                chainDone=true;
              }
            } else {
              chainDone=true;
            }
          }
          fieldFound=true;break;}}
        if(!fieldFound){chainDone=true;}
      }
      // If we fell through: check for final assignment on computed address
      if(peek()==='='){let _sw9=pendW;pendW=4;pos++;emitExpr();let et=getET();pendW=_sw9;if(et==='f32')emitLn('fstore');else if(et==='f64')emitLn('dstore');else wStore();expect(';');return;}
      // Compound assignment on chained field
      if((peek()==='+'||peek()==='-'||peek()==='*'||peek()==='/'||peek()==='|'||peek()==='&'||peek()==='^')&&src[pos+1]==='='){
        let cop5=peek();pos+=2;
        let ops5={'+':'add','-':'sub','*':'mul','/':'div','|':'or','&':'and','^':'xor'};
        emitLn('set _addr');emitLn('get _addr');emitLn('load');emitExpr();emitLn(ops5[cop5]);
        emitLn('set _val');emitLn('get _addr');emitLn('get _val');emitLn('store');expect(';');return;}
      if((peek()==='<'||peek()==='>')&&src[pos+1]===peek()&&src[pos+2]==='='){
        let cop6=peek()==='<'?'shl':'shr';pos+=3;
        emitLn('set _addr');emitLn('get _addr');emitLn('load');emitExpr();emitLn(cop6);
        emitLn('set _val');emitLn('get _addr');emitLn('get _val');emitLn('store');expect(';');return;}
      expect(';');return;
    }
    if(peek()==='='){let _sw8=pendW;pendW=4;pos++;emitExpr();let _et8=getET();pendW=_sw8;if(_et8==='f32')emitLn('fstore');else wStore();expect(';');return;}
    // Compound assignment on array element: arr[i] += expr, arr[i] -= expr, etc.
    if((peek()==='+'||peek()==='-'||peek()==='*'||peek()==='/'||peek()==='|'||peek()==='&'||peek()==='^')&&src[pos+1]==='='){
      let cop=peek();pos+=2;
      let ops={'+':'add','-':'sub','*':'mul','/':'div','|':'or','&':'and','^':'xor'};
      emitLn('set _addr');
      emitLn('get _addr');
      emitLn('load');
      emitExpr();
      emitLn(ops[cop]);
      emitLn('set _val');
      emitLn('get _addr');
      emitLn('get _val');
      emitLn('store');
      expect(';');return;
    }
    if((peek()==='<'&&src[pos+1]==='<'&&src[pos+2]==='=')||(peek()==='>'&&src[pos+1]==='>'&&src[pos+2]==='=')){
      let cop=peek()==='<'?'shl':'shr';pos+=3;
      emitLn('set _addr');emitLn('get _addr');emitLn('load');emitExpr();emitLn(cop);
      emitLn('set _val');emitLn('get _addr');emitLn('get _val');emitLn('store');expect(';');return;
    }
    // Postfix ++ and -- on array elements: arr[i]++, arr[i]--
    if((peek()==='+'&&src[pos+1]==='+')||(peek()==='-'&&src[pos+1]==='-')){
      let isInc=peek()==='+';pos+=2;
      emitLn('set _addr');emitLn('get _addr');emitLn('load');
      emitLn('push 1');emitLn(isInc?'add':'sub');
      emitLn('set _val');emitLn('get _addr');emitLn('get _val');emitLn('store');
      expect(';');return;
    }
    expect(';');return;
  }
  while(pos<len&&peek()!==';')pos++;if(peek()===';')pos++;
}

// Pre-scan constants first (needed for array sizes)
for(let ci=0;ci<len;ci++){if(src[ci]==='#'){let cj=ci+1;while(cj<len&&' \t'.includes(src[cj]))cj++;let cdir='';while(cj<len&&/[a-zA-Z]/.test(src[cj]))cdir+=src[cj++];if(cdir==='define'){while(cj<len&&' \t'.includes(src[cj]))cj++;let cnm='';while(cj<len&&/[a-zA-Z0-9_]/.test(src[cj]))cnm+=src[cj++];while(cj<len&&' \t'.includes(src[cj]))cj++;if(src[cj]==='('){let cd=1,cexpr='';cj++;while(cj<len&&cd>0){if(src[cj]==='(')cd++;if(src[cj]===')'){cd--;if(cd===0)break;}cexpr+=src[cj++];}cj++;let cr=cexpr;for(let ck in constants)cr=cr.replace(new RegExp('\\b'+ck+'\\b','g'),constants[ck]);try{constants[cnm]=eval(cr);}catch(e){}}else if(/[0-9x\-]/.test(src[cj])){let cneg=false;if(src[cj]==='-'){cneg=true;cj++;}let cv=0,cisF=false;if(src[cj]==='0'&&(src[cj+1]==='x'||src[cj+1]==='X')){cj+=2;while(cj<len&&/[0-9a-fA-F]/.test(src[cj])){cv=cv*16+parseInt(src[cj],16);cj++;}}else{while(cj<len&&/[0-9]/.test(src[cj])){cv=cv*10+(src.charCodeAt(cj)-48);cj++;}if(cj<len&&src[cj]==='.'){cisF=true;cj++;let cf=0,cd2=1;while(cj<len&&/[0-9]/.test(src[cj])){cf=cf*10+(src.charCodeAt(cj)-48);cd2*=10;cj++;}cv+=cf/cd2;}}if(cj<len&&(src[cj]==='f'||src[cj]==='F')){cisF=true;cj++;}constants[cnm]=cneg?-cv:cv;if(cisF)floatConsts[cnm]=true;}}while(ci<len){if(src[ci]==='\n'){if(ci>0&&src[ci-1]==='\\'){ci++;continue;}break;}ci++;}}}

// Pre-scan typedef aliases (incl. function-pointer typedefs) -> typeAliases
{let ap=0;while(ap<len){
  if(src.substring(ap,ap+8)==='typedef '&&(ap===0||!/[a-zA-Z0-9_]/.test(src[ap-1]))){
    let tp=ap+8;
    // skip 'typedef struct/enum {...}' — handled elsewhere
    let peekw='';let pk=tp;while(pk<len&&/[a-zA-Z0-9_]/.test(src[pk]))peekw+=src[pk++];
    if(peekw==='struct'){ // no-brace form: typedef struct TAG ALIAS;
      let sp1=tp;let seg1='';while(sp1<len&&src[sp1]!==';'&&src[sp1]!=='{')seg1+=src[sp1++];
      if(src[sp1]===';'){let msa1=seg1.match(/^\s*struct\s+([A-Za-z_][A-Za-z0-9_]*)\s+\*?\s*([A-Za-z_][A-Za-z0-9_]*)\s*$/);
        if(msa1){typeAliases[msa1[2]]=1;globalThis.__structAliases=globalThis.__structAliases||[];globalThis.__structAliases.push({alias:msa1[2],tag:msa1[1]});}ap=sp1;}
    }
    if(peekw!=='struct'&&peekw!=='enum'&&peekw!=='union'){
      // find (*NAME)( form
      let seg='';let sp0=tp;while(sp0<len&&src[sp0]!==';')seg+=src[sp0++];
      let mfp=seg.match(/\(\s*\*\s*([A-Za-z_][A-Za-z0-9_]*)\s*\)\s*\(/);
      if(mfp){typeAliases[mfp[1]]=1;}
      else{let mw=seg.trim().split(/\s+|\*/).filter(x=>x);if(mw.length>=2){typeAliases[mw[mw.length-1]]=1;}}
      ap=sp0;
    }
  }
  ap++;
}}

// Pre-scan enums (moved before array capture; values must be final before data emission)
let __preEnumKeys=new Set(Object.keys(constants));
for(let ei=0;ei<len;ei++){if(src.substring(ei,ei+4)==='enum'){let ep=ei+4;while(ep<len&&' \t\n\r'.includes(src[ep]))ep++;if(src[ep]==='{' || /[a-zA-Z_]/.test(src[ep])){if(src[ep]!=='{'){while(ep<len&&/[a-zA-Z0-9_]/.test(src[ep]))ep++;while(ep<len&&' \t\n\r'.includes(src[ep]))ep++;}if(src[ep]==='{'){ep++;let ev=0;while(ep<len&&src[ep]!=='}'){while(ep<len&&' \t\n\r,'.includes(src[ep]))ep++;if(src[ep]==='}')break;if(src[ep]==='/'&&src[ep+1]==='/'){while(ep<len&&src[ep]!=='\n')ep++;continue;}if(src[ep]==='/'&&src[ep+1]==='*'){ep+=2;while(ep<len-1&&!(src[ep]==='*'&&src[ep+1]==='/'))ep++;ep+=2;continue;}let en='';while(ep<len&&/[a-zA-Z0-9_]/.test(src[ep]))en+=src[ep++];while(ep<len&&' \t\n\r'.includes(src[ep]))ep++;if(src[ep]==='='){ep++;let ex='';let dE=0;while(ep<len&&((src[ep]!==','&&src[ep]!=='}')||dE>0)){if(src[ep]==='(')dE++;if(src[ep]===')')dE--;ex+=src[ep++];}try{ev=Function('"use strict";return('+ex.replace(/[^0-9+*\/()<>xX\-\sA-Fa-f]/g,'')+')|0')();}catch(e){}}if(en){constants[en]=ev;ev++;}else if(src[ep]!==','&&src[ep]!=='}'){ep++;}while(ep<len&&' \t\n\r'.includes(src[ep]))ep++;if(src[ep]===',')ep++;}while(ep<len&&' \t\n\r'.includes(src[ep]))ep++;if(src[ep]==='}')ep++;while(ep<len&&' \t\n\r'.includes(src[ep]))ep++;{let etn='';while(ep<len&&/[a-zA-Z0-9_]/.test(src[ep]))etn+=src[ep++];if(etn)typeAliases[etn]=1;}}}}}
globalThis.__enumConsts=Object.keys(constants).filter(k=>!__preEnumKeys.has(k));

// Pre-scan structs
let sp2=0;while(sp2<len){
 let _bareTag='';
 let _isTd=src.substring(sp2,sp2+7)==='typedef';
 let _sOff=0;
 if((sp2===0||src[sp2-1]==='\n')&&src.substring(sp2,sp2+7)==='static '){let z=sp2+7;while(z<len&&' \t'.includes(src[z]))z++;if(src.substring(z,z+6)==='struct')_sOff=z-sp2;}
 let _isBare=!_isTd&&((sp2===0||src[sp2-1]==='\n')&&src.substring(sp2,sp2+7)==='struct '||_sOff>0);
 if(_sOff>0)sp2+=_sOff; // reposition to 'struct' inside 'static struct'
 if(_isBare){let bq=sp2+7;while(bq<len&&' \t'.includes(src[bq]))bq++;let bn='';while(bq<len&&/[a-zA-Z0-9_]/.test(src[bq]))bn+=src[bq++];while(bq<len&&' \t\n\r'.includes(src[bq]))bq++;if(src[bq]==='{'&&bn)_bareTag=bn;else if(src[bq]==='{'&&!bn){_bareTag='__anon_'+bq;globalThis.__anonAt=globalThis.__anonAt||{};globalThis.__anonAt[bq]=_bareTag;}else _isBare=false;}
 if(_isTd||_isBare){let tp=sp2+(_isTd?7:0);if(_isTd){while(tp<len&&' \t\n\r'.includes(src[tp]))tp++;}
 if(_isBare||src.substring(tp,tp+6)==='struct'){if(!_isBare)tp+=6;while(tp<len&&src[tp]!=='{')tp++;tp++;let fields={},offset=0;globalThis.__bfA=false;while(tp<len&&src[tp]!=='}'){while(tp<len&&' \t\n\r'.includes(src[tp]))tp++;if(src[tp]==='}')break;if(src[tp]==='/'&&src[tp+1]==='*'){while(tp<len-1&&!(src[tp]==='*'&&src[tp+1]==='/'))tp++;tp+=2;continue;}if(src[tp]==='/'&&src[tp+1]==='/'){while(tp<len&&src[tp]!=='\n')tp++;continue;}let ft='';while(tp<len&&/[a-zA-Z0-9_]/.test(src[tp]))ft+=src[tp++];
        if(ft==='const'||ft==='unsigned'||ft==='signed'){while(tp<len&&' \t\n\r'.includes(src[tp]))tp++;ft='';while(tp<len&&/[a-zA-Z0-9_]/.test(src[tp]))ft+=src[tp++];}
        if(ft==='unsigned'||ft==='signed'){while(tp<len&&' \t\n\r'.includes(src[tp]))tp++;ft='';while(tp<len&&/[a-zA-Z0-9_]/.test(src[tp]))ft+=src[tp++];}
        if(ft==='union'||ft==='struct'){
          let sv7=tp;while(tp<len&&' \t\n\r'.includes(src[tp]))tp++;
          if(src[tp]==='{'){ // anonymous/inline union|struct: skip body, field = 4-byte slot
            let d8=0;do{if(src[tp]==='{')d8++;if(src[tp]==='}')d8--;tp++;}while(tp<len&&d8>0);
            ft='int';
          } else if(ft==='struct'){ft='';while(tp<len&&/[a-zA-Z0-9_]/.test(src[tp]))ft+=src[tp++];}
          else {tp=sv7;}
        }
        let ftype=(ft==='float')?'f32':(ft==='double')?'f64':'i32';
        let fieldElemSize=4;if(ft==='char')fieldElemSize=1;
        if(structDefs[ft])fieldElemSize=structDefs[ft].size;
        let isPtr=false;while(tp<len&&' \t\n\r'.includes(src[tp]))tp++;while(tp<len&&src[tp]==='*'){isPtr=true;tp++;}while(tp<len&&' \t\n\r'.includes(src[tp]))tp++;
        if(isPtr){ftype='i32';fieldElemSize=4;}
        // function-pointer field: ret (*name)(params); — 4-byte slot
        if(src[tp]==='('){tp++;while(tp<len&&(src[tp]==='*'||' \t\n\r'.includes(src[tp])))tp++;
          let fpn='';while(tp<len&&/[a-zA-Z0-9_]/.test(src[tp]))fpn+=src[tp++];
          while(tp<len&&src[tp]!==')')tp++;if(tp<len)tp++; // end of (*name)
          while(tp<len&&' \t\n\r'.includes(src[tp]))tp++;
          if(src[tp]==='('){let dp5=0;while(tp<len){let c5=src[tp++];if(c5==='(')dp5++;else if(c5===')'){dp5--;if(dp5===0)break;}}}
          if(fpn){fields[fpn]={offset:offset,type:'i32',elemSize:4,arrCount:1};offset+=4;}
          while(tp<len&&src[tp]!==';'&&src[tp]!=='}')tp++;
        }
        while(tp<len&&src[tp]!==';'){while(tp<len&&' \t\n\r,*'.includes(src[tp]))tp++;if(src[tp]===';')break;let fn='';while(tp<len&&/[a-zA-Z0-9_]/.test(src[tp]))fn+=src[tp++];if(fn){
            let arrCount=1;
            while(tp<len&&src[tp]==='['){tp++;let asz='';while(tp<len&&src[tp]!==']')asz+=src[tp++];if(tp<len)tp++;let ac=constants[asz.trim()]||parseInt(asz)||1;arrCount*=ac;}
            {let bfw=0;{let bq2=tp;while(bq2<len&&' \t'.includes(src[bq2]))bq2++;if(src[bq2]===':'){bq2++;while(bq2<len&&' \t'.includes(src[bq2]))bq2++;let ds='';while(bq2<len&&/[0-9]/.test(src[bq2]))ds+=src[bq2++];bfw=parseInt(ds)||1;tp=bq2;}}if(bfw>0){let ub=Math.min(fieldElemSize,4)*8;if(!globalThis.__bfA||globalThis.__bfB+bfw>ub||globalThis.__bfS!==fieldElemSize){let al=Math.min(fieldElemSize,4);offset=(offset+al-1)&~(al-1);globalThis.__bfA=true;globalThis.__bfB=0;globalThis.__bfS=fieldElemSize;globalThis.__bfO=offset;offset+=Math.min(fieldElemSize,4);}fields[fn]={offset:globalThis.__bfO,type:ftype,elemSize:fieldElemSize,arrCount:1,bit:globalThis.__bfB,bitw:bfw};globalThis.__bfB+=bfw;}else{globalThis.__bfA=false;let al=Math.min(fieldElemSize,4);offset=(offset+al-1)&~(al-1);fields[fn]={offset:offset,type:ftype,elemSize:fieldElemSize,arrCount:arrCount};offset+=fieldElemSize*arrCount;}}}while(tp<len&&' \t\n\r'.includes(src[tp]))tp++;if(src[tp]===',')tp++;}if(src[tp]===';')tp++;}if(src[tp]==='}')tp++;while(tp<len&&' \t\n\r'.includes(src[tp]))tp++;let sname='';while(tp<len&&/[a-zA-Z0-9_]/.test(src[tp]))sname+=src[tp++];offset=(offset+3)&~3;if(_bareTag&&!sname)sname=_bareTag;if(sname)structDefs[sname]={fields:fields,size:offset};if(_bareTag&&sname!==_bareTag)structDefs[_bareTag]=structDefs[sname];}}sp2++;}
// link forward struct aliases: typedef struct TAG ALIAS;
if(globalThis.__structAliases)for(let sa of globalThis.__structAliases){if(structDefs[sa.tag]&&!structDefs[sa.alias])structDefs[sa.alias]=structDefs[sa.tag];}

// Pre-scan enums (needed for array sizes and constants)
// (enum scan moved earlier)

// Pre-scan ALL function signatures to populate funcRetTypes (needed for drop insertion)
for(let fi=0;fi<len;fi++){
  // Skip comments
  if(src[fi]==='/'&&src[fi+1]==='/'){while(fi<len&&src[fi]!=='\n')fi++;continue;}
  if(src[fi]==='/'&&src[fi+1]==='*'){fi+=2;while(fi<len-1&&!(src[fi]==='*'&&src[fi+1]==='/'))fi++;fi+=2;continue;}
  if(!/[a-zA-Z_]/.test(src[fi]))continue;
  let wp=fi,fw='';while(wp<len&&/[a-zA-Z0-9_]/.test(src[wp]))fw+=src[wp++];
  if(fw==='extern'){
    // extern type name(...); — collect return type AND param types
    while(wp<len&&' \t\n\r'.includes(src[wp]))wp++;
    let ert='';while(wp<len&&/[a-zA-Z0-9_]/.test(src[wp]))ert+=src[wp++];
    if(ert==='unsigned'||ert==='signed'||ert==='long'){while(wp<len&&' \t\n\r'.includes(src[wp]))wp++;let ert2='';while(wp<len&&/[a-zA-Z0-9_]/.test(src[wp]))ert2+=src[wp++];ert=ert2||'int';}
    let eRetType=(ert==='void'?'none':(isFloatType(ert)?'f32':(ert==='double'?'f64':'i32')));
    while(wp<len&&' \t\n\r*'.includes(src[wp]))wp++;
    let eName='';while(wp<len&&/[a-zA-Z0-9_]/.test(src[wp]))eName+=src[wp++];
    // Parse param types — but only if '(' comes before ';' (else: extern VARIABLE)
    {let semiCheck=wp;while(semiCheck<len&&src[semiCheck]!=='('&&src[semiCheck]!==';'&&src[semiCheck]!=='[')semiCheck++;
     if(src[semiCheck]!=='('){continue;}}
    if(eName&&!HOST_RETURNS[eName])funcRetTypes[eName]=eRetType;
    while(wp<len&&src[wp]!=='(')wp++;
    if(wp<len){wp++;let ptypes=[];
      while(wp<len&&src[wp]!==')'){
        while(wp<len&&' \t\n\r'.includes(src[wp]))wp++;
        if(src[wp]===')') break;
        if(src[wp]==='.'){while(wp<len&&src[wp]!==')')wp++;break;}
        while(wp<len&&' \t\n\r'.includes(src[wp]))wp++;if(src[wp]==='('){let d7=0;do{if(src[wp]==='(')d7++;if(src[wp]===')')d7--;wp++;}while(wp<len&&d7>0);while(wp<len&&' \t\n\r'.includes(src[wp]))wp++;if(src[wp]==='('){d7=0;do{if(src[wp]==='(')d7++;if(src[wp]===')')d7--;wp++;}while(wp<len&&d7>0);}ptypes.push('i32');continue;}
        let pt='';while(wp<len&&/[a-zA-Z0-9_]/.test(src[wp]))pt+=src[wp++];
        if(pt===''&&src[wp]==='.'){while(wp<len&&src[wp]!==')')wp++;break;}
        if(pt==='void'){while(wp<len&&' \t\n\r'.includes(src[wp]))wp++;if(src[wp]==='*'){pt='int';wp++;}else break;}
        if(pt==='const'){while(wp<len&&' \t\n\r'.includes(src[wp]))wp++;pt='';while(wp<len&&/[a-zA-Z0-9_]/.test(src[wp]))pt+=src[wp++];}
        if(pt==='unsigned'||pt==='signed'||pt==='long'||pt==='short'){while(wp<len&&' \t\n\r'.includes(src[wp]))wp++;let pt2='';while(wp<len&&/[a-zA-Z0-9_]/.test(src[wp]))pt2+=src[wp++];pt=pt2||'int';}
        let ptype=(pt==='double')?'f64':(isFloatType(pt)?'f32':'i32');
        while(wp<len&&' \t\n\r*'.includes(src[wp]))wp++;
        // skip param name
        while(wp<len&&/[a-zA-Z0-9_]/.test(src[wp]))wp++;
        while(wp<len&&' \t\n\r'.includes(src[wp]))wp++;
        // skip array brackets
        while(wp<len&&src[wp]==='['){while(wp<len&&src[wp]!==']')wp++;wp++;}
        ptypes.push(ptype);
        if(src[wp]===',')wp++;
      }
      if(eName&&ptypes.length)funcParamTypes[eName]=ptypes;
    }
    fi=wp;continue;
  }
  let isStatic=false;
  if(fw==='static'){isStatic=true;while(wp<len&&' \t\n\r'.includes(src[wp]))wp++;fw='';while(wp<len&&/[a-zA-Z0-9_]/.test(src[wp]))fw+=src[wp++];}
  if(fw==='const'){while(wp<len&&' \t\n\r'.includes(src[wp]))wp++;fw='';while(wp<len&&/[a-zA-Z0-9_]/.test(src[wp]))fw+=src[wp++];}
  if(fw==='unsigned'||fw==='signed'||fw==='long'||fw==='short'){while(wp<len&&' \t\n\r'.includes(src[wp]))wp++;let fw2='';while(wp<len&&/[a-zA-Z0-9_]/.test(src[wp]))fw2+=src[wp++];if(isType(fw2))fw=fw2;else fw='int';}
  if(isType(fw)){
    let retType=isFloatType(fw)?'f32':(fw==='void'?'none':'i32');
    if(fw==='double')retType='f64';
    while(wp<len&&' \t\n\r*'.includes(src[wp]))wp++;
    let fname='';while(wp<len&&/[a-zA-Z0-9_]/.test(src[wp]))fname+=src[wp++];
    while(wp<len&&' \t\n\r'.includes(src[wp]))wp++;
    if(src[wp]==='('&&fname){
      if(!funcRetTypes[fname])funcRetTypes[fname]=retType;
      // Also collect param types for internal functions
      if(!funcParamTypes[fname]){
        let wp2=wp+1;let ptypes2=[];
        while(wp2<len&&src[wp2]!==')'){
          while(wp2<len&&' \t\n\r'.includes(src[wp2]))wp2++;
          if(src[wp2]===')') break;
          let pt='';while(wp2<len&&/[a-zA-Z0-9_]/.test(src[wp2]))pt+=src[wp2++];
          if(pt===''&&src[wp2]==='.'){while(wp2<len&&src[wp2]!==')')wp2++;break;}
          while(wp2<len&&' \t\n\r'.includes(src[wp2]))wp2++;if(src[wp2]==='('){let d7=0;do{if(src[wp2]==='(')d7++;if(src[wp2]===')')d7--;wp2++;}while(wp2<len&&d7>0);while(wp2<len&&' \t\n\r'.includes(src[wp2]))wp2++;if(src[wp2]==='('){d7=0;do{if(src[wp2]==='(')d7++;if(src[wp2]===')')d7--;wp2++;}while(wp2<len&&d7>0);}ptypes2.push('i32');continue;}
          if(pt==='void'){while(wp2<len&&' \t\n\r'.includes(src[wp2]))wp2++;if(src[wp2]==='*'){pt='int';wp2++;}else break;}
          if(pt==='const'){while(wp2<len&&' \t\n\r'.includes(src[wp2]))wp2++;pt='';while(wp2<len&&/[a-zA-Z0-9_]/.test(src[wp2]))pt+=src[wp2++];}
          if(pt==='unsigned'||pt==='signed'||pt==='long'||pt==='short'){while(wp2<len&&' \t\n\r'.includes(src[wp2]))wp2++;let pt3='';while(wp2<len&&/[a-zA-Z0-9_]/.test(src[wp2]))pt3+=src[wp2++];pt=pt3||'int';}
          let ptype2=(pt==='double')?'f64':(isFloatType(pt)?'f32':'i32');
          while(wp2<len&&' \t\n\r'.includes(src[wp2]))wp2++;
          if(wp2<len&&src[wp2]==='*'){ptype2='i32';while(wp2<len&&src[wp2]==='*')wp2++;}
          while(wp2<len&&' \t\n\r'.includes(src[wp2]))wp2++;
          while(wp2<len&&/[a-zA-Z0-9_]/.test(src[wp2]))wp2++;
          while(wp2<len&&' \t\n\r'.includes(src[wp2]))wp2++;
          while(wp2<len&&src[wp2]==='['){while(wp2<len&&src[wp2]!==']')wp2++;wp2++;}
          ptypes2.push(ptype2);
          if(src[wp2]===',')wp2++;
        }
        if(ptypes2.length)funcParamTypes[fname]=ptypes2;
      }
    }
  }
  fi=wp>fi?wp:fi+1;
}
// Pre-scan static arrays
let sp3=0;while(sp3<len){
  let _isStatic=src.substring(sp3,sp3+6)==='static';
  let _isConst=(sp3===0||src[sp3-1]==='\n')&&src.substring(sp3,sp3+5)==='const';
  let _isTyped=false;
  if(!_isStatic&&!_isConst&&(sp3===0||src[sp3-1]==='\n')&&/[a-zA-Z_]/.test(src[sp3])){
    let q0=sp3,w0='';while(q0<len&&/[a-zA-Z0-9_]/.test(src[q0]))w0+=src[q0++];
    if(structDefs[w0]||typeAliases[w0]||['int','char','short','long','unsigned','byte','boolean','fixed_t'].includes(w0)){
      let q1=q0;while(q1<len&&' \t*'.includes(src[q1]))q1++;
      let w1='';while(q1<len&&/[a-zA-Z0-9_]/.test(src[q1]))w1+=src[q1++];
      while(q1<len&&' \t'.includes(src[q1]))q1++;
      if(w1&&src[q1]==='[')_isTyped=true;
    }
  }
  if(_isStatic||_isConst||_isTyped){
    let tp=sp3+(_isStatic?6:(_isConst?5:0));while(tp<len&&' \t\n\r'.includes(src[tp]))tp++;
    let tw='';while(tp<len&&/[a-zA-Z0-9_]/.test(src[tp]))tw+=src[tp++];
    // anonymous struct array: 'struct { ... } name[...]'
    if(tw==='struct'){let aq=tp;while(aq<len&&' \t\n\r'.includes(src[aq]))aq++;
      if(src[aq]==='{'){let synth=(globalThis.__anonAt||{})[aq];
        let d7=0;while(aq<len){let c7=src[aq++];if(c7==='{')d7++;else if(c7==='}'){d7--;if(d7===0)break;}}
        tp=aq;if(synth&&structDefs[synth]){tw=synth;}else{tw='int';}
      }}
    // consume qualifier chains: static const unsigned char x → type resolves to last type word
    while(tw==='const'||tw==='unsigned'||tw==='signed'){
      let sp=tp;while(tp<len&&' \t\n\r'.includes(src[tp]))tp++;
      let nw='';let np=tp;while(np<len&&/[a-zA-Z0-9_]/.test(src[np]))nw+=src[np++];
      if(tw==='const'&&nw){tw=nw;tp=np;continue;}
      if(nw==='char'||nw==='short'||nw==='int'||nw==='long'||nw==='const'||nw==='unsigned'||nw==='signed'||structDefs[nw]){tw=nw;tp=np;}
      else{tp=sp;if(tw==='unsigned'||tw==='signed')tw='int';break;}
    }
    // check if tw is a struct name or type
    let elemSize=4;
    if(structDefs[tw])elemSize=structDefs[tw].size;
    else if(tw==='char'||tw==='byte')elemSize=1;
    else if(tw==='short')elemSize=2;
    else if(tw==='int'||tw==='long'||tw==='unsigned')elemSize=4;
    else if(tw==='float')elemSize=4;
    let sawStar=false;while(tp<len&&' \t\n\r*'.includes(src[tp])){if(src[tp]==='*')sawStar=true;tp++;}
     if(sawStar)elemSize=4;
    let nm='';while(tp<len&&/[a-zA-Z0-9_]/.test(src[tp]))nm+=src[tp++];
    while(tp<len&&' \t\n\r'.includes(src[tp]))tp++;
    if(src[tp]==='['){
      tp++;let count='';while(tp<len&&src[tp]!==']')count+=src[tp++];
      let c=constants[count.trim()]||parseInt(count)||0;
      if(c===0&&count.trim()){let cx=count.replace(/[A-Za-z_][A-Za-z0-9_]*/g,mm=>constants[mm]!==undefined?String(constants[mm]):'0');
        try{c=Function('"use strict";return('+cx.replace(/[^0-9+*\/()<>|&^~%\-\s]/g,'')+')|0')();}catch(e){}}
      if(c===0){ // [] — infer from initializer
        let qp=tp+1;while(qp<len&&src[qp]!=='='&&src[qp]!==';')qp++;
        if(src[qp]==='='){while(qp<len&&src[qp]!=='{')qp++;qp++;let d3=1,commas=0,any=false,instr=false,opens=0,sinceComma=false;
          while(qp<len&&d3>0){let c3=src[qp++];
            if(instr){if(c3==='"'&&src[qp-2]!=='\\')instr=false;continue;}
            if(c3==='"'){instr=true;any=true;sinceComma=true;continue;}
            if(c3==='{'){if(d3===1)opens++;d3++;sinceComma=true;}
            else if(c3==='}')d3--;
            else if(c3===','&&d3===1){if(sinceComma)commas++;sinceComma=false;}
            else if(!/\s/.test(c3)){any=true;sinceComma=true;}}
          if(opens>0)c=opens;else if(any)c=commas+(sinceComma?1:0);}
      }
      if(nm&&c>0){
        // Check for 2D array: [N][M]
        tp++;while(tp<len&&' \t'.includes(src[tp]))tp++;
        if(tp<len&&src[tp]==='['){
          tp++;let count2='';while(tp<len&&src[tp]!==']')count2+=src[tp++];
          let c2=constants[count2.trim()]||parseInt(count2)||0;
          if(c2>0)c=c*c2; // total elements
        }
        staticArrays[nm]={base:nextStaticBase,elemSize:elemSize,count:c};
        nextStaticBase+=elemSize*c;
        // also register as constant
        constants[nm+'_BASE']=staticArrays[nm].base;
        constants[nm+'_SIZE']=elemSize;
        // capture initializer — struct-aware (Cas9 @data-origin)
        {let ip=tp;while(ip<len&&src[ip]!=='='&&src[ip]!==';')ip++;
         if(src[ip]==='='){while(ip<len&&src[ip]!=='{')ip++;ip++;
          let sd=structDefs[tw];
          let fieldsArr=sd?Object.keys(sd.fields).map(k=>sd.fields[k]).sort((a,b)=>a.offset-b.offset):null;
          let bytes=[];let dataFuncs=[];let dataStrs=[];
          let resolveVal=(v)=>{ // -> {n} or {fn:name} or {str:text}
            if(v[0]==='"'){let sv=v.slice(1,-1).replace(/\\n/g,'\n').replace(/\\t/g,'\t').replace(/\\"/g,'"');return {str:sv};}
            if(constants[v]!==undefined)return {n:constants[v]};
            if(/^-?\d+$/.test(v)||/^0x[0-9a-fA-F]+$/.test(v))return {n:parseInt(v)|0};
            if(funcRetTypes[v]!==undefined)return {fn:v};
            let ex2=v.replace(/[A-Za-z_][A-Za-z0-9_]*/g,mm=>constants[mm]!==undefined?String(constants[mm]):'0');
            try{return {n:Function('"use strict";return('+ex2.replace(/[^0-9+*\\/()<>|&^~%\\-\\s]/g,'')+')|0')()};}catch(e){return {n:0};}
          };
          let poolStr=(txt)=>{let sa=nextStaticBase;nextStaticBase+=txt.length+1;dataStrs.push({addr:sa,text:txt});return sa;};
          let put32=(n)=>{for(let bi=0;bi<4;bi++)bytes.push((n>>(8*bi))&255);};
          let putN=(n,w)=>{for(let bi=0;bi<w;bi++)bytes.push((n>>(8*bi))&255);};
          let alignTo=(al)=>{while(bytes.length%al)bytes.push(0);};
          let emitElement=(toks)=>{
            if(!fieldsArr){ // scalar array element (single token)
              for(let v of toks){let r=resolveVal(v);
                if(r.str!==undefined)put32(poolStr(r.str));
                else if(r.fn){dataFuncs.push({off:bytes.length,name:r.fn});put32(0);}
                else putN(r.n,elemSize>4?4:elemSize);}
              return;}
            let base=bytes.length;let ti2=0;
            for(let fi2 of fieldsArr){
              let al=Math.min(fi2.elemSize,4);alignTo(al);
              if(fi2.arrCount>1&&fi2.elemSize===1){ // inline char array
                let v=toks[ti2++];let txt='';
                if(v!==undefined&&v[0]==='"')txt=v.slice(1,-1).replace(/\\n/g,'\n').replace(/\\"/g,'"');
                for(let ci=0;ci<fi2.arrCount;ci++)bytes.push(ci<txt.length?(txt.charCodeAt(ci)&255):0);
              } else {
                let v=toks[ti2++];let r=v===undefined?{n:0}:resolveVal(v);
                if(r.str!==undefined)put32(poolStr(r.str));
                else if(r.fn){dataFuncs.push({off:bytes.length,name:r.fn});put32(0);}
                else putN(r.n,Math.min(fi2.elemSize,4));
              }
            }
            while(bytes.length-base<elemSize)bytes.push(0); // pad to struct size
          };
          // parse elements at depth 1
          let depth2=1,cur='',toks=[],inStr=false,elemOpen=false;
          while(ip<len&&depth2>0){let ch2=src[ip++];
            if(inStr){cur+=ch2;if(ch2==='"'&&src[ip-2]!=='\\')inStr=false;continue;}
            if(ch2==='"'){inStr=true;cur+=ch2;continue;}
            if(ch2==='{'){depth2++;if(depth2===2){elemOpen=true;toks=[];}continue;}
            if(ch2==='}'){depth2--;
              if(depth2===1&&elemOpen){if(cur.trim())toks.push(cur.trim());cur='';emitElement(toks);elemOpen=false;}
              else if(depth2===0){if(cur.trim())emitElement([cur.trim()]);cur='';}
              else{if(cur.trim())toks.push(cur.trim());cur='';}
              continue;}
            if(ch2===','){let t=cur.trim();cur='';
              if(t){if(elemOpen)toks.push(t);else emitElement([t]);}
              continue;}
            cur+=ch2;}
          if(bytes.length){staticArrays[nm].data=bytes;
           if(dataFuncs.length)staticArrays[nm].dataFuncs=dataFuncs;
           if(dataStrs.length)staticArrays[nm].dataStrs=dataStrs;}}}
      }
    } else if(nm) {
      // Static scalar — allocate memory address, register as global
      let gt=(tw==='float'?'f32':(tw==='double'?'f64':'i32'));
      globalVars[nm]=nextStaticBase;
      globalTypes[nm]=gt;
      if(sawStar){if(structDefs[tw])pointeeSize[nm]=structDefs[tw].size;else if(tw==='short')pointeeSize[nm]=2;else if(tw==='char'||tw==='byte')pointeeSize[nm]=1;}
      nextStaticBase+=elemSize;
      // Handle comma-separated: static int mx, my, mz;
      while(tp<len&&src[tp]!==';'){
        if(src[tp]===','){tp++;while(tp<len&&' \t\n\r*'.includes(src[tp]))tp++;
          let nm2='';while(tp<len&&/[a-zA-Z0-9_]/.test(src[tp]))nm2+=src[tp++];
          if(nm2){globalVars[nm2]=nextStaticBase;globalTypes[nm2]=gt;nextStaticBase+=elemSize;}
          while(tp<len&&' \t\n\r'.includes(src[tp]))tp++;
        } else tp++;
      }
    }
  }
  sp3++;
}

// Emit struct defs
for(let sn in structDefs){emit('\nstruct '+sn+' '+structDefs[sn].size+'\n');for(let fn in structDefs[sn].fields)emit('  field '+fn+' '+structDefs[sn].fields[fn].offset+' '+structDefs[sn].fields[fn].type+'\n');}
emit('\n');

// Emit enum constants (Cas9: @enum-origin)
if(globalThis.__enumConsts&&globalThis.__enumConsts.length){
  emit('// @enum-origin c-enum-declarations\n');
  for(let en of globalThis.__enumConsts)emit('const '+en+' '+constants[en]+'\n');
}
// Emit static array memory regions
for(let an in staticArrays){
  let a=staticArrays[an];
  emit('// array '+an+' at 0x'+a.base.toString(16)+' ('+a.count+' x '+a.elemSize+' = '+(a.count*a.elemSize)+' bytes)\n');
  emit('const '+an+'_BASE '+a.base+'\n');
  emit('const '+an+'_SIZE '+a.elemSize+'\n');
  if(a.data){
    emit('// @data-origin '+an+' c-static-initializer\n');
    for(let off=0;off<a.data.length;off+=32){
      let hex='';
      for(let k=off;k<Math.min(off+32,a.data.length);k++)hex+=('0'+a.data[k].toString(16)).slice(-2);
      emit('data '+(a.base+off)+' '+hex+'\n');
    }
    if(a.dataFuncs)for(let df of a.dataFuncs)emit('datafunc '+(a.base+df.off)+' '+df.name+' // @funcref-in-data\n');
    if(a.dataStrs)for(let ds of a.dataStrs){
      let hb='';for(let ci=0;ci<ds.text.length;ci++)hb+=('0'+(ds.text.charCodeAt(ci)&255).toString(16)).slice(-2);hb+='00';
      emit('data '+ds.addr+' '+hb+' // @str-in-data\n');
    }
  }
}

emit('\n// translated from C by c2nb v8\n// source: '+process.argv[2].split('/').pop()+'\n\n');

// Main parse loop
while(pos<len){skipAll();if(pos>=len)break;let ch=peek();
  if(ch==='#'){pos++;skipAll();let dir=readIdent();if(dir==='define'){skipAll();let nm=readIdent();skipAll();if(peek()==='('){pos++;let expr='',d=1;while(pos<len&&d>0){if(peek()==='(')d++;if(peek()===')'){d--;if(d===0)break;}expr+=next();}pos++;let r=expr;for(let k in constants)r=r.replace(new RegExp('\\b'+k+'\\b','g'),constants[k]);try{let v=eval(r);constants[nm]=v;emit('const '+nm+' '+v+'\n');}catch(e){emit('// const '+nm+' = ('+expr+')\n');}}else if(/[0-9\-]/.test(peek())){let v=readNum();constants[nm]=+v;if(v._isFloat){floatConsts[nm]=true;}emit('const '+nm+' '+v+'\n');}else if(peek()==="'"){pos++;let cv=next();if(cv==='\\'){cv=next();if(cv==='n')cv=String.fromCharCode(10);else if(cv==='t')cv=String.fromCharCode(9);else if(cv==='0')cv=String.fromCharCode(0);else if(cv==='r')cv=String.fromCharCode(13);}expect("'");constants[nm]=cv.charCodeAt(0);emit('const '+nm+' '+cv.charCodeAt(0)+'\n');}else{let v=readIdent();if(constants[v]!==undefined){constants[nm]=constants[v];if(floatConsts[v])floatConsts[nm]=true;emit('const '+nm+' '+constants[v]+'\n');}else emit('const '+nm+' '+v+'\n');}}while(pos<len){if(peek()==='\n'){if(pos>0&&src[pos-1]==='\\'){pos++;continue;}break;}pos++;}continue;}
  if(!/[a-zA-Z_]/.test(ch)){pos++;continue;}
  let w=readIdent(),isS=false;
  if(w==='extern'){skipAll();let ert=readIdent();while(ert==='const'||ert==='volatile'){skipAll();ert=readIdent();}{let _keep=null;if(ert==='unsigned'||ert==='signed'||ert==='long'||ert==='short'){skipAll();let sv=pos;let e2=readIdent();if(e2==='int'||e2==='long'||e2==='short'||e2==='char'){ert=e2;}else{pos=sv;/* next token is the NAME or star */}}}let eRetType=(ert==='void'?'none':(isFloatType(ert)?'f32':(ert==='double'?'f64':'i32')));skipAll();if(peek()==='*'){pos++;eRetType='i32';}skipAll();while(peek()==='*'){pos++;skipAll();}if(peek()==='('){pos++;skipAll();while(peek()==='*'){pos++;skipAll();}}let eName=readIdent();skipAll();if(peek()===')'){pos++;skipAll();if(peek()==='('){let dE2=0;do{if(peek()==='(')dE2++;if(peek()===')')dE2--;pos++;}while(pos<len&&dE2>0);}skipAll();}if(peek()==='('){if(!HOST_RETURNS[eName])funcRetTypes[eName]=eRetType;emit('// extern '+eName+'\n');}else{ // extern VARIABLE: register as global (fusion dedupes)
  if(structDefs[ert])pointeeSize[eName]=structDefs[ert].size;else if(ert==='short')pointeeSize[eName]=2;else if(ert==='char'||ert==='byte')pointeeSize[eName]=1;
  if(globalVars[eName]===undefined){globalVars[eName]=nextStaticBase;globalTypes[eName]='i32';emit('const '+eName+'_ADDR '+nextStaticBase+' // @extern-var\n');nextStaticBase+=4;}}while(pos<len&&peek()!==';')pos++;pos++;continue;}
  if(w==='static'){isS=true;skipAll();w=readIdent();if(w==='const'){skipAll();w=readIdent();}}
  if(w==='enum'){skipAll();let ename=peek()==='{'?'':readIdent();skipAll();if(peek()==='{'){pos++;let eval_=0;while(pos<len){skipAll();if(peek()==='}'){pos++;break;}if(peek()===','){pos++;continue;}let en=readIdent();if(!en)break;skipAll();if(peek()==='='){pos++;skipAll();eval_=+readNum();}constants[en]=eval_;emit('const '+en+' '+eval_+'\n');eval_++;skipAll();if(peek()===',')pos++;}skipAll();if(peek()!==';')readIdent();expect(';');continue;}while(pos<len&&peek()!==';')pos++;pos++;continue;}
  if(w==='typedef'){let d=0;while(pos<len){if(peek()==='{')d++;if(peek()==='}'){d--;if(d<0)d=0;}if(peek()===';'&&d===0){pos++;break;}pos++;}continue;}
  if(isType(w)||w==='unsigned'||w==='signed'){
    if(w==='unsigned'||w==='signed'||w==='long'||w==='short'){skipAll();let w2=readIdent();if(w2==='int'||w2==='long'||w2==='short'||w2==='char')w=w2;else if(isType(w2))w=w2;else w='int';}
    if(w==='const'){skipAll();w=readIdent();if(w==='unsigned'||w==='signed'){skipAll();w=readIdent();}}
    let retType=isFloatType(w)?'f32':(w==='void'?'none':'i32');
    if(w==='double')retType='f64';
    skipAll();let retIsPtr=false;while(peek()==='*'){pos++;retIsPtr=true;skipAll();}if(retIsPtr)retType='i32';let nm=readIdent();skipAll();
    if(peek()==='('){
      // Check for forward declaration: scan ahead past params for ';'
      let fwdCheck=pos+1,fwdDepth=1;
      while(fwdCheck<len&&fwdDepth>0){if(src[fwdCheck]==='(')fwdDepth++;if(src[fwdCheck]===')')fwdDepth--;fwdCheck++;}
      while(fwdCheck<len&&' \t\n\r'.includes(src[fwdCheck]))fwdCheck++;
      if(src[fwdCheck]===';'){
        // Forward declaration — skip entirely
        pos=fwdCheck+1;
        funcRetTypes[nm]=retType;
        emit('// forward: '+nm+'\n');
        continue;
      }
      currentFuncName=nm;currentFuncHasCalls=false;
      emit('\n// @func '+nm+(isS?' internal':' exported')+'\n');
      emit((isS?'func ':'export func ')+nm);if(retType!=='none')emit(' -> '+retType);emit('\n');
      curRetType=retType;
      funcRetTypes[nm]=retType;
      pos++;skipAll();let params=[];paramVarTypes={};
      if(peek()!==')'){do{skipAll();if(peek()==='.'){while(pos<len&&src[pos]!==')')pos++;break;}let pt=readIdent();if(pt==='void'){skipAll();if(peek()==='*'){pt='int';/* void* = pointer */}else break;}if(pt==='const'){skipAll();pt=readIdent();if(pt==='void'){skipAll();if(peek()==='*'){pt='int';}else break;}}if(pt==='unsigned'||pt==='signed'||pt==='long'||pt==='short'){skipAll();let pt2=readIdent();if(pt2==='int'||pt2==='long'||pt2==='short'||pt2==='char')pt=pt2;else if(!isType(pt2)){/* unsigned varname — back up */let bp=pos;pos-=pt2.length;pt='int';}else pt=pt2;}let ptype=isFloatType(pt)?'f32':'i32';if(pt==='double')ptype='f64';if(pt==='char')ptype='i32';skipAll();let isPtr=false;while(peek()==='*'){isPtr=true;pos++;skipAll();}if(isPtr)ptype='i32';let pn=readIdent();skipAll();if(peek()==='['){while(pos<len&&src[pos]!==']')pos++;pos++;ptype='i32';}params.push(pn);paramVarTypes[pn]=ptype;emit('  param '+pn+(ptype!=='i32'?' '+ptype:'')+'\n');skipAll();if(peek()===',')pos++;}while(peek()!==')');}
      expect(')');skipAll();
      emit('  // @hotpatch — start of function body\n');
      if(peek()==='{'){let scan=scanLocals(pos+1);let locals=scan.names.filter(l=>!params.includes(l)&&!isConst(l)&&!isGlobal(l));localVarTypes=scan.types;
      if(scan.structLocals)for(let sl of scan.structLocals){if(!staticArrays[sl.name]){staticArrays[sl.name]={base:nextStaticBase,elemSize:1,count:sl.size};emit('// @struct-local '+sl.name+' '+sl.size+'B at '+nextStaticBase+'\n');nextStaticBase+=(sl.size+3)&~3;}}
        // add _sw and _addr as hidden locals if needed
        for(let l of locals){let lt=scan.types[l]||'i32';emit('  local '+l+(lt!=='i32'?' '+lt:'')+'\n');}
        pos++;while(pos<len){skipAll();if(peek()==='}'){pos++;break;}emitStmt();}}else emitStmt();
      if(!currentFuncHasCalls)emit('  // @leaf — no calls, safe to inline\n');
      emit('  // @hotpatch — end of function\n');
      emit('end\n');paramVarTypes={};localVarTypes={};currentFuncName='';continue;
    }
    if(peek()==='='){pos++;skipAll();let v=readNum();let gt=isFloatType(w)?'f32':'i32';let addr=nextStaticBase;globalVars[nm]=addr;globalTypes[nm]=gt;emit('const '+nm+'_ADDR '+addr+'\n');if(+v!==0){globalInits.push({addr:addr,type:gt,value:+v});}nextStaticBase+=4;gcount++;
      // Handle comma-separated globals: static float cam_x = 0, cam_y = 0;
      while(pos<len&&peek()!==';'){
        if(peek()===','){pos++;skipAll();while(peek()==='*')pos++;skipAll();let nm2='';while(pos<len&&/[a-zA-Z0-9_]/.test(peek()))nm2+=next();skipAll();let v2=0;if(peek()==='='){pos++;skipAll();v2=readNum();}if(nm2){let addr2=nextStaticBase;globalVars[nm2]=addr2;globalTypes[nm2]=gt;emit('const '+nm2+'_ADDR '+addr2+'\n');if(+v2!==0){globalInits.push({addr:addr2,type:gt,value:+v2});}nextStaticBase+=4;gcount++;}}else pos++;}
      if(peek()===';')pos++;continue;}
    if(peek()==='['){
      // already handled in prescan, skip
      while(pos<len&&peek()!==';')pos++;pos++;continue;
    }
    // plain top-level declaration: register as zero-initialized global
    {let gt0=isFloatType(w)?'f32':'i32';globalVars[nm]=nextStaticBase;globalTypes[nm]=gt0;if(retIsPtr){if(structDefs[w])pointeeSize[nm]=structDefs[w].size;else if(w==='short')pointeeSize[nm]=2;else if(w==='char'||w==='byte')pointeeSize[nm]=1;}emit('const '+nm+'_ADDR '+nextStaticBase+'\n');nextStaticBase+=4;
     while(pos<len&&peek()!==';'){if(peek()===','){pos++;skipAll();while(peek()==='*')pos++;skipAll();let nm3='';while(pos<len&&/[a-zA-Z0-9_]/.test(peek()))nm3+=next();if(nm3){globalVars[nm3]=nextStaticBase;globalTypes[nm3]=gt0;emit('const '+nm3+'_ADDR '+nextStaticBase+'\n');nextStaticBase+=4;}}else pos++;}
     pos++;continue;}
  }
  while(pos<len&&peek()!==';'&&peek()!=='{')pos++;if(peek()===';')pos++;if(peek()==='{'){let d=1;pos++;while(pos<len&&d>0){if(peek()==='{')d++;if(peek()==='}')d--;pos++;}}
}
// Emit __brick_init to initialize globals with non-zero values AND string data
let hasStrings=Object.keys(stringLiterals).length>0;
if(globalInits.length>0||hasStrings){
  emit('\nexport func __brick_init\n');
  for(let gi of globalInits){
    if(gi.type==='f32'){
      emit('  push '+gi.addr+'\n');
      emit('  pushf '+gi.value+'\n');
      emit('  fstore\n');
    }else{
      emit('  push '+gi.addr+'\n');
      emit('  push '+gi.value+'\n');
      emit('  store\n');
    }
  }
  // Initialize string data in memory
  for(let s in stringLiterals){
    let sl=stringLiterals[s];
    emit('  // string data "'+s.replace(/\n/g,'\\n').replace(/\t/g,'\\t')+'" at 0x'+sl.addr.toString(16)+'\n');
    for(let i=0;i<s.length;i++){
      emit('  push '+(sl.addr+i)+'\n');
      emit('  push '+s.charCodeAt(i)+'\n');
      emit('  store8\n');
    }
    // null terminator
    emit('  push '+(sl.addr+s.length)+'\n');
    emit('  push 0\n');
    emit('  store8\n');
  }
  emit('end\n');
}
process.stdout.write(out);
