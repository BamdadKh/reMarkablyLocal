// How many pages a PDF has, read from its own page tree. An imported PDF needs a page list, as the
// desktop app writes one. Returns 0 when it cannot tell (encrypted or damaged).
import zlib from 'node:zlib';

const MAX_STREAM = 64 * 1024 * 1024;

export function pdfPageCount(data: Buffer): number {
  const text = data.toString('latin1');
  if (/\/Encrypt\s*(\d+\s+\d+\s+R|<<)/.test(text)) return 0;

  // every object by number; a later definition (an incremental update) replaces an earlier one
  const objects = new Map<number, string>();
  const header = /(?<!\d)(\d{1,10})\s+\d{1,5}\s+obj(?![a-zA-Z])/g;
  for (let match; (match = header.exec(text)); ) {
    const start = header.lastIndex;
    const mark = /endobj|stream\r?\n/g;
    mark.lastIndex = start;
    const end = mark.exec(text);
    if (!end) break;
    const dictionary = text.slice(start, end.index);
    objects.set(Number(match[1]), dictionary);
    if (end[0] === 'endobj') {
      header.lastIndex = mark.lastIndex;
      continue;
    }
    // skip the stream's bytes, which may look like anything
    const close = text.indexOf('endstream', mark.lastIndex);
    if (close < 0) break;
    header.lastIndex = close;
    if (!/\/Type\s*\/ObjStm/.test(dictionary)) continue;
    // newer files keep objects packed inside compressed streams
    try {
      const raw = data.subarray(mark.lastIndex, close);
      const inside = (/\/FlateDecode/.test(dictionary)
        ? zlib.inflateSync(raw, { maxOutputLength: MAX_STREAM, finishFlush: zlib.constants.Z_SYNC_FLUSH })
        : raw).toString('latin1');
      const first = Number(/\/First\s+(\d+)/.exec(dictionary)?.[1]);
      const table = inside.slice(0, first).trim().split(/\s+/).map(Number);
      for (let i = 0; i + 1 < table.length; i += 2)
        objects.set(table[i], inside.slice(first + table[i + 1], i + 3 < table.length ? first + table[i + 3] : undefined));
    } catch { /* a damaged stream: the objects may be found elsewhere */ }
  }

  const reference = (from: string | undefined, key: string) => {
    const found = new RegExp(`/${key}\\s+(\\d+)\\s+\\d+\\s+R`).exec(from ?? '');
    return found ? objects.get(Number(found[1])) : undefined;
  };
  const roots = [...text.matchAll(/\/Root\s+(\d+)\s+\d+\s+R/g)];
  const catalog = objects.get(Number(roots.at(-1)?.[1]));
  const pages = reference(catalog, 'Pages');
  if (!pages) return 0;
  const count = /\/Count\s+(\d+)(\s+\d+\s+R)?/.exec(pages);
  if (!count) return 0;
  const value = count[2] ? Number(objects.get(Number(count[1]))?.trim()) : Number(count[1]);
  return Number.isInteger(value) && value > 0 && value <= 17_576 ? value : 0;
}
