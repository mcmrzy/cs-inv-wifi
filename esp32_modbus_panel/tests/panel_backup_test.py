"""Exercise API 3 with a simulated USB peer. Never open a port."""
import json
import struct
import sys
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import panel_backup as backup


class Panel:
    def __init__(self):
        self.board = dict(model="CS-MB-PANEL", saved_sn="AB12345678901234",
                          runtime_sn="AB12345678901234", mac="02:01:02:03:04:05",
                          boot_session=15, identity_pending_reboot=False,
                          inverter=dict(online=True, live_profile=7, active_model="3KU",
                                        candidate="3KU", id38=18, id39=80, address=1))
        self.live = dict(product="CS-MB-PANEL", candidate="3KU", model="3KU", id38=18,
                         id39=80, station=1, firmware="0.6.15-modbus-unified",
                         online=True, context=42, settings_api=3,
                         settings_registers="412541314123411e41064124412a")
        self.previous = {0x4125: 1, 0x4131: 0, 0x412a: 1}
        self.writes = []
        self.receipt = 5
        self.retry = set()
        self.option = "3"
        self.before_read = None

    def request(self, cmd, payload=b"", timeout=None):
        if cmd == 1:
            return self.board
        if cmd == 16:
            return self.live
        context = self.live["context"]
        if cmd in self.retry:
            self.retry.remove(cmd)
            raise backup.factory.FirmwareError(dict(context=context, result={17:"READING",19:"PENDING"}[cmd]))
        if cmd == 17:
            address, = struct.unpack("<H", payload)
            if self.before_read:
                self.before_read()
            return dict(context=context, value=self.previous[address], editable=True, option_bits=self.option)
        if cmd == 18:
            address, target, previous, generation = struct.unpack("<HHHI", payload)
            assert previous == self.previous[address] and generation == context
            self.writes.append(address)
            self.previous[address] = target
            return dict(context=context, sequence=27)
        assert cmd == 19 and payload == struct.pack("<I", 27)
        if self.receipt == "timeout":
            raise TimeoutError()
        return dict(context=context, state=self.receipt, exception=0, value=self.previous[self.writes[-1]])


class BackupTests(unittest.TestCase):
    def setUp(self):
        self.p = Panel()
        self.p.retry.add(17)
        with patch("time.sleep"):
            self.data = json.loads(json.dumps(backup.capture(self.p)))
        self.p.previous.update({0x4125: 0, 0x4131: 1, 0x412a: 0})
        self.p.live["context"] = 123
        self.p.board["boot_session"] = 16

    def test_preview_only(self):
        self.assertEqual(self.data["settings"], {"4125":1, "4131":0, "412a":1})
        preview = backup.restore(self.p, self.data)
        self.assertEqual(len(preview), 3)
        self.assertFalse(self.p.writes)

    def test_confirm_and_recheck(self):
        self.p.retry.add(19)
        with patch("time.sleep"):
            backup.restore(self.p, self.data, self.p.board["runtime_sn"])
        self.assertEqual(self.p.writes, [0x4125, 0x4131])
        self.assertEqual(self.p.previous[0x412a], 0)
        backup.restore(self.p, self.data, self.p.board["runtime_sn"])
        self.assertEqual(len(self.p.writes), 2)

    def test_refuse_untrusted_data(self):
        for name, value in (("4124", 0), ("4123", 1), ("411e", 4), ("4106", 4),
                            ("4125", True), ("4131", 2), ("4125", -1)):
            changed = {**self.data, "settings": {**self.data["settings"], name: value}}
            with self.assertRaises(ValueError):
                backup.restore(self.p, changed, self.p.board["runtime_sn"])
        self.assertFalse(self.p.writes)

    def test_identity(self):
        for obj, key, bad in [(self.p.board, "identity_pending_reboot", True),
                              (self.p.board, "mac", "08:00:00:00:00:00"),
                              (self.p.board, "runtime_sn", "CD12345678901234"),
                              (self.p.board["inverter"], "live_profile", 0),
                              (self.p.live, "id39", None), (self.p.live, "online", False),
                              (self.p.live, "candidate", "2KU"), (self.p.live, "model", "6KU"),
                              (self.p.live, "settings_registers", "4125")]:
            with patch.dict(obj, {key:bad}), self.assertRaises(ValueError):
                backup.restore(self.p, self.data, self.p.board["runtime_sn"])
        with self.assertRaises(ValueError):
            backup.restore(self.p, self.data, "CD12345678901234")
        self.assertFalse(self.p.writes)

    def test_context_or_boot_changed(self):
        for obj, key in [(self.p.board, "boot_session"), (self.p.live, "context")]:
            self.p.before_read = lambda: obj.update({key:obj[key] + 1})
            with self.assertRaises(ValueError):
                backup.restore(self.p, self.data, self.p.board["runtime_sn"])
        self.assertFalse(self.p.writes)

    def test_refuse_disallowed(self):
        self.p.option = "1"
        with self.assertRaises(ValueError):
            backup.restore(self.p, self.data, self.p.board["runtime_sn"])
        self.assertFalse(self.p.writes)

    def test_no_replay_or_follow_up_if_unconfirmed(self):
        for state in (4, 6, 7, 8, "timeout"):
            self.p.receipt = state
            self.p.previous[0x4125] = 0
            self.p.writes.clear()
            with self.assertRaises((ValueError, TimeoutError)):
                backup.restore(self.p, self.data, self.p.board["runtime_sn"])
            self.assertEqual(self.p.writes, [0x4125])


if __name__ == "__main__":
    unittest.main()
