// Run with node tests/test_boot_view.cjs, without a keyboard or browser.
const fs=require('node:fs'), assert=require('node:assert/strict'), vm=require('node:vm');
const src=fs.readFileSync(__dirname+'/../tools/sosho-shadow.html','utf8').split('<script>')[1].split('</script>')[0];
const elements={};
const context={TextDecoder,Uint8Array,document:{getElementById:id=>elements[id]??={}}};
vm.runInNewContext(src+'\nthis.api={bootView,Studio,field,parse,val,show};',context);
const {bootView,Studio,field,val,show}=context.api;
const missing=0xffffffff;
function page(age){
 const header=[1,0,240+age,0x425401];
 return age>5 ? header : [...header,8-age,1,0,2,1,62,6500,0,12,110,120,135,205,305,150,1600,380,1000,1300,1320,missing,1500];
}
async function test(){
 const s=new Studio();
 let calls=0;
 s.rpc=async(k,body)=>{
  assert.equal(k,100);
  if(val(body,1))return field(1,field(1,[...field(1,3),...field(2,Buffer.from('sosho__shadow'))]));
  const req=val(body,2);
  assert.equal(val(req,1),3);
  const age=val(req,2)[0]-240;
  assert.equal(age,calls++);
  const data=page(age), bytes=Buffer.alloc(data.length*4);
  data.forEach((x,i)=>bytes.writeUInt32LE(x,i*4));
  return field(2,[...field(1,3),...field(2,bytes)]);
 };
 const a=await s.boots();
 assert.equal(calls,7);
 assert.equal(a.boots.length,6);
 show(a,'test');
 assert.match(elements.view.innerHTML,/305 ms/);
 assert.match(elements.view.innerHTML,/0 ms/);
 assert.match(elements.view.innerHTML,/0x3E/);
 assert.match(elements.view.innerHTML,/—/);
 assert.throws(()=>bootView([page(1)]));
 assert.throws(()=>bootView([page(0).slice(1)]));
 assert.throws(()=>bootView([page(0).map((v,i)=>i===5?'<html>':v)]));
 elements.demo.onclick();
 assert.match(elements.view.innerHTML,/打ち直し候補/);
 console.log('PASS seven RPC pages, boot sequence, missing samples, safe rendering, typing view');
}
test().catch(e=>{console.error(e);process.exitCode=1});
