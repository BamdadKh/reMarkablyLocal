// Screen share signalling (/screenshare/v1). The tablet opens a room, a viewer joins it, and the two swap
// WebRTC offers through here: each sends over HTTP and receives on the notification socket. The picture
// itself goes straight from the tablet to the viewer and never passes this server.
import crypto from 'node:crypto';
import type { IncomingMessage, ServerResponse } from 'node:http';
import { HttpError, SMALL_BODY, readBody } from './http.ts';
import type { Notifier } from './notify.ts';

/** Passed to the clients as it is. */
export interface IceServer { url: string; username?: string; credential?: string }

/** A room whose tablet has not been heard from for this long is gone. */
export const ROOM_TTL = 5 * 60_000;

export interface Room { id: string; owner: string; members: Set<string>; seen: number }

export class Rooms {
  private rooms = new Map<string, Room>();
  private now: () => number;

  constructor(now: () => number = Date.now) { this.now = now; }

  /** A device shares one screen: its earlier room is replaced. */
  create(owner: string): Room {
    this.expire();
    for (const room of this.rooms.values()) if (room.owner === owner) this.rooms.delete(room.id);
    const room = { id: crypto.randomUUID(), owner, members: new Set<string>(), seen: this.now() };
    this.rooms.set(room.id, room);
    return room;
  }

  get(id: string) {
    this.expire();
    return this.rooms.get(id);
  }

  /** The newest room of another device. */
  active(device: string) {
    this.expire();
    return [...this.rooms.values()].reverse().find((room) => room.owner !== device);
  }

  touch(room: Room, device: string) {
    if (room.owner === device) room.seen = this.now();
  }

  delete(id: string) { this.rooms.delete(id); }

  private expire() {
    for (const room of this.rooms.values()) if (this.now() - room.seen > ROOM_TTL) this.rooms.delete(room.id);
  }
}

const object = (value: unknown): value is Record<string, unknown> =>
  value !== null && typeof value === 'object' && !Array.isArray(value);

/** Creating and joining come without a body. */
async function readOptional(req: IncomingMessage): Promise<Record<string, unknown>> {
  const text = (await readBody(req, SMALL_BODY)).toString('utf8').trim();
  if (!text) return {};
  try {
    const value: unknown = JSON.parse(text);
    if (object(value)) return value;
  } catch { /* refused below */ }
  throw new HttpError(400, 'invalid JSON');
}

type Send = (res: ServerResponse, status: number, body?: unknown) => void;

/** Returns a handler that says whether the request was a screen share one. */
export function createScreenshare(notifier: Notifier, iceServers: IceServer[], send: Send,
  log: (line: string) => void, rooms = new Rooms()) {
  const describe = (room: Room) => ({ roomId: room.id, iceServers });

  return async (req: IncomingMessage, res: ServerResponse, path: string, user: () => string) => {
    if (!path.startsWith('/screenshare/v1/')) return false;
    const match = /^\/screenshare\/v1\/rooms(?:\/([0-9a-zA-Z-]{1,64}))?(?:\/(join|keepalive|messages\/broadcast|messages\/direct))?$/
      .exec(path);
    if (!match) return false;
    const [, id, action] = match;
    const method = req.method ?? 'GET';
    const device = user();
    const reply = (status: number, body: unknown = {}) => { send(res, status, body); return true; };
    const join = (room: Room) => {
      if (room.owner !== device) room.members.add(device);
      log(`screen share: ${device} joined the room of ${room.owner}`);
      return reply(200, describe(room));
    };

    if (!id) {
      if (method !== 'POST' || action) return false;
      await readOptional(req);
      const room = rooms.create(device);
      log(`screen share: ${device} opened a room`);
      notifier.publish({ event: 'ScreenshareRoomCreated', sourceDeviceID: device, roomId: room.id }, { except: device });
      return reply(200, describe(room));
    }

    if (id === 'join-active') {
      if (method !== 'POST' || action) return false;
      await readOptional(req);
      const room = rooms.active(device);
      return room ? join(room) : reply(404, { message: 'no active room' });
    }

    const body = method === 'POST' ? await readOptional(req) : {};
    const room = rooms.get(id);
    if (!room) return reply(404, { message: 'room not found' });
    if (method === 'POST' && action === 'join') return join(room);

    const inRoom = (who: string) => who === room.owner || room.members.has(who);
    if (!action) {
      if (method === 'GET') return reply(200, describe(room));
      if (method !== 'DELETE') return false;
      if (device === room.owner) {
        rooms.delete(room.id);
        log(`screen share: ${device} closed its room`);
      } else room.members.delete(device);
      return reply(200);
    }
    if (method !== 'POST') return false;
    if (!inRoom(device)) return reply(403, { message: 'join the room first' });
    rooms.touch(room, device);
    if (action === 'keepalive') return reply(200);

    const { payload, targetClientId } = body;
    if (!object(payload)) throw new HttpError(400, 'payload is required');
    let targets: string[];
    if (action === 'messages/direct') {
      if (typeof targetClientId !== 'string' || !inRoom(targetClientId))
        return reply(404, { message: 'no such client in the room' });
      targets = [targetClientId];
    } else targets = [room.owner, ...room.members].filter((who) => who !== device);
    // the clients expect the payload as base64 of its JSON text
    const reached = notifier.publish({ event: 'ScreenshareMessage', sourceDeviceID: device, roomId: room.id },
      { only: targets, data: Buffer.from(JSON.stringify(payload)).toString('base64') });
    // kinds only: the descriptions hold network addresses
    const kind = [payload.type, object(payload.payload) ? payload.payload.type : undefined].filter(Boolean).join('/');
    log(`screen share: ${kind.slice(0, 40) || 'message'} from ${device}, ${reached} connection(s) reached`);
    return reply(200);
  };
}
