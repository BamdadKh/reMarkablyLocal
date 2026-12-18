// The push channel (/notifications/ws/json/1): a small server-to-client WebSocket.
import crypto from 'node:crypto';
import type { IncomingMessage } from 'node:http';
import type { Duplex } from 'node:stream';

const GUID = '258EAFA5-E914-47DA-95CA-C5AB0DC85B11';

function frame(opcode: number, payload: Buffer) {
  const n = payload.length;
  let head: Buffer;
  if (n < 126) head = Buffer.from([0x80 | opcode, n]);
  else if (n < 65536) head = Buffer.from([0x80 | opcode, 126, n >> 8, n & 255]);
  else {
    head = Buffer.alloc(10);
    head[0] = 0x80 | opcode;
    head[1] = 127;
    head.writeBigUInt64BE(BigInt(n), 2);
  }
  return Buffer.concat([head, payload]);
}

export class Notifier {
  private clients = new Map<Duplex, string>(); // socket -> device id
  private pinger: NodeJS.Timeout;

  constructor() {
    // keeps proxies from closing an idle connection
    this.pinger = setInterval(() => {
      for (const socket of this.clients.keys()) socket.write(frame(0x9, Buffer.alloc(0)));
    }, 30_000);
    this.pinger.unref();
  }

  accept(req: IncomingMessage, socket: Duplex, deviceId: string) {
    const key = req.headers['sec-websocket-key'];
    if (!key) return void socket.destroy();
    const accept = crypto.createHash('sha1').update(key + GUID).digest('base64');
    socket.write('HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n' +
      `Sec-WebSocket-Accept: ${accept}\r\n\r\n`);
    this.clients.set(socket, deviceId);
    const drop = () => { this.clients.delete(socket); socket.destroy(); };
    let buffered = Buffer.alloc(0);
    socket.on('data', (chunk: Buffer) => {
      buffered = Buffer.concat([buffered, chunk]);
      // client frames are masked; only ping and close need an answer
      while (buffered.length >= 2) {
        let length = buffered[1] & 0x7f;
        let offset = 2;
        if (length === 127) return drop(); // clients send nothing that big
        if (length === 126) {
          if (buffered.length < 4) return;
          length = buffered.readUInt16BE(2);
          offset = 4;
        }
        const maskLength = buffered[1] & 0x80 ? 4 : 0;
        const end = offset + maskLength + length;
        if (buffered.length < end) return;
        const opcode = buffered[0] & 0x0f;
        if (opcode === 0x8) return drop();
        if (opcode === 0x9) {
          const payload = Buffer.from(buffered.subarray(offset + maskLength, end));
          if (maskLength) for (let i = 0; i < payload.length; i++) payload[i] ^= buffered[offset + (i % 4)];
          socket.write(frame(0xa, payload));
        }
        buffered = buffered.subarray(end);
      }
    });
    socket.on('close', drop);
    socket.on('error', drop);
  }

  /** Tells every other device that the library changed. */
  syncComplete(sourceDeviceID: string) {
    this.publish({ event: 'SyncComplete', sourceDeviceID }, { except: sourceDeviceID });
  }

  /** Sends one message to the devices in `only`, or to all but `except`; says how many connections got it. */
  publish(attributes: Record<string, string>, { only, except, data }:
    { only?: string[]; except?: string; data?: string } = {}) {
    const id = crypto.randomUUID();
    const text = Buffer.from(JSON.stringify({
      message: {
        attributes, ...(data !== undefined && { data }),
        messageId: id, message_id: id, publishTime: new Date().toISOString(),
      },
      subscription: 'local',
    }));
    let sent = 0;
    for (const [socket, device] of this.clients) {
      if (only ? !only.includes(device) : device === except) continue;
      socket.write(frame(0x1, text));
      sent++;
    }
    return sent;
  }

  close() {
    clearInterval(this.pinger);
    for (const socket of this.clients.keys()) socket.destroy();
    this.clients.clear();
  }
}
