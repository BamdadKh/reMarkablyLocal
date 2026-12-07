// Extracts what the build needs from your own installed reMarkable desktop app:
//   desktop-app/resources/  the interface files embedded in the executable
//   desktop-app/reference/  class metadata used to generate placeholder classes
// Both folders are git-ignored. usage: node desktop-app/tools/setup.js [path to reMarkable.exe]
'use strict';
const { execFileSync } = require('child_process');
const fs = require('fs');
const os = require('os');
const path = require('path');

const exe = process.argv[2] || 'C:/Program Files/reMarkable/reMarkable.exe';
if (!fs.existsSync(exe)) {
  console.error(`not found: ${exe}\nInstall the official reMarkable desktop app 3.29.0 or pass the path to reMarkable.exe.`);
  process.exit(1);
}
const app = path.resolve(__dirname, '..');
const run = (script, out) => execFileSync(process.execPath, [path.join(__dirname, script), exe, out], { stdio: 'inherit' });
const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'rm-setup-'));
try {
  const resources = path.join(app, 'resources');
  const reference = path.join(app, 'reference');
  run('rcc_extract.js', path.join(tmp, 'resources'));
  fs.rmSync(path.join(tmp, 'resources', '_manifest.json'), { force: true });
  run('moc_extract.js', path.join(tmp, 'moc'));
  fs.rmSync(resources, { recursive: true, force: true });
  fs.rmSync(reference, { recursive: true, force: true });
  fs.cpSync(path.join(tmp, 'resources'), resources, { recursive: true });
  fs.cpSync(path.join(tmp, 'moc', 'headers'), path.join(reference, 'moc_headers'), { recursive: true });
  for (const f of ['metaobjects.json', 'qml_types.json']) fs.copyFileSync(path.join(tmp, 'moc', f), path.join(reference, f));
  console.log('done: desktop-app/resources and desktop-app/reference are ready');
} finally {
  fs.rmSync(tmp, { recursive: true, force: true });
}
