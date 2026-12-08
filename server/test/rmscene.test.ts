import assert from 'node:assert/strict';
import { test } from 'node:test';
import { readScene, sceneSvg } from '../src/rmscene.ts';
import { page } from './rmfile.ts';

test('strokes of a version 6 page are read in order, deleted ones left out', () => {
  const scene = readScene(page([
    { points: [[-100, 100], [0, 200], [100, 100]] },
    { points: [[0, 0], [1, 1]], deleted: true },
    { tool: 2, color: 7, points: [[10, 10], [20, 30]] },
  ]));
  assert.equal(scene.strokes.length, 2);
  assert.deepEqual(scene.strokes[0].points.map((p) => [p.x, p.y]), [[-100, 100], [0, 200], [100, 100]]);
  assert.equal(scene.strokes[0].points[0].width, 2);
  assert.equal(scene.strokes[1].color, 7);
  const svg = sceneSvg(scene);
  assert.match(svg, /^<svg [^>]*viewBox="-702 0 1404 1872"/);
  assert.match(svg, /M-100 100L0 200L100 100/);
  assert.match(svg, /#b33e39/);
});

test('a hidden layer, an empty file and garbage draw nothing', () => {
  assert.equal(readScene(page([{ points: [[0, 0], [5, 5]] }], { hiddenLayer: true })).strokes.length, 0);
  assert.equal(readScene(Buffer.alloc(0)).strokes.length, 0);
  const junk = Buffer.concat([page([]).subarray(0, 43), Buffer.from([255, 255, 255, 255, 0, 0, 0, 5, 1, 2, 3])]);
  assert.equal(readScene(junk).strokes.length, 0);
});

test('writing below the page makes the page longer', () => {
  const svg = sceneSvg(readScene(page([{ points: [[0, 100], [0, 2500]] }])));
  assert.match(svg, /viewBox="-702 0 1404 25\d\d"/);
});
