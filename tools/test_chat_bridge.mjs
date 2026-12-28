import assert from 'node:assert/strict';
import {readFile} from 'node:fs/promises';
// Exercise the exact EM_JS request body with a synthetic HTTP response and WASM heap.
// No real credential or network access.
const c = await readFile(new URL('../ui/stt.c',import.meta.url),'utf8');
const body = c.match(/EM_JS\(void, browser_request, [^\n]+, \{\n([\s\S]*?)\n\}\);/);
assert(body, 'browser bridge missing');
const heap = new Uint8Array(16384), encoder = new TextEncoder(), decoder = new TextDecoder();
function put(ptr,s) { heap.set(encoder.encode(s),ptr); heap[ptr+encoder.encode(s).length]=0; }
function read(ptr) { return decoder.decode(heap.slice(ptr, heap.indexOf(0,ptr))); }
put(0,'https://api.deepseek.com/chat/completions');
put(100,'dummy-api-key');
put(200,'Привет, Пип!');
put(400,'Отвечай кратко.');
put(500,'deepseek-flash');
let sent = 0, answer;
const window = {};
let expectedHistory = [];
const fakeFetch = async (url,options)=>{
  sent++;
  assert.equal(url,'https://api.deepseek.com/chat/completions');
  assert.equal(options.headers.Authorization,'Bearer dummy-api-key');
  assert.equal(options.headers['Content-Type'],'application/json');
  assert.equal(options.redirect,'error');
  const data = JSON.parse(options.body);
  assert.equal(data.model,'deepseek-flash');
  assert.equal(data.max_tokens,200);
  assert.equal(data.thinking.type,'disabled');
  assert.equal(data.stream,false);
  assert.deepEqual(data.messages.slice(1,-1),expectedHistory);
  assert.equal(data.messages.at(-1).content,'Привет, Пип!');
  return {status:200,text:async()=>JSON.stringify({choices:[{message:{content:'Привет!'}}]})};
};
const bridge = new Function('id','is_chat','url','key','wav','len','out','cap','system_prompt','model','max_tokens','context','context_count','stride','HEAPU8','UTF8ToString','window','Module','fetch',body[1]);
const done = new Promise((resolve,reject)=>{
  const Module={_pip_stt_browser_complete:(id,kind,code)=>{
    try { assert.equal(id,1); assert.equal(kind,0); assert.equal(code,200); answer=read(1000); resolve(); } catch(e){reject(e);}
  }};
  bridge(1,1,0,100,200,encoder.encode('Привет, Пип!').length,1000,1024,400,500,200,0,0,1024,heap,read,window,Module,fakeFetch);
});
await done;
assert.equal(sent,1);
assert.equal(answer,'Привет!');
put(4096,'Первый вопрос'); put(5120,'Первый ответ');
put(6144,'Второй вопрос'); put(7168,'Второй ответ');
expectedHistory=[{role:'user',content:'Первый вопрос'},{role:'assistant',content:'Первый ответ'},
    {role:'user',content:'Второй вопрос'},{role:'assistant',content:'Второй ответ'}];
await new Promise((resolve,reject)=>{
  const Module={_pip_stt_browser_complete:(id,kind,code)=>{
    try { assert.equal(id,2); assert.equal(kind,0); assert.equal(code,200); assert.equal(read(1000),'Привет!'); resolve(); } catch(e){reject(e);}
  }};
  bridge(2,1,0,100,200,encoder.encode('Привет, Пип!').length,1000,1024,400,500,200,4096,2,1024,heap,read,window,Module,fakeFetch);
});
assert.equal(sent,2);
console.log('DeepSeek browser request contract and bounded history passed (mock HTTP)');

// OpenAI is a same-origin relay. Even if a DeepSeek key is present in RAM,
// neither that key nor DeepSeek-specific parameters reach the relay.
await new Promise((resolve,reject)=>{
  const Module={_pip_stt_browser_complete:(id,kind,code)=>{
    try { assert.equal(id,3); assert.equal(kind,0); assert.equal(code,200); assert.equal(read(1000),'Привет от OpenAI!'); resolve(); } catch(e){reject(e);}
  }};
  const relayFetch = async (url,options)=>{
    assert.equal(url,'/api/openai/chat/completions');
    assert.equal(options.headers.Authorization,undefined);
    assert.equal(options.headers['Content-Type'],'application/json');
    assert.equal(options.redirect,'error');
    const data = JSON.parse(options.body);
    assert.deepEqual(Object.keys(data),['messages']);
    assert.deepEqual(data.messages.slice(1,-1),expectedHistory);
    assert.equal(data.messages.at(-1).content,'Привет, Пип!');
    return {status:200,text:async()=>JSON.stringify({choices:[{message:{content:'Привет от OpenAI!'}}]})};
  };
  bridge(3,2,0,100,200,encoder.encode('Привет, Пип!').length,1000,1024,400,500,200,4096,2,1024,heap,read,window,Module,relayFetch);
});

// Deepgram's speech-to-text URL, authorization scheme and binary format
// must remain exactly as before when the LLM provider changes.
put(0,'https://api.deepgram.com/v1/listen?model=nova-3&language=ru&smart_format=true');
put(100,'dummy-stt-key');
heap.set([82,73,70,70],200);
await new Promise((resolve,reject)=>{
  const Module={_pip_stt_browser_complete:(id,kind,code)=>{
    try { assert.equal(id,4); assert.equal(kind,0); assert.equal(code,200); assert.equal(read(1000),'Проверка'); resolve(); } catch(e){reject(e);}
  }};
  const sttFetch = async (url,options)=>{
    assert.equal(url,'https://api.deepgram.com/v1/listen?model=nova-3&language=ru&smart_format=true');
    assert.equal(options.headers.Authorization,'Token dummy-stt-key');
    assert.equal(options.headers['Content-Type'],'audio/wav');
    assert.deepEqual([...options.body],[82,73,70,70]);
    return {status:200,text:async()=>JSON.stringify({results:{channels:[{alternatives:[{transcript:'Проверка'}]}]}})};
  };
  bridge(4,0,0,100,200,4,1000,1024,400,500,200,0,0,1024,heap,read,window,Module,sttFetch);
});
console.log('OpenAI relay and unchanged Deepgram STT request passed (mock HTTP)');
