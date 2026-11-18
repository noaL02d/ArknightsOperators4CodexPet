const fs = require('fs');
const path = require('path');
const { ipcRenderer } = require('electron');

const root = path.resolve(__dirname, '../..');
const operatorDir = path.join(root, 'public/assets/operators/char_1015_aglna2');
const manifest = JSON.parse(fs.readFileSync(path.join(operatorDir, 'pet.json'), 'utf8'));

const STATES = [
  { key: 'standIdle', label: '基建·站', form: 'base' },
  { key: 'sitIdle', label: '基建·坐', form: 'base' },
  { key: 'lieIdle', label: '基建·躺', form: 'base' },
  { key: 'idle', label: '战斗·默认', form: 'battle' },
  { key: 'skill1Idle', label: '战斗·技能一', form: 'battle' },
  { key: 'skill2Idle', label: '战斗·技能二', form: 'battle' },
  { key: 'skill3Idle', label: '战斗·技能三', form: 'battle' },
];

const CAM_Y = 300;
const glCanvas = document.getElementById('gl');
const ovCanvas = document.getElementById('ov');
const ctx2d = ovCanvas.getContext('2d');
const stateBox = document.getElementById('states');
const modeBox = document.getElementById('modes');
const animSelect = document.getElementById('anim');
const timeInput = document.getElementById('time');
const playButton = document.getElementById('play');
const valsBox = document.getElementById('vals');
const statsBox = document.getElementById('stats');
const msgBox = document.getElementById('msg');
const statusBox = document.getElementById('status');

let dpr = window.devicePixelRatio || 1;
let viewScale = 1;
let mode = 'dot';
let playing = true;
let current = STATES[0];
let layout = {};
let models = {};
let skeleton = null;
let animState = null;
let animName = '';
let animDuration = 1;
let drag = null;
let renderer = null;
let camera = null;
let lastFrame = performance.now();

const FIELD_IDS = [
  ['dot', 'x', 'f-dot-x'],
  ['dot', 'y', 'f-dot-y'],
  ['card', 'x', 'f-card-x'],
  ['card', 'y', 'f-card-y'],
  ['body', 'x', 'f-body-x'],
  ['body', 'y', 'f-body-y'],
];

const gl = glCanvas.getContext('webgl', {
  alpha: true,
  premultipliedAlpha: true,
  antialias: true,
});

function pageNames(text) {
  const lines = text.split(/\r?\n/);
  const pages = [];
  for (let i = 0; i < lines.length; i++) {
    const line = lines[i];
    if (!line.trim() || /^\s/.test(line) || line.includes(':')) continue;
    const next = lines.slice(i + 1).find((l) => l.trim());
    if (next && /^\s*size\s*:/i.test(next)) pages.push(line.trim());
  }
  return pages;
}

function loadImage(src) {
  return new Promise((resolve, reject) => {
    const img = new Image();
    img.onload = () => resolve(img);
    img.onerror = reject;
    img.src = src;
  });
}

async function loadModel(form) {
  const files = manifest.models[form];
  const atlasPath = path.join(operatorDir, files.atlas);
  const atlasText = fs.readFileSync(atlasPath, 'utf8');
  const dir = path.dirname(atlasPath);
  const pages = pageNames(atlasText);
  const images = [];
  for (const page of pages) {
    images.push(await loadImage('file://' + path.join(dir, page).replace(/\\/g, '/')));
  }
  let index = 0;
  const atlas = new spine.TextureAtlas(atlasText, () => {
    const img = images[index++] || images[0];
    return new spine.webgl.GLTexture(renderer.context, img, false);
  });
  const binary = new Uint8Array(fs.readFileSync(path.join(operatorDir, files.skel)));
  const data = new spine.SkeletonBinary(new spine.AtlasAttachmentLoader(atlas)).readSkeletonData(
    binary,
  );
  return data;
}

