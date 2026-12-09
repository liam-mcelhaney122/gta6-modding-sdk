"""RBF0 reader/writer (rage binary XML) for build 1.0.2.1 (findings/phase5/35_ui_system.md §2).

RBF0 is the token form of an XML document that the parser's "rbf" format (registered by 0x145a7de40, detect
0x14135a290, stream vtable 0x1465a0740) reads like XML. The writer header 0x144065a10 emits `RBF0`, u16 0xfffb,
u16 1. Token stream after the 4-byte magic [observed: every one of the 1,493 RBF0 rows of the dump parses with
exact consumption and re-serialises byte-identically with this module]:

  FB FF u16                  version token: 1 in 1,490 files; absent in 3 (legacy form, 4-byte numbers)
  FF FF                      close the current element
  FD FF u32 n, n bytes       text content of the current element (NUL included when the text is a string)
  i  t  [u16 n, name]        named token: descriptor i, type t; when i == number of descriptors so far, the
                             name follows and defines descriptor i (names are assigned in first-use order)
     t = 0x00  element       u16 0, u16 0, u16 attribute count; the next `count` value tokens are attributes
     t = 0x10  integer       version 1: 8 bytes little endian; legacy: 4 bytes (sign is up to the reader)
     t = 0x20  true          no payload
     t = 0x30  false         no payload
     t = 0x40  float         version 1: 8-byte double; legacy: 4-byte float
     t = 0x50  vector        3 x 4-byte float in version 1 too (12 files outside data.rpf: hair databases, psp
                             compounds); legacy width assumed equal [inferred, no legacy file uses it]
     t = 0x60  string        u16 n, n bytes (no NUL)

A value token that is not an attribute is a leaf element `<name value="..."/>`. The two leading u16 of an element
token are 0 in every file and are kept for byte-exact writing.

  python -m gta6mod.formats.rbf xml FILE              # readable XML rendering (lossy: no value types)
  python -m gta6mod.formats.rbf decompile FILE OUT.xml # lossless typed XML for editing (see "typed XML" below)
  python -m gta6mod.formats.rbf compile IN.xml OUT     # typed XML -> RBF0 (re-parsed before it is written)
  python -m gta6mod.formats.rbf check FILE...          # binary and typed-XML round trips must reproduce every byte

(Moved from tools/phase3/rbf.py, which stays as a thin re-export with the same command line. The runtime's
ui_content overrides validate replacement files with the same rules, sdk/runtime/loader/src/ui_content.cpp.)
"""
from __future__ import annotations

import struct
import sys
from dataclasses import dataclass, field

MAGIC = b'RBF0'
T_ELEMENT, T_INT, T_TRUE, T_FALSE, T_FLOAT, T_VEC3, T_STRING = 0x00, 0x10, 0x20, 0x30, 0x40, 0x50, 0x60
TOK_VERSION, TOK_BYTES, TOK_CLOSE = 0xFB, 0xFD, 0xFF
VALUE_TYPES = (T_INT, T_TRUE, T_FALSE, T_FLOAT, T_VEC3, T_STRING)
MAX_DESCRIPTORS = TOK_VERSION          # indexes 0xfb.. are tokens
MAX_DEPTH = 256


class RbfError(ValueError):
    pass


@dataclass
class Value:
    """A typed value token: an attribute of its element, or a leaf element `<name value=.../>`."""
    name: str
    type: int
    raw: bytes = b''                   # 8 (version 1) or 4 (legacy) bytes for int/float, string bytes, b'' for bools

    @property
    def value(self):
        if self.type == T_INT:
            return struct.unpack('<q' if len(self.raw) == 8 else '<i', self.raw)[0]
        if self.type == T_FLOAT:
            return struct.unpack('<d' if len(self.raw) == 8 else '<f', self.raw)[0]
        if self.type == T_VEC3:
            return struct.unpack('<3f', self.raw)
        if self.type == T_TRUE:
            return True
        if self.type == T_FALSE:
            return False
        return self.raw.decode('utf-8', 'replace')

    @staticmethod
    def of(name: str, v) -> 'Value':
        if isinstance(v, bool):
            return Value(name, T_TRUE if v else T_FALSE)
        if isinstance(v, int):
            return Value(name, T_INT, struct.pack('<q' if v < 0 else '<Q', v))
        if isinstance(v, float):
            return Value(name, T_FLOAT, struct.pack('<d', v))
        if isinstance(v, str):
            return Value(name, T_STRING, v.encode('utf-8'))
        raise TypeError(type(v))


