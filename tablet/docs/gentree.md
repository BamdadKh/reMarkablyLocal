# Gentree (`/gentree/v1`)

The "generation tree" sync protocol, as read from reMarkable's programs on 2026-12-18: the desktop app's
`reMarkable.exe` (its JSON keys and request code, by disassembly) and the tablet's `rm-sync`. **None of it has
been seen on the wire.** Our server answers it from `server/src/gentree.ts` when `config.json` says
`"gentree": true`.

## What switches a client to it: nothing found

- The sync engine starts in sync15 mode, a constant in its constructor, and every later change of state keeps
  the current mode. The mode is also read back from the client's saved `.tree` file, so a client that once ran
  gentree would stay on it. No setting, reply field or D-Bus call that selects gentree for a fresh client was
  found. The search followed the desktop build's code and was not exhaustive.
- The login token's `sync:…` scope sets a "protocol flag" (`fox` = 1, `tortoise` = 2, else 0) that xochitl
  passes to rm-sync (`setProtocolFlag`). Our server sends `tortoise`, and the tablet uses `/sync/v3`. What
  `fox` changes was not established: it turns on a periodic refresh of inactive documents, and nothing seen
  ties it to gentree. Do not try it on a library that matters.
- "Gentree is not in production" is the text of an assertion on the upload path, not a switch.

## Read from the programs

Methods and parameters:

| Call | Request |
|---|---|
| `GET GetEntries` | query `generation` |
| `GET GetFiles` | query `generation`, `entryUuid` |
| `POST EntrySession` | JSON `{uuid, preEntryGeneration, postEntryHash, ops: [{hash, path, sizeBytes, op}]}`, `op` an integer |
| `POST DeleteEntry` | JSON `{uuid, preEntryGeneration}` |
| `PutFile` | query `sessionId`, `filePath`; the file as the body |
| `GetFile` | query `fileHash` |

Replies are `{payload: …}`:

- entries: `{entries, library: {generation, hash}, lastPurgeGeneration}`. An entry is `{uuid, generation, hash,
  sizeBytes, files?}`; one that has `deletedAt` needs no hash or size. A file is `{path, hash, generation,
  sizeBytes}`. The reply to `GetFiles` must hold exactly the one entry asked for.
- sessions (`EntrySession`, `PutFile`): `{session: {id, state: "pending" | "completed"}, library}`. A session
  with nothing to upload must already be `completed`, and one upload's reply must say `completed`.

A gentree hash of a document is the sum of its files' SHA-256 hashes, each read as four big-endian 64-bit
numbers, added lane by lane modulo 2^64 (`rolling-checksum.cpp`).

## Guessed

- `PutFile` is a `PUT` and `GetFile` a `GET`: their jobs derive from the sync15 upload and download jobs.
- The library's hash is the same sum over its documents' hashes.
- A file's `path` is the name sync15 uses (`<uuid>.metadata`, `<uuid>/<page>.rm`).
- A file's `generation` is its document's.
- The reply to `DeleteEntry` (`{library}`); the client was not seen to read it.
- `deletedAt` is an ISO date; only its presence is checked by the client.
- `generation` in `GetEntries` means "changed since"; `lastPurgeGeneration` is 0, as we purge nothing.
- Error statuses (412 for a stale generation, as `/sync/v3` does).

## Not known

What the `op` integers mean. The server does not rely on it: it takes whichever reading of them ("put" or
"remove") gives the announced `postEntryHash`, and writes nothing if none does, or if two differ. The first
real session is logged as `gentree: operations 0=… 1=…`.

## Before turning it on for a real library

Try it with a client whose library can be lost, against a server with a copy of the data folder.
