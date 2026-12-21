// Reads the keyword table of the lexer (the keyAdd("...", ...) lines of keywordInit) and writes test/keywords.cone,
// one word per line. Exports the words, for tokenize.js.
const fs = require('fs');
const path = require('path');

const LEXER = path.join(__dirname, '..', '..', '..', 'compiler', 'c', 'parser', 'lexer.c');

function words() {
  const src = fs.readFileSync(LEXER, 'utf8').split('\n');
  const start = src.findIndex(l => /void\s+keywordInit\s*\(/.test(l));
  if (start < 0) throw new Error('keywordInit not found in lexer.c');
  const out = [];
  for (let i = start; i < src.length; i++) {
    const m = /keyAdd\("([^"]+)"/.exec(src[i]);
    if (m) out.push(m[1]);
    if (i > start && /^}/.test(src[i])) break;
  }
  return out;
}

module.exports = { words };
if (require.main === module) {
  const w = words();
  fs.writeFileSync(path.join(__dirname, 'keywords.cone'), w.join('\n') + '\n');
  console.log(w.length + ' words written to test/keywords.cone');
}
