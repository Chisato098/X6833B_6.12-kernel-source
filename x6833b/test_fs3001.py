# SPDX-License-Identifier: GPL-2.0-only
"""Validate the actual FS3001 header parser with synthetic non-waveform bytes."""
from pathlib import Path
import subprocess
import tempfile
import unittest


DRIVER = (Path(__file__).resolve().parents[1] /
          'kernel_device_modules-6.12/drivers/misc/fs3xxx_haptic')


class Fs3001FirmwareTest(unittest.TestCase):
    def test_hex_control_fields_are_exact_bounded_and_never_wrap(self):
        code = r'''
#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include "fs3001_control.h"
int main(void) {
    char buffer[256];
    unsigned int output[10], saved[10];
    const char *bad[] = {"", "0x", "-1", "0 1", "1suffix", "1\0junk"};
    memset(output, 0xa7, sizeof(output));
    memcpy(saved, output, sizeof(saved));
    assert(fs3001_parse_hex_fields(NULL, 1, output, 1, 255) == -EINVAL);
    assert(fs3001_parse_hex_fields("1", 1, NULL, 1, 255) == -EINVAL);
    assert(fs3001_parse_hex_fields("1", 4097, output, 1, 255) == -EINVAL);
    assert(fs3001_parse_hex_fields("1", 1, output, 0, 255) == -EINVAL);
    assert(fs3001_parse_hex_fields("1", 1, output, 11, 255) == -EINVAL);
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); i++) {
        assert(fs3001_parse_hex_fields(bad[i], strlen(bad[i]) + (i == 5 ? 5 : 0), output, 1, 255) == -EINVAL);
        assert(!memcmp(output, saved, sizeof(output)));
    }
    assert(fs3001_parse_hex_fields("100", 3, output, 1, 255) == -ERANGE);
    assert(fs3001_parse_hex_fields("100000001", 9, output, 1, UINT_MAX) == -ERANGE);
    assert(!memcmp(output, saved, sizeof(output)));
    for (unsigned int number = 0; number <= 65535; number++) {
        int length = snprintf(buffer, sizeof(buffer), "\t+0X%X\n", number);
        assert(!fs3001_parse_hex_fields(buffer, length, output, 1, 65535));
        assert(output[0] == number);
        if (number > 255)
            assert(fs3001_parse_hex_fields(buffer, length, output, 1, 255) == -ERANGE);
        else
            assert(!fs3001_parse_hex_fields(buffer, length, output, 1, 255));
    }
    for (unsigned int fields = 1; fields <= 10; fields++) {
        size_t length = 0;
        for (unsigned int i = 0; i < fields; i++)
            length += snprintf(buffer + length, sizeof(buffer) - length, "%x ", i);
        assert(!fs3001_parse_hex_fields(buffer, length, output, fields, 15));
        for (unsigned int i = 0; i < fields; i++) assert(output[i] == i);
        assert(fs3001_parse_hex_fields(buffer, length, output, fields == 10 ? 9 : fields + 1, 15) == -EINVAL);
    }
    assert(!fs3001_parse_hex_fields("FFFFFFFF", 8, output, 1, UINT_MAX) && output[0] == UINT_MAX);
    assert(!fs3001_parse_hex_fields("0", 1, output, 1, 0) && !output[0]);
    assert(fs3001_parse_hex_fields("1", 1, output, 1, 0) == -ERANGE && !output[0]);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(dir='/tmp/opencode') as temporary:
            binary = Path(temporary) / 'fs3001-control-parser'
            subprocess.run(['cc', '-x', 'c', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=address,undefined', '-I', DRIVER, '-o', binary, '-'],
                           input=code, text=True, check=True)
            subprocess.run([binary], check=True)

    def test_bootloader_f0_parser_uses_exact_bounded_unique_base0_byte_tokens(self):
        code = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fs3001_bootargs.h"
int main(void) {
    char buffer[FS3001_BOOTARGS_MAX + 1];
    unsigned int output = 0xabcdef;
    const char *bad[] = {"fs3001_lk_f0_cali=", "fs3001_lk_f0_cali=-1",
        "fs3001_lk_f0_cali=+144", "fs3001_lk_f0_cali=0x", "fs3001_lk_f0_cali=09",
        "fs3001_lk_f0_cali=0b10", "fs3001_lk_f0_cali=12suffix",
        "fs3001_lk_f0_cali=1 fs3001_lk_f0_cali=1", "fs3001_lk_f0_cali=\"144\"",
        "fs3001_lk_f0_cali=1 other=\"unterminated"};
    const char *overflow[] = {"fs3001_lk_f0_cali=256", "fs3001_lk_f0_cali=0400",
        "fs3001_lk_f0_cali=0x100", "fs3001_lk_f0_cali=4294967440",
        "fs3001_lk_f0_cali=18446744073709551616"};
    const char *absent[] = {"", "fs3001_lk_f0_cali", "xfs3001_lk_f0_cali=144",
        "other=fs3001_lk_f0_cali=144", "other=\"hello fs3001_lk_f0_cali=144\""};
    assert(fs3001_parse_boot_f0(NULL, 1, &output) == -EINVAL);
    assert(fs3001_parse_boot_f0("", 1, NULL) == -EINVAL);
    assert(fs3001_parse_boot_f0("", 0, &output) == -EINVAL);
    assert(fs3001_parse_boot_f0("", SIZE_MAX, &output) == -E2BIG);
    assert(output == 0xabcdef);
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); i++) {
        assert(fs3001_parse_boot_f0(bad[i], strlen(bad[i]) + 1, &output) == -EINVAL);
        assert(output == 0xabcdef);
    }
    for (size_t i = 0; i < sizeof(overflow) / sizeof(*overflow); i++) {
        assert(fs3001_parse_boot_f0(overflow[i], strlen(overflow[i]) + 1, &output) == -ERANGE);
        assert(output == 0xabcdef);
    }
    for (size_t i = 0; i < sizeof(absent) / sizeof(*absent); i++) {
        assert(fs3001_parse_boot_f0(absent[i], strlen(absent[i]) + 1, &output) == -ENODATA);
        assert(output == 0xabcdef);
    }
    for (unsigned int trim = 0; trim <= 255; trim++) {
        const char *format[] = {"prefix=1 fs3001_lk_f0_cali=%u suffix=2",
            "\tfs3001_lk_f0_cali=0%o\r\n", "fs3001_lk_f0_cali=0x%02x", "fs3001_lk_f0_cali=0X%X"};
        for (size_t i = 0; i < 4; i++) {
            int length = snprintf(buffer, sizeof(buffer), format[i], trim);
            assert(!fs3001_parse_boot_f0(buffer, length + 1, &output));
            assert(output == trim);
        }
    }
    for (size_t length = 1; length <= FS3001_BOOTARGS_MAX; length++) {
        char *slice = malloc(length);
        assert(slice);
        memset(slice, ' ', length);
        assert(fs3001_parse_boot_f0(slice, length, &output) == -EINVAL);
        slice[length - 1] = '\0';
        assert(fs3001_parse_boot_f0(slice, length, &output) == -ENODATA);
        if (length > 1) {
            slice[0] = '\0';
            assert(fs3001_parse_boot_f0(slice, length, &output) == -EINVAL);
        }
        free(slice);
    }
    memset(buffer, ' ', sizeof(buffer));
    memcpy(buffer, "fs3001_lk_f0_cali=0x91", sizeof("fs3001_lk_f0_cali=0x91") - 1);
    buffer[FS3001_BOOTARGS_MAX - 1] = '\0';
    assert(!fs3001_parse_boot_f0(buffer, FS3001_BOOTARGS_MAX, &output) && output == 0x91);
    assert(fs3001_parse_boot_f0(buffer, sizeof(buffer), &output) == -E2BIG);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(dir='/tmp/opencode') as temporary:
            binary = Path(temporary) / 'fs3001-boot-f0-parser'
            subprocess.run(['cc', '-x', 'c', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=address,undefined', '-I', DRIVER, '-o', binary, '-'],
                           input=code, text=True, check=True)
            subprocess.run([binary], check=True)

    def test_haptic_command_parser_is_bounded_and_rejects_integer_wrap(self):
        code = r'''
