const {test}=require('node:test');
const assert=require('node:assert/strict');
const fs=require('node:fs'),vm=require('node:vm');
const src=fs.readFileSync(require('node:path').join(__dirname,'../patch_editor.html'),'utf8');
function fn(name){const start=src.search(new RegExp('(?:async )?function '+name+'\\('));assert(start>=0);return src.slice(start,src.indexOf('\n}',start)+2);}
// The editor's pedal-family helpers (G1on and B1on: 134-byte patches; the B1on's bank of 100), in every context.
const FAMILY=['const G1_MODELS=','const g1fam=','const bankSize='].map(k=>src.split('\n').find(l=>l.startsWith(k))).join('\n');
function context(extra={}){const c=context0(extra);vm.runInContext(FAMILY,c);return c;}
function context0(extra={}){return vm.createContext({setTimeout,clearTimeout,performance,Promise,Map,Set,Math,Array,Number,Error,busy:false,syncing:false,midiActionActive:false,actionCancelled:false,transientBypassSlot:-1,patchGeneration:0,nextSend:0,dumpCooldownUntil:0,pendingDump:null,sxAccum:null,fsWaiter:null,g1AckWaiter:null,autoApplyPending:false,quietApply:false,bounceMs:()=>20,sleep:async()=>{},banner:()=>{},log:()=>{},updateActionState:()=>{},...extra});}
test('capture sync restores original DSP costs when saved overrides disappear or become invalid',()=>{
 for(const baseline of [194,177]){
  let saved=[{slot:1,shortName:'eco',cost:160}];
  const e={namSlot:1,name:'NAMLite-original',captureName:'original',cost:baseline};
  const c=context({DB:{custom:[e]},localStorage:{getItem:k=>k==='namlite-captures-v1'?JSON.stringify(saved):'[]'}});
  vm.runInContext(['const NAM_BASE_COVERS=','let COVER_BLOCKS=','const NAM_BASE_COSTS='].map(k=>src.split('\n').find(l=>l.startsWith(k))).join('\n')+'\n'+fn('coverB64')+'\n'+fn('syncNamCaptureNames'),c);
  assert.equal(c.syncNamCaptureNames(),true);assert.equal(e.cost,160);
  saved=[];assert.equal(c.syncNamCaptureNames(),true);
  assert.equal(e.cost,baseline);assert.equal(e.name,'NAMLite-original');
  assert.equal(c.syncNamCaptureNames(),false);
  saved=[{slot:1,shortName:'eco',cost:160}];c.syncNamCaptureNames();
  saved=[{slot:1,shortName:'eco',cost:'invalid'}];c.syncNamCaptureNames();
  assert.equal(e.cost,baseline);
 }
});
test('transaction rejects overlap and releases ownership after failure',async()=>{
 const c=context();vm.runInContext(fn('cancelDump')+'\n'+fn('midiAction'),c);
 let finish;let calls=0;
 const first=c.midiAction(()=>new Promise(r=>finish=r))();
 assert.equal(await c.midiAction(()=>calls++)(),false);assert.equal(calls,0);
 finish();await first;assert.equal(c.midiActionActive,false);
 await c.midiAction(()=>{throw Error('failed')})();assert.equal(c.midiActionActive,false);assert.equal(c.busy,false);
});
test('busy timeout never grants access',async()=>{
 let now=0;const c=context({busy:true,performance:{now:()=>now},sleep:async()=>{now+=50;}});
 vm.runInContext(fn('waitIdle'),c);await assert.rejects(c.waitIdle(100),/still busy/);assert.equal(c.busy,true);
});
test('dump registers before sending and refuses competing requests',async()=>{
 const c=context({zx:x=>x,send:()=>{}});vm.runInContext(fn('awaitDump')+'\n'+fn('cancelDump'),c);
 const first=c.awaitDump(1000);await new Promise(setImmediate);const owner=c.pendingDump;
 await assert.rejects(c.awaitDump(1000),/already pending/);assert.equal(c.pendingDump,owner);
 c.cancelDump();assert.equal(await first,null);
 c.send=()=>{const r=c.pendingDump;assert(r);clearTimeout(r.t);c.pendingDump=null;r.res([42]);};
 assert.deepEqual(await c.awaitDump(),[42]);
});
function applyContext(){
 const live={name:'Pedal rename',fx:[[1,42,25,70]]};let sent;
 const c=context({patch:{name:'Old name',fx:[[1,42,60,10]]},midiOut:{},READ_ONLY:false,DEVID:97,
 dirty:new Set(['0,2']),dirtyVersions:new Map([['0,2',1]]),lastEditedSlot:null,
 waitIdle:async()=>{},decodePatch:x=>JSON.parse(JSON.stringify(x)),encodePatch:x=>{sent=structuredClone(x);return sent;},
 zx:x=>x,send:()=>{},render:()=>{},reconcilePatch:p=>{c.patch=p;},readCurrent:async()=>structuredClone(live),lockSiblingWrites:()=>{}});
 vm.runInContext(fn('applyToPedal'),c);return {c,live,getSent:()=>sent};
}
test('Apply preserves live name and untouched fields; clears only verified edits',async()=>{
 const {c,live}=applyContext();let reads=0;
 c.readCurrent=async()=>{if(reads++)live.fx[0][2]=60;const r=structuredClone(live);r.slice=()=>structuredClone(live);return r;};
 await c.applyToPedal();assert.equal(c.patch.name,'Pedal rename');assert.equal(c.patch.fx[0][3],70);assert.equal(c.dirty.size,0);
});
test('Apply bounces the edited slot as off-then-on, waiting only the update gap',async()=>{
 const {c,live}=applyContext();const writes=[];const waits=[];
 c.lastEditedSlot=0;c.bounceMs=()=>15;c.sleep=async ms=>{waits.push(ms);};
 c.encodePatch=x=>structuredClone(x);c.send=m=>{if(m&&m.fx)writes.push(m.fx[0][0]);};
 c.readCurrent=async()=>{const b=structuredClone(live);b.fx[0][2]=60;const r=structuredClone(b);r.slice=()=>structuredClone(b);return r;};
 await c.applyToPedal();
 assert.deepEqual(writes,[0,1]);assert.equal(waits[0],15);assert.equal(c.transientBypassSlot,-1);
});
test('failed verification and newer revisions retain edits',async()=>{
 for(const newer of [false,true]){
 const {c,live}=applyContext();let reads=0;
 c.readCurrent=async()=>{if(reads++){if(newer){live.fx[0][2]=60;c.dirtyVersions.set('0,2',2);c.patch.fx[0][2]=61;}}
 const r=structuredClone(live);r.slice=()=>structuredClone(live);return r;};
 await c.applyToPedal();assert(c.dirty.has('0,2'));assert.equal(c.patch.fx[0][2],newer?61:60);
 }
});
test('read failure retains all edits and releases busy state',async()=>{
 const {c}=applyContext();c.readCurrent=async()=>null;
 await assert.rejects(c.applyToPedal(),/read failed/);assert(c.dirty.has('0,2'));assert.equal(c.busy,false);
});
test('obsolete timeout cannot erase a newer dump',async()=>{
 const timers=[];const c=context({setTimeout:f=>{timers.push(f);return timers.length;},clearTimeout:()=>{},zx:x=>x,send:()=>{}});
 vm.runInContext(fn('awaitDump')+'\n'+fn('cancelDump'),c);
 const first=c.awaitDump();await new Promise(setImmediate);c.cancelDump();await first;
 const second=c.awaitDump();await new Promise(setImmediate);const owner=c.pendingDump;
 timers[0]();assert.equal(c.pendingDump,owner);c.cancelDump();await second;
});
test('Apply aborts when pedal changes patch during the initial read',async()=>{
 const {c,live}=applyContext();let writes=0;c.send=()=>writes++;
 c.readCurrent=async()=>{c.patchGeneration++;return live;};
 await assert.rejects(c.applyToPedal(),/patch changed/);assert.equal(writes,0);assert(c.dirty.has('0,2'));
});
test('Read all on Connect: an edit buffer matching none of the fifty goes back, and the patch number stays unknown',async()=>{
 const codec=src.slice(src.indexOf('const BITS='),src.indexOf('function emptyPatch'));
 for(const [match,readOnly] of [[false,false],[true,false],[false,true]]){
  const sent=[];const c=context({DEVID:97,midiOut:{},READ_ONLY:readOnly,curProg:null,library:[],libraryRaw:[],badBank:[],badLogged:new Set(),
   sleep:async()=>{},log:()=>{},banner:()=>{},renderLibrary:()=>{},reread:async()=>{},noteSeenIds:()=>{},loaderProgress:()=>{},
   zx:b=>[0xf0,0x52,0,97,...b,0xf7],send:m=>sent.push(Array.from(m))});
  vm.runInContext(codec+'\n'+fn('emptyPatch')+';globalThis.mk=n=>{const p=emptyPatch();p.name=n;return encodePatch(p);};globalThis.bank=Array.from({length:50},(_,k)=>mk("P"+k));'+fn('readAll'),c);
  const buffer=match?c.bank[7]:c.mk('Edited');
  c.readCurrent=async()=>buffer;c.readOnce=async k=>c.bank[k];
  await c.readAll();
  const writes=sent.filter(m=>m.length===146);
  if(match){assert.equal(c.curProg,7);assert.equal(writes.length,0);}
  else{assert.equal(c.curProg,null);assert.equal(writes.length,readOnly?0:1);if(!readOnly)assert.equal(c.decodePatch(writes[0]).name,'Edited');}
 }
});

