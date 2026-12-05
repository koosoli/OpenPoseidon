"""A config.cpp as text that can be merged into as the engine merges an addon's config (ParamClass::Update).
(Claude, Open Malprave, 18 Oct 2026.)

    parse(text) -> Class (the file's root): its entries in order, each with where it lies in the text
    merge(dst_text, src_text, report) -> dst_text with src applied as ParamClass::Update applies it, written
        into the text: what is new goes at the end of the class it belongs to, a changed value or array is
        rewritten where it stands, a changed base is rewritten in the class's head.  Comments, layout and
        the order of what was there are kept.

Update's rules (engine/Poseidon/IO/ParamFile/ParamFile.cpp, ParamClass::Update), followed here:
  - a class whose own access is 2 or more (ReadOnly) takes nothing;
  - access 1 (ReadAndCreate): new classes and new arrays are added, an existing array is kept, and no plain
    value is added or changed;
  - "class X;" (declared only): nothing, if X is here or in a parent / a base; else an empty class X;
  - "class X {...}" over an existing X: its base becomes the source's - none if the source names none;
  - a value or an array replaces the one of the same name, or is added;
  - "access" is never written: Update stores the value but does not change the class's access mode (only
    parsing does), so in the text it would lock a class the engine left open.
Names compare without case, as the engine's do.
"""
import re

NL = '\r\n'


class Entry:
    kind = ''

    def __init__(self, name, start, end):
        self.name = name
        self.start = start  # first character of the entry
        self.end = end      # after its ';'


class Value(Entry):
    kind = 'value'

    def __init__(self, name, start, end, text):
        super().__init__(name, start, end)
        self.text = text  # the value as written


class Array(Entry):
    kind = 'array'

    def __init__(self, name, start, end, text):
        super().__init__(name, start, end)
        self.text = text  # "{...}" as written


class Class(Entry):
    kind = 'class'

    def __init__(self, name, start, end):
        super().__init__(name, start, end)
        self.base = None
        self.declared_only = False
        self.head_end = start  # after "class X: Base" (before '{' or ';')
        self.open = None       # index of '{'
        self.close = None      # index of '}'
        self.entries = []
        self.parent = None

    def find(self, name):
        n = name.lower()
        for e in self.entries:
            if e.name.lower() == n:
                return e
        return None

    def access(self):
        a = self.find('access')
        if isinstance(a, Value):
            try:
                return int(float(a.text))
            except ValueError:
                return -1
        return -1

    def find_deep(self, name, root):
        """the entry here, in a base, or in a parent (and its bases) - Find(name, true, true)"""
        c = self
        while c is not None:
            k = c
            seen = 0
            while k is not None and seen < 64:
                e = k.find(name)
                if e is not None:
                    return e
                k = k.base_class(root) if k.base else None
                seen += 1
            c = c.parent
        return None

    def base_class(self, root):
        if not self.base:
            return None
        p = self.parent
        while p is not None:
            e = p.find(self.base)
            if isinstance(e, Class) and e is not self:
                return e
            p = p.parent
        return None


TOKEN = re.compile(r'''
    (?P<ws>\s+)
  | (?P<lc>//[^\n]*)
  | (?P<bc>/\*.*?\*/)
  | (?P<pp>\#[^\n]*)
  | (?P<str>"(?:[^"]|"")*")
  | (?P<word>[A-Za-z_0-9.\\$+\-][^\s{}\[\];:=,"/]*)
  | (?P<punct>[{}\[\];:=,])
  | (?P<other>.)
''', re.X | re.S)


def tokens(text):
    out = []
    for m in TOKEN.finditer(text):
        k = m.lastgroup
        if k in ('ws', 'lc', 'bc', 'pp'):
            continue
        out.append((k, m.group(), m.start(), m.end()))
    return out


