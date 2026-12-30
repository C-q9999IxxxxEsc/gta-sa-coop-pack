"""Read-only preflight for an unmodified classic 1.0 US executable, not a runtime mod scan."""
import argparse
import hashlib
from pathlib import Path
import struct

REFERENCE = 'a559aa772fd136379155efa71f00c47aad34bbfeae6196b0fe1047d0645cbd26'
SITES = {
    0x82457C: 'bf 94 00 00',
    0x53E981: 'e8 5a d5 ff ff',
    0x53EBE4: 'e8 77 36 ff ff',
    0x58AA2D: 'e9 1e d6 ff ff',
    0x491483: 'b9 50 f0 96 00',
    0x871180: '90 d6 6a 00',
    0x871838: '90 d6 6a 00',
    0x8713C0: '10 e3 6b 00',
    0x871588: '10 e3 6b 00',
    0x6BC9F3: 'ff 52 60',
    0x6C14EE: 'ff 52 60',
    0x6B4CD4: 'ff 52 60',
    0x6B2A2E: 'd8 8e 94 04 00 00',
}


def verify(data):
    def u32(at):
        return struct.unpack_from('<I', data, at)[0]
    pe = u32(60)
    if data[:2] != b'MZ' or data[pe:pe+4] != b'PE\0\0':
        raise ValueError('Not a PE executable')
    machine, count = struct.unpack_from('<HH', data, pe+4)
    opt = pe + 24
    base = u32(opt+28)
    if (machine, base, u32(opt+16), u32(opt+56)) != (0x14C, 0x400000, 0x424570, 0x1177000):
        raise ValueError('Unexpected machine, base, entry point or image size')
    table = opt + struct.unpack_from('<H', data, pe+20)[0]
    sections = [struct.unpack_from('<III', data, table + 40*i + 12) for i in range(count)]
    for address, pattern in SITES.items():
        expected = bytes.fromhex(pattern)
        for rva, size, offset in sections:
            index = address - base - rva
            if 0 <= index <= size - len(expected):
                if data[offset+index:offset+index+len(expected)] == expected:
                    break
                raise ValueError(f'Unexpected bytes at 0x{address:X}')
        else:
            raise ValueError(f'Unmapped address 0x{address:X}')
    if hashlib.sha256(data).hexdigest() != REFERENCE:
        raise ValueError('Sites match, but not the reference SHA-256. Compatibility unknown.')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('exe', type=Path)
    try:
        verify(parser.parse_args().exe.read_bytes())
    except (ValueError, OSError, struct.error) as error:
        parser.error(str(error))
    print('Reference GTA SA 1.0 US: SHA-256, PE layout and all hook sites match.')
