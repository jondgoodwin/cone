// node test/render.js: writes test/out/render-1.html and render-2.html, two Cone files coloured by the grammar's scopes
// (a small Dark+ like palette, picked by the longest matching scope prefix). Pictures: see README.md.
const fs = require('fs');
const path = require('path');
const { loadGrammar, tokenize } = require('./load');

const ROOT = path.join(__dirname, '..', '..', '..');
const OUT = path.join(__dirname, 'out');
const PALETTE = [
  ['comment.line.documentation', '#6a9955;font-style:italic'],
  ['comment', '#6a9955'],
  ['string', '#ce9178'],
  ['constant.character.escape', '#d7ba7d'],
  ['constant.character', '#ce9178'],
  ['constant.numeric', '#b5cea8'],
  ['keyword.other.unit', '#b5cea8'],
  ['keyword.other.attribute', '#c586c0'],
  ['keyword.control', '#c586c0'],
  ['keyword.operator.word', '#569cd6'],
  ['keyword.operator', '#d4d4d4'],
  ['keyword.other.constant', '#569cd6'],
  ['keyword', '#569cd6'],
  ['storage.modifier.lifetime', '#4ec9b0;font-style:italic'],
  ['storage', '#569cd6'],
  ['entity.name.type', '#4ec9b0'],
  ['support.type', '#4ec9b0'],
  ['entity.name.function', '#dcdcaa'],
  ['entity.name.namespace', '#4ec9b0'],
  ['variable.language', '#569cd6'],
  ['variable.other', '#9cdcfe'],
  ['invalid', '#f44747'],
];
const colour = scopes => {
  for (let i = scopes.length - 1; i >= 0; i--) {
    for (const [p, c] of PALETTE) if (scopes[i] === p || scopes[i].startsWith(p + '.')) return c;
  }
  return null;
};
const esc = s => s.replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;');

function longestBlock(prefix) {
  const dir = path.join(OUT, 'blocks');
  const files = fs.readdirSync(dir).filter(f => f.startsWith(prefix + '-') && f.endsWith('.cone'));
  let best = null, n = -1;
  for (const f of files) {
    const t = fs.readFileSync(path.join(dir, f), 'utf8');
    if (t.includes('#each') && t.length > n) { n = t.length; best = { name: f, text: t }; }
  }
  return best;
}

(async () => {
  const grammar = await loadGrammar();
  const inputs = [
    { name: 'doc/manual/examples/guide-actors.cone', text: fs.readFileSync(path.join(ROOT, 'doc', 'manual', 'examples', 'guide-actors.cone'), 'utf8') },
  ];
  const b = longestBlock('mod-generativity');
  inputs.push({ name: 'longest block with #each of mod-generativity.html (' + b.name + ')', text: b.text });
  inputs.forEach((inp, i) => {
    const lines = [];
    let cur = [];
    for (const t of tokenize(grammar, inp.text.replace(/\r\n/g, '\n'))) {
      if (t.line > lines.length + 1) { lines.push(cur.join('')); cur = []; }
      const c = colour(t.scopes);
      cur.push(c ? '<span style="color:' + c + '">' + esc(t.text) + '</span>' : esc(t.text));
    }
    lines.push(cur.join(''));
    const html = '<!doctype html><meta charset="utf-8"><body style="background:#1e1e1e;margin:0;padding:8px">' +
      '<div style="color:#808080;font:12px sans-serif">' + esc(inp.name) + '</div>' +
      '<pre style="color:#d4d4d4;font:13px/1.35 Consolas,monospace;margin:4px 0">' + lines.join('\n') + '</pre>';
    fs.mkdirSync(OUT, { recursive: true });
    fs.writeFileSync(path.join(OUT, 'render-' + (i + 1) + '.html'), html);
    console.log('wrote test/out/render-' + (i + 1) + '.html (' + lines.length + ' lines)');
  });
})();