test('late-slot knob edits never emit unsupported live messages',()=>{
 const sent=[];let enables=0;const c=context({liveEditable:s=>s<3,editEnable:()=>enables++,zx:x=>x,send:x=>sent.push(x)});
 vm.runInContext(fn('sendParam'),c);
 for(let s=3;s<6;s++)c.sendParam(s,2,42);
 assert.equal(sent.length,0);assert.equal(enables,0);
 c.sendParam(2,2,300);assert.deepEqual(Array.from(sent[0]),[0x31,2,2,44,2]);
});
test('parameter echo updates only its knob, with no render or name mutation',()=>{
 let received;let renders=0;
 const c=context({DEVID:97,patch:{name:'DreamShot',fx:[[1,42,0]]},BYID:{42:{name:'Effect'}},
 KNOBREG:[[{_receive:v=>received=v}]],render:()=>renders++});
 vm.runInContext(fn('handleSysex')+'\n'+fn('misfit')+'\n'+fn('slotName'),c);
 c.handleSysex([240,82,0,97,49,0,2,63,0,247]);
 assert.equal(c.patch.fx[0][2],63);assert.equal(received,63);assert.equal(renders,0);assert.equal(c.patch.name,'DreamShot');
});
test('all slot parameter edits preserve raw name bytes and collectors',()=>{
 const codec=src.slice(src.indexOf('const BITS='),src.indexOf('function emptyPatch'));
 const c=context();vm.runInContext(codec+";globalThis.base=EMPTY146.slice();globalThis.nameidx=NAMIDX;",c);
 c.base[125]|=64;c.base[133]=85;c.base[141]|=3;
 const original=Array.from(c.nameidx,i=>c.base[i]);
 for(let s=0;s<6;s++)for(let k=2;k<11;k++){
  const p=c.decodePatch(c.base);p.fx[s][k]=73;const raw=c.encodePatch(p,c.base);
  assert.deepEqual(Array.from(c.nameidx,i=>raw[i]),original);
  assert.equal(raw[125]&64,c.base[125]&64);assert.equal(raw[133],85);assert.equal(raw[141]&3,3);
 }
 const p=c.decodePatch(c.base);p.name='New name';const raw=c.encodePatch(p,c.base);
 assert.equal(c.decodePatch(raw).name,'New name');assert.equal(raw[133],0);
});
test('the slot on the pedal screen: stored as 6 minus the slot number (hardware, 2026-11-30)',()=>{
 const codec=src.slice(src.indexOf('const BITS='),src.indexOf('function emptyPatch'));
 const c=context();vm.runInContext(codec+";globalThis.base=EMPTY146.slice();",c);
 const stored=d=>((d[130]&1)<<2)+((d[125]&8)>>2)+((d[129]&0x40)>>6);
 const at=n=>{const d=c.base.slice();d[129]=(d[129]&~0x40)|((n&1)<<6);d[125]=(d[125]&~8)|((n&2)<<2);d[130]=(d[130]&~1)|((n&4)>>2);return d;};
 // Read off the pedal: slot 4 on screen stored 2, slot 1 stored 5.
 assert.equal(c.decodePatch(at(2)).curfx,3);assert.equal(c.decodePatch(at(5)).curfx,0);
 for(let s=0;s<6;s++){const p=c.decodePatch(c.base);p.curfx=s;const raw=c.encodePatch(p,c.base);
  assert.equal(stored(raw),5-s);assert.equal(c.decodePatch(raw).curfx,s);}
});
test('Clear all patches writes an Empty patch into all 50, reads each back, and writes a lost one again',async()=>{
 const codec=src.slice(src.indexOf('const BITS='),src.indexOf('function emptyPatch'));
 // [confirm answer, read-only, writes the pedal drops for patch 1, sends of the Empty dump, patches left]
 for(const [answer,readOnly,drop,writes,left] of [[true,false,0,50,0],[true,false,1,51,0],[true,false,9,51,1],[false,false,0,0,0],[true,true,0,0,0]]){
  const sent=[];let buffer=null,dropped=0,notice='';const reads=[];
  const c=context({DEVID:97,midiOut:{},READ_ONLY:readOnly,library:[],libraryRaw:[],curProg:0,confirm:()=>answer,sleep:async()=>{},
   send:m=>{sent.push(m);if(m.length===146)buffer=m;
    if(m[4]===0x32){if(m[8]===0&&dropped<drop){dropped++;return;}c.bank[m[8]]=buffer;}},
   log:()=>{},banner:t=>{notice=t;},zx:b=>[0xf0,0x52,0,97,...b,0xf7],renderLibrary:()=>{},refreshCurrent:async()=>{},
   readOnce:async k=>{reads.push(k);return c.bank[k];}});
  vm.runInContext(codec+';globalThis.bank=Array.from({length:50},(_,k)=>{const p=emptyPatch();p.name="Old "+k;p.fx[0][1]=5;return encodePatch(p);});\n'
   +fn('emptyPatch')+'\n'+fn('storeTo')+'\n'+fn('writeRaw')+'\n'+fn('clearBank'),c);
  await c.clearBank();
  const dumps=sent.filter(m=>m.length===146);
  assert.equal(dumps.length,writes);
  for(const d of dumps){assert.equal(c.decodePatch(d).name,'Empty');assert.equal(d[3],97);}
  if(!writes){assert.equal(reads.length,0);continue;}
  assert.deepEqual(sent.filter(m=>m[4]===0x32).slice(0,50).map(m=>m[8]),Array.from({length:50},(_,k)=>k));
  assert.equal(reads.length,50+(writes-50));       // every patch read once, a rewritten one again
  const notEmpty=c.bank.filter(d=>c.decodePatch(d).name!=='Empty').length;
  assert.equal(notEmpty,left);assert.equal(c.library.filter(p=>p.name!=='Empty').length,left);
  assert.match(notice,left?/except #1/:/All 50 patches are now Empty/);
  assert.equal(c.curProg,0);
 }
});
test('same-topology refresh retains slot arrays and DOM while accepting real renames',()=>{
 let renders=0;let updates=0;const values=[];const old=[1,42,7];
 const c=context({patch:{name:'Old',fx:[old]},KNOBREG:[[{_receive:v=>values.push(v)}]],
 $:()=>({}),updateActionState:()=>updates++,render:()=>renders++});
 vm.runInContext(fn('reconcilePatch'),c);
 c.reconcilePatch({name:'New',fx:[[1,42,9]],dsp:0,curfx:0,maxfx:1});
 assert.equal(c.patch.fx[0],old);assert.equal(old[2],9);assert.equal(c.patch.name,'New');assert.equal(renders,0);assert.equal(updates,1);
 c.reconcilePatch({name:'New',fx:[[1,43,9]]});assert.equal(renders,1);
});
test('tuner controls send original-model CC only and never write patches',()=>{
 const sent=[];const c=context({midiOut:{},READ_ONLY:false,DEVID:97,send:x=>sent.push(Array.from(x))});
 vm.runInContext(fn('setPedalTuner'),c);c.setPedalTuner(true);c.setPedalTuner(false);
 assert.deepEqual(sent,[[176,74,127],[176,74,0]]);
 c.READ_ONLY=true;c.setPedalTuner(true);assert.equal(sent.length,2);
 c.READ_ONLY=false;c.DEVID=110;c.setPedalTuner(true);assert.equal(sent.length,2);
});
test('all slots off preserves live parameters and leaves unrelated local edits pending',async()=>{
 const live={name:'Live name',fx:Array.from({length:6},()=>[1,42,25])};let written,reads=0;
 const copy=x=>JSON.parse(JSON.stringify(x));
 const c=context({patch:copy(live),midiOut:{},READ_ONLY:false,DEVID:97,
 dirty:new Set(['0,2','1,0']),dirtyVersions:new Map(),waitIdle:async()=>{},
 decodePatch:copy,encodePatch:copy,zx:x=>x,send:x=>{if(x.fx)written=copy(x);},
 readCurrent:async()=>{const r=copy(reads++?written:live);r.slice=()=>copy(r);return r;},
 reconcilePatch:p=>{c.patch=p;}});
 c.patch.fx[0][2]=77;vm.runInContext(fn('turnAllSlotsOff'),c);await c.turnAllSlotsOff();
 assert(written.fx.every(f=>f[0]===0));assert.equal(written.fx[0][2],25);
 assert.equal(c.patch.fx[0][2],77);assert(c.dirty.has('0,2'));assert(!c.dirty.has('1,0'));assert.equal(c.busy,false);
});

test('Apply bypass echoes do not alter the model or rebuild slot controls',()=>{
 let rendered=0;
 const c=context({DEVID:97,patch:{fx:[[1,42,25]]},BYID:{42:{name:'test'}},
 transientBypassSlot:0,midiActionActive:true,KNOBREG:[],render:()=>{throw Error("unexpected rebuild");},updateSlotState:()=>rendered++});
 vm.runInContext(fn('handleSysex')+'\n'+fn('misfit')+'\n'+fn('slotName'),c);
 c.handleSysex([240,82,0,97,49,0,0,0,0,247]);
 assert.equal(c.patch.fx[0][0],1);assert.equal(rendered,0);
 c.transientBypassSlot=-1;c.midiActionActive=false;
 c.handleSysex([240,82,0,97,49,0,0,0,0,247]);
 assert.equal(c.patch.fx[0][0],0);assert.equal(rendered,1);
});

test('slot state changes preserve controls and update only the state display',()=>{
 const classes={};const attrs={};const label={};const hint={};
 const toggle={classList:{toggle:(k,v)=>classes[k]=v},setAttribute:(k,v)=>attrs[k]=v};
 const slot={classList:{toggle:()=>{}},querySelector:q=>({'.toggle':toggle,'.slot-state':label,'.bypassHint':hint}[q])};
 const c=context({patch:{fx:[[0,42]]},$:()=>({children:[slot]})});
 vm.runInContext(fn('updateSlotState'),c);c.updateSlotState(0);
 assert.equal(label.textContent,'Off');assert.equal(attrs['aria-pressed'],'false');assert.equal(hint.hidden,false);
 c.patch.fx[0][0]=1;c.updateSlotState(0);
 assert.equal(label.textContent,'On');assert.equal(attrs['aria-pressed'],'true');assert.equal(hint.hidden,true);
});
test('direct-edit trial enables late-slot messages and suppresses automatic Apply',()=>{
 const sent=[];const c=context({directEditTrial:false,editEnable:()=>{},zx:x=>x,send:x=>sent.push(Array.from(x))});
 vm.runInContext('const LIVE_EDIT_SLOTS=3;const liveEditable=s=>s<LIVE_EDIT_SLOTS||directEditTrial;\n'+fn('sendParam')+'\n'+fn('autoApplyMaybe'),c);
 c.sendParam(3,2,77);assert.equal(sent.length,0);
 c.directEditTrial=true;c.sendParam(3,2,77);assert.deepEqual(sent,[[49,3,2,77,0]]);
 c.setTimeout=()=>{throw Error('trial scheduled Apply');};c.autoApplyMaybe();
});

test('mode selector preserves readback values and sends only on a different detent',()=>{
 const changes=[],releases=[];
 class El {
   constructor(tag){this.tag=tag;this.style={};this.children=[];this.events={};this.attrs={};}
   setAttribute(k,v){this.attrs[k]=v;} appendChild(x){this.children.push(x);} append(...xs){this.children.push(...xs);}
   addEventListener(k,f){this.events[k]=f;} getContext(){return new Proxy({}, {get:()=>()=>{}});}
 }
 let blocked=false;
 const c=context({document:{createElement:t=>new El(t)},window:{devicePixelRatio:1},tok:(k,f)=>f,
 editingBlocked:()=>blocked,autoApplyT:null});
 vm.runInContext(fn('selectorIndex')+'\n'+fn('makeSelector'),c);
 const choices=[{from:0,to:16,value:8,label:'Room'},{from:17,to:33,value:25,label:'Digit'},{from:34,to:100,value:60,label:'Peak'}];
 const w=c.makeSelector('Mode',19,100,v=>changes.push(v),()=>releases.push(1),choices);
 const select=w.children[2];assert.equal(select.value,'1');assert.equal(changes.length,0);
 w._receive(30);assert.equal(select.value,'1');assert.match(select.title,/30/);assert.equal(changes.length,0);
 select.value='1';select.events.change();assert.equal(changes.length,0);
 select.value='2';select.events.change();assert.deepEqual(changes,[60]);assert.equal(releases.length,1);
 blocked=true;select.value='0';select.events.change();assert.equal(select.value,'2');assert.equal(changes.length,1);
 blocked=false;w._setNorm(0);assert.deepEqual(changes,[60,8]);w._release();assert.equal(releases.length,2);
 w._receive(100);assert.equal(select.value,'2');assert.equal(changes.length,2);
});

// MS-50G patch dump from issue #1 (device 0x58, firmware 3.10): "Atomic Gli",
// LineSel / BitCrush / RndmFLTR / PitchDly.
const MS50G_DUMP=('f0 52 00 58 28 0a 10 00 00 04 0c 10 01 00 00 00 00 00 00 00 00 00 00 00 00 00 21 00 00 42 0e 00 '
 +'28 00 1e 00 40 00 06 00 00 00 00 00 00 21 00 01 01 00 04 08 48 44 00 03 20 10 20 45 06 00 00 00 '
 +'00 00 00 01 01 00 00 10 03 78 00 14 30 40 02 40 16 00 '+'00 '.repeat(46)
 +'00 40 11 0f 41 00 74 6f 6d 69 63 20 47 00 6c 69 00 f7').trim().split(/\s+/).map(x=>parseInt(x,16));
function layoutContext(extra={}){
 const c=context(extra);
 const line=k=>src.slice(src.indexOf(k),src.indexOf('\n',src.indexOf(k)));
 const bits=src.slice(src.indexOf('const BITS=['),src.indexOf('\n];',src.indexOf('const BITS=['))+3);
 const db=src.slice(src.indexOf('const DB='),src.indexOf('\n',src.indexOf('const DB=')));
 vm.runInContext(bits+'\n'+line('const NAMIDX=')+'\n'+line('function getBits(')+'\n'+fn('decodePatch')+'\n'+db
  +'\n'+fn('patchLen')+'\n'+src.split('\n').find(l=>l.startsWith('const G1_KNOBS='))+'\n'+fn('g1Unpack')+'\n'+fn('g1Name')+'\n'+fn('g1Decode')
  +'\nvar BYID={};for(const e of DB.custom.concat(DB.stock,DB.legacy||[],DB.probes||[]))BYID[e.id]=e;\n'
  +line('const SIBLING_MODELS=')+'\n'+fn('layoutProblems')+'\n'+fn('enableSiblingWrites')+'\n'+fn('lockSiblingWrites')
  +'\nthis.decodePatch=decodePatch;this.layoutProblems=layoutProblems;this.enableSiblingWrites=enableSiblingWrites;this.lockSiblingWrites=lockSiblingWrites;',c);
 return c;
}
test('MS-50G dump decodes with the MS-70CDR layout and every value in range',()=>{
 assert.equal(MS50G_DUMP.length,146);
 const c=layoutContext(),p=c.decodePatch(MS50G_DUMP);
 assert.equal(p.name,'Atomic Gli');assert.equal(p.maxfx,4);
 assert.equal(c.layoutProblems(p).length,0,c.layoutProblems(p).join('; '));
 const bad=MS50G_DUMP.slice();bad[47]=0x7f;bad[45]|=0x20;          // scramble slot 3's id bits
 const q=c.decodePatch(bad);assert.notDeepEqual(q.fx[2][1],p.fx[2][1]);
});
function siblingContext(echo){
 const el={hidden:false},sent=[],notes=[];let reads=0;
 const c=layoutContext({DEVID:0x58,READ_ONLY:true,WRITE_TRIAL:false,midiOut:{},confirm:()=>true,busy:false,busySince:0,lastEnable:0,editModeActive:false,
  $:()=>el,zx:x=>x,hex:a=>Array.from(a,x=>x.toString(16)).join(' '),log:()=>{},banner:m=>notes.push(m),render:()=>{},updateActionState:()=>{},sleep:async()=>{},
  send:b=>{if(c.READ_ONLY&&b[4]===0x28)throw Error('blocked');sent.push(b);},
  readCurrent:async()=>reads++?echo(MS50G_DUMP.slice()):MS50G_DUMP.slice()});
 return {c,el,sent,notes};
}
test('sibling writes unlock only when the unchanged patch reads back byte-identical',async()=>{
 const ok=siblingContext(d=>d);await ok.c.enableSiblingWrites();
 assert.equal(ok.c.READ_ONLY,false);assert.equal(ok.c.WRITE_TRIAL,true);assert.equal(ok.el.hidden,true);
 assert.deepEqual(ok.sent.find(b=>b.length===146),MS50G_DUMP,'the test writes the pedal\'s own bytes back unchanged');
 const off=siblingContext(d=>{d[30]^=1;return d;});await off.c.enableSiblingWrites();
 assert.equal(off.c.READ_ONLY,true);assert.equal(off.c.WRITE_TRIAL,false);assert.match(off.notes.at(-1),/did not pass/);
 const silent=siblingContext(()=>null);await silent.c.enableSiblingWrites();assert.equal(silent.c.READ_ONLY,true);
 const no=siblingContext(d=>d);no.c.confirm=()=>false;await no.c.enableSiblingWrites();assert.equal(no.sent.length,0);assert.equal(no.c.READ_ONLY,true);
 const other=siblingContext(d=>d);other.c.DEVID=0x5b;await other.c.enableSiblingWrites();assert.equal(other.sent.length,0);assert.equal(other.c.READ_ONLY,true);
});
test('a write the sibling pedal does not keep locks writes again; MS-70CDR is unaffected',()=>{
 const s=siblingContext(d=>d);s.c.READ_ONLY=false;s.c.WRITE_TRIAL=true;s.c.lockSiblingWrites('test');
 assert.equal(s.c.READ_ONLY,true);assert.equal(s.c.WRITE_TRIAL,false);
 const m=siblingContext(d=>d);m.c.DEVID=0x61;m.c.READ_ONLY=false;m.c.lockSiblingWrites('test');assert.equal(m.c.READ_ONLY,false);
});

test('capture pictures follow the loader name and icon, and fall back to the DB picture',()=>{
 const A=require('../cover_art.js'),cover=JSON.parse(fs.readFileSync(require('node:path').join(__dirname,'../nam_template/multi.json'))).cover;
 let saved=[{slot:1,shortName:'smokey',icon:'skull',cost:194}];
 const e={namSlot:1,id:7,name:'NAMLite — capture 1',cost:194,cover:'DBPIC'};
 const c=context({DB:{custom:[e]},CoverArt:A,btoa:s=>Buffer.from(s,'binary').toString('base64'),
  localStorage:{getItem:k=>k==='namlite-captures-v1'?JSON.stringify(saved):'[]'}});
 vm.runInContext(['const NAM_BASE_COVERS=','let COVER_BLOCKS=','const NAM_BASE_COSTS='].map(k=>src.split('\n').find(l=>l.startsWith(k))).join('\n')+'\n'+fn('coverB64')+'\n'+fn('syncNamCaptureNames')+'\nthis.setBlocks=b=>{COVER_BLOCKS=b;};',c);
 c.syncNamCaptureNames();assert.equal(e.cover,'DBPIC','no manifest yet: DB picture');
 c.setBlocks({nam:cover});c.syncNamCaptureNames();
 const px=A.draw(cover,'smokey','skull'),b=Buffer.alloc(1024);px.forEach((v,i)=>{if(v)b[i>>3]|=0x80>>(i&7);});
 assert.equal(e.cover,b.toString('base64'));
 saved=[];c.syncNamCaptureNames();assert.equal(e.cover,'DBPIC','record gone: DB picture back');
});

test('an older build under a retired effect ID can be removed, but is never replaced in place',async()=>{
 const DB={legacy:[{name:'Spool (old 409)',gid:8,fxid:409}]},fsIndex=[{file:'Spool.ZDL',name:'Spool',gid:8,fxid:914}];
 const old={name:'SPOOL.ZDL',size:20746,info:{gid:8,fxid:409,version:'1.01'}};
 const c=context({DB,fsIndex,fsFiles:{files:[old]},fsCanWrite:()=>{},fsInfo:()=>({gid:8,fxid:914,version:'1.02'})});
 vm.runInContext(['const fsRetired=','const fsLocal=','const fsProbeName='].map(k=>src.split('\n').find(l=>l.startsWith(k))).join('\n')+'\nvar location={hostname:"localhost"};\n'+fn('fsProbe')+'\n'+fn('fsOurs')+'\n'+fn('fsInstall_')+'\nvar fsInstall=fsInstall_;function fsProg(){}function fsProgAdd(){}',c);
 assert.equal(c.fsOurs('SPOOL.ZDL',old.info),true,'the old build is ours to remove');
 assert.equal(c.fsOurs('SPOOL.ZDL',{gid:8,fxid:410}),false,'any other ID is not');
 await assert.rejects(c.fsInstall('Spool.ZDL',[]),/older build under effect ID 8\/409.*Remove it and power-cycle/);
});

test('a restore writes what the backup has and the pedal lacks, and keeps what was installed since',()=>{
 const zdl=(gid,fxid,version,size=0x60)=>{const b=Array(size).fill(0);b.splice(4,4,...Buffer.from('SIZE'));b[0x0c]=0x38;b[0x4c]=0x7f;b.splice(0x4d,3,...Buffer.from('ELF'));
  b[0x3c]=gid;b[0x40]=fxid&255;b[0x41]=fxid>>8;b.splice(0x44,4,...Buffer.from(version));return b;};
 // FLST_SEQ.ZDT: per group '>>>' 00 <gid> 8 x 00, 13-byte records, '<<<' 00 + 9 x 00; zero-padded to 4108.
 const list=sections=>{const out=[];for(const [gid,names] of sections){out.push(0x3e,0x3e,0x3e,0,gid,...Array(8).fill(0));
  for(const n of names)out.push(...Buffer.from(n),...Array(13-n.length).fill(0));out.push(0x3c,0x3c,0x3c,0,...Array(9).fill(0));}
  return [...out,...Array(4108-out.length).fill(0)];};
 const c=context({String});
 vm.runInContext(['const fsRecord=','const fsListHas='].map(k=>src.split('\n').find(l=>l.startsWith(k))).join('\n')+'\n'
  +['fsInfo','fsSection','fsRecords','fsListWith','fsListWithout','fsRestorePlan'].map(fn).join('\n'),c);
 const backup=[{name:'COMP.ZDL',data:zdl(1,10,'1.00')},{name:'DELAY.ZDL',data:zdl(8,1,'1.01',0x70)},{name:'SPOOL.ZDL',data:zdl(8,914,'1.01')},
               {name:'NAM1AMPT.ZDL',data:zdl(8,900,'0.26')},{name:'CLASH.ZDL',data:zdl(8,600,'1.00')}];
 // After Zoom's updater: COMP as it was, DELAY at another version; since the backup, OTHER took
 // CLASH's ID, NEWFX was installed, and a different effect is called NAM1AMPT.ZDL.
 const head=(name,gid,fxid,version,size=0x60)=>({name,size,info:{gid,fxid,version}});
 const pedal=[head('COMP.ZDL',1,10,'1.00'),head('DELAY.ZDL',8,1,'1.00'),head('OTHER.ZDL',8,600,'1.00'),head('NEWFX.ZDL',8,700,'1.00'),
              head('NAM1AMPT.ZDL',8,123,'1.00'),{name:'FLST_SEQ.ZDT',size:4108,info:null}];
 const p=c.fsRestorePlan(backup,list([[1,['COMP.ZDL']],[8,['DELAY.ZDL','SPOOL.ZDL','NAM1AMPT.ZDL','CLASH.ZDL']]]),pedal,
                         list([[1,['COMP.ZDL']],[8,['DELAY.ZDL','OTHER.ZDL','NEWFX.ZDL','NAM1AMPT.ZDL']]]));
 assert.deepEqual(Array.from(p.write,w=>w.name),['DELAY.ZDL','SPOOL.ZDL']);
 assert.equal(p.write[0].replaces.name,'DELAY.ZDL');
 assert.deepEqual(Array.from(p.keep),['COMP.ZDL']);
 assert.deepEqual(Array.from(p.skip,s=>s.name+': '+s.why),['NAM1AMPT.ZDL: the pedal\'s NAM1AMPT.ZDL is a different effect','CLASH.ZDL: OTHER.ZDL on the pedal has its effect ID 8/600']);
 // The backup's order, CLASH (not on the pedal) dropped, then what was installed since.
 assert.deepEqual(Array.from(c.fsRecords(p.list),r=>r.name),['COMP.ZDL','DELAY.ZDL','SPOOL.ZDL','NAM1AMPT.ZDL','OTHER.ZDL','NEWFX.ZDL']);
 assert.equal(p.list.length,4108);
 assert.equal(p.bytes,(0x70-0x60)+0x60);
});

test('new capture and cab slots skip IDs another effect on the pedal already has',async()=>{
 const NAMLoader=require('../nam_loader.js'),CabLoader=require('../cab_loader.js');
 const file=(name,fxid)=>({name,size:1,info:{gid:8,fxid,version:'1.00'}});
 // Captures in slots 1 and 17; Matujuice's GOOEY and DJFILTER on 501 and 502 (capture slots 18, 19);
 // a stock effect in another group on 503; a cab in slot 1 and another collection's effect on cab slot 2's 931.
 const files=[file('NAM1ampt.ZDL',900),file('NAM17ab.ZDL',500),file('GOOEY.ZDL',501),file('DJFILTER.ZDL',502),
              {name:'STOCK.ZDL',size:1,info:{gid:2,fxid:503,version:'1.00'}},file('C1CAB.ZDL',930),file('OTHER.ZDL',931)];
 const store={'namlite-captures-v1':JSON.stringify([{slot:3,shortName:'gone'}])};
 const logged=[];
 const c=context({NAMLoader,CabLoader,CAB_SLOTS:99,fsFiles:{files},fsAllIds:async()=>{},fsNamSay:()=>{},fsCabSay:()=>{},log:t=>logged.push(t),
                  localStorage:{getItem:k=>store[k]??null,setItem:(k,v)=>{store[k]=v;}}});
 vm.runInContext(['const namSlotOf=','const cabSlotOf='].map(k=>src.split('\n').find(l=>l.startsWith(k))).join('\n')+'\n'+fn('fsCaptures')+'\n'+fn('fsNewSlots'),c);
 // Slots 1 and 17 hold captures, 3 was made in this browser; 18 and 19 belong to GOOEY and DJFILTER.
 assert.deepEqual(Array.from(await c.fsNewSlots(false,15)),[2,4,5,6,7,8,9,10,11,12,13,14,15,16,20]);
 assert.deepEqual(Array.from(await c.fsNewSlots(false,1,18)),[2],'a preferred slot whose ID is taken is skipped');
 assert.deepEqual(Array.from(await c.fsNewSlots(false,1,3)),[3],'a preferred slot free of other effects is kept');
 assert.deepEqual(Array.from(await c.fsNewSlots(true,2)),[3,4],'cab slot 2 (931) is taken by OTHER.ZDL');
 assert(logged.some(t=>/GOOEY\.ZDL already has its ID 8\/501/.test(t)));
});

test("a slot swap moves MIDISTOMP's bus bits with the effect and leaves the rest of byte 17 with the slot",()=>{
 // Byte 17 of each 18-byte slot block in the decoded patch: bits 0-1 the slot's bus (they travel with the effect),
 // bits 2-6 mixer settings of that position (they stay), bit 7 zero (MIDISTOMP docs/dev/modwerk-research.md).
 // Raw bytes below hold its low 7 bits; encodePatch keeps them from the pedal's dump.
 const c=context();
 vm.runInContext(['const BITS=','const NAMIDX=','const NZBITS=','for(const slot of BITS)','  if(bf[2]===','const EMPTY146=','const MS_ROUTE='].map(k=>{const at=src.indexOf('\n'+k)+1;return src.slice(at,k==='const BITS='||k==='const EMPTY146='?src.indexOf('];',at)+2:src.indexOf('\n',at));}).join('\n')
  +'\n'+['getBits','setBits','decodePatch','encodePatch','swapNZBits'].map(fn).join('\n')+'\nthis.api={decodePatch,encodePatch,swapNZBits};',c);
 const {decodePatch,encodePatch,swapNZBits}=c.api;
 const base=Array.from({length:146},(_,i)=>i<5||i===145?[0xf0,0x52,0,0x61,0x28][i]??0xf7:(i*37+11)&0x7f);
 const routing=[25,46,66,87,107,128];
 for(const [a,b] of [[0,1],[2,5],[3,4]]){
  const p=decodePatch(base),t=p.fx[a];p.fx[a]=p.fx[b];p.fx[b]=t;
  const out=encodePatch(p,swapNZBits(base,a,b));
  assert.equal(out[routing[a]]&3,base[routing[b]]&3,'bus of slot '+(b+1)+' moved to '+(a+1));
  assert.equal(out[routing[b]]&3,base[routing[a]]&3,'bus of slot '+(a+1)+' moved to '+(b+1));
  assert.equal(out[routing[a]]&0x7c,base[routing[a]]&0x7c,'mixer bits stay at slot '+(a+1));
  assert.equal(out[routing[b]]&0x7c,base[routing[b]]&0x7c,'mixer bits stay at slot '+(b+1));
  for(const s of [0,1,2,3,4,5]) if(s!==a&&s!==b) assert.equal(out[routing[s]],base[routing[s]],'slot '+(s+1)+' untouched');
  assert.deepEqual(decodePatch(out).fx[a],decodePatch(base).fx[b],'the effect itself moved');
 }
});

test("MIDISTOMP's tag in the identity reply reads as MIDISTOMP, not as firmware other than 2.10",()=>{
 const c=context();
 vm.runInContext(['const msTag=','const fwLabel='].map(k=>{const at=src.indexOf('\n'+k)+1;return src.slice(at,src.indexOf('\n',at));}).join('\n')+'\nthis.api={msTag,fwLabel};',c);
 const {msTag,fwLabel}=c.api;
 assert.equal(msTag('M201'),'2.0.1');
 assert.equal(msTag('2.10'),null);
 assert.equal(msTag('1.10'),null);
 assert.equal(fwLabel({fw:'M201',midistomp:'2.0.1'}),'MIDISTOMP 2.0.1');
 assert.equal(fwLabel({fw:'2.10',midistomp:null}),'2.10');
});

test('the whole editor script compiles (no duplicate top-level names)',()=>{
 const scripts=[...src.matchAll(/<script>([\s\S]*?)<\/script>/g)].map(m=>m[1]);
 assert.ok(scripts.length>0);
 for(const code of scripts)assert.doesNotThrow(()=>new vm.Script(code));
});

test('a backup zip reads back whole for a restore',async()=>{
 const ZdlStrip=require('../zdl_strip.js');
 const c=context({Blob,TextEncoder,Uint8Array});vm.runInContext(fn('fsCrc')+'\n'+fn('fsZip'),c);
 const a=Array.from({length:3000},(_,i)=>i*7&255),list=Array(4108).fill(0);list[0]=0x3e;
 const zip=c.fsZip([{name:'files/A.ZDL',data:a},{name:'files/FLST_SEQ.ZDT',data:list},{name:'order.txt',data:[65,10]}]);
 const got=await ZdlStrip.unzipAll(new Uint8Array(await zip.arrayBuffer()),n=>/^files\/[^/]+$/.test(n));
 assert.deepEqual(got.map(e=>e.name),['files/A.ZDL','files/FLST_SEQ.ZDT']);
 assert.deepEqual(Array.from(got[0].data),a);assert.deepEqual(Array.from(got[1].data),list);
});
test('a slot whose values are impossible for its ID is named unknown, not that effect',()=>{
 // A user's MS-70CDR: Ba Boost reported under RackComp's ID with Ratio 10 (RackComp max 9).
 const rack={name:'RackComp',id:0x200002,params:[{name:'THRSH',max:50},{name:'Ratio',max:9},{name:'Level',max:150},{name:'ATTCK',max:9}]};
 const c=context({BYID:{[0x200002]:rack}});
 vm.runInContext(fn('misfit')+'\n'+fn('slotName'),c);
 const kobie=[1,0x200002,35,10,8,78,0,0,0,0,0];
 const mf=c.misfit(kobie);
 assert.equal(mf.param,'Ratio');assert.equal(mf.value,10);assert.equal(mf.max,9);
 assert.equal(c.slotName(kobie),"unknown 0x200002 (RackComp's ID)");
 const fine=[1,0x200002,35,9,78,8,0,0,0,0,0];
 assert.equal(c.misfit(fine),null);assert.equal(c.slotName(fine),'RackComp');
 assert.equal(c.slotName([0,0],'empty'),'empty');
 assert.equal(c.slotName([1,0x123]),'0x123');
});
test('probe builds install only from a local copy, with matching name and effect ID',()=>{
 const probes=[{name:'Chopdly',gid:8,fxid:947}];
 const load=host=>{const c=context({DB:{probes,legacy:[]},fsIndex:[],location:{hostname:host},RegExp});
  vm.runInContext(['const fsLocal=','const fsProbeName=','const fsRetired='].map(k=>src.split('\n').find(l=>l.startsWith(k))).join('\n')+'\n'+fn('fsProbe')+'\n'+fn('fsOurs'),c);return c;};
 const local=load('localhost');
 assert.equal(local.fsOurs('Chopdly.ZDL',{gid:8,fxid:947}),true);
 assert.equal(local.fsOurs('CHOPDLY.ZDL',{gid:8,fxid:947}),true);
 assert.equal(local.fsOurs('Chopdly.ZDL',{gid:8,fxid:946}),false);   // TapeEcho4's ID
 assert.equal(local.fsOurs('TapeEch4.ZDL',{gid:8,fxid:947}),false);
 assert.equal(load('themanro.github.io').fsOurs('Chopdly.ZDL',{gid:8,fxid:947}),false);
});

test('Zoom\'s own effects are removable only from their own list, only when in the effect list, and never by an aliasing ID',async()=>{
 const pid=(gid,fxid)=>(((fxid&63)<<17)|(((fxid>>6)&1)<<30)|(((fxid>>7)&7)<<8)|(gid<<1))>>>0;
 const DB={stock:[{name:'Hall',gid:9,fxid:5,id:pid(9,5),category:'Reverb'},{name:'LineSel',gid:4,fxid:1,id:pid(4,1),category:'Filter'}]};
 const fsIndex=[{file:'Spool.ZDL',name:'Spool',gid:8,fxid:914}];
 const head=(name,gid,fxid)=>({name,size:9000,info:{gid,fxid,version:'1.00'}});
 const files=[head('HALL.ZDL',9,5),head('SPOOL.ZDL',8,914),head('LINESEL.ZDL',4,1),head('ALIAS.ZDL',9,5+1024)];
 // The effect list (FLST_SEQ.ZDT) has HALL and SPOOL; LINESEL is a file the pedal keeps outside it.
 const list=[0x3e,0x3e,0x3e,0,9,...Array(8).fill(0),...Buffer.from('HALL.ZDL'),...Array(5).fill(0),0x3c,0x3c,0x3c,0,...Array(9).fill(0),
             0x3e,0x3e,0x3e,0,8,...Array(8).fill(0),...Buffer.from('SPOOL.ZDL'),...Array(4).fill(0),0x3c,0x3c,0x3c,0,...Array(9).fill(0)];
 const done=[];
 const c=context({DB,fsIndex,fsFiles:{files},String,fsCanWrite:()=>{},confirm:()=>true,fsKeepList:async()=>list.slice(),
  fsWrite:async n=>done.push('write '+n),fsDelete:async n=>done.push('delete '+n),fsSay:()=>{},fsScan:async()=>{}});
 vm.runInContext(['const fsRetired=','const fsLocal=','const fsProbeName=','const fsMaybeOurs=','const fsRecord=','const fsListHas=','const FS_LIST='].map(k=>src.split('\n').find(l=>l.startsWith(k))).join('\n')
  +'\nvar location={hostname:"example.org"};\n'+['fsProbe','fsOurs','fsZoomOf','fsRecords','fsListWithout','fsRemove_'].map(fn).join('\n'),c);
 assert.equal(c.fsZoomOf('HALL.ZDL',files[0].info).name,'Hall');
 assert.equal(c.fsZoomOf('SPOOL.ZDL',files[1].info),null,'ours is not Zoom\'s');
 assert.equal(c.fsZoomOf('ALIAS.ZDL',files[3].info),null,'an ID above 1023 is never taken for a stock one');
 await assert.rejects(c.fsRemove_('HALL.ZDL'),/not one of this project's effects/,'the plain remove still refuses Zoom\'s effects');
 await assert.rejects(c.fsRemove_('SPOOL.ZDL',{zoom:true}),/not one of Zoom's effects/);
 await assert.rejects(c.fsRemove_('LINESEL.ZDL',{zoom:true}),/not in the pedal's effect list/);
 assert.deepEqual(done,[],'nothing was written for a refused removal');
 assert.equal(await c.fsRemove_('HALL.ZDL',{zoom:true}),true);
 assert.deepEqual(done,['write FLST_SEQ.ZDT','delete HALL.ZDL']);
});
test('once the pedal is read, a slot menu lists only its effects and the one the slot has',()=>{
 const line=src.split('\n').find(l=>l.startsWith('const DB='));
 const el=tag=>({tag,children:[],label:'',value:'',textContent:'',disabled:false,appendChild(c){this.children.push(c);},set innerHTML(v){this.children=[];}});
 const c=context({document:{createElement:el},$:()=>null,BYID:{},patch:null,render:()=>{},fsHeads:new Map()});
 vm.runInContext(line+'\nlet fsInstalled=null;\n'+['const fsPatchId=','function fsSetInstalled'].map(k=>{const i=src.indexOf(k);return src.slice(i,src.indexOf('\n}',i)+2).split('\n')[0].startsWith('const')?src.slice(i,src.indexOf('\n',i)):src.slice(i,src.indexOf('\n}',i)+2);}).join('\n')+'\n'+fn('effectOptions')+'\nglobalThis.DB=DB;globalThis.fsPatchId=fsPatchId;',c);
 const names=sel=>sel.children.flatMap(g=>g.tag==='optgroup'?g.children.map(o=>o.textContent):[]);
 const arrakis=c.DB.custom.find(e=>e.name==='Arrakis'),stock=c.DB.stock[0],other=c.DB.stock[1];
 // Every DB effect's ID is the one fsPatchId gives its group and effect number.
 for(const e of [...c.DB.custom,...c.DB.stock])if(e.fxid<1024)assert.equal(c.fsPatchId(e),e.id>>>0,e.name);
 let sel=el('select');c.effectOptions(sel,0,0);assert(names(sel).length>100);
 // Arrakis and one of Zoom's on the pedal, plus a file whose header didn't read.
 assert.equal(c.fsSetInstalled([{name:'FLST_SEQ.ZDT',size:9},{name:'Arrakis.ZDL',size:1,info:{gid:8,fxid:473}},
  {name:'X.ZDL',size:1,info:{gid:stock.gid,fxid:stock.fxid}},{name:'Bad.ZDL',size:1,info:null}]),true);
 sel=el('select');c.effectOptions(sel,0,0);assert.deepEqual(names(sel).sort(),[arrakis.name,stock.name].sort());
 assert(sel.children.at(-1).disabled);
 sel=el('select');c.effectOptions(sel,0,other.id);assert(names(sel).includes(other.name));
 // A header not read yet: nothing is decided.
 assert.equal(c.fsSetInstalled([{name:'New.ZDL',size:1}]),false);
});
test('MIDISTOMP routing CCs land on the setting chosen, scaled as its mixer.S does (v2.0.4.2)',()=>{
 const c=context();vm.runInContext(['const mstSetting=','const mstPan='].map(k=>{const i=src.indexOf(k);return src.slice(i,src.indexOf('\n',i));}).join('\n')+'\n'+fn('mstValue')+';globalThis.mstSetting=mstSetting;globalThis.mstPan=mstPan;',c);
 for(const max of [1,2,3]){for(let t=0;t<=max;t++)assert.equal(c.mstSetting(c.mstValue(t,max),max),t,max+':'+t);
  assert.equal(c.mstValue(0,max),0);assert.equal(c.mstValue(max,max),127);}
 // A mono pedal scales Mode to Serial / Parallel: Parallel's value must not read as Split on it, or the reverse.
 assert.equal(c.mstSetting(c.mstValue(1,1),1),1);assert.equal(c.mstSetting(c.mstValue(1,3),3),1);
 // Levels: CC 84 is unity (user guide), 127 is 150; crossfades read like a pan.
 assert.equal(c.mstSetting(84,150),100);assert.equal(c.mstSetting(127,150),150);assert.equal(c.mstSetting(0,150),0);
 assert.equal(c.mstPan(c.mstSetting(c.mstValue(50,100),100)),'AB');assert.equal(c.mstPan(c.mstSetting(64,100)),'B2');assert.equal(c.mstPan(0),'A100');assert.equal(c.mstPan(100),'B100');assert.equal(c.mstPan(25),'A50');
});
test('MIDISTOMP routing: lanes and the dump’s mixer bits read and write as pages.c does; lanes stay in slot order',()=>{
 const c=context();
 vm.runInContext(src.split('\n').find(l=>l.startsWith('const MS_ROUTE='))+'\n'+fn('mstFromDump')+'\n'+fn('mstToDump')+'\n'+fn('mstCanMove')+'\n'+fn('mstMoveZones')+';this.api={mstFromDump,mstToDump,mstCanMove,mstMoveZones};',c);
 const {mstFromDump,mstToDump,mstCanMove,mstMoveZones}=c.api;
 const base=Array.from({length:146},(_,i)=>i<5||i===145?[0xf0,0x52,0,0x61,0x28][i]??0xf7:(i*37+11)&0x7f);
 // A stock patch (byte 17 all 0): every slot Pre, R levels unity, Stereo, nothing muted.
 const stock=base.slice();for(const i of [25,46,66,87,107,128])stock[i]=0;
 assert.deepEqual(JSON.parse(JSON.stringify(mstFromDump(stock))),{zones:[0,0,0,0,0,0],inR:100,mR:100,out:0,muteA:0,muteB:0,solo:0});
 const v={inR:120,mR:80,out:2,muteA:1,muteB:0,solo:2};
 const d=mstToDump(base,[0,1,1,2,3,3],v);
 assert.deepEqual(JSON.parse(JSON.stringify(mstFromDump(d))),{zones:[0,1,1,2,3,3],...v});
 for(let k=0;k<146;k++)if(![25,46,66,87,107,128].includes(k))assert.equal(d[k],base[k],'byte '+k);
 for(const i of [25,46,66,87,107,128])assert(d[i]<128);
 assert.equal((d[128]>>6)&1,1);   // the 5-bit chunk layout marker
 // Moves that keep each lane's slots together are allowed; one that would split a lane isn't.
 const z=[0,1,1,2,3,3];
 assert.equal(mstCanMove(z,2,2),true);assert.equal(mstCanMove(z,1,2),false);assert.equal(mstCanMove(z,0,1),true);
 assert.equal(mstCanMove(z,3,3),true);assert.equal(mstCanMove(z,4,2),true);assert.equal(mstCanMove(z,5,0),false);
 // Empty slots play nothing: they don't block a move and go along with it (two effects, four empties, all Pre).
 const pre=[0,0,0,0,0,0],empty=[false,false,true,true,true,true];
 assert.equal(mstCanMove(pre,1,1),false);assert.equal(mstCanMove(pre,1,1,empty),true);
 assert.deepEqual(Array.from(mstMoveZones(pre,1,1,empty)),[0,1,1,1,1,1]);
 assert.deepEqual(Array.from(mstMoveZones([0,1,1,1,1,1],1,2,empty)),[0,2,2,2,2,2]);
 assert.deepEqual(Array.from(mstMoveZones([0,2,2,2,2,2],0,1,empty)),[1,2,2,2,2,2]);
 // An effect still can't jump over another: Deform past Cloud.
 assert.equal(mstCanMove([0,1,1,1,1,1],0,2,empty),false);
});
test('program changes follow MIDISTOMP’s PROG CH START NO.: PC 1 loads patch 1 there, PC 0 on Zoom’s firmware',()=>{
 let start=null;const c=context({localStorage:{getItem:k=>k==='pe_mst_pcstart'?start:k==='pe_mst_channel'?'3':null}});
 vm.runInContext(fn('pcStartsAt1')+'\n'+fn('pcMessage')+';var PEDAL_ID=null;',c);
 c.PEDAL_ID={id:0x61,midistomp:null};assert.deepEqual(Array.from(c.pcMessage(0)),[0xc0,0]);assert.deepEqual(Array.from(c.pcMessage(49)),[0xc0,49]);
 c.PEDAL_ID={id:0x61,midistomp:'2.0.4'};
 assert.deepEqual(Array.from(c.pcMessage(0)),[0xc2,1]);assert.deepEqual(Array.from(c.pcMessage(49)),[0xc2,50]);
 start='0';assert.deepEqual(Array.from(c.pcMessage(0)),[0xc2,0]);
});
test('G1on patches (issue #13): the name comes out of the 134-byte dump',()=>{
 const c=context();vm.runInContext(fn('g1Unpack')+'\n'+fn('g1Name'),c);
 const hex=h=>h.split(' ').map(x=>parseInt(x,16));
 // Two of the reporter's dumps (G1on 1.21, 1 December 2026).
 const anti=hex('F0 52 00 63 28 48 21 00 00 42 04 00 00 00 64 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 40 00 64 00 00 00 00 00 00 00 00 00 00 41 6E 74 69 00 4E 6F 69 73 65 20 00 F7');
 const vib=hex('F0 52 00 63 28 0A 6B 00 00 02 09 70 00 10 06 00 00 0C 00 00 00 00 00 00 00 00 01 02 00 52 4C 0F 70 00 48 60 00 00 0F 00 00 00 00 00 00 20 00 21 00 00 42 03 08 00 00 64 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 60 00 64 00 00 00 00 00 00 00 00 00 01 56 69 62 72 00 61 74 6F 20 20 20 00 F7');
 assert.equal(anti.length,134);assert.equal(c.g1Name(anti),'AntiNoise');assert.equal(c.g1Name(vib),'Vibrato');
 assert.equal(c.g1Unpack(anti).length,112);
 assert.equal(c.g1Name(anti.slice(0,133)),null);assert.equal(c.g1Name(null),null);
});
test('Connect reads the effects and all fifty patches itself, inside its own MIDI lock',async()=>{
 let effects=0,bank=0,refused=0;
 const el={textContent:'',value:'',hidden:false,classList:{toggle(){},add(){},remove(){}},querySelector:()=>null,setAttribute(){},appendChild(){}};
 const out={name:'ZOOM MS Series',state:'connected',connection:'open',send(){}};
 const inp={name:'ZOOM MS Series',state:'connected',connection:'open',open:async()=>{}};
 const c=context({navigator:{requestMIDIAccess:async()=>({inputs:new Map([['i',inp]]),outputs:new Map([['o',out]])})},
  $:()=>el,refreshCtrlInputs(){},bindCtrlInput(){},log(){},onMidi(){},fwCheck(){},updateActionState(){},fwLabel:()=>'',
  send(m){if(m[0]===0xf0&&m[1]===0x7e)c.PEDAL_ID={id:0x61,model:'MS-70CDR',fw:'2.10'};},
  reread:async()=>{c.patch={name:'P'};},fsReadInstalled:async()=>{effects++;c.fsInstalled=new Set([1]);},
  readAll:async()=>{bank++;c.library[0]={name:'P'};},banner:t=>{if(/in progress/.test(t))refused++;},
  loaderOpen(){},loaderStep(){},loaderClose:async()=>{},cancelDump(){},sleep:async()=>{},
  PEDAL_ID:null,patch:null,DEVID:0x61,library:[],fsInstalled:null,nextSend:0,quietApply:false,autoApplyPending:false,connecting:false});
 vm.runInContext(fn('midiAction')+'\n'+fn('connect')+';globalThis.go=midiAction(connect);',c);
 await c.go();
 assert.equal(refused,0);assert.equal(effects,1);assert.equal(bank,1);
});
test('MIDISTOMP routing: a move that would break slot order reorders the effects instead',()=>{
 const c=context();vm.runInContext(fn('mstReorder')+';this.api={mstReorder};',c);const {mstReorder}=c.api;
 const empty=[false,false,true,true,true,true];
 // Deform (1) in A, Cloud (2) in B; Cloud to Pre: Cloud first, then Deform, still in A.
 let r=mstReorder([1,2,2,2,2,2],1,0,empty);
 assert.deepEqual(Array.from(r.order),[1,0,2,3,4,5]);assert.deepEqual(Array.from(r.zones.slice(0,2)),[0,1]);
 // Three effects all in Pre; the first to Post goes last.
 r=mstReorder([0,0,0,0,0,0],0,3,[false,false,false,true,true,true]);
 assert.deepEqual(Array.from(r.order),[1,2,0,3,4,5]);assert.deepEqual(Array.from(r.zones.slice(0,3)),[0,0,3]);
 // Pre, A, B, Post: the Post one back to A arrives at A's end, the side it came from.
 r=mstReorder([0,1,2,3,3,3],3,1,[false,false,false,false,true,true]);
 assert.deepEqual(Array.from(r.order),[0,1,3,2,4,5]);assert.deepEqual(Array.from(r.zones.slice(0,4)),[0,1,1,2]);
 // Zones come out in slot order every time.
 for(const zs of [[1,2,2,2,2,2],[0,1,2,3,3,3],[2,2,0,0,0,0]])for(let s=0;s<3;s++)for(let z=0;z<4;z++){
  const q=mstReorder(zs,s,z,[false,false,false,true,true,true]).zones.slice(0,3);for(let k=1;k<3;k++)assert(q[k]>=q[k-1],JSON.stringify([zs,s,z,q]));}
});
test('G1on patches (issue #13): effects and knobs decode as the reporter’s single-change dumps show',()=>{
 const line=src.split('\n').find(l=>l.startsWith('const DB='));
 const c=context();vm.runInContext(line+'\n'+src.split('\n').find(l=>l.startsWith('const G1_KNOBS='))+'\n'+fn('g1Unpack')+'\n'+fn('g1Name')+'\n'+fn('g1Decode')+';globalThis.DB=DB;',c);
 const byId=new Map(c.DB.stock.map(e=>[e.id>>>0,e]));
 const hex=h=>h.split(' ').map(x=>parseInt(x,16));
 const tail=' 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 40 00 64 00 00 00 00 00 00 00 00 00 00 45 6D 70 74 00 79 20 20 20 20 20 00 F7';
 const cases=[
  ['F0 52 00 63 28 40 21 00 00 42 02 08 00 00 64 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 40 00 64 00 00 00 00 00 00 00 00 00 00 45 6D 70 74 00 79 20 20 20 20 20 00 F7','ZNR',1,[9,1,100]],
  ['F0 52 00 63 28 42 21 01 00 10 05 10 01 00 5E 41 06 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 40 00 64 00 00 00 00 00 00 00 00 00 00 45 6D 70 74 00 79 20 20 20 20 20 00 F7','TapeEcho3',1,[20,50,350,50]],
  ['F0 52 00 63 28 02 11 00 00 46 14 10 01 00 64 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 40 00 64 00 00 00 00 00 00 00 00 00 00 45 6D 70 74 00 79 20 20 20 20 20 00 F7','Booster',1,[81,50,100]],
  ['F0 52 00 63 28 02 10 00 00 46 14 10 01 00 64 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 40 00 64 00 00 00 00 00 00 00 00 00 00 45 6D 70 74 00 79 20 20 20 20 20 00 F7','Booster',0,[81,50,100]],
 ];
 for(const [h,name,on,knobs] of cases){
  const p=c.g1Decode(hex(h));
  assert.equal(p.name,'Empty');assert.equal(p.g1,true);
  assert.equal(byId.get(p.fx[0][1])?.name,name);assert.equal(p.fx[0][0],on);
  assert.deepEqual(Array.from(p.fx[0].slice(2,2+knobs.length)),knobs);
  for(let s=1;s<6;s++)assert.equal(p.fx[s][1],0);
 }
});
test('B1on patches (issue #15): the G1on’s format, its bass drives in group 1 found by bits 21-24',()=>{
 const line=k=>src.split('\n').find(l=>l.startsWith(k));
 const c=context({DEVID:0x65});vm.runInContext(line('const DB=')+'\n'+line('const G1_KNOBS=')+'\n'+line('const G1_EMPTY=')+'\n'+['g1Unpack','g1Pack','g1Name','g1Decode','g1Encode','patchLen'].map(fn).join('\n')+';globalThis.DB=DB;',c);
 assert.equal(c.patchLen(),134);assert.equal(vm.runInContext('bankSize()',c),100);
 const byId=new Map(c.DB.stock.map(e=>[e.id>>>0,e]));
 const hex=h=>h.split(' ').map(x=>parseInt(x,16));
 // The reporter's dumps (B1on 1.21, 21 November 2026): A0, A1, and four with bass drives.
 const D={
  '01':'f0 52 00 65 28 10 21 00 40 02 03 50 00 10 0a 00 4a 23 28 02 00 00 00 00 00 00 21 00 20 42 0a 02 50 00 0c 00 01 00 25 03 00 00 00 00 64 00 00 21 00 20 0a 03 70 14 00 0c 60 01 45 04 20 00 00 00 00 64 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 60 00 32 04 00 00 00 20 03 00 00 00 00 55 4b 20 47 00 72 6f 6f 76 65 20 00 f7',
  '02':'f0 52 00 65 28 40 21 00 00 42 05 08 00 00 64 00 00 00 00 00 00 00 00 00 00 00 60 01 00 03 50 06 58 02 64 00 02 00 0c 00 00 00 00 00 00 05 00 00 01 00 10 35 70 04 00 50 40 03 01 0c 00 00 00 00 00 00 00 00 02 01 00 0c 19 00 00 64 60 00 00 0f 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 64 04 00 00 00 20 03 00 00 00 00 53 4c 41 50 00 20 20 20 20 20 20 00 f7',
  '05':'f0 52 00 65 28 18 41 00 00 02 01 20 00 00 1d 60 04 00 00 00 00 01 00 00 00 00 21 00 40 41 42 02 40 00 0b 20 44 20 29 67 00 00 00 00 00 04 00 31 00 00 04 02 50 16 00 09 00 21 01 01 41 00 10 00 00 00 00 21 00 01 20 0a 02 40 00 09 20 60 41 02 0c 60 00 00 00 00 64 00 01 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 5a 04 00 00 00 20 03 00 00 00 00 72 75 66 66 00 20 20 20 20 20 20 00 f7',
  '31':'f0 52 00 65 28 00 6b 00 00 02 08 20 01 10 09 00 00 0c 00 00 00 05 00 00 00 00 01 00 40 00 02 0f 00 00 23 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 40 00 64 04 00 00 00 20 03 00 00 00 00 53 74 75 64 00 69 6f 20 20 20 20 00 f7',
  '38':'f0 52 00 65 28 02 71 01 00 0c 0c 30 00 30 50 20 00 0c 00 00 00 00 00 00 00 00 41 00 00 40 02 0b 48 00 64 00 00 00 00 00 00 00 00 00 00 28 00 41 00 40 02 0f 50 03 00 64 60 40 22 62 20 00 01 00 00 18 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 60 00 64 04 00 00 00 20 03 00 00 00 00 4c 6f 77 20 00 46 69 20 20 20 20 00 f7',
  '41':'f0 52 00 65 28 00 21 00 20 0a 03 70 00 28 0c 60 01 45 04 00 00 01 00 00 64 00 21 00 00 42 42 08 50 00 08 40 03 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 40 00 3c 04 00 00 00 20 03 00 00 00 00 43 61 70 70 00 6e 20 48 6f 6f 6b 00 f7'
 };
 const fx=p=>JSON.parse(JSON.stringify(p.fx.slice(0,5).filter(f=>f[1]).map(f=>[f[0],byId.get(f[1]>>>0)?.name,f.slice(2,2+byId.get(f[1]>>>0).params.length)])));
 // A0 and A1 as the pedal shows them (the reporter's tables); the DB's display offsets give Bass 2, Mid_F 200 Hz and the rest.
 let p=c.g1Decode(hex(D['01']));assert.equal(p.name,'UK Groove');assert.equal(p.maxfx,3);
 assert.deepEqual(fx(p),[[1,'BassDrive',[12,10,10,80,30,65,17]],[1,'SVT',[10,10,12,12,40,25,0,0,50]],[1,'SVT',[12,14,12,15,40,38,0,1,50]]]);
 p=c.g1Decode(hex(D['02']));assert.equal(p.name,'SLAP');assert.equal(p.maxfx,4);
 assert.deepEqual(fx(p).map(f=>[f[0],f[1]]),[[1,'ZNR'],[0,'TrgHldDly'],[0,'PitchDly'],[0,'Vibrato']]);
 assert.deepEqual(fx(c.g1Decode(hex(D['05']))).map(f=>f[1]),['Bass OD','BassDrive','Ba GEQ','SVT']);
 assert.deepEqual(fx(c.g1Decode(hex(D['31']))).map(f=>f[1]),['160 Comp','DI5']);
 assert.deepEqual(fx(c.g1Decode(hex(D['38']))).map(f=>f[1]),['Ba Ensmbl','M Comp','AC Bs Pre']);
 assert.deepEqual(fx(c.g1Decode(hex(D['41']))).map(f=>f[1]),['SVT','Ba Boost']);
 for(const h of Object.values(D)){
  const d=hex(h);p=c.g1Decode(d);
  for(const [,name,k] of fx(p)){const e=c.DB.stock.find(x=>x.name===name);e.params.forEach((q,i)=>q.max>0&&assert(k[i]<=q.max,name+' '+q.name));}
  assert.deepEqual(Array.from(c.g1Encode(p,d)),d);                       // written back byte for byte
  assert.deepEqual(c.g1Decode(c.g1Encode(p,null)).fx,p.fx);               // and onto a blank patch, the drives' bits included
 }
});
test('MIDISTOMP routing: a drop places the effect at that spot in the lane',()=>{
 const c=context();vm.runInContext(fn('mstPlace')+';this.api={mstPlace};',c);const {mstPlace}=c.api;
 const e3=[false,false,false,true,true,true];
 // Three effects in Pre: drag the first between the other two, then to the end.
 assert.deepEqual(Array.from(mstPlace([0,0,0,0,0,0],0,0,1,e3).order),[1,0,2,3,4,5]);
 assert.deepEqual(Array.from(mstPlace([0,0,0,0,0,0],0,0,9,e3).order),[1,2,0,3,4,5]);
 // Deform (Pre) into A ahead of Cloud: order kept, Deform's lane changes.
 let r=mstPlace([0,1,2,0,0,0],0,1,0,e3);assert.deepEqual(Array.from(r.order),[0,1,2,3,4,5]);assert.deepEqual(Array.from(r.zones.slice(0,3)),[1,1,2]);
 // Into B after the B effect: goes last.
 r=mstPlace([0,1,2,0,0,0],0,2,1,e3);assert.deepEqual(Array.from(r.order),[1,2,0,3,4,5]);assert.deepEqual(Array.from(r.zones.slice(0,3)),[1,2,2]);
});
test('G1on writes (issue #13): the encoder gives back the reporter’s own dumps, knob and on/off changes included',()=>{
 const line=k=>src.split('\n').find(l=>l.startsWith(k));
 const c=context({DEVID:0x63});vm.runInContext(line('const DB=')+'\n'+line('const G1_KNOBS=')+'\n'+line('const G1_EMPTY=')+'\n'+['g1Unpack','g1Pack','g1Name','g1Decode','g1Encode','g1SwapBlocks'].map(fn).join('\n')+';globalThis.DB=DB;globalThis.G1_EMPTY=G1_EMPTY;',c);
 const hex=h=>h.split(' ').map(x=>parseInt(x,16));
 const znr=hex('F0 52 00 63 28 40 21 00 00 42 02 08 00 00 64 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 40 00 64 00 00 00 00 00 00 00 00 00 00 45 6D 70 74 00 79 20 20 20 20 20 00 F7');
 const tape=hex('F0 52 00 63 28 42 21 01 00 10 05 10 01 00 5E 41 06 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 40 00 64 00 00 00 00 00 00 00 00 00 00 45 6D 70 74 00 79 20 20 20 20 20 00 F7');
 const b80=hex('F0 52 00 63 28 02 11 00 00 06 14 10 01 00 64 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 40 00 64 00 00 00 00 00 00 00 00 00 00 45 6D 70 74 00 79 20 20 20 20 20 00 F7');
 const b81=hex('F0 52 00 63 28 02 11 00 00 46 14 10 01 00 64 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 40 00 64 00 00 00 00 00 00 00 00 00 00 45 6D 70 74 00 79 20 20 20 20 20 00 F7');
 const off=hex('F0 52 00 63 28 02 10 00 00 46 14 10 01 00 64 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 40 00 64 00 00 00 00 00 00 00 00 00 00 45 6D 70 74 00 79 20 20 20 20 20 00 F7');
 const vib=hex('F0 52 00 63 28 0A 6B 00 00 02 09 70 00 10 06 00 00 0C 00 00 00 00 00 00 00 00 01 02 00 52 4C 0F 70 00 48 60 00 00 0F 00 00 00 00 00 00 20 00 21 00 00 42 03 08 00 00 64 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 60 00 64 00 00 00 00 00 00 00 00 00 01 56 69 62 72 00 61 74 6F 20 20 20 00 F7');
 for(const d of [znr,tape,b80,b81,off,vib])assert.deepEqual(Array.from(c.g1Encode(c.g1Decode(d),d)),d);
 // Gain 80 -> 81 and slot 1 off, as the reporter turned them on the pedal.
 let p=c.g1Decode(b80);p.fx[0][2]=81;assert.deepEqual(Array.from(c.g1Encode(p,b80)),b81);
 p=c.g1Decode(b81);p.fx[0][0]=0;assert.deepEqual(Array.from(c.g1Encode(p,b81)),off);
 // ToneLib's write: ZNR in slot 2 of a blank patch, named Test. Same slots and name from the blank base.
 const tone=hex('F0 52 00 63 28 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 04 00 00 00 00 21 00 00 00 42 02 08 00 64 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 40 00 64 00 00 00 00 00 00 00 00 00 00 54 65 73 74 00 20 20 20 20 20 20 00 F7');
 p=c.g1Decode(c.G1_EMPTY);p.name='Test';p.fx[1]=c.g1Decode(tone).fx[1].slice();
 const mine=c.g1Unpack(c.g1Encode(p,c.G1_EMPTY)),theirs=c.g1Unpack(tone);
 assert.deepEqual(mine.slice(0,90),theirs.slice(0,90));assert.deepEqual(mine.slice(101,112),theirs.slice(101,112));
 // ToneLib raised the slot count (byte 90 bits 5-7) to 2 for its slot 2, as the encoder now does.
 assert.equal(mine[90],theirs[90]);assert.equal(c.g1Decode(tone).maxfx,2);
 // The reporter's "Test 2": effects in slots 2 and 3 the pedal never showed, its count left at 1.
 const t2=hex('f0 52 00 63 28 48 21 00 00 42 03 08 00 00 5b 00 00 00 00 00 00 00 00 00 00 00 41 01 00 13 0c 14 68 00 3c 60 00 00 0c 00 00 00 00 00 00 21 00 41 00 00 06 0a 10 00 01 64 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 20 00 64 00 00 00 00 00 00 00 00 00 00 54 65 73 74 00 20 32 20 20 20 20 00 f7');
 assert.equal(c.g1Decode(t2).maxfx,1);assert.equal(c.g1Decode(c.g1Encode(c.g1Decode(t2),t2)).maxfx,3);
 // Never lowered: clearing slot 3 keeps the count.
 p=c.g1Decode(c.g1Encode(c.g1Decode(t2),t2));p.fx[2]=Array(11).fill(0);assert.equal(c.g1Decode(c.g1Encode(p,c.g1Encode(c.g1Decode(t2),t2))).maxfx,3);
 // A rename of a stored patch (libRename, another slot) changes the name bytes only.
 p=c.g1Decode(vib);p.name='Other';const rn=Array.from(c.g1Encode(p,vib));
 assert.equal(rn.length,134);assert.equal(c.g1Name(rn),'Other');
 assert.deepEqual([...Array(134).keys()].filter(i=>rn[i]!==vib[i]).filter(i=>i<117),[]);
 // A swap moves both blocks whole.
 const sw=c.g1Decode(c.g1SwapBlocks(vib,0,1));assert.equal(sw.fx[0][1],c.g1Decode(vib).fx[1][1]);assert.equal(sw.fx[1][1],c.g1Decode(vib).fx[0][1]);
});
test('Connect’s effects read fills the Effects drawer, so opening it reads nothing more',async()=>{
 let lists=0,heads=0;
 const files=()=>[{name:'FLST_SEQ.ZDT',size:9},{name:'Aurora.ZDL',size:23462},{name:'ZNR.ZDL',size:5000}];
 const c=context({midiOut:{},DEVID:0x61,busy:false,actionCancelled:false,fsInstalled:null,fsFiles:null,fsIndex:[],fsStock:null,fsZoomShown:false,
  fsHeads:new Map(),LOADER:{},patch:null,
  fsLoadIndex:async()=>{},fsHeadsLoad(){},fsList:async()=>{lists++;return files();},
  fsHead:async f=>{heads++;return f.name==='Aurora.ZDL'?{gid:8,fxid:424,version:'0.01'}:{gid:1,fxid:80,version:'1.00'};},
  fsAsk:async()=>[0xf0,0x52,0,0x61,0x60,0x04,0,0,0,0,0,0,0,0,0,0,0x10,0x20,0,0,0xf7],
  fsRender(){},fsRenderNam(){},fxCheckRender(){},fsRoom:()=>null,fsSay(){},banner(){},log(){},loaderProgress(){},render(){},
  $:()=>({textContent:''})});
 vm.runInContext(['fsSetInstalled','fsShowFiles','fsReadInstalled'].map(fn).join('\n')+'\n'+src.split('\n').find(l=>l.startsWith('const fsPatchId='))+';globalThis.state=()=>({fsFiles,fsInstalled});',c);
 await c.fsReadInstalled();
 const s=c.state();
 assert.equal(lists,1);assert.equal(heads,2);
 assert(s.fsFiles&&s.fsFiles.files.length===3,'the drawer has the pedal’s files');
 assert.equal(s.fsFiles.files.find(f=>f.name==='Aurora.ZDL').info.fxid,424);
 assert(s.fsInstalled&&s.fsInstalled.size===2);
});
test('presets: save a slot’s knobs under a name, load them back, Default gives the effect’s own values',()=>{
 const store={};const set=[];let applied=0;const notes=[];
 const els=[];const mk=tag=>{const el={tag,children:[],options:[],value:'',hidden:false,textContent:'',title:'',attrs:{},
   setAttribute(k,v){this.attrs[k]=v;},appendChild(c){this.children.push(c);if(tag==='select')this.options.push(c);},append(...c){c.forEach(x=>this.appendChild(x));},
   set textContent(v){this._t=v;if(v==='')this.children=[],this.options=[];},get textContent(){return this._t;}};els.push(el);return el;};
 const e={id:1077019408,name:'Aurora',params:[{name:'Decay',max:100,default:55},{name:'Tone',max:100,default:55}]};
 const knob=k=>({_setNorm:n=>set.push([k,Math.round(n*100)])});
 const c=context({document:{createElement:mk},localStorage:{getItem:k=>store[k]??null,setItem:(k,v)=>{store[k]=v;}},
  patch:{fx:[[1,e.id,70,20]]},KNOBREG:[[knob(0),knob(1)]],liveEditable:()=>false,autoApplyMaybe:()=>applied++,
  banner:t=>notes.push(t),prompt:()=>'Big wash',confirm:()=>true,editingBlocked:()=>false});
 vm.runInContext(['presetStore','presetWrite','presetList','presetLoad','presetBar'].map(fn).join('\n')+';var presetPicked=[];const PRESET_KEY="pe_presets_v1";',c);
 const bar=c.presetBar(0,e);const [pick,save,del]=bar.children;
 save.onclick();
 assert.deepEqual(JSON.parse(store.pe_presets_v1).Aurora,[{name:'Big wash',values:[70,20]}]);
 assert.match(notes.at(-1),/Saved the Aurora preset “Big wash”/);
 pick.value='\u0000default';pick.onchange();
 assert.deepEqual(set.splice(0),[[0,55],[1,55]]);assert.equal(applied,1);
 pick.value='Big wash';pick.onchange();
 assert.deepEqual(set.splice(0),[[0,70],[1,20]]);
 del.onclick();assert.equal(JSON.parse(store.pe_presets_v1).Aurora,undefined);
});
test('modulation is saved with its patch (by name and effects) and comes back with it',()=>{
 const store={};
 const c=context({localStorage:{getItem:k=>store[k]??null,setItem:(k,v)=>{store[k]=v;},removeItem:k=>{delete store[k];}},banner(){},
  patch:{name:'A',fx:[[1,10],[1,20],[0,0],[0,0],[0,0],[0,0]]}});
 vm.runInContext(['modPatchKey','modPatchStore','modSave','modLoad'].map(fn).join('\n')+';const MOD_PATCHES="pe_mod_patches_v1";'
  +'var MOD={sources:[{id:"lfo1",shape:"sine",rate:30,depth:40},{id:"rnd",shape:"random",rate:45,depth:25}],cables:[]};globalThis.M=()=>MOD;',c);
 const M=c.M();
 M.cables.push({src:'lfo1',slot:1,k:3,id:20});M.sources[0].rate=77;c.modSave();
 M.cables.length=0;M.sources[0].rate=30;
 c.patch={name:'B',fx:[[1,10],[1,20],[0,0],[0,0],[0,0],[0,0]]};
 assert.equal(c.modLoad(c.modPatchKey()),false);
 c.patch={name:'A',fx:[[1,10],[1,20],[0,0],[0,0],[0,0],[0,0]]};
 assert.equal(c.modLoad(c.modPatchKey()),true);
 assert.deepEqual(JSON.parse(JSON.stringify(M.cables)),[{src:'lfo1',slot:1,k:3,id:20}]);assert.equal(M.sources[0].rate,77);
 // the same name with another effect in that slot: that cable doesn't come back
 c.patch={name:'A',fx:[[1,10],[1,99],[0,0],[0,0],[0,0],[0,0]]};
 assert.equal(c.modLoad('A|a,k,0,0,0,0'),true);assert.equal(M.cables.length,0);
 // no cables left: the patch's entry goes
 c.patch={name:'A',fx:[[1,10],[1,20],[0,0],[0,0],[0,0],[0,0]]};M.cables.length=0;c.modSave();
 assert.deepEqual(JSON.parse(store.pe_mod_patches_v1),{});
});
test('a file read whose block fails its checksum is read again, and progress is not counted twice',async()=>{
 const c=context({fsAsk:null});
 const a=src.indexOf('const fsName='),z=src.indexOf('\n}',src.indexOf('async function fsReadOnce('))+2;
 vm.runInContext(src.slice(a,z).replace(/const (\w+)=/g,'var $1='),c);
 const file=Array.from({length:700},(_,i)=>(i*37)&0xff), blocks=[file.slice(0,512),file.slice(512)];
 const chunk=(data,bad)=>{const crc=(c.fsCrc(data)^0xffffffff)>>>0;
  const d=[0x52,0,0x6e,0x60,0x04,0x22,0,0,data.length&0x7f,data.length>>7,...c.fsPack(data),crc&0x7f,(crc>>>7)&0x7f,(crc>>>14)&0x7f,(crc>>>21)&0x7f,(crc>>>28)&0x0f];
  if(bad)d[20]^=1;return [0xf0,...d,0xf7];};
 const run=(badReads)=>{let reads=0,blk=0,next=null,opens=0;
  c.fsAsk=async b=>{if(b[1]===0x20){opens++;reads++;blk=0;}
   if(b[1]===0x22){next=blk<blocks.length?chunk(blocks[blk],reads<=badReads&&blk===1):[0xf0,0x52,0,0x6e,0x60,0x04,0x22,0,0,0,0,0xf7];blk++;return [0xf0,0xf7];}
   if(b[1]===0x05&&next){const r=next;next=null;return r;}return [0xf0,0xf7];};
  return ()=>opens;};
 let opens=run(1),done=0;
 assert.deepEqual([...await c.fsRead('HORIZON.ZDL',256,n=>{done+=n;})],file);
 assert.equal(opens(),2);assert.equal(done,700);
 opens=run(5);
 await assert.rejects(c.fsRead('HORIZON.ZDL'),/failed its checksum 3 times.*Modwerk/);
 assert.equal(opens(),3);
});
test('third-party .ZDLs on the pedal: zdlParseEffect decodes real knobs/cost/cover, caches in localStorage, and resolves shared fxids per pedal',async()=>{
 const path=require('node:path');
 const btoa=s=>Buffer.from(s,'latin1').toString('base64');
 const line=k=>src.split('\n').find(l=>l.startsWith(k));
 const store={};
 const el=tag=>({tag,children:[],label:'',value:'',textContent:'',disabled:false,appendChild(ch){this.children.push(ch);},set innerHTML(_){this.children=[];}});
 const index=JSON.parse(fs.readFileSync(path.join(__dirname,'../../dist/index.json'),'utf8')).effects;
 const c=context({btoa,Uint8Array,DataView,Object,JSON,DEVID:0x61,midiOut:{},patch:null,render:()=>{},$:()=>null,
  document:{createElement:el},location:{hostname:'example.com'},fsHeads:new Map(),fsIndex:index,
  localStorage:{getItem:k=>store[k]??null,setItem:(k,v)=>{store[k]=v;}}});
 vm.runInContext([
  line('const DB='),
  src.slice(src.indexOf('(function expandGeneratedSlots()'),src.indexOf('})();',src.indexOf('(function expandGeneratedSlots()'))+5),
  'const BYID={};let fsExternalFx=[];',
  fn('rebuildById'),'rebuildById();',
  fn('fsInfo'),
  line('const fsRetired='),line('const fsLocal='),line('const fsProbeName='),fn('fsProbe'),fn('fsOurs'),line('const fsMaybeOurs='),fn('fsZoomOf'),
  line('const ZDL_CATS='),fn('zdlCoverB64'),fn('zdlParseEffect'),line('const fsIsThirdParty='),
  'let fsInstalled=null,fsHeadsFor=null;',
  line('const fsHeadsKey='),line('const fsKeepHead='),fn('fsHeadsLoad'),fn('fsHeadsSave'),line('const fsPatchId='),
  fn('fsHead'),fn('fsSetInstalled'),fn('effectOptions'),
  'globalThis.api={DB,BYID,zdlParseEffect,zdlCoverB64,fsPatchId,fsHead,fsHeadsLoad,fsSetInstalled,effectOptions,resetHeads:()=>{fsHeads.clear();fsHeadsFor=null;}};'
 ].join('\n'),c);
 const {api}=c;

 // 1. Byte-accurate parity against shipped dist/*.ZDL binaries (Aurora, Cloud, GridDly).
 for(const stem of ['Aurora','Cloud','GridDly']){
  const raw=fs.readFileSync(path.join(__dirname,'../../dist/'+stem+'.ZDL'));
  const got=api.zdlParseEffect(raw),want=api.DB.custom.find(e=>e.name===stem);
  assert.equal(got.name,want.name);
  assert.equal(got.gid,want.gid);
  assert.equal(got.fxid,want.fxid);
  assert.equal(got.id,want.id);
  assert.equal(got.cost,want.cost);
  assert.equal(got.cover,want.cover);
  assert.deepEqual(JSON.parse(JSON.stringify(got.params)),JSON.parse(JSON.stringify(want.params.map(({name,max,default:d})=>({name,max,default:d})))));
 }

 // 2. Offline / before reading a pedal: shared IDs 8/501 and 8/497 stay on the repo's own entries.
 const id501=api.fsPatchId({gid:8,fxid:501}),id497=api.fsPatchId({gid:8,fxid:497});
 assert.equal(api.BYID[id501].name,'NAMLite — capture 18');
 assert.equal(api.BYID[id497].name,'Carillon (old 497)');

 // 3. Build two third-party .ZDLs from a real ZDL binary by patching fxid + descriptor name/knobs.
 function makeThirdPartyZdl(fxid,effName,knobs){
  const b=Uint8Array.from(fs.readFileSync(path.join(__dirname,'../../dist/Galactic.ZDL')));
  b[0x3c]=8;b[0x40]=fxid&0xff;b[0x41]=(fxid>>8)&0xff;
  const sig=[0x4f,0x6e,0x4f,0x66,0x66,0];
  let at=-1;for(let i=0;i+0x60<=b.length;i++)if(sig.every((v,k)=>b[i+k]===v)&&(b[i+0x3c]===0xff&&b[i+0x3f]===0xff)){at=i;break;}
  assert(at>0);
  const v=new DataView(b.buffer);
  const putName=(off,s)=>{b.fill(0,off,off+10);for(let i=0;i<Math.min(9,s.length);i++)b[off+i]=s.charCodeAt(i);};
  putName(at+0x30,effName);
  knobs.forEach(([nm,mx,df],idx)=>{
   const o=at+(idx+2)*0x30;putName(o,nm);
   v.setUint32(o+0x0c,mx,true);v.setUint32(o+0x10,df,true);
   v.setUint32(o+0x2c,idx===knobs.length-1?4:0,true);
  });
  return b;
 }
 const uroBytes=makeThirdPartyZdl(501,'Uroboros',[['Mode',100,0],['Repeat',100,50],['Echo',100,35]]);
 const nimBytes=makeThirdPartyZdl(497,'Nimbus',[['Size',100,55],['Pitch',100,50],['Mix',100,25]]);
 const disk={'UROBOROS.ZDL':uroBytes,'NIMBUS.ZDL':nimBytes};

 // Simulate an existing legacy cache entry for UROBOROS.ZDL (header cached without .fx) and a fresh NIMBUS.ZDL.
 store['pe-fx-heads-v1:97']=JSON.stringify({'UROBOROS.ZDL':{size:uroBytes.length,info:{gid:8,fxid:501,version:'1.00'}}});
 api.fsHeadsLoad();
 let fullReads=0,headReads=0;
 c.fsRead=async(name,blocks)=>{const d=disk[name.toUpperCase()];if(blocks===1){headReads++;return Array.from(d.slice(0,512));}fullReads++;return Array.from(d);};
 const pedalFiles=[{name:'UROBOROS.ZDL',size:uroBytes.length},{name:'NIMBUS.ZDL',size:nimBytes.length}];
 for(const f of pedalFiles)f.info=await api.fsHead(f);
 assert.equal(headReads,1,'UROBOROS reused cached header; only NIMBUS read block 1');
 assert.equal(fullReads,2,'both third-party ZDLs read once to extract descriptor + cover');
 assert.equal(api.fsSetInstalled(pedalFiles),true);

 // Connected to Pedal A: 8/501 resolves to Uroboros and 8/497 resolves to Nimbus, with no duplicate <option> values.
 assert.equal(api.BYID[id501].name,'Uroboros');
 assert.equal(api.BYID[id501].credit,'Marc Fuentes 8FX');
 assert.deepEqual(Array.from(api.BYID[id501].params.map(p=>p.name)),['Mode','Repeat','Echo']);
 assert.equal(api.BYID[id497].name,'Nimbus');
 const sel=el('select');api.effectOptions(sel,0,id501);
 const opts=sel.children.flatMap(g=>g.tag==='optgroup'?g.children.map(o=>({value:Number(o.value),text:o.textContent})):[]);
 assert.deepEqual(opts.filter(o=>o.value===id501).map(o=>o.text),['Uroboros']);
 assert.deepEqual(opts.filter(o=>o.value===id497).map(o=>o.text),['Nimbus']);

 // 4. Reconnect with warm localStorage cache: 0 MIDI reads!
 fullReads=0;headReads=0;
 api.resetHeads();api.fsHeadsLoad();
 for(const f of pedalFiles)f.info=await api.fsHead({name:f.name,size:f.size});
 assert.equal(headReads,0);assert.equal(fullReads,0);

 // 5. Another user's pedal with GOOEY.ZDL at 8/501 resolves 8/501 to Gooey instead of Uroboros.
 const gooeyBytes=makeThirdPartyZdl(501,'Gooey',[['Drive',100,40],['Tone',100,60]]);
 disk['GOOEY.ZDL']=gooeyBytes;
 const pedalB=[{name:'GOOEY.ZDL',size:gooeyBytes.length}];
 pedalB[0].info=await api.fsHead(pedalB[0]);
 api.fsSetInstalled(pedalB);
 assert.equal(api.BYID[id501].name,'Gooey');
 assert.match(api.BYID[id501].credit,/Matujuice/);
 assert.deepEqual(Array.from(api.BYID[id501].params.map(p=>p.name)),['Drive','Tone']);
 assert.equal(api.BYID[id497].name,'Carillon (old 497)','497 falls back to repo legacy alias when Nimbus is not on this pedal');
});
