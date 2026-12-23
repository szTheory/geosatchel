#!/usr/bin/env python3
"""Generate original diagnostic cartridges with no external assets."""
from pathlib import Path
import sys


def store(address, value):
    if address < 0x100:
        return bytes((0x08, address, value))
    operands = address.to_bytes(2 if address < 0x10000 else 3, "little")
    return bytes((0xF1 if len(operands) == 2 else 0xF2,)) + operands + bytes((0x00, value))


def diagnostic(entry=0x40, startup=b"", before_irq=b"", original=False):
    cart = bytearray(b"\xff" * (512 * 1024))
    cart[:7] = b"GSDI" + bytes((1, 2 if original else 1, 1))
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
    scene = (
        (0x9108, 1), (0x990C, 1),
        (0x8800, 1), (0x8801, 0x10), (0x8802, 32), (0x8803, 32),
    )
    palette = ((0x8101, 1), (0x8111, 3)) if original else (
        (0x8202, 0xF0), (0x8282, 0x0F), (0x8303, 0x0F),
        (0x87F0, 0xAA), (0x87E2, 0x00),
    )
    timing_and_sound = (
        (0xB8, 0x55), (0xB9, 0x55), (0x8000, 0x80), (0x71, 4),
    )
    for address, value in scene + palette + timing_and_sound:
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


def original_pair():
    # The cart traps if it did not see the marker written by the reset program.
    check_boot = bytes.fromhex("c1 00 40 21 c9 cc 80 6e 01 01")
    cart = diagnostic(startup=check_boot, original=True)
    firmware = bytearray(b"\xff" * 0x10000)
    firmware[:5] = b"GSK1\x01"
    startup = store(0x4000, 0x80) + bytes.fromhex("1b 40 00 20")  # JP $200040
    firmware[0x100:0x100 + len(startup)] = startup
    firmware[0xff00:0xff03] = bytes.fromhex("00 01 ff")
    firmware[0xff2c:0xff2f] = bytes.fromhex("00 02 20")
    return firmware, cart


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


def interrupt_priority_service():
    # INTLVSET uses B3 for the level and C3 for the interrupt selector.
    program = bytearray.fromhex("02 17 03 28 29")  # PUSH SR; LDF 3; PUSH WA,BC
    for interrupt, (register, high) in enumerate((
        (0x70, False), (0x71, True), (0x73, False), (0x73, True),
        (0x74, False), (0x74, True), (0x79, False), (0x79, True),
        (0x7a, False), (0x7a, True),
    )):
        update = bytearray.fromhex("ca cc 07")  # AND B,7
        if high:
            update += bytes.fromhex("ca 82") * 4  # ADD B,B; move level to high nibble
        update += bytes((0xc0, register, 0x21))   # LD A,(register)
        update += bytes((0xc9, 0xcc, 0x0f if high else 0xf0))
        update += bytes.fromhex("ca 81")          # ADD A,B; the fields do not overlap
        update += bytes((0xf0, register, 0x41))   # LD (register),A
        update += bytes.fromhex("49 48 03 0e")   # POP BC,WA,SR; RET
        program += bytes((0xcb, 0xcf, interrupt, 0x6e, len(update)))
        program += update
    program += bytes.fromhex("49 48 03 0e")       # Unknown interrupt; preserve state
    return program


