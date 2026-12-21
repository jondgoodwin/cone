#!/usr/bin/env python3
"""Makes the library's part of the Cone website (https://cone.jondgoodwin.com/conelib/) from this repository.

    python tools/library/build_site.py --out <folder> [--previous <folder>] [--conec <conec>] [--jobs N]

It writes, into <folder> (which becomes the whole of /conelib/):
  index.html and one page for each group of the catalogue (the pages of doc/library, with each package linked to its
  own page); packages/<name>.html for every package (where it stands, its purpose, its source on GitHub, then the guide
  and the items as build_docs.py renders them); a-to-z.html; standard.css; search.js and search-index.js, the search
  box every page shows when JavaScript runs.
Beside the folder, <folder>.result.json says which pages were written, which packages failed and why, and the public
items with no documentation, by package.

Each package's documentation is read fresh each time with `conec --docs` on its root file, which only parses, and the
same input makes the same bytes: no date, hash or absolute path is in a page. A package that fails gets the page it had
in --previous if there is one, else its link goes to GitHub; the run carries on, and fails only when no usable site came
out. The pages are not committed: doc/library and build_catalogue.py stand as they are. The catalogue (names, groups,
purposes, SUBJECTS) is tools/library/catalogue_data.py. The search itself is tools/library/search.js, and the look is
doc/library/standard.css with tools/library/site.css added.
"""
import argparse
import concurrent.futures
import html
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
import build_docs
from catalogue_data import DOMAINS, SUBJECTS, systems_text

BASE = "https://github.com/jondgoodwin/cone"
HOME = "https://cone.jondgoodwin.com/"
PACKAGES = os.path.join(ROOT, "packages")
TIMEOUT = 120


def root_file(name):
    """The package's root source file, or None."""
    for path in (os.path.join(PACKAGES, name, "src", name + ".cone"), os.path.join(PACKAGES, name, name + ".cone")):
        if os.path.isfile(path):
            return path
    return None


def github_link(name):
    """Where the package's source is on GitHub: its README if it has one, else its folder."""
    if os.path.exists(os.path.join(PACKAGES, name, "README.md")):
        return f"{BASE}/blob/master/packages/{name}/README.md"
    return f"{BASE}/tree/master/packages/{name}"


def read_docs(conec, name):
    """conec --docs on the package's root file: (the JSON as a dict, None), or (None, why it failed)."""
    src = root_file(name)
    if src is None:
        return None, "no root file (src/%s.cone)" % name
    with tempfile.TemporaryDirectory() as scratch:
        try:
            run = subprocess.run([conec, "--docs", "-o", scratch, src], capture_output=True, timeout=TIMEOUT)
        except subprocess.TimeoutExpired:
            return None, "conec --docs took more than %d s" % TIMEOUT
    try:
        data = json.loads(run.stdout.decode("utf-8"))
    except ValueError:
        text = (run.stderr + run.stdout).decode("utf-8", "replace").strip().splitlines()
        return None, "conec --docs gave no JSON: " + (text[0][:200] if text else "exit %d" % run.returncode)
    if run.returncode != 0 or "items" not in data:
        return None, "conec --docs exited %d" % run.returncode
    return data, None


# ---- the pages ----

def page(title, up, body):
    """A page of the site. 'up' is the prefix that reaches the site's top folder from the page ('' or '../')."""
    return f"""<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>{html.escape(title)}</title>
<link rel="stylesheet" type="text/css" href="{up}standard.css">
</head>
<body>
<div id="header">
<a href="{HOME}"><div id="title">Cone</div></a>
<div id="sub">The Cone library</div>
</div>
<div class="text">
<p class="nav"><a href="{up}index.html">Library</a> <a href="{up}a-to-z.html">A to Z</a></p>
<div id="search" data-up="{up}"></div>
{body}
</div>
<script src="{up}search-index.js"></script>
<script src="{up}search.js"></script>
</body>
</html>
"""


