#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Offline queue regression. Run with Python + unicorn and a linked, unstripped game ELF."""
import struct
import subprocess
import sys
from pathlib import Path

from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_SP


def run(path):
    elf = Path(path).read_bytes()
    symbols = {}
    for line in subprocess.check_output(["arm-none-eabi-nm", path], text=True).splitlines():
        parts = line.split()
        if len(parts) == 3:
            symbols[parts[2]] = int(parts[0], 16)

    cpu = Uc(UC_ARCH_ARM, UC_MODE_ARM)
    stop = 0x4000000
    cpu.mem_map(0x100000, stop)
    for i in range(struct.unpack_from("<H", elf, 44)[0]):
        off = struct.unpack_from("<I", elf, 28)[0] + 32 * i
        kind, pos, addr, _, size = struct.unpack_from("<5I", elf, off)
        if kind == 1:
            cpu.mem_write(addr, elf[pos:pos + size])

    def word(p):
        return struct.unpack("<I", cpu.mem_read(p, 4))[0]

    # Run real libctru locks/conditions. Simulate only the kernel's
    # address arbitration, with one ARM stack per scheduled caller.
    asleep = {}
    contexts = {}
    active = None
    preempt = False

    def arbitrate(m, pc, size, _):
        nonlocal preempt
        address, op, count = [m.reg_read(UC_ARM_REG_R0 + i) for i in (1, 2, 3)]
        if op == 1 and preempt:
            preempt = False
            m.emu_stop()  # unlock completed, kernel wait has not begun
            return
        if op == 1:
            assert count == 0
            if word(address) & 0x80000000:
                asleep[active] = address
        else:
            assert op == 0
            for who, waiting in list(asleep.items()):
                if waiting == address:
                    del asleep[who]
                    if count == 1:
                        break
        m.reg_write(UC_ARM_REG_R0, 0)
        m.reg_write(UC_ARM_REG_PC, m.reg_read(UC_ARM_REG_LR))
        if active in asleep:
            m.emu_stop()

    svc = symbols["svcArbitrateAddressNoTimeout"]
    cpu.hook_add(UC_HOOK_CODE, arbitrate, begin=svc, end=svc)

    def step(who, function=None, *args):
        nonlocal active
        active = who
        assert who not in asleep
        if function:
            assert who not in contexts
            cpu.reg_write(UC_ARM_REG_SP, stop - (who + 1) * 0x10000)
            cpu.reg_write(UC_ARM_REG_LR, stop)
            for i, x in enumerate(args):
                cpu.reg_write(UC_ARM_REG_R0 + i, x)
            entry = symbols[function]
        else:
            cpu.context_restore(contexts.pop(who))
            entry = cpu.reg_read(UC_ARM_REG_PC)
        cpu.emu_start(entry, stop, count=100000)
        pc = cpu.reg_read(UC_ARM_REG_PC)
        if pc == stop:
            return cpu.reg_read(UC_ARM_REG_R0)
        assert who in asleep or pc == svc, (who, hex(pc))
        contexts[who] = cpu.context_save()
        return None

    q, other, out = 0x3000000, 0x3000100, 0x3000200
    send, receive, peek = ["__wrap_OS_" + op + "Message" for op in ("Send", "Receive", "Read")]
    for base in (q, other):
        step(0, "OS_InitMessageQueue", base, base + 64, 1)
    assert step(0, receive, q, out, 0) == 0
    preempt = True
    assert step(1, receive, q, out, 1) is None and not asleep
    assert step(0, send, q, 71, 0) == 1
    assert step(1) == 1 and word(out) == 71

    # A full queue blocks the producer. A peek does not free a slot.
    assert step(0, send, q, 22, 0) == 1
    assert step(0, send, q, 23, 0) == 0
    assert step(1, send, q, 44, 1) is None
    assert step(0, peek, q, out, 1) == 1 and word(out) == 22 and 1 in asleep
    assert step(0, receive, q, 0, 0) == 1 and step(1) == 1
    assert step(0, receive, q, out, 0) == 1 and word(out) == 44

    # Wake all readers on this queue only. One must wait a second time.
    for who, base in [(1, q), (2, other), (3, q)]:
        assert step(who, receive, base, out, 1) is None
    assert step(0, send, q, 55, 0) == 1 and set(asleep) == {2}
    assert step(3) == 1 and word(out) == 55
    assert step(1) is None and set(asleep) == {1, 2}
    assert step(0, send, other, 0, 0) == 1 and step(2) == 1 and word(out) == 0
    assert step(0, send, q, 66, 0) == 1 and step(1) == 1 and word(out) == 66

    # Ring wrap and, when linked, the priority insert API.
    step(0, "OS_InitMessageQueue", other, other + 64, 3)
    for value in (4, 5, 6):
        assert step(0, send, other, value, 0) == 1
    assert step(0, receive, other, 0, 0) == 1
    assert step(0, send, other, 7, 0) == 1
    for value in (5, 6, 7):
        assert step(0, receive, other, out, 0) == 1 and word(out) == value
    jam = "__wrap_OS_JamMessage"
    if jam in symbols:
        for value in (8, 9, 10):
            assert step(0, jam, other, value, 0) == 1
        assert step(0, jam, other, 11, 0) == 0
        for value in (10, 9, 8):
            assert step(0, receive, other, out, 0) == 1 and word(out) == value

    # Exercise the linked SOCL producer, one-slot stack reply and handler.
    # Supply only a dummy command that returns 42 and the free packet pool.
    pool = symbols["SOCLiCommandPacketQueue"]
    packet, handler = q + 0x400, q + 0x800
    step(0, "OS_InitMessageQueue", pool, other + 64, 1)
    cpu.mem_write(handler, struct.pack("<II", 0xe3a0002a, 0xe12fff1e))
    cpu.mem_write(packet, struct.pack("<IIIBB", handler, 0, 0, 0, 1))
    assert step(1, "SOCLi_CommandPacketHandler", q) is None
    for _ in range(64):
        assert step(2, "SOCLi_ExecCommandPacket", q, packet) is None
        assert step(1) is None and step(2) == 42
        assert step(0, receive, pool, out, 0) == 1 and word(out) == packet
    assert step(0, send, q, 0, 1) == 1
    step(1)  # null packet stops the worker
    assert not asleep and not contexts
    print(path, "queue handoffs and 64 SOCL round trips passed")


if __name__ == "__main__":
    if len(sys.argv) < 2 or not __debug__:
        sys.exit("Use Python without -O and pass the linked game ELF(s).")
    for name in sys.argv[1:]:
        run(name)
