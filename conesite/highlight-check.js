// Checks the playground's Ace mode against the lexer: every keyAdd(...) word in
// compiler/c/parser/lexer.c must be matched, whole, by a keyword or constant rule
// of public/play/mode-cone.js. Run: node conesite/highlight-check.js
// Ace is not loaded: the mode's define() is run with stub modules, and the
// rules are read from the rules object it builds.
const fs = require("fs");
const path = require("path");

const lexer = fs.readFileSync(path.join(__dirname, "..", "compiler", "c", "parser", "lexer.c"), "utf8");
const words = [...lexer.matchAll(/keyAdd\("([^"]+)"/g)].map(m => m[1]);

const defs = {};
global.define = (name, deps, fn) => { defs[name] = fn; };
require(path.join(__dirname, "public", "play", "mode-cone.js"));
function TextRules() {}
TextRules.prototype.normalizeRules = function () {};
const mods = {
    "../lib/oop": { inherits(c, p) { Object.setPrototypeOf(c.prototype, p.prototype); } },
    "./text_highlight_rules": { TextHighlightRules: TextRules },
};
const exp = {};
defs["ace/mode/cone_highlight_rules"]((n) => mods[n], exp, {});
const rules = new exp.ConeHighlightRules().$rules;

// The rules a bare word is looked up in, in the mode's own order
const order = ["#keywords", "#constants"];
let bad = 0;
for (const w of words) {
    let hit = null;
    for (const group of order) {
        for (const r of rules[group]) {
            if (typeof r.token !== "string") continue;
            const m = new RegExp(r.regex.source).exec(w);
            if (m && m.index === 0 && m[0] === w) { hit = r; break; }
        }
        if (hit) break;
    }
    if (!hit || !/^(keyword|constant|entity\.permission)/.test(hit.token)) {
        console.log("FAIL: lexer keyword '" + w + "' has no keyword rule in mode-cone.js");
        bad++;
    }
}
// Words the lexer no longer has must not be highlighted as keywords
for (const w of ["elif", "do", "isnt", "not", "and", "or", "xor"]) {
    if (words.includes(w)) continue;
    for (const r of rules["#keywords"]) {
        if (typeof r.token === "string" && new RegExp(r.regex.source).exec(w)?.[0] === w) {
            console.log("FAIL: '" + w + "' is not a lexer keyword but the mode highlights it");
            bad++;
        }
    }
}
console.log(words.length + " lexer keywords checked, " + bad + " failures");
process.exit(bad ? 1 : 0);
