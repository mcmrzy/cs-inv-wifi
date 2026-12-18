"""Run with Python only, without ESP-IDF or a connected panel."""
from pathlib import Path
import json
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


sys.path.insert(0, str(ROOT / 'tools'))
from flash_budget import display_layout


class FlashBudget(unittest.TestCase):
    def test_display_placement(self):
        layout = (
            '.dram0.bss 0x3fc90000 0x20000\n'
            ' .bss.s_strip_pixels\n  0x3fc934cc 0x1400 esp-idf/main/libmain.a(direct_panel.c.obj)\n'
            '.flash.rodata 0x3c130160 0x40000\n'
        ) + ''.join(f' .rodata.{name}_blob\n  0x3c140000 0x100 esp-idf/main/libmain.a(panel_fonts.c.obj)\n'
                    for name in ('body', 'small', 'large24', 'headline'))
        (ROOT / 'tmp').mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / 'tmp') as directory:
            path = Path(directory) / 'test.map'
            path.write_text(layout, encoding='utf-8')
            report = display_layout(path)
            self.assertEqual(report['glyph_stream_bytes'], 1024)
            self.assertEqual(report['lcd_strip_bss_bytes'], 5120)
            for old, new in (('.bss.s_strip_pixels', '.dram1.s_strip_pixels'),
                             ('0x1400 ', '0x1404 '), ('0x3fc934cc', '0x3fc934ce'),
                             ('0x3fc934cc', '0x3fcaeff0'), ('0x3fc934cc', '0x3fc80000'),
                             ('0x3fc934cc', '0x3fce0000'), ('body_blob', 'body_removed'),
                             ('body_blob', 'small_blob')):
                path.write_text(layout.replace(old, new), encoding='utf-8')
                with self.subTest(new=new), self.assertRaises(ValueError):
                    display_layout(path)

    def test_network_profile(self):
        defaults = (ROOT / 'full/sdkconfig.defaults').read_text(encoding='utf-8').splitlines()
        for feature in ('MQTT_TRANSPORT_WEBSOCKET', 'BT_CTRL_BLE_SCAN', 'BT_CTRL_DTM_ENABLE',
                        'LWIP_DHCPS', 'MBEDTLS_ERROR_STRINGS'):
            self.assertIn(f'# CONFIG_{feature} is not set', defaults)
        for feature in ('BOOTLOADER_APP_ROLLBACK_ENABLE', 'MBEDTLS_CERTIFICATE_BUNDLE',
                        'BT_NIMBLE_SECURITY_ENABLE', 'BT_NIMBLE_NVS_PERSIST', 'LOG_DEFAULT_LEVEL_WARN'):
            self.assertIn(f'CONFIG_{feature}=y', defaults)

    def test_image_budget(self):
        (ROOT / 'tmp').mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / 'tmp') as directory:
            build = Path(directory)
            args = {'app': {'file': 'firmware.bin'}, 'partition-table': {'file': 'part.bin'}}
            (build / 'flasher_args.json').write_text(json.dumps(args), encoding='utf-8')
            image = build / 'firmware.bin'
            image.with_suffix('.map').write_text(
                '.flash.rodata   0x3c130160    0x5395c\n'
                ' .rodata.tag.str1.4\n'
                '                0x3c130160    0x180 esp-idf/app/libapp.a(app.obj)\n'
                '                        0xee (size before relaxing)\n'
                ' .rodata.id.str1.4 0x3c1302e0 0x72 esp-idf/main/libmain.a(main.obj)\n'
                ' .rodata.coeff 0x3c1302e0 0x20 esp-idf/main/libmain.a(main.obj)\n'
                '.dram0.bss    0x3fc93f60    0x1a3b8\n'
                ' .bss.block   0x3fc93f60   0x100 esp-idf/main/libmain.a(main.obj)\n',
                encoding='utf-8')
            table = build / 'part.bin'
            table.write_bytes(b''.join(struct.pack('<HBBII16sI', 0x50aa, 0, 16 + i,
                              offset, 0x1a0000, f'ota_{i}'.encode(), 0)
                              for i, offset in enumerate((0x20000, 0x1c0000))))
            cmd = [sys.executable, str(ROOT / 'tools/flash_budget.py'), str(build),
                   '--min-free-kib', '120', '--json']
            limit = 0x1a0000 - 120 * 1024
            image.write_bytes(b'\xe9' + bytes(limit - 1))
            result = subprocess.run(cmd, text=True, capture_output=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(json.loads(result.stdout)['free_bytes'], 120 * 1024)
            self.assertEqual(json.loads(result.stdout)['archive_bytes'],
                             {'[merged constants]': 0x180, 'libmain.a': 0x20})
            data = json.loads(result.stdout)
            self.assertEqual(data['minimum_bytes'], 120 * 1024)
            image.write_bytes(b'\xe9' + bytes(limit))
            self.assertEqual(subprocess.run(cmd[:3], capture_output=True).returncode, 1)
            self.assertEqual(subprocess.run(cmd, capture_output=True).returncode, 1)
            table.write_bytes(table.read_bytes()[:32])
            self.assertEqual(subprocess.run(cmd, capture_output=True).returncode, 2)


if __name__ == '__main__':
    unittest.main()
