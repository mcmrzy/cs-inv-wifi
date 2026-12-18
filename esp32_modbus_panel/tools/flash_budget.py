"""Measure an ESP-IDF build's OTA reserve and optionally compare archive sizes.

    python tools/flash_budget.py build_bms_gateway_release --min-free-kib 120
    python tools/flash_budget.py build_full --json > before.json
    python tools/flash_budget.py build_full --baseline before.json

Uses only local build outputs. Exit 1 means the reserve was missed, 2 invalid input.
"""
import argparse
from collections import Counter
import json
from pathlib import Path
import re
import struct


def ota_slot_size(raw):
    slots = {}
    for pos in range(0, len(raw) - 31, 32):
        magic, kind, sub, start, size = struct.unpack_from('<HBBII', raw, pos)
        if magic != 0x50AA:
            break
        if kind == 0 and 0x10 <= sub <= 0x1F:
            if sub in slots:
                raise ValueError('duplicate OTA slot')
            slots[sub] = (start, size)
    if slots != {0x10: (0x20000, 0x1A0000), 0x11: (0x1C0000, 0x1A0000)}:
        raise ValueError('expected the two original 4 MB panel OTA slots')
    return slots[0x10][1]


def archives(path):
    """Count mapped object bytes, excluding BSS, discarded sections and padding."""
    totals = Counter()
    if not path.exists():
        return {}
    entry = re.compile(r'^\s+(?:\.\S+\s+)?0x[\da-f]+\s+(0x[\da-f]+)\s+(.+?\.a)\(')
    include = False
    merge_key = re.compile(r'\.(str\d+\.\d+|cst\d+)$')
    pools = set()
    section = ''
    last = None
    with path.open(encoding='utf-8', errors='replace') as lines:
        for line in lines:
            if line.startswith('.'):
                pools.clear()
                section = ''
                include = line.split()[0] in {
                    '.iram0.text', '.iram0.data', '.dram0.data', '.flash.text',
                    '.flash.rodata', '.flash.appdesc', '.flash.tdata', '.rtc.text', '.rtc.data'
                }
            if not include:
                continue
            # GNU ld charges the whole merged literal pool to its first object.
            # Later entries for the same pool show unmerged sizes and overlap.
            if last and '(size before relaxing)' in line:
                name, size, key = last
                pools.add(key)
                totals[name] -= size
                totals['[merged constants]'] += size
            last = None
            if line.startswith(' .'):
                section = line.split()[0]
            if m := entry.match(line):
                key = merge_key.search(section)
                if key and key[1] in pools:
                    continue
                name = m[2].replace('\\', '/').split('/')[-1]
                size = int(m[1], 16)
                totals[name] += size
                if key:
                    last = name, size, key[1]
    return {name: size for name, size in totals.most_common() if size}


def display_layout(path):
    """Check the final ESP32-C3 placement, not just the C declarations."""
    text = path.read_text(encoding='utf-8', errors='replace')
    area = re.search(r'^\.dram0\.bss\s+(0x[\da-f]+)\s+(0x[\da-f]+)', text, re.M)
    strips = re.findall(r'^ \.bss\.s_strip_pixels\s+(0x[\da-f]+)\s+(0x[\da-f]+)'
                        r'\s+\S*libmain\.a\(direct_panel\.c\.obj\)', text, re.M)
    if not area or len(strips) != 1:
        raise ValueError('expected one LCD strip in internal BSS')
    base, span = (int(n, 16) for n in area.groups())
    start, size = (int(n, 16) for n in strips[0])
    # SOC_DMA_LOW/HIGH from the ESP32-C3 soc.h, end is exclusive.
    if (size != 320 * 8 * 2 or start % 4 or start < max(base, 0x3fc80000)
            or start + size > min(base + span, 0x3fce0000)):
        raise ValueError('unexpected LCD strip size, alignment or DMA range')
    blobs = re.findall(r'^ \.rodata\.(body|small|large24|headline)_blob\s+'
                       r'0x[\da-f]+\s+(0x[\da-f]+)\s+\S*libmain\.a\(panel_fonts\.c\.obj\)',
                       text, re.M)
    if (len(blobs) != 4 or {name for name, _ in blobs} != {'body', 'small', 'large24', 'headline'}
            or any(int(n, 16) == 0 for _, n in blobs)):
        raise ValueError('expected all four panel font bitmap streams')
    return {'lcd_strip_address': start, 'lcd_strip_bss_bytes': size,
            'glyph_stream_bytes': sum(int(n, 16) for _, n in blobs)}


def measure(build, baseline, reserve, check_display=False):
    args = json.loads((build / 'flasher_args.json').read_text(encoding='utf-8-sig'))
    slot = ota_slot_size((build / args['partition-table']['file']).read_bytes())
    app = build / args['app']['file']
    image = app.read_bytes()
    if len(image) < 80 or image[0] != 0xE9:
        raise ValueError('expected an ESP application image')
    free = slot - len(image)
    current = archives(app.with_suffix('.map'))
    result = {
        'version': image[48:80].split(b'\0')[0].decode('ascii'),
        'slot_bytes': slot, 'app_bytes': len(image), 'free_bytes': free,
        'minimum_bytes': reserve, 'pass': free >= reserve, 'archive_bytes': current,
    }
    if check_display:
        result.update(display_layout(app.with_suffix('.map')))
    if baseline:
        before = json.loads(baseline.read_text(encoding='utf-8-sig'))
        old = before['archive_bytes']
        result['app_delta_bytes'] = len(image) - before['app_bytes']
        if old and current:
            result['archive_delta_bytes'] = {
                name: current.get(name, 0) - old.get(name, 0)
                for name in sorted(old.keys() | current.keys())
            }
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('build', type=Path)
    parser.add_argument('--min-free-kib', type=int, default=120,
                        help='required headroom in KiB, default 120 for release profiles')
    parser.add_argument('--baseline', type=Path, help='previous --json report')
    parser.add_argument('--check-display', action='store_true',
                        help='verify LCD DMA placement in the ESP32-C3 map and report bitmap bytes')
    parser.add_argument('--json', action='store_true')
    args = parser.parse_args()
    if args.min_free_kib < 0:
        parser.error('minimum reserve must be non-negative')
    try:
        data = measure(args.build, args.baseline, 1024 * args.min_free_kib, args.check_display)
    except (OSError, KeyError, TypeError, ValueError, AttributeError) as exc:
        parser.error(str(exc))
    if args.json:
        print(json.dumps(data, indent=2))
    else:
        verdict = 'PASS' if data['pass'] else 'FAIL'
        print(f"{verdict} {data['version']} {data['app_bytes']} B, "
              f"free {data['free_bytes'] / 1024:.2f} KiB, minimum {args.min_free_kib} KiB")
        if args.check_display:
            print(f"LCD BSS {data['lcd_strip_bss_bytes']} B at {data['lcd_strip_address']:#x}, "
                  f"font streams {data['glyph_stream_bytes']} B")
        if args.baseline:
            print(f"App delta {data['app_delta_bytes']:+d} B")
        deltas = data.get('archive_delta_bytes', {})
        for name, size in list(data['archive_bytes'].items())[:12]:
            delta = f' ({deltas[name]:+d})' if deltas else ''
            print(f'{size:8d} B  {name}{delta}')
    return 0 if data['pass'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
