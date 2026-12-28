#!/usr/bin/env python3
"""The Metal renderer's shaders as this machine's code, for mtlsim (mtlsim.h)
and test_air_shaders.c.

   air_native.py <out.so> <library> ...

Each library is one the core made (air_writer.c). It is taken apart as Metal
would (the container, its sizes, the hash of the bitcode in it), llvm-dis
reads the AIR, LLVM's verifier holds it to its rules, and what Metal asks of
it besides is checked: that the metadata says of each argument and result
what it is. Then the AIR, with what it calls of Metal's defined and a way in
for the caller, and a table of what each function takes and gives, from the
AIR's own metadata, are compiled into <out.so>.

Anything in the AIR this does not know fails here, so nothing guesses. Needs
clang, opt and llvm-dis of an LLVM that still reads bitcode of LLVM 3.5, as
14 to 18 do. AIR_OPT35 names the opt of LLVM 3.5 itself, where there is one:
each function then goes through that too, which is what systems of Metal
1.1's age read it with.
"""

import hashlib
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile


def fail(why):
    sys.exit("air_native.py: " + why)


def tool(name):
    """@name, or the newest of its versions there is"""
    if os.environ.get(name.upper().replace("-", "_")):
        return os.environ[name.upper().replace("-", "_")]
    for found in [name] + ["%s-%d" % (name, v) for v in range(20, 13, -1)]:
        if shutil.which(found):
            return found
    fail("there is no " + name)


def tags(data):
    """A run of the container's tags: name, 16-bit length, data"""
    at, out = 0, {}
    while data[at:at + 4] != b"ENDT":
        name = data[at:at + 4]
        size = struct.unpack_from("<H", data, at + 4)[0]
        out[name] = data[at + 6:at + 6 + size]
        at += 6 + size
        if at >= len(data):
            fail("a tag list with no end")
    if at + 4 != len(data):
        fail("a tag list ends before its size does")
    return out


def take_apart(lib, path):
    """(name, stage, bitcode, the vertex attributes) of the one function"""
    if lib[:4] != b"MTLB":
        fail(path + ": not a Metal library")
    size, entries, entries_size, public, public_size, private, private_size, \
        code, code_size = struct.unpack_from("<9Q", lib, 16)
    if size != len(lib) or code + code_size != size or public != entries + 4 + entries_size \
            or private != public + public_size or code != private + private_size:
        fail(path + ": the library's sizes do not add up")
    if struct.unpack_from("<I", lib, entries)[0] != 1:
        fail(path + ": more than one function")
    length = struct.unpack_from("<I", lib, entries + 4)[0]
    if length != entries_size:
        fail(path + ": the entry is of another size than the entries are")
    entry = tags(lib[entries + 8:entries + 4 + length])
    offsets = struct.unpack("<3Q", entry[b"OFFT"])
    length = struct.unpack("<Q", entry[b"MDSZ"])[0]
    if code + offsets[2] + length > size:
        fail(path + ": the bitcode runs past the library")
    bitcode = lib[code + offsets[2]:code + offsets[2] + length]
    if hashlib.sha256(bitcode).digest() != entry[b"HASH"]:
        fail(path + ": the bitcode is not what its hash says")
    info = tags(lib[public + 4:public + 4 + struct.unpack_from("<I", lib, public)[0]])
    attributes = []
    if b"VATT" in info:
        names, kinds = info[b"VATT"], info[b"VATY"]
        count = struct.unpack_from("<H", names)[0]
        at = 2
        for i in range(count):
            end = names.index(b"\0", at)
            where = struct.unpack_from("<H", names, end + 1)[0]
            if not where & 0x8000:
                fail(path + ": an attribute that is not said to be used")
            attributes.append((names[at:end].decode(), where & 0x7fff, kinds[2 + i]))
            at = end + 3
        if at != len(names) or struct.unpack_from("<H", kinds)[0] != count or len(kinds) != 2 + count:
            fail(path + ": the lists of vertex attributes do not add up")
    return entry[b"NAME"].rstrip(b"\0").decode(), entry[b"TYPE"][0], bitcode, attributes


