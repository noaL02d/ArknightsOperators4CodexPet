const fs = require('node:fs');
const path = require('node:path');

function catalog(root) {
  const base = path.join(root, 'public/assets/operators');
  return fs.readdirSync(base).sort().flatMap((id) => {
    const dir = path.join(base,id);
    if (!/^[\w#-]{1,120}$/.test(id)) return [];
    try {
      const manifest = JSON.parse(fs.readFileSync(path.join(dir,'pet.json'),'utf8'));
      if ((manifest.id && manifest.id !== id) || !manifest.models) return [];
      return [{id,dir,manifest:{...manifest,id}}];
    } catch { return []; }
  });
}

const resolveAnimations = require('./layout-editor/resolve-animations.js');
module.exports = { catalog, resolveAnimations };
