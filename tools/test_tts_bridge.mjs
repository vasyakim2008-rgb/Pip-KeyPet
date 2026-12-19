import assert from 'node:assert/strict';
import {readFile} from 'node:fs/promises';
// Execute the production EM_JS TTS bridge with a fake HTTPS response; no keys/network.
const c = await readFile(new URL('../ui/stt.c',import.meta.url),'utf8');
const body = c.match(/EM_JS\(void, browser_tts_request, [^\n]+, \{\n([\s\S]*?)\n\}\);/);
assert(body);
const fn = new Function('id','url','key','text','out','cap','HEAPU8','UTF8ToString','window','Module','fetch',body[1]);
const heap = new Uint8Array(4096);
const encoder = new TextEncoder(), decoder = new TextDecoder();
function put(ptr,s) { heap.set(encoder.encode(s),ptr); heap[ptr+encoder.encode(s).length]=0; }
function read(ptr) { return decoder.decode(heap.slice(ptr, heap.indexOf(0,ptr))); }
put(0,'https://api.deepgram.com/v2/speak?model=flux-maxim-ru&encoding=linear16&container=wav&sample_rate=16000');
put(150,'dummy-deepgram-key'); put(200,'Привет! Я Пип.');
const window={};
const mockAudio=new Uint8Array(52);
mockAudio.set(encoder.encode('RIFF'),0);
mockAudio.set(encoder.encode('WAVE'),8);
const audioStart=1024;
function run(chunks, capacity, declared=0) {
  let n=0,cancelled=false;
  const mockFetch=async (url,options)=>{
    assert(url.includes('model=flux-maxim-ru'));
    assert(url.includes('sample_rate=16000'));
    assert.equal(options.headers.Authorization,'Token dummy-deepgram-key');
    assert.equal(options.headers.Accept,'audio/wav');
    assert.equal(options.redirect,'error');
    assert.deepEqual(JSON.parse(options.body),{text:'Привет! Я Пип.'});
    return {status:200,headers:{get() { return String(declared); }},body:{getReader:()=>({
      read:async()=>n<chunks.length?{done:false,value:chunks[n++]}:{done:true},
      cancel:async()=>{cancelled=true;}
    })}};
  };
  return new Promise(resolve=>{
    const Module={_pip_tts_browser_complete:(id,kind,code,len)=>resolve({id,kind,code,len,cancelled})};
    fn(1,0,150,200,audioStart,capacity,heap,read,window,Module,mockFetch);
  });
}
let result=await run([mockAudio.slice(0,13),mockAudio.slice(13)],128);
assert.deepEqual(result,{id:1,kind:0,code:200,len:52,cancelled:false});
assert.deepEqual(heap.slice(audioStart,audioStart+52),mockAudio);
// Oversize body and declared size are rejected before an out-of-bounds write.
heap.fill(0,audioStart,audioStart+128);
result=await run([new Uint8Array(8).fill(7),new Uint8Array(20).fill(9)],16);
assert.deepEqual(result,{id:1,kind:2,code:200,len:8,cancelled:true});
assert(heap.slice(audioStart,audioStart+8).every(v=>v===7));
assert(heap.slice(audioStart+8,audioStart+128).every(v=>v===0));
result=await run([],16,1000);
assert.equal(result.kind,2); assert.equal(result.len,0);
// Old fetches must not write after a cancellation/controller replacement.
let callbacks=0;
const Module={_pip_tts_browser_complete:()=>{callbacks++;}};
const cancelledFetch=async()=>({status:200,headers:{get:()=>null},body:{getReader:()=>({
  read:async()=>{window.pipSTTController=null; return {done:false,value:Uint8Array.of(99)};},
  cancel:async()=>{}
})}});
heap.fill(0,audioStart,audioStart+128);
fn(2,0,150,200,audioStart,128,heap,read,window,Module,cancelledFetch);
await new Promise(r=>setTimeout(r,10));
assert.equal(callbacks,0);
assert.equal(heap[audioStart],0);
console.log('Maxim TTS HTTP, bounded download and cancellation passed (mock)');
