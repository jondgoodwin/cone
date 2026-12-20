// Searches the library's real index (search-index.js, from build_site.py): each query must lead to its package
// among the first three results.   node tools/library/test_search.js <site folder>
"use strict";
const fs = require("fs");
const path = require("path");
const vm = require("vm");

const site = process.argv[2];
if (!site) { console.error("usage: node test_search.js <site folder>"); process.exit(2); }
const context = {};
vm.createContext(context);
vm.runInContext(fs.readFileSync(path.join(site, "search-index.js"), "utf8") + "\nthis.INDEX = CONELIB_INDEX;", context);
const { conelibSearch } = require(path.join(site, "search.js"));

const cases = [
  ["zip", "zipfile"], ["compress", "zstd"], ["gzip", "deflate"], ["png", "imagedecode"],
  ["regular expression", "regex"], ["hash map", "collections"], ["sha256", "cryptohash"],
  ["web server", "httpconn"], ["web request", "httpclient"], ["time zone", "tzdata"],
  ["command line", "args"], ["environment variable", "env"], ["mutex", "sync"],
  ["garbage collector", "collector"], ["physics", "rigiddynamics"], ["quaternion", "geomath"],
  ["font", "msdftext"], ["subprocess", "process"], ["big number", "bigint"], ["guid", "uuid"],
  ["spreadsheet", "csv"], ["virtual reality", "openxr"], ["fs", "fs"], ["http", "http"],
  // case and hyphens do not matter; a word that matches nothing leaves nothing
  ["SHA-256", "cryptohash"], ["Web-Server", "httpconn"], ["ZIP", "zipfile"],
];
let bad = 0;
for (const [query, want] of cases) {
  const found = conelibSearch(context.INDEX, query).map(e => e.name);
  const at = found.indexOf(want);
  const ok = at >= 0 && at < 3;
  if (!ok) bad++;
  console.log((ok ? "ok   " : "FAIL ") + JSON.stringify(query) + " -> " + found.slice(0, 4).join(", ") + (ok ? "" : "  (wanted " + want + ", at " + at + ")"));
}
const none = conelibSearch(context.INDEX, "zip qqqqzzzz");
if (none.length !== 0) { bad++; console.log("FAIL a word that matches nothing still gave " + none.length + " results"); }
if (conelibSearch(context.INDEX, "   ").length !== 0) { bad++; console.log("FAIL an empty search gave results"); }
console.log(bad === 0 ? "all searches pass" : bad + " search(es) failed");
process.exit(bad === 0 ? 0 : 1);
