// Settings come from <dataDir>/config.json, so nothing about one installation is in the source.
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import type { BackupSettings } from './backup.ts';
import type { Smtp } from './mail.ts';

import type { IceServer } from './screenshare.ts';
import type { IntegrationConfig } from './integrations.ts';

export interface Config {
  dataDir: string;
  port: number;
  /** Address to listen on. Keep it local: a tunnel or reverse proxy provides the public side. */
  listen: string;
  /** Public host name clients use, e.g. sync.example.com */
  publicHost: string;
  /** Value of the "tectonic" token claim; clients build <tectonic>.tectonic.remarkable.com from it. */
  tectonic: string;
  /** Sync index format offered to clients (3 or 4). */
  schemaVersion: number;
  maxBodyBytes: number;
  /** Also answer /gentree/v1, the newer sync protocol. Untested against a real client. */
  gentree: boolean;
  /** 'claude' turns on handwriting conversion, which sends the converted writing to Anthropic. */
  handwriting: 'off' | 'claude';
  /** The Claude Code program, and the model it reads handwriting with. */
  claudePath: string;
  handwritingModel: string;
  /** Your mail account, for sharing by email. Set it with "node src/main.ts mail". */
  smtp?: Smtp;
  account: { id: string; email: string; name: string };
  /** STUN or TURN servers offered to screen share. None: it works on one network only. */
  iceServers: IceServer[];
  /** Places the tablet may browse, import from and export to. */
  integrations: IntegrationConfig[];
  /** Where the data folder is backed up to. Unset: no backups. */
  backup?: BackupSettings;
}

export const defaultDataDir = () => process.env.RML_DATA ?? path.join(os.homedir(), 'reMarkablyLocal-server');

export function loadConfig(dataDir = defaultDataDir()): Config {
  const defaults = {
    port: 8484,
    listen: '127.0.0.1',
    publicHost: 'localhost:8484',
    tectonic: 'eu',
    schemaVersion: 3,
    maxBodyBytes: 200 * 1024 * 1024,
    gentree: false,
    handwriting: 'off' as const,
    claudePath: 'claude',
    handwritingModel: 'sonnet',
    account: { id: 'local|owner', email: 'owner@localhost', name: 'Owner' },
    iceServers: [],
    integrations: [],
  };
  const file = path.join(dataDir, 'config.json');
  if (!fs.existsSync(file)) {
    fs.mkdirSync(dataDir, { recursive: true });
    fs.writeFileSync(file, JSON.stringify(defaults, null, 2) + '\n');
  }
  return { ...defaults, ...JSON.parse(fs.readFileSync(file, 'utf8')), dataDir };
}

/** Changes one setting in config.json, leaving the rest as they are. */
export function saveSetting(dataDir: string, name: keyof Config, value: unknown) {
  const file = path.join(dataDir, 'config.json');
  const settings = JSON.parse(fs.readFileSync(file, 'utf8'));
  fs.writeFileSync(file, JSON.stringify({ ...settings, [name]: value }, null, 2) + '\n');
}
