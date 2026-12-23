#!/usr/bin/env python3
"""A shader compiled again, written as a small change to the one before.

spirv-opt numbers a module's ids by its own order, and a bank of shaders
is lines of eight words: one instruction more in a shader changes nearly
every line of it, megabytes for a patch that carries the bank. rebase()
gives the new module the old one's ids wherever the two have the same
instructions, and pads each change to whole lines with what nothing uses
(OpUndef in a function, OpConstant before them), so the lines between the
changes are the lines there were. It is the same shader: canonical()
takes the padding out and numbers the ids by their order, and is the same
for the module rebased as for the module the compiler wrote.

Needs spirv-dis and spirv-as. Used by rdp_rebuild_bank_shaders.py and
rdp_no_storage_8bit_bank.py.
"""
import os, re, struct, subprocess, tempfile

LINE = 8           # words
WORTH_ALIGNING = 24  # words that stay the same, for padding before them to pay
ID = re.compile(r"%\d+")
GLOBAL = re.compile(r"OpType|OpConstant|OpSpecConstant|OpVariable|OpUndef")
NOT_BEFORE = {"OpPhi", "OpLabel", "OpVariable", "OpFunction", "OpFunctionParameter", "OpFunctionEnd"}
MERGES = {"OpSelectionMerge", "OpLoopMerge"}
UNUSED = {"OpUndef", "OpConstant"}


def run(args, data, suffix):
    with tempfile.TemporaryDirectory() as tmp:
        i, o = os.path.join(tmp, "in"), os.path.join(tmp, "out" + suffix)
        with open(i, "wb") as f:
            f.write(data)
        subprocess.run(args + [i, "-o", o], check=True)
        with open(o, "rb") as f:
            return f.read()


def disassemble(words):
    """[(instruction's text, its words)]"""
    text = run(["spirv-dis", "--raw-id", "--no-header", "--no-indent"], struct.pack("<%dI" % len(words), *words), ".txt")
    lines = [l for l in text.decode().split("\n") if l]
    sizes, at = [], 5
    while at < len(words):
        sizes.append(words[at] >> 16)
        at += words[at] >> 16
    assert len(lines) == len(sizes), (len(lines), len(sizes))
    return list(zip(lines, sizes))


