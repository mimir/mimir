#!/usr/bin/env python3
"""Write the plugin overview page: one table per group, each plugin summarized by the first line of prose of its `.mim` docs.

Usage: plugin_overview.py OUT GROUP=TITLE... -- PLUGIN:GROUP:BOOTSTRAP:MIM...
"""

import sys


def brief(mim):
    seen_title = False
    with open(mim, encoding='utf-8') as f:
        for line in f:
            if not line.startswith('///'):
                if seen_title:
                    break
                continue
            text = line[3:].strip()
            if text.startswith('# '):
                seen_title = True
                continue
            if not seen_title or not text or text.startswith(('@', '[TOC]', '<!--')):
                continue
            if text.startswith('#'):
                break
            return text.replace('|', '\\|')
    sys.exit(f'error: {mim} has no line of prose between its title and its first section')


def main():
    out, *args = sys.argv[1:]
    sep = args.index('--')
    titles = dict(arg.split('=', 1) for arg in args[:sep])
    plugins = [arg.split(':', 3) for arg in args[sep + 1:]]

    lines = [
        '# Plugin Overview {#plugin_overview}',
        '',
        'Every plugin pairs a `.mim` file of annexes with a C++ library; see [Writing Plugins](@ref plugins).',
        'Plugins marked 🔨 are build-only: the build loads them, but they are not installed.',
    ]
    for group, title in titles.items():
        members = [p for p in plugins if p[1] == group]
        if not members:
            continue
        lines += ['', f'## {title}', '', '| Plugin | Summary |', '| ------ | ------- |']
        for name, _, bootstrap, mim in members:
            mark = ' 🔨' if bootstrap == '1' else ''
            lines.append(f'| [{name}](@ref {name}){mark} | {brief(mim)} |')

    with open(out, 'w', encoding='utf-8') as f:
        f.write('\n'.join(lines) + '\n')


if __name__ == '__main__':
    main()
