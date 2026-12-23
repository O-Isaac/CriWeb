import struct, sys

TYPES = {0:('u8',1),1:('s8',1),2:('u16',2),3:('s16',2),4:('u32',4),5:('s32',4),6:('u64',8),7:('s64',8),8:('f32',4),9:('f64',8),10:('str',4),11:('vld',8),12:('guid',16)}

def parse_utf(d, off):
    assert d[off:off+4] == b'@UTF', (off, d[off:off+4])
    table_size = struct.unpack('>I', d[off+4:off+8])[0] + 8
    version = struct.unpack('>H', d[off+8:off+10])[0]
    rows_off = struct.unpack('>H', d[off+10:off+12])[0] + 8
    str_off = struct.unpack('>I', d[off+12:off+16])[0] + 8
    data_off = struct.unpack('>I', d[off+16:off+20])[0] + 8
    name_off = struct.unpack('>I', d[off+20:off+24])[0]
    ncols = struct.unpack('>H', d[off+24:off+26])[0]
    row_w = struct.unpack('>H', d[off+26:off+28])[0]
    nrows = struct.unpack('>I', d[off+28:off+32])[0]
    base = off

    def string_at(so):
        p = base + str_off + so
        e = d.index(b'\0', p)
        return d[p:e].decode('utf-8', 'replace')

    name = string_at(name_off)

    # schema
    schema_abs = off + 32
    schema_end = off + rows_off
    pos = schema_abs
    cols = []
    col_off = 0
    for i in range(ncols):
        info = d[pos]; pos += 1
        flag = info & 0xF0
        typ = info & 0x0F
        noff = struct.unpack('>I', d[pos:pos+4])[0]; pos += 4
        cname = string_at(noff)
        tname, tsize = TYPES[typ]
        default = None
        if flag & 0x20:
            default = d[pos:pos+tsize]; pos += tsize
        row_off = None
        if flag & 0x40:
            row_off = col_off
            col_off += tsize
        cols.append(dict(name=cname, typ=typ, tname=tname, flag=flag, default=default, row_off=row_off))

    rows = []
    for r in range(nrows):
        row = {}
        rp = off + rows_off + r * row_w
        for c in cols:
            if c['row_off'] is None:
                val = c['default']
            else:
                p = rp + c['row_off']
                t = c['typ']
                if t in (0,): val = d[p]
                elif t == 1: val = struct.unpack('>b', d[p:p+1])[0]
                elif t == 2: val = struct.unpack('>H', d[p:p+2])[0]
                elif t == 3: val = struct.unpack('>h', d[p:p+2])[0]
                elif t == 4: val = struct.unpack('>I', d[p:p+4])[0]
                elif t == 5: val = struct.unpack('>i', d[p:p+4])[0]
                elif t == 6: val = struct.unpack('>Q', d[p:p+8])[0]
                elif t == 7: val = struct.unpack('>q', d[p:p+8])[0]
                elif t == 8: val = struct.unpack('>f', d[p:p+4])[0]
                elif t == 9: val = struct.unpack('>d', d[p:p+8])[0]
                elif t == 10:
                    so = struct.unpack('>I', d[p:p+4])[0]
                    val = string_at(so) if so else ''
                elif t == 11:
                    doff, dsize = struct.unpack('>II', d[p:p+8])
                    val = d[base + data_off + doff: base + data_off + doff + dsize]
                else:
                    val = d[p:p+16]
            row[c['name']] = val
        rows.append(row)
    return dict(name=name, size=table_size, nrows=nrows, cols=[c['name'] for c in cols], rows=rows)

if __name__ == '__main__':
    path = sys.argv[1] if len(sys.argv) > 1 else r'C:\Users\Isaac\Downloads\Audio_BGM_BATTLE.cpk.bytes'
    d = open(path, 'rb').read()
    print('file size', len(d))
    hdr = parse_utf(d, 16)
    print('CPK header name', hdr['name'], 'size', hdr['size'])
    for k, v in hdr['rows'][0].items():
        if isinstance(v, bytes): v = f'<{len(v)} bytes>'
        print(' ', k, '=', v)
    for offset_name, size_name, magic in [('TocOffset','TocSize','TOC '),('ItocOffset','ItocSize','ITOC'),('GtocOffset','GtocSize','GTOC'),('EtocOffset','EtocSize','ETOC')]:
        o = hdr['rows'][0].get(offset_name, 0)
        s = hdr['rows'][0].get(size_name, 0)
        if o and s:
            print(f'--- {magic} at {o} size {s} ---')
            try:
                toc = parse_utf(d, o + 16)
                print('name', toc['name'], 'rows', toc['nrows'], 'cols', toc['cols'])
                for r in toc['rows']:
                    rr = {k: (v if not isinstance(v, bytes) else f'<{len(v)} bytes>') for k, v in r.items()}
                    print(' ', rr)
            except Exception as e:
                print('  parse error', e)
