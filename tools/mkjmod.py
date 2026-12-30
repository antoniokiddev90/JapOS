#!/usr/bin/env python3
import hashlib
import struct
import sys

TYPES = {"network", "disk", "filesystem", "display", "keyboard", "pci", "custom"}
CAPS = {
    "pci-config", "pci-scan", "mmio", "portio", "dma", "irq", "net-raw",
    "blkdev", "mount", "display-present", "input-inject", "chardev",
}


def fail(message):
    print("mkjmod: " + message, file=sys.stderr)
    return 1


def main(argv):
    if len(argv) != 4:
        print("usage: mkjmod.py MANIFEST.jmodinfo DRIVER.elf OUTPUT.jmod", file=sys.stderr)
        return 1
    manifest_path, elf_path, output_path = argv[1], argv[2], argv[3]
    with open(manifest_path, "rb") as handle:
        manifest = handle.read()
    fields = {}
    for line in manifest.decode("utf-8").splitlines():
        if "=" in line:
            key, value = line.split("=", 1)
            fields[key.strip()] = value.strip()
    for required in ("name", "version", "type", "description", "depends", "pci", "caps"):
        if required not in fields:
            return fail("manifest missing " + required)
    if fields["type"] not in TYPES:
        return fail("invalid driver type " + fields["type"])
    for cap in fields["caps"].split(","):
        if cap and cap not in CAPS:
            return fail("invalid capability " + cap)
    for key in ("depends", "depends-any"):
        value = fields.get(key, "-")
        names = [] if value in ("", "-") else value.split(",")
        if len(names) > 8:
            return fail(key + " lists more than 8 modules")
        for name in names:
            if not name or any(not (c.islower() or c.isdigit() or c in "-_")
                               for c in name):
                return fail("invalid module name in " + key + ": " + name)
    pci_ids = [] if fields["pci"] in ("", "-") else fields["pci"].split(",")
    if len(pci_ids) > 8:
        return fail("pci lists more than 8 ids")
    for pci_id in pci_ids:
        parts = pci_id.split(":")
        if len(parts) != 2:
            return fail("invalid pci id " + pci_id)
        try:
            vendor = int(parts[0], 16)
            device = int(parts[1], 16)
        except ValueError:
            return fail("invalid pci id " + pci_id)
        if not (0 <= vendor <= 0xffff and 0 <= device <= 0xffff):
            return fail("invalid pci id " + pci_id)
    with open(elf_path, "rb") as handle:
        elf = handle.read()
    if len(elf) < 64 or elf[:4] != b"\x7fELF":
        return fail("payload is not an ELF driver")
    digest = hashlib.sha256(manifest + elf).digest()
    header = struct.pack("<8sIIII", b"JAPMOD1\0", 1, len(manifest),
                         56 + len(manifest), len(elf)) + digest
    assert len(header) == 56
    with open(output_path, "wb") as handle:
        handle.write(header)
        handle.write(manifest)
        handle.write(elf)
    print("mkjmod: packed " + output_path)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
