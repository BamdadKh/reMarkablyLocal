// Sends one message through your own mail provider (SMTP). Only what sharing needs.
import crypto from 'node:crypto';
import net from 'node:net';
import tls from 'node:tls';

export interface Smtp {
  host: string;
  /** 465 speaks TLS from the start; any other port is upgraded with STARTTLS. */
  port: number;
  user: string;
  password: string;
  /** The sender, if it is not the user name. */
  from?: string;
}

export interface Attachment { name: string; type: string; data: Buffer }

export interface Message {
  to: string[];
  replyTo?: string;
  subject: string;
  html: string;
  attachments: Attachment[];
}

/** A plain address: nothing that could add a header or another SMTP command. */
export const isAddress = (text: string) =>
  text.length <= 254 && /^[^\s<>"(),:;\\[\]]+@[^\s<>"(),:;\\[\]@]+\.[^\s<>"(),:;\\[\]@.]+$/.test(text);

const wrap = (data: Buffer) => data.toString('base64').replace(/.{76}/g, '$&\r\n');

/** Header text that may hold any language. */
function header(text: string) {
  const clean = text.replace(/[\x00-\x1f\x7f]+/g, ' ').slice(0, 500);
  if (/^[\x20-\x7e]*$/.test(clean)) return clean;
  const words = [''];
  for (const letter of clean) {
    if (Buffer.byteLength(words[words.length - 1] + letter) > 42) words.push('');
    words[words.length - 1] += letter;
  }
  return words.map((word) => `=?utf-8?B?${Buffer.from(word).toString('base64')}?=`).join('\r\n ');
}

export function compose(from: string, message: Message) {
  const boundary = `rml-${crypto.randomBytes(12).toString('hex')}`;
  const lines = [
    `From: ${from}`,
    `To: ${message.to.join(', ')}`,
    ...(message.replyTo ? [`Reply-To: ${message.replyTo}`] : []),
    `Subject: ${header(message.subject)}`,
    `Date: ${new Date().toUTCString()}`,
    `Message-ID: <${crypto.randomUUID()}@${from.split('@')[1]}>`,
    'MIME-Version: 1.0',
    `Content-Type: multipart/mixed; boundary="${boundary}"`,
    '',
    `--${boundary}`,
    'Content-Type: text/html; charset=utf-8',
    'Content-Transfer-Encoding: base64',
    '',
    wrap(Buffer.from(message.html)),
  ];
  for (const file of message.attachments) {
    const name = encodeURIComponent(file.name).replace(/['()*]/g, (c) => `%${c.charCodeAt(0).toString(16)}`);
    const plain = file.name.replace(/[^\x20-\x7e]|["\\]/g, '_');
    const type = /^[\w.+-]+\/[\w.+-]+$/.test(file.type) ? file.type : 'application/octet-stream';
    lines.push(`--${boundary}`,
      `Content-Type: ${type}; name="${plain}"`,
      `Content-Disposition: attachment; filename="${plain}"; filename*=utf-8''${name}`,
      'Content-Transfer-Encoding: base64',
      '',
      wrap(file.data));
  }
  lines.push(`--${boundary}--`, '');
  return lines.join('\r\n');
}

/** Reads SMTP replies from a socket, one complete (possibly multi-line) reply at a time. */
function replies(socket: net.Socket) {
  let buffered = '';
  let waiting: { resolve: (reply: string) => void; reject: (error: Error) => void } | undefined;
  let failed: Error | undefined;
  const deliver = () => {
    const end = /^\d{3}(?: .*)?\r\n/m.exec(buffered);
    if (!end || !waiting) return;
    const reply = buffered.slice(0, end.index + end[0].length);
    buffered = buffered.slice(reply.length);
    waiting.resolve(reply);
    waiting = undefined;
  };
  const fail = (error: Error) => { failed ??= error; waiting?.reject(failed); waiting = undefined; };
  socket.on('data', (chunk) => { buffered += chunk; deliver(); });
  socket.on('error', fail);
  socket.on('close', () => fail(new Error('the mail server closed the connection')));
  return () => new Promise<string>((resolve, reject) => {
    if (failed) return reject(failed);
    waiting = { resolve, reject };
    deliver();
  });
}

const connected = (socket: net.Socket, event: 'connect' | 'secureConnect') =>
  new Promise<void>((resolve, reject) => { socket.once(event, resolve); socket.once('error', reject); });

export async function sendMail(smtp: Smtp, message: Message) {
  const from = smtp.from ?? smtp.user;
  if (!isAddress(from) || !message.to.length || !message.to.every(isAddress)) throw new Error('bad address');
  const local = smtp.host === '127.0.0.1' || smtp.host === 'localhost';
  const implicit = smtp.port === 465;
  let socket: net.Socket = implicit
    ? tls.connect({ host: smtp.host, port: smtp.port, servername: smtp.host })
    : net.connect(smtp.port, smtp.host);
  const limit = (s: net.Socket) => s.setTimeout(60_000, () => s.destroy(new Error('the mail server timed out')));
  limit(socket);
  try {
    await connected(socket, implicit ? 'secureConnect' : 'connect');
    let next = replies(socket);
    const expect = async (code: string, step: string) => {
      const reply = await next();
      // the reply is the server's own words; it never repeats the password
      if (!reply.startsWith(code)) throw new Error(`${step}: ${reply.trim().slice(0, 200)}`);
      return reply;
    };
    const say = async (line: string, code: string, step = line.split(' ')[0]) => {
      socket.write(`${line}\r\n`);
      return expect(code, step);
    };
    await expect('220', 'greeting');
    let features = await say('EHLO remarkablylocal', '250');
    if (!implicit) {
      if (/STARTTLS/i.test(features)) {
        await say('STARTTLS', '220');
        const plain = socket;
        plain.removeAllListeners('data');
        socket = tls.connect({ socket: plain, servername: smtp.host });
        limit(socket);
        await connected(socket, 'secureConnect');
        next = replies(socket);
        features = await say('EHLO remarkablylocal', '250');
      } else if (!local) {
        throw new Error('the mail server offers no encryption');
      }
    }
    await say(`AUTH PLAIN ${Buffer.from(`\0${smtp.user}\0${smtp.password}`).toString('base64')}`, '235', 'sign-in');
    await say(`MAIL FROM:<${from}>`, '250');
    for (const to of message.to) await say(`RCPT TO:<${to}>`, '25', 'recipient');
    await say('DATA', '354');
    // every line that could start with a dot is a header of ours or base64, so no dot-stuffing is needed
    await say(`${compose(from, message)}\r\n.`, '250', 'message');
    socket.write('QUIT\r\n');
  } finally {
    socket.end();
  }
}
