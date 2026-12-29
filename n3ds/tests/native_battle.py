#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check the linked renderer's scene decisions. No ROM or GPU required."""
import struct
import subprocess
import sys
from pathlib import Path

from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM
from unicorn.arm_const import (UC_ARM_REG_C1_C0_2, UC_ARM_REG_FPEXC, UC_ARM_REG_LR,
                               UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_SP)


def run(path):
    data = Path(path).read_bytes()
    symbols, widths = {}, []
    for line in subprocess.check_output(["arm-none-eabi-nm", path], text=True).splitlines():
        fields = line.split()
        if len(fields) == 3:
            name = fields[2]
            symbols[name] = int(fields[0], 16)
            # More than one module has a static s_width. Identify the
            # raster copy by the transition from 320 to 256 below.
            if name == "s_width":
                widths.append(symbols[name])

    cpu = Uc(UC_ARCH_ARM, UC_MODE_ARM)
    stop = 0x4000000
    cpu.mem_map(0x100000, stop)
    for i in range(struct.unpack_from("<H", data, 44)[0]):
        offset = struct.unpack_from("<I", data, 28)[0] + 32 * i
        kind, pos, addr, _, size = struct.unpack_from("<5I", data, offset)
        if kind == 1:
            cpu.mem_write(addr, data[pos:pos + size])
    cpu.reg_write(UC_ARM_REG_C1_C0_2, 0xf00000)
    cpu.reg_write(UC_ARM_REG_FPEXC, 0x40000000)

    def call(name, value=0):
        cpu.reg_write(UC_ARM_REG_SP, stop - 0x10000)
        cpu.reg_write(UC_ARM_REG_LR, stop)
        cpu.reg_write(UC_ARM_REG_R0, value)
        cpu.emu_start(symbols[name], stop, count=5000000)
        assert cpu.reg_read(UC_ARM_REG_PC) == stop, name

    def read(name, size=1):
        return int.from_bytes(cpu.mem_read(symbols[name], size), "little")

    # No GPU service or filesystem. The real start_frame samples scene
    # notes, configuration and capture registers for each new frame.
    for name, value in (("PbW2_PicaEnabled", 1), ("Log_Line", 0)):
        cpu.mem_write(symbols[name], struct.pack("<II", 0xe3a00000 | value, 0xe12fff1e))
    call("PbW2_G3RasterSetParallaxEnabled", 1)
    other, field, battle = 0, 1, 2
    for wide in (1, 0):
        call("PbW2_G3SetWide", wide)
        for mode in (0, 1, 2):
            call("PbW2_G3SetNativeWide", mode)
            for shift in (0, 6):
                call("PbW2_G3RasterSetStereoShift", shift)
                for capture in (0, 1):
                    cpu.mem_write(symbols["pbw2_io"] + 0x64, struct.pack("<I", capture << 31))
                    for scene in (field, other, battle, battle, field):
                        call("PbW2_G3RasterNoteBattle", int(scene == battle))
                        if scene == field:
                            call("PbW2_G3RasterNoteFieldFrame")
                        cpu.mem_write(symbols["s_frameStarted"], bytes(1))
                        call("start_frame")
                        unit = (scene == field and mode > 0) or (scene == other and mode == 2)
                        assert read("s_frameScene", 4) == scene
                        assert read("s_frameCapture") == capture
                        assert read("s_frameStereoActive") == bool(shift and not capture)
                        assert read("s_unitTop") == bool(wide and not capture and unit), (
                            scene, wide, mode, shift, capture)
                        expected = 320 if wide else 256
                        widths = [p for p in widths if int.from_bytes(cpu.mem_read(p, 4), "little") == expected]
                        assert widths, (scene, wide, mode)
    assert len(widths) == 1
    print(path, "120 renderer scene checks passed")


if __name__ == "__main__":
    if len(sys.argv) < 2 or not __debug__:
        sys.exit("Use Python without -O and pass the linked game ELF(s).")
    for filename in sys.argv[1:]:
        run(filename)
