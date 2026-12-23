#!/usr/bin/env python3

"""Doxygen input filter: wraps every Mim, EBNF, LLVM, and assembly listing in a `<lang>-code` div.

Doxygen discards the language of a fenced code block, so the lexers of `docs/code.js` need the wrapper to tell such a listing from any other verbatim block.
"""

import re
import sys

WRAP = re.compile(r'^([ \t]*)(?:```(mim|ebnf|llvm|asm)\n.*?^[ \t]*```|\\include "[^"]*\.(mim|s)")$', re.M | re.S)
LANG = {'s': 'asm'}


def wrap(match):
    indent, lang = match.group(1), match.group(2) or LANG.get(match.group(3), match.group(3))
    return f'{indent}<div class="{lang}-code">\n\n{match.group(0)}\n\n{indent}</div>'


def main():
    with open(sys.argv[1], encoding='utf-8') as file:
        sys.stdout.write(WRAP.sub(wrap, file.read()))


if __name__ == '__main__':
    main()
