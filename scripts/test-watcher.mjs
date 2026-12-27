import {mkdtempSync, mkdirSync, appendFileSync, writeFileSync} from 'node:fs';
import {spawn} from 'node:child_process';
import {createInterface} from 'node:readline';
import path from 'node:path';
import os from 'node:os';
import {randomUUID} from 'node:crypto';

const dir = mkdtempSync(path.join(os.tmpdir(),'pet-events-'));
const old = path.join(dir,'sessions/2020/01/01');
mkdirSync(old,{recursive:true});
writeFileSync(path.join(dir,'session_index.jsonl'),'');
const log = path.join(old,'rollout-2020-01-01T01-01-01-'+randomUUID()+'.jsonl');
const proc = spawn(process.argv[2] || 'native/build/ArknightsPet.exe',['--watch-test'],{
  windowsHide:true,env:{...process.env,CODEX_HOME:dir,APPDATA:dir,
    ARKNIGHTS_PET_TEST_PIPE:randomUUID().replaceAll('-','')},stdio:['ignore','pipe','inherit']
});
const lines = createInterface({input:proc.stdout});
let last=0;
function append(type,payload) {
  last=performance.now();
  appendFileSync(log,JSON.stringify({type,payload,timestamp:new Date().toISOString()})+'\n');
}
lines.on('line',line=>{
  if (line==='watching') append('event_msg',{type:'task_started'});
  if (!line.startsWith('stage ')) return;
  console.log(line, Math.round(performance.now()-last)+' ms');
  if (line==='stage 1') append('response_item',{type:'function_call',name:'request_user_input_async',
    call_id:'a',arguments:{questions:[{title:'测试问题',options:['A','B']}]}});
  if (line==='stage 2') append('event_msg',{type:'task_complete'});
});
proc.on('close',code=>{process.exitCode=code??1;});
