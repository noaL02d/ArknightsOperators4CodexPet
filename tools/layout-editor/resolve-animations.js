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

if (typeof module !== 'undefined') module.exports = resolveAnimations;