def split_args(text):
    """Top-level commas of an argument or operand list"""
    out, depth, cur = [], 0, ""
    for ch in text:
        if ch in "<({[":
            depth += 1
        elif ch in ">)}]":
            depth -= 1
        if ch == "," and depth == 0:
            out.append(cur.strip())
            cur = ""
        else:
            cur += ch
    if cur.strip():
        out.append(cur.strip())
    return out


def comps(kind):
    m = re.match(r"<(\d) x (float|i32)>", kind)
    return int(m.group(1)) if m else 1


LLVM_HAS = ("floor", "log2", "pow")

# The calls that take a texture: how many arguments each has in Metal 1.1's
# AIR, and the one more they end with from Metal 2.0's on, what may be done
# with the texture. A Mac does not say where that is missing: its GPU hangs.
TEXTURE_CALLS = {
    "air.sample_texture_2d.v4f32": (7, 0),
    "air.read_texture_2d.v4f32": (3, 0), "air.read_texture_2d.u.v4i32": (3, 0),
    "air.read_texture_2d_ms.v4f32": (3, 1),
    "air.read_texture_2d_array.v4f32": (4, 0), "air.read_texture_2d_array.u.v4i32": (4, 0),
    "air.write_texture_2d.v4f32": (4, 2), "air.write_texture_2d.u.v4i32": (4, 2),
}


