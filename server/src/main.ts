// Command line. Pairing and administration happen only here, on the server machine.
import path from 'node:path';
import { Auth, WebLogin } from './auth.ts';
import { backup, backups, recover } from './backup.ts';
import { defaultDataDir, loadConfig, saveSetting } from './config.ts';
import { isAddress, sendMail } from './mail.ts';
import { Shares } from './share.ts';
import { createServer } from './server.ts';
import { Storage } from './storage.ts';
import { TimeMachine } from './timemachine.ts';
import { publish, signingKey, tabletKey } from './updates.ts';

const usage = `usage: node src/main.ts <command>
  serve                      run the server
  code                       make a one-time pairing code (desktop app)
  approve <code>             let in a device that shows a code (tablet)
  devices                    list paired devices
  revoke <device id>         unpair a device
  password                   set the password of the web site (signs out every browser)
  import <folder> [--force]  fill the server from a library folder (xochitl format)

Backups of the data folder (config.json: "backup": { "to": "<folder>" })
  backup                     make one now; the server may be running
  backups                    list them
  recover <backup> [folder]  copy one into an empty data folder (default: the usual one)

Sharing from the tablet
  mail                       set the mail account that "send by email" uses, and test it
  shares                     pages shared as links
  unshare <link>             stop a link from working

Time machine. <when> is a generation from "history", a date, or "2026-12-07 14:30".
A <document> is a name, "folder/name" or the start of an id.
  history [document] [--all]             what changed, newest first
  show <when>                            the documents as they were then
  restore <when>                         bring back the whole library
  restore <when> <document>              bring back one document or folder
      [--copy]                             next to the current one, under a new name
      [--page <n>]                         only the writing on page n
  export <when> <folder> [document]      write it to a folder, leaving the server as it is
  pack                                   store older versions compactly now
  stats                                  space used

Updates for your devices (server/deploy/build.ps1 calls the first)
  publish <app|tablet> <folder> <version>  make these files the newest build
  update-keys                              a tablet's update.conf: what it needs to fetch and check builds

Data folder: RML_DATA, default ~/reMarkablyLocal-server`;

const args = process.argv.slice(2);
const flag = (name: string) => { const i = args.indexOf(name); if (i >= 0) args.splice(i, 1); return i >= 0; };
const option = (name: string) => { const i = args.indexOf(name); return i >= 0 ? args.splice(i, 2)[1] : undefined; };
const page = option('--page');
const force = flag('--force');
const copy = flag('--copy');
const all = flag('--all');
const [command, argument, second, third] = args;

// Before anything that would create a data folder: recovering needs an empty one.
if (command === 'recover') {
  if (!argument) { console.error(usage); process.exit(1); }
  const target = path.resolve(second ?? defaultDataDir());
  try {
    const found = recover(path.resolve(argument), target);
    console.log(`recovered into ${target}: all ${found.states} states and their ${found.files} files read back`);
    process.exit(0);
  } catch (error) {
    console.error((error as Error).message);
    process.exit(1);
  }
}

const config = loadConfig();
/** Reads a line, showing it unless it is secret. Works from a pipe too (one line per question). */
let typedAhead = '';
function ask(prompt: string, secret = false) {
  return new Promise<string>((resolve) => {
    const input = process.stdin;
    process.stdout.write(prompt);
    let text = '';
    const done = () => {
      input.off('data', onData);
      if (input.isTTY) input.setRawMode(false);
      input.pause();
      process.stdout.write('\n');
      resolve(text);
    };
    const onData = (chunk: Buffer | string) => {
      const chars = [...chunk.toString()];
      for (let i = 0; i < chars.length; i++) {
        const ch = chars[i];
        if (ch === '\r' || ch === '\n' || ch === '\u0004') {
          typedAhead = chars.slice(chars[i + 1] === '\n' && ch === '\r' ? i + 2 : i + 1).join('');
          return done();
        }
        if (ch === '\u0003') process.exit(130);
        if (ch === '\u007f' || ch === '\b') text = text.slice(0, -1);
        else text += ch;
        if (!secret && input.isTTY) process.stdout.write(ch === '\u007f' || ch === '\b' ? '\b \b' : ch);
      }
    };
    if (typedAhead.includes('\n')) { const ahead = typedAhead; typedAhead = ''; return onData(ahead); }
    text = typedAhead;
    typedAhead = '';
    if (input.isTTY) input.setRawMode(true);
    input.on('data', onData);
    input.resume();
  });
}

const log = (line: string) => console.log(new Date().toISOString(), line);

