const query = new URLSearchParams(location.search);
const smokeTest = query.get('smoke') === '1';
let manifest, operatorDir, hipBone, anchorY, bodyMatch, headMatch, earMatch;
let facing=1, fullPanel=false, camX=0, camY=300, bodyPoint=null;
const placement = { base: new Map(), battle: new Map() };

async function selectOperator() {
  const operators = await editorHost.catalog();
  const selector = document.getElementById('operator');
  const selected = operators.find(op => op.id === query.get('id')) || operators[0];
  if (!selected) throw new Error('无可用干员，请检查资源目录。');
  if (!/^[\w#-]{1,120}$/.test(selected.id)) throw new Error('干员 ID 无效。');
  for (const op of operators) selector.add(new Option(op.manifest.name || op.id, op.id));
  selector.value = selected.id;
  selector.onchange = () => { location.search = '?id=' + encodeURIComponent(selector.value); };
  manifest = { ...selected.manifest, id: selected.id };
  operatorDir = new URL('../../public/assets/operators/' + encodeURIComponent(selected.id) + '/', location.href);
  hipBone = manifest.anchors?.hip ?? 'F_Hip';
  anchorY = (manifest.referenceHeight || 520) * .36;
  const matcher = (key, fallback) => manifest.anchors?.[key]?.length
    ? { test: name => manifest.anchors[key].includes(name) } : fallback;
  bodyMatch = matcher('body', /Body(?!_Bag)/);
  headMatch = matcher('head', /Head/);
  earMatch = matcher('ear', /Ear/);
}

function modelUrl(dir, relative) {
  const parts = relative.split(/[/\\]/);
  if (parts.some(part => !part || part === '..' || part.includes(':')))
    throw new Error('无效的模型路径 ' + relative);
  return new URL(parts.map(encodeURIComponent).join('/'), dir);
}

let STATES = [
  { key: 'standIdle', label: '基建·站', form: 'base' },
  { key: 'sitIdle', label: '基建·坐', form: 'base' },
  { key: 'lieIdle', label: '基建·躺', form: 'base' },
  { key: 'idle', label: '战斗·默认', form: 'battle' },
  { key: 'skill1Idle', label: '战斗·技能一', form: 'battle' },
  { key: 'skill2Idle', label: '战斗·技能二', form: 'battle' },
  { key: 'skill3Idle', label: '战斗·技能三', form: 'battle' },
];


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
const transitionFrom = document.getElementById('transition-from');
const transitionTo = document.getElementById('transition-to');
const transitionHint = document.getElementById('transition-hint');
const stopTransitionButton = document.getElementById('stop-transition');
const transitionFields = {
  mix: document.getElementById('transition-mix'),
  x: document.getElementById('transition-x'),
  y: document.getElementById('transition-y'),
};
const DEFAULT_TRANSITION = { mix: 0.16, x: 0, y: 0 };

let dpr = window.devicePixelRatio || 1;
let viewScale = 1;
let mode = 'dot';
let playing = true;
let current = STATES[0];
let layout = {};
let savedStates = {};
let transitions = {};
let saveRevision = 0;
let preview = null;
let models = {};
let skeleton = null;
let animState = null;
let animName = '';
let animDuration = 1;
let drag = null;
let renderer = null;
let camera = null;
let lastFrame = performance.now();
let boundsVertices = new Float32Array(256);

const coordinateFields = [
  ['dot', 'x', 'f-dot-x'],
  ['dot', 'y', 'f-dot-y'],
  ['card', 'x', 'f-card-x'],
  ['card', 'y', 'f-card-y'],
  ['body', 'x', 'f-body-x'],
  ['body', 'y', 'f-body-y'],
].map(([group, axis, id]) => [group, axis, document.getElementById(id)]);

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
    img.onerror = () => reject(new Error('纹理读取失败 ' + src));
    img.src = src;
  });
}