class Parser:
    def __init__(self, text):
        self.text = text
        self.t = tokens(text)
        self.i = 0

    def peek(self, k=0):
        j = self.i + k
        return self.t[j] if j < len(self.t) else ('eof', '', len(self.text), len(self.text))

    def take(self):
        tok = self.peek()
        self.i += 1
        return tok

    def expect(self, s):
        tok = self.take()
        if tok[1] != s:
            raise SyntaxError('expected %r, got %r at %d: %r' % (s, tok[1], tok[2], self.text[tok[2] - 60:tok[2] + 40]))
        return tok

    def skip_braces(self):
        """past a balanced {...} (the '{' next); the index after the '}'"""
        self.expect('{')
        depth = 1
        while depth:
            tok = self.take()
            if tok[0] == 'eof':
                raise SyntaxError('unbalanced braces')
            if tok[1] == '{':
                depth += 1
            elif tok[1] == '}':
                depth -= 1
        return self.t[self.i - 1][3]

    def body(self, cls, closing):
        while True:
            tok = self.peek()
            if tok[0] == 'eof':
                if closing:
                    raise SyntaxError('class %s not closed' % cls.name)
                return
            if tok[1] == '}':
                if not closing:
                    raise SyntaxError('stray } at %d' % tok[2])
                return
            if tok[1] == ';':
                self.take()
                continue
            start = tok[2]
            if tok[1] == 'class':
                self.take()
                name = self.take()[1]
                c = Class(name, start, 0)
                c.parent = cls
                if self.peek()[1] == ':':
                    self.take()
                    c.base = self.take()[1]
                c.head_end = self.t[self.i - 1][3]
                if self.peek()[1] == ';':
                    c.declared_only = True
                    c.end = self.take()[3]
                else:
                    c.open = self.expect('{')[2]
                    self.body(c, True)
                    c.close = self.expect('}')[2]
                    end = self.t[self.i - 1][3]
                    if self.peek()[1] == ';':
                        end = self.take()[3]
                    c.end = end
                cls.entries.append(c)
            elif tok[1] == 'enum':
                self.take()
                self.skip_braces()
                if self.peek()[1] == ';':
                    self.take()
            else:
                name = self.take()[1]
                if self.peek()[1] == '[':
                    self.take()
                    self.expect(']')
                    self.expect('=')
                    a = self.peek()[2]
                    b = self.skip_braces()
                    end = self.expect(';')[3]
                    cls.entries.append(Array(name, start, end, self.text[a:b]))
                else:
                    self.expect('=')
                    a = self.peek()[2]
                    # a value runs to the ';' (unquoted words and expressions too)
                    while self.peek()[1] != ';' and self.peek()[0] != 'eof':
                        self.take()
                    b = self.t[self.i - 1][3]
                    end = self.expect(';')[3]
                    cls.entries.append(Value(name, start, end, self.text[a:b].strip()))


def parse(text):
    root = Class('', 0, len(text))
    root.open = -1
    root.close = len(text)
    Parser(text).body(root, False)
    return root


def preprocess(text):
    """What a text addon config needs of the preprocessor: #define NAME value and #define NAME(a, b) body (lines
    joined by a closing backslash; ## joins, as the engine's own preprocessor does), put in place outside strings;
    every # line dropped.  The result is one line per source line where no macro spans lines."""
    defs = {}  # name -> (params or None, body)
    out = []
    lines = text.replace('\r\n', '\n').split('\n')
    i = 0
    while i < len(lines):
        line = lines[i]
        s = line.strip()
        if s.startswith('#'):
            while line.rstrip().endswith('\\') and i + 1 < len(lines):  # (continued)
                i += 1
                line = line.rstrip()[:-1] + '\n' + lines[i]
            s = line.strip()
            m = re.match(r'#define\s+(\w+)(\(([^)]*)\))?\s*(.*)', s, re.S)
            if m:
                params = [p.strip() for p in m.group(3).split(',')] if m.group(2) else None
                defs[m.group(1)] = (params, m.group(4))
            i += 1
            continue
        out.append(line)
        i += 1
    text = '\n'.join(out)
    if not defs:
        return text.replace('\n', NL)

    def expand(seg, depth=0):
        if depth > 16:
            return seg
        res, pos = [], 0
        word = re.compile(r'[A-Za-z_]\w*')
        while True:
            m = word.search(seg, pos)
            if not m:
                res.append(seg[pos:])
                break
            res.append(seg[pos:m.start()])
            name = m.group()
            if name not in defs:
                res.append(name)
                pos = m.end()
                continue
            params, body = defs[name]
            pos = m.end()
            if params is not None:
                j = pos
                while j < len(seg) and seg[j] in ' \t':
                    j += 1
                if j >= len(seg) or seg[j] != '(':
                    res.append(name)
                    continue
                depth_p, k, args, cur = 1, j + 1, [], ''
                while k < len(seg) and depth_p:
                    c = seg[k]
                    if c == '(':
                        depth_p += 1
                    elif c == ')':
                        depth_p -= 1
                        if depth_p == 0:
                            break
                    if c == ',' and depth_p == 1:
                        args.append(cur)
                        cur = ''
                    else:
                        cur += c
                    k += 1
                args.append(cur)
                pos = k + 1
                amap = {p: a.strip() for p, a in zip(params, args)}
                body = re.sub(r'#?\b(\w+)\b', lambda mm: ('"%s"' % amap[mm.group(1)]) if mm.group().startswith('#') and
                              mm.group(1) in amap else amap.get(mm.group(1), mm.group()), body)
            body = body.replace('##', '')
            res.append(expand(body, depth + 1))
        return ''.join(res)

    parts = re.split(r'("(?:[^"]|"")*")', text)
    for k in range(0, len(parts), 2):
        parts[k] = expand(parts[k])
    return ''.join(parts).replace('\n', NL)