@dataclass
class Text:
    """FD FF content block (element text)."""
    data: bytes

    @property
    def text(self) -> str:
        return self.data.rstrip(b'\0').decode('utf-8', 'replace')


@dataclass
class Element:
    name: str
    attrs: list = field(default_factory=list)       # list[Value]
    children: list = field(default_factory=list)    # list[Element | Value | Text]
    pad: tuple = (0, 0)                             # the two leading u16 of the element token

    def attr(self, name, default=None):
        for a in self.attrs:
            if a.name == name:
                return a.value
        return default

    def find(self, name):
        for c in self.children:
            if isinstance(c, (Element, Value)) and c.name == name:
                return c
        return None

    def text(self) -> str | None:
        t = [c for c in self.children if isinstance(c, Text)]
        return t[0].text if t else None

    def iter(self):
        yield self
        for c in self.children:
            if isinstance(c, Element):
                yield from c.iter()


@dataclass
class Document:
    root: Element
    version: int | None = 1


def parse(buf: bytes) -> Document:
    if buf[:4] != MAGIC:
        raise RbfError('not RBF0')
    n = len(buf)
    pos = 4
    version = None
    if n >= 8 and buf[4] == TOK_VERSION and buf[5] == 0xFF:
        version = struct.unpack_from('<H', buf, 6)[0]
        pos = 8
    width = 8 if version else 4
    names: list[str] = []
    stack: list[tuple[Element, int]] = []          # (element, attributes still pending)
    root = None

    def need(k):
        if pos + k > n:
            raise RbfError('truncated at 0x%x' % pos)

    while pos < n:
        need(2)
        idx, typ = buf[pos], buf[pos + 1]
        at = pos
        pos += 2
        if idx == TOK_CLOSE:
            if typ != 0xFF:
                raise RbfError('bad close token at 0x%x' % at)
            if not stack:
                raise RbfError('close without element at 0x%x' % at)
            el, pending = stack.pop()
            if pending:
                raise RbfError('element closed with %d attributes pending at 0x%x' % (pending, at))
            if not stack:
                if pos != n:
                    raise RbfError('%d bytes after the root element' % (n - pos))
                return Document(root, version)
            continue
        if idx == TOK_BYTES:
            if typ != 0xFF:
                raise RbfError('bad bytes token at 0x%x' % at)
            need(4)
            k = struct.unpack_from('<I', buf, pos)[0]
            pos += 4
            need(k)
            if not stack:
                raise RbfError('content outside an element at 0x%x' % at)
            el, pending = stack[-1]
            if pending:
                raise RbfError('content while attributes are pending at 0x%x' % at)
            el.children.append(Text(bytes(buf[pos:pos + k])))
            pos += k
            continue
        if idx >= MAX_DESCRIPTORS:
            raise RbfError('reserved token 0x%02x at 0x%x' % (idx, at))
        if idx == len(names):
            need(2)
            k = struct.unpack_from('<H', buf, pos)[0]
            need(2 + k)
            names.append(buf[pos + 2:pos + 2 + k].decode('ascii'))
            pos += 2 + k
        elif idx > len(names):
            raise RbfError('descriptor %d undefined (have %d) at 0x%x' % (idx, len(names), at))
        name = names[idx]
        if typ == T_ELEMENT:
            need(6)
            p0, p1, nattr = struct.unpack_from('<HHH', buf, pos)
            pos += 6
            el = Element(name, pad=(p0, p1))
            if stack:
                parent, pending = stack[-1]
                if pending:
                    raise RbfError('element inside attribute list at 0x%x' % at)
                parent.children.append(el)
            elif root is not None:
                raise RbfError('second root element at 0x%x' % at)
            else:
                root = el
            if len(stack) >= MAX_DEPTH:
                raise RbfError('nesting deeper than %d' % MAX_DEPTH)
            stack.append((el, nattr))
            continue
        if typ in (T_INT, T_FLOAT):
            need(width)
            v = Value(name, typ, bytes(buf[pos:pos + width]))
            pos += width
        elif typ == T_VEC3:
            need(12)
            v = Value(name, typ, bytes(buf[pos:pos + 12]))
            pos += 12
        elif typ in (T_TRUE, T_FALSE):
            v = Value(name, typ)
        elif typ == T_STRING:
            need(2)
            k = struct.unpack_from('<H', buf, pos)[0]
            need(2 + k)
            v = Value(name, typ, bytes(buf[pos + 2:pos + 2 + k]))
            pos += 2 + k
        else:
            raise RbfError('unknown value type 0x%02x at 0x%x' % (typ, at))
        if not stack:
            raise RbfError('value outside an element at 0x%x' % at)
        el, pending = stack[-1]
        if pending:
            el.attrs.append(v)
            stack[-1] = (el, pending - 1)
        else:
            el.children.append(v)
    raise RbfError('unterminated document (%d open elements)' % len(stack))


