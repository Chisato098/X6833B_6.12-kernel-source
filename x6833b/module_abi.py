# SPDX-License-Identifier: GPL-2.0-only
"""Validate the arm64 module version tables and GKI signatures from one build."""

import struct
import subprocess
import tempfile
from pathlib import Path

from elftools.elf.elffile import ELFFile


SIGNATURE = b"~Module signature appended~\n"


def read_symvers(path):
    """Only trust vmlinux exports. Module providers come from the selected .ko files."""
    versions = {}
    for line in path.read_text().splitlines():
        fields = line.split()
        if len(fields) < 4:
            raise ValueError(f"{path}: invalid symbol record: {line}")
        crc, symbol, provider = fields[:3]
        if provider == "vmlinux":
            value = int(crc, 16)
            if versions.setdefault(symbol, value) != value:
                raise ValueError(f"{path}: conflicting versions for {symbol}")
    if "module_layout" not in versions:
        raise ValueError(f"{path}: missing vmlinux module_layout")
    return versions


def parse_versions(basic, names, crcs):
    """CONFIG_BASIC_MODVERSIONS and CONFIG_EXTENDED_MODVERSIONS can coexist."""
    versions = {}

    def add(raw, crc):
        symbol = raw.decode("ascii")
        if not symbol or crc > 0xffffffff or versions.setdefault(symbol, crc) != crc:
            raise ValueError(f"invalid or conflicting symbol version: {symbol!r}")

    if len(basic) % 64 or len(crcs) % 4:
        raise ValueError("truncated symbol version table")
    for crc, field in struct.iter_unpack("<Q56s", basic):
        if b"\0" not in field:
            raise ValueError("unterminated symbol in __versions")
        add(field.split(b"\0", 1)[0], crc)
    if names or crcs:
        strings = names.rstrip(b"\0").split(b"\0")
        if not names.endswith(b"\0") or len(strings) != len(crcs) // 4:
            raise ValueError("extended version names and CRCs disagree")
        for name, (crc,) in zip(strings, struct.iter_unpack("<I", crcs)):
            add(name, crc)
    if "module_layout" not in versions:
        raise ValueError("missing module_layout version")
    return versions


def module_versions(path):
    with path.open("rb") as stream:
        elf = ELFFile(stream)
        if (elf.elfclass != 64 or not elf.little_endian or elf["e_type"] != "ET_REL"
                or elf["e_machine"] != "EM_AARCH64"):
            raise ValueError(f"{path}: expected a relocatable arm64 ELF file")

        def section(name):
            sec = elf.get_section_by_name(name)
            return sec.data() if sec is not None else b""

        imports = parse_versions(section("__versions"), section("__version_ext_names"),
                                 section("__version_ext_crcs"))
        symtab = elf.get_section_by_name(".symtab")
        if symtab is None:
            raise ValueError(f"{path.name}: missing symbol table")
        exports, undefined, tables = {}, set(), {}
        for sym in symtab.iter_symbols():
            index = sym["st_shndx"]
            if index == "SHN_UNDEF" and sym["st_info"]["bind"] == "STB_GLOBAL":
                undefined.add(sym.name)
            if not sym.name.startswith("__crc_") or not isinstance(index, int):
                continue
            if index not in tables:
                sec = elf.get_section(index)
                if sec.name not in ("__kcrctab", "__kcrctab_gpl"):
                    continue
                tables[index] = sec.data()
            offset = sym["st_value"]
            if offset % 4 or offset + 4 > len(tables[index]):
                raise ValueError(f"{path.name}: bad CRC offset for {sym.name}")
            exports[sym.name.removeprefix("__crc_")] = struct.unpack_from(
                "<I", tables[index], offset)[0]
        missing = sorted(undefined - imports.keys())
        if missing:
            raise ValueError(f"{path.name}: unversioned imports: {', '.join(missing)}")
    return imports, exports


def check_versions(modules, vmlinux, read_versions=module_versions):
    """Check each import against vmlinux or a declared provider loaded earlier."""
    available = {name: (crc, "vmlinux") for name, crc in vmlinux.items()}
    errors, count = [], 0
    for mod in modules:
        name = mod.path.stem.replace("-", "_")
        try:
            imports, exports = read_versions(mod.path)
        except ValueError as e:
            errors.append(f"{name}: {e}")
            continue
        for symbol, expected in imports.items():
            if symbol not in available:
                errors.append(f"{name}: {symbol}: no preceding provider")
                continue
            actual, provider = available[symbol]
            if provider != "vmlinux" and provider not in mod.depends:
                errors.append(f"{name}: {symbol}: undeclared dependency on {provider}")
            elif expected != actual:
                errors.append(f"{name}: {symbol}: needs {expected:#010x}, {provider} exports {actual:#010x}")
            else:
                count += 1
        for symbol, crc in exports.items():
            if symbol in available:
                errors.append(f"{name}: {symbol}: already exported by {available[symbol][1]}")
            else:
                available[symbol] = (crc, name)
    return count, errors


