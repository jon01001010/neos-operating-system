#!/usr/bin/env python3
"""The agent's notes: tools/agent_brief.txt, copied into agentinfo.nb's
data block notes1 (more blocks, notes2 ..., only if it ever passes 30 KB;
a block holds at most 32 KB). The Claude agent (claudeapi.nb) sends it
after its own block `system`, as one cached system block.

The brief is short on purpose (the person, 2026-12-03: "something
shorter like json but without all the indentation and numbered"): at
most 20 KB, one fact a line, `N key: value`, the keys grouped by prefix
(rule., arch., module., universal., agent., pi., watch., ...), N from 1
in order. CLAUDE.md stays the developers' notes; when a rule, decision
or state the device agent should know changes there, the brief is
changed by hand too.

    python3 tools/agent_notes.py           write it into agentinfo.nb
    python3 tools/agent_notes.py --check   fail if it is out of date,
                                           too long or malformed
"""
import os, re, sys

SRC = "tools/agent_brief.txt"
MOD = "modules/shell/agentinfo.nb"
MAX = 20480
PART = 30000
ENTRY = re.compile(r"^([1-9][0-9]*) ([a-z][a-z0-9_]*(\.[a-z0-9_]+)*): (\S.*)$")


def brief():
    """The brief's lines, and what is wrong with it (empty: nothing)."""
    raw = open(SRC, "rb").read()
    bad = []
    if len(raw) > MAX:
        bad.append("%s is %d bytes, more than %d" % (SRC, len(raw), MAX))
    try:
        text = raw.decode("ascii")
    except UnicodeDecodeError:
        bad.append("%s is not plain ASCII" % SRC)
        text = raw.decode("ascii", "replace")
    if not text.endswith("\n"):
        bad.append("%s does not end with a new line" % SRC)
    lines = text.rstrip("\n").split("\n")
    keys = {}
    for i, line in enumerate(lines, 1):
        m = ENTRY.match(line)
        if not m or line != line.rstrip():
            bad.append("line %d is not `N key: value`: %s" % (i, line[:60]))
        elif int(m.group(1)) != i:
            bad.append("line %d is numbered %s" % (i, m.group(1)))
        elif m.group(2) in keys:
            bad.append("line %d: key %s again (line %d)" % (i, m.group(2), keys[m.group(2)]))
        else:
            keys[m.group(2)] = i
    return lines, bad


def parts_of(lines):
    parts, cur, n = [], [], 0
    for line in lines:
        if n + len(line) + 1 > PART and cur:
            parts.append(cur); cur, n = [], 0
        cur.append(line); n += len(line) + 1
    if cur:
        parts.append(cur)
    return parts


def blocks(parts):
    s = ""
    for i, p in enumerate(parts, 1):
        s += "// data notes%d\n" % i
        s += "".join("//| %s\n" % l for l in p)
        s += "// end notes%d\n\n" % i
    return s


def main():
    lines, bad = brief()
    if bad:
        for b in bad:
            print("agent notes: " + b)
        sys.exit(1)
    src = open(MOD, encoding="utf-8").read()
    parts = parts_of(lines)
    body = re.sub(r"// data notes\d+\n.*?// end notes\d+\n\n", "", src, flags=re.S)
    i = body.index("// cas10: 1")
    out = body[:i] + blocks(parts) + body[i:]
    names = " ".join("notes%d" % (k + 1) for k in range(len(parts)))
    out = re.sub(r"(?m)^// data:.*$", lambda m: "// data: brief " + names, out, count=1)
    strip = lambda t: "\n".join(l.rstrip() for l in t.split("\n"))
    size = sum(len(l) + 1 for l in lines)
    if "--check" in sys.argv:
        if strip(out) != strip(src):
            print("agent notes: agentinfo.nb is out of date with %s "
                  "(python3 tools/agent_notes.py, then cas10_align)" % SRC)
            sys.exit(1)
        print("agent notes: %d entries, %d bytes, in step with %s" % (len(lines), size, SRC))
        return
    if strip(out) != strip(src):
        open(MOD, "w", encoding="utf-8").write(out)
    print("agent notes: %d entries, %d bytes, %d part(s)" % (len(lines), size, len(parts)))


GSRC = "tools/agent_guide.txt"
GMOD = "modules/shell/guide.nb"
GENT = re.compile(r"^([a-z][a-z0-9_]*(\.[a-z0-9_]+)*): (\S.*)$")


def guide_text():
    """guide.nb's text before its footer, and what is wrong (empty: nothing).
    The guide has no size limit: the agent reads it a part at a time
    (read guide LINE), the index at the top says where each topic is."""
    bad, topics, cur = [], [], None
    for i, line in enumerate(open(GSRC, encoding="ascii").read().split("\n"), 1):
        if not line or line.startswith("#"):
            continue
        if line.startswith("== "):
            cur = [line[3:].strip(), []]
            topics.append(cur)
        elif cur is None or not GENT.match(line) or line != line.rstrip():
            bad.append("%s line %d is not `key: value` under a topic: %s" % (GSRC, i, line[:60]))
        else:
            cur[1].append(line)
    head = ["// cas9: 1", "// name: guide", "// version: 1", "// category: data",
            "// description: the agent's guide to NEos by topic (written by tools/agent_notes.py from tools/agent_guide.txt; the brief is agentinfo's)",
            "// format: nb", "// decoder: kernel", "// memory: 1", "// init:", "// public:", "// host:", "//",
            "// No code. Read it with `read guide LINE`. The index: topic, the",
            "// line it starts on, how many facts.", "//"]
    n_index = len(topics)
    line = len(head) + n_index + 2          # index lines, a blank, then blocks
    index, body = [], []
    for name, facts in topics:
        index.append("// %s %d %d" % (name, line, len(facts)))
        block = ["// data %s" % name] + ["//| " + f for f in facts] + ["// end %s" % name, ""]
        body += block
        line += len(block)
    return "\n".join(head + index + [""] + body), bad


def guide(check):
    text, bad = guide_text()
    if bad:
        for b in bad:
            print("agent guide: " + b)
        sys.exit(1)
    old = open(GMOD, encoding="utf-8").read() if os.path.exists(GMOD) else ""
    foot = old[old.index("// cas10: 1"):] if "// cas10: 1" in old else \
        "// cas10: 1\n// open: 0\n// park: 1\n"
    names = " ".join(re.findall(r"(?m)^// data (\S+)$", text))
    foot = re.sub(r"(?m)^// data:.*$", lambda m: "// data: " + names, foot, count=1)
    out = text + "\n" + foot
    strip = lambda t: "\n".join(l.rstrip() for l in t.split("\n"))
    if check:
        if strip(out) != strip(old):
            print("agent guide: guide.nb is out of date with %s "
                  "(python3 tools/agent_notes.py, then cas10_align)" % GSRC)
            sys.exit(1)
    elif strip(out) != strip(old):
        open(GMOD, "w", encoding="utf-8").write(out)
    lines = out.split("\n")
    for l in lines:          # each index line must name its topic's block
        m = re.match(r"^// ([a-z0-9_]+) (\d+) \d+$", l)
        if m and lines[int(m.group(2)) - 1] != "// data " + m.group(1):
            print("agent guide: index of %s is wrong" % m.group(1)); sys.exit(1)
    print("agent guide: %d bytes" % len(out))


if __name__ == "__main__":
    main()
    guide("--check" in sys.argv)
