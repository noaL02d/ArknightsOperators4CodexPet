import assert from 'node:assert/strict';
import {spawn, spawnSync} from 'node:child_process';
import {randomUUID} from 'node:crypto';
import {once} from 'node:events';
import {mkdtempSync, realpathSync, rmSync} from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import {createInterface} from 'node:readline';
import {DatabaseSync} from 'node:sqlite';

const exe = path.resolve(process.argv[2] || 'native/build/ArknightsPet.exe');
const hook = path.join(path.dirname(exe), 'plugins/arknights-pet/ArknightsPetHook.exe');
const temp = realpathSync(os.tmpdir());
const home = mkdtempSync(path.join(temp, 'pet-receipts-'));
const env = {...process.env, CODEX_HOME: home, APPDATA: home,
  ARKNIGHTS_PET_TEST_PIPE: randomUUID().replaceAll('-', '')};
const fast = {session_id: randomUUID(), turn_id: randomUUID()};
const normal = {session_id: randomUUID(), turn_id: randomUUID()};
const db = new DatabaseSync(path.join(home, 'state_5.sqlite'));

function send(hook_event_name, turn) {
  const input = JSON.stringify({hook_event_name, ...turn});
  const result = spawnSync(hook, [], {env, windowsHide: true, input, encoding: 'utf8', timeout: 3000});
  if (result.error) throw result.error;
  assert.equal(result.status, 0, result.stderr);
}

let pet, closed;
try {
  db.exec(`
    PRAGMA busy_timeout=1000;
    PRAGMA journal_mode=WAL;
    CREATE TABLE thread_read_receipts (
      thread_id TEXT PRIMARY KEY, first_unread_turn TEXT, revision INTEGER NOT NULL,
      last_published_turn TEXT
    );
  `);
  const publish = db.prepare('INSERT OR REPLACE INTO thread_read_receipts VALUES (?, ?, ?, ?)');
  publish.run(fast.session_id, null, 1, randomUUID());
  pet = spawn(exe, ['--watch-test', '--plugin'], {
    env, windowsHide: true, timeout: 20000, stdio: ['ignore', 'pipe', 'inherit']
  });
  closed = once(pet, 'close');
  const lines = createInterface({input: pet.stdout})[Symbol.asyncIterator]();
  async function expectView(running, done, reason) {
    assert.equal((await lines.next()).value, `view ${running} 0 ${done} 0`, reason);
  }
  assert.equal((await lines.next()).value, 'watching');
  send('UserPromptSubmit', fast);
  await expectView(1, 0, 'First prompt');
  send('Stop', fast);
  await expectView(0, 1, 'An older read receipt must not clear a new completion');
  send('UserPromptSubmit', normal);
  await expectView(1, 1, 'Second prompt must preserve the first completion');
  send('Stop', normal);
  await expectView(0, 2, 'Both completed');

  // Receipt changes alone must refresh the view, without another hook or transcript write.
  publish.run(normal.session_id, normal.turn_id, 1, normal.turn_id);
  await expectView(0, 2, 'The second completion became unread');
  publish.run(normal.session_id, null, 2, normal.turn_id);
  await expectView(0, 1, 'Reading the second thread must clear only its completion');
  publish.run(fast.session_id, null, 3, fast.turn_id);
  await expectView(0, 0, 'A matching read receipt must clear even when unread was never observed');
  assert.equal((await closed)[0], 0);
  console.log('Read receipts: previous turn, unread to read, and immediate read PASS');
} finally {
  if (pet?.exitCode === null) pet.kill();
  await closed;
  db.close();
  if (path.dirname(realpathSync(home)) === temp) rmSync(home, {recursive: true, force: true});
}
