#!/usr/bin/env python3
"""Offers VK_EXT_robustness2 on AMD (and Intel) GPUs in MetalVulkan's MoltenVK.

    patch-moltenvk-robustness2.py <libMoltenVK.dylib>

DXVK 3 requires robustBufferAccess2 and nullDescriptor. MetalVulkan's MoltenVK
bounds-checks buffers in the shader on every GPU, but reports the features only on
Apple GPUs, which return zero for null and out-of-range textures. AMD GPUs return zero
as well (measured on an RX 6950 XT for reads, samples, texel buffers, 3D textures and
empty argument buffer slots), so the x86_64 code that copies isAppleGPU into the three
features is changed to copy 1:

    cmp  $VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES, %eax
    jne  <next>
    movzbl <isAppleGPU>(%rbx), %eax   ->  xor %eax,%eax; inc %eax
    mov  %eax, 0x10(%r14)             robustBufferAccess2
    mov  %eax, 0x14(%r14)             robustImageAccess2
    mov  %eax, 0x18(%r14)             nullDescriptor

The arm64 code (Apple GPUs, which report them already) is left as it is. Running it
again changes nothing.
"""
import re
import subprocess
import sys

path = sys.argv[1]
data = bytearray(open(path, "rb").read())

# cmp $1000286000,%eax; jne rel32; <4-byte load>; the three stores
pattern = re.compile(
    rb"\x3d\x30\x27\x9f\x3b\x0f\x85....(\x0f\xb6\x43.|\x31\xc0\xff\xc0)"
    rb"\x41\x89\x46\x10\x41\x89\x46\x14\x41\x89\x46\x18",
    re.S,
)
hits = list(pattern.finditer(data))
if len(hits) != 1:
    sys.exit(f"==> {path}: expected one robustness2 feature query, found {len(hits)}")

load = hits[0].start(1)
if data[load:load + 4] == b"\x31\xc0\xff\xc0":
    print(f"{path}: robustness2 already offered")
    sys.exit(0)

data[load:load + 4] = b"\x31\xc0\xff\xc0"
open(path, "wb").write(data)
subprocess.run(["codesign", "-f", "-s", "-", path], check=True, capture_output=True)
print(f"{path}: robustness2 offered on every GPU")
