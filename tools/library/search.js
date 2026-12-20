// The library's search box (tools/library/build_site.py copies this beside the pages).
// It looks in CONELIB_INDEX (search-index.js), one object for each package in the catalogue's order, and needs
// nothing else: no server, nothing fetched. conelibSearch is also what the Node test runs.
//
// Ranking: every word typed has to match something. A word scores by the best place it matches: the package's exact
// name (100), the start of its name (80), inside its name (60), a subject word (40), the purpose (20), its group (10).
// A package's score is the sum. A subject phrase written with a hyphen ("web-server") that matches the whole search
// counts 100 more, as high as an exact name. On a tie the catalogue's order decides. Case and hyphens don't matter.
(function () {
  "use strict";

  // lower case; a hyphen joins what it joins ("SHA-256" is "sha256"); anything else that is not a letter or digit divides
  function words(text) {
    var joined = text.toLowerCase().replace(/([a-z0-9])-(?=[a-z0-9])/g, "$1");
    return joined.split(/[^a-z0-9]+/).filter(Boolean);
  }

  // the words of a text, and the parts of each word a hyphen joined ("web-server": webserver, web, server)
  function wordsAndParts(text) {
    var out = words(text);
    text.toLowerCase().split(/[^a-z0-9-]+/).forEach(function (w) {
      if (w.indexOf("-") > 0) w.split("-").filter(Boolean).forEach(function (p) { out.push(p); });
    });
    return out;
  }

  function startsWithAny(list, w) {
    for (var i = 0; i < list.length; i++) if (list[i].indexOf(w) === 0) return true;
    return false;
  }

  function prepare(entry) {
    if (entry._p) return entry._p;
    var phrases = [];
    entry.subjects.toLowerCase().split(/\s+/).forEach(function (s) {
      if (s.indexOf("-") > 0) phrases.push(s.split("-").filter(Boolean).join(" "));
    });
    entry._p = {
      name: words(entry.name).join(""),
      subjects: wordsAndParts(entry.subjects),
      purpose: wordsAndParts(entry.purpose),
      group: words(entry.group + " " + entry.subgroup),
      phrases: phrases
    };
    return entry._p;
  }

  function wordScore(p, w) {
    if (p.name === w) return 100;
    if (p.name.indexOf(w) === 0) return 80;
    if (p.name.indexOf(w) > 0) return 60;
    if (startsWithAny(p.subjects, w)) return 40;
    if (startsWithAny(p.purpose, w)) return 20;
    if (startsWithAny(p.group, w)) return 10;
    return 0;
  }

  // the entries that match the query, best first
  function conelibSearch(index, query) {
    var typed = words(query);
    if (typed.length === 0) return [];
    var whole = query.toLowerCase().split(/[^a-z0-9-]+/).filter(Boolean).map(function (w) {
      return w.split("-").filter(Boolean).join(" ");
    }).join(" ");
    var scored = [];
    index.forEach(function (entry, position) {
      var p = prepare(entry), total = 0, ok = true;
      for (var i = 0; i < typed.length && ok; i++) {
        var s = wordScore(p, typed[i]);
        if (s === 0) ok = false; else total += s;
      }
      if (!ok) return;
      if (p.phrases.indexOf(whole) >= 0) total += 100;
      scored.push({ entry: entry, score: total, position: position });
    });
    scored.sort(function (a, b) { return b.score - a.score || a.position - b.position; });
    return scored.map(function (s) { return s.entry; });
  }

  if (typeof module !== "undefined" && module.exports) module.exports = { conelibSearch: conelibSearch };
  if (typeof document === "undefined" || typeof CONELIB_INDEX === "undefined") return;

  // the box: made here, so a browser without JavaScript shows none
  var holder = document.getElementById("search");
  if (!holder) return;
  var up = holder.getAttribute("data-up") || "";
  var input = document.createElement("input");
  input.type = "search";
  input.placeholder = "Search the library: a name, or what you want to do";
  input.setAttribute("aria-label", "Search the library");
  input.autocomplete = "off";
  var list = document.createElement("ul");
  list.className = "results";
  holder.appendChild(input);
  holder.appendChild(list);
  var shown = [];

  function href(entry) {
    return /^https?:/.test(entry.url) ? entry.url : up + entry.url;
  }

  function show() {
    var query = input.value;
    shown = conelibSearch(CONELIB_INDEX, query);
    while (list.firstChild) list.removeChild(list.firstChild);
    if (query.trim() === "") return;
    if (shown.length === 0) {
      var none = document.createElement("li");
      none.textContent = "Nothing matches.";
      list.appendChild(none);
    }
    shown.slice(0, 20).forEach(function (entry) {
      var li = document.createElement("li");
      var a = document.createElement("a");
      a.href = href(entry);
      a.textContent = entry.name;
      li.appendChild(a);
      li.appendChild(document.createTextNode(": " + entry.purpose));
      list.appendChild(li);
    });
    try {
      history.replaceState(null, "", location.pathname + "?q=" + encodeURIComponent(query));
    } catch (e) { /* a page opened from a folder may refuse; the search still works */ }
  }

  input.addEventListener("input", show);
  input.addEventListener("keydown", function (event) {
    if (event.key === "Enter" && shown.length > 0) {
      event.preventDefault();
      location.href = href(shown[0]);
    }
  });
  var m = /[?&]q=([^&]*)/.exec(location.search);
  if (m) {
    try { input.value = decodeURIComponent(m[1].replace(/\+/g, " ")); } catch (e) { input.value = ""; }
    show();
  }
})();
