#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check the linked renderer's display queue with simulated GPU completions. No ROM or GPU required."""
import struct
import subprocess
import sys
from pathlib import Path

from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM
from unicorn.arm_const import (UC_ARM_REG_C13_C0_3, UC_ARM_REG_C1_C0_2, UC_ARM_REG_FPEXC, UC_ARM_REG_LR,
                               UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_SP)


def run(path):
    data = Path(path).read_bytes()
    symbols = {}
    for line in subprocess.check_output(["arm-none-eabi-nm", path], text=True).splitlines():
        fields = line.split()
        if len(fields) == 3:
            name = fields[2]
            symbols[name] = int(fields[0], 16)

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

    def call(name, *args):
        cpu.reg_write(UC_ARM_REG_SP, stop - 0x10000)
        cpu.reg_write(UC_ARM_REG_LR, stop)
        for index, value in enumerate(args):
            cpu.reg_write(UC_ARM_REG_R0 + index, value)
        cpu.emu_start(symbols[name], stop, count=5000000)
        assert cpu.reg_read(UC_ARM_REG_PC) == stop, name
        return cpu.reg_read(UC_ARM_REG_R0)

    def read(name, size=1):
        return int.from_bytes(cpu.mem_read(symbols[name], size), "little")

    cpu.reg_write(UC_ARM_REG_C13_C0_3, 0x3200000)
    cpu.mem_write(0x320000c, struct.pack("<I", 0x3201000))
    for name in ("C3D_FrameSplit", "GX_DisplayTransfer", "GSPGPU_InvalidateDataCache",
                 "Log_Line", "PbW2_PicaEnabled", "compose_engine"):
        if name in symbols:
            cpu.mem_write(symbols[name], struct.pack("<II", 0xe3a00000 | int(name == "PbW2_PicaEnabled"), 0xe12fff1e))

    # devkitARM layout of the four compositor sets. Use synthetic addresses
    # for output surfaces. Queue, fence, select and acquire run linked code.
    info = subprocess.check_output(["arm-none-eabi-nm", "-S", path], text=True)
    assert any(line.endswith(" s_gcr") and int(line.split()[1], 16) == 268 for line in info.splitlines())
    base, empty = symbols["s_gcr"], 0xffffffff
    claimed, queued, queued_mid, reading = 40, 204, 208, 212
    serial, shown, eye, stereo_set = 216, 220, 236, 240

    def put(offset, value):
        cpu.mem_write(base + offset, struct.pack("<I", value))

    def get(offset):
        return int.from_bytes(cpu.mem_read(base + offset, 4), "little")

    def reset(seed=0):
        cpu.mem_write(base, bytes(268))
        put(0, 1)
        put(36, 0x3400000)
        for off in (claimed, queued, queued_mid, reading, eye, stereo_set):
            put(off, empty)
        for i in range(4):
            put(44 + 40*i, 0x3500000 + 0x40000*i)
            put(76 + 40*i, 0x3600000 + 0x40000*i)
        put(serial, seed)
        put(shown, seed)
        cpu.mem_write(symbols["s_shown"], bytes(4))
        cpu.mem_write(symbols["s_publishedGc"], b"\x01")

    def submit(half=False, stereo=False, finish=True):
        assert get(queued) == empty
        real = call("gcr_claim")
        assert real < 4 and real != get(reading)
        put(claimed, real)
        if half:
            mid = call("gcr_claim")
            assert mid < 4 and mid not in (real, get(reading))
            cpu.mem_write(base + 80 + 40*mid, bytes((0, 1)))
            call("gc_queue_output", mid)
            put(queued_mid, mid)
        put(claimed, empty)
        if stereo:
            put(eye, 0)
            call("gc_queue_output", real)
            assert get(stereo_set) == real
            put(eye, 1)
        cpu.mem_write(base + 80 + 40*real, bytes((stereo, 0)))
        call("gc_queue_output", real)
        put(eye, empty)
        assert get(queued) == real
        if finish:
            call("gp_fenced")
        return get(serial)

    def start(battle=False, stereo=False):
        call("PbW2_G3RasterNoteBattle", int(battle))
        if not battle:
            call("PbW2_G3RasterNoteFieldFrame")
        call("PbW2_G3RasterSetStereoShift", 6 if stereo else 0)
        cpu.mem_write(symbols["s_frameStarted"], bytes(4))
        call("start_frame")
        assert read("s_frameScene", 4) == (2 if battle else 1)

    def present(stereo=False, early=False):
        call("PbW2_ComposeSetEyeShift", 6 if stereo else 0)
        call("PbW2_GpuComposeSetPresentState", int(not stereo), 0)
        call("PbW2_GpuComposeSetStereoState", int(stereo))
        call("PbW2_GpuComposeSetBottomState", int(early), 0)
        call("PbW2_ComposeBegin", 0, 0)
        if early:
            call("PbW2_ComposeTakeGcTop")
        call("PbW2_ComposeMainScreen", 0x3800000, 0x3900000, 0, 0)
        pic = call("PbW2_ComposeGcTop", 0x37ff000)
        if pic:
            assert bool(call("PbW2_ComposeGcTopRight")) == stereo
        seq = int.from_bytes(cpu.mem_read(0x37ff000, 4), "little") if pic else None
        call("PbW2_ComposeReleaseGcTop")
        assert get(reading) == empty
        return seq

    cpu.mem_write(symbols["pbw2_io"] + 0x304, struct.pack("<H", 0x8000))
    call("PbW2_GpuComposeSetLevel", 2)
    call("PbW2_G3SetWide", 1)
    call("PbW2_G3SetNativeWide", 2)
    call("PbW2_G3RasterSetParallaxEnabled", 1)

    for early in (False, True):
        for change in ("zone", "battle", "stereo", "newer"):
            reset()
            start()
            submit(half=True, finish=False)
            stereo = change == "stereo"
            assert present(stereo, early) is None
            call("gp_fenced")
            if change == "zone":
                call("PbW2_G3RasterInvalidateZone")
            start(change == "battle", stereo)
            latest = submit(stereo=stereo)
            assert present(stereo, early) == latest, (early, change)
            assert read("s_shown", 4) == 0
            assert present(stereo, early) == latest

    # A mode mismatch cannot consume a midpoint. A late fence must
    # not revive an old scene even before the next picture arrives.
    reset()
    start()
    submit(half=True)
    assert present(stereo=True) is None
    assert read("s_shown", 4) == 0 and get(shown) == 0
    assert present() == 1 and present() == 2
    for battle in (False, True):
        reset()
        start()
        submit(half=True, finish=False)
        if battle:
            start(battle=True)
        else:
            call("PbW2_G3RasterInvalidateZone")
        call("gp_fenced")
        assert present() == 2 and read("s_shown", 4) == 0

    # Newer picture completed during selection. Retry the acquire.
    reset()
    submit(half=True)
    slot = call("PbW2_GcNewestDone", 0x37ff000)
    assert submit() == 3
    assert not call("PbW2_GcAcquire", slot, 1, 0)
    assert get(reading) == empty and present() == 3 and read("s_shown", 4) == 0

    # A failed second transfer cannot turn a lone midpoint into real
    # output. A missing right eye also cannot advance the shown counter.
    reset()
    assert submit() == 1
    orphan = call("gcr_claim")
    cpu.mem_write(base + 80 + 40*orphan, bytes((0, 1)))
    call("gc_queue_output", orphan)
    put(queued_mid, orphan)
    call("gp_fenced")
    assert present() == 1 and read("s_shown", 4) == 0
    reset()
    submit(stereo=True)
    slot = call("gcr_newest_done")
    right = get(76 + 40*slot)
    put(76 + 40*slot, 0)
    assert present(stereo=True) is None and get(shown) == 0
    put(76 + 40*slot, right)
    assert present(stereo=True) == 1

    for seed in (0, 0x7ffffffd, 0xfffffffe):
        reset(seed)
        for i in range(40):
            seq = submit(half=True)
            assert present() == (seq - 1) & empty
            assert present() == seq and present() == seq
            assert read("s_shown", 4) == i + 1
    print(path, "scene changes, stereo selection, late fences, acquire retry and sequence wrap passed")


if __name__ == "__main__":
    if len(sys.argv) < 2 or not __debug__:
        sys.exit("Use Python without -O and pass the linked game ELF(s).")
    for filename in sys.argv[1:]:
        run(filename)
