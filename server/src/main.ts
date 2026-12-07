// Command line. Pairing and administration happen only here, on the server machine.
import { Auth } from './auth.ts';
import { loadConfig } from './config.ts';
import { createServer } from './server.ts';
import { Storage } from './storage.ts';

const usage = `usage: node src/main.ts <command>
  serve                    run the server
  code                     make a one-time pairing code (desktop app)
  approve <code>           let in a device that shows a code (tablet)
  devices                  list paired devices
  revoke <device id>       unpair a device
  history                  list earlier states of the library
  restore <generation>     publish an earlier state again
  import <folder> [--force]  fill the server from a library folder (xochitl format)
Data folder: RML_DATA, default ~/reMarkablyLocal-server`;

const [command, argument, flag] = process.argv.slice(2);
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
  switch (command) {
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
    case 'history':
      console.table(storage.history());
      break;
    case 'restore': {
      const root = storage.restore(Number(argument));
      console.log(`restored: generation ${root.generation}. Devices pick it up on their next sync.`);
      break;
    }
    case 'import':
      if (!argument) fail(usage);
      else console.log(storage.importLibrary(argument, config.schemaVersion, flag === '--force'));
      break;
    default:
      fail(usage);
  }
  storage.close();
}
