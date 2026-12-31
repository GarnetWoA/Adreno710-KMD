@localsize 4, 8, 1
@wgid(r48.x)
@invocationid(r0.x)
; One panel pixel from a smaller source, bilinear, then colour.asm from its first table address on.
; Same integers as dp_scale_part(): position Q19, weights 0..256, two channels per word. Never reads past the last row or column.
; copy.c replaces 0x5ca1ab0N (N = 1..7: step, start, last of x; of y; source pitch) and, without a colour transform, the two marked nops.
shl.b r0.z, r48.x, 2
shl.b r0.w, r48.y, 3
mov.u32u32 r1.y, 0
mov.u32u32 r1.w, 0
add.u r0.x, r0.x, r0.z
add.u r0.y, r0.y, r0.w
mov.u32u32 r2.x, 0x5ca1ab01
mov.u32u32 r2.y, 0x5ca1ab04
mov.u32u32 r2.z, 4880
nop
mul.u24 r4.x, r0.x, r2.x
mul.u24 r4.z, r0.y, r2.y
mul.u24 r1.z, r0.y, r2.z
shl.b r0.x, r0.x, 2
mov.u32u32 r2.x, 0x5ca1ab02
mov.u32u32 r2.y, 0x5ca1ab05
mov.u32u32 r2.z, 0xc5200000
add.u r1.z, r1.z, r0.x
add.u r4.x, r4.x, r2.x
add.u r4.z, r4.z, r2.y
mov.u32u32 r2.x, 0x5ca1ab03
add.u r1.z, r1.z, r2.z
max.s r4.x, r4.x, 0
max.s r4.z, r4.z, 0
mov.u32u32 r2.y, 0x5ca1ab06
mov.u32u32 r3.z, 0x5ca1ab07
shr.b r5.x, r4.x, 19
shr.b r5.y, r4.z, 19
mov.u32u32 r3.y, 0
mov.u32u32 r3.w, 0
min.u r5.x, r5.x, r2.x
min.u r5.y, r5.y, r2.y
mov.u32u32 r4.y, 0
mov.u32u32 r5.w, 0xc1200000
shl.b r6.x, r5.x, 19
shl.b r6.y, r5.y, 19
shl.b r5.x, r5.x, 2
mul.u24 r1.x, r5.y, r3.z
sub.u r6.x, r4.x, r6.x
sub.u r6.y, r4.z, r6.y
nop
add.u r1.x, r1.x, r5.x
shr.b r6.x, r6.x, 11
shr.b r6.y, r6.y, 11
nop
add.u r1.x, r1.x, r5.w
min.u r6.x, r6.x, 256
min.u r6.y, r6.y, 256
nop
add.u r3.x, r1.x, r3.z
sub.u r6.z, 256, r6.x
sub.u r6.w, 256, r6.y
mov.u32u32 r5.x, 0x00ff00ff
mov.u32u32 r5.y, 0x00800080
ldg.u32 r7.x, g[r1.x], 2
nop
ldg.u32 r8.x, g[r3.x], 2
(sy)shr.b r7.z, r7.x, 8
shr.b r7.w, r7.y, 8
shr.b r8.z, r8.x, 8
shr.b r8.w, r8.y, 8
and.b r7.z, r7.z, r5.x
and.b r7.w, r7.w, r5.x
and.b r8.z, r8.z, r5.x
and.b r8.w, r8.w, r5.x
and.b r7.x, r7.x, r5.x
and.b r7.y, r7.y, r5.x
and.b r8.x, r8.x, r5.x
and.b r8.y, r8.y, r5.x
mul.u24 r7.x, r7.x, r6.w
mul.u24 r7.y, r7.y, r6.w
mul.u24 r8.x, r8.x, r6.y
mul.u24 r8.y, r8.y, r6.y
mul.u24 r7.z, r7.z, r6.w
mul.u24 r7.w, r7.w, r6.w
mul.u24 r8.z, r8.z, r6.y
mul.u24 r8.w, r8.w, r6.y
add.u r7.x, r7.x, r8.x
add.u r7.y, r7.y, r8.y
add.u r7.z, r7.z, r8.z
add.u r7.w, r7.w, r8.w
add.u r7.x, r7.x, r5.y
add.u r7.y, r7.y, r5.y
add.u r7.z, r7.z, r5.y
add.u r7.w, r7.w, r5.y
shr.b r7.x, r7.x, 8
shr.b r7.y, r7.y, 8
shr.b r7.z, r7.z, 8
shr.b r7.w, r7.w, 8
and.b r7.x, r7.x, r5.x
and.b r7.y, r7.y, r5.x
and.b r7.z, r7.z, r5.x
and.b r7.w, r7.w, r5.x
mul.u24 r7.x, r7.x, r6.z
mul.u24 r7.y, r7.y, r6.x
mul.u24 r7.z, r7.z, r6.z
mul.u24 r7.w, r7.w, r6.x
nop
add.u r7.x, r7.x, r7.y
nop
add.u r7.z, r7.z, r7.w
nop
add.u r7.x, r7.x, r5.y
nop
add.u r7.z, r7.z, r5.y
mov.u32u32 r5.z, 0xff00ff00
shr.b r7.x, r7.x, 8
(rpt2)nop
and.b r2.x, r7.x, r5.x
and.b r7.z, r7.z, r5.z
(rpt2)nop
or.b r2.x, r2.x, r7.z
(rpt5)nop
; Without a colour transform: the last stg and end go here.
nop
nop