def define_air(name, result, args, from_20, from_23=False):
    """What a function of Metal's does, for the ones the shaders call.
    @from_20: in AIR of Metal 2.0 or later, @from_23: of 2.3"""
    names = ["%%a%d" % i for i in range(len(args))]
    given = ", ".join("%s %s" % a for a in zip(args, names))
    head = "define internal %s @%s(%s) {\n" % (result, name, given)
    if name in TEXTURE_CALLS:
        count, access = TEXTURE_CALLS[name]
        if from_23 and "sample" in name:
            count += 1  # the least level, before what may be done
            head += "  %least = fcmp oeq float %a7, 0.0\n  call void @mtlsim_expect(i1 %least)\n"
        if len(args) != count + from_20:
            fail("%s has %d arguments, not its version's %d" % (name, len(args), count + from_20))
        if from_20:
            head += "  %%may = icmp eq i32 %%a%d, %d\n  call void @mtlsim_expect(i1 %%may)\n" % (count, access)
    m = re.match(r"air\.(\w+)\.f32$", name)
    if m and m.group(1) in LLVM_HAS:
        llvm = "llvm.%s.f32" % m.group(1)
        return (head + "  %%r = call float @%s(%s)\n  ret float %%r\n}\n" % (llvm, given)
                + "declare float @%s(%s)\n" % (llvm, ", ".join(args)))
    if name == "air.sin.f32":
        return head + "  %r = call float @mtlsim_sine(float %a0)\n  ret float %r\n}\n"
    if m and m.group(1) in ("fmin", "fmax"):
        # (with one of them no number, the other)
        return head + (
            "  %%c = fcmp %s float %%a0, %%a1\n  %%n = fcmp uno float %%a1, %%a1\n"
            "  %%o = or i1 %%c, %%n\n  %%r = select i1 %%o, float %%a0, float %%a1\n"
            "  ret float %%r\n}\n" % ("olt" if m.group(1) == "fmin" else "ogt"))
    m = re.match(r"air\.dfd([xy])\.f32$", name)
    if m:
        return head + ("  %%r = call float @mtlsim_derivative(i32 %d, float %%a0)\n"
                       "  ret float %%r\n}\n" % (m.group(1) == "y"))
    two = "  %%x = extractelement <2 x %s> %s, i32 0\n  %%y = extractelement <2 x %s> %s, i32 1\n"
    if name == "air.sample_texture_2d.v4f32":
        # texture, sampler, where, always set, the offset, a level?, level
        return head + "  %o = alloca [4 x float], align 16\n" + two % ("float", "%a2", "float", "%a2") + (
            "  %no = icmp eq i1 %a3, true\n  call void @mtlsim_expect(i1 %no)\n"
            "  %has = zext i1 %a5 to i32\n"
            "  call void @mtlsim_sample(ptr %a0, ptr %a1, float %x, float %y, i32 %has, float %a6, ptr %o)\n"
            "  %r = load <4 x float>, ptr %o, align 4\n  ret <4 x float> %r\n}\n")
    m = re.match(r"air\.read_texture_(2d|2d_ms)\.(v4f32|u\.v4i32)$", name)
    if m:
        kind = "float" if m.group(2) == "v4f32" else "i32"
        level = "i32 0, i32 %a2" if m.group(1) == "2d_ms" else "i32 %a2, i32 0"
        return head + "  %o = alloca [4 x float], align 16\n" + two % ("i32", "%a1", "i32", "%a1") + (
            "  call void @mtlsim_read(ptr %%a0, i32 %%x, i32 %%y, %s, ptr %%o)\n"
            "  %%r = load <4 x %s>, ptr %%o, align 4\n  ret <4 x %s> %%r\n}\n" % (level, kind, kind))
    m = re.match(r"air\.get_(width|height)_texture_(2d|2d_ms)$", name)
    if m:
        return head + ("  %%r = call i32 @mtlsim_size(ptr %%a0, i32 %d, i32 %s)\n  ret i32 %%r\n}\n" % (
            m.group(1) == "height", "%a1" if len(args) > 1 else "0"))
    m = re.match(r"air\.convert\.([fsu])\.(f32|i32)\.([fsu])\.(f32|i32)$", name)
    if m and (m.group(1) == "f") == (m.group(2) == "f32") and (m.group(3) == "f") == (m.group(4) == "f32") \
            and (m.group(1) == "f") != (m.group(3) == "f"):
        # (out of range, Metal's nearest there is; no number, 0)
        if m.group(1) == "f":
            return head + "  %%r = %sitofp i32 %%a0 to float\n  ret float %%r\n}\n" % m.group(3)
        llvm = "llvm.fpto%si.sat.i32.f32" % m.group(1)
        return head + "  %%r = call i32 @%s(float %%a0)\n  ret i32 %%r\n}\ndeclare i32 @%s(float)\n" % (llvm, llvm)
    if name == "air.fabs.f32":
        return head + ("  %%r = call float @llvm.fabs.f32(%s)\n  ret float %%r\n}\n"
                       "declare float @llvm.fabs.f32(float)\n" % given)
    m = re.match(r"air\.(clz|ctz)\.i32$", name)
    if m:
        llvm = "llvm.ctlz.i32" if m.group(1) == "clz" else "llvm.cttz.i32"
        return head + ("  %%no = icmp eq i1 %%a1, false\n  call void @mtlsim_expect(i1 %%no)\n"
                       "  %%r = call i32 @%s(i32 %%a0, i1 false)\n  ret i32 %%r\n}\ndeclare i32 @%s(i32, i1)\n" % (llvm, llvm))
    if name == "air.popcount.i32":
        return head + "  %r = call i32 @llvm.ctpop.i32(i32 %a0)\n  ret i32 %r\n}\ndeclare i32 @llvm.ctpop.i32(i32)\n"
    m = re.match(r"air\.read_texture_2d_array\.(v4f32|u\.v4i32)$", name)
    if m:
        kind = "float" if m.group(1) == "v4f32" else "i32"
        return head + "  %o = alloca [4 x float], align 16\n" + two % ("i32", "%a1", "i32", "%a1") + (
            "  call void @mtlsim_read_layer(ptr %%a0, i32 %%x, i32 %%y, i32 %%a2, i32 %%a3, ptr %%o)\n"
            "  %%r = load <4 x %s>, ptr %%o, align 4\n  ret <4 x %s> %%r\n}\n" % (kind, kind))
    m = re.match(r"air\.write_texture_2d\.(v4f32|u\.v4i32)$", name)
    if m:
        return head + "  %o = alloca [4 x float], align 16\n" + two % ("i32", "%a1", "i32", "%a1") + (
            "  store %s %%a2, ptr %%o, align 4\n"
            "  call void @mtlsim_write(ptr %%a0, i32 %%x, i32 %%y, i32 %%a3, ptr %%o)\n  ret void\n}\n" % args[2])
    m = re.match(r"air\.atomic\.(global|local)\.(add|and|or|xor|xchg)(\.u)?\.i32$", name)
    if m:
        # relaxed, of the device's scope or the threadgroup's
        return head + ("  %%o = icmp eq i32 %%a2, 0\n  call void @mtlsim_expect(i1 %%o)\n"
                       "  %%s = icmp eq i32 %%a3, %d\n  call void @mtlsim_expect(i1 %%s)\n"
                       "  %%r = atomicrmw volatile %s ptr %%a0, i32 %%a1 monotonic\n  ret i32 %%r\n}\n"
                       % (2 if m.group(1) == "global" else 1, m.group(2)))
    if name == "air.wg.barrier":
        return head + "  call void @mtlsim_barrier(i32 %a0, i32 %a1)\n  ret void\n}\n"
    if name == "air.discard_fragment":
        return head + "  call void @mtlsim_discard()\n  ret void\n}\n"
    fail("the shaders call %s, which this does not have" % name)