#include <assert.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "fs3001_audio.h"
int main(void) {
    unsigned int output[6], saved[6];
    char buffer[160];
    const unsigned int play[] = {0, 1, 2, 8};
    const char *bad[] = {"", "1", "0 1 0 0 0", "0 1 0 0 0 0 extra", "0 2 0 0 0 0",
        "0 1 3 0 0 0", "32 1 0 0 0 0", "0 1 0 128 0 0", "0 1 0 0 16 0",
        "0 1 0 0 0 256", "-1 1 0 0 0 0", "4294967296 1 0 0 0 0",
        "18446744073709551616 1 0 0 0 0", "0 4294967297 0 0 0 0", "0x0 1 0 0 0 0"};
    memset(output, 0xa7, sizeof(output));
    memcpy(saved, output, sizeof(output));
    assert(fs3001_parse_audio_command(0, 6, output) == -EINVAL);
    assert(fs3001_parse_audio_command("0 1 0 0 0 0", SIZE_MAX, output) == -EINVAL);
    assert(fs3001_parse_audio_command("0 1 0 0 0 0", 11, 0) == -EINVAL);
    for (unsigned int i = 0; i < sizeof(bad) / sizeof(*bad); i++) {
        assert(fs3001_parse_audio_command(bad[i], strlen(bad[i]), output) == -EINVAL);
        assert(!memcmp(output, saved, sizeof(output)));
    }
    for (unsigned int counter = 0; counter < 32; counter++) {
        for (unsigned int command = 1; command < 256; command += 16) {
            for (unsigned int i = 0; i < 4; i++) {
                int length = snprintf(buffer, sizeof(buffer), " \t+%u %u %u 127 15 255\r\n", counter, command, play[i]);
                assert(!fs3001_parse_audio_command(buffer, length, output));
                assert(output[0] == counter && output[1] == command && output[2] == play[i]);
                assert(output[3] == 127 && output[4] == 15 && output[5] == 255);
            }
        }
    }
    assert(!fs3001_parse_audio_command("0 255 0 0 0 0", 13, output));
    for (size_t length = 0; length < 13; length++) {
        char *slice = buffer;
        memcpy(slice, "0 255 0 0 0 0", length);
        int ret = fs3001_parse_audio_command(slice, length, output);
        if (length < 13) assert(ret == -EINVAL);
    }
    return 0;
}
'''
        with tempfile.TemporaryDirectory(dir='/tmp/opencode') as temporary:
            binary = Path(temporary) / 'fs3001-audio-parser'
            subprocess.run(['cc', '-x', 'c', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=address,undefined', '-I', DRIVER, '-o', binary, '-'],
                           input=code, text=True, check=True)
            subprocess.run([binary], check=True)

    def test_lra_measurement_rejects_invalid_calibration_and_unsigned_underflow(self):
        code = r'''