def fix_links(body, names):
    """Links in a doc that name an item of the package go to its anchor; a link to nothing the site has is shown as
    written, since prose with code in it ('Ok[T](x)') reads as a link to the Markdown renderer."""
    def one(m):
        url, text = m.group(1), m.group(2)
        if url.startswith(("http://", "https://", "#")):
            return m.group(0)
        if url in names:
            return '<a href="#%s">%s</a>' % (build_docs.anchor(names[url]), text)
        return "[%s](%s)" % (text, url)
    return re.sub(r'<a href="([^"]*)">(.*?)</a>', one, body, flags=re.S)


def package_page(name, where, purpose, data):
    group_id, group_title, subgroup = where
    names = {}
    for it in data["items"]:
        if it["visibility"] == "pub" and it["kind"] not in build_docs.MEMBER_KINDS:
            names.setdefault(it["name"], it["path"])
    parts = build_docs.body_parts(data, show_items=name != "conestd")
    out = ['<p class="crumbs"><a href="../index.html">Library</a> &gt; <a href="../%s.html">%s</a> &gt; %s</p>'
           % (group_id, html.escape(group_title), html.escape(subgroup)),
           "<h1>%s</h1>" % html.escape(name),
           '<p class="purpose">%s <span class="os">[%s]</span></p>' % (html.escape(purpose), systems_text(ROOT, name)),
           '<p><a href="%s">Source on GitHub</a></p>' % github_link(name),
           fix_links("\n".join(parts), names)]
    return page("%s - the Cone library" % name, "../", "\n".join(out))


def package_href(name, failed_to_github):
    return github_link(name) if name in failed_to_github else "packages/%s.html" % name


def group_pages(failed):
    """index.html and the eight group pages: {file name: text}."""
    pages = {}
    index = ["<h1>The library</h1>",
             "<p>Every package of the Cone repository, grouped by the domain it serves. Each package has a page that says what it "
             "does and how to use it. Look through a group, go through all of them <a href=\"a-to-z.html\">from A to Z</a>, "
             "or type what you want in the search box: a name, a word from what it does, or the thing you would call it "
             "(&#8220;zip&#8221;, &#8220;web server&#8221;).</p>", "<ul>"]
    for pid, title, scope, subs in DOMAINS:
        n = sum(len(p) for _, p in subs)
        index.append('<li><b><a href="%s.html">%s</a></b> (%d packages): %s</li>' % (pid, html.escape(title), n, html.escape(scope)))
        body = ["<p class=\"crumbs\"><a href=\"index.html\">Library</a> &gt; %s</p>" % html.escape(title),
                "<h1>%s</h1>" % html.escape(title), "<p>%s</p>" % html.escape(scope)]
        for stitle, pkgs in subs:
            body.append("<h2>%s</h2>" % html.escape(stitle))
            body.append("<ul>")
            for name, purpose in pkgs:
                body.append('<li><a href="%s"><code>%s</code></a> <span class="os">[%s]</span>: %s</li>'
                            % (package_href(name, failed), name, systems_text(ROOT, name), html.escape(purpose)))
            body.append("</ul>")
        pages[pid + ".html"] = page("%s - the Cone library" % title, "", "\n".join(body))
    index.append("</ul>")
    pages["index.html"] = page("The library - Cone", "", "\n".join(index))
    return pages


def a_to_z(entries, failed):
    body = ["<p class=\"crumbs\"><a href=\"index.html\">Library</a> &gt; A to Z</p>", "<h1>A to Z</h1>"]
    letters = sorted({e["name"][0].upper() for e in entries})
    body.append('<p class="letters">%s</p>' % " ".join('<a href="#letter-%s">%s</a>' % (c, c) for c in letters))
    last = None
    for e in sorted(entries, key=lambda e: e["name"]):
        letter = e["name"][0].upper()
        if letter != last:
            if last:
                body.append("</ul>")
            body.append('<h2 id="letter-%s">%s</h2>\n<ul>' % (letter, letter))
            last = letter
        body.append('<li><a href="%s"><code>%s</code></a>: %s <span class="os">(<a href="%s.html">%s</a>)</span></li>'
                    % (package_href(e["name"], failed), e["name"], html.escape(e["purpose"]), e["group_id"], html.escape(e["group"])))
    body.append("</ul>")
    return page("A to Z - the Cone library", "", "\n".join(body))


