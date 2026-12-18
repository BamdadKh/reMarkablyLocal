// Optional: copies reMarkable's fonts and page templates from the files desktop-app/tools/setup.js extracted
// from your own desktop app into site/vendor/ (git-ignored), so the web site uses them. Without them it uses
// system fonts and draws the common templates itself.
// usage: node site/setup.js [folder to search, default desktop-app/resources]
'use strict';
const fs = require('fs');
const path = require('path');

const source = path.resolve(process.argv[2] || path.join(__dirname, '..', 'desktop-app', 'resources'));
if (!fs.existsSync(source)) {
  console.error(`not found: ${source}\nRun node desktop-app/tools/setup.js first, or pass the folder that holds the fonts.`);
  process.exit(1);
}

const fonts = [];
const templates = [];
(function walk(dir) {
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    const full = path.join(dir, entry.name);
    if (entry.isDirectory()) walk(full);
    else if (/\.(ttf|otf)$/i.test(entry.name)) fonts.push(full);
    else if (/\.template$/i.test(entry.name)) templates.push(full);
  }
})(source);

// Prefer the upright regular face: no weight or style word in the name beats one.
const score = (file) => {
  const name = path.basename(file).toLowerCase();
  let s = 0;
  if (/regular|book|roman/.test(name)) s += 2;
  if (/variable|vf/.test(name)) s += 3;
  if (/italic|oblique|bold|light|thin|black|medium|semi|condensed|mono/.test(name)) s -= 5;
  return s;
};
const pick = (test) => fonts.filter((f) => test(path.basename(f).toLowerCase())).sort((a, b) => score(b) - score(a))[0];
const sans = pick((n) => /remarkable/.test(n) && /sans/.test(n)) || pick((n) => /sans/.test(n) && !/serif/.test(n.replace('sans', '')));
const serif = pick((n) => /remarkable/.test(n) && /serif/.test(n.replace('sans', ''))) || pick((n) => /serif/.test(n.replace('sans', '')));

const serifBold = pick((n) => /remarkable/.test(n) && /serif/.test(n.replace('sans', '')) && /-bold\./.test(n));

const out = path.join(__dirname, 'vendor');
fs.mkdirSync(out, { recursive: true });
for (const [name, file] of [['sans', sans], ['serif', serif], ['serif-bold', serifBold]]) {
  if (!file) { console.log(`no ${name} font found in ${source}`); continue; }
  const ext = path.extname(file).toLowerCase();
  for (const old of ['.ttf', '.otf']) fs.rmSync(path.join(out, name + old), { force: true });
  fs.copyFileSync(file, path.join(out, name + ext));
  console.log(`${name}: ${path.relative(source, file)}`);
}
if (!fonts.length) console.log('no fonts found');

fs.mkdirSync(path.join(out, 'templates'), { recursive: true });
for (const file of templates) fs.copyFileSync(file, path.join(out, 'templates', path.basename(file)));
console.log(`${templates.length} page templates`);
