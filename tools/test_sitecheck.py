#!/usr/bin/env python3
"""Tests for tools/sitecheck.py: the extractor and the classifier on two tiny HTML fixtures, and the compiler's verdict
on each. Run: python tools/test_sitecheck.py   (needs conec for the verdict part; set CONEC or build it)."""
import os, sys, unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import sitecheck

GOOD = '''<html><body>
<p>A program.</p>
<pre>import stdio use *;

fn main() {
	let a = 1;
	if a &lt; 2 &amp;&amp; <b>a</b> &gt; 0 { print &lt;- "ok\\n"; }
}
</pre>
<pre class="cmd">congo build</pre>
</body></html>'''

BAD = '''<html><body>
<pre>import stdio use *;

fn main() {
	let x = 1 + ;
}
</pre>
</body></html>'''


class Extract(unittest.TestCase):
    def test_good(self):
        bl = sitecheck.extract(GOOD)
        self.assertEqual(len(bl), 2)
        line, attr, code = bl[0]
        self.assertEqual(line, 3)
        self.assertIn('if a < 2 && a > 0', code)   # unescaped, tags stripped
        self.assertNotIn('&lt;', code)
        self.assertEqual(sitecheck.classify(attr, code), 'program')
        self.assertEqual(sitecheck.classify(bl[1][1], bl[1][2]), 'not-code')

    def test_fragment(self):
        self.assertEqual(sitecheck.classify('', 'let a = 1;\nlet b = a + 2;'), 'fragment')
        self.assertEqual(sitecheck.classify('', 'timer 2 is done\ntimer 1 is done'), 'not-code')


class Verdict(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        try:
            cls.conec = sitecheck.find_conec(None)
        except SystemExit:
            raise unittest.SkipTest('no conec')
        cls.env = dict(os.environ, CONE_PACKAGES=os.path.join(sitecheck.ROOT, 'packages'))

    def judge(self, text):
        line, attr, code = sitecheck.extract(text)[0]
        return sitecheck.judge(self.conec, attr, code, text, self.env)

    def test_good_compiles(self):   # fails when the unescape is broken: `a &lt; 2` is no Cone
        self.assertEqual(self.judge(GOOD)[0], 'compiles')

    def test_bad_fails(self):
        r = self.judge(BAD)
        self.assertEqual(r[0], 'fails')
        self.assertIn('Error', r[1])


if __name__ == '__main__':
    unittest.main()