def write(doc: Document) -> bytes:
    out = bytearray(MAGIC)
    if doc.version is not None:
        out += bytes([TOK_VERSION, 0xFF]) + struct.pack('<H', doc.version)
    width = 8 if doc.version else 4
    names: dict[str, int] = {}

    def head(name, typ):
        i = names.get(name)
        if i is None:
            i = len(names)
            if i >= MAX_DESCRIPTORS:
                raise RbfError('more than %d distinct names' % MAX_DESCRIPTORS)
            b = name.encode('ascii')
            if len(b) > 0xFFFF:
                raise RbfError('name too long')
            names[name] = i
            out.extend(bytes([i, typ]) + struct.pack('<H', len(b)) + b)
        else:
            out.extend(bytes([i, typ]))

    def value(v: Value):
        if v.type not in VALUE_TYPES:
            raise RbfError('bad value type 0x%02x' % v.type)
        head(v.name, v.type)
        if v.type in (T_INT, T_FLOAT):
            if len(v.raw) != width:
                raise RbfError('%s: %d-byte payload required' % (v.name, width))
            out.extend(v.raw)
        elif v.type == T_VEC3:
            if len(v.raw) != 12:
                raise RbfError('%s: 12-byte payload required' % v.name)
            out.extend(v.raw)
        elif v.type == T_STRING:
            if len(v.raw) > 0xFFFF:
                raise RbfError('string too long')
            out.extend(struct.pack('<H', len(v.raw)) + v.raw)

    def element(el: Element, depth=0):
        if depth >= MAX_DEPTH:
            raise RbfError('nesting deeper than %d' % MAX_DEPTH)
        if len(el.attrs) > 0xFFFF:
            raise RbfError('too many attributes')
        head(el.name, T_ELEMENT)
        out.extend(struct.pack('<HHH', el.pad[0], el.pad[1], len(el.attrs)))
        for a in el.attrs:
            value(a)
        for c in el.children:
            if isinstance(c, Element):
                element(c, depth + 1)
            elif isinstance(c, Value):
                value(c)
            elif isinstance(c, Text):
                out.extend(bytes([TOK_BYTES, 0xFF]) + struct.pack('<I', len(c.data)) + c.data)
            else:
                raise TypeError(type(c))
        out.extend(b'\xff\xff')

    element(doc.root)
    return bytes(out)


def _esc(s: str) -> str:
    return s.replace('&', '&amp;').replace('<', '&lt;').replace('>', '&gt;').replace('"', '&quot;')


def _fmt(v: Value) -> str:
    x = v.value
    if isinstance(x, bool):
        return 'true' if x else 'false'
    if isinstance(x, float):
        return repr(x)
    if isinstance(x, tuple):
        return ', '.join(repr(c) for c in x)
    return _esc(str(x))


def to_xml(doc: Document) -> str:
    lines = []

    def rec(el: Element, ind: str):
        attrs = ''.join(' %s="%s"' % (a.name, _fmt(a)) for a in el.attrs)
        if not el.children:
            lines.append('%s<%s%s />' % (ind, el.name, attrs))
            return
        if len(el.children) == 1 and isinstance(el.children[0], Text):
            lines.append('%s<%s%s>%s</%s>' % (ind, el.name, attrs, _esc(el.children[0].text), el.name))
            return
        lines.append('%s<%s%s>' % (ind, el.name, attrs))
        for c in el.children:
            if isinstance(c, Element):
                rec(c, ind + ' ')
            elif isinstance(c, Value):
                lines.append('%s <%s value="%s" />' % (ind, c.name, _fmt(c)))
            else:
                lines.append('%s %s' % (ind, _esc(c.text)))
        lines.append('%s</%s>' % (ind, el.name))

    rec(doc.root, '')
    return '\n'.join(lines) + '\n'


