# SPDX-License-Identifier: GPL-2.0-only
"""SCP remote side of three RAM register windows on diskless QEMU virt."""
from contextlib import ExitStack
import mmap
import os
import struct
import threading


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
        self.logger = []
        self.errors = []

    def __enter__(self):
        with ExitStack() as stack:
            fd = os.memfd_create('x6833b-virt')
            stack.callback(os.close, fd)
            os.ftruncate(fd, 3 << 30)
            self.infra, self.voice, self.log = [stack.enter_context(
                mmap.mmap(fd, 4096, offset=address - 0x40000000))
                for address in (0x700e0000, 0x722fb000, 0x722fe000)]
            thread = threading.Thread(target=self.run, name='virt-SCP')
            thread.start()
            stack.callback(thread.join)
            stack.callback(self.stop.set)
            self.stack = stack.pop_all()
        return fd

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
        value = struct.unpack_from('<I', self.infra, 0xb14)[0]
        if value in (0xa1, 0xa2):
            self.locks.append(value)
            struct.pack_into('<I', self.infra, 0xb14, 0xa0)
        if struct.unpack_from('<I', self.log, 0x100)[0] == (1 << 3):
            self.logger.append(struct.unpack_from('<3I', self.log, 24))
            struct.pack_into('<I', self.log, 0x100, 0)
        if struct.unpack_from('<I', self.voice, 0x100)[0] == 1:
            head, length, *payload = struct.unpack_from('<11I', self.voice, 0)
            if head & 0xffffff00 != 0x98000000 or length > 9 or any(payload[length:]):
                raise ValueError('invalid voice command or trailing data')
            self.vow.append((head & 255, *payload[:length]))
            struct.pack_into('<I', self.voice, 0x100, 0)

    def verify(self, full):
        if not self.locks or len(self.locks) % 2 or self.locks != [0xa1, 0xa2] * (len(self.locks) // 2):
            raise ValueError(f'bad awake handshake: {self.locks[:32]}')
        if self.logger != [(0x4c4f4701, 0x733ca700, 0x180000)]:
            raise ValueError(f'bad SCP logger initialization: {self.logger}')
        # ver02: capability queries, VOW and barge-in regions, pre-learn,
        # empty custom model, delay, payload reporting and two 0 dB gains.
        commands = [(22,), (23,), (24,), (3, 0x73200000, 0xca700, 0x7374a700, 0xa000),
                    (5, 1, 1), (28, 0), (5, 12, 0), (5, 13, 0), (5, 14, 16 * 65)]
        if self.vow != (commands if full else []):
            raise ValueError(f'unexpected voice initialization: {self.vow}')
        return {'awake_pairs': len(self.locks) // 2, 'logger': len(self.logger), 'voice': len(self.vow)}