HELPERS = """declare void @mtlsim_sample(ptr, ptr, float, float, i32, float, ptr)
declare void @mtlsim_read(ptr, i32, i32, i32, i32, ptr)
declare i32 @mtlsim_size(ptr, i32, i32)
declare float @mtlsim_derivative(i32, float)
declare float @mtlsim_sine(float)
declare void @mtlsim_discard()
declare void @mtlsim_expect(i1)
declare void @mtlsim_read_layer(ptr, i32, i32, i32, i32, ptr)
declare void @mtlsim_write(ptr, i32, i32, i32, ptr)
declare void @mtlsim_barrier(i32, i32)
declare ptr @mtlsim_word(ptr, i32)
declare i32 @mtlsim_element(i32, i32)
"""

ENTRY = ("!air.vertex", "!air.fragment", "!air.kernel")
# what a kernel is told of its thread, as MTLSIM_THREAD numbers them
THREAD = ["air.thread_position_in_grid", "air.threadgroup_position_in_grid", "air.thread_position_in_threadgroup",
          "air.thread_index_in_threadgroup"]
# MTLDataType
DATA_TYPES = {3: "float", 4: "<2 x float>", 5: "<3 x float>", 6: "<4 x float>"}
SYSTEMS = ("air64-apple-macosx10.11.0", "air64-apple-ios9.0.0")
# those with atomics: Metal 2.0's
WITH_20 = ("air64-apple-macosx10.13.0", "air64-apple-ios11.0.0")
# a Mac's functions that read what their pixel has: Metal 2.3's, the first
# there with that
LATER = "air64-apple-macosx11.0.0"


