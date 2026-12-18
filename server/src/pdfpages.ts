// Pictures of PDF pages, to draw under the writing. Uses the renderer built into Windows, so there is nothing
// to install; elsewhere the web site shows the writing alone and offers the PDF itself.
// Each page is drawn once and kept in <dataDir>/page-cache, which is safe to delete.
import { execFile } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

export interface PdfPage { png: Buffer; width: number; height: number } // size in points
/** Draws page `page` (from 0) of the file into a PNG and tells its size in points. */
export type PdfRenderer = (pdf: string, page: number, png: string) => Promise<{ width: number; height: number }>;

const script = fileURLToPath(new URL('pdfpage.ps1', import.meta.url));
const PIXELS = 1600; // across the page

const windowsRenderer: PdfRenderer = (pdf, page, png) => new Promise((resolve, reject) => {
  const powershell = path.join(process.env.SystemRoot ?? 'C:\\Windows', 'System32', 'WindowsPowerShell', 'v1.0', 'powershell.exe');
  const args = ['-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'RemoteSigned', '-File', script,
    '-Pdf', pdf, '-Page', String(page), '-Out', png, '-Width', String(PIXELS)];
  // A PowerShell 7 parent would hand down its own module folders, which this one cannot load from.
  const env = { ...process.env };
  delete env.PSModulePath;
  execFile(powershell, args, { timeout: 60_000, windowsHide: true, env }, (error, stdout) => {
    const [w, h] = String(stdout).trim().split(' ').map(Number);
    if (error || !(w > 0 && h > 0)) return reject(error ?? new Error('no page size'));
    resolve({ width: (w * 72) / 96, height: (h * 72) / 96 });
  });
});

export class PdfPages {
  private dir: string;
  private renderer: PdfRenderer | null;
  private pending = new Map<string, Promise<PdfPage | null>>();
  private queue: Promise<unknown> = Promise.resolve();
  private failed = new Set<string>();

  constructor(dir: string, renderer: PdfRenderer | null = process.platform === 'win32' ? windowsRenderer : null) {
    this.dir = path.resolve(dir);
    this.renderer = renderer;
  }

  get available() { return this.renderer !== null; }

  /** One page of the PDF with this hash; null when it cannot be drawn. */
  page(hash: string, pdf: () => Buffer, index: number): Promise<PdfPage | null> {
    const name = `${hash}-${index}`;
    let job = this.pending.get(name);
    if (!job) {
      const cached = this.cached(name);
      if (cached) return Promise.resolve(cached);
      if (!this.renderer || this.failed.has(name)) return Promise.resolve(null);
      // one at a time: a whole document is asked for at once, and each drawing starts a program
      job = this.queue.then(() => this.render(name, pdf, index)).finally(() => this.pending.delete(name));
      this.queue = job;
      this.pending.set(name, job);
    }
    return job;
  }

  private cached(name: string): PdfPage | null {
    try {
      const { width, height } = JSON.parse(fs.readFileSync(path.join(this.dir, `${name}.json`), 'utf8'));
      return { png: fs.readFileSync(path.join(this.dir, `${name}.png`)), width, height };
    } catch {
      return null;
    }
  }

  private async render(name: string, pdf: () => Buffer, index: number): Promise<PdfPage | null> {
    const source = path.join(this.dir, `${name}.pdf`);
    try {
      fs.mkdirSync(this.dir, { recursive: true });
      fs.writeFileSync(source, pdf());
      const size = await this.renderer!(source, index, path.join(this.dir, `${name}.png`));
      fs.writeFileSync(path.join(this.dir, `${name}.json`), JSON.stringify(size)); // last: marks it complete
      return this.cached(name);
    } catch {
      this.failed.add(name);
      return null;
    } finally {
      fs.rmSync(source, { force: true });
    }
  }
}
