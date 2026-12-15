// Build a manifest from local, already unpacked Spine 3.8 files.
import fs from 'node:fs';
import path from 'node:path';
import {fileURLToPath} from 'node:url';
import {spawnSync} from 'node:child_process';

const root = fileURLToPath(new URL('..', import.meta.url));
const option = (key, fallback) => {
  const i = process.argv.indexOf('--' + key);
  return i < 0 ? fallback : process.argv[i+1];
};
const id = option('id', '');
if (!/^[\w#-]{1,120}$/.test(id)) throw Error('Specify --id <operator-directory>');
const assets = path.resolve(option('assets', path.join(root,'public/assets')));
const dir = path.join(assets,'operators',id);
const target = path.join(dir,'pet.json');
const existing = fs.existsSync(target);
const manifest = existing ? JSON.parse(fs.readFileSync(target,'utf8')) : {
  version:2, id, name:option('name',id), spineVersion:'3.8',
  referenceHeight:640, referenceWidth:650, models:{}, animations:{},
};
if (!existing) {
  if (fs.existsSync(path.join(dir,'avatar.png'))) manifest.avatar = 'avatar.png';
  for (const [form,folder] of [['base','build'],['battle','front']]) {
    const model = path.join(dir,'spine',folder);
    if (!fs.existsSync(model)) continue;
    const files = fs.readdirSync(model).filter(f=>f.endsWith('.skel'));
    if (files.length !== 1) throw Error('Expected one .skel file in '+model);
    const name = files[0].slice(0,-5);
    if (!fs.existsSync(path.join(model,name+'.atlas'))) throw Error('Missing atlas for '+name);
    const base = 'spine/'+folder+'/'+name;
    manifest.models[form] = {skel:base+'.skel', atlas:base+'.atlas'};
  }
  if (!Object.keys(manifest.models).length) throw Error('Expected spine/build or spine/front');
  fs.writeFileSync(target,JSON.stringify(manifest,null,2)+'\n',{flag:'wx'});
}
const exe = option('exe',path.join(root,'native/build/ArknightsPet.exe'));
const result = spawnSync(exe,['--assets',assets,'--validate-operator',id],{encoding:'utf8'});
if (result.error || result.status !== 0) {
  console.error(result.error || result.stderr || result.stdout);
  throw Error('Validation failed. Check the model paths and idle mapping in '+target);
}
for (const line of result.stdout.split(/\r?\n/)) {
  const [kind,index,key,clip] = line.split('\t');
  if (kind === 'mapped' && !existing) {
    const form = ['base','battle'][index];
    (manifest.animations[form] ??= {})[key]=clip;
  }
  if (kind === 'unmapped' || line.startsWith('state ')) console.log(line);
}
if (!existing) fs.writeFileSync(target,JSON.stringify(manifest,null,2)+'\n');
console.log(existing?'Validated existing manifest without changes':'Generated manifest',target);
