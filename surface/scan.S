// scan.S: size_t vt_scan_ascii(const uint8_t *p, size_t n)
//
// Length of the leading run of printable ASCII (0x20..0x7e) in p[0..n).
// vt_feed prints such runs without stepping the state machine per byte.
// Same result as vt_scan_ascii_c in vt.c. Never reads outside p[0..n).

#if defined(__arm64__) && !defined(VT_NO_ASM)

    .text
    .p2align 4
    .globl _vt_scan_ascii
_vt_scan_ascii:
    mov     x2, x0                      // x2 = start, x0 = current
    add     x3, x0, x1                  // x3 = end
    movi    v1.16b, #0x20
    movi    v2.16b, #0x5e               // 0x7e - 0x20

Lblock:                                 // 16 bytes at a time
    sub     x4, x3, x0
    cmp     x4, #16
    b.lo    Ltail
    ldr     q0, [x0]
    sub     v0.16b, v0.16b, v1.16b      // printable bytes become 0..0x5e
    cmhi    v0.16b, v0.16b, v2.16b      // 0xff where not printable
    shrn    v0.8b, v0.8h, #4            // 4 mask bits per byte
    fmov    x5, d0
    cbnz    x5, Lfound
    add     x0, x0, #16
    b       Lblock

Lfound:
    rbit    x5, x5
    clz     x5, x5                      // bit index of the first bad byte
    add     x0, x0, x5, lsr #2
    b       Ldone

Ltail:                                  // fewer than 16 left
    cbz     x4, Ldone
    ldrb    w5, [x0]
    sub     w5, w5, #0x20
    cmp     w5, #0x5e
    b.hi    Ldone
    add     x0, x0, #1
    sub     x4, x4, #1
    b       Ltail

Ldone:
    sub     x0, x0, x2
    ret

#endif
