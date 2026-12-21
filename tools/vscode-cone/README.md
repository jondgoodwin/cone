# Cone for VS Code

Syntax highlighting for Cone (`.cone`): one TextMate grammar, `syntaxes/cone.tmLanguage.json`. No language server yet.

## Try it
- From this folder in VS Code, press F5 and choose "Run Extension" (an Extension Development Host opens), or
- `npx @vscode/vsce package`, then `code --install-extension vscode-cone-0.1.0.vsix`.

## Tests
`npm install`, then `node test/tokenize.js`. It checks the grammar against
- every word of the lexer's keyword table (`compiler/c/parser/lexer.c`, read by `test/keywords.js`),
- every Cone code block of the manual (`test/extract.py`, which uses `tools/sitecheck.py`), and
- a table of one token per category, `test/categories.json`.

`node test/render.js` writes two pages coloured by the grammar's scopes, and with headless Edge or Chrome the pictures
`test/render-1.png` and `test/render-2.png`. The grammar is the authority of the lexer where the manual is vague.
