// "Send by email" and "share as a link" from the tablet.
import crypto from 'node:crypto';
import fs from 'node:fs';
import path from 'node:path';
import { HttpError } from './http.ts';
import { isAddress } from './mail.ts';
import type { Message } from './mail.ts';

/** A link stops working after this. */
export const SHARE_DAYS = 30;

const PNG = Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]);
const TOKEN = /^[A-Za-z0-9_-]{24}$/;

export async function parseForm(body: Buffer, contentType: string) {
  try {
    return await new Response(new Uint8Array(body), { headers: { 'content-type': contentType } }).formData();
  } catch {
    throw new HttpError(400, 'invalid form data');
  }
}

const addresses = (values: unknown[]) => {
  const list = values.flatMap((v) => String(v).split(/[,;]/)).map((v) => v.trim()).filter(Boolean);
  if (list.length > 20 || !list.every(isAddress)) throw new HttpError(400, 'bad recipient');
  return list;
};

/** The tablet's email form: to, reply-to, subject, html and attachment files. */
export async function emailFrom(form: FormData): Promise<Message> {
  const to = addresses(form.getAll('to'));
  if (!to.length) throw new HttpError(400, 'no recipient');
  const replyTo = String(form.get('reply-to') ?? '').trim();
  const attachments = [];
  for (const part of form.getAll('attachment')) {
    if (typeof part === 'string') throw new HttpError(400, 'attachment without a file name');
    attachments.push({ name: part.name, type: part.type, data: Buffer.from(await part.arrayBuffer()) });
  }
  return {
    to, attachments,
    replyTo: isAddress(replyTo) ? replyTo : undefined,
    subject: String(form.get('subject') ?? 'Document from my reMarkable'),
    html: String(form.get('html') ?? ''),
  };
}

/** The tablet's link form: the picture of one page, and who else should be sent the link. */
export async function pageFrom(form: FormData) {
  const page = form.get('page');
  if (!page || typeof page === 'string') throw new HttpError(400, 'no page picture');
  const picture = Buffer.from(await page.arrayBuffer());
  if (!picture.subarray(0, PNG.length).equals(PNG)) throw new HttpError(400, 'the page is not a PNG');
  let list: unknown = [];
  try { list = JSON.parse(String(form.get('metadata') ?? '{}')).MailList ?? []; } catch { /* no recipients */ }
  return { picture, mailTo: addresses(Array.isArray(list) ? list : []) };
}

/** Pages shared as links: one file each, named by the secret in the link. */
export class Shares {
  dir: string;
  constructor(dataDir: string) { this.dir = path.join(dataDir, 'shares'); }

  add(picture: Buffer) {
    fs.mkdirSync(this.dir, { recursive: true });
    this.list(); // drops the expired ones
    const token = crypto.randomBytes(18).toString('base64url');
    fs.writeFileSync(path.join(this.dir, `${token}.png`), picture);
    return token;
  }

  get(token: string) {
    return this.list().some((s) => s.token === token) ? fs.readFileSync(path.join(this.dir, `${token}.png`)) : null;
  }

  list() {
    if (!fs.existsSync(this.dir)) return [];
    return fs.readdirSync(this.dir).flatMap((file) => {
      const token = file.replace(/\.png$/, '');
      if (!TOKEN.test(token)) return [];
      const full = path.join(this.dir, file);
      const { mtimeMs, size } = fs.statSync(full);
      if (Date.now() - mtimeMs < SHARE_DAYS * 86_400_000) return [{ token, created: mtimeMs, size }];
      fs.rmSync(full, { force: true });
      return [];
    });
  }

  remove(token: string) {
    if (!TOKEN.test(token) || !this.list().some((s) => s.token === token)) return false;
    fs.rmSync(path.join(this.dir, `${token}.png`));
    return true;
  }
}
