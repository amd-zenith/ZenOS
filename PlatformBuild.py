# SPDX-License-Identifier: GPL-2.0-or-later
# SPDX-FileCopyrightText: 2026 Antonio Vázquez Blanco
#
# @file PlatformBuild.py
# Stuart build settings for ZenOS UEFI application.
#
# EDK2 is a git submodule inside ZenOS. Initialise the minimum required submodules:
#   git submodule update --init edk2
#   git -C edk2 submodule update --init BaseTools/Source/C/BrotliCompress/brotli MdePkg/Library/MipiSysTLib/mipisyst
#
# To build the UEFI application (from the ZenOS directory):
#   stuart_setup  -c PlatformBuild.py   # Initialise the stuart environment
#   stuart_update -c PlatformBuild.py   # Download external dependencies (NASM)
#   stuart_build  -c PlatformBuild.py [TARGET=RELEASE] [TOOL_CHAIN_TAG=VS2026]
#   stuart_build  -c PlatformBuild.py --FlashRom    # Build + run in QEMU
#
# See README.md for full instructions.

import os
import logging
import shutil

from edk2toolext.environment import shell_environment
from edk2toolext.environment.uefi_build import UefiBuilder
from edk2toolext.invocables.edk2_platform_build import BuildSettingsManager
from edk2toolext.invocables.edk2_setup import SetupSettingsManager
from edk2toolext.invocables.edk2_update import UpdateSettingsManager
from edk2toollib.utility_functions import RunCmd


WORKSPACE_ROOT = os.path.dirname(os.path.abspath(__file__))
EDK2_DIR = os.path.abspath(os.path.join(WORKSPACE_ROOT, "edk2"))


class CommonPlatform():
    """Static settings shared by every stuart invocable for ZenOS."""
    PackagesSupported = ("ZenOSPkg",)
    ArchSupported = ("X64",)
    TargetsSupported = ("DEBUG", "RELEASE", "NOOPT")
    Scopes = ('zenos', 'edk2-build') if os.name == "nt" else ('zenos',)
    WorkspaceRoot = WORKSPACE_ROOT
    DscName = "ZenOSPkg.dsc"
    DefaultToolChain = "VS2026"
    DefaultTarget = "RELEASE"
    Arch = "X64"

    @classmethod
    def GetEdk2Dir(cls):
        return EDK2_DIR

    @classmethod
    def GetPackagesPathList(cls):
        return [EDK2_DIR]

    @classmethod
    def GetSkippedDirs(cls):
        """Workspace dirs to skip from the environment scan."""
        return ("Build", "Conf", "venv", ".venv")


class SettingsManager(UpdateSettingsManager, SetupSettingsManager):

    def GetWorkspaceRoot(self):
        return CommonPlatform.WorkspaceRoot

    def GetActiveScopes(self):
        return CommonPlatform.Scopes

    def GetPackagesPath(self):
        return CommonPlatform.GetPackagesPathList()

    def GetSkippedDirectories(self):
        return CommonPlatform.GetSkippedDirs()

    def GetRequiredSubmodules(self):
        return []

    def GetArchitecturesSupported(self):
        return CommonPlatform.ArchSupported

    def GetTargetsSupported(self):
        return CommonPlatform.TargetsSupported

    def GetPackagesSupported(self):
        return CommonPlatform.PackagesSupported

    def SetArchitectures(self, list_of_requested_architectures):
        unsupported = set(list_of_requested_architectures) - set(self.GetArchitecturesSupported())
        if unsupported:
            msg = "Unsupported Architecture Requested: " + " ".join(unsupported)
            logging.critical(msg)
            raise Exception(msg)
        self.ActualArchitectures = list_of_requested_architectures


