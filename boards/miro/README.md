<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Redmi K80 Pro (miro) · 启动日志实验

支持临时日志探针、内核、固件和启动帧缓冲接管实验。此板型没有安装布局，不要使用一加平板的安装器、分区表，也不要把这些镜像写进 `boot_a`。

## 先测重启后能否取回日志

在仓库根目录运行，依赖 Python 3.11+、Clang、LLD、llvm-nm、llvm-objcopy 和 dtc。

```sh
export BOARD_DIR="$PWD/boards/miro"
python3 tests/boot/test_miro.py
python3 tools/boot-build-diagnostics.py --console-probe --output ../miro-console.img
```

先备份需要保留的旧崩溃日志。探针会替换 ramoops 控制台记录的开头。仅在已解锁、允许临时启动的 K80 Pro 上测试，先核对 `fastboot getvar product` 为 `miro`。

```sh
fastboot boot ../miro-console.img
```

镜像使用 v4 头，直接读取 ABL 传入的设备树。核对机型、日志地址、大小和其他保留区后写一行标记，再请求重启。校验失败也会请求重启，跳过写入。不操作分区、屏幕或触摸。若设备拒绝临时启动，记录 fastboot 的输出即可。

回到 Android 后尽快读取上一次启动的控制台。以下示例需要已有 root 权限。

```sh
adb shell su -c 'ls -l /sys/fs/pstore'
adb exec-out su -c 'cat /sys/fs/pstore/console-ramoops-0' > miro-console.txt
grep -a 'MIRO:' miro-console.txt
```

看到 `MIRO: ABL FDT and ramoops console verified (pre-XNU)` 表示这条记录跨重启保留下来了。没有记录时，先确认系统是否已经搬走 pstore，再保留本机合并后的设备树供本地核对。

```sh
adb exec-out su -c 'cat /sys/firmware/fdt' > miro-live.dtb
fdtget -tx miro-live.dtb / xiaomi,miboard-id
fdtget -l miro-live.dtb /reserved-memory
```

原厂树可能包含设备标识，公开日志前请脱敏。镜像不含 XNU。小米在同一内存区域声明了两个 pmsg 客户端，重启后能否保留标记仍需实机验证。

## XNU 临时启动镜像

按 [源码构建](../../docs/BUILD.md) 准备 SDK、KDK 和容器环境。输出与输入目录都放在仓库外。

```sh
python3 tools/build --board-dir boards/miro boot --inputs ../inputs --output ../miro-build
```

`boot` 依次编译 XNU、链接内核集合、编译板级 UEFI 固件，再用 `tools/boot-build-kc.py` 打包成 Android v4 启动镜像 `../miro-build/boot.img`。miro 链接 `ARMPlatformStandIn`、`Sm8750Gpu`、`Sm8750Thermal`、`NativeUfs`、`NativeRamBlock`、`NativeGopDisplay`、`SoftwareAES` 和 `ErhaiBootMailbox`，通过启动帧缓冲显示，不接管 DSI、背光或电源。板级数据（Wi‑Fi 引脚与电源轨、按键、面板分辨率、手电筒 SPMI 地址、`SecParti.cfg`）来自真机 `vendor_boot_a.img` 的合并设备树和原厂 `uefi_a.img`，见 `board.toml` 的注释。

在已解锁、允许临时启动的 K80 Pro 上：

```sh
fastboot getvar product
fastboot boot ../miro-build/boot.img
```

镜像不带 AVB 尾部，不写任何分区。原厂 O11U 42 02 0a 和 0b 的 UEFI 配置均为 1440×3200、120 Hz、命令模式自动刷新。固件假定原厂引导器会继续从开机帧缓冲读图，按每行 5760 字节向 XNU 传递 32 位像素。原厂引导器实际行长和面板持续刷新仍需实测。加载器会清屏，黑屏时也应检查启动记录。

控制台写入 `ramoops` 区域 `0xa3500000` 的前 2 MiB。临时启动时日志显示在屏幕上；Android 的 `pstore` 只保留 `pmsg-ramoops-0` 或为空，暂时取不到 `console-ramoops-0`。实机已看到 `UEFI SHIM` 之后的 XNU 内核日志：`Darwin Kernel Version`、`NativeGopDisplay: started, display 1440x3200 at 120 Hz`、`NativeRamBlock: RAM window ... DRAM total 12288 MiB` 和 `Sm8750Thermal` 的温区读数。没有 Data seed 时内核停在这里，等 `erhai-reset-after=300` 到期后由 PSCI 复位回 Android；还没有系统盘、桌面和安装布局。

## 面板交接

`dtbo.img` 中两种面板的复位脚均为 GPIO98，高 11 ms、低 1 ms、再高 11 ms。供电依次是 L2G、GPIO120 和 L13B，每路开启后等待 10 ms。UEFI 面板 XML 另有开机顺序，不能和 Android 的时序混用。当前加载器只读复位脚，日志中查找 `GPIO98`、`NativeGopDisplay`、`boot framebuffer`。镜像不发送面板初始化或切换刷新率命令。

## 地址来源

[小米 MiCode 设备树](https://github.com/MiCode/kernel_devicetree/tree/8f4ce6c78e586d82d5459691012aa20ec072af40/qcom) 的 miro-sm8750-overlay.dts 给出板号，miro-sm8750.dtsi 给出虚拟机保留区，sun.dtsi 的 ramoops_mem 从 0xa3500000 开始，前 2 MiB 为控制台，后 2 MiB 为 pmsg。miro.dts 只供生成 Apple 设备树，不能替换手机的 Android DTB。
