# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 yzddmr6
# Origin: tools/installer/layout.py, whose partition names and GPT type GUIDs these are.
"""The fixed partition names and GPT type GUIDs of the installed system.

Shared by the installer layout and the firmware build: a board without an installer layout still
names the ESP it boots from and the Linux root partition the firmware menu looks for.
"""
APFS = '7C3457EF-0000-11AA-AA11-00306543ECAC'
EFI = 'C12A7328-F81F-11D2-BA4B-00A0C93EC93B'
LINUX = '0FC63DAF-8483-4772-8E79-3D69D8477DE4'
ANDROID = '1B81E7E6-F50D-419B-A739-2AEEF8DA3335'
# Project-defined fixed GPT type GUID for the dedicated macOS NVRAM partition (RFC 4122 v4).
NVRAM = '7E0056A9-C6BC-4A77-BDBA-D5535F1C827B'
ESP_NAME = 'macos_esp'
NVRAM_NAME = 'macos_nvram'
LINUX_ROOTFS_NAME = 'linux_rootfs'
MACOS_NAME = 'macos'
# The boot partitions of slot A an installation backs up and restores, and the bootloader's, which are only kept beside them.
TRIPLET = ('boot_a', 'init_boot_a', 'vendor_boot_a')
BOOTLOADER = ('abl_a', 'abl_b', 'engineering_cdt_a', 'engineering_cdt_b')
