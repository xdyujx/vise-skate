"""Tests for applying and undoing camera edits using temporary files."""
import json
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools' / 'skate3'))
from _camera_profile import update


class CameraProfileTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.path = Path(directory.name) / 'test.json'
        self.original = b'{ "version": 1, "other": true }\n'
        self.path.write_bytes(self.original)

    def apply(self, key, **options):
        return update(self.path, key, lambda db: db.update({key: 1}), **options)

    def test_check_repeat_and_undo(self):
        self.apply('first', check=True)
        self.assertEqual(list(self.path.parent.iterdir()), [self.path])
        self.assertEqual(self.path.read_bytes(), self.original)
        self.apply('first')
        self.apply('first')
        self.apply('second')
        self.assertTrue(json.loads(self.path.read_bytes())['other'])
        with self.assertRaises(ValueError):
            self.apply('first', restore=True)
        self.apply('second', restore=True)
        self.apply('first', restore=True)
        self.assertEqual(self.path.read_bytes(), self.original)

    def test_keep_later_edits(self):
        self.apply('first')
        edited = b'{"version": 1, "first": 1, "other": false}'
        self.path.write_bytes(edited)
        with self.assertRaises(ValueError):
            self.apply('first', restore=True)
        self.assertEqual(self.path.read_bytes(), edited)


if __name__ == '__main__':
    unittest.main()
