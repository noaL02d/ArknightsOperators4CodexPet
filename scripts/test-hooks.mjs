import assert from 'node:assert/strict';
import {spawn, spawnSync} from 'node:child_process';
import {randomUUID} from 'node:crypto';
import {once} from 'node:events';
import {existsSync, mkdtempSync, readFileSync, realpathSync, rmSync} from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import {createInterface} from 'node:readline';

const exe = path.resolve(process.argv[2] || 'native/build/ArknightsPet.exe');
const hook = path.join(path.dirname(exe), 'plugins/arknights-pet/ArknightsPetHook.exe');
const plugin = path.dirname(hook);
const json = file => JSON.parse(readFileSync(file, 'utf8'));
const catalog = json(path.join(path.dirname(exe), '.agents/plugins/marketplace.json'));
const manifest = json(path.join(plugin, '.codex-plugin/plugin.json'));
assert.equal(catalog.plugins[0].name, manifest.name);
assert.equal(path.resolve(path.dirname(exe), catalog.plugins[0].source.path), plugin);
const {hooks} = json(path.join(plugin, manifest.hooks));
for (const event of ['UserPromptSubmit', 'PreToolUse', 'PostToolUse', 'PermissionRequest',
                     'PreModelRequest', 'Stop', 'Interrupt', 'SessionEnd']) {
  assert.match(hooks[event][0].hooks[0].commandWindows, /PLUGIN_ROOT\\ArknightsPetHook\.exe/);
}
assert.match(hooks.UserPromptSubmit[0].hooks[0].commandWindows, /--launch/);
for (const tool of ['request_user_input', 'request_user_input_async', 'send_message_to_user_async'])
  assert.match(tool, new RegExp(hooks.PreToolUse[0].matcher));
const temp = realpathSync(os.tmpdir());
const home = mkdtempSync(path.join(temp, 'pet-hooks-'));
const env = {...process.env, CODEX_HOME: home, APPDATA: home,
  ARKNIGHTS_PET_TEST_PIPE: randomUUID().replaceAll('-', '')};
const pet = spawn(exe, ['--watch-test', '--hooks-only'], {
  env, windowsHide: true, timeout: 20000, stdio: ['ignore', 'pipe', 'inherit']
});
const closed = once(pet, 'close');
const lines = createInterface({input: pet.stdout})[Symbol.asyncIterator]();

function send(event) {
  const input = typeof event === 'string' ? event : JSON.stringify(event);
  const result = spawnSync(hook, [], {env, windowsHide: true, input, encoding: 'utf8', timeout: 3000});
  if (result.error) throw result.error;
  assert.equal(result.status, 0, result.stderr);
  assert.equal(result.stdout.trim(), event.hook_event_name === 'Stop' ? '{}' : '');
}

// A replay or ignored event must leave the next expected view at the head of the stream.
async function push(hook_event_name, fields, counts) {
  send({hook_event_name, ...fields});
  if (counts) assert.equal((await lines.next()).value, 'view ' + counts, hook_event_name);
}

const a = {session_id: randomUUID(), turn_id: randomUUID()};
const b = {session_id: randomUUID(), turn_id: randomUUID()};
const next = {...a, turn_id: randomUUID()};
const sync = {...a, tool_name: 'request_user_input', tool_use_id: 'call_sync',
  tool_input: {questions: [{id: 'q', header: '范围', question: '先做哪一项？',
    options: [{label: '甲', description: '第一项'}, {label: '乙', description: '第二项'}]}]}};
const asyncQuestion = {...b, tool_name: 'request_user_input_async', tool_use_id: 'call_async',
  tool_input: {questions: [{title: '继续吗？', options: ['是', '否']}]}};

try {
  assert.equal((await lines.next()).value, 'watching');
  send('{broken');
  await push('UserPromptSubmit', {...a, session_id: '../invalid'});
  const start = performance.now();
  await push('UserPromptSubmit', a, '1 0 0 0');
  console.log('First hook received in', Math.round(performance.now() - start), 'ms');
  await push('UserPromptSubmit', a);
  await push('UserPromptSubmit', b, '2 0 0 0');
  await push('Stop', {...a, agent_id: 'child'});
  await push('PreToolUse', {...a, tool_name: 'send_message_to_user_async', tool_use_id: 'note',
    tool_input: {message: '请查看进展。'}}, '2 0 0 0');
  await push('PermissionRequest', {...a, tool_name: 'Bash',
    tool_input: {description: '允许读取项目？'}}, '1 1 0 0');
  await push('PreModelRequest', a, '2 0 0 0');
  await push('PreToolUse', sync, '1 1 0 0');
  await push('PostToolUse', {...sync, tool_response: {answers: {q: {answers: ['甲']}}}}, '2 0 0 0');
  await push('PreToolUse', sync);
  await push('PreToolUse', asyncQuestion, '1 1 0 0');
  await push('PostToolUse', {...asyncQuestion, tool_response: {accepted: true}});
  await push('Stop', {...a, last_assistant_message: '已完成。'}, '0 1 1 0');
  await push('Stop', a);
  await push('UserPromptSubmit', next, '1 1 0 0');
  await push('Stop', a);
  await push('Interrupt', a);
  await push('Interrupt', b, '1 0 0 0');
  await push('Stop', next, '0 0 1 0');
  await push('SessionEnd', {session_id: a.session_id}, '0 0 0 0');
  assert.equal((await closed)[0], 0);
  assert.equal((await lines.next()).done, true);
  for (const file of ['sessions', 'session_index.jsonl', 'state_5.sqlite'])
    assert(!existsSync(path.join(home, file)), 'Unexpected session data: ' + file);
} finally {
  if (pet.exitCode === null) pet.kill();
  await closed;
  if (path.dirname(realpathSync(home)) === temp) rmSync(home, {recursive: true, force: true});
}