def assemble(lines, like):
    out = run(["spirv-as", "--preserve-numeric-ids", "--target-env", "vulkan1.1"], "\n".join(lines).encode() + b"\n", ".spv")
    words = list(struct.unpack("<%dI" % (len(out) // 4), out))
    # version and generator as the compiler had them
    words[1:3] = like[1:3]
    return words


def result(line):
    m = re.match(r"(%\d+) = ", line)
    return m.group(1) if m else None


def opcode(line):
    return (line.split(" = ", 1)[1] if result(line) else line).split(" ", 1)[0]


def renamed(line, names):
    return ID.sub(lambda m: names.get(m.group(0), m.group(0)), line)


def global_keys(lines):
    """What each type, constant and variable is, in words that do not name ids"""
    decorated, keys = {}, {}
    for line in lines:
        op = opcode(line)
        if op in ("OpDecorate", "OpMemberDecorate"):
            parts = line.split(" ")
            decorated.setdefault(parts[1], []).append(" ".join([op] + parts[2:]))
        elif op == "OpFunction":
            break
        elif result(line) and GLOBAL.match(op):
            rid = result(line)
            body = ID.sub(lambda m: "<%s>" % keys.get(m.group(0), "?"), line.split(" = ", 1)[1])
            keys[rid] = str(hash((body, tuple(decorated.get(rid, ())))))
    return keys


def matches(a, b):
    """[(i, j, n)]: a[i:i+n] is b[j:j+n], in order, by git's diff"""
    with tempfile.TemporaryDirectory() as tmp:
        for name, seq in (("a", a), ("b", b)):
            with open(os.path.join(tmp, name), "w") as f:
                f.write("".join(s + "\n" for s in seq))
        p = subprocess.run(["git", "diff", "--no-index", "--minimal", "-U0", "--no-color", "--no-ext-diff", "a", "b"],
                           cwd=tmp, stdout=subprocess.PIPE)
    out, i, j = [], 0, 0
    for m in re.finditer(r"^@@ -(\d+)(?:,(\d+))? \+(\d+)(?:,(\d+))? @@", p.stdout.decode("utf-8", "replace"), re.M):
        ai, an, bi, bn = (int(g) if g is not None else 1 for g in m.groups())
        ai, bi = ai - (an != 0), bi - (bn != 0)
        out.append((i, j, ai - i))
        i, j = ai + an, bi + bn
    out.append((i, j, len(a) - i))
    return [m for m in out if m[2]]


def names_of(old, new):
    """The new module's ids as the old one's where they are the same thing"""
    ko, kn = global_keys(old), global_keys(new)
    names, taken = {}, set()

    def name(n, o):
        if n and o and n not in names and o not in taken:
            names[n] = o
            taken.add(o)

    by_key = {}
    for rid, key in ko.items():
        by_key.setdefault(key, []).append(rid)
    for rid, key in kn.items():
        if by_key.get(key):
            name(rid, by_key[key].pop(0))
    globals_named = dict(names)
    # Local ids by where they are: first by what each instruction is but for
    # them, then again with those that are known by now
    for turn in range(4):
        back = dict((o, n) for n, o in names.items())
        known_old = set(globals_named.values()) | (set(back) if turn else set())
        so = [ID.sub(lambda m: m.group(0) if m.group(0) in known_old else "%", l) for l in old]
        sn = [ID.sub(lambda m: names[m.group(0)] if names.get(m.group(0)) in known_old else "%", l) for l in new]
        names = dict(globals_named)
        taken = set(names.values())
        for i, j, n in matches(so, sn):
            for k in range(n):
                name(result(new[j + k]), result(old[i + k]))
    return names


def rebase(old, new):
    """@new's shader in words as like @old's as can be"""
    a, b = disassemble(old), disassemble(new)
    old_lines, new_lines = [l for l, _ in a], [l for l, _ in b]
    names = names_of(old_lines, new_lines)
    bound = max(old[3], new[3])
    taken = set(names.values())
    for line in new_lines:
        rid = result(line)
        if rid and rid not in names:
            # its own number, or one past the old module's
            names[rid], bound = "%%%d" % bound, bound + 1
    # (a forward reference is to an id that has a result somewhere: named above)
    lines = [renamed(l, names) for l in new_lines]
    assert len(set(names.values())) == len(names) and taken <= set(names.values())

    in_block, after_types, function = [], [], False
    block = False
    for k, l in enumerate(lines):
        op = opcode(l)
        function = function or op == "OpFunction"
        in_block.append(block and op not in NOT_BEFORE and opcode(lines[k - 1]) not in MERGES)
        after_types.append(not function and GLOBAL.match(op) is not None)
        if op == "OpLabel":
            block = True
        elif op in ("OpBranch", "OpBranchConditional", "OpSwitch", "OpReturn", "OpKill", "OpUnreachable", "OpReturnValue"):
            block = False
    integer = next(k for k, l in enumerate(lines) if opcode(l) == "OpTypeInt" and l.endswith(" 32 0"))
    uint = result(lines[integer])

    starts_old, starts_new, at = [], [], 0
    for _, n in a:
        starts_old.append(at)
        at += n
    total_old, at = at, 0
    for _, n in b:
        starts_new.append(at)
        at += n
    pads, shift = {}, 0

    def pad(k, want):
        nonlocal shift, bound
        here = []
        while want % LINE:
            # an OpUndef is three words, an OpConstant four, and what is left
            # to pad is brought to none by either (4 goes once at most)
            if not in_block[k] and want % LINE == 4:
                here.append("%%%d = OpConstant %s 0" % (bound, uint))
                words = 4
            else:
                here.append("%%%d = OpUndef %s" % (bound, uint))
                words = 3
            want -= words
            shift += words
            bound += 1
        pads.setdefault(k, []).extend(here)

    last_return = max(k for k, l in enumerate(lines) if opcode(l) == "OpReturn")
    for i, j, n in matches(old_lines, lines):
        if j > last_return:
            break
        for k in range(n):
            if j + k > last_return:
                break
            if in_block[j + k] or (after_types[j + k] and j + k > integer):
                left = starts_old[i + n - 1] + a[i + n - 1][1] - starts_old[i + k]
                if left >= WORTH_ALIGNING:
                    pad(j + k, starts_old[i + k] - starts_new[j + k] - shift)
                break
    pad(last_return, total_old - at - shift)

    out = []
    for k, l in enumerate(lines):
        out.extend(pads.get(k, []))
        out.append(l)
    words = assemble(out, new)
    assert len(words) % LINE == len(old) % LINE
    assert canonical(words) == canonical(new)
    return words


def canonical(words):
    """The module without what nothing uses of what pads it, its ids by their order"""
    lines = [l for l, _ in disassemble(words)]
    while True:
        used = set()
        for l in lines:
            rid = result(l)
            used.update(i for i in ID.findall(l.split(" = ", 1)[1] if rid else l))
        kept = [l for l in lines if not (opcode(l) in UNUSED and result(l) not in used)]
        if len(kept) == len(lines):
            break
        lines = kept
    names = {}
    for l in lines:
        for i in ID.findall(l):
            names.setdefault(i, "%%%d" % (len(names) + 1))
    return [renamed(l, names) for l in lines]


REQUEST = re.compile(r"spirv_bank \+ (\d+), (\d+)")


def bank_requests(body):
    return [(int(m.group(1)), int(m.group(2)) // 4) for m in REQUEST.finditer(body)]


def bank_like(before, after):
    """(words, body) of bank @after with its shaders rebased on @before's,
    where the two ask for as many. Banks as rdp_no_storage_8bit_bank.parse
    has them."""
    was, now = bank_requests(before["body"]), bank_requests(after["body"])
    if len(was) != len(now):
        return after["spirv"], after["body"]
    order, settled = [], {}
    for (o, on), (n, nn) in zip(was, now):
        if (n, nn) in settled:
            continue
        old, new = before["spirv"][o:o + on], after["spirv"][n:n + nn]
        settled[(n, nn)] = old if old == new or canonical(old) == canonical(new) else rebase(old, new)
        order.append((n, nn))
    words, places = [], {}
    for r in sorted(order):
        places[r] = len(words)
        words.extend(settled[r])

    def request(m):
        r = (int(m.group(1)), int(m.group(2)) // 4)
        return "spirv_bank + %d, %d" % (places[r], 4 * len(settled[r]))

    return words, REQUEST.sub(request, after["body"])