def native(number, name, stage, bitcode, attributes, path):
    """The function's LLVM IR for this machine, and its arguments and results"""
    text = subprocess.run([tool("llvm-dis"), "-o", "-"], input=bitcode,
                          stdout=subprocess.PIPE, check=True).stdout.decode()
    # (LLVM itself knows no such machine as the triple names)
    checked = subprocess.run([tool("opt"), "-passes=verify", "-S", "-o", os.devnull],
                             input=re.sub(r"^target .*$", "", text, flags=re.M).encode())
    if checked.returncode:
        fail(path + ": LLVM's verifier refuses it")
    if os.environ.get("AIR_OPT35"):
        if subprocess.run([os.environ["AIR_OPT35"], "-verify", "-O2", "-o", os.devnull], input=bitcode).returncode:
            fail(path + ": LLVM 3.5 refuses it")
    # Apple's compiler writes a call for these, and so does air_writer
    raw = re.search(r"= (sitofp|uitofp|fptosi|fptoui) ", text)
    if raw:
        fail("%s: a %s, which is air.convert's" % (path, raw.group(1)))
    later = '"%s"' % LATER in text
    of_20 = any('"%s"' % s in text for s in WITH_20)
    if not later and not of_20 and not any('"%s"' % s in text for s in SYSTEMS):
        fail(path + ": AIR for another system")
    nodes = dict(re.findall(r"^(!\d+) = !\{(.*)\}$", text, re.M))
    named = dict(re.findall(r"^(![\w.]+) = !\{(.*)\}$", text, re.M))
    for needed in ("!llvm.module.flags", "!air.version", "!air.language_version", "!air.compile_options"):
        if needed not in named:
            fail(path + ": no " + needed)
    def strings(node):
        return re.findall(r'!"([^"]*)"', node)

    def ints(node):
        return [int(i) for i in re.findall(r"i32 (-?\d+)", node)]

    def named_node(what):
        return nodes[split_args(named[what])[0]]

    if named_node("!air.language_version") != '!"Metal", i32 %s, i32 0' % ("2, i32 3" if later else "2, i32 0" if of_20 else "1, i32 1") \
            or named_node("!air.version") != "i32 %s, i32 0" % ("2, i32 3" if later else "2, i32 0" if of_20 else "1, i32 8"):
        fail(path + ": a version that is not its system's")
    fetches = "air.compile.framebuffer_fetch_enable" in [strings(nodes[o])[0] for o in split_args(named["!air.compile_options"])]
    root = named.get(ENTRY[stage])
    if not root:
        fail(path + ": no entry point of its stage")
    fn, outs, ins = split_args(nodes[root])
    if not fn.endswith("@" + name):
        fail(path + ": the entry point is not the function the library names")
    define = re.search(r"^define (.*) @%s\((.*)\) (#\d+ )?\{$" % re.escape(name), text, re.M)
    result = define.group(1)
    declared = split_args(define.group(2))
    kinds = [re.match(r"(<\d x \w+>|float|i32|ptr)", a).group(1) for a in declared]

    args, load, call = [], [], []
    nin = nptr = 0
    refs = split_args(nodes[ins])
    if len(kinds) != len(refs):
        fail(path + ": the metadata has another number of arguments")
    vertex_inputs = []
    for i, ref in enumerate(refs):
        node, kind, words = nodes[ref], kinds[i], strings(nodes[ref])
        if ints(node)[0] != i:
            fail("%s: argument %d is said to be %d" % (path, i, ints(node)[0]))
        what = words[0]
        # what the value is said to be has to be what it is
        said = words[words.index("air.arg_type_name") + 1]
        called = words[words.index("air.arg_name") + 1]
        if kind != "ptr":
            n, scalar = comps(kind), "float" if "float" in kind else "uint?|int"
            if not re.match("(%s)%s$" % (scalar, n if n > 1 else ""), said):
                fail("%s: a %s said to be a %s" % (path, kind, said))
            load.append("  %%p%d = getelementptr [4 x float], ptr %%in, i32 %d\n"
                        "  %%a%d = load %s, ptr %%p%d, align 4\n" % (i, nin, i, kind, i))
            nin += 1
        else:
            load.append("  %%p%d = getelementptr ptr, ptr %%res, i32 %d\n"
                        "  %%a%d = load ptr, ptr %%p%d\n" % (i, nptr, i, i))
            nptr += 1
        call.append("%s %%a%d" % (kind, i))
        uint = 0 if "float" in kind else 1
        space = re.search(r"addrspace\((\d)\)", declared[i])
        if what == "air.vertex_input":
            vertex_inputs.append((called, ints(node)[1], kind))
            args.append(("MTLSIM_VERTEX_INPUT", ints(node)[1], comps(kind), uint, ""))
        elif what == "air.fragment_input":
            how = words[2:words.index("air.arg_type_name")]
            if how not in (["air.flat"], ["air.center", "air.perspective"], ["air.center", "air.no_perspective"]):
                fail("%s: an input that is %s" % (path, how))
            if uint and how != ["air.flat"]:
                fail("%s: an integer interpolated" % path)
            args.append(("MTLSIM_VARYING", {"air.flat": 1, "air.perspective": 0, "air.no_perspective": 2}[how[-1]],
                         comps(kind), uint, words[1]))
        elif what == "air.position":
            args.append(("MTLSIM_POSITION", 0, comps(kind), uint, ""))
        elif what == "air.render_target":
            if not fetches or stage != 1 or kind != "<4 x float>" or ints(node)[2:] != ([0] if later else []):
                fail("%s: a colour that cannot be read" % path)
            args.append(("MTLSIM_COLOR", ints(node)[1], comps(kind), uint, ""))
        elif what == "air.vertex_id":
            if stage != 0 or kind != "i32":
                fail("%s: a vertex's number" % path)
            args.append(("MTLSIM_VERTEX_ID", 0, 1, 1, ""))
        elif what in THREAD:
            if stage != 2 or comps(kind) != (1 if what.endswith("index_in_threadgroup") else 3):
                fail("%s: a thread's place" % path)
            args.append(("MTLSIM_THREAD", THREAD.index(what), comps(kind), 1, ""))
        elif what == "air.buffer" and said == "uint":
            # words: what is only read says so twice, and no other
            reads = "air.read" in words
            if reads == ("air.read_write" in words) or reads != ("readonly" in declared[i]) \
                    or space.group(1) not in (("1", "2") if reads else ("1",)) or ints(node)[3:] != [4, 4]:
                fail("%s: a buffer of words that is said to be another" % path)
            args.append(("MTLSIM_WORDS", ints(node)[1], 1 if reads else 2, 1, ""))
        elif what == "air.buffer":
            if space.group(1) != "2" or "air.read" not in words or said != "float4":
                fail("%s: a buffer that is not constant rows" % path)
            args.append(("MTLSIM_BUFFER", ints(node)[1], 0, 0, ""))
        elif what == "air.texture":
            m = re.match(r"(texture2d|texture2d_ms|texture2d_array)<(float|uint), (sample|read|write)>$", said)
            if not m or "air." + m.group(3) not in words or space.group(1) != "1":
                fail("%s: a %s texture" % (path, said))
            if (m.group(3) == "write") == ("readonly" in declared[i]) or (m.group(3) == "write" and stage != 2):
                fail("%s: a texture that is written and only read" % path)
            args.append(("MTLSIM_TEXTURE", ints(node)[1], 3 if m.group(3) == "write" else
                         2 if m.group(1) == "texture2d_array" else int(m.group(1) == "texture2d_ms"),
                         m.group(2) == "uint", ""))
        elif what == "air.sampler":
            args.append(("MTLSIM_SAMPLER", ints(node)[1], 0, 0, ""))
        else:
            fail("%s: an argument that is %s" % (path, what))
    if stage == 0 and [(n, w, DATA_TYPES.get(k)) for n, w, k in attributes] != vertex_inputs:
        fail("%s: the container's vertex attributes are not the function's" % path)

    table, store = [], []
    refs = split_args(nodes[outs])
    plain = not result.startswith("<{")
    out_kinds = [] if result == "void" else [result] if plain else split_args(result[2:-2].strip())
    if (result == "void") != (stage == 2):
        fail("%s: a kernel gives nothing, and only that" % path)
    if len(refs) != len(out_kinds):
        fail("%s: the metadata has another number of results" % path)
    for i, ref in enumerate(refs):
        words, kind = strings(nodes[ref]), out_kinds[i]
        uint = 0 if "float" in kind else 1
        said = words[words.index("air.arg_type_name") + 1]
        wanted = "float" if kind == "[1 x float]" else "float%s" % (comps(kind) if comps(kind) > 1 else "")
        if uint and stage == 1:
            wanted = "uint4"
        if said != wanted:
            fail("%s: a result that is %s said to be %s" % (path, kind, said))
        if words[0] == "air.position":
            table.append(("MTLSIM_POSITION", 0, 4, 0, ""))
        elif words[0] == "air.vertex_output":
            table.append(("MTLSIM_VARYING", 0, comps(kind), uint, words[1]))
        elif words[0] == "air.clip_distance":
            if ints(nodes[ref]) != [1] or kind != "[1 x float]":
                fail("%s: the clip distances" % path)
            table.append(("MTLSIM_CLIP", 0, 1, 0, ""))
        elif words[0] == "air.render_target":
            if ints(nodes[ref])[1:] != ([0] if later else []):
                fail("%s: a colour given with other numbers than its version has" % path)
            table.append(("MTLSIM_TARGET", ints(nodes[ref])[0], comps(kind), uint, ""))
        elif words[0] == "air.depth":
            if words[1:3] != ["air.depth_qualifier", "air.any"]:
                fail("%s: a depth that is %s" % (path, words[1:3]))
            table.append(("MTLSIM_DEPTH", 0, 1, 0, ""))
        else:
            fail("%s: a result that is %s" % (path, words[0]))
        value = "%r"
        if not plain:
            store.append("  %%r%d = extractvalue %s %%r, %d\n" % (i, result, i))
            value = "%%r%d" % i
        store.append("  %%o%d = getelementptr [4 x float], ptr %%out, i32 %d\n"
                     "  store %s %s, ptr %%o%d, align 4\n" % (i, i, kind, value, i))

    # the AIR, for this machine: no triple, no address spaces, and what it
    # declares of Metal's defined
    body = []
    for line in text.split("\n"):
        if line.startswith(("target ", "attributes ", "source_filename", "!", "; ")):
            continue
        m = re.match(r"declare (.*) @(air\.[\w.]+)\((.*)\)", line)
        if m:
            types = [re.sub(r" (nocapture|readonly)", "", a)
                     for a in split_args(re.sub(r" addrspace\(\d\)", "", m.group(3)))]
            called, gives = m.group(2), m.group(1)
            colour = re.match(r"\{ (<4 x (?:float|i32)>), i8 \}$", gives)
            if bool(colour) != (later and called in TEXTURE_CALLS and gives != "void"):
                fail("%s returns %s, not what its version's does" % (called, gives))
            if colour:
                # from Metal 2.3 on: the colour, and whether there is memory
                inner = define_air(called, colour.group(1), types, True, True)
                given = ", ".join("%s %%a%d" % (t, i) for i, t in enumerate(types))
                body.append(inner.replace("@%s(" % called, "@%s.colour(" % called, 1))
                body.append("define internal %s @%s(%s) {\n  %%c = call %s @%s.colour(%s)\n"
                            "  %%r = insertvalue %s { %s undef, i8 1 }, %s %%c, 0\n  ret %s %%r\n}\n" % (
                                gives, called, given, colour.group(1), called, given,
                                gives, colour.group(1), colour.group(1), gives))
            else:
                body.append(define_air(called, gives, types, later or of_20))
            continue
        # a word of a buffer is one that is there, or none
        line = re.sub(r"= getelementptr inbounds i32, ptr addrspace\([12]\) (%\w+), i32 (\S+)$",
                      r"= call ptr @mtlsim_word(ptr \1, i32 \2)", line)
        # and so is an element of an array of the function's own, in a kernel
        m = re.match(r"(\s+)(%\w+) = getelementptr inbounds \[(\d+) x i32\], ptr (%\w+), i32 0, i32 (%\w+)$", line)
        if m and stage == 2:
            line = ("%s%%e%s = call i32 @mtlsim_element(i32 %s, i32 %s)\n%s%s = getelementptr inbounds [%s x i32], ptr %s, i32 0, i32 %%e%s"
                    % (m.group(1), m.group(2)[1:], m.group(5), m.group(3), m.group(1), m.group(2), m.group(3), m.group(4), m.group(2)[1:]))
        line = re.sub(r"^(@\w+ = internal) addrspace\(3\)", r"\1", line)
        line = re.sub(r" addrspace\(\d\)", "", line)
        line = re.sub(r"\) #\d+( \{)?$", lambda g: ")" + (g.group(1) or ""), line)
        if line.startswith("define "):
            line = "define internal " + line[7:]
        body.append(line)
    body.append(HELPERS)
    body.append("define void @sim_%d(ptr %%in, ptr %%res, ptr %%out) {\n%s"
                "  %scall %s @%s(%s)\n%s  ret void\n}\n"
                % (number, "".join(load), "" if result == "void" else "%r = ", result, name, ", ".join(call), "".join(store)))
    return "\n".join(body), args, table