function boundsOf(target, pattern) {
  let minX = Infinity;
  let minY = Infinity;
  let maxX = -Infinity;
  let maxY = -Infinity;
  let found = false;
  const verts = new Float32Array(4096);
  for (const slot of target.drawOrder) {
    if (!slot.bone.active) continue;
    if (pattern && !pattern.test(slot.data.name)) continue;
    const attachment = slot.getAttachment();
    if (!attachment) continue;
    let length = 0;
    if (attachment instanceof spine.RegionAttachment) {
      length = 8;
      attachment.computeWorldVertices(slot.bone, verts, 0, 2);
    } else if (attachment instanceof spine.MeshAttachment) {
      length = attachment.worldVerticesLength;
      if (length > verts.length) continue;
      attachment.computeWorldVertices(slot, 0, length, verts, 0, 2);
    } else {
      continue;
    }
    for (let i = 0; i < length; i += 2) {
      minX = Math.min(minX, verts[i]);
      maxX = Math.max(maxX, verts[i]);
      minY = Math.min(minY, verts[i + 1]);
      maxY = Math.max(maxY, verts[i + 1]);
    }
    found = true;
  }
  return found ? { minX, minY, maxX, maxY } : null;
}

function poseAt(data, name, time) {
  const probe = new spine.Skeleton(data);
  const probeState = new spine.AnimationState(new spine.AnimationStateData(data));
  probeState.setAnimation(0, name, true);
  probeState.update(time);
  probeState.apply(probe);
  probe.updateWorldTransform();
  const head = boundsOf(probe, /Head/);
  const ears = boundsOf(probe, /Ear/);
  return { head, ears };
}

function defaultsFor(key, form) {
  const name = manifest.animations[form][key];
  const { head, ears } = poseAt(models[form], name, 0.3);
  const dot = { x: (head ? head.maxX : 0) - 2, y: (head ? head.maxY : 0) - 2 };
  const card = {
    x: head ? (head.minX + head.maxX) * 0.5 : 0,
    y: ears ? ears.maxY : head ? head.maxY : 0,
  };
  return { dot, card, body: { x: 0, y: 0 } };
}

function worldPerPixel() {
  return 760 / glCanvas.height / viewScale;
}

function worldToScreen(x, y) {
  const z = worldPerPixel();
  return {
    x: (glCanvas.width / 2 + x / z) / dpr,
    y: (glCanvas.height / 2 - (y - CAM_Y) / z) / dpr,
  };
}

function screenToWorld(x, y) {
  const z = worldPerPixel();
  const px = x * dpr;
  const py = y * dpr;
  return { x: (px - glCanvas.width / 2) * z, y: CAM_Y - (py - glCanvas.height / 2) * z };
}

function setState(s) {
  current = s;
  const data = models[s.form];
  skeleton = new spine.Skeleton(data);
  skeleton.setToSlotsPose ? skeleton.setToSlotsPose() : skeleton.setToSetupPose();
  animName = manifest.animations[s.form][s.key];
  const anim = data.findAnimation(animName);
  animDuration = anim ? anim.duration : 1;
  seek(0);
  timeInput.max = String(Math.round(animDuration * 1000));
  timeInput.value = '0';
  if (!layout[s.key]) layout[s.key] = defaultsFor(s.key, s.form);
  for (const button of stateBox.children) {
    button.classList.toggle('active', button.dataset.key === s.key);
  }
  animSelect.value = s.form + '|' + animName;
  updateReadout();
  renderStats();
}

function seek(seconds) {
  const data = models[current.form];
  animState = new spine.AnimationState(new spine.AnimationStateData(data));
  animState.setAnimation(0, animName, true);
  if (seconds > 0) animState.update(seconds);
  animState.apply(skeleton);
  skeleton.updateWorldTransform();
}

function applyBody() {
  const body = layout[current.key].body;
  skeleton.x = body.x;
  skeleton.y = body.y;
}

function updateReadout() {
  const entry = layout[current.key];
  const fmt = (v) => v.toFixed(1);
  valsBox.innerHTML =
    `<div>动画 <b>${animName}</b> · ${animDuration.toFixed(2)}s</div>`;
  for (const [group, axis, id] of FIELD_IDS) {
    const input = document.getElementById(id);
    if (!input || document.activeElement === input) continue;
    input.value = fmt(entry[group][axis]);
  }
}