#include <assert.h>
#include <limits.h>
#include "fs3001_calibration.h"
int main(void) {
    unsigned int result = 0x12345678;
    assert(fs3001_lra_resistance(0, 0, 25, &result) == -ERANGE);
    assert(fs3001_lra_resistance(512, 512, 25, &result) == -ERANGE);
    assert(fs3001_lra_resistance(512, UINT_MAX, 25, &result) == -ERANGE);
    assert(fs3001_lra_resistance(512, 500, 0, &result) == -ERANGE);
    assert(fs3001_lra_resistance(512, 500, UINT_MAX, &result) == -ERANGE);
    assert(fs3001_lra_resistance(512, 500, 25, 0) == -ERANGE);
    assert(result == 0x12345678);
    for (unsigned int offset = 500; offset <= 524; offset++) {
        for (unsigned int sample = 0; sample <= 1024; sample++) {
            int ret = fs3001_lra_resistance(offset, sample, 25, &result);
            if (offset < 506 || offset > 518 || sample >= offset) assert(ret == -ERANGE);
            else assert(!ret && result == (offset - sample) * 428600U / 25600 * 100);
        }
    }
    return 0;
}
'''
        with tempfile.TemporaryDirectory(dir='/tmp/opencode') as temporary:
            binary = Path(temporary) / 'fs3001-lra-math'
            subprocess.run(['cc', '-x', 'c', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=address,undefined', '-I', DRIVER, '-o', binary, '-'],
                           input=code, text=True, check=True)
            subprocess.run([binary], check=True)

    def test_ram_effect_remap_uses_stock_switch_mask_without_mutating_id(self):
        code = r'''
