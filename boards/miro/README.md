<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Redmi K80 Pro (miro) · 启动日志实验

只支持临时日志探针、板级设备树和内核构建入口。此板型没有安装布局。不要使用一加平板的安装器、FD 或分区表。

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

## XNU 日志路径

按 [源码构建](../../docs/BUILD.md) 准备 SDK、KDK 和容器环境。输出与输入目录都放在仓库外。

```sh
python3 tools/build --board-dir boards/miro kernel --inputs ../inputs --output ../miro-build
```

仅有内核 Mach-O 还缺内核集合和适用于本机的固件。已有验证过的机型 FD 和 KC 时，打包入口为

```sh
BOARD_DIR="$PWD/boards/miro" python3 tools/boot-build-kc.py --kc ../kernelcollection.bin --fd ../miro.fd --output ../miro-boot.img
```

打包器省略平板的 GOP 节点和面板 GPIO 读取。FD 的链接地址沿用仓库固件约定，实际内存映射、显示保留区、UEFI 和 XNU 交接尚未在此机验证。DarwinBoot XNU entry 是跳转前的最后一条引导日志。之后出现的 Darwin Kernel Version 等内核输出才能证明 XNU 已经执行。XNU 使用仓库现有的早期控制台补丁，启动参数见 tools/boot-build-kc.py 的 BASE_ARGS。

## 地址来源

[小米 MiCode 设备树](https://github.com/MiCode/kernel_devicetree/tree/8f4ce6c78e586d82d5459691012aa20ec072af40/qcom) 的 miro-sm8750-overlay.dts 给出板号，miro-sm8750.dtsi 给出虚拟机保留区，sun.dtsi 的 ramoops_mem 从 0xa3500000 开始，前 2 MiB 为控制台，后 2 MiB 为 pmsg。miro.dts 只供生成 Apple 设备树，不能替换手机的 Android DTB。