function headStats(state) {
  const name = manifest.animations[state.form][state.key];
  const data = models[state.form];
  const anim = data.findAnimation(name);
  if (!anim) return null;
  const probe = new spine.Skeleton(data);
  const probeState = new spine.AnimationState(new spine.AnimationStateData(data));
  probeState.setAnimation(0, name, true);
  const edges = {
    maxY: { lo: Infinity, hi: -Infinity, sum: 0, label: '上沿' },
    minY: { lo: Infinity, hi: -Infinity, sum: 0, label: '下沿' },
    minX: { lo: Infinity, hi: -Infinity, sum: 0, label: '左沿' },
    maxX: { lo: Infinity, hi: -Infinity, sum: 0, label: '右沿' },
  };
  const steps = Math.max(12, Math.round(anim.duration * 30));
  let frames = 0;
  for (let i = 1; i <= steps; i++) {
    probeState.update(anim.duration / steps);
    probeState.apply(probe);
    probe.updateWorldTransform();
    const box = boundsOf(probe, /Head/);
    if (!box) continue;
    frames++;
    for (const key of Object.keys(edges)) {
      const value = box[key];
      edges[key].lo = Math.min(edges[key].lo, value);
      edges[key].hi = Math.max(edges[key].hi, value);
      edges[key].sum += value;
    }
  }
  if (!frames) return null;
  for (const key of Object.keys(edges)) edges[key].avg = edges[key].sum / frames;
  return { edges, frames };
}

function renderStats() {
  const stats = headStats(current);
  if (!stats) {
    statsBox.innerHTML = '<div class="hint">没有头部包围盒数据</div>';
    return;
  }
  const f = (v) => v.toFixed(1);
  let html =
    '<table class="stats"><tr><th>边</th><th>最小</th><th>最大</th><th>平均</th></tr>';
  for (const key of ['maxY', 'minY', 'minX', 'maxX']) {
    const e = stats.edges[key];
    html += `<tr><td>${e.label}</td><td>${f(e.lo)}</td><td>${f(e.hi)}</td><td>${f(e.avg)}</td></tr>`;
  }
  html += `</table><div class="hint">采样 ${stats.frames} 帧（${current.label}）</div>`;
  statsBox.innerHTML = html;
}

function drawOverlay(head, ears) {
  const w = ovCanvas.width / dpr;
  const h = ovCanvas.height / dpr;
  ctx2d.setTransform(dpr, 0, 0, dpr, 0, 0);
  ctx2d.clearRect(0, 0, w, h);

  const step = 50;
  ctx2d.strokeStyle = 'rgba(255,255,255,0.045)';
  ctx2d.lineWidth = 1;
  const origin = worldToScreen(0, 0);
  for (let gx = -800; gx <= 800; gx += step) {
    const p = worldToScreen(gx, 0);
    ctx2d.beginPath();
    ctx2d.moveTo(p.x, 0);
    ctx2d.lineTo(p.x, h);
    ctx2d.stroke();
  }
  for (let gy = -400; gy <= 900; gy += step) {
    const p = worldToScreen(0, gy);
    ctx2d.beginPath();
    ctx2d.moveTo(0, p.y);
    ctx2d.lineTo(w, p.y);
    ctx2d.stroke();
  }

  const negX = worldToScreen(-420, 0);
  const posX = worldToScreen(420, 0);
  ctx2d.strokeStyle = 'rgba(255,110,110,0.75)';
  ctx2d.lineWidth = 1.4;
  ctx2d.beginPath();
  ctx2d.moveTo(negX.x, negX.y);
  ctx2d.lineTo(posX.x, posX.y);
  ctx2d.stroke();
  const negY = worldToScreen(0, -80);
  const posY = worldToScreen(0, 720);
  ctx2d.strokeStyle = 'rgba(120,230,150,0.75)';
  ctx2d.beginPath();
  ctx2d.moveTo(negY.x, negY.y);
  ctx2d.lineTo(posY.x, posY.y);
  ctx2d.stroke();
  ctx2d.fillStyle = 'rgba(255,255,255,0.85)';
  ctx2d.beginPath();
  ctx2d.arc(origin.x, origin.y, 2.5, 0, Math.PI * 2);
  ctx2d.fill();
  ctx2d.font = '11px "Microsoft YaHei UI"';
  ctx2d.fillStyle = 'rgba(255,140,140,0.9)';
  ctx2d.fillText('+X', posX.x - 18, posX.y - 8);
  ctx2d.fillStyle = 'rgba(140,235,170,0.9)';
  ctx2d.fillText('+Y', posY.x + 6, posY.y + 12);

  if (head) {
    const a = worldToScreen(head.minX, head.maxY);
    const b = worldToScreen(head.maxX, head.minY);
    ctx2d.strokeStyle = 'rgba(127,215,255,0.85)';
    ctx2d.setLineDash([4, 3]);
    ctx2d.strokeRect(a.x, a.y, b.x - a.x, b.y - a.y);
    ctx2d.setLineDash([]);
    ctx2d.fillStyle = 'rgba(127,215,255,0.9)';
    ctx2d.fillText('head', a.x + 2, a.y - 4);
  }
  if (ears) {
    const p = worldToScreen(0, ears.maxY);
    const left = worldToScreen(-420, ears.maxY);
    const right = worldToScreen(420, ears.maxY);
    ctx2d.strokeStyle = 'rgba(240,200,90,0.55)';
    ctx2d.setLineDash([2, 4]);
    ctx2d.beginPath();
    ctx2d.moveTo(left.x, p.y);
    ctx2d.lineTo(right.x, p.y);
    ctx2d.stroke();
    ctx2d.setLineDash([]);
  }

  const entry = layout[current.key];
  const dot = worldToScreen(entry.dot.x, entry.dot.y);
  ctx2d.fillStyle = 'rgba(90,168,255,0.95)';
  ctx2d.beginPath();
  ctx2d.arc(dot.x, dot.y, 6, 0, Math.PI * 2);
  ctx2d.fill();
  ctx2d.strokeStyle = 'rgba(255,255,255,0.85)';
  ctx2d.lineWidth = 1;
  ctx2d.stroke();

  const card = worldToScreen(entry.card.x, entry.card.y);
  const cw = 320;
  const ch = 96;
  ctx2d.fillStyle = 'rgba(20,23,30,0.55)';
  ctx2d.strokeStyle = 'rgba(127,215,255,0.8)';
  ctx2d.lineWidth = 1.2;
  ctx2d.beginPath();
  ctx2d.roundRect(card.x - cw / 2, card.y - ch, cw, ch, 10);
  ctx2d.fill();
  ctx2d.stroke();
  ctx2d.fillStyle = 'rgba(200,230,255,0.9)';
  ctx2d.fillText('消息窗口', card.x - cw / 2 + 8, card.y - ch + 16);
  ctx2d.fillStyle = 'rgba(127,215,255,0.9)';
  ctx2d.beginPath();
  ctx2d.arc(card.x, card.y, 3, 0, Math.PI * 2);
  ctx2d.fill();
}