async function loadModel(form) {
  const files = manifest.models[form];
  const atlasPath = modelUrl(operatorDir, files.atlas);
  const atlasText = new TextDecoder().decode(await editorHost.read(atlasPath));
  const dir = new URL('.', atlasPath);
  const pages = pageNames(atlasText);
  const images = [];
  for (const page of pages) {
    images.push(await loadImage(modelUrl(dir, page).href));
  }
  let index = 0;
  const atlas = new spine.TextureAtlas(atlasText, () => {
    const img = images[index++] || images[0];
    return new spine.webgl.GLTexture(renderer.context, img, false);
  });
  const binary = new Uint8Array(await editorHost.read(modelUrl(operatorDir, files.skel)));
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
  for (const slot of target.drawOrder) {
    if (!slot.bone.active || slot.color.a<=0) continue;
    if (pattern && !pattern.test(slot.data.name)) continue;
    const attachment = slot.getAttachment();
    if (!attachment) continue;
    let length = 0;
    if (attachment instanceof spine.RegionAttachment) {
      length = 8;
      attachment.computeWorldVertices(slot.bone, boundsVertices, 0, 2);
    } else if (attachment instanceof spine.MeshAttachment) {
      length = attachment.worldVerticesLength;
      if (length > boundsVertices.length) boundsVertices = new Float32Array(length);
      attachment.computeWorldVertices(slot, 0, length, boundsVertices, 0, 2);
    } else {
      continue;
    }
    for (let i = 0; i < length; i += 2) {
      minX = Math.min(minX, boundsVertices[i]);
      maxX = Math.max(maxX, boundsVertices[i]);
      minY = Math.min(minY, boundsVertices[i + 1]);
      maxY = Math.max(maxY, boundsVertices[i + 1]);
    }
    found = true;
  }
  return found ? { minX, minY, maxX, maxY } : null;
}

function positionMarkers(key, form, entry, overrides = {}) {
  const { x, y, markers } = placement[form].get(manifest.animations[form][key]);
  const unit = worldPerPixel() * dpr;
  const dx = x + entry.body.x, dy = y + entry.body.y;
  if (!overrides.dot && drag?.target !== 'dot') {
    entry.dot.x = dx + markers.maxX + 14 * unit;
    entry.dot.y = dy + markers.maxY + 4 * unit;
  }
  if (!overrides.card && drag?.target !== 'card') {
    entry.card.x = dx + (markers.minX + markers.maxX) / 2;
    entry.card.y = dy + markers.top;
  }
}

function defaultsFor(key, form) {
  const entry = { dot: {}, card: {}, body: { x: 0, y: 0 } };
  positionMarkers(key, form, entry);
  return entry;
}

function worldPerPixel() {
  return 760 / glCanvas.height / viewScale;
}

function worldToScreen(x, y) {
  const z = worldPerPixel();
  return {
    x: (glCanvas.width / 2 + (x-camX) / z) / dpr,
    y: (glCanvas.height / 2 - (y - camY) / z) / dpr,
  };
}

function screenToWorld(x, y) {
  const z = worldPerPixel();
  const px = x * dpr;
  const py = y * dpr;
  return { x: camX+(px - glCanvas.width / 2) * z, y: camY - (py - glCanvas.height / 2) * z };
}

