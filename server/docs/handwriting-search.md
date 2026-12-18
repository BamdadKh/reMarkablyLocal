# Handwriting search (planned, not built)

Search offers names, tags and typed text (`../src/search.ts`). This is what is left for handwritten words.

## Rules

- Off by default. Names and typed text keep working without it.
- A page is read only after it has stopped changing (an open notebook syncs every few seconds), in batches,
  with a configurable delay.
- Each page's result is kept under a hash of its ink, so an unchanged page is never read twice.
- Pages with no ink are skipped.
- The first pass over the existing library is a command run by hand that first says how many pages it would
  read.

## What reads the writing: to be tried, in this order

The points below about recognisers are from general knowledge. None has been checked or tried here.

1. **Windows' own ink recogniser** (`Windows.UI.Input.Inking`). Free, stays on the server machine, and takes
   the pen strokes themselves, not a picture. It should say which strokes make each word, which search needs
   to highlight a hit. To check: how well it reads this handwriting, which language packs it needs, and
   whether it works from the server's task, which runs with nobody signed in.
2. **A vision model on the server machine** (open-weight). Free per page and private, reads a picture of
   the page. Needs a capable GPU, and gives no reliable link from words to strokes.
3. **Claude**, as "Convert to text" uses it (`../src/handwriting.ts`). Likely the best at messy writing, but
   each page counts against the plan and the writing is sent to Anthropic.

Ordinary OCR, such as Tesseract, is made for print and is not expected to cope with handwriting.

Try them on about twenty real pages (neat, messy, mixed with drawings, a blank one) and count the words
each gets wrong.

## Is there writing on the page at all?

Blank pages are known from the strokes, at no cost. Telling writing from drawings only matters if Claude
does the reading: a local recogniser could then run first and send on only pages where it finds words. It
may miss messy writing that Claude would have read, so measure that on the same pages. With a local
recogniser doing the reading, no separate check is needed.

## Still to work out

The tablet takes per page `"handwritten": {"content", "mainStrokes": {"resolution": "WORD", "strokes":
[[range, ...], ...]}}` ([cloud-endpoints](../../tablet/docs/cloud-endpoints.md#search)). The format of a
`range`, which names strokes of the page, has to be read from the tablet's program first
(`FUN_00a39890` parses it; it splits the text at `;`).
