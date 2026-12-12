#!/usr/bin/env python3
"""Generate original diagnostic cartridges with no external assets."""
from pathlib import Path
import sys


def store(address, value):
    if address < 0x100:
        return bytes((0x08, address, value))
    operands = address.to_bytes(2 if address < 0x10000 else 3, "little")
    return bytes((0xF1 if len(operands) == 2 else 0xF2,)) + operands + bytes((0x00, value))


def diagnostic(entry=0x40, startup=b"", before_irq=b""):
    cart = bytearray(b"\xff" * (512 * 1024))
    cart[:7] = b"GSDI\x01\x01\x01"
    main = bytearray(startup)
    main += bytes.fromhex("47 00 70 00 00")  # LD XSP, $7000
    z80_boot = bytes.fromhex("31 00 10 76 c3 03 00")  # LD SP,$1000; HALT; JP back
    z80_nmi = bytes.fromhex(
        "3a 00 80 32 01 40 3e 0c 32 01 40 "  # tone 0 period from mailbox, plus high bits
        "3e 90 32 00 40 32 01 40 ed 45"        # unmute both outputs; RETN
    )
    for offset, block in ((0, z80_boot), (0x66, z80_nmi)):
        for i, byte in enumerate(block):
            main += store(0x7000 + offset + i, byte)

    # Tile 1 is filled with pixel 1. Put it on plane 1 at (32,32)
    # and on plane 2 at (48,32). A priority-2 sprite overlaps plane 1.
    for row in range(16):
        main += store(0xA010 + row, 0x55)
    for address, value in (
        (0x9108, 1), (0x990C, 1),
        (0x8800, 1), (0x8801, 0x10), (0x8802, 32), (0x8803, 32),
        (0x8202, 0xF0), (0x8282, 0x0F), (0x8303, 0x0F),
        (0x87F0, 0xAA), (0x87E2, 0x00),
        (0xB8, 0x55), (0xB9, 0x55), (0x8000, 0x80), (0x71, 4),
    ):
        main += store(address, value)
    main += bytes.fromhex("06 00 05 68 fd")  # EI 0; HALT; JR T,HALT
    assert entry + len(main) <= 0x200 or entry >= 0x300
    cart[entry:entry + len(main)] = main

    # INT4 samples A and swaps plane order for the following visible frame.
    front = store(0x8030, 0)
    back = store(0x8030, 0x80)
    irq = before_irq + bytes.fromhex("c1 b0 00 21 c9 cc 10")  # LD A,($00b0); AND A,$10
    irq += bytes((0x66, len(back) + 2)) + back + bytes((0x68, len(front))) + front
    irq += store(0xBC, 0x80) + store(0xBA, 0) + bytes((0x07,))
    cart[0x200:0x200 + len(irq)] = irq
    return cart


def flash():
    cart = diagnostic()
    # Fill the data sectors so erase tests catch a wrong range anywhere.
    pattern = bytes((i * 37 + 11) & 255 for i in range(256))
    cart[0x10000:] = pattern * ((len(cart) - 0x10000) // len(pattern))
    # Program an 8 KiB top-boot sector through the actual cartridge bus.
    witness = bytearray()
    unlock = store(0x205555, 0xAA) + store(0x202AAA, 0x55)
    witness += unlock + store(0x205555, 0xA0) + store(0x278100, 0x35)
    witness += bytes((0x05, 0x68, 0xFD))
    cart[0x40:0x40 + len(witness)] = witness
    for marked in (0x77FFF, 0x78000, 0x78100, 0x79FFF, 0x7A000, 0x7FFFF):
        cart[marked] = 0xF7
    return cart


def boot_pair():
    # The cartridge checks for a startup value left in RAM by firmware.
    # An unsupported opcode makes reaching the trap observable to the runner.
    startup = bytes.fromhex("1d 80 02 20 c1 00 40 21 c9 cc 80 6e 01 01")
    entry = 0x300
    movement = bytes.fromhex(
        "c1 b0 00 21 c9 cc 08 "  # LD A,($00b0); AND A,Right
        "66 04 21 28 68 02 "     # JR Z,left; LD A,40; JR T,write
        "21 20 f1 02 88 41"      # left: LD A,32; write: LD ($8802),A
    )
    cart = diagnostic(entry, startup, movement)
    cart[:0x40] = bytes(0x40)
    cart[0x1c:0x20] = (0x200000 + entry).to_bytes(4, "little")
    cart[0x23] = 0x10
    cart[0x24:0x30] = b"BOOT WITNESS"
    cart[0x280] = 0x0e    # RET; prove firmware installed a usable stack.
    firmware = bytearray(b"\xff" * 0x10000)
    bootstrap = bytes.fromhex(
        "60 12 "           # JR F,trap (falls through)
        "47 00 6c 00 00 "  # LD XSP,$6c00 before handing off to the cart
        "21 a5 "           # LD A,$a5
        "f1 00 40 41 "     # LD ($4000),A
        "e2 1c 00 20 20 "  # LD XWA,($20001c)
        "b0 d8 "           # JP T,(XWA)
        "01"               # trap
    )
    firmware[0x100:0x100 + len(bootstrap)] = bootstrap
    firmware[0xff00:0xff03] = bytes.fromhex("00 01 ff")
    firmware[0xff2c:0xff30] = bytes.fromhex("00 02 20 00")
    return firmware, cart


def progress_pair(cart):
    cart = bytearray(cart)
    # Write different flash values for A and B, then display the programmed
    # state by reading through the cartridge bus in the same guest program.
    entry = 0x1000
    slot = 0x278100
    irq = bytearray()
    for button, value in ((0x10, 0xfe), (0x20, 0xfc)):
        program = (store(0x205555, 0xaa) + store(0x202aaa, 0x55) +
                   store(0x205555, 0xa0) + store(slot, value))
        irq += bytes.fromhex("c1 b0 00 21 c9 cc") + bytes((button, 0x66, len(program)))
        irq += program
    red = store(0x83e0, 0x0f)
    show = bytes.fromhex("c2 00 81 27 21 c9 cc 01") + bytes((0x6e, len(red))) + red
    irq += show + bytes((0x07,))
    code = bytes.fromhex("47 00 70 00 00") + show  # LD XSP,$7000; show restored value
    code += store(0x8000, 0x80) + store(0x71, 4) + bytes.fromhex("06 00 05 68 fd")
    cart[0x1c:0x20] = (0x200000 + entry).to_bytes(4, "little")
    cart[entry:entry + len(code)] = code
    cart[0x200:0x200 + len(irq)] = irq
    return cart


if __name__ == "__main__":
    (root := Path(sys.argv[1])).mkdir(parents=True, exist_ok=True)
    (root / "color-diagnostic.ngc").write_bytes(diagnostic())
    (root / "flash-witness.ngc").write_bytes(flash())
    bios, cart = boot_pair()
    (root / "geosatchel-boot.bios").write_bytes(bios)
    (root / "boot-witness.ngc").write_bytes(cart)
    (root / "progress-witness.ngc").write_bytes(progress_pair(cart))