# ---------------------------------------------------------------------------------------------- typed XML
# Lossless editable form (`rbf.py decompile` / `compile`). Reserved attributes (names starting with "_"):
#   root  _rbf     version token ("1", or "none" for the legacy form)
#   any   _t       one type letter per real attribute, in order: s string, i int, f float, b bool, v vec3,
#                  h raw float payload in hex (non-finite), x raw string payload in hex (not clean UTF-8)
#   leaf  _v/_vt   a value token: <name _v="..." _vt="i"/>
#         _pad     element pad words when not 0,0;  _empty="1"  text is the empty string
#   <_text>..</_text> / <_bytes hex=".."/>   text blocks that are not the element's only child, or that are
#                  not NUL-terminated UTF-8 without control characters (kept as hex)
#   _x with _n     an element/leaf name that is not a safe XML name, hex-encoded in _n
#   _a<hex>        an attribute whose name is not a safe XML name (e.g. "xmlns:xi"), name hex-encoded
import re as _re  # noqa: E402
import xml.etree.ElementTree as _ET  # noqa: E402

_SAFE = _re.compile(r'^[A-Za-z][A-Za-z0-9_.-]*$')
_CTRL = _re.compile(r'[\x00-\x08\x0b-\x1f]')
_INF = (float('inf'), float('-inf'))
_HEXATTR = _re.compile(r'^_a(?:[0-9a-f]{2})+$')


def _clean_text(data: bytes):
    if not data.endswith(b'\0') or b'\0' in data[:-1]:
        return None
    try:
        s = data[:-1].decode('utf-8')
    except UnicodeDecodeError:
        return None
    return None if _CTRL.search(s) else s


def _enc_value(v: Value):
    """-> (type letter, attribute text)"""
    if v.type in (T_TRUE, T_FALSE):
        return 'b', 'true' if v.type == T_TRUE else 'false'
    if v.type == T_INT:
        return 'i', str(v.value)
    if v.type == T_FLOAT:
        x = v.value
        return ('h', v.raw.hex()) if (x != x or x in _INF) else ('f', repr(x))
    if v.type == T_VEC3:
        x = v.value
        if any(c != c or c in _INF for c in x):
            return 'w', v.raw.hex()
        return 'v', ' '.join(repr(c) for c in x)
    try:
        s = v.raw.decode('utf-8')
        if not _CTRL.search(s):
            return 's', s
    except UnicodeDecodeError:
        pass
    return 'x', v.raw.hex()


def _dec_value(name: str, letter: str, text: str, width: int) -> Value:
    if letter == 'b':
        if text not in ('true', 'false'):
            raise RbfError('%s: bad bool %r' % (name, text))
        return Value(name, T_TRUE if text == 'true' else T_FALSE)
    if letter == 'i':
        n = int(text)
        lo, hi = (-(1 << 63), (1 << 64) - 1) if width == 8 else (-(1 << 31), (1 << 32) - 1)
        if not lo <= n <= hi:
            raise RbfError('%s: int out of range' % name)
        fmt = ('<q' if n < 0 else '<Q') if width == 8 else ('<i' if n < 0 else '<I')
        return Value(name, T_INT, struct.pack(fmt, n))
    if letter == 'f':
        return Value(name, T_FLOAT, struct.pack('<d' if width == 8 else '<f', float(text)))
    if letter == 'v':
        parts = text.split()
        if len(parts) != 3:
            raise RbfError('%s: vec3 needs 3 numbers' % name)
        return Value(name, T_VEC3, struct.pack('<3f', *(float(c) for c in parts)))
    if letter == 's':
        return Value(name, T_STRING, text.encode('utf-8'))
    raw = bytes.fromhex(text)
    if letter == 'h':
        if len(raw) != width:
            raise RbfError('%s: raw float needs %d bytes' % (name, width))
        return Value(name, T_FLOAT, raw)
    if letter == 'w':
        if len(raw) != 12:
            raise RbfError('%s: raw vec3 needs 12 bytes' % name)
        return Value(name, T_VEC3, raw)
    if letter == 'x':
        return Value(name, T_STRING, raw)
    raise RbfError('%s: unknown type letter %r' % (name, letter))


def _xname(name: str):
    if _SAFE.match(name):
        return name, None
    return '_x', name.encode('ascii').hex()


