; FPKGi V2: NV12 -> RGBA8 compute shader for the trailer frames, our own code, compiled with the open LLVM AMDGPU backend (gfx701).
; User SGPRs: s0-3 source buffer (Y plane, then UV at uvOffset; raw, byte offsets), s4-7 target buffer (RGBA texels), s8-11 constants.
; Constants (bytes): 0 yPitch, 4 uvOffset, 8 dstPitch (texels), 12 width, 16 height, 20 ky, 24 yoff, 28 rv, 32 gu, 36 gv, 40 bu (floats).
; 64 threads a group along x; one thread converts 4 horizontal pixels (one dword of Y, one dword of UV = two U/V pairs).
; gnm: user_sgpr=12 tgid=xy threads=64,1,1
target triple = "amdgcn--"

declare i32 @llvm.amdgcn.s.buffer.load.i32(<4 x i32>, i32, i32 immarg)
declare float @llvm.amdgcn.s.buffer.load.f32(<4 x i32>, i32, i32 immarg)
declare i32 @llvm.amdgcn.raw.buffer.load.i32(<4 x i32>, i32, i32, i32 immarg)
declare void @llvm.amdgcn.raw.buffer.store.v4i32(<4 x i32>, <4 x i32>, i32, i32, i32 immarg)
declare float @llvm.maxnum.f32(float, float)
declare float @llvm.minnum.f32(float, float)

; one byte of a dword as 0..1
define internal float @byte(i32 %w, i32 %shift) alwaysinline {
  %s = lshr i32 %w, %shift
  %b = and i32 %s, 255
  %f = uitofp i32 %b to float
  %r = fmul float %f, 0x3F70101020000000 ; 1/255
  ret float %r
}

; 0..1 -> 0..255 rounded, clamped
define internal i32 @to8(float %v) alwaysinline {
  %lo = call float @llvm.maxnum.f32(float %v, float 0.0)
  %c = call float @llvm.minnum.f32(float %lo, float 1.0)
  %s = fmul float %c, 255.0
  %h = fadd float %s, 0.5
  %i = fptoui float %h to i32
  ret i32 %i
}

define internal i32 @pack(float %y, float %u, float %v, float %rv, float %gu, float %gv, float %bu) alwaysinline {
  %rvv = fmul float %rv, %v
  %r = fadd float %y, %rvv
  %guu = fmul float %gu, %u
  %gvv = fmul float %gv, %v
  %g0 = fadd float %y, %guu
  %g = fadd float %g0, %gvv
  %buu = fmul float %bu, %u
  %b = fadd float %y, %buu
  %r8 = call i32 @to8(float %r)
  %g8 = call i32 @to8(float %g)
  %b8 = call i32 @to8(float %b)
  %g8s = shl i32 %g8, 8
  %b8s = shl i32 %b8, 16
  %rg = or i32 %r8, %g8s
  %rgb = or i32 %rg, %b8s
  %rgba = or i32 %rgb, -16777216 ; 0xFF000000
  ret i32 %rgba
}