def boot_pair():
    # The cartridge checks for a startup value left in RAM by firmware.
    # An unsupported opcode makes reaching the trap observable to the runner.
    startup = bytes.fromhex("1d 80 02 20 c1 00 40 21 c9 cc 80 6e 01 01")
    startup += bytes.fromhex("40 00 02 20 00 f1 cc 6f 60")  # Install INT4 handler.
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
        "47 00 6c 00 00 "  # LD XSP,$6c00 before handing off to the cart
        "21 a5 "           # LD A,$a5
        "f1 00 40 41 "     # LD ($4000),A
        "40 80 01 ff 00 "  # Default user interrupt handler: RETI
        "f1 cc 6f 60 "     # INT4 (vertical blank)
        "f1 d0 6f 60 "     # INT5 (sound CPU)
        "f1 d4 6f 60 "     # INTT0
        "f1 d8 6f 60 "     # INTT1
    )
    bootstrap += store(0x6f84, 0x40) + store(0x6f87, 1)  # Cold power-on, English.
    bootstrap += store(0x6f91, 0x10) + store(0x6f95, 0x10)
    bootstrap += store(0x8000, 0x80) + store(0x71, 2)
    bootstrap += bytes.fromhex(
        "e2 1c 00 20 20 "  # LD XWA,($20001c)
        "b0 d8 "           # JP T,(XWA)
    )
    bootstrap = bytes((0x60, len(bootstrap))) + bootstrap + b"\x01"  # JR F,trap
    firmware[0x100:0x100 + len(bootstrap)] = bootstrap
    firmware[0x180] = 0x07
    for vector, stub, user_vector in (
        (0xff2c, 0x190, 0xcc), (0xff30, 0x1b0, 0xd0),
        (0xff40, 0x440, 0xd4), (0xff44, 0x460, 0xd8),
    ):
        # Preserve XWA and the original interrupt stack while transferring
        # control to the cartridge's user vector. Its handler ends with RETI.
        dispatch = b"\x38"  # PUSH XWA
        if vector == 0xff2c:
            dispatch += bytes.fromhex("c0 b0 21 f1 82 6f 41")  # Refresh BIOS joypad state.
        dispatch += bytes((0xe1, user_vector, 0x6f, 0x20, 0x38)) + bytes.fromhex(
            "af 04 20 0f 04 00"  # LD XWA,(XSP+4); RETD 4
        )
        firmware[stub:stub + len(dispatch)] = dispatch
        firmware[vector:vector + 4] = (0xff0000 + stub).to_bytes(4, "little")
    # CLOCKGEARSET accepts the native full-speed, no-auto-speedup mode.
    # Trap other requests until the machine models a variable CPU clock.
    clockgearset = bytes.fromhex(
        "02 17 03 ca d8 6e 06 cb d8 6e 02 03 0e 03 01"
    )
    firmware[0x1e0:0x1e0 + len(clockgearset)] = clockgearset
    firmware[0xfe04:0xfe08] = (0xff01e0).to_bytes(4, "little")
    intlvset = interrupt_priority_service()
    firmware[0x200:0x200 + len(intlvset)] = intlvset
    firmware[0xfe10:0xfe14] = (0xff0200).to_bytes(4, "little")
    # GEMODESET supports the native Color mode of this firmware.
    color_mode = store(0x87f0, 0xaa) + store(0x87e2, 0) + store(0x6f95, 0x10)
    gemodeset = bytes.fromhex("02 17 03 c9 cf 10")  # PUSH SR; LDF 3; CP A,$10
    gemodeset += bytes((0x6e, len(color_mode) + 2)) + color_mode
    gemodeset += bytes.fromhex("03 0e 03 01")  # POP SR; RET or unsupported-mode trap
    firmware[0x400:0x400 + len(gemodeset)] = gemodeset
    firmware[0xfe38:0xfe3c] = (0xff0400).to_bytes(4, "little")
    firmware[0xff00:0xff03] = bytes.fromhex("00 01 ff")
    return firmware, cart


def progress_pair(cart, slot=0x278100, base=0x200000):
    cart = bytearray(cart)
    # Write different flash values for A and B, then display the programmed
    # state by reading through the cartridge bus in the same guest program.
    entry = 0x1000
    irq = bytearray()
    for button, value in ((0x10, 0xfe), (0x20, 0xfc)):
        program = (store(base + 0x5555, 0xaa) + store(base + 0x2aaa, 0x55) +
                   store(base + 0x5555, 0xa0) + store(slot, value))
        irq += bytes.fromhex("c1 b0 00 21 c9 cc") + bytes((button, 0x66, len(program)))
        irq += program
    # Option writes the clock hour without touching flash or the BIOS settings.
    clock = store(0x94, 0x12)
    irq += bytes.fromhex("c1 b0 00 21 c9 cc 40 66") + bytes((len(clock),)) + clock
    red = store(0x83e0, 0x0f)
    show = b"\xc2" + slot.to_bytes(3, "little") + bytes.fromhex("21 c9 cc 01")
    show += bytes((0x6e, len(red))) + red
    irq += show + bytes((0x07,))
    code = bytes.fromhex("47 00 70 00 00") + show  # LD XSP,$7000; show restored value
    code += bytes.fromhex("40 00 02 20 00 f1 cc 6f 60")  # Install INT4 handler.
    code += store(0x8000, 0x80) + store(0x71, 4) + bytes.fromhex("06 00 05 68 fd")
    cart[0x1c:0x20] = (0x200000 + entry).to_bytes(4, "little")
    cart[entry:entry + len(code)] = code
    cart[0x200:0x200 + len(irq)] = irq
    return cart


