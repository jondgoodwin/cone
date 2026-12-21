#!/usr/bin/env python3
"""Render a package's documentation page from `conec --docs` JSON.

    python tools/library/build_docs.py build/doc/fs.json [-o build/doc/fs.html]

The JSON is the contract in compiler/c/doc/phases/docs.md. The page puts the
package guide (the root module's '//!') first, then each public item grouped by
kind: its summary line, its signature, then its whole doc. Doc text is Markdown:
this file renders paragraphs, '#' headings, code fences, inline code, emphasis,
lists and links itself (no Markdown library is installed for the Python the
tools use; nothing here is Python-specific beyond `re` and `html`, so it ports).
Also prints the missing-docs summary: public items with and without a doc, by kind.
"""
import argparse
import html
import json
import re
import sys
from pathlib import Path

# Group order and heading for each kind conec --docs names
KINDS = [("struct", "Structs"), ("enum", "Enums"), ("trait", "Traits"), ("actor", "Actors"),
         ("actor-trait", "Actor traits"), ("mod-trait", "Module traits"), ("alias", "Type aliases"),
         ("fn", "Functions"), ("const", "Constants"), ("global", "Globals"), ("macro", "Macros")]
# Kinds that only ever appear under another item
MEMBER_KINDS = {"field", "variant"}


def inline(text: str) -> str:
    """Inline Markdown: `code`, **strong**, *emphasis*, [text](url); all else is escaped."""
    parts = re.split(r"(`[^`]+`)", text)
    out = []
    for i, part in enumerate(parts):
        if i % 2:
            out.append("<code>" + html.escape(part[1:-1]) + "</code>")
            continue
        part = html.escape(part, quote=False)
        part = re.sub(r"\[([^\]]+)\]\(([^)\s]+)\)", lambda m: '<a href="%s">%s</a>' % (m.group(2), m.group(1)), part)
        part = re.sub(r"\*\*([^*]+)\*\*", r"<strong>\1</strong>", part)
        part = re.sub(r"(?<![\w*])\*([^*\s][^*]*)\*(?![\w*])", r"<em>\1</em>", part)
        out.append(part)
    return "".join(out)


def markdown(text: str) -> str:
    """Block Markdown: paragraphs, headings, fenced code, bullet and numbered lists."""
    lines = text.split("\n")
    out, para, i = [], [], 0

    def flush():
        if para:
            out.append("<p>" + inline(" ".join(s.strip() for s in para)) + "</p>")
            para.clear()

    while i < len(lines):
        line = lines[i]
        if line.strip().startswith("```"):
            flush()
            i += 1
            code = []
            while i < len(lines) and not lines[i].strip().startswith("```"):
                code.append(lines[i])
                i += 1
            out.append("<pre><code>" + html.escape("\n".join(code)) + "</code></pre>")
            i += 1
            continue
        heading = re.match(r"(#{1,6})\s+(.*)", line)
        item = re.match(r"\s*([-*]|\d+\.)\s+(.*)", line)
        if heading:
            flush()
            level = min(len(heading.group(1)) + 2, 6)   # the page's own headings are h1 and h2
            out.append("<h%d>%s</h%d>" % (level, inline(heading.group(2)), level))
        elif item:
            flush()
            tag = "ol" if item.group(1)[0].isdigit() else "ul"
            items = []
            while i < len(lines):
                m = re.match(r"\s*([-*]|\d+\.)\s+(.*)", lines[i])
                if m:
                    items.append(m.group(2))
                elif lines[i].startswith("  ") and lines[i].strip() and items:
                    items[-1] += " " + lines[i].strip()
                else:
                    break
                i += 1
            out.append("<%s>%s</%s>" % (tag, "".join("<li>%s</li>" % inline(t) for t in items), tag))
            continue
        elif not line.strip():
            flush()
        else:
            para.append(line)
        i += 1
    flush()
    return "\n".join(out)


def summary(doc: str) -> str:
    """The first paragraph of a doc, on one line."""
    first = doc.strip().split("\n\n")[0]
    return " ".join(s.strip() for s in first.split("\n"))


def anchor(path: str) -> str:
    return "item-" + re.sub(r"[^A-Za-z0-9_]", "-", path)