def strip_access(text):
    """a class's text without its (and its classes') access entries - see Merge.update"""
    return re.sub(r'(?m)^[ \t]*access[ \t]*=[^;\n]*;[ \t]*\r?\n', '', text)


def indent_of(text, pos):
    a = text.rfind('\n', 0, pos) + 1
    m = re.match(r'[ \t]*', text[a:pos])
    return m.group() if m else ''


def reindent(block, pad):
    lines = block.replace('\r\n', '\n').split('\n')
    # the source's own leading indentation, removed
    base = None
    for ln in lines[1:]:
        if ln.strip():
            ws = re.match(r'[ \t]*', ln).group()
            base = ws if base is None or len(ws) < len(base) else base
    out = [lines[0].strip()]
    for ln in lines[1:]:
        if base and ln.startswith(base):
            ln = ln[len(base):]
        out.append((pad + ln) if ln.strip() else '')
    # (the closing line of a class keeps the class's own indent)
    return NL.join(out)


class Merge:
    def __init__(self, dst_text, src_text, label, report, direct=False):
        self.direct = direct  # (an edit of the game's own config, not an addon's Update: see merge)
        self.dst = dst_text
        self.src = src_text
        self.label = label
        self.report = report
        self.edits = []  # (start, end, new text)
        self.scopes = []  # (class, its new classes' names, the classes they must come before) - outermost first

    def add(self, cls, text):
        """text added at the end of class cls (before its '}', or at the end of the file)"""
        if cls.close is None:
            return
        if cls.parent is None:  # the root: the file's end
            pos = len(self.dst)
            pad = ''
            pre = '' if self.dst.endswith(NL) else NL
            self.edits.append((pos, pos, pre + reindent(text, pad) + NL))
            return
        pad = indent_of(self.dst, cls.start) + '\t'
        pos = self.dst.rfind('\n', 0, cls.close) + 1
        if self.dst[pos:cls.close].strip():  # "...; }" on one line
            pos = cls.close
            self.edits.append((pos, pos, NL + pad + reindent(text, pad) + NL + indent_of(self.dst, cls.start)))
            return
        self.edits.append((pos, pos, pad + reindent(text, pad) + NL))

    def update(self, dst, src, path):
        acc = -1 if self.direct else dst.access()
        if acc >= 2 and src.entries:
            self.report.append('%s: %s is read only (access=%d): left as it was' % (self.label, path or 'root', acc))
            return
        # the classes new here (written together: at the end, or - when an existing class here is given one of
        # them as its base - before the first such class, as the text must have a base before what is made from it)
        fresh = {e.name.lower() for e in src.entries
                 if isinstance(e, Class) and not e.declared_only and dst.find(e.name) is None}
        new_classes, early = [], []
        self.scopes.append((dst, fresh, early))
        for e in src.entries:
            name = path + '/' + e.name
            d = dst.find(e.name)
            stext = strip_access(self.src[e.start:e.end])
            if e.name.lower() == 'access':
                # (Update sets the value but not the class's access mode - that only parsing does: written into
                # the text it would lock the class against every addon after it)
                if d is None or not isinstance(d, Value) or d.text != e.text:
                    self.report.append('%s:   %s %s left out (Update does not lock)' % (self.label, name, e.text))
                continue
            if isinstance(e, Class):
                if d is None and e.declared_only:
                    if dst.find_deep(e.name, None) is not None:
                        continue
                    self.add(dst, 'class %s {};' % e.name)
                    continue
                if d is None:
                    new_classes.append(stext)
                    if path.count('/') < 2:
                        self.report.append('%s: + %s' % (self.label, name))
                    continue
                if not isinstance(d, Class):
                    self.report.append('%s: %s is not a class here: skipped' % (self.label, name))
                    continue
                if e.declared_only:
                    continue
                if d.declared_only:
                    # (a class only declared here, made whole by the source)
                    self.edits.append((d.start, d.end, reindent(stext, indent_of(self.dst, d.start))))
                    self.report.append('%s: = %s (was only declared)' % (self.label, name))
                    continue
                if self.direct and not e.base:
                    pass  # (an edit names a class without its base: it keeps the one it has)
                elif (e.base or '').lower() != (d.base or '').lower() and d.access() < 2:
                    head = 'class %s%s' % (d.name, ': ' + e.base if e.base else '')
                    self.edits.append((d.start, d.head_end, head))
                    self.report.append('%s: ~ %s base %s -> %s' % (self.label, name, d.base, e.base))
                    if e.base:
                        # (a base new in this scope or one round it: those new classes go before the class here
                        # - or the class of that scope holding it - that is made from it)
                        for k in range(len(self.scopes) - 1, -1, -1):
                            if e.base.lower() in self.scopes[k][1]:
                                anchor = d if k == len(self.scopes) - 1 else self.scopes[k + 1][0]
                                self.scopes[k][2].append(anchor)
                                break
                self.update(d, e, name)
            elif isinstance(e, Array):
                if d is None:
                    self.add(dst, stext)
                    self.report.append('%s:   %s[] added' % (self.label, name))
                elif acc >= 1:
                    self.report.append('%s:   %s[] kept (access=%d)' % (self.label, name, acc))
                elif not isinstance(d, Array):
                    self.report.append('%s:   %s not an array here: skipped' % (self.label, name))
                elif re.sub(r'\s', '', d.text) != re.sub(r'\s', '', e.text):
                    self.edits.append((d.start, d.end, '%s[]=%s;' % (d.name, e.text)))
                    self.report.append('%s:   %s[] changed' % (self.label, name))
            else:
                if acc >= 1:
                    self.report.append('%s:   %s kept (access=%d)' % (self.label, name, acc))
                    continue
                if d is None:
                    self.add(dst, stext)
                    self.report.append('%s:   %s added' % (self.label, name))
                elif not isinstance(d, Value):
                    self.report.append('%s:   %s not a value here: skipped' % (self.label, name))
                elif d.text != e.text:
                    self.edits.append((d.start, d.end, '%s=%s;' % (d.name, e.text)))
                    self.report.append('%s:   %s %s -> %s' % (self.label, name, d.text, e.text))
        self.scopes.pop()
        if early and new_classes:
            first = min(early, key=lambda c: c.start)
            pad = indent_of(self.dst, first.start)
            pos = self.dst.rfind('\n', 0, first.start) + 1
            self.edits.append((pos, pos, ''.join(pad + reindent(t, pad) + NL for t in new_classes)))
            self.report.append('%s: (the new classes of %s written before %s, its new base)' % (self.label, path or 'root',
                                                                                               first.name))
        else:
            for t in new_classes:
                self.add(dst, t)

    def apply(self):
        out = self.dst
        # (from the end, so the places still hold; two at one place keep their order)
        for _, (a, b, t) in sorted(enumerate(self.edits), key=lambda x: (x[1][0], x[1][1], x[0]), reverse=True):
            out = out[:a] + t + out[b:]
        return out