; s12 / s13: the work group's x and y (COMPUTE_PGM_RSRC2 USER_SGPR 12, TGID_X_EN, TGID_Y_EN); v0: the thread's x in the group.
define amdgpu_cs void @main(<4 x i32> inreg %src, <4 x i32> inreg %dst, <4 x i32> inreg %cb, i32 inreg %gx, i32 inreg %row, i32 %tid) #0 {
entry:
  %gx64 = shl i32 %gx, 6
  %idx = add i32 %gx64, %tid
  %x4 = shl i32 %idx, 2
  %yPitch = call i32 @llvm.amdgcn.s.buffer.load.i32(<4 x i32> %cb, i32 0, i32 0)
  %uvOffset = call i32 @llvm.amdgcn.s.buffer.load.i32(<4 x i32> %cb, i32 4, i32 0)
  %dstPitch = call i32 @llvm.amdgcn.s.buffer.load.i32(<4 x i32> %cb, i32 8, i32 0)
  %width = call i32 @llvm.amdgcn.s.buffer.load.i32(<4 x i32> %cb, i32 12, i32 0)
  %height = call i32 @llvm.amdgcn.s.buffer.load.i32(<4 x i32> %cb, i32 16, i32 0)
  %inx = icmp ult i32 %x4, %width
  %iny = icmp ult i32 %row, %height
  %in = and i1 %inx, %iny
  %ky = call float @llvm.amdgcn.s.buffer.load.f32(<4 x i32> %cb, i32 20, i32 0)
  %yoff = call float @llvm.amdgcn.s.buffer.load.f32(<4 x i32> %cb, i32 24, i32 0)
  %rv = call float @llvm.amdgcn.s.buffer.load.f32(<4 x i32> %cb, i32 28, i32 0)
  %gu = call float @llvm.amdgcn.s.buffer.load.f32(<4 x i32> %cb, i32 32, i32 0)
  %gv = call float @llvm.amdgcn.s.buffer.load.f32(<4 x i32> %cb, i32 36, i32 0)
  %bu = call float @llvm.amdgcn.s.buffer.load.f32(<4 x i32> %cb, i32 40, i32 0)
  %yrow = mul i32 %row, %yPitch
  %yoffs = add i32 %yrow, %x4
  %ys = call i32 @llvm.amdgcn.raw.buffer.load.i32(<4 x i32> %src, i32 %yoffs, i32 0, i32 0)
  %crow = lshr i32 %row, 1
  %crowb = mul i32 %crow, %yPitch
  %cbase = add i32 %uvOffset, %crowb
  %coffs = add i32 %cbase, %x4
  %uvs = call i32 @llvm.amdgcn.raw.buffer.load.i32(<4 x i32> %src, i32 %coffs, i32 0, i32 0)
  %u0b = call float @byte(i32 %uvs, i32 0)
  %v0b = call float @byte(i32 %uvs, i32 8)
  %u1b = call float @byte(i32 %uvs, i32 16)
  %v1b = call float @byte(i32 %uvs, i32 24)
  %u0 = fsub float %u0b, 0.5
  %v0 = fsub float %v0b, 0.5
  %u1 = fsub float %u1b, 0.5
  %v1 = fsub float %v1b, 0.5
  %y0b = call float @byte(i32 %ys, i32 0)
  %y1b = call float @byte(i32 %ys, i32 8)
  %y2b = call float @byte(i32 %ys, i32 16)
  %y3b = call float @byte(i32 %ys, i32 24)
  %y0o = fsub float %y0b, %yoff
  %y1o = fsub float %y1b, %yoff
  %y2o = fsub float %y2b, %yoff
  %y3o = fsub float %y3b, %yoff
  %y0 = fmul float %y0o, %ky
  %y1 = fmul float %y1o, %ky
  %y2 = fmul float %y2o, %ky
  %y3 = fmul float %y3o, %ky
  %p0 = call i32 @pack(float %y0, float %u0, float %v0, float %rv, float %gu, float %gv, float %bu)
  %p1 = call i32 @pack(float %y1, float %u0, float %v0, float %rv, float %gu, float %gv, float %bu)
  %p2 = call i32 @pack(float %y2, float %u1, float %v1, float %rv, float %gu, float %gv, float %bu)
  %p3 = call i32 @pack(float %y3, float %u1, float %v1, float %rv, float %gu, float %gv, float %bu)
  %q0 = insertelement <4 x i32> undef, i32 %p0, i32 0
  %q1 = insertelement <4 x i32> %q0, i32 %p1, i32 1
  %q2 = insertelement <4 x i32> %q1, i32 %p2, i32 2
  %q3 = insertelement <4 x i32> %q2, i32 %p3, i32 3
  %drow = mul i32 %row, %dstPitch
  %dtex = add i32 %drow, %x4
  %doffs0 = shl i32 %dtex, 2
  ; outside the picture: an offset past the buffer's records, which the hardware drops (no branch: LLVM 14 can't select one here)
  %doffs = select i1 %in, i32 %doffs0, i32 -16
  call void @llvm.amdgcn.raw.buffer.store.v4i32(<4 x i32> %q3, <4 x i32> %dst, i32 %doffs, i32 0, i32 0)
  ret void
}

; f32 denormals flushed (FLOAT_MODE 0xC0, as the GPU's default for shaders)
attributes #0 = { "denormal-fp-math-f32"="preserve-sign,preserve-sign" }
