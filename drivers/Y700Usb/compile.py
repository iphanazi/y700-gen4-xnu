#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile drivers/Y700Usb (Y700Usb + UsbInput) into /w/out/y700-usb using the reference build container."""
import json
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, '/project/tools/build-support')
import drivers as ref

OUT = Path('/w/out/y700-usb')
HERE = Path('/w/drivers/Y700Usb')

# U4 (Codex round 9): in a hand-off boot the role step only looks (UsbHandoff.h handoffSnapshotDevice, handoffEnsureRole; their behaviour is tested in
# Y700UsbHostH2/tests/h2_test.cpp). Here that Y700Usb.cpp goes through them: the recovery and the GCC block reset have no other caller.
import re
def role_wiring(src):
    code = re.sub(r'//[^\n]*', '', src)
    for what, want in ((r'\bblockResetDwc3\s*\(', 2), (r'\brecoverDeviceRole\s*\(', 2), (r'\bkGccUsb30Bcr\b', 4), (r'\bhandoffSnapshotDevice\s*\(\s*gArgs\.handoff == 1ULL, s\.gctl, s\.gsts\)', 1),
                       (r'\bconst bool handoff = gArgs\.handoff == 1ULL;\s*const bool ok = y700usb::handoffEnsureRole\(core, handoff, \[&\] \{ return recoverDeviceRole\(gdscWasCollapsed\); \}\);', 1)):
        if (n := len(re.findall(what, code))) != want: return f'{what}: {n} times, not {want}'
    body = code[code.index('bool recoverDeviceRole('):code.index('bool ensureDeviceRole(')]
    return None if 'blockResetDwc3()' in body else 'the block reset is called outside recoverDeviceRole'
_src = (HERE / 'Y700Usb.cpp').read_text()
if bad := role_wiring(_src): sys.exit(f'Y700Usb.cpp: hand-off role step: {bad}')
for name, a, b in (('snapshot by PRTCAPDIR only', 'y700usb::handoffSnapshotDevice(gArgs.handoff == 1ULL, s.gctl, s.gsts)', 'dwc3::roleOf(s.gctl) == dwc3::ROLE_DEVICE'),
                   ('recovery called directly', 'if (!ensureDeviceRole(false)) return false;', 'if (!recoverDeviceRole(false)) return false;'),
                   ('block reset in the bring-up', 'if (!ensureDeviceRole(false)) return false;', 'if (!blockResetDwc3()) return false;')):
    if _src.count(a) != 1 or not role_wiring(_src.replace(a, b)): sys.exit(f'role_wiring does not catch: {name}')
print('ok   Y700Usb.cpp: hand-off boots only look at the role (3 mutations caught)')

# Ensure IOKit/hid headers are staged in ref.INCLUDE for Y700UsbKeyboardHID (IOHIDDevice).
# IOKit/network headers too, for UsbNet.cpp (the network build's IOEthernetController).
ref.sdk_headers()
# Two builds of the same kext (com.unixnu.driver.Y700Usb), from the same Y700Usb.cpp:
#   out/y700-usb/Y700Usb.json      the default: UsbNetStub.cpp, no IONetworkingFamily library, so every collection that links
#                                  Y700Usb today (kc-touchusb, kc-gpu, kc-deskgpu*, ...) links exactly as before;
#   out/y700-usb/net/Y700Usb.json  the network build (y700-usb-net=1 works): UsbNet.cpp's Y700UsbNet (an IOEthernetController),
#                                  IONetworkingFamily as a library and its vtable checked; only for collections that have the family.
NET_OUT = OUT / 'net'
ref.compile_driver(
    'Y700Usb',
    [HERE / 'Y700Usb.cpp', HERE / 'UsbInput.cpp', HERE / 'UsbNetStub.cpp'],
    [ref.INCLUDE, HERE],
    descriptor=HERE / 'Y700Usb.json',
    destination=OUT,
)
base_spec = json.loads((HERE / 'Y700Usb.json').read_text())
net_spec = dict(base_spec)
net_spec['libraries'] = dict(sorted({**base_spec['libraries'], 'com.apple.iokit.IONetworkingFamily': '1.0.0b1'}.items()))
base_vtables = base_spec['vtable'] if isinstance(base_spec['vtable'], list) else [base_spec['vtable']]
net_spec['vtable'] = base_vtables + [{
    'class': 'Y700UsbNet', 'base': 'IOEthernetController', 'base_kext': 'com.apple.iokit.IONetworkingFamily',
    'slots': 400, 'ignore_slots': [16]}]
NET_OUT.mkdir(parents=True, exist_ok=True)
net_desc_src = NET_OUT / 'Y700Usb.src.json'
net_desc_src.write_text(json.dumps(net_spec, indent=2) + '\n')
ref.compile_driver(
    'Y700Usb',
    [HERE / 'Y700Usb.cpp', HERE / 'UsbInput.cpp', HERE / 'UsbNet.cpp'],
    [ref.INCLUDE, HERE],
    descriptor=net_desc_src,
    destination=NET_OUT,
)
net_desc_src.unlink()

# Normalize descriptor "objects" paths to be relative to each descriptor (matching mkcollection.py --native).
for dest in (OUT, NET_OUT):
    desc_path = dest / 'Y700Usb.json'
    spec = json.loads(desc_path.read_text())
    spec['objects'] = 'Y700Usb/objects.json'
    obj_list_path = dest / 'Y700Usb/objects.json'
    objs = [Path(p).name for p in json.loads(obj_list_path.read_text())]
    obj_list_path.write_text(json.dumps(objs, indent=1) + '\n')
    desc_path.write_text(json.dumps(spec, indent=2) + '\n')
