#!/usr/bin/env python3
"""Checks the library site build_site.py made: every link between its pages leads to a file and an anchor that exist,
and the links that leave it are listed, none of them relative.

    python tools/library/check_site.py <site folder> [--list]

Looks at every <a href>, <link href> and <script src> of every .html file. A link to a page or a file is found beside the
page; a '#anchor' is an id of the page it names. A link that starts 'http://' or 'https://' leaves the site, and is only
listed (--list prints them all). Anything else that is not found, or that starts with '/', is a problem. Exits 1 on any.
"""
import os
import sys
from html.parser import HTMLParser
from urllib.parse import unquote, urlsplit


class Page(HTMLParser):
    def __init__(self):
        super().__init__()
        self.ids, self.links = set(), []

    def handle_starttag(self, tag, attrs):
        a = dict(attrs)
        if "id" in a:
            self.ids.add(a["id"])
        if tag == "a" and "href" in a:
            self.links.append(a["href"])
        elif tag == "link" and "href" in a:
            self.links.append(a["href"])
        elif tag == "script" and "src" in a:
            self.links.append(a["src"])


def check(site):
    """(problems, leaving links, number of links checked)."""
    pages, files = {}, set()
    for folder, _dirs, names in os.walk(site):
        for n in names:
            path = os.path.join(folder, n)
            files.add(os.path.normpath(path))
            if n.endswith(".html"):
                p = Page()
                with open(path, encoding="utf-8") as f:
                    p.feed(f.read())
                pages[os.path.normpath(path)] = p
    problems, leaving, count = [], {}, 0
    for path, page in sorted(pages.items()):
        rel = os.path.relpath(path, site).replace(os.sep, "/")
        for link in page.links:
            count += 1
            if link.startswith(("http://", "https://")):
                leaving.setdefault(link, []).append(rel)
                continue
            parts = urlsplit(link)
            if parts.scheme or link.startswith("/") or link.startswith("//"):
                problems.append("%s: %s is not a link within the site or a full address" % (rel, link))
                continue
            target = os.path.normpath(os.path.join(os.path.dirname(path), unquote(parts.path))) if parts.path else path
            if target not in files:
                problems.append("%s: %s leads to no file" % (rel, link))
            elif parts.fragment and (target not in pages or unquote(parts.fragment) not in pages[target].ids):
                problems.append("%s: %s leads to no anchor" % (rel, link))
    return problems, leaving, count


def main(argv):
    site = next((a for a in argv if not a.startswith("--")), None)
    if site is None or not os.path.isdir(site):
        print(__doc__)
        return 2
    problems, leaving, count = check(site)
    for p in problems:
        print(p)
    if "--list" in argv:
        for link in sorted(leaving):
            print("leaves the site: %s (%d page(s))" % (link, len(set(leaving[link]))))
    print("%d links checked, %d lead out of the site (%d distinct), %d problem(s)"
          % (count, sum(len(v) for v in leaving.values()), len(leaving), len(problems)))
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
