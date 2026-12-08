// Helpers shared by the sync service and the web site.
import type { IncomingMessage } from 'node:http';

export class HttpError extends Error {
  status: number;
  constructor(status: number, message: string) { super(message); this.status = status; }
}

export const SMALL_BODY = 64 * 1024; // everything except blob uploads

export function readBody(req: IncomingMessage, limit: number) {
  return new Promise<Buffer>((resolve, reject) => {
    const chunks: Buffer[] = [];
    let size = 0;
    req.on('data', (chunk: Buffer) => {
      size += chunk.length;
      if (size > limit) { reject(new HttpError(413, 'body too large')); req.destroy(); }
      else chunks.push(chunk);
    });
    req.on('end', () => resolve(Buffer.concat(chunks)));
    req.on('error', reject);
  });
}

export async function readJson(req: IncomingMessage, limit = SMALL_BODY): Promise<Record<string, unknown>> {
  try {
    const value = JSON.parse((await readBody(req, limit)).toString('utf8'));
    if (value && typeof value === 'object') return value;
  } catch (error) {
    if (error instanceof HttpError) throw error;
  }
  throw new HttpError(400, 'invalid JSON');
}