def module_export_records(path):
    """Recover build metadata from a real provider, including GPL and namespaces.

    This does not change any CRC or infer C layouts. Consumers must still use
    matching source headers and pass the ordinary loader/ABI checks.
    """
    _, exports = module_versions(path)
    with path.open('rb') as stream:
        elf = ELFFile(stream)
        symbols = elf.get_section_by_name('.symtab')
        result = {}
        for name, crc in exports.items():
            records = symbols.get_symbol_by_name('__crc_' + name) or []
            if len(records) != 1:
                raise ValueError(f'{path.name}: ambiguous export metadata: {name}')
            section = elf.get_section(records[0]['st_shndx']).name
            if section not in ('__kcrctab', '__kcrctab_gpl'):
                raise ValueError(f'{path.name}: unknown export kind: {name}')
            namespaces = symbols.get_symbol_by_name('__kstrtabns_' + name) or []
            if len(namespaces) != 1 or not isinstance(namespaces[0]['st_shndx'], int):
                raise ValueError(f'{path.name}: missing export namespace: {name}')
            symbol = namespaces[0]
            data = elf.get_section(symbol['st_shndx']).data()
            offset = symbol['st_value']
            end = data.find(b'\0', offset)
            if offset >= len(data) or end < 0:
                raise ValueError(f'{path.name}: invalid export namespace: {name}')
            namespace = data[offset:end].decode('ascii')
            if any(not (c.isalnum() or c == '_') for c in namespace):
                raise ValueError(f'{path.name}: unsafe export namespace: {name}')
            result[name] = (crc, 'EXPORT_SYMBOL_GPL' if section.endswith('_gpl') else 'EXPORT_SYMBOL',
                            namespace)
    return result


def kernel_certificate(vmlinux, system_map):
    """Read the public module certificate linked by certs/system_certificates.S."""
    symbols = {}
    with system_map.open() as stream:
        for line in stream:
            fields = line.split()
            if len(fields) >= 3 and fields[2] in ("module_cert_size", "system_certificate_list"):
                symbols[fields[2]] = int(fields[0], 16)
    with vmlinux.open("rb") as stream:
        elf = ELFFile(stream)

        def read(name, size):
            if name not in symbols:
                raise ValueError(f"{system_map}: missing {name}")
            offsets = list(elf.address_offsets(symbols[name], size))
            if len(offsets) != 1:
                raise ValueError(f"{vmlinux}: cannot locate {name}")
            stream.seek(offsets[0])
            return stream.read(size)

        size, = struct.unpack("<Q", read("module_cert_size", 8))
        if not 0 < size <= 65536:
            raise ValueError(f"unexpected module certificate size {size}")
        return read("system_certificate_list", size)


def split_signature(data):
    if not data.endswith(SIGNATURE) or len(data) <= len(SIGNATURE) + 12:
        raise ValueError("no Linux module signature")
    end = len(data) - len(SIGNATURE) - 12
    header, size = struct.unpack_from(">8sI", data, end)
    if header != b"\x00\x00\x02" + bytes(5) or not 0 < size < end:
        raise ValueError("invalid appended PKCS#7 header")
    return data[:end - size], data[end - size:end]


def verify_signatures(paths, certificate):
    """Use only the kernel's public certificate as the CMS signer."""
    with tempfile.TemporaryDirectory() as tmp:
        cert, sig, content = (Path(tmp) / n for n in ("cert.pem", "signature.der", "module"))
        subprocess.run(["openssl", "x509", "-inform", "DER", "-out", cert],
                       input=certificate, check=True)
        for path in paths:
            try:
                body, signature = split_signature(path.read_bytes())
            except ValueError as e:
                raise ValueError(f"{path.name}: {e}") from e
            content.write_bytes(body)
            sig.write_bytes(signature)
            # The kernel supplies the trust anchor. Do not use embedded signers or the host CA store.
            result = subprocess.run(["openssl", "cms", "-verify", "-binary", "-nointern",
                                     "-noverify", "-certfile", cert, "-inform", "DER", "-in", sig,
                                     "-content", content], stdout=subprocess.DEVNULL,
                                    stderr=subprocess.PIPE, text=True)
            if result.returncode:
                raise ValueError(f"{path.name}: {result.stderr.strip()}")
