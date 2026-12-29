#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Offline WFC checks against a linked 3DS ELF. Requires Unicorn and devkitARM."""
import struct
import subprocess
import sys
from pathlib import Path

from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_CODE
from unicorn.arm_const import (UC_ARM_REG_C13_C0_3, UC_ARM_REG_PC, UC_ARM_REG_SP,
                               UC_ARM_REG_LR, UC_ARM_REG_R0, UC_ARM_REG_R1)


def run(path):
    data = Path(path).read_bytes()
    symbols = {}
    stages = []
    for line in subprocess.check_output(["arm-none-eabi-nm", path], text=True).splitlines():
        fields = line.split()
        if len(fields) == 3:
            symbols[fields[2]] = int(fields[0], 16)
            if fields[2] == "s_stage":
                stages.append(symbols[fields[2]])

    cpu = Uc(UC_ARCH_ARM, UC_MODE_ARM)
    end = 0x4000000
    cpu.mem_map(0x100000, end)
    for i in range(struct.unpack_from("<H", data, 44)[0]):
        offset = struct.unpack_from("<I", data, 28)[0] + 32 * i
        kind, pos, addr, _, size = struct.unpack_from("<5I", data, offset)
        if kind == 1:
            cpu.mem_write(addr, data[pos:pos + size])
    tls = 0x3000000
    cpu.reg_write(UC_ARM_REG_C13_C0_3, tls)

    def word(p):
        return struct.unpack("<I", cpu.mem_read(p, 4))[0]

    def put(p, n):
        cpu.mem_write(p, struct.pack("<I", n & 0xffffffff))

    def text(p):
        return bytes(cpu.mem_read(p, 128)).split(b"\0")[0].decode() if p else ""

    def call(name, *args):
        cpu.reg_write(UC_ARM_REG_SP, end - 0x10000)
        cpu.reg_write(UC_ARM_REG_LR, end)
        for i, arg in enumerate(args):
            cpu.reg_write(UC_ARM_REG_R0 + i, arg)
        try:
            cpu.emu_start(symbols[name], end, count=1500000)
        except Exception:
            pc = cpu.reg_read(UC_ARM_REG_PC)
            print(mode, hex(pc), max((v, k) for k, v in symbols.items() if v <= pc), ports, calls)
            raise
        assert cpu.reg_read(UC_ARM_REG_PC) == end, (name, hex(cpu.reg_read(UC_ARM_REG_PC)))
        return cpu.reg_read(UC_ARM_REG_R0)

    # Only emulate service boundaries. No real sockets or game save.
    def service(m, pc, size, name):
        nonlocal running, ticks, starts
        a, b, c, d = [m.reg_read(UC_ARM_REG_R0 + i) for i in range(4)]
        result = 0
        if name == "__aeabi_read_tp":
            result = tls + 0x1000
        elif name == "Worker_Run":
            result = int(running)
        elif name == "Workers_Start":
            assert b == symbols["NetCheck_Thread"]
            starts += 1
            result = 1
        elif name == "PbW2_ConfigGetBool":
            key = text(a)
            if key == "net_check":
                result = int(mode != "disabled")
            else:
                assert key == "wfc_socket_test" and b == 0
                result = int(mode != "direct")
        elif name == "PbW2_ConfigGetStr":
            m.mem_write(b, b"off\0" if mode == "console" else b"192.0.2.1\0")
            result = 1
        elif name == "ACU_GetWifiStatus":
            put(a, int(mode != "offline"))
        elif name == "NetSoc_Init":
            put(symbols["s_soc"], 1)
        elif name == "NetSoc_Exit":
            assert not open_fds
            put(symbols["s_soc"], 0)
        elif name in ("svcGetSystemTick", "osGetTime"):
            ticks += 27000000
            t = ticks if name == "svcGetSystemTick" else ticks // 268000
            result = t & 0xffffffff
            m.reg_write(UC_ARM_REG_R1, t >> 32)
        elif name == "svcSendSyncRequest":
            ipc()
        m.reg_write(UC_ARM_REG_R0, result)
        m.reg_write(UC_ARM_REG_PC, m.reg_read(UC_ARM_REG_LR))

    def ipc():
        nonlocal running, dns_reply, waits, sent_block, recv_block
        p = tls + 0x80
        cmd = word(p) >> 16
        a, b, c, d = [word(p + i * 4) for i in range(1, 5)]
        result = 0
        if cmd == 22:  # local IP
            result = 0x020200c0
        elif cmd == 13:  # console DNS
            output = word(tls + 0x184)
            put(output + 4, 1)
            put(output + 0x1908, 0x090200c0)
        elif cmd == 2:
            assert not open_fds and b in (1, 2)
            open_fds.add(7)
            result = 7
        elif cmd == 19:
            assert a in open_fds and b in (3, 4)
        elif cmd == 6:
            assert a in open_fds
            peer = bytes(cpu.mem_read(word(p + 24), 8))
            port = int.from_bytes(peer[2:4], "big")
            assert peer[:2] == bytes([8, 2])
            assert peer[4:] == bytes([192, 0, 2, 1 if port == 53 else 9])
            ports.append(port)
            if port != 53:
                assert port in (80, 443)
                result = -26 if mode != "instant" else 0
                if (mode == "refused" and port == 80) or (mode == "nas" and port == 443):
                    result = -14
        elif cmd == 20:
            fd = word(tls + 0x184)
            assert word(fd) in open_fds
            event = word(fd + 4)
            result = 1
            if ports[-1] == 53 and mode == "dns_cancel":
                assert b == 100
                running = False
                result = 0
            if ports[-1] == 80:
                if mode != "direct":
                    assert b <= 100
                waits += 1
                if mode in ("cancel", "timeout"):
                    result = 0
                    if mode == "cancel":
                        running = False
                if mode == "hangup":
                    event = 4
            put(fd + 8, event)
        elif cmd == 10:
            assert a in open_fds and d == 0
            payload = bytes(cpu.mem_read(word(p + 32), b))
            if ports[-1] == 53:
                dns_reply = bytearray(payload)
                dns_reply[2] = 129
                dns_reply[7] = 1
                dns_reply.extend(bytes([192, 12, 0, 1, 0, 1, 0, 0, 0, 30, 0, 4, 192, 0, 2, 9]))
                if mode == "dns":
                    dns_reply[0] ^= 1
                result = b
            else:
                assert ports[-1] == 80
                if mode == "again" and not sent_block:
                    sent_block = True
                    result = -6
                elif mode == "send" and sent:
                    result = -14
                else:
                    result = b if mode == "direct" else min(b, 11)
                    sent.extend(payload[:result])
        elif cmd == 8:
            assert a in open_fds
            if ports[-1] == 53:
                chunk = dns_reply
            else:
                assert ports[-1] == 80
                chunk = response[:7]
                if mode == "again" and not recv_block:
                    recv_block = True
                    chunk = None
                else:
                    del response[:7]
            if chunk is None:
                result = -6
            else:
                result = len(chunk)
                assert result <= b
                cpu.mem_write(word(tls + 0x184), bytes(chunk))
        elif cmd == 11:
            open_fds.remove(a)
        else:
            raise AssertionError((mode, cmd))
        put(p + 4, 0)
        put(p + 8, result)

    for name in ("__aeabi_read_tp", "Worker_Run", "Workers_Start", "PbW2_ConfigGetBool", "PbW2_ConfigGetStr",
                 "ACU_GetWifiStatus", "NetSoc_Init", "NetSoc_Exit", "svcGetSystemTick", "osGetTime",
                 "svcSendSyncRequest", "NetSoc_FormatIp", "acInit", "acExit", "Log_Line"):
        addr = symbols[name]
        cpu.hook_add(UC_HOOK_CODE, service, name, begin=addr, end=addr)

    calls = []
    for name in ("CPS_Resolve", "CPS_TcpConnect", "CPS_SocWrite", "CPS_SocRead", "CPS_SocConsume",
                 "CPS_SocUnRegister"):
        addr = symbols[name]
        cpu.hook_add(UC_HOOK_CODE, lambda m, p, n, tag: calls.append(tag), name, begin=addr, end=addr)

    # Real SYSTEM row, normal input handling. A toggles, Y undoes.
    system = 3
    row = 4
    entry = symbols["s_systemRows"] + row * 28
    assert text(word(entry)) == "WFC socket test" and text(word(entry + 4)) == "wfc_socket_test"
    stage = min(stages, key=lambda p: abs(p - symbols["s_openVal"])) + (system * 32 + row) * 4
    cpu.mem_write(symbols["s_open"], b"\x01")
    call("switch_tab", system)
    put(symbols["s_row"], row)
    assert word(stage) == 0
    call("Settings_Handle", 1, 1)
    assert word(stage) == 1
    call("Settings_Handle", 1 << 11, 1 << 11)
    assert word(stage) == 0
    cpu.mem_write(symbols["s_open"], b"\x00")

    good = "WFC DNS, HTTP and TCP passed"
    bad = "WFC HTTP test failed"
    cases = [("direct", ""), ("disabled", "Enable Online"), ("offline", "No Wi-Fi"),
             ("success", good), ("again", good), ("instant", good), ("console", good),
             ("refused", bad), ("nas", "HTTP passed"), ("timeout", bad), ("hangup", bad),
             ("cancel", "WFC socket test stopped"), ("send", bad), ("short", bad),
             ("dns", "WFC name lookup failed"), ("portal", "Unexpected WFC"),
             ("body", "Unexpected WFC"), ("dns_cancel", "WFC socket test stopped")]
    for mode, expected in cases:
        running = True
        starts = ticks = waits = 0
        sent_block = recv_block = False
        dns_reply, sent, ports, open_fds = bytearray(), bytearray(), [], set()
        response = bytearray(b"HTTP/1.1 200 OK\r\nX-Organization: Nintendo\r\n\r\n")
        if mode == "portal":
            response = bytearray(b"HTTP/1.1 302 Found\r\n\r\n")
        if mode == "body":
            response = bytearray(b"HTTP/1.1 200 OK\r\n\r\nX-Organization: Nintendo\r\n")
        if mode == "short":
            del response[-3:]
        calls.clear()
        call("NetCheck_Start")
        assert starts == (mode != "disabled")
        if starts:
            call("NetCheck_Thread", 0x3100000)
        status = text(call("NetCheck_TestStatus"))
        assert (status.startswith(expected) if expected else not status), (mode, status, ports, calls)
        assert not open_fds and not word(symbols["s_soc"])
        if mode in ("offline", "disabled", "direct"):
            assert not calls
        else:
            assert calls.count("CPS_Resolve") == (1 if mode == "dns_cancel" else 5) and calls.count("CPS_SocUnRegister") == 1
            assert call("NetCps_Attached", 0) == 0
        if mode in ("offline", "disabled"):
            assert not ports
        elif mode == "dns_cancel":
            assert ports == [53]
        elif mode == "dns":
            assert ports == [53] * 5
        else:
            assert ports == ([] if mode == "console" else [53] * 5) + ([80] if mode == "cancel" else [80, 443])
        if expected == good:
            assert sent == b"GET / HTTP/1.0\r\nHost: conntest.nintendowifi.net\r\nConnection: close\r\n\r\n"
            assert calls.count("CPS_TcpConnect") == 2 and "CPS_SocWrite" in calls
            assert "CPS_SocRead" in calls and "CPS_SocConsume" in calls
        if mode in ("refused", "hangup", "cancel", "timeout"):
            assert not sent and waits <= 50
        if mode == "send":
            assert sent == b"GET / HTTP/"

    # Exercise the stream directly. The mock supplies seven bytes per receive.
    mode, running = "instant", True
    ports, open_fds, sent = [], set(), bytearray()
    response = bytearray(b"abcdefghijklmn")
    worker, session, address, length = 0x3100000, 0x3300000, 0x3302000, 0x3302800
    put(symbols["s_soc"], 1)
    assert call("NetCps_Begin", session, worker, 0) == 1
    assert call("NetCps_Begin", session + 0x3000, worker, 0) == 0
    cpu.mem_write(address, b"192.0.2.9\0")
    ip = call("CPS_Resolve", address)
    assert ip == 0xc0000209 and not ports
    call("CPS_SocBind", 0, 80, ip)
    assert call("CPS_TcpConnect") == 0 and ports == [80]
    for expected, consume in ((b"abcdefg", 3), (b"defg", 4), (b"hijklmn", 8)):
        # Repeated length checks must leave unread bytes intact.
        assert call("CPS_SocGetLength") == len(expected)
        assert call("CPS_SocGetLength") == len(expected)
        buf = call("CPS_SocRead", length)
        assert word(length) == len(expected) and cpu.mem_read(buf, len(expected)) == expected
        call("CPS_SocConsume", consume)
    assert call("CPS_SocRead", length) == 0 and word(length) == 0
    assert call("CPS_SocGetLength") == 0xffffffff
    call("CPS_TcpShutdown")
    call("CPS_TcpClose")
    call("NetCps_End", session)
    assert not open_fds

    # Run the linked command handler synchronously. Queue a stop marker after
    # each request and check both the reply and the return to the free pool.
    def dispatch(pipe, packet, handler):
        pool = symbols["SOCLiCommandPacketQueue"]
        reply, slots, out = 0x3390000, 0x3391000, 0x3392000
        call("OS_InitMessageQueue", pool, slots, 1)
        call("OS_InitMessageQueue", reply, slots + 8, 1)
        call("OS_InitMessageQueue", pipe, slots + 16, 2)
        put(packet, symbols[handler])
        put(packet + 4, sock)
        put(packet + 8, reply)
        assert call("SOCLi_SendCommandPacket", pipe, packet) == 0
        assert call("SOCLi_SendCommandPacket", pipe, 0) == 0
        call("SOCLi_CommandPacketHandler", pipe)
        assert call("__wrap_OS_ReceiveMessage", pool, out, 0) == 1 and word(out) == packet
        assert call("__wrap_OS_ReceiveMessage", reply, out, 0) == 1
        result = word(out)
        assert result == word(sock + 0xa8)
        assert call("__wrap_OS_ReceiveMessage", reply, out, 0) == 0
        return result

    ports, sent = [], bytearray()
    payload = b"hello from a test socket"
    response = bytearray(payload)
    session, sock, rx, tx = 0x3350000, 0x3360000, 0x3370000, 0x3372000
    msg, dest = 0x3380000, 0x3380400
    assert call("NetCps_Begin", session, worker, 0) == 1
    # SOCLSocket and SOCLiSocketRecvCommandPipe in socl_internal.h.
    put(sock + 0xa0, rx)
    put(sock + 0xa4, tx)
    call("OS_InitMutex", rx + 0xe8)
    put(rx + 0x104, 1)  # Consume after each read.
    put(rx + 32 + 0xa8, word(session + 0xa8))  # Receive thread's CPS context.
    put(msg + 16, 80 << 16)
    put(msg + 20, ip)
    assert dispatch(rx, msg, "SOCLi_BindCallBack") == 0 and ports == [80]

    # A split ring write crosses the 24-byte TCP payload boundary. The
    # mocked SOC service accepts at most eleven bytes per send.
    put(sock + 0x54, 0x36 + 24)
    put(sock + 0x58, 0x3374000)
    first, second = b"test socket write sp", b"anning two buffers"
    cpu.mem_write(msg + 0x300, first)
    cpu.mem_write(msg + 0x500, second)
    cpu.mem_write(msg + 16, struct.pack("<IIIII", msg + 0x300, len(first),
                                        msg + 0x500, len(second), len(second)))
    assert dispatch(tx, msg, "SOCLi_WriteCallBack") == len(first + second)
    assert sent == first + second

    cpu.mem_write(msg + 16, struct.pack("<IIIII", dest, 4, 0, 0, 0))
    assembled = bytearray()
    while True:
        n = dispatch(rx, msg, "SOCLi_ReadCallBack")
        if n == 0:
            break
        assert n <= 4 and len(assembled) + n <= len(payload)
        assembled.extend(cpu.mem_read(dest, n))
    assert assembled == payload
    call("CPS_TcpClose")
    call("NetCps_End", session)
    assert not open_fds
    put(symbols["s_soc"], 0)
    print(path, len(cases), "WFC startup cases, CPS stream and SOCL command checks passed")


if __name__ == "__main__":
    if len(sys.argv) < 2 or not __debug__:
        sys.exit("Use Python without -O and pass the linked game ELF(s).")
    for name in sys.argv[1:]:
        run(name)
