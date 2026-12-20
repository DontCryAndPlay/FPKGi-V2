#!/usr/bin/env python3
"""Runs assets/gnm/nv12_cs.ll's logic on the host (x86 JIT, llvmlite): the AMDGPU buffer intrinsics become calls into Python,
with the GCN raw buffer range check (offset >= num_records: load 0, store dropped). Compares every pixel with the conversion
formula (within 1) at a few sizes, and checks nothing is written past the target. Usage: gnm_shader_check.py [nv12_cs.ll]"""
import ctypes, os, random, re, struct, sys
import llvmlite.binding as llvm
llvm.initialize(); llvm.initialize_native_target(); llvm.initialize_native_asmprinter()
src = open(sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'assets', 'gnm', 'nv12_cs.ll')).read()
src = re.sub(r'^target triple.*$', '', src, flags=re.M)
src = re.sub(r'^declare .*@llvm\.amdgcn\..*$', '', src, flags=re.M)
src = src.replace('amdgpu_cs ', '').replace(' inreg', '')
src = src.replace('@llvm.amdgcn.s.buffer.load.i32', '@sld_i').replace('@llvm.amdgcn.s.buffer.load.f32', '@sld_f')
src = src.replace('@llvm.amdgcn.raw.buffer.load.i32', '@rld').replace('@llvm.amdgcn.raw.buffer.store.v4i32', '@rst')
src += '''
declare i32 @h_ld(i32, i32, i32)
declare void @h_st(i32, i32, i32, i32, i32, i32, i32)
define i32 @sld_i(<4 x i32> %d, i32 %o, i32 %c) { %a = extractelement <4 x i32> %d, i32 0
  %n = extractelement <4 x i32> %d, i32 2
  %r = call i32 @h_ld(i32 %a, i32 %n, i32 %o)
  ret i32 %r }
define float @sld_f(<4 x i32> %d, i32 %o, i32 %c) { %i = call i32 @sld_i(<4 x i32> %d, i32 %o, i32 0)
  %f = bitcast i32 %i to float
  ret float %f }
define i32 @rld(<4 x i32> %d, i32 %o, i32 %s, i32 %c) { %r = call i32 @sld_i(<4 x i32> %d, i32 %o, i32 0)
  ret i32 %r }
define void @rst(<4 x i32> %v, <4 x i32> %d, i32 %o, i32 %s, i32 %c) { %a = extractelement <4 x i32> %d, i32 0
  %n = extractelement <4 x i32> %d, i32 2
  %v0 = extractelement <4 x i32> %v, i32 0
  %v1 = extractelement <4 x i32> %v, i32 1
  %v2 = extractelement <4 x i32> %v, i32 2
  %v3 = extractelement <4 x i32> %v, i32 3
  call void @h_st(i32 %a, i32 %n, i32 %o, i32 %v0, i32 %v1, i32 %v2, i32 %v3)
  ret void }
'''
bufs = {}
LD = ctypes.CFUNCTYPE(ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32)
ST = ctypes.CFUNCTYPE(None, *[ctypes.c_uint32] * 7)
def h_ld(a, n, o):
    return struct.unpack_from('<I', bufs[a], o)[0] if o < n else 0   # dword loads: aligned and inside when o < n here
def h_st(a, n, o, *v):
    if o < n:  # GCN: a raw store past num_records is dropped
        struct.pack_into('<4I', bufs[a], o, *v)
ld, st = LD(h_ld), ST(h_st)
llvm.add_symbol('h_ld', ctypes.cast(ld, ctypes.c_void_p).value)
llvm.add_symbol('h_st', ctypes.cast(st, ctypes.c_void_p).value)
mod = llvm.parse_assembly(src); mod.verify()
ee = llvm.create_mcjit_compiler(mod, llvm.Target.from_default_triple().create_target_machine())
ee.finalize_object()
V4 = ctypes.c_uint32 * 4
# main(<4 x i32> src, dst, cb, gx, row, tid): vectors by value, so a wrapper with scalars (descriptor word 0: the buffer's key)
wrap = llvm.parse_assembly('''
declare void @main(<4 x i32>, <4 x i32>, <4 x i32>, i32, i32, i32)
define void @run(i32 %sn, i32 %dn, i32 %gx, i32 %row, i32 %tid) {
  %s0 = insertelement <4 x i32> <i32 1, i32 0, i32 0, i32 0>, i32 %sn, i32 2
  %d0 = insertelement <4 x i32> <i32 2, i32 0, i32 0, i32 0>, i32 %dn, i32 2
  call void @main(<4 x i32> %s0, <4 x i32> %d0, <4 x i32> <i32 3, i32 0, i32 256, i32 0>, i32 %gx, i32 %row, i32 %tid)
  ret void }''')
ee.add_module(wrap); ee.finalize_object()
run = ctypes.CFUNCTYPE(None, *[ctypes.c_uint32] * 5)(ee.get_function_address('run'))

def ref(Y, UV, pitch, w, h, k, dpitch):
    ky, yoff, rv, gu, gv, bu = k
    f32 = lambda x: struct.unpack('<f', struct.pack('<f', x))[0]
    out = {}
    sat = lambda c: min(max(c, 0.0), 1.0)
    for r in range(h):
        for x in range(w):
            y = ky * (Y[r * pitch + x] / 255.0 - yoff)
            u = UV[(r // 2) * pitch + (x & ~1)] / 255.0 - 0.5
            v = UV[(r // 2) * pitch + (x & ~1) + 1] / 255.0 - 0.5
            c = [y + rv * v, y + gu * u + gv * v, y + bu * u]
            out[(r, x)] = [int(sat(t) * 255.0 + 0.5) for t in c]
    return out

random.seed(1)
bad = 0
for (w, h) in ((64, 4), (70, 5), (854, 3), (1920, 2)):
    pitch = (w + 255) & ~255
    dpitch = (w + 63) & ~63
    uvOff = pitch * ((h + 15) & ~15)
    Y = bytes(random.randrange(256) for _ in range(pitch * h))
    UV = bytes(random.randrange(256) for _ in range(pitch * ((h + 1) // 2)))
    srcb = bytearray(uvOff + len(UV)); srcb[:len(Y)] = Y; srcb[uvOff:] = UV
    dstb = bytearray(dpitch * h * 4 + 64)
    k = (1.164383, 16 / 255.0, 1.792741, -0.213249, -0.532909, 2.112402)
    cb = bytearray(256); struct.pack_into('<5I6f', cb, 0, pitch, uvOff, dpitch, w, h, *k)
    bufs.update({1: srcb, 2: dstb, 3: cb})
    groups = (w + 255) // 256
    for row in range(h + 1):  # one row past the picture: must write nothing
        for gx in range(groups + 1):
            for tid in range(64):
                run(len(srcb), dpitch * h * 4, gx, row, tid)
    exp = ref(Y, UV, pitch, w, h, k, dpitch)
    for (r, x), c in exp.items():
        got = dstb[(r * dpitch + x) * 4:(r * dpitch + x) * 4 + 4]
        if any(abs(got[i] - c[i]) > 1 for i in range(3)) or got[3] != 255:
            bad += 1
    tail = dstb[dpitch * h * 4:]
    assert not any(tail), 'wrote past the target'
    print('gnm_shader_check: %dx%d %s' % (w, h, 'ok' if not bad else '%d pixels wrong' % bad))
sys.exit(1 if bad else 0)