function setState(s) {
  stopTransitionPreview();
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
  transitionFrom.value = s.form + '/' + s.key;
  updateTransitionFields();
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

function limitRoot(target) {
  const clamp = manifest.rootClamp;
  if (!Number.isFinite(clamp)) return;
  const root = target.findBone(manifest.rootBone || 'F_All');
  if (!root) return;
  for (const axis of ['x', 'y']) {
    const base = root.data[axis];
    root[axis] = Math.max(base - clamp, Math.min(base + clamp, root[axis]));
  }
}

function placeProbe(probe, data, name) {
  const form = data === models.base ? 'base' : 'battle';
  const offset = placement[form].get(name);
  probe.x = offset.x;
  probe.y = offset.y;
  limitRoot(probe);
}

function offsetFor(form, name, key) {
  const offset = placement[form].get(name);
  const body = layout[key]?.body ?? (current.form === form ? layout[current.key].body : null);
  return { x: offset.x + (body?.x ?? 0), y: offset.y + (body?.y ?? 0) };
}

function applyBody() {
  const offset = offsetFor(current.form, animName, current.key);
  skeleton.x = offset.x * facing;
  skeleton.y = offset.y;
}

function transitionKey() {
  return transitionFrom.value + '>' + transitionTo.value;
}

function transitionSettings(key) {
  return { ...DEFAULT_TRANSITION, ...manifest.transitions?.[key], ...transitions[key] };
}

function updateTransitionFields() {
  const settings = transitionSettings(transitionKey());
  for (const [key, input] of Object.entries(transitionFields)) input.value = settings[key];
  transitionHint.textContent = transitionFrom.value.split('/')[0] === transitionTo.value.split('/')[0]
    ? '时长控制姿势混合和偏移渐变。'
    : '跨形态直接切换模型，时长控制偏移渐变。';
}

function stopTransitionPreview() {
  if (!preview) return;
  preview = null;
  playButton.disabled = false;
  timeInput.disabled = false;
  stopTransitionButton.hidden = true;
}

function transitionClip(id) {
  const [form, key] = id.split('/');
  const data = models[form];
  const name = manifest.animations[form][key];
  const loop = STATES.some((state) => state.key === key && state.form === form)
    || ['move', 'skill2TakeoffLoop', 'skill3Move'].includes(key);
  return { form, key, data, name, loop, duration: data.findAnimation(name).duration };
}

function beginTransitionPreview() {
  const from = transitionClip(transitionFrom.value);
  const to = transitionClip(transitionTo.value);
  const key = transitionKey();
  const settings = transitionSettings(key);
  const sourceId = current.form + '/' + current.key;
  const sourceOffset = transitionFrom.value === sourceId
    ? DEFAULT_TRANSITION : transitionSettings(sourceId + '>' + transitionFrom.value);
  const lead = 0.45;
  const state = new spine.AnimationState(new spine.AnimationStateData(from.data));
  state.setAnimation(0, from.name, from.loop);
  state.update(from.loop ? 0 : Math.max(0, from.duration - lead));
  preview = {
    key, from, to, settings, sourceOffset, lead, state,
    skeleton: new spine.Skeleton(from.data), elapsed: 0, switched: false,
  };
  drag = null;
  playButton.disabled = true;
  timeInput.disabled = true;
  stopTransitionButton.hidden = false;
}

function updateTransitionPreview(dt) {
  const p = preview;
  const duration = Math.max(p.to.duration, p.settings.mix);
  const next = Math.min(p.lead + duration, p.elapsed + dt);
  if (!p.switched && next >= p.lead) {
    p.state.update(p.lead - p.elapsed);
    p.state.apply(p.skeleton);
    if (p.from.form !== p.to.form) {
      p.skeleton = new spine.Skeleton(p.to.data);
      p.state = new spine.AnimationState(new spine.AnimationStateData(p.to.data));
    }
    p.state.setAnimation(0, p.to.name, p.to.loop).mixDuration = p.settings.mix;
    p.elapsed = p.lead;
    p.switched = true;
  }
  p.state.update(next - p.elapsed);
  p.state.apply(p.skeleton);
  p.elapsed = next;

  const progress = p.switched
    ? (p.settings.mix > 0 ? Math.min(1, (p.elapsed - p.lead) / p.settings.mix) : 1)
    : 0;
  const { x, y } = transitionSettings(p.key);
  const blend=progress*progress*(3-2*progress);
  const a = offsetFor(p.from.form, p.from.name, p.from.key);
  const b = offsetFor(p.to.form, p.to.name, p.to.key);
  const mix = p.from.form === p.to.form ? progress : Number(p.switched);
  p.skeleton.x = (a.x + (b.x - a.x) * mix + p.sourceOffset.x * (1-blend) + x * blend) * facing;
  p.skeleton.y = a.y + (b.y - a.y) * mix + p.sourceOffset.y * (1-blend) + y * blend;
}

function updateReadout() {
  const entry = layout[current.key];
  const animation = preview
    ? `${preview.from.name} → ${preview.to.name}`
    : `动画 ${animName} · ${animDuration.toFixed(2)}s`;
  if (valsBox.textContent !== animation) valsBox.textContent = animation;
  for (const [group, axis, input] of coordinateFields) {
    if (document.activeElement === input) continue;
    const value = entry[group][axis].toFixed(1);
    if (input.value !== value) input.value = value;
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
    placeProbe(probe, data, name);
    probe.updateWorldTransform();
    const box = boundsOf(probe,headMatch);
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

  const guide = worldToScreen(0, anchorY);
  ctx2d.strokeStyle = 'rgba(255,202,74,0.7)';
  ctx2d.setLineDash([6, 5]);
  ctx2d.beginPath();
  ctx2d.moveTo(0, guide.y);
  ctx2d.lineTo(w, guide.y);
  ctx2d.stroke();
  ctx2d.setLineDash([]);
  ctx2d.fillStyle = '#ffca4a';
  ctx2d.fillText('对齐基线', 12, guide.y - 6);
  if (bodyPoint) {
    const pt=worldToScreen(bodyPoint.x,bodyPoint.y);
    ctx2d.strokeStyle='#ffca4a';
    ctx2d.beginPath();
    ctx2d.moveTo(pt.x-10,pt.y); ctx2d.lineTo(pt.x+10,pt.y);
    ctx2d.moveTo(pt.x,pt.y-10); ctx2d.lineTo(pt.x,pt.y+10);ctx2d.stroke();
  }
  const entry = layout[current.key];
  const dot = worldToScreen(entry.dot.x*facing, entry.dot.y);
  ctx2d.fillStyle = 'rgba(90,168,255,0.95)';
  ctx2d.beginPath();
  ctx2d.arc(dot.x, dot.y, 6, 0, Math.PI * 2);
  ctx2d.fill();
  ctx2d.strokeStyle = 'rgba(255,255,255,0.85)';
  ctx2d.lineWidth = 1;
  ctx2d.stroke();

  const card = worldToScreen(entry.card.x*facing,entry.card.y+worldPerPixel()*dpr*12);
  const cw = 320;
  const ch = fullPanel?440:118;
  ctx2d.fillStyle = 'rgba(20,23,30,0.55)';
  ctx2d.strokeStyle = 'rgba(127,215,255,0.8)';
  ctx2d.lineWidth = 1.2;
  ctx2d.beginPath();
  ctx2d.roundRect(card.x - cw / 2, card.y - ch, cw, ch, 2);
  ctx2d.fill();
  ctx2d.stroke();
  ctx2d.fillStyle = 'rgba(200,230,255,0.9)';
  ctx2d.fillText(fullPanel?'等待回答    /    1 of 1':'会话动态    /    CODEX',card.x-140,card.y-ch+25);
  ctx2d.fillStyle='#ffca4a';
  ctx2d.fillRect(card.x-146,card.y-ch+41,3,41);
  ctx2d.fillText('等待回答',card.x-132,card.y-ch+56);
  ctx2d.fillStyle='#dfe5ec';
  ctx2d.fillText('预览消息与角色之间的距离',card.x-132,card.y-ch+78);
  ctx2d.fillStyle = 'rgba(127,215,255,0.9)';
  ctx2d.beginPath();
  ctx2d.arc(card.x, card.y, 3, 0, Math.PI * 2);
  ctx2d.fill();
}

// The same fixed origin and sampling rules as SpinePlayer::loadModel.
function measurePlacement(data, name, idle, shared) {
  const clip = data.findAnimation(name);
  const samples = Math.max(4, Math.min(40, Math.trunc(clip.duration * 12)));
  const probe = new spine.Skeleton(data);
  const hip = probe.findBone(hipBone);
  const track = new spine.AnimationState(new spine.AnimationStateData(data));
  track.setAnimation(0, name, false);
  let x = 0, y = 0, count = 0;
  let head, fallback, earTop = -Infinity;
  function extend(box, sample) {
    if (!sample) return box;
    if (!box) return sample;
    box.minX = Math.min(box.minX, sample.minX);
    box.maxX = Math.max(box.maxX, sample.maxX);
    box.maxY = Math.max(box.maxY, sample.maxY);
    return box;
  }
  for (let n = 0; n < samples; n++) {
    if (n) track.update(clip.duration / samples);
    track.apply(probe);
    limitRoot(probe);
    probe.updateWorldTransform();
    if (idle) {
      head = extend(head, boundsOf(probe, headMatch));
      if (!head) fallback = extend(fallback, boundsOf(probe, bodyMatch) || boundsOf(probe));
      earTop = Math.max(earTop, boundsOf(probe, earMatch)?.maxY ?? -Infinity);
    }
    if (shared) continue;
    if (hip?.active) {
      x += hip.worldX;
      y += hip.worldY;
    } else {
      const b = boundsOf(probe, bodyMatch) || boundsOf(probe, headMatch) || boundsOf(probe);
      if (!b) continue;
      x += (b.minX + b.maxX) / 2;
      y += (b.minY + b.maxY) / 2;
    }
    count++;
  }
  const offset = shared ?? (count ? { x: -x / count, y: anchorY - y / count } : { x: 0, y: 0 });
  if (!idle) return offset;
  const markers = head || fallback || {
    minX: -offset.x, maxX: -offset.x, maxY: (manifest.referenceHeight || 520) * .74 - offset.y,
  };
  markers.top = Math.max(markers.maxY, earTop);
  return { x: offset.x, y: offset.y, markers };
}

function preparePlacement() {
  for (const [form, data] of Object.entries(models)) {
    const names = manifest.animations[form];
    const idles = new Set(STATES.filter(state => state.form === form).map(state => names[state.key]));
    if (!idles.size) {
      delete models[form];
      continue;
    }
    // Combat shares a body offset, but each idle has its own head and ear envelope.
    let shared;
    for (const name of new Set([...idles, ...Object.values(names)])) {
      const idle = idles.has(name);
      const pose = shared && !idle ? shared : measurePlacement(data, name, idle, shared);
      placement[form].set(name, pose);
      if (form === 'battle' && !shared) shared = { x: pose.x, y: pose.y };
    }
  }
}

function positionScene() {
  if (!preview) applyBody();
  const displayed = preview ? preview.skeleton : skeleton;
  displayed.scaleX=facing;
  limitRoot(displayed);
  displayed.updateWorldTransform();
  const head = boundsOf(displayed, headMatch), ears = boundsOf(displayed, earMatch);
  const hip = displayed.findBone(hipBone);
  const body = !hip?.active ? boundsOf(displayed, bodyMatch) || head || boundsOf(displayed) : null;
  bodyPoint = hip?.active ? {x: hip.worldX, y: hip.worldY}
    : body ? {x: (body.minX + body.maxX) / 2, y: (body.minY + body.maxY) / 2} : null;
  positionMarkers(current.key, current.form, layout[current.key], savedStates[current.key]);
  return { displayed, head, ears };
}

function frame(now) {
  const dt = Math.min(0.05, (now - lastFrame) / 1000);
  lastFrame = now;
  if (preview) {
    updateTransitionPreview(dt);
  } else if (playing && animState) {
    animState.update(dt);
    animState.apply(skeleton);
    const time = animState.getCurrent(0).getAnimationTime();
    timeInput.value = String(Math.round(time * 1000));
  }
  const { displayed, head, ears } = positionScene();
  camX = 0;
  camY = (manifest.referenceHeight || 520) * .54 - 8 * worldPerPixel() * dpr;
  camera.position.x=camX;
  camera.position.y=camY;
  camera.zoom = worldPerPixel();
  gl.viewport(0, 0, glCanvas.width, glCanvas.height);
  gl.clearColor(0.06, 0.07, 0.09, 1);
  gl.clear(gl.COLOR_BUFFER_BIT);
  renderer.begin();
  renderer.drawSkeleton(displayed, true);
  renderer.end();

  updateReadout();
  drawOverlay(head,ears);
  if (!smokeTest) requestAnimationFrame(frame);
}

function testPreview() {
  function markerPositions() {
    positionScene();
    const { dot, card } = layout[current.key];
    const coords = [dot.x, dot.y, card.x, card.y];
    if (!coords.every(Number.isFinite)) throw new Error('Invalid markers: ' + current.key);
    return coords.join(',');
  }
  for (const state of STATES) {
    setState(state);
    const markers = markerPositions();
    const x = skeleton.x, y = skeleton.y;
    seek(animDuration * .6);
    if (markerPositions() !== markers) throw new Error('Unstable markers: ' + state.key);
    if (!Number.isFinite(x+y) || skeleton.x !== x || skeleton.y !== y)
      throw new Error('Unstable placement: ' + animName);
    if (!Number.isFinite(animDuration)) throw new Error('Invalid animation duration');
  }
  const markers = markerPositions();
  beginTransitionPreview();
  for (let i = 0; i < 24; i++) {
    updateTransitionPreview(.03);
    if (markerPositions() !== markers) throw new Error('Unstable transition markers');
  }
  stopTransitionPreview();
}

// Invoked only by the native smoke test with an isolated profile and export directory.
async function testSave() {
  const key = current.key;
  for (const exportCopy of [false, true]) {
    const dot = { x: exportCopy ? -12.5 : 24, y: 128.5 };
    const payload = { version: 2, operatorId: manifest.id, states: { [key]: { dot } }, transitions: {} };
    const target = await editorHost.save(payload, exportCopy);
    const saved = await editorHost.load(manifest.id);
    const actual = saved?.states?.[key]?.dot;
    if (!target || saved?.version !== 2 || saved.operatorId !== manifest.id ||
        actual?.x !== dot.x || actual?.y !== dot.y) throw new Error('Layout round trip failed');
  }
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
  const dot = worldToScreen(entry.dot.x*facing, entry.dot.y);
  const card = worldToScreen(entry.card.x*facing,entry.card.y+worldPerPixel()*dpr*12);
  if (Math.hypot(mouse.x - dot.x, mouse.y - dot.y) < 14) return 'dot';
  if (Math.abs(mouse.x - card.x) < 160 && mouse.y > card.y - (fullPanel?440:118) && mouse.y < card.y + 10) {
    return 'card';
  }
  return 'body';
}

function onPointerDown(event) {
  if (event.button !== 0 || preview) return;
  const rect = ovCanvas.getBoundingClientRect();
  const mouse = { x: event.clientX - rect.left, y: event.clientY - rect.top };
  const target = mode === 'none' ? hitWorld(mouse) : mode;
  const world = screenToWorld(mouse.x, mouse.y);
  const entry = layout[current.key];
  drag = { mouse, target, key: current.key, start: world, origin: { ...entry[target] } };
}

function onPointerMove(event) {
  if (!drag) return;
  const rect = ovCanvas.getBoundingClientRect();
  const world = screenToWorld(event.clientX - rect.left, event.clientY - rect.top);
  const entry = layout[drag.key];
  const target = drag.target;
  if (target==='body') {
    world.x=drag.start.x+(event.clientX-rect.left-drag.mouse.x)*dpr*worldPerPixel();
    world.y=drag.start.y-(event.clientY-rect.top-drag.mouse.y)*dpr*worldPerPixel();
  }
  entry[target].x = Math.round((drag.origin.x + (world.x - drag.start.x)*facing) * 10) / 10;
  entry[target].y = Math.round((drag.origin.y + world.y - drag.start.y) * 10) / 10;
}

function onPointerUp() {
  if (!drag) return;
  const { key, target, origin } = drag;
  drag = null;
  const point = layout[key][target];
  if (point.x !== origin.x || point.y !== origin.y) saveStateGroup(key, target);
}

function saveStateGroup(key, group) {
  const { x, y } = layout[key][group];
  savedStates[key] = { ...savedStates[key], [group]: { x, y } };
  saveLayout();
}

async function saveLayout(exportCopy = false) {
  const revision = ++saveRevision;
  const payload = { version: 2, operatorId: manifest.id, states: savedStates, transitions };
  try {
    const target = await editorHost.save(payload, exportCopy);
    if (revision === saveRevision) {
      msgBox.textContent = exportCopy ? '已导出：' + target : '已自动保存';
    }
  } catch (error) {
    if (revision === saveRevision) msgBox.textContent = '保存失败：' + error.message;
  }
}

function buildUi() {
  for (const state of STATES) {
    const button = document.createElement('button');
    button.textContent = state.label;
    button.dataset.key = state.key;
    button.addEventListener('click', () => setState(state));
    stateBox.appendChild(button);
  }
  for (const form of Object.keys(models)) {
    for (const [key, name] of Object.entries(manifest.animations[form])) {
      const option = document.createElement('option');
      option.value = form + '|' + name;
      option.textContent = `${form === 'base' ? '基建' : '战斗'} · ${name}`;
      animSelect.appendChild(option);
      const transitionOption = document.createElement('option');
      transitionOption.value = form + '/' + key;
      const label = STATES.find((state) => state.key === key && state.form === form)?.label;
      transitionOption.textContent = label ? `${label} · ${name}` : option.textContent + ` · ${key}`;
      transitionFrom.appendChild(transitionOption);
      transitionTo.appendChild(transitionOption.cloneNode(true));
    }
  }
  if (models.base && manifest.animations.base?.interact) transitionTo.value='base/interact';
  document.getElementById('mirror').onclick=event=>{
    facing*=-1;
    event.target.textContent=facing>0?'向左预览':'向右预览';
  };
  document.getElementById('panel').onclick=event=>{
    fullPanel=!fullPanel;
    event.target.textContent=fullPanel?'显示紧凑卡片':'显示完整卡片';
  };
  document.getElementById('reset-group').onclick=()=>{
    if (mode==='none') return;
    if (savedStates[current.key]) delete savedStates[current.key][mode];
    layout[current.key][mode]=defaultsFor(current.key,current.form)[mode];
    saveLayout();
  };
  for (const select of [transitionFrom, transitionTo]) {
    select.addEventListener('change', () => {
      stopTransitionPreview();
      updateTransitionFields();
    });
  }
  for (const [key, input] of Object.entries(transitionFields)) {
    input.addEventListener('input', () => {
      if (input.value === '' || !Number.isFinite(input.valueAsNumber)) return;
      const settings = transitionSettings(transitionKey());
      settings[key] = key === 'mix' ? Math.max(0, input.valueAsNumber) : input.valueAsNumber;
      transitions[transitionKey()] = settings;
      saveLayout();
    });
  }
  document.getElementById('preview-transition').addEventListener('click', beginTransitionPreview);
  stopTransitionButton.addEventListener('click', stopTransitionPreview);
  document.getElementById('reset-transition').addEventListener('click', () => {
    delete transitions[transitionKey()];
    stopTransitionPreview();
    updateTransitionFields();
    saveLayout();
  });
  animSelect.addEventListener('change', () => {
    const [form, name] = animSelect.value.split('|');
    if (form !== current.form) {
      animSelect.value = current.form + '|' + animName;
      return;
    }
    stopTransitionPreview();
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

  for (const [group, axis, input] of coordinateFields) {
    input.addEventListener('input', () => {
      const value = input.valueAsNumber;
      if (!Number.isFinite(value)) return;
      layout[current.key][group][axis] = value;
      saveStateGroup(current.key, group);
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
    delete savedStates[current.key];
    updateReadout();
    saveLayout();
  });
  document.getElementById('save').addEventListener('click', () => saveLayout(true));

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
  if (!editorHost) throw new Error('请通过布局编辑器启动预览。');
  await selectOperator();
  if (!gl) throw new Error('WebGL 初始化失败，请检查显卡驱动与硬件加速。');
  renderer = new spine.webgl.SceneRenderer(glCanvas, gl, false);
  renderer.skeletonRenderer.premultipliedAlpha = true;
  camera = new spine.webgl.OrthoCamera(glCanvas.width, glCanvas.height);
  resize();
  const saved = await editorHost.load(manifest.id);
  for (const form of ['base','battle']) if (manifest.models[form]) {
    models[form]=await loadModel(form);
    resolveAnimations(manifest,form,models[form]);
  }
  STATES=STATES.filter(state=>{
    const names=manifest.animations[state.form];
    if (!models[state.form]) return false;
    if (!names[state.key] && state.key.startsWith('skill')) state.key=state.key.replace('Idle','Loop');
    return !!names[state.key];
  });
  if (!STATES.length) throw new Error('找不到可用待机动作');
  preparePlacement();
  savedStates = { ...saved?.states };
  transitions = { ...saved?.transitions };
  for (const state of STATES) {
    const defaults = defaultsFor(state.key, state.form);
    const entry = savedStates[state.key];
    for (const group of Object.keys(defaults)) Object.assign(defaults[group], entry?.[group]);
    layout[state.key] = defaults;
  }
  buildUi();
  setState(STATES[0]);
  statusBox.textContent = '调整自动保存，动画衔接在下次触发时生效';
  frame(performance.now());
  if (smokeTest) {
    testPreview();
    if (query.get('testSave') === '1') await testSave();
  }
  editorHost.ready(null);
}

init().catch((error) => {
  statusBox.textContent = '加载失败：' + (error && error.message ? error.message : error);
  editorHost?.ready(String(error));
});