if 'IONetworkingFamily' in (OUT / 'Y700Usb.json').read_text():
    sys.exit('the default Y700Usb.json must not depend on IONetworkingFamily')

# Safety audit on the compiled object(s) and UsbInput sources:
# 1. No smc/hvc hypervisor/EL3 calls in any object.
# 2. No storage/block or RPMh symbols in any object.
# 3. UsbInput.{h,cpp}, UsbInputParser.h and UsbInputMouse.h must be strictly software/HID-only:
#    - Must NEVER include hardware/MMIO/PMIC/SMMU headers (Y700UsbHw.h, Y700PmicReset.h,
#      Dwc3*, SmmuStream.h, IODeviceMemory.h, pexpert.h).
#    - Must NEVER contain any hardware MMIO/PMIC/SPMI/SMMU/PHY base address from Y700UsbHw.h.
#    - UsbInput.o must NEVER reference IODeviceMemory/IOMemoryMap/IOPlatformExpert/boot-arg/panic-hook
#      symbols and must contain ZERO mrs/msr/smc/hvc instructions.
import re

FORBIDDEN_SYMS = ('IOBlockStorage', 'IOStorage', 'IOMedia', 'piano_rpmh')
USB_INPUT_FORBIDDEN_SYMS = (
    'IODeviceMemory', 'IOMemoryMap', 'IOPlatformExpert', 'y700_usb_log_',
    'y700_usb_set_panic_drain', 'PE_parse_boot_argn', 'releasePtn3222Reset', 'planSmmuStream',
)
USB_INPUT_FORBIDDEN_INCLUDE_RE = re.compile(
    r'^\s*#\s*include\s*[<"].*(?:y700usbhw|y700pmicreset|dwc3|smmustream|iodevicememory|pexpert).*["\>]',
    re.IGNORECASE | re.MULTILINE,
)
HEX_LIT_RE = re.compile(r"\b(0x[0-9a-f][0-9a-f']*)[uUlL]*\b", re.IGNORECASE)

def extract_large_hex_values(text: str) -> set[int]:
    # Normalize numeric values (>= 0x100000), stripping C++ integer suffixes (U/UL/ULL) and digit separators.
    vals = set()
    for m in HEX_LIT_RE.findall(text):
        v = int(m.replace("'", ""), 16)
        if v >= 0x100000:
            vals.add(v)
    return vals

FORBIDDEN_HW_ADDRS = extract_large_hex_values((HERE / 'Y700UsbHw.h').read_text()) | {
    0x00100000, 0x01fc0000, 0x088e3000, 0x0a600000, 0x0a6f8800,
    0x0c400000, 0x0c500000, 0x0c580000, 0x0f100000, 0x15000000, 0x16520000,
}
for src_name in ('UsbInput.h', 'UsbInput.cpp', 'UsbInputParser.h', 'UsbInputMouse.h', 'UsbNet.h', 'UsbNet.cpp', 'UsbNetStub.cpp'):
    src_text = (HERE / src_name).read_text()
    bad_inc = USB_INPUT_FORBIDDEN_INCLUDE_RE.findall(src_text)
    if bad_inc:
        sys.exit(f'{src_name}: forbidden hardware header include(s): {bad_inc}')
    src_hex = extract_large_hex_values(src_text)
    bad_addr = sorted(hex(v) for v in (src_hex & FORBIDDEN_HW_ADDRS))
    if bad_addr:
        sys.exit(f'{src_name}: forbidden hardware MMIO/PMIC address literal(s): {bad_addr}')

audited_objs = set()
for obj in sorted((OUT / 'Y700Usb').glob('*.o')) + sorted((NET_OUT / 'Y700Usb').glob('*.o')):
    audited_objs.add(str(obj.relative_to(OUT)))
    code = subprocess.run(
        ['/usr/lib/llvm-21/bin/llvm-objdump', '-d', '--no-show-raw-insn', str(obj)],
        check=True, capture_output=True, text=True,
    ).stdout
    bad_insns = [line for line in code.splitlines() if line.split()[1:2] in (['smc'], ['hvc'])]
    if bad_insns:
        sys.exit(f'{obj.name}: forbidden hypervisor/firmware instruction: {bad_insns[0]}')
    undef = subprocess.run(
        ['/usr/lib/llvm-21/bin/llvm-nm', '-u', '-j', str(obj)],
        check=True, capture_output=True, text=True,
    ).stdout.split()
    bad_syms = [s for s in undef if any(x in s for x in FORBIDDEN_SYMS)]
    if bad_syms:
        sys.exit(f'{obj.name}: forbidden undefined symbol(s): {bad_syms}')
    if obj.name in ('UsbInput.o', 'UsbNet.o', 'UsbNetStub.o'):
        bad_sys = [line for line in code.splitlines() if line.split()[1:2] in (['mrs'], ['msr'])]
        if bad_sys:
            sys.exit(f'{obj.name}: forbidden system-register instruction: {bad_sys[0]}')
        bad_hw = [s for s in undef if any(x in s for x in USB_INPUT_FORBIDDEN_SYMS)]
        if bad_hw:
            sys.exit(f'{obj.name}: forbidden MMIO/hardware/PMIC symbol(s): {bad_hw}')
    print(f'{obj.relative_to(OUT)}: {len(undef)} undefined symbols, 0 smc/hvc instructions (audit PASS)')

for required_obj in ('Y700Usb/Y700Usb.o', 'Y700Usb/UsbInput.o', 'Y700Usb/UsbNetStub.o',
                     'net/Y700Usb/Y700Usb.o', 'net/Y700Usb/UsbInput.o', 'net/Y700Usb/UsbNet.o'):
    if required_obj not in audited_objs:
        sys.exit(f'missing required compiled object for safety audit: {required_obj}')
