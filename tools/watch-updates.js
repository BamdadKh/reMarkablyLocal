// Tells you when reMarkable changed something that may need porting:
//   - a newer version in the public release notes,
//   - a new official desktop app on this machine: its hosts, API paths and interface files are compared
//     with the ones last accepted.
// usage: node tools/watch-updates.js [--accept] [--exe <reMarkable.exe>] [--offline]
// The first run records a baseline. Later runs report differences and exit with code 1 until --accept.
// The baseline is derived from reMarkable's software, so it is kept outside the repository
// (~/reMarkablyLocal-watch, or RML_WATCH).
'use strict';
const { execFileSync } = require('child_process');
const crypto = require('crypto');
const fs = require('fs');
const os = require('os');
const path = require('path');

const NOTES = 'https://support.remarkable.com/articles/Knowledge/Release-notes-overview';
const args = process.argv.slice(2);
const exeAt = args.indexOf('--exe');
const exe = exeAt >= 0 ? args[exeAt + 1] : 'C:/Program Files/reMarkable/reMarkable.exe';
const dir = process.env.RML_WATCH || path.join(os.homedir(), 'reMarkablyLocal-watch');
const stateFile = path.join(dir, 'state.json');
const sha = (data) => crypto.createHash('sha256').update(data).digest('hex');

const newest = (versions) => versions.sort((a, b) => a.localeCompare(b, 'en', { numeric: true })).at(-1);

async function releaseNotes() {
  const reply = await fetch(NOTES, { headers: { 'user-agent': 'update-check' }, signal: AbortSignal.timeout(30000) });
  if (!reply.ok) throw new Error(`HTTP ${reply.status}`);
  const version = newest((await reply.text()).match(/(?<![\d.])3\.\d{1,2}(?![\d.])/g) ?? []);
  if (!version) throw new Error('no version numbers on the page: its layout may have changed');
  return version;
}

function officialApp() {
  if (!fs.existsSync(exe)) return null;
  const binary = fs.readFileSync(exe);
  const hosts = new Set();
  const paths = new Set();
  // Strings are stored as 8-bit text or as UTF-16 starting on either byte.
  for (const text of [binary.toString('latin1'), binary.toString('utf16le'), binary.subarray(1).toString('utf16le')]) {
    for (const m of text.match(/[a-z0-9%.-]+\.(?:remarkable\.(?:com|engineering)|rmfakecloud\.com)/g) ?? []) hosts.add(m);
    for (const m of text.match(/\/[a-z][a-z-]*(?:\/json)?\/v?\d(?:\/[a-zA-Z0-9%_.-]+)*/g) ?? []) paths.add(m);
  }
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'rm-watch-'));
  const files = {};
  try {
    execFileSync(process.execPath, [path.join(__dirname, '..', 'desktop-app', 'tools', 'rcc_extract.js'), exe, tmp], { stdio: 'ignore' });
    for (const entry of fs.readdirSync(tmp, { recursive: true, withFileTypes: true })) {
      if (!entry.isFile() || entry.name === '_manifest.json') continue;
      const file = path.join(entry.parentPath, entry.name);
      files[path.relative(tmp, file).replaceAll('\\', '/')] = sha(fs.readFileSync(file));
    }
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
  return { hash: sha(binary), hosts: [...hosts].sort(), paths: [...paths].sort(), files };
}

function difference(before, after) {
  const was = new Set(before);
  const is = new Set(after);
  return [...after.filter((x) => !was.has(x)).map((x) => `+ ${x}`), ...before.filter((x) => !is.has(x)).map((x) => `- ${x}`)];
}

async function main() {
  const old = fs.existsSync(stateFile) ? JSON.parse(fs.readFileSync(stateFile, 'utf8')) : {};
  const now = { ...old };
  const changes = [];
  let problems = false;
  const section = (title, lines) => lines.length && changes.push(`${title}\n  ${lines.join('\n  ')}`);

  if (!args.includes('--offline')) {
    try {
      now.release = await releaseNotes();
      if (old.release && old.release !== now.release) section('Release notes', [`${old.release} -> ${now.release}: ${NOTES}`]);
      console.log(`newest version in the release notes: ${now.release}`);
    } catch (error) {
      console.error(`could not check the release notes: ${error.message}`);
      problems = true;
    }
  }

  const app = officialApp();
  if (!app) console.log(`official app not found at ${exe}, skipped`);
  else {
    if (old.app && old.app.hash !== app.hash) {
      section('Official desktop app was updated', ['run desktop-app/tools/setup.js and rebuild after reviewing']);
      section('Hosts', difference(old.app.hosts, app.hosts));
      section('API paths', difference(old.app.paths, app.paths));
      section('Interface files', [
        ...difference(Object.keys(old.app.files), Object.keys(app.files)),
        ...Object.keys(app.files).filter((f) => old.app.files[f] && old.app.files[f] !== app.files[f]).map((f) => `~ ${f}`),
      ]);
    }
    now.app = app;
    console.log(`official app: ${app.hosts.length} hosts, ${app.paths.length} API paths, ${Object.keys(app.files).length} interface files`);
  }

  // Keep the old baseline while there is something to port, so the report doesn't disappear.
  if (!changes.length || args.includes('--accept')) {
    fs.mkdirSync(dir, { recursive: true });
    fs.writeFileSync(stateFile, JSON.stringify(now));
  }
  if (changes.length) {
    console.log(`\n${changes.join('\n\n')}\n`);
    console.log(args.includes('--accept') ? 'accepted as the new baseline' : 'run again with --accept once handled');
  } else if (!problems) console.log(old.release || old.app ? 'nothing changed' : `baseline saved in ${dir}`);
  process.exitCode = changes.length && !args.includes('--accept') ? 1 : problems ? 2 : 0;
}

main();
