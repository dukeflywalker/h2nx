#!/usr/bin/env python3
"""profile_gen.py: which of the lifted game code's blocks run, for the compiler.

  instrument <gen> <out>            a copy of the generated code that counts each
                                    block entered and each branch taken. Built
                                    (cmake -DH2NX_GEN_DIR=<out>) and run with
                                    H2NX_PROF_OUT=<file>, it writes its counts
                                    there every 5 seconds.
  collect <out> <counts> <file>...  those files' counts, added up, by name
  apply <gen> <counts> <out>        a copy of the generated code that tells the
                                    compiler: each branch's odds, and what never
                                    ran in a function that did (cold). Files that
                                    come out the same are left alone, so that only
                                    what changed is built again.

A function that never ran is left as it is. The counts are of the game's code:
not in git (build/profile/blocks.txt; docs/SWITCH.md)."""
import glob
import os
import re
import shutil
import struct
import sys

FUNC = re.compile(r'^void (sub_[0-9A-F]{8}\w*)\(void\)\s*$')
LABEL = re.compile(r'^(loc_[0-9A-F]{8}): ;\s*$')
BRANCH = re.compile(r'^(\s+)if \((.*)\) goto (loc_[0-9A-F]{8});(.*)$')


def walk(text):
    """(line number, line, kind, key, match) of every label and branch"""
    func, block, seen = None, '', {}
    for n, l in enumerate(text):
        m = FUNC.match(l)
        if m:
            func, block, seen = m[1], '', {}
            continue
        if not func:
            continue
        m = LABEL.match(l)
        if m:
            block = m[1]
            yield n, 'L', func + ' ' + block, m
            continue
        m = BRANCH.match(l)
        if m:
            k = '%s %s>%s' % (func, block, m[3])
            seen[k] = seen.get(k, 0) + 1
            yield n, 'B', k + ('' if seen[k] == 1 else '#%d' % seen[k]), m
        elif l == '}':
            func = None


def put(path, data):
    if os.path.exists(path) and open(path).read() == data:
        return 0
    open(path, 'w').write(data)
    return 1


def sources(gen):
    return sorted(glob.glob(gen + '/*.c'))


def headers(gen, out):
    os.makedirs(out, exist_ok=True)
    for h in glob.glob(gen + '/*.h'):
        put(os.path.join(out, os.path.basename(h)), open(h).read())


DUMP = '''#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
uint64_t g_h2prof[%d];
static void *dump(void *a)
{
    const char *p = getenv("H2NX_PROF_OUT");
    char t[4096];
    (void)a;
    if (!p) return NULL;
    snprintf(t, sizeof t, "%%s.new", p);
    for (;;) {
        FILE *f;
        sleep(5);
        if ((f = fopen(t, "wb")) != NULL) {
            fwrite(g_h2prof, sizeof g_h2prof, 1, f);
            fclose(f);
            rename(t, p);
        }
    }
    return NULL;
}
__attribute__((constructor)) static void start(void)
{
    pthread_t t;
    pthread_create(&t, NULL, dump, NULL);
}
'''


def instrument(gen, out):
    headers(gen, out)
    keys = []
    for p in sources(gen):
        text = open(p).read().split('\n')
        for n, kind, key, m in walk(text):
            i = len(keys)
            keys.append(key)
            if kind == 'L':
                text[n] = '%s: ; g_h2prof[%d]++;' % (m[1], i)
            else:
                text[n] = '%sif (%s) { g_h2prof[%d]++; goto %s; }%s' % (m[1], m[2], i, m[3], m[4])
        put(os.path.join(out, os.path.basename(p)),
            '#include <stdint.h>\nextern uint64_t g_h2prof[];\n' + '\n'.join(text))
    put(os.path.join(out, 'zz_prof_blocks.c'), DUMP % len(keys))
    open(os.path.join(out, 'keys.txt'), 'w').write('\n'.join(keys) + '\n')
    print(len(keys), 'counters')


def collect(out, counts, files):
    keys = open(os.path.join(out, 'keys.txt')).read().split('\n')[:-1]
    total = [0] * len(keys)
    for f in files:
        d = open(f, 'rb').read()
        assert len(d) == 8 * len(keys), f
        for i, v in enumerate(struct.unpack('<%dQ' % len(keys), d)):
            total[i] += v
    with open(counts, 'w') as o:
        for k, v in zip(keys, total):
            if v:
                o.write('%s %d\n' % (k, v))
    print(sum(1 for v in total if v), 'of', len(keys), 'ran')


def apply(gen, counts, out):
    headers(gen, out)
    ran, funcs = {}, set()
    for l in open(counts):
        k, v = l.rsplit(' ', 1)
        ran[k] = int(v)
        funcs.add(k.split(' ', 1)[0])
    nb = nc = changed = 0
    keep = {os.path.basename(p) for p in sources(gen)}
    for p in sources(out):
        if os.path.basename(p) not in keep:
            os.remove(p)
    for p in sources(gen):
        text = open(p).read().split('\n')
        for n, kind, key, m in walk(text):
            f, rest = key.split(' ', 1)
            if f not in funcs:
                continue
            if kind == 'L':
                if not ran.get(key):
                    text[n] = '%s: __attribute__((cold)) ;' % m[1]
                    nc += 1
                continue
            at = rest.split('>')[0]
            total = ran.get('%s %s' % (f, at), 0)
            if total < 32:
                continue
            q = min(1.0, ran.get(key, 0) / total)
            # what a minute's run never did may still happen
            q = min(max(q, 0.0005), 0.9995)
            text[n] = '%sif (__builtin_expect_with_probability(!!(%s), 1, %.4f)) goto %s;%s' % (m[1], m[2], q, m[3], m[4])
            nb += 1
        changed += put(os.path.join(out, os.path.basename(p)), '\n'.join(text))
    print('%d branches with their odds, %d cold blocks, %d functions, %d files changed' % (nb, nc, len(funcs), changed))


if __name__ == '__main__':
    a = sys.argv
    if len(a) == 4 and a[1] == 'instrument':
        instrument(a[2], a[3])
    elif len(a) > 4 and a[1] == 'collect':
        collect(a[2], a[3], a[4:])
    elif len(a) == 5 and a[1] == 'apply':
        apply(a[2], a[3], a[4])
    else:
        sys.exit(__doc__)