def search_index(entries, failed):
    """search-index.js: what search.js looks in, one object for each package in the catalogue's order."""
    rows = [{"name": e["name"], "purpose": e["purpose"], "group": e["group"], "subgroup": e["subgroup"],
             "subjects": SUBJECTS.get(e["name"], ""), "url": package_href(e["name"], failed)} for e in entries]
    return "var CONELIB_INDEX = " + json.dumps(rows, indent=0, ensure_ascii=True) + ";\n"


# ---- the run ----

def undocumented(data):
    """The public items with no doc, by path (the rule of build_docs.counts)."""
    return [it["path"] for it in data["items"]
            if it["visibility"] == "pub" and not it["file"].startswith("<") and not it["doc"].strip()]


def catalogue_entries():
    out = []
    for pid, title, _scope, subs in DOMAINS:
        for stitle, pkgs in subs:
            for name, purpose in pkgs:
                out.append({"name": name, "purpose": purpose, "group_id": pid, "group": title, "subgroup": stitle})
    return out


def find_conec(given):
    for c in (given, os.environ.get("CONEC"),
              os.path.join(ROOT, "build", "x64-release", "conec.exe"), os.path.join(ROOT, "build", "x64-release", "conec")):
        if c and os.path.isfile(c):
            return os.path.abspath(c)
    sys.exit("build_site.py: no conec found: build it, or give --conec <path>")


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--out", required=True, help="the folder to make: all of /conelib/")
    ap.add_argument("--previous", help="the last good site's folder: a package that fails gets its page from there")
    ap.add_argument("--conec", help="the compiler (default: $CONEC, else build/x64-release/conec)")
    ap.add_argument("--jobs", type=int, default=int(os.environ.get("PYTHON_CPU_COUNT") or 3))
    args = ap.parse_args(argv)
    conec = find_conec(args.conec)
    out = os.path.abspath(args.out)
    entries = catalogue_entries()

    with concurrent.futures.ThreadPoolExecutor(max(1, args.jobs)) as pool:
        results = list(pool.map(lambda e: read_docs(conec, e["name"]), entries))

    pages, failed, missing = {}, [], {}
    reuse = {}     # name -> the text of the page it had in --previous
    for e, (data, why) in zip(entries, results):
        name = e["name"]
        if data is not None:
            pages["packages/%s.html" % name] = package_page(
                name, (e["group_id"], e["group"], e["subgroup"]), e["purpose"], data)
            gaps = undocumented(data)
            if gaps:
                missing[name] = gaps
            continue
        old = os.path.join(args.previous, "packages", name + ".html") if args.previous else None
        if old and os.path.isfile(old):
            with open(old, encoding="utf-8", newline="") as f:
                reuse[name] = f.read()
            failed.append({"package": name, "why": why, "page": "from --previous"})
        else:
            failed.append({"package": name, "why": why, "page": "GitHub link"})
    for name, text in reuse.items():
        pages["packages/%s.html" % name] = text
    github = {f["package"] for f in failed if f["page"] == "GitHub link"}

    if len(pages) == 0:
        print("build_site.py: no package page came out", file=sys.stderr)
        for f in failed[:5]:
            print("  %(package)s: %(why)s" % f, file=sys.stderr)
        return 1
    pages.update(group_pages(github))
    pages["a-to-z.html"] = a_to_z(entries, github)
    pages["search-index.js"] = search_index(entries, github)
    with open(os.path.join(HERE, "search.js"), encoding="utf-8", newline="") as f:
        pages["search.js"] = f.read().replace("\r\n", "\n")
    with open(os.path.join(ROOT, "doc", "library", "standard.css"), encoding="utf-8", newline="") as f:
        css = f.read().replace("\r\n", "\n")
    with open(os.path.join(HERE, "site.css"), encoding="utf-8", newline="") as f:
        pages["standard.css"] = css + "\n" + f.read().replace("\r\n", "\n")

    if os.path.isdir(out):
        shutil.rmtree(out)
    for rel in sorted(pages):
        write(os.path.join(out, rel), pages[rel])
    result = {"pages": sorted(pages), "failed": failed, "undocumented": missing}
    write(out + ".result.json", json.dumps(result, indent=1, sort_keys=True) + "\n")
    print("build_site.py: %d files in %s, %d package(s) failed, %d with undocumented public items"
          % (len(pages), out, len(failed), len(missing)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