function frame(now) {
  const dt = Math.min(0.05, (now - lastFrame) / 1000);
  lastFrame = now;
  if (playing && animState) {
    animState.update(dt);
    animState.apply(skeleton);
    timeInput.value = String(Math.round((Number(timeInput.value) + dt * 1000) % (animDuration * 1000)));
  }
  applyBody();
  skeleton.updateWorldTransform();

  camera.position.x = 0;
  camera.position.y = CAM_Y;
  camera.zoom = worldPerPixel();
  gl.viewport(0, 0, glCanvas.width, glCanvas.height);
  gl.clearColor(0.06, 0.07, 0.09, 1);
  gl.clear(gl.COLOR_BUFFER_BIT);
  renderer.begin();
  renderer.drawSkeleton(skeleton, true);
  renderer.end();

  updateReadout();
  drawOverlay(boundsOf(skeleton, /Head/), boundsOf(skeleton, /Ear/));
  requestAnimationFrame(frame);
}

function resize() {
  dpr = window.devicePixelRatio || 1;
  const rect = ovCanvas.parentElement.getBoundingClientRect();
  for (const canvas of [glCanvas, ovCanvas]) {
    canvas.width = Math.round(rect.width * dpr);
    canvas.height = Math.round(rect.height * dpr);
  }
  renderer.camera = camera = new spine.webgl.OrthoCamera(glCanvas.width, glCanvas.height);
}

function hitWorld(mouse) {
  const entry = layout[current.key];
  const dot = worldToScreen(entry.dot.x, entry.dot.y);
  const card = worldToScreen(entry.card.x, entry.card.y);
  if (Math.hypot(mouse.x - dot.x, mouse.y - dot.y) < 14) return 'dot';
  if (Math.abs(mouse.x - card.x) < 160 && mouse.y > card.y - 96 && mouse.y < card.y + 10) {
    return 'card';
  }
  return 'body';
}

function onPointerDown(event) {
  if (event.button !== 0) return;
  const rect = ovCanvas.getBoundingClientRect();
  const mouse = { x: event.clientX - rect.left, y: event.clientY - rect.top };
  const target = mode === 'none' ? hitWorld(mouse) : mode;
  const world = screenToWorld(mouse.x, mouse.y);
  const entry = layout[current.key];
  drag = { target, start: world, origin: { ...entry[target] } };
}

