<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->

PM8550 四路手电：通道与总额定电流由板级 `board.toml` 的 `[adt.chosen.erhai-torch]`（`channel-mask`、`max-milliamps`）给出，默认关闭；开启默认用满该灯组的额定电流（一加平板 2 Pro 为两组 `<1 4>`、`<2 3>` 各 500 mA，共 1000 mA）。保留 PMIC 温控、故障关断和每次写后读回。`sm8750-torch=2` 启用控制服务，CLI 支持 `on [mA [seconds]]`、`off`、`toggle`、`status`。默认无自动关灯计时。板级参数由 `/chosen/erhai-torch` 提供。
