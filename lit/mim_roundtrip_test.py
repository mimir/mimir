import difflib
import itertools
import os
import re
import shlex

import lit.formats
import lit.Test
import lit.TestRunner
import lit.util


# Names - a dotted annex name as one token -, whitespace, and single characters.
_TOKEN = re.compile(r"[A-Za-z_][A-Za-z0-9_]*(?:\.[A-Za-z_][A-Za-z0-9_]*)*|\s+|.", re.S)


def _is_plain_name(tok):
    return (tok[0].isalpha() or tok[0] == "_") and "." not in tok


def same_up_to_renaming(t1, t2):
    """Do t1 and t2 differ only by a consistent renaming of plain (undotted) names?"""
    toks1, toks2 = _TOKEN.findall(t1), _TOKEN.findall(t2)
    if len(toks1) != len(toks2):
        return False
    fwd, bwd = {}, {}
    for a, b in zip(toks1, toks2):
        if not (_is_plain_name(a) and _is_plain_name(b)):
            if a != b:
                return False
        elif fwd.setdefault(a, b) != b or bwd.setdefault(b, a) != a:
            return False
    return True


class MimRoundTripTest(lit.formats.FileBasedTest):
    """Checks that re-emitting an input's `mim <flags>` output reproduces it byte for byte or, with @p rename, up to a consistent renaming."""

    def __init__(self, *flags, rename=False):
        self.flags = list(flags)
        self.rename = rename

    def run(self, cmd, cwd, timeout):
        try:
            return lit.util.executeCommand(cmd, cwd=cwd, timeout=timeout)
        except lit.util.ExecuteCommandTimeoutException as e:
            return e.out, e.err + "\nreached timeout", -1

    def execute(self, test, litConfig):
        if test.config.unsupported:
            return lit.Test.Result(lit.Test.UNSUPPORTED, "test is unsupported")
        script = lit.TestRunner.parseIntegratedTestScript(test, require_script=False)
        if isinstance(script, lit.Test.Result):
            return script

        # lit 23 moved the per-test timeout to the suite config; see lit.site.cfg.py.in.
        timeout = getattr(test.config, "maxIndividualTestTime", None) or litConfig.maxIndividualTestTime or 0
        mim = shlex.split(test.config.mim)
        src = test.getSourcePath()
        name = os.path.basename(src)
        # The file stem is the module name, so each emitted file keeps the input's basename.
        base = lit.TestRunner.getTempPaths(test)[1] + ".rt"
        outs = [os.path.join(base, str(i), name) for i in (1, 2)]
        for out in outs:
            os.makedirs(os.path.dirname(out), exist_ok=True)

        _, err, code = self.run(mim + [src] + self.flags + [outs[0]], os.path.dirname(src), timeout)
        if code != 0:
            # Only a diagnostic (exit code 1) of an expected-error test may stop here; anything else is a crash.
            commands = [getattr(line, "command", line) for line in script]
            if code == 1 and any(re.search(r"(?<![\w%])(!|not)\s+%mim\b", c) for c in commands):
                return lit.Test.Result(lit.Test.UNSUPPORTED, "input is an expected-error test")
            return lit.Test.Result(lit.Test.FAIL, f"emitting {name} failed with exit code {code}:\n{err}")

        # The copy lives elsewhere, so relative imports must still resolve against the input's directory.
        _, err, code = self.run(mim + ["-I", os.path.dirname(src), outs[0]] + self.flags + [outs[1]], base, timeout)
        if code != 0:
            return lit.Test.Result(lit.Test.FAIL, f"re-reading {outs[0]} failed:\n{err}")

        with open(outs[0], "rb") as f1, open(outs[1], "rb") as f2:
            b1, b2 = f1.read(), f2.read()
        if b1 == b2:
            return lit.Test.Result(lit.Test.PASS)

        t1, t2 = b1.decode("utf-8", "replace"), b2.decode("utf-8", "replace")
        if self.rename and same_up_to_renaming(t1, t2):
            return lit.Test.Result(lit.Test.PASS)

        l1 = t1.splitlines(keepends=True)
        l2 = t2.splitlines(keepends=True)
        limit = 100
        diff = list(itertools.islice(difflib.unified_diff(l1, l2, outs[0], outs[1]), limit + 1))
        if len(diff) > limit:
            diff[limit:] = ["... more diff lines\n"]
        return lit.Test.Result(lit.Test.FAIL, "".join(diff))