def main():
    if len(sys.argv) < 3:
        fail("usage: air_native.py <out.so> <library> ...")
    here = os.path.dirname(os.path.abspath(__file__))
    clang = tool("clang")
    with tempfile.TemporaryDirectory() as tmp:
        table, rows, objects = ['#include "mtlsim.h"', ""], [], []
        building = []
        for number, path in enumerate(sys.argv[2:]):
            with open(path, "rb") as f:
                lib = f.read()
            name, stage, bitcode, attributes = take_apart(lib, path)
            text, args, outs = native(number, name, stage, bitcode, attributes, path)
            source = os.path.join(tmp, "f%d.ll" % number)
            with open(source, "w") as f:
                f.write(text)
            objects.append(os.path.join(tmp, "f%d.o" % number))
            building.append(subprocess.Popen([clang, "-O1", "-w", "-fPIC", "-ffp-contract=off", "-c", source,
                                              "-o", objects[-1]]))
            if len(building) >= (os.cpu_count() or 1):
                if building.pop(0).wait():
                    fail("clang does not take the AIR of " + path)

            def rows_of(items):
                return ",\n".join('   { %s, %d, %d, %d, "%s" }' % i for i in items) or "   { 0, 0, 0, 0, 0 }"
            table += ["void sim_%d(const float *in, void *const *res, float *out);" % number,
                      "static const mtlsim_arg_t f%d_args[] = {\n%s\n};" % (number, rows_of(args)),
                      "static const mtlsim_arg_t f%d_outs[] = {\n%s\n};" % (number, rows_of(outs)), ""]
            fnv = 14695981039346656037
            for b in lib:
                fnv = ((fnv ^ b) * 1099511628211) & 0xffffffffffffffff
            rows.append('   { "%s", "%s", %d, %du, %dull, sim_%d, f%d_args, f%d_outs, %d, %d }' % (
                os.path.basename(path), name, stage, len(lib), fnv, number, number, number, len(args), len(outs)))
        for one in building:
            if one.wait():
                fail("clang does not take the AIR")
        table += ["__attribute__((visibility(\"default\"))) const mtlsim_function_t mtlsim_functions[] = {",
                  ",\n".join(rows), "};",
                  "__attribute__((visibility(\"default\"))) const unsigned mtlsim_num_functions = %d;" % len(rows), ""]
        source = os.path.join(tmp, "table.c")
        with open(source, "w") as f:
            f.write("\n".join(table))
        made = sys.argv[1] + ".%d" % os.getpid()
        subprocess.run([clang, "-O1", "-w", "-fPIC", "-shared", "-I", here, source] + objects + ["-o", made, "-lm"], check=True)
        os.replace(made, sys.argv[1])


main()
