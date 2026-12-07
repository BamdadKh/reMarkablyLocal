// Command line. Pairing and administration happen only here, on the server machine.
import { Auth } from './auth.ts';
import { loadConfig } from './config.ts';
import { createServer } from './server.ts';
import { Storage } from './storage.ts';
import { TimeMachine } from './timemachine.ts';

const usage = `usage: node src/main.ts <command>
  serve                      run the server
  code                       make a one-time pairing code (desktop app)
  approve <code>             let in a device that shows a code (tablet)
  devices                    list paired devices
  revoke <device id>         unpair a device
  import <folder> [--force]  fill the server from a library folder (xochitl format)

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

Data folder: RML_DATA, default ~/reMarkablyLocal-server`;

const args = process.argv.slice(2);
const flag = (name: string) => { const i = args.indexOf(name); if (i >= 0) args.splice(i, 1); return i >= 0; };
const option = (name: string) => { const i = args.indexOf(name); return i >= 0 ? args.splice(i, 2)[1] : undefined; };
const page = option('--page');
const force = flag('--force');
const copy = flag('--copy');
const all = flag('--all');
const [command, argument, second, third] = args;
const config = loadConfig();
const log = (line: string) => console.log(new Date().toISOString(), line);

if (command === 'serve') {
  const { server } = createServer(config, log);
  server.listen(config.port, config.listen, () =>
    log(`listening on http://${config.listen}:${config.port} as ${config.publicHost}, data in ${config.dataDir}`));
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