def base_order_problems(text):
    """every class whose base is not defined before it where the parser looks (its scope and the scopes round
    it, and their bases) - what the engine's parser calls an undefined base class"""
    root = parse(text)
    problems = []

    def visible(scope, upto, name):
        n = name.lower()
        s, limit = scope, upto
        while s is not None:
            for e in s.entries:
                if limit is not None and e.start >= limit:
                    break
                if isinstance(e, Class) and e.name.lower() == n:
                    return True
            b, seen = s.base_class(root), 0  # (and what the scope's base classes have)
            while b is not None and seen < 64:
                if b.find(name) is not None:
                    return True
                b, seen = b.base_class(root), seen + 1
            limit = s.start if s.parent is not None else None
            s = s.parent
        return False

    def walk(c, path):
        for e in c.entries:
            if isinstance(e, Class):
                p = path + '/' + e.name
                if e.base and not visible(c, e.start, e.base):
                    problems.append('%s: base %s not defined before it' % (p, e.base))
                walk(e, p)
    walk(root, '')
    return problems


def merge(dst_text, src_text, label='', report=None, direct=False):
    """direct: an edit of the game's own config (a tool writing its figures), not an addon's Update - access is not
    asked (it only bars addons) and a class named without a base keeps its own"""
    report = report if report is not None else []
    dst = parse(dst_text)
    src = parse(src_text)
    m = Merge(dst_text, src_text, label, report, direct)
    m.update(dst, src, '')
    return m.apply()
