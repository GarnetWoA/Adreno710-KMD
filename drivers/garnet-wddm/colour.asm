@localsize 4, 8, 1
@wgid(r48.x)
@invocationid(r0.x)
; One BGRA pixel, pitches 5120 and 4880. High address words always zero.
shl.b r0.z, r48.x, 2
shl.b r0.w, r48.y, 3
mov.u32u32 r1.y, 0
mov.u32u32 r1.w, 0
add.u r0.x, r0.x, r0.z
add.u r0.y, r0.y, r0.w
mov.u32u32 r2.y, 5120
mov.u32u32 r2.z, 4880
shl.b r0.x, r0.x, 2
mul.u24 r1.x, r0.y, r2.y
mul.u24 r1.z, r0.y, r2.z
mov.u32u32 r2.y, 0xc1200000
mov.u32u32 r2.z, 0xc5200000
add.u r1.x, r1.x, r0.x
add.u r1.z, r1.z, r0.x
mov.u32u32 r3.y, 0
mov.u32u32 r3.w, 0
add.u r1.x, r1.x, r2.y
add.u r1.z, r1.z, r2.z
mov.u32u32 r4.y, 0
(rpt5)nop
ldg.u32 r2.x, g[r1.x], 1
mov.u32u32 r5.x, 0xca001000
mov.u32u32 r5.y, 0xca002000
mov.u32u32 r5.z, 0xca003000
mov.u32u32 r5.w, 0xff000000
(sy)and.b r3.x, r2.x, 255
shr.b r3.z, r2.x, 8
shr.b r4.x, r2.x, 16
and.b r2.x, r2.x, r5.w
shl.b r3.x, r3.x, 4
and.b r3.z, r3.z, 255
and.b r4.x, r4.x, 255
nop
add.u r3.x, r3.x, r5.x
shl.b r3.z, r3.z, 4
shl.b r4.x, r4.x, 4
mov.u32u32 r5.x, 0xca004000
nop
add.u r3.z, r3.z, r5.y
add.u r4.x, r4.x, r5.z
(rpt5)nop
ldg.u32 r6.x, g[r3.x], 3
ldg.u32 r7.x, g[r3.z], 3
ldg.u32 r8.x, g[r4.x], 3
mov.u32u32 r5.y, 0xca008000
mov.u32u32 r5.z, 0xca00c000
mov.u32u32 r5.w, 4095
(sy)add.u r6.x, r6.x, r7.x
add.u r6.y, r6.y, r7.y
add.u r6.z, r6.z, r7.z
nop
add.u r6.x, r6.x, r8.x
add.u r6.y, r6.y, r8.y
add.u r6.z, r6.z, r8.z
nop
ashr.b r6.x, r6.x, 12
ashr.b r6.y, r6.y, 12
ashr.b r6.z, r6.z, 12
nop
max.s r6.x, r6.x, 0
max.s r6.y, r6.y, 0
max.s r6.z, r6.z, 0
nop
min.s r6.x, r6.x, r5.w
min.s r6.y, r6.y, r5.w
min.s r6.z, r6.z, r5.w
nop
shl.b r6.x, r6.x, 2
shl.b r6.y, r6.y, 2
shl.b r6.z, r6.z, 2
nop
add.u r3.x, r6.x, r5.x
add.u r3.z, r6.y, r5.y
add.u r4.x, r6.z, r5.z
(rpt5)nop
ldg.u32 r6.x, g[r3.x], 1
ldg.u32 r6.y, g[r3.z], 1
ldg.u32 r6.z, g[r4.x], 1
(sy)shl.b r6.y, r6.y, 8
shl.b r6.z, r6.z, 16
or.b r2.x, r2.x, r6.x
(rpt2)nop
or.b r6.y, r6.y, r6.z
(rpt3)nop
or.b r2.x, r2.x, r6.y
(rpt5)nop
stg.u32 g[r1.z], r2.x, 1
end
nop
