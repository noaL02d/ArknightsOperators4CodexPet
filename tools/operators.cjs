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

function resolveAnimations(manifest, form, data) {
  const actual = new Map(data.animations.map(a => [a.name.toLowerCase(),a.name]));
  const guesses = form === 'base'
    ? { standIdle:actual.has('relax')?'Relax':'Idle', sitIdle:'Sit', lieIdle:'Sleep', interact:'Interact', move:'Move' }
    : { idle:'Idle', start:'Start', die:'Die', attack:'Attack' };
  if (form === 'battle') for (const n of [1,2,3]) for (const part of ['Idle','Begin','End','Loop','Move','Die'])
    guesses['skill'+n+part]='Skill_'+n+'_'+part;
  const names = {...guesses,...manifest.animations?.[form]};
  for (const key of Object.keys(names)) {
    const clip = actual.get(String(names[key]).toLowerCase());
    if (clip) names[key]=clip;
    else delete names[key];
  }
  manifest.animations ??= {};
  manifest.animations[form]=names;
}
module.exports={catalog,resolveAnimations};
