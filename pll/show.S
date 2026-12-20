// GPU772 only. Addresses below are kernel-relative, assembled at 0x2d00.
// ssize_t show(struct device *dev, struct device_attribute *attr, char *buf)
stp x29, x30, [sp, #-80]!
mov x29, sp
stp x19, x20, [sp, #16]
stp x21, x22, [sp, #32]
mov x19, x0
mov x20, x2

// devfreq.dev.parent -> platform device -> devfreq_data_mif
ldr x0, [x19]
cbz x0, unavailable
bl 0x37274c     // dev_get_drvdata
cbz x0, unavailable
mov x21, x0
ldr x9, [x21, #8]
add x9, x9, #0x38
cmp x9, x19
b.ne unavailable
ldrb w9, [x21, #0x68]
cbz w9, unavailable
add x0, x21, #0x28
bl 0x87bf70     // mutex_trylock, same lock as mif_target
cbz w0, busy

mov x22, #-19
ldr x9, [x21, #0x70]    // driver's existing TOPC mapping
cbz x9, release
tst x9, #0xfff
b.ne release
mov x22, #-11
ldr w10, [x9, #0x1008]  // TOPC PAUSE, same bits as waiting_pause
tst w10, #0x70000
b.ne release
ldr w3, [x9, #0x414]
tst w3, #0x0f000000
b.ne release
ldr w4, [x9, #0x214]
ldr w5, [x9, #0x150]
dsb ld
ldr w6, [x9, #0x150]
ldr w7, [x9, #0x214]
ldr w8, [x9, #0x414]
ldr w10, [x9, #0x1008]
dsb ld
tst w10, #0x70000
b.ne release
cmp w3, w8
b.ne release
cmp w4, w7
b.ne release
cmp w5, w6
b.ne release
stp w5, w4, [sp, #48]
str w3, [sp, #56]
mov x22, #0

release:
add x0, x21, #0x28
bl 0x87c008     // mutex_unlock
cbnz x22, error
ldp w3, w4, [sp, #48]
ldr w5, [sp, #56]
mov x0, x20
mov x1, #64
adr x2, format
bl 0x29002c     // scnprintf
sxtw x0, w0
b done
error:
mov x0, x22
b done
busy:
mov x0, #-11    // EAGAIN
b done
unavailable:
mov x0, #-19    // ENODEV
done:
ldp x21, x22, [sp, #32]
ldp x19, x20, [sp, #16]
ldp x29, x30, [sp], #80
ret
format:
nop             // builder replaces this placeholder with the format string