#include <assert.h>
#include <limits.h>
#include "fs3001_calibration.h"
int main(void) {
    const unsigned int stock[9] = {3, 3, 3, 8, 6, 3, 3, 3, 3};
    for (unsigned int id = 0; id <= 65535; id++) {
        unsigned int expected = id;
        if (id >= 1 && id <= 9 && (0x11bU & (1U << (id - 1))))
            expected = stock[id - 1];
        assert(fs3001_ram_effect(id) == expected);
        assert(fs3001_ram_effect(id) == expected);
    }
    assert(fs3001_ram_effect(UINT_MAX) == UINT_MAX);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(dir='/tmp/opencode') as temporary:
            binary = Path(temporary) / 'fs3001-stock-remap'
            subprocess.run(['cc', '-x', 'c', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=address,undefined', '-I', DRIVER, '-o', binary, '-'],
                           input=code, text=True, check=True)
            subprocess.run([binary], check=True)

    def test_calibration_math_rejects_invalid_data_without_unsigned_wrap(self):
        code = r'''
#include <assert.h>
#include <limits.h>
#include "fs3001_calibration.h"
int main(void) {
    fs3001_u64 duration;
    unsigned int code = 0x5a;
    assert(fs3001_rtp_theory_us(0, 12000, &duration) == -EINVAL);
    assert(fs3001_rtp_theory_us(UINT_MAX, 12000, &duration) == -EINVAL);
    assert(fs3001_rtp_theory_us(12001, 12000, &duration) == 0 && duration == 1000083);
    assert(fs3001_rtp_theory_us(120000, 12000, &duration) == 0 && duration == 10000000);
    assert(fs3001_rtp_theory_us(32, 0, &duration) == -EINVAL);
    assert(fs3001_rtp_theory_us(32, 12000, 0) == -EINVAL);
    assert(fs3001_osc_trim_code(0, 100, &code) == -EINVAL && code == 0x5a);
    assert(fs3001_osc_trim_code(100, 0, &code) == -EINVAL);
    assert(fs3001_osc_trim_code(UINT64_MAX, 10, &code) == -EINVAL);
    assert(fs3001_osc_trim_code(10000000, 10000000, &code) == 0 && code == 0x90);
    for (unsigned int observed = 9700000; observed <= 10300000; observed++) {
        code = 0x5a;
        int ret = fs3001_osc_trim_code(10000000, observed, &code);
        if (observed < 9800000 || observed > 10200000) {
            assert(ret == -ERANGE && code == 0x5a);
        } else {
            assert(!ret && code <= 255);
            if (observed < 10000000) assert(code <= 144);
        }
    }
    assert(fs3001_f0_trim_code(0, 1700, &code) == -EINVAL);
    assert(fs3001_f0_trim_code(1700, 0, &code) == -EINVAL);
    assert(fs3001_f0_trim_code(UINT_MAX, 1, &code) == -ERANGE);
    assert(fs3001_f0_trim_code(1, UINT_MAX, &code) == -ERANGE);
    assert(!fs3001_f0_trim_code(1700, 1700, &code) && code == 0x90);
    for (unsigned int reference = 1; reference <= 65535; reference++) {
        assert(!fs3001_f0_trim_code(reference, reference, &code) && code == 0x90);
    }
    return 0;
}
'''
        with tempfile.TemporaryDirectory(dir='/tmp/opencode') as temporary:
            binary = Path(temporary) / 'fs3001-calibration'
            subprocess.run(['cc', '-x', 'c', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=address,undefined', '-I', DRIVER, '-o', binary, '-'],
                           input=code, text=True, check=True)
            subprocess.run([binary], check=True)

    def test_stream_arm64_abi_has_fixed_offsets_and_no_native_pointers(self):
        code = r'''
#include <stddef.h>
#include "fs3001_stream.h"
_Static_assert(sizeof(struct fs3001_stream_slot) == 1024, "slot stride");
_Static_assert(_Alignof(struct fs3001_stream_slot) == 4, "stock packing");
_Static_assert(offsetof(struct fs3001_stream_slot, length) == 2, "signed length");
_Static_assert(offsetof(struct fs3001_stream_slot, kernel_next) == 4, "reserved field");
_Static_assert(offsetof(struct fs3001_stream_slot, user_next) == 12, "reserved field");
_Static_assert(offsetof(struct fs3001_stream_slot, reg_addr) == 20, "register offset");
_Static_assert(offsetof(struct fs3001_stream_slot, data) == 21, "payload offset");
_Static_assert(sizeof(((struct fs3001_stream_slot *)0)->data) == 1000, "payload size");
_Static_assert(FS3001_STREAM_SLOTS * sizeof(struct fs3001_stream_slot) ==
               FS3001_STREAM_BYTES && FS3001_STREAM_BYTES == 16384, "exact mapping");
int main(void) {
    struct fs3001_stream_slot slot = { .length = -32768 };
    return slot.length >= 0;
}
'''
        with tempfile.TemporaryDirectory(dir='/tmp/opencode') as temporary:
            binary = Path(temporary) / 'fs3001-stream-abi'
            subprocess.run(['cc', '-x', 'c', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
                            '-I', DRIVER, '-o', binary, '-'], input=code, text=True, check=True)
            subprocess.run([binary], check=True)

    def test_bounded_checksum_sram_and_header_checks_under_sanitizers(self):
        code = r'''
#include <assert.h>
#include <errno.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "fs3001_firmware.h"
static void checksum(unsigned char *p, size_t n) {
    unsigned int sum = 0;
    for (size_t i = 2; i < n; i++) sum = (sum + p[i]) & 0xffff;
    p[0] = sum >> 8; p[1] = sum;
}
int main(void) {
    struct fs3001_fw_layout layout = {0};
    unsigned char *p = malloc(4101);
    assert(p);
    memset(p, 0xa5, 4101);
    assert(fs3001_validate_firmware(NULL, 5, &layout) == -EINVAL);
    assert(fs3001_validate_firmware(p, 5, NULL) == -EINVAL);
    for (size_t n = 0; n <= 4; n++) {
        unsigned char *small = malloc(n ? n : 1);
        assert(small);
        assert(fs3001_validate_firmware(small, n, &layout) == -EINVAL);
        free(small);
    }
    assert(fs3001_validate_firmware(p, 4101, &layout) == -EFBIG);
    assert(fs3001_validate_firmware(p, (size_t)-1, &layout) == -EFBIG);
    for (unsigned int base = 0; base <= 65535; base++) {
        p[2] = base >> 8; p[3] = base;
        checksum(p, 5);
        int ret = fs3001_validate_firmware(p, 5, &layout);
        if (base >= 4 && base < FS3001_RAM_LIMIT) {
            assert(!ret && layout.base == base && layout.payload == 1);
        } else assert(ret == -EINVAL);
    }
    for (size_t n = 5; n <= 4100; n++) {
        p[2] = 4; p[3] = 0;
        checksum(p, n);
        int ret = fs3001_validate_firmware(p, n, &layout);
        if (n - 4 <= FS3001_RAM_LIMIT - 1024) {
            assert(!ret && layout.payload == n - 4);
            p[0] ^= 1;
            assert(fs3001_validate_firmware(p, n, &layout) == -EBADMSG);
        } else assert(ret == -EINVAL);
    }
    free(p);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(dir='/tmp/opencode') as temporary:
            binary = Path(temporary) / 'fs3001-firmware-parser'
            subprocess.run(['cc', '-x', 'c', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=address,undefined', '-I', DRIVER, '-o', binary, '-'],
                           input=code, text=True, check=True)
            subprocess.run([binary], check=True)