def lag_pair(cart, delay, flash=False):
    """React to a held A after `delay` vblanks. With flash=True the reaction
    programs a flash byte before it changes the palette, so a run-ahead
    speculative reaction can be checked for a discarded write."""
    cart = bytearray(cart)
    entry = 0x1000
    irq = bytearray()

    def jr(condition):
        irq.extend((condition, 0))
        return len(irq) - 1

    def patch(index, target):
        delta = target - (index + 1)
        assert -128 <= delta <= 127
        irq[index] = delta & 0xFF

    # INT4: while A is held, decrement palette entry $83e2; at zero, react.
    irq += bytes.fromhex("c1 b0 00 21 c9 cc 10")      # LD A,($00b0); AND A,A
    not_pressed = jr(0x66)                             # JR Z, done
    irq += bytes.fromhex("c1 e2 83 3a 01")             # SUB ($83e2),1 (writes back)
    not_zero = jr(0x6E)                                # JR NZ, done
    if flash:
        base, slot = 0x200000, 0x278100
        irq += store(base + 0x5555, 0xAA) + store(base + 0x2AAA, 0x55)
        irq += store(base + 0x5555, 0xA0) + store(slot, 0xFE)
    irq += store(0x83E0, 0x0F)                         # reaction: red backdrop
    done = len(irq)
    patch(not_pressed, done)
    patch(not_zero, done)
    irq += b"\x07"                                     # RETI
    cart[0x200:0x200 + len(irq)] = irq
    cart[0x200:0x200 + len(irq)] = irq

    # The progress startup establishes the display and palette. Add the
    # counter seed before it; the reaction above changes the backdrop.
    slot = 0x278100
    show = b"\xc2" + slot.to_bytes(3, "little") + bytes.fromhex("21 c9 cc 01")
    red = store(0x83E0, 0x0F)
    show += bytes((0x6E, len(red))) + red
    code = bytes.fromhex("47 00 70 00 00") + store(0x83E2, delay) + show
    code += bytes.fromhex("40 00 02 20 00 f1 cc 6f 60")  # Install INT4 handler.
    code += store(0x8000, 0x80) + store(0x71, 4) + bytes.fromhex("06 00 05 68 fd")
    cart[0x1c:0x20] = (0x200000 + entry).to_bytes(4, "little")
    cart[entry:entry + len(code)] = code
    return cart


def control_active_pair():
    """Cycle the backdrop palette every vblank with no input.

    The sweep's matched control must stay quiet on every authored fixture but
    this one, so `--plant control-active` has a real change to detect.
    """
    bios, cart = boot_pair()
    cart = progress_pair(cart)
    irq = bytearray(bytes.fromhex("c1 e0 83 3a 01"))  # LD A,($83e0); SUB (mem),1
    jump = len(irq)
    irq += bytes((0x6E, 0))                            # JR NZ, done
    irq += store(0x83E0, 0xFF)                         # reset the backdrop cycle
    done = len(irq)
    irq[jump + 1] = (done - (jump + 2)) & 0xFF
    irq += b"\x07"                                     # RETI
    cart[0x200:0x200 + len(irq)] = irq
    return bios, cart


