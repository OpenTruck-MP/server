"""The messages of ot.menu (shared/menu_page.h, docs/18 "Menus") for the tests: reads pages, writes events."""
import struct

SHOW, HIDE, OPEN, EVENT = 1, 2, 3, 4
TEXT, BUTTON, INPUT, NUMBER, SELECT, TOGGLE, LIST, LINE = range(8)
PART = struct.Struct('<HHB')


def s(text):
    b = text if isinstance(text, bytes) else text.encode()
    return struct.pack('<H', len(b)) + b


class Reader:
    def __init__(self, data):
        self.d, self.at = data, 0

    def num(self, fmt):
        v = struct.unpack_from('<' + fmt, self.d, self.at)[0]
        self.at += struct.calcsize('<' + fmt)
        return v

    def text(self):
        size = self.num('H')
        self.at += size
        assert self.at <= len(self.d)
        return self.d[self.at - size:self.at].decode()


def read_page(r):
    page = {'title': r.text(), 'reset': r.num('B'), 'items': []}
    for _ in range(r.num('H')):
        i = {'type': r.num('B'), 'flags': r.num('B'), 'style': r.num('B'), 'id': r.text(), 'text': r.text()}
        if i['type'] in (INPUT, SELECT):
            i['value'] = r.text()
        if i['type'] in (INPUT, SELECT, LIST):
            i['hint'] = r.text()
        if i['type'] == INPUT:
            i['max'] = r.num('H')
        if i['type'] in (NUMBER, TOGGLE):
            i['value'] = r.num('d')
        if i['type'] == NUMBER:
            i['range'] = r.num('d'), r.num('d'), r.num('d')
        if i['type'] in (SELECT, LIST):
            i['options'] = [(r.text(), r.text()) + ((r.text(), r.text(), r.num('B')) if i['type'] == LIST else ()) for _ in range(r.num('H'))]
        page['items'].append(i)
    assert r.at == len(r.d)
    return page


def event(item, row='', fields=(), kind=0):
    return struct.pack('<BIB', EVENT, 1, kind) + s(item) + s(row) + struct.pack('<H', len(fields)) + b''.join(s(k) + s(t) + struct.pack('<d', n) for k, t, n in fields)
