# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host checks for the temporary console image and the Darwin loader's live FDT guard."""
import ctypes
import os
from pathlib import Path
import re
import runpy
import subprocess
import sys
import tempfile
import tomllib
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

    def test_miro_abl_root(self):
        # ABL drops the overlay selector. The model and QCOM board cells survive.
        source = self.kc['board_dts']()
        model = '"Qualcomm Technologies, Inc. Miro based on SM8750"'
        live = source.replace('"Redmi K80 Pro"', model).replace('xiaomi,miboard-id = <3 0>;', 'qcom,board-id = <0x40008 0>;')
        for tree, ok in [(live, True), (live.replace('Miro based', 'Sun based'), False),
                         (live.replace('SM8750"', 'SM8750X"'), False),
                         (live.replace('model =', 'label ='), False),
                         (live.replace('qcom,board-id', 'other-id'), False),
                         (live.replace('<0x40008 0>', '<0x40009 0>'), False),
                         (live.replace('<0x40008 0>', '<0x40008 1>'), False),
                         (live.replace('<0x40008 0>', '<0x40008>'), False),
                         (live.replace('<0x40008 0>', '<0x40008 0 0>'), False),
                         (live.replace('qcom,board-id', 'xiaomi,miboard-id = <4 0>; qcom,board-id'), False),
                         (live.replace('qcom,board-id', 'xiaomi,miboard-id = <3>; qcom,board-id'), False),
                         (live.replace('0xa3500000', '0xa3600000'), False)]:
            with self.subTest(root=tree[:350]):
                blob = subprocess.run(['dtc', '-q', '-i', ROOT / 'boot/adt/dts', '-O', 'dtb'],
                                      input=tree.encode(), check=True, stdout=subprocess.PIPE).stdout
                self.assertEqual(self.accepts(blob), ok)

    def test_splash_handoff(self):
        gop = tomllib.loads((BOARD / 'gop.toml').read_text())['arm-io']['gop-display']
        mode = gop['u32']
        width, height = mode['framebuffer-width'], mode['framebuffer-height']
        stride = mode['framebuffer-stride']
        # DarwinLoader hands XNU the firmware dimensions, which take precedence over the ADT.
        source = (ROOT / 'firmware/erhai/uefi-erhai.patch').read_text()
        dsc = source.split('+++ b/Platforms/OnePlus/erhaiPkg/erhai.dsc\n', 1)[1].split('diff --git ', 1)[0]
        path = self.work / 'erhai.dsc'
        path.write_text(''.join(line[1:] for line in dsc.splitlines(True) if line.startswith('+')))
        subprocess.run(['patch', '--batch', '--fuzz=0', '-s', path], input=(BOARD / 'uefi.patch').read_bytes(), check=True)
        pcd = dict(re.findall(r'PcdFrameBuffer(\w+)\|(\d+)', path.read_text()))
        self.assertEqual((int(pcd['Width']), int(pcd['Height'])), (width, height))
        self.assertEqual(stride * 8, width * int(pcd['ColorDepth']))
        fb = gop['u64']
        start, size = fb['framebuffer-base'], fb['framebuffer-size']
        self.assertLessEqual(height * stride, size)
        memory = runpy.run_path(str(ROOT / 'tools/erhai-memory.py'))
        self.assertIn([start, start + size], memory['board_reserved_regions']()[2])

        header = self.work / 'ErhaiDpuBoard.h'
        subprocess.run([sys.executable, ROOT / 'drivers/soc/display/dpu/board-header.py', BOARD / 'board.toml', header],
                       check=True)
        subprocess.run(['clang++', '-std=c++17', '-fsyntax-only', '-I', self.work, '-x', 'c++', '-'], check=True,
                       input=f"""#include "ErhaiDpuBoard.h"
using namespace sm8750dpu;
static_assert(kPanelWidth == {width} && kPanelHeight == {height} && kSplashStride == {stride});
static_assert(kPanelLinks == 1 && kPanelCommand && kModes[0].hz == 120);
""".encode())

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
        self.assertIn(b'GPIO98 cfg=', shim)
        self.assertIn(b'xiaomi,miboard-id', shim)

    def test_board_rtc_sleep_and_reset_args(self):
        # The RTC and reset-cause boot arguments exist only for a board whose board.toml has these
        # sections; the SDAM bytes they name must stay clear of each other and of the stock cells.
        raw = tomllib.loads((BOARD / 'board.toml').read_text())
        build = runpy.run_path(str(ROOT / 'tools/build'))
        build['boot_arguments'].__globals__['wifi_country'] = lambda output: 'CN'
        args = build['boot_arguments'](Path('/none'), True).split()
        self.assertIn('sm8750-rtc=1', args)
        self.assertIn(f'sm8750-rtc-sdam-offset={raw["rtc"]["sdam_offset"]:#x}', args)
        self.assertIn(f'erhai-reset-cause-sdam={raw["sleep"]["sdam_poll_offset"] + 6:#x}', args)
        self.assertNotIn('erhai-panic-record', ' '.join(args))
        taken = {
            'boot request': (raw['boot']['stage0']['sdam_offset'], 2),
            'boot stage': (raw['boot']['stage0']['sdam_stage_offset'], 2),
            'sleep forensics': (raw['sleep']['sdam_poll_offset'], 8),
            'RTC offset': (raw['rtc']['sdam_offset'], 4),
            'reboot reason': (raw['boot']['menu']['reboot_reason_offset'], 1),
        }
        # Stock sdam@7100 cells (restart@48, wr_thermal-flag@58, alarm-log@76..0x7b, fmd-*@9a/9c/9f/a2).
        # The reboot reason is the restart@48 cell itself, so only the other cells must stay clear.
        stock = {0x58, *range(0x76, 0x7C), 0x9A, 0x9C, 0x9F, 0xA2}
        seen = {}
        for name, (first, count) in taken.items():
            span = set(range(first, first + count))
            self.assertTrue(span <= set(range(0x40, 0x80)), name)
            if name != 'reboot reason':
                self.assertFalse(span & stock, name)
            self.assertFalse(span & set(seen), f'{name} overlaps {seen}')
            for i in span:
                seen[i] = name


if __name__ == '__main__':
    unittest.main()