def counts(items: list) -> dict:
    """Public items per kind: [with a doc, without]. Fields and variants count too.
    Items the compiler supplies (their file is '<supplied by the compiler>') have
    no source line for a doc, so they are not counted."""
    table: dict = {}
    for it in items:
        if it["visibility"] != "pub" or it["file"].startswith("<"):
            continue
        row = table.setdefault(it["kind"], [0, 0])
        row[0 if it["doc"].strip() else 1] += 1
    return table


def render_item(it: dict, members: list) -> str:
    out = ['<section class="item" id="%s">' % anchor(it["path"]),
           '<h3><code>%s</code></h3>' % html.escape(it["name"]),
           '<pre><code>%s</code></pre>' % html.escape(it["signature"])]
    out.append(markdown(it["doc"]) if it["doc"].strip() else '<p class="undoc"><em>No documentation.</em></p>')
    shown = [m for m in members if m["visibility"] == "pub" or it["kind"] in ("enum", "trait", "actor-trait", "mod-trait")]
    if shown:
        out.append("<dl>")
        for m in shown:
            out.append("<dt><code>%s</code></dt><dd>%s</dd>" % (html.escape(m["signature"]), inline(summary(m["doc"]))))
        out.append("</dl>")
    out.append("</section>")
    return "\n".join(out)


def render(data: dict, css: str = "standard.css") -> str:
    out = ['<!DOCTYPE html>', '<html><head><meta charset="utf-8">',
           '<title>%s</title>' % html.escape(data["package"]),
           '<link rel="stylesheet" href="%s"></head><body>' % css,
           '<h1>%s</h1>' % html.escape(data["package"])]
    out += body_parts(data)
    out.append("</body></html>")
    return "\n".join(out)


def body_parts(data: dict, show_items: bool = True) -> list:
    """What render puts inside <body> after the <h1>: the guide, then the items by kind (none, where
    show_items is false). tools/library/build_site.py puts it in the site's own frame."""
    items = data["items"]
    by_parent: dict = {}
    for it in items:
        parent = it["path"].rsplit(".", 1)[0]
        by_parent.setdefault(parent, []).append(it)
    root = data["modules"][0] if data["modules"] else {"doc": ""}
    out = []
    out.append(markdown(root["doc"]) if root["doc"].strip() else '<p class="undoc"><em>This package has no guide yet.</em></p>')
    for module in data["modules"][1:]:
        if module["doc"].strip():
            out.append('<h2>Module <code>%s</code></h2>' % html.escape(module["path"]))
            out.append(markdown(module["doc"]))
    for kind, heading in KINDS:
        group = [it for it in items if it["kind"] == kind and it["visibility"] == "pub"]
        if not group or not show_items:
            continue
        out.append("<h2>%s</h2>" % heading)
        out.append("<ul>" + "".join(
            '<li><a href="#%s"><code>%s</code></a> %s</li>' % (anchor(it["path"]), html.escape(it["name"]), inline(summary(it["doc"])))
            for it in group) + "</ul>")
        for it in group:
            out.append(render_item(it, [m for m in by_parent.get(it["path"], []) if m["kind"] in MEMBER_KINDS
                                        or m["kind"] == "fn"]))
    return out


def summary_text(data: dict) -> str:
    table = counts(data["items"])
    lines = ["Missing docs, public items of %s (with a doc / without):" % data["package"]]
    total = [0, 0]
    for kind in sorted(table):
        have, miss = table[kind]
        total[0] += have
        total[1] += miss
        lines.append("  %-12s %4d / %4d" % (kind, have, miss))
    lines.append("  %-12s %4d / %4d" % ("all", total[0], total[1]))
    return "\n".join(lines)


def main(argv: list) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("json", type=Path)
    parser.add_argument("-o", "--output", type=Path)
    parser.add_argument("--css", default="standard.css", help="the stylesheet's href in the page")
    args = parser.parse_args(argv)
    data = json.loads(args.json.read_text(encoding="utf-8"))
    out = args.output or args.json.with_suffix(".html")
    out.write_text(render(data, args.css), encoding="utf-8")
    print("Wrote", out)
    print(summary_text(data))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
