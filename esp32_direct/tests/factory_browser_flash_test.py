import unittest
from types import SimpleNamespace

from factory_web_serial import flash_plan


class BrowserFlashTests(unittest.TestCase):
    def test_update_does_not_include_settings_or_identity_partitions(self):
        image = SimpleNamespace(images=None, app=b'\xe9image', partitions=b'layout')
        plan, segments = flash_plan(image, first_install=False)
        self.assertEqual([segment['address'] for segment in plan['segments']], [0x20000, 0x10000])
        self.assertEqual(segments, [image.app, b'\xff' * 0x2000])
        self.assertEqual(plan['layout_size'], len(image.partitions))
        self.assertFalse(plan['first_install'])

    def test_complete_image_exposes_only_declared_firmware_segments(self):
        images = {'bootloader.bin': b'boot', 'partition-table.bin': b'table',
                  'app.bin': b'app', 'ota_data_initial.bin': b'ota'}
        plan, segments = flash_plan(SimpleNamespace(images=images), first_install=True)
        self.assertEqual([segment['address'] for segment in plan['segments']], [0, 0x8000, 0x20000, 0x10000])
        self.assertEqual(segments, list(images.values()))
        self.assertTrue(plan['first_install'])