function onPointerMove(event) {
  if (!drag) return;
  const rect = ovCanvas.getBoundingClientRect();
  const world = screenToWorld(event.clientX - rect.left, event.clientY - rect.top);
  const entry = layout[current.key];
  const target = drag.target;
  entry[target].x = Math.round((drag.origin.x + world.x - drag.start.x) * 10) / 10;
  entry[target].y = Math.round((drag.origin.y + world.y - drag.start.y) * 10) / 10;
}

function onPointerUp() {
  drag = null;
}

function buildUi() {
  for (const state of STATES) {
    const button = document.createElement('button');
    button.textContent = state.label;
    button.dataset.key = state.key;
    button.addEventListener('click', () => setState(state));
    stateBox.appendChild(button);
  }
  for (const form of ['base', 'battle']) {
    for (const [key, name] of Object.entries(manifest.animations[form])) {
      const option = document.createElement('option');
      option.value = form + '|' + name;
      option.textContent = `${form === 'base' ? '基建' : '战斗'} · ${name}`;
      animSelect.appendChild(option);
    }
  }
  animSelect.addEventListener('change', () => {
    const [form, name] = animSelect.value.split('|');
    if (form !== current.form) return;
    animName = name;
    const anim = models[form].findAnimation(name);
    animDuration = anim ? anim.duration : 1;
    timeInput.max = String(Math.round(animDuration * 1000));
    seek(0);
  });
  for (const button of modeBox.children) {
    button.addEventListener('click', () => {
      mode = button.dataset.mode;
      for (const other of modeBox.children) other.classList.toggle('active', other === button);
    });
  }
  modeBox.querySelector('[data-mode="dot"]').classList.add('active');

  for (const [group, axis, id] of FIELD_IDS) {
    const input = document.getElementById(id);
    input.addEventListener('input', () => {
      const value = Number(input.value);
      if (!Number.isFinite(value)) return;
      layout[current.key][group][axis] = value;
    });
  }

  playButton.addEventListener('click', () => {
    playing = !playing;
    playButton.textContent = playing ? '暂停' : '播放';
  });
  timeInput.addEventListener('input', () => {
    playing = false;
    playButton.textContent = '播放';
    seek(Number(timeInput.value) / 1000);
  });
  document.getElementById('reset-view').addEventListener('click', () => {
    viewScale = 1;
  });
  document.getElementById('reset-state').addEventListener('click', () => {
    layout[current.key] = defaultsFor(current.key, current.form);
    updateReadout();
  });
  document.getElementById('save').addEventListener('click', async () => {
    const payload = {
      version: 1,
      operatorId: manifest.id,
      states: {},
    };
    for (const [key, value] of Object.entries(layout)) {
      const round = (v) => Math.round(v * 10) / 10;
      payload.states[key] = {
        dot: { x: round(value.dot.x), y: round(value.dot.y) },
        card: { x: round(value.card.x), y: round(value.card.y) },
        body: { x: round(value.body.x), y: round(value.body.y) },
      };
    }
    const targets = await ipcRenderer.invoke('save-layout', JSON.stringify(payload, null, 2));
    msgBox.textContent = '已导出：' + targets[0];
  });

  ovCanvas.addEventListener('pointerdown', onPointerDown);
  window.addEventListener('pointermove', onPointerMove);
  window.addEventListener('pointerup', onPointerUp);
  ovCanvas.addEventListener(
    'wheel',
    (event) => {
      event.preventDefault();
      viewScale = Math.min(2.4, Math.max(0.5, viewScale * (event.deltaY > 0 ? 0.92 : 1.08)));
    },
    { passive: false },
  );
  window.addEventListener('resize', resize);
}

async function init() {
  renderer = new spine.webgl.SceneRenderer(glCanvas, gl, false);
  renderer.skeletonRenderer.premultipliedAlpha = true;
  camera = new spine.webgl.OrthoCamera(glCanvas.width, glCanvas.height);
  resize();
  buildUi();
  models.base = await loadModel('base');
  models.battle = await loadModel('battle');
  for (const state of STATES) {
    layout[state.key] = defaultsFor(state.key, state.form);
  }
  setState(STATES[0]);
  statusBox.textContent = '原点 = 角色原始位置中心；拖动环点/消息窗口/人物，导出 layout.json';
  requestAnimationFrame(frame);
}

init().catch((error) => {
  statusBox.textContent = '加载失败：' + (error && error.message ? error.message : error);
});