if (command === 'serve') {
  const { server } = createServer(config, log);
  server.listen(config.port, config.listen, () =>
    log(`listening on http://${config.listen}:${config.port} as ${config.publicHost}, data in ${config.dataDir}`));
} else if (command === 'backup') {
  await backup(config.dataDir, config.backup, log).catch((error: Error) => {
    log(`backup failed: ${error.message}`);
    process.exitCode = 1;
  });
} else if (command === 'backups') {
  const names = config.backup?.to ? backups(config.backup.to) : [];
  if (!names.length) console.log('no backups');
  for (const name of names) console.log(path.join(config.backup!.to, name));
} else {
  const storage = new Storage(config.dataDir);
  const auth = new Auth(storage.db, config);
  const fail = (message: string) => { console.error(message); process.exitCode = 1; };
  const time = new TimeMachine(storage, config.schemaVersion);
  try { switch (command) {
    case 'code':
      console.log(`${auth.newCode()}   (valid for 10 minutes, works once)`);
      break;
    case 'approve':
      if (argument && auth.approve(argument)) console.log('approved');
      else fail('no device is waiting with that code');
      break;
    case 'password': {
      const password = await ask('new password for the web site: ', true);
      if (password.length < 8) { fail('use at least 8 characters'); break; }
      if (await ask('again: ', true) !== password) { fail('the two did not match'); break; }
      new WebLogin(storage.db, auth).setPassword(password);
      const scheme = /^(localhost|127\.0\.0\.1)(:|$)/.test(config.publicHost) ? 'http' : 'https';
      console.log(`set. Sign in at ${scheme}://${config.publicHost}/`);
      break;
    }
    case 'mail': {
      console.log('The SMTP settings of your mail provider. With Gmail and similar, use an app password.');
      const host = (await ask('server (for example smtp.gmail.com): ')).trim();
      const port = Number((await ask('port [465]: ')).trim() || 465);
      const user = (await ask('user name (your address): ')).trim();
      const password = await ask('password: ', true);
      if (!host || !Number.isInteger(port) || !password || !isAddress(user)) { fail('nothing saved: something is missing'); break; }
      const smtp = { host, port, user, password };
      await sendMail(smtp, { to: [user], subject: 'reMarkablyLocal can send mail', attachments: [],
        html: '<p>Sharing by email from your tablet will use this account.</p>' });
      saveSetting(config.dataDir, 'smtp', smtp);
      console.log(`saved, and a test message was sent to ${user}. Restart the server to use it.`);
      break;
    }
    case 'shares':
      console.table(new Shares(config.dataDir).list().map((s) =>
        ({ link: s.token, created: new Date(s.created).toLocaleString('sv'), bytes: s.size })));
      break;
    case 'unshare':
      if (argument && new Shares(config.dataDir).remove(argument.replace(/^.*\/s\//, ''))) console.log('removed');
      else fail('no such link');
      break;
    case 'devices':
      console.table(auth.devices());
      break;
    case 'revoke':
      if (argument && auth.revoke(argument)) console.log('revoked');
      else fail('no such device');
      break;
    case 'history': {
      const log = time.log(all ? Infinity : 30, argument ? time.find(argument) : undefined);
      for (const state of log.reverse()) {
        console.log(`${state.generation}  ${new Date(state.created).toLocaleString('sv')}  ${state.device ?? ''}`);
        const shown = state.changes.slice(0, all ? Infinity : 12);
        for (const line of shown) console.log(`    ${line}`);
        if (shown.length < state.changes.length) console.log(`    ... and ${state.changes.length - shown.length} more`);
      }
      break;
    }
    case 'show': {
      if (!argument) { fail(usage); break; }
      const state = time.state(argument);
      const tree = time.tree(state.hash);
      console.log(`as of ${new Date(state.created).toLocaleString('sv')} (generation ${state.generation})`);
      const lines = [...tree.values()].filter((doc) => !doc.deleted)
        .map((doc) => `  ${doc.id.slice(0, 8)}  ${time.path(tree, doc.id)}${doc.folder ? '/' : ''}`);
      for (const line of lines.sort((x, y) => x.slice(12).localeCompare(y.slice(12)))) console.log(line);
      break;
    }
    case 'restore': {
      if (!argument) { fail(usage); break; }
      if (!second) {
        const root = storage.restore(time.state(argument).generation);
        console.log(`restored: generation ${root.generation}. Devices pick it up on their next sync.`);
        break;
      }
      const result = time.restore(argument, time.find(second),
        { copy, page: page === undefined ? undefined : Number(page) });
      for (const name of result.restored) console.log(`restored ${name}`);
      console.log(`from ${new Date(result.from.created).toLocaleString('sv')}, now generation ${result.generation}`);
      break;
    }
    case 'export':
      if (!argument || !second) fail(usage);
      else console.log(time.export(argument, second, third ? time.find(third) : undefined));
      break;
    case 'pack':
      console.log(`packed ${await storage.compact()} states`);
      break;
    case 'stats': {
      const mb = (n: number) => `${(n / 1048576).toFixed(1)} MB`;
      console.log(`states recorded: ${storage.history().length}\nfiles on disk:   ${mb(storage.blobs.diskBytes())}`);
      break;
    }
    case 'publish': {
      if ((argument !== 'app' && argument !== 'tablet') || !second || !/^\d+$/.test(third ?? '')) { fail(usage); break; }
      const built = publish(config.dataDir, argument, second, Number(third));
      console.log(`published ${argument} ${built.version}: ${built.files.length} files`);
      break;
    }
    case 'update-keys':
      console.log(`key ${tabletKey(config.dataDir)}\npublic ${signingKey(config.dataDir).publicKey}`);
      break;
    case 'import':
      if (!argument) fail(usage);
      else console.log(storage.importLibrary(argument, config.schemaVersion, force));
      break;
    default:
      fail(usage);
  } } catch (error) {
    fail((error as Error).message);
  }
  storage.close();
}