def to_typed_xml(doc: Document) -> str:
    def rec(el: Element) -> '_ET.Element':
        tag, hexname = _xname(el.name)
        x = _ET.Element(tag)
        if hexname:
            x.set('_n', hexname)
        letters = ''
        for a in el.attrs:
            letter, text = _enc_value(a)
            letters += letter
            x.set(a.name if _SAFE.match(a.name) else '_a' + a.name.encode('ascii').hex(), text)
        if letters:
            x.set('_t', letters)
        if el.pad != (0, 0):
            x.set('_pad', '%d,%d' % el.pad)
        only_text = len(el.children) == 1 and isinstance(el.children[0], Text)
        clean = _clean_text(el.children[0].data) if only_text else None
        if only_text and clean is not None:
            if clean == '':
                x.set('_empty', '1')
            else:
                x.text = clean
            return x
        for c in el.children:
            if isinstance(c, Element):
                x.append(rec(c))
            elif isinstance(c, Value):
                tag, hexname = _xname(c.name)
                v = _ET.SubElement(x, tag)
                if hexname:
                    v.set('_n', hexname)
                letter, text = _enc_value(c)
                v.set('_v', text)
                v.set('_vt', letter)
            else:
                t = _clean_text(c.data)
                if t is not None and t != '' and t == t.strip():
                    _ET.SubElement(x, '_text').text = t
                else:
                    _ET.SubElement(x, '_bytes', {'hex': c.data.hex()})
        return x

    root = rec(doc.root)
    root.set('_rbf', 'none' if doc.version is None else str(doc.version))
    _ET.indent(root, ' ')
    return _ET.tostring(root, encoding='unicode') + '\n'


def from_typed_xml(text: str) -> Document:
    root = _ET.fromstring(text)
    ver = root.attrib.get('_rbf')
    if ver is None:
        raise RbfError('root has no _rbf version attribute')
    version = None if ver == 'none' else int(ver)
    width = 8 if version else 4

    def name_of(x):
        return bytes.fromhex(x.attrib['_n']).decode('ascii') if x.tag == '_x' else x.tag

    def rec(x, depth=0) -> Element:
        if depth >= MAX_DEPTH:
            raise RbfError('nesting deeper than %d' % MAX_DEPTH)
        name = name_of(x)
        real = [(bytes.fromhex(k[2:]).decode('ascii') if k.startswith('_a') else k, v)
                for k, v in x.attrib.items() if not k.startswith('_') or _HEXATTR.match(k)]
        letters = x.attrib.get('_t', '')
        if len(letters) != len(real):
            raise RbfError('%s: _t has %d letters for %d attributes' % (name, len(letters), len(real)))
        attrs = [_dec_value(k, letter, v, width) for (k, v), letter in zip(real, letters)]
        pad = tuple(int(p) for p in x.attrib['_pad'].split(',')) if '_pad' in x.attrib else (0, 0)
        el = Element(name, attrs=attrs, pad=pad)
        kids = list(x)
        if not kids:
            if x.attrib.get('_empty') == '1':
                el.children.append(Text(b'\0'))
            elif x.text:
                el.children.append(Text(x.text.encode('utf-8') + b'\0'))
            return el
        for k in kids:
            if k.tag == '_text':
                el.children.append(Text((k.text or '').encode('utf-8') + b'\0'))
            elif k.tag == '_bytes':
                el.children.append(Text(bytes.fromhex(k.attrib['hex'])))
            elif '_vt' in k.attrib:
                el.children.append(_dec_value(name_of(k), k.attrib['_vt'], k.attrib.get('_v', ''), width))
            else:
                el.children.append(rec(k, depth + 1))
        return el

    return Document(rec(root), version)


def main(argv=None):
    argv = sys.argv[1:] if argv is None else argv
    cmds = ('xml', 'check', 'decompile', 'compile')
    if len(argv) < 2 or argv[0] not in cmds or (argv[0] in ('decompile', 'compile') and len(argv) != 3):
        print(__doc__)
        return 2
    if argv[0] == 'xml':
        with open(argv[1], 'rb') as fh:
            sys.stdout.write(to_xml(parse(fh.read())))
        return 0
    if argv[0] == 'decompile':
        with open(argv[1], 'rb') as fh:
            text = to_typed_xml(parse(fh.read()))
        with open(argv[2], 'w', encoding='utf-8', newline='\n') as fh:
            fh.write(text)
        return 0
    if argv[0] == 'compile':
        with open(argv[1], encoding='utf-8') as fh:
            data = write(from_typed_xml(fh.read()))
        parse(data)
        with open(argv[2], 'wb') as fh:
            fh.write(data)
        return 0
    bad = 0
    for p in argv[1:]:
        with open(p, 'rb') as fh:
            b = fh.read()
        try:
            d = parse(b)
            ok = write(d) == b and write(from_typed_xml(to_typed_xml(d))) == b
        except RbfError as e:
            ok = False
            print('%s: %s' % (p, e))
        if not ok:
            print('%s: differs' % p)
        bad += not ok
    print('files=%d identical=%d different=%d' % (len(argv) - 1, len(argv) - 1 - bad, bad))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
