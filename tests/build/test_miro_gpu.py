# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The miro board's GPU inputs and stock firmware table agree with the shared Sm8750Gpu driver."""
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[2]


def parse_macros(path):
    out = {}
    for line in path.read_text().splitlines():
        match = re.match(r'#define (SM8750_GPU_\w+) (.*)', line)
        if match:
            out[match.group(1)] = match.group(2).split('//')[0].strip()
    return out


class MiroGpu(unittest.TestCase):
    def test_the_inputs_match_the_driver_tables(self):
        hdr = ROOT / 'boards/miro/gpu/ErhaiGpuInputs.h'
        macros = parse_macros(hdr)
        self.assertEqual(macros['SM8750_GPU_IRQ_SMMU_CB_COUNT'], '4u')
        self.assertEqual(macros['SM8750_GPU_GMU_KHZ_COUNT'], '2u')
        self.assertEqual(macros['SM8750_GPU_GMU_VLVL_COUNT'], '2u')
        self.assertEqual(macros['SM8750_GPU_BIN_COUNT'], '6u')
        counts = [int(macros[f'SM8750_GPU_BIN{i}_COUNT'].rstrip('u')) for i in range(6)]
        self.assertTrue(all(count <= 16 for count in counts), counts)
        self.assertLessEqual(int(macros['SM8750_GPU_COMMON_LEVEL_COUNT'].rstrip('u')), counts[0])
        self.assertEqual(macros['SM8750_GPU_SOC_IDS'], '{618u, 639u}')
        self.assertEqual(macros['SM8750_GPU_ZAP_FIRMWARE'], '"qcom/sm8750/miro/gen80000_zap.mbn"')

    def test_the_stock_firmware_table_has_the_board_files(self):
        text = (ROOT / 'boards/miro/gpu/StockFirmware.h').read_text()
        self.assertEqual(len(re.findall(r'\{"gen80000_\w+\.?\w*",', text)), 4)
        for name in ('gen80000_gmu.bin', 'gen80000_sqe.fw', 'gen80000_aqe.fw', 'gen80000_zap.mbn'):
            self.assertIn(f'{{"{name}",', text)


if __name__ == '__main__':
    unittest.main()