def console_pair():
    """The console journey: first-time setup, power-off, restore and resume.

    A fresh launch runs setup, records witness 0x02, writes the RAM marker and
    ends in a busy spin (a halting cart would consume the pending power-on NMI
    too early). Power-off arrives as the 0xff20 NMI, which sets the standby
    bytes io[0xb8]/io[0xb9] and halts. A restored launch sees the marker,
    skips setup (witness 0x01) and keeps the play sentinel at 0x6f20.
    """
    cart = bytearray(b"\xff" * (512 * 1024))
    cart[:0x40] = bytes(0x40)
    cart[0x1c:0x20] = (0x200300).to_bytes(4, "little")
    cart[0x23] = 0x10
    cart[0x24:0x24 + len(b"CONSOLE WITNESS")] = b"CONSOLE WITNESS"
    irq = bytes.fromhex(
        "c1 b0 00 21 c9 cc 10 66 0e "
        "c1 20 6f 21 c9 cf 00 6e 13 f1 20 6f 00 5a "
        "c1 b0 00 21 c9 cc 20 66 05 f1 20 6f 00 5b "
        "c1 20 6f 21 c9 cf 00 66 04 f1 e0 83 41 07"
    )
    cart[0x200:0x200 + len(irq)] = irq
    entry = bytes.fromhex(
        "47 00 70 00 00 "
        "c1 00 6f 21 c9 cf 5a 66 11 "
        "f1 10 6f 00 02 f1 e0 83 00 02 f1 00 6f 00 5a "
        "68 0a "
        "f1 10 6f 00 01 f1 e0 83 00 01 "
        "40 00 02 20 00 f1 cc 6f 60 "
        "f1 00 80 00 80 08 71 04 06 00 68 fe"
    )
    cart[0x300:0x300 + len(entry)] = entry

    firmware = bytearray(b"\xff" * 0x10000)
    firmware[0xff00:0xff03] = bytes.fromhex("00 01 ff")
    firmware[0xff20:0xff24] = bytes.fromhex("c0 01 ff 00")
    firmware[0xff2c:0xff30] = bytes.fromhex("80 01 ff 00")
    firmware[0x0100:0x0105] = bytes.fromhex("47 00 6c 00 00")
    firmware[0x0105:0x0108] = bytes.fromhex("08 b3 04")
    firmware[0x0108:0x010f] = bytes.fromhex("e2 1c 00 20 20 b0 d8")
    dispatch = bytes.fromhex(
        "38 c0 b0 21 f1 82 6f 41 e1 cc 6f 20 38 af 04 20 0f 04 00"
    )
    firmware[0x0180:0x0180 + len(dispatch)] = dispatch
    handler = bytes.fromhex(
        "c1 b8 00 21 c9 cf aa 66 07 08 b8 aa 08 b9 aa 05 "
        "08 b8 00 08 b9 00 1b 00 01 ff"
    )
    firmware[0x01c0:0x01c0 + len(handler)] = handler
    return firmware, cart


def console_foreign(firmware):
    """The witness firmware with one unreferenced byte changed, so the digest
    differs but the behavior is identical for the wrong-BIOS refusal test."""
    foreign = bytearray(firmware)
    foreign[0x8000] = 0x42
    return bytes(foreign)


if __name__ == "__main__":
    (root := Path(sys.argv[1])).mkdir(parents=True, exist_ok=True)
    (root / "color-diagnostic.ngc").write_bytes(diagnostic())
    (root / "flash-witness.ngc").write_bytes(flash())
    original_bios, original_cart = original_pair()
    (root / "original-diagnostic.bios").write_bytes(original_bios)
    (root / "original-diagnostic.ngp").write_bytes(original_cart)
    bios, cart = boot_pair()
    (root / "geosatchel-boot.bios").write_bytes(bios)
    (root / "boot-witness.ngc").write_bytes(cart)
    (root / "progress-witness.ngc").write_bytes(progress_pair(cart))
    (root / "lag3-witness.ngc").write_bytes(lag_pair(progress_pair(cart), 3))
    (root / "lag6-witness.ngc").write_bytes(lag_pair(progress_pair(cart), 6))
    (root / "flash-lag3-witness.ngc").write_bytes(lag_pair(progress_pair(cart), 3, flash=True))
    (root / "control-active.ngc").write_bytes(control_active_pair()[1])
    console_bios, console_cart = console_pair()
    (root / "console-witness.bios").write_bytes(console_bios)
    (root / "console-witness.ngc").write_bytes(console_cart)
    (root / "console-foreign.bios").write_bytes(console_foreign(console_bios))
    full_cart = cart + b"\xff" * len(cart)
    (root / "progress-8mbit-witness.ngc").write_bytes(progress_pair(full_cart, 0x2fa100))
    for name, copies, slot, base in (("16mbit", 4, 0x3fa100, 0x200000),
                                     ("32mbit", 8, 0x9fa100, 0x800000)):
        padded = cart + b"\xff" * (len(cart) * (copies - 1))
        (root / f"progress-{name}-witness.ngc").write_bytes(progress_pair(padded, slot, base))
