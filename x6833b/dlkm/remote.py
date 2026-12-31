# SPDX-License-Identifier: GPL-2.0-only
"""SCP remote side of the RAM register windows on diskless QEMU virt."""
from contextlib import ExitStack
import ctypes
import mmap
import os
import struct
import sys
import threading


# struct.pack_into can clear the destination before filling it. A CPU polling
# INFRA SET must never observe that intermediate zero. Use one aligned access
# for the flag and order the associated payload before mailbox acknowledgment.
_atomic = ctypes.CDLL('libatomic.so.1')
_load = _atomic.__atomic_load_4
_load.argtypes = (ctypes.c_void_p, ctypes.c_int)
_load.restype = ctypes.c_uint32
_store = _atomic.__atomic_store_4
_store.argtypes = (ctypes.c_void_p, ctypes.c_uint32, ctypes.c_int)
_store.restype = None


def register(window, offset):
    if offset % 4 or sys.byteorder != 'little':
        raise ValueError('expected aligned LE register')
    return ctypes.addressof(ctypes.c_uint32.from_buffer(window, offset))


class Remote:
    """Consume the driver's actual INFRA and mailbox writes outside the guest.

    The lock/unlock code spins with local interrupts disabled. A guest kthread
    on the same CPU cannot service the request. Only the dedicated peripheral
    windows are mapped by the host, with no backing file on disk.
    """

    def __init__(self):
        self.stop = threading.Event()
        self.locks = []
        self.vow = []
        self.audio = []
        self.logger = []
        self.shutdown = []
        self.errors = []

    def __enter__(self):
        with ExitStack() as stack:
            fd = os.memfd_create('x6833b-virt')
            stack.callback(os.close, fd)
            os.ftruncate(fd, 3 << 30)
            self.infra, self.voice, self.log, self.mailbox = [stack.enter_context(
                mmap.mmap(fd, 4096, offset=address - 0x40000000))
                for address in (0x700e0000, 0x722fb000, 0x722fe000, 0x722ff000)]
            self.awake = register(self.infra, 0xb14)
            self.control = register(self.log, 0x100)
            self.voice_irq = register(self.voice, 0x100)
            self.audio_irq = register(self.mailbox, 0x100)
            self.map_extra(stack, fd)
            thread = threading.Thread(target=self.run, name='virt-SCP')
            thread.start()
            stack.callback(thread.join)
            stack.callback(self.stop.set)
            self.stack = stack.pop_all()
        return fd

    def map_extra(self, stack, fd):
        pass

    def audio_message(self, chan, data):
        self.audio.append((chan, data))

    def __exit__(self, *exc):
        self.stack.close()
        if not exc[0] and self.errors:
            raise ValueError(f'invalid SCP traffic: {self.errors[:3]}')

    def run(self):
        try:
            while not self.stop.wait(0.00025):
                self.service()
        except Exception as error:
            self.errors.append(str(error))

    def service(self):
        value = _load(self.awake, 2)  # __ATOMIC_ACQUIRE
        if value in (0xa1, 0xa2):
            self.locks.append(value)
            _store(self.awake, 0xa0, 3)  # __ATOMIC_RELEASE
        control = _load(self.control, 2)
        if control == (1 << 3):
            self.logger.append(struct.unpack_from('<3I', self.log, 24))
            _store(self.control, 0, 3)
        elif control == (1 << 6):
            self.shutdown.append(struct.unpack_from('<2I', self.log, 48))
            _store(self.control, 0, 3)
        if _load(self.voice_irq, 2) == 1:
            head, length, *payload = struct.unpack_from('<11I', self.voice, 0)
            if head & 0xffffff00 != 0x98000000 or length > 9 or any(payload[length:]):
                raise ValueError('invalid voice command or trailing data')
            self.vow.append((head & 255, *payload[:length]))
            _store(self.voice_irq, 0, 3)
        if _load(self.audio_irq, 2) == 1:
            chan, length, options, cookie = struct.unpack_from('<4I', self.mailbox, 0)
            if chan >= 10 or length > 112 or (options, cookie) != (0xffff0000, 0xdeadbeef):
                raise ValueError('invalid MT6789 audio mailbox header')
            self.audio_message(chan, self.mailbox[16:16 + length])
            _store(self.audio_irq, 0, 3)

    def verify(self, full):
        if full and self.audio:
            raise ValueError('audio mailbox is disabled in the phone DT')
        if not self.locks or len(self.locks) % 2 or self.locks != [0xa1, 0xa2] * (len(self.locks) // 2):
            raise ValueError(f'bad awake handshake: {self.locks[:32]}')
        if self.logger != [(0x4c4f4701, 0x733ca700, 0x180000)]:
            raise ValueError(f'bad SCP logger initialization: {self.logger}')
        if self.shutdown != [(5, 0x53435001)]:
            raise ValueError(f'bad SCP shutdown: {self.shutdown}')
        # ver02: capability queries, VOW and barge-in regions, pre-learn,
        # empty custom model, delay, payload reporting and two 0 dB gains.
        commands = [(22,), (23,), (24,), (3, 0x73200000, 0xca700, 0x7374a700, 0xa000),
                    (5, 1, 1), (28, 0), (5, 12, 0), (5, 13, 0), (5, 14, 16 * 65)]
        if self.vow != (commands if full else []):
            raise ValueError(f'unexpected voice initialization: {self.vow}')
        return {'awake_pairs': len(self.locks) // 2, 'logger': len(self.logger), 'voice': len(self.vow),
                'shutdown': len(self.shutdown)}


class AudioRemote(Remote):
    """Only for the opt-in QEMU speaker tree; the board has no audio mailbox."""

    def map_extra(self, stack, fd):
        self.ready = register(self.mailbox, 0x110)
        self.clear = register(self.mailbox, 0x10c)
        self.mem = stack.enter_context(mmap.mmap(fd, 0x201000, offset=0x3354a000))
        self.regions = []
        self.acks = 0
        self.pending = None

    def service(self):
        super().service()
        self.deliver()

    def deliver(self):
        ready = _load(self.ready, 2)
        if ready not in (0, 1):
            raise ValueError('RX interrupt delivery failed')
        if ready or self.pending is None:
            return
        struct.pack_into('<4I', self.mailbox, 128, 9, 16, 0xffff0000, 0xdeadbeef)
        self.mailbox[144:160] = self.pending
        _store(self.clear, 1, 3)
        _store(self.ready, 1, 3)
        self.acks += 1
        self.pending = None

    def verify(self, full):
        if self.pending is not None:
            raise ValueError('undelivered RV reply')
        return super().verify(full)

    def audio_message(self, chan, data):
        magic, scene, layers, kind, ack, msg, arg, arg2 = struct.unpack_from('<H4BH2I', data)
        if chan != 9 or magic != 0x8888 or scene not in (26, 32) or layers not in (0x20, 0x21):
            raise ValueError('wrong RV audio scene or direction')
        if (kind == 0 and len(data) != 16) or (kind == 1 and len(data) != arg + 16):
            raise ValueError('wrong RV IPI size')
        self.audio.append((scene, msg, arg, arg2, data[16:]))
        if msg == 0xadd0:
            if scene != 32 or data[16:] != struct.pack('<QQ', 0x7354a700, 0x200000):
                raise ValueError('wrong AUDIO_IPI_MEM_ID address or length')
            if struct.unpack_from('<II', self.mem, 0x700 + 25472) != (25472, 25600):
                raise ValueError('incorrect legacy DMA metadata')
        if msg == 0xadd1:
            if scene != 32 or arg != 26:
                raise ValueError('wrong RV DMA controller or region')
            row = 0x700 + 128 + 26 * 2 * 384
            self.regions.append(tuple(struct.unpack_from('<II', self.mem, row + d) for d in (0, 384)))
        if ack != 1:
            return
        # The IRQ can wake the next sender before virt-rv has returned
        # from synchronize_irq(). Accept the independent TX, then publish
        # one reply only after the guest releases RX. Never block INFRA.
        if self.pending is not None:
            raise ValueError('RV reply queue overflow')
        self.pending = struct.pack('<H4BH2I', 0x8888, scene, (layers & 15) * 16 + 2, 0, 2, msg, 1, arg2)
