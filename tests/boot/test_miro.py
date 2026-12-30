# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host checks for the temporary console image and the Darwin loader's live FDT guard."""
import ctypes
import os
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
BOARD = ROOT / 'boards/miro'


class MiroConsole(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.work = Path(tmp.name)
        env = patch.dict(os.environ, BOARD_DIR=str(BOARD))
        env.start()
        cls.addClassCleanup(env.stop)
        cls.kc = runpy.run_path(str(ROOT / 'tools/boot-build-kc.py'))
        so = cls.work / 'fdt.so'
        subprocess.run(['clang', '-Wall', '-Wextra', '-Werror', '-fPIC', '-shared', '-nostdlib',
                        str(ROOT / 'boot/darwin/ErhaiMemoryFdt.c'), '-o', so], check=True)
        cls.check = ctypes.CDLL(str(so)).em_check_console
        cls.check.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_uint, ctypes.c_uint64, ctypes.c_uint]

    def accepts(self, tree):
        return self.check(tree, len(tree), 3, 0xa3500000, 0x200000)

    def test_live_guard(self):
        # Stock Xiaomi FDT names the node ramoops-region, without a unit address.
        source = self.kc['board_dts']().replace('ramoops@a3500000', 'ramoops-region')
        for before, after in [('', ''), ('<3 0>', '<4 0>'), ('<3 0>', '<3 1>'),
                              ('0xa3500000', '0xa3600000'), ('console-size', 'ignored'),
                              ('console-size', 'record-size = <4096>; console-size'),
                              ('compatible = "ramoops";', 'compatible = "ramoops"; status = "disabled";'),
                              ('0x9b09c000', '0xa3501000'),
                              ('/dts-v1/;', '/dts-v1/;\n/memreserve/ 0xa3500000 0x1000;')]:
            with self.subTest(after=after):
                self.assertIn(before, source)
                blob = subprocess.run(['dtc', '-q', '-i', ROOT / 'boot/adt/dts', '-O', 'dtb'],
                                      input=source.replace(before, after, 1).encode(), check=True, stdout=subprocess.PIPE).stdout
                self.assertEqual(self.accepts(blob), int(not before))
                self.assertFalse(self.accepts(blob[:-1]))

    def test_console_chain(self):
        path = self.work / 'miro.img'
        subprocess.run([sys.executable, ROOT / 'tools/boot-build-diagnostics.py',
                        '--console-probe', '--output', path], check=True)
        hook = runpy.run_path(str(ROOT / 'tools/boot-hook.py'))
        kernel = hook['read_android_v4'](path.read_bytes())['kernel']
        self.assertIn(b'MIRO:', kernel)
        self.assertNotIn(b'UEFI SHIM', kernel)
        self.assertEqual(len(kernel), int.from_bytes(kernel[16:24], 'little'))
        self.assertEqual(self.kc['BASE_ARGS'], '-v pstore-console=0xA3500000 pstore-console-size=0x200000')
        self.assertTrue(self.accepts(self.kc['board_dtb'](self.work, self.work / 'miro.dtb').read_bytes()))
        shim = self.kc['loader_shim'](self.work, 0x2a8000, 0)
        self.assertIn(b'UEFI SHIM', shim)
        self.assertIn(b'xiaomi,miboard-id', shim)


if __name__ == '__main__':
    unittest.main()
