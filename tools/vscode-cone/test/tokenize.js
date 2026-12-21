// node test/tokenize.js: the grammar against the lexer's keyword table, the manual's Cone blocks, and categories.json.
// Needs test/out/blocks (python test/extract.py), which this runs when it is missing.
const fs = require('fs');
const path = require('path');
const { spawnSync } = require('child_process');
const { loadGrammar, tokenize } = require('./load');
const { words } = require('./keywords');

const DEFAULT = 'source.cone';
let failed = 0;
const fail = msg => { failed++; console.log('FAIL ' + msg); };
const last = scopes => scopes[scopes.length - 1];

(async () => {
  const grammar = await loadGrammar();
  const table = words();
  fs.writeFileSync(path.join(__dirname, 'keywords.cone'), table.join('\n') + '\n');

  // 1. every word of the lexer's table, alone on a line, has a keyword.* scope
  console.log('== keyword table: ' + table.length + ' words of lexer.c, each on a line of keywords.cone');
  const lines = fs.readFileSync(path.join(__dirname, 'keywords.cone'), 'utf8').split('\n').filter(l => l);
  for (const w of table) if (!lines.includes(w)) fail('word missing from keywords.cone: ' + w);
  for (const w of lines) {
    const toks = tokenize(grammar, w);
    const bad = toks.filter(t => !t.scopes.some(s => s.startsWith('keyword.')));
    const sc = toks.map(t => t.scopes.filter(s => s !== DEFAULT).join(' ')).join(' | ');
    console.log('  ' + w.padEnd(12) + sc);
    if (bad.length) fail('no keyword.* scope: ' + w);
  }

  // 2. the manual's blocks: no word of the table has only the default scope
  const blocksDir = path.join(__dirname, 'out', 'blocks');
  if (!fs.existsSync(path.join(blocksDir, 'index.json'))) {
    const r = spawnSync('python', [path.join(__dirname, 'extract.py')], { stdio: 'inherit' });
    if (r.status !== 0) throw new Error('extract.py failed');
  }
  const index = JSON.parse(fs.readFileSync(path.join(blocksDir, 'index.json'), 'utf8'));
  const set = new Set(table);
  let nTokens = 0, checked = 0, missing = 0;
  const wordRe = /[@#]?[\p{L}_][\w$]*/gu;
  for (const { file } of index.files) {
    const text = fs.readFileSync(path.join(blocksDir, file), 'utf8');
    for (const t of tokenize(grammar, text)) {
      nTokens++;
      const isDefault = t.scopes.length === 1;
      let m;
      wordRe.lastIndex = 0;
      if (!isDefault) {
        // inside a comment or a string, nothing is checked; a token with its own scope is a word that was scoped
        if (set.has(t.text) && !t.scopes.some(s => /^(comment|string)\./.test(s))) checked++;
        continue;
      }
      while ((m = wordRe.exec(t.text))) {
        if (set.has(m[0]) && !/[\w$@#]/.test(t.text[m.index - 1] || ' ')) {
          checked++; missing++;
          if (missing <= 20) console.log('  default scope: ' + m[0] + '  ' + file + ':' + t.line);
        }
      }
    }
  }
  // a word occurrence in a default token is counted above as failing; count the scoped ones too (words in
  // tokens of their own scope): checked is the sum.
  const cc = index.counts;
  console.log('== manual: ' + index.pages + ' pages, ' + index.files.length + ' Cone blocks (' + JSON.stringify(cc) + '), ' +
    nTokens + ' tokens');
  console.log('   words of the lexer table outside comments and strings checked (scoped + default): ' + checked +
    ', with only the default scope: ' + missing);
  if (index.files.length !== 785) console.log('   (the brief expected 785 blocks: 127 programs, 483 fragments, 175 frag; 266 not-code)');
  if (missing) fail(missing + ' table words with only the default scope in the manual');

  // 3. categories.json
  const catText = fs.readFileSync(path.join(__dirname, 'categories.cone'), 'utf8');
  const catToks = tokenize(grammar, catText);
  const catLines = catText.split('\n');
  const cats = JSON.parse(fs.readFileSync(path.join(__dirname, 'categories.json'), 'utf8'));
  console.log('== categories.json: ' + cats.length + ' entries');
  for (const c of cats) {
    const col = (catLines[c.line - 1] || '').indexOf(c.text);
    if (col < 0) { fail('categories: text not on line ' + c.line + ': ' + c.text); continue; }
    const tok = catToks.find(t => t.line === c.line && t.start <= col && col < t.start + t.text.length);
    const got = tok ? last(tok.scopes) : '(none)';
    console.log('  ' + (got === c.scope ? 'ok  ' : 'FAIL') + ' line ' + String(c.line).padEnd(3) + JSON.stringify(c.text).padEnd(22) +
      'got ' + got + (got === c.scope ? '' : '  should be ' + c.scope));
    if (got !== c.scope) failed++;
  }

  console.log(failed ? '\n' + failed + ' failure(s)' : '\nall checks pass');
  process.exit(failed ? 1 : 0);
})().catch(e => { console.error(e); process.exit(2); });