class PlatformBuilder(UefiBuilder, BuildSettingsManager):

    def __init__(self):
        UefiBuilder.__init__(self)

    def RetrieveCommandLineOptions(self, args):
        # ZenOS is X64-only; the architecture is fixed, not a build option.
        shell_environment.GetBuildVars().SetValue(
            "TARGET_ARCH", CommonPlatform.Arch, "X64-only")
        shell_environment.GetBuildVars().SetValue(
            "ACTIVE_PLATFORM", CommonPlatform.DscName, "From CmdLine")

    def GetWorkspaceRoot(self):
        return CommonPlatform.WorkspaceRoot

    def GetPackagesPath(self):
        return CommonPlatform.GetPackagesPathList()

    def GetActiveScopes(self):
        return CommonPlatform.Scopes

    def GetSkippedDirectories(self):
        return CommonPlatform.GetSkippedDirs()

    def GetName(self):
        return "ZenOS"

    def GetLoggingLevel(self, loggerType):
        return logging.DEBUG

    def SetPlatformEnv(self):
        logging.debug("PlatformBuilder SetPlatformEnv")
        self.env.SetValue("PRODUCT_NAME", "ZenOS", "Platform hardcoded")
        self.env.SetValue("ACTIVE_PLATFORM", CommonPlatform.DscName, "Platform hardcoded")

        self.env.SetValue("TARGET_ARCH", CommonPlatform.Arch, "X64-only")
        if not self.env.GetValue("TARGET"):
            self.env.SetValue("TARGET", CommonPlatform.DefaultTarget, "Default")
        if not self.env.GetValue("TOOL_CHAIN_TAG"):
            self.env.SetValue("TOOL_CHAIN_TAG", CommonPlatform.DefaultToolChain, "Default toolchain")

        if self.env.GetValue("TOOL_CHAIN_TAG") in ("VS2019", "VS2022", "VS2026"):
            key = self.env.GetValue("TOOL_CHAIN_TAG") + "_HOST"
            shell_environment.ShellEnvironment().set_shell_var(key, "x64")

        if os.name != "nt":
            nasm = shutil.which("nasm")
            prefix = (os.path.dirname(nasm) + os.sep) if nasm else ""
            shell_environment.ShellEnvironment().set_shell_var("NASM_PREFIX", prefix)

        self.env.SetValue("DISABLE_DEBUG_MACRO_CHECK", "TRUE", "No package .dec")

        self.env.SetValue("QEMU_SKIP", "FALSE", "Default")
        return 0

    def PlatformPreBuild(self):
        return 0

    def PlatformPostBuild(self):
        """Copy the freshly built ZenOS.efi next to this file for convenience."""
        arch = self.env.GetValue("TARGET_ARCH").split()[0]
        src = os.path.join(self.env.GetValue("BUILD_OUTPUT_BASE"), arch, "ZenOS.efi")
        if os.path.exists(src):
            dst = os.path.join(WORKSPACE_ROOT, "ZenOS.efi")
            shutil.copyfile(src, dst)
            logging.info("ZenOS.efi -> %s", dst)
        return 0

    #  `--FlashRom`: boot the built application in QEMU with OVMF.
    def FlashRomImage(self):
        out_base = self.env.GetValue("BUILD_OUTPUT_BASE")
        efi = os.path.join(out_base, CommonPlatform.Arch, "ZenOS.efi")
        if not os.path.exists(efi):
            logging.critical("ZenOS.efi not found at %s", efi)
            return -1

        # Build an ESP (FAT image) QEMU can mount
        esp = os.path.join(out_base, "esp")
        esp_boot = os.path.join(esp, "EFI", "BOOT")
        os.makedirs(esp_boot, exist_ok=True)
        shutil.copyfile(efi, os.path.join(esp, "ZenOS.efi"))
        shutil.copyfile(efi, os.path.join(esp_boot, "BOOTX64.EFI"))
        with open(os.path.join(esp, "startup.nsh"), "w") as f:
            f.write("ZenOS.efi\n")

        if self.env.GetValue("QEMU_SKIP", "FALSE").upper() == "TRUE":
            logging.info("QEMU_SKIP=TRUE: ESP staged at %s, not launching QEMU.", esp)
            return 0

        qemu = os.environ.get("QEMU_PATH", "qemu-system-x86_64")
        if shutil.which(qemu) is None:
            logging.critical("'%s' not found on PATH. Install QEMU or set $QEMU_PATH. "
                             "ESP is staged at %s.", qemu, esp)
            return -1

        ovmf_dir = os.environ.get("OVMF_DIR")
        if not ovmf_dir:
            logging.critical("Set $OVMF_DIR to a directory containing "
                             "OVMF_CODE-pure-efi.fd and OVMF_VARS-pure-efi.fd. "
                             "ESP is staged at %s.", esp)
            return -1
        ovmf_dir = os.path.abspath(ovmf_dir)
        code = os.path.join(ovmf_dir, "OVMF_CODE-pure-efi.fd")
        vars_template = os.path.join(ovmf_dir, "OVMF_VARS-pure-efi.fd")
        for p in (code, vars_template):
            if not os.path.exists(p):
                logging.critical("OVMF blob missing: %s (set $OVMF_DIR).", p)
                return -1

        # Work on a writable copy of the VARS store so the template stays pristine.
        vars_rw = os.path.join(out_base, "OVMF_VARS.fd")
        shutil.copyfile(vars_template, vars_rw)

        args = [
            "-drive", "if=pflash,format=raw,readonly=on,file=%s" % code,
            "-drive", "if=pflash,format=raw,file=%s" % vars_rw,
            "-drive", "format=raw,file=fat:rw:%s" % esp,
            "-net", "none",
            "-serial", "stdio",
        ]
        if self.env.GetValue("QEMU_HEADLESS", "FALSE").upper() == "TRUE":
            args += ["-display", "none"]

        logging.info("Launching QEMU: %s %s", qemu, " ".join(args))
        return RunCmd(qemu, " ".join(args))
