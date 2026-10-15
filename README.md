# ZenOS

[![CI](https://github.com/antoniovazquezblanco/ZenOS/actions/workflows/build.yml/badge.svg)](https://github.com/antoniovazquezblanco/ZenOS/actions/workflows/build.yml)
[![Latest release](https://img.shields.io/github/v/release/antoniovazquezblanco/ZenOS)](https://github.com/antoniovazquezblanco/ZenOS/releases/latest)
[![License](https://img.shields.io/github/license/antoniovazquezblanco/ZenOS)](LICENSE)

Minimal UEFI application for AMD microcode research.


## Description

This is a minimal UEFI application (OS) that can be booted on an AMD machine and that allows a remote tool to connect and control a machine to experiment with microcode.

The following documentation sections may help you understand the different components of this OS:

|      Section      | Description                                                          |
| :---------------: | -------------------------------------------------------------------- |
| [ZMP](Doc/zmp.md) | ZenOS Message Protocol. Used to control ZenOS from a remote machine. |


## Build

ZenOS builds with **EDK II**'s own build system.


### Prerequisites

Install the following manually:
- Python 3.x (with `pip`)
- A C toolchain for your OS:
  - Windows: **Visual Studio** with the *Desktop development with C++* workload (toolchain tag `VS2026` / `VS2022` / `VS2019`).
  - Linux: **GCC** and **build tools** (toolchain tag `GCC`).
  - macOS: **Xcode** with the Command Line Tools (toolchain tag `XCODE5`).
- (Optional) **QEMU** for testing and emulation (`qemu-system-x86_64`)


### Clone the repository

Clone ZenOS and initialize the bare minimum needed submodules.

```bash
git clone https://github.com/antoniovazquezblanco/ZenOS.git
cd ZenOS/
git submodule update --init edk2
git -C edk2 submodule update --init BaseTools/Source/C/BrotliCompress/brotli
git -C edk2 submodule update --init MdeModulePkg/Library/BrotliCustomDecompressLib/brotli
git -C edk2 submodule update --init MdePkg/Library/MipiSysTLib/mipisyst
```


### One-time setup

```bash
# Create a python virtual environment
python -m venv venv
source venv/bin/activate

# Install the EDK II Python tools (stuart)
python -m pip install --upgrade -r edk2/pip-requirements.txt

# Initialise the stuart environment and fetch external deps
stuart_setup  -c PlatformBuild.py
stuart_update -c PlatformBuild.py

# Build the BaseTools C binaries
python edk2/BaseTools/Edk2ToolsBuild.py -t GCC  # Select your toolchain tag
```


### Build ZenOS

```bash
stuart_build -c PlatformBuild.py TOOL_CHAIN_TAG=GCC # Select your toolchain tag
```

### Run in QEMU

```bash
stuart_build -c PlatformBuild.py --FlashRom         # Build, then boot in QEMU
```
