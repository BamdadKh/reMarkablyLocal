// Compression for old versions: zstd, optionally against a similar file (the newer version),
// which leaves little more than the changes.
import zlib from 'node:zlib';

const c = zlib.constants;

// The window and match tables have to cover the base, or zstd stops finding matches in files of a few MB.
function options(baseLength: number, length: number) {
  const bits = Math.min(27, Math.max(10, Math.ceil(Math.log2(baseLength + length + 1024))));
  return {
    [c.ZSTD_c_compressionLevel]: 9,
    [c.ZSTD_c_windowLog]: bits,
    [c.ZSTD_c_hashLog]: Math.min(bits, 24),
    [c.ZSTD_c_chainLog]: Math.min(bits, 24),
    [c.ZSTD_c_enableLongDistanceMatching]: 1,
  };
}

export function compress(data: Buffer, base?: Buffer): Buffer {
  return zlib.zstdCompressSync(data, {
    ...(base?.length && { dictionary: base }),
    params: options(base?.length ?? 0, data.length),
  });
}

export function decompress(data: Buffer, base?: Buffer): Buffer {
  return zlib.zstdDecompressSync(data, {
    ...(base?.length && { dictionary: base }),
    params: { [c.ZSTD_d_windowLogMax]: 27 },
  });
}
