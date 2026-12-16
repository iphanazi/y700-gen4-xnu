#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile drivers/Y700Touch into /w/out/y700-touch using Ref A's build container,
embed the SHA-256 verified NT36536 SRAM firmware into out/ (never in git),
and audit both source (with built-in negative mutation self-tests) and resulting
objects against K5d SRAM-only / zero-flash red lines."""
from __future__ import annotations
import hashlib
import json
import os
import re
import struct
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parent.parent
OUT = REPO_ROOT / 'out' / 'y700-touch'

DEFAULT_FW_PATH = Path('/y/inputs/firmware/y700-touch-20261213/novatek_nt36536_lenovo_elden_csot.bin')
EXPECTED_FW_SIZE = 253952
EXPECTED_FW_SHA256 = '413216d0e8738078414fa681262439ab6d1c181f02974215e0394f102fcc08dc'

FORBIDDEN_LITERALS = (
    '0x0c400000', '0xc400000', '0x0c500000', '0xc500000', '0x16520000',
    '0x15000000', 'piano_rpmh_write',
)
FORBIDDEN_FLASH_RE = re.compile(
    r'\b(?:flash_write|write_flash|erase_flash|flash_erase|sector_erase|block_erase|'
    r'chip_erase|page_program|spi_flash|update_firmware|verify_flash|flash_cmd|'
    r'flash_mode|nvt_write_flash|nvt_erase_flash|nvt_flash_[a-z0-9_]*)\b',
    re.IGNORECASE,
)
# Every hex literal in Novatek register/flash space (0x030001..0x03ffff, 0x130000..0x1fffff,
# 0x7f0000..0x7fffff) across ALL drivers/Y700Touch/*.[ch]* MUST be in this exact audited SRAM-only set.
ALLOWED_NVT_ADDRS = {
    0x130000,  # kNvtDlmSramEnd
    0x130900,  # kNvtEventBuf (read-only + reset_state clear + 0xae CRC/boot cmd)
    0x1fb104,  # kNvtChipVerTrim (TRIM_ID)
    0x1fb12c,  # kNvtEnbCasc (read-only cascade strap)
    0x1fb43e,  # kNvtSwRstN8 (bootloader reset 0x69)
    0x1fb50d,  # kNvtBootRdy (boot ready 0x01)
    0x1fc825,  # kNvtTxAutoCopyEn (cascade SRAM auto-copy 0x56)
    0x1fcc30,  # kNvtIlmDes
    0x1fcc34,  # kNvtIlmLen
    0x1fcc38,  # kNvtGIlmCrc
    0x1fcc40,  # kNvtDlmDes
    0x1fcc44,  # kNvtDlmLen
    0x1fcc48,  # kNvtGDlmCrc
    0x7fff80,  # kNvtEngRst (engineering reset 0x5a)
}
# Decimal literals in Novatek numeric ranges are rejected except the verified firmware image byte size.
ALLOWED_NVT_DEC = {EXPECTED_FW_SIZE}


_C_LEX_RE = re.compile(
    r'(?:u8|u|U|L)?R"([^\s()\\]{0,16})\(.*?\)\1"|'
    r'(?:u8|u|U|L)?"(?:\\.|[^"\\])*"|'
    r'/\*.*?\*/|'
    r'//[^\n]*|'
    r'\b0[xX][0-9a-fA-F][0-9a-fA-F\']*[uUlL]*|'
    r'\b0[bB][01][01\']*[uUlL]*|'
    r'\b[0-9][0-9\']*[uUlL]*|'
    r'(?:u8|u|U|L)?\'(?:\\.|[^\'\\])*\'',
    re.S,
)
_DIGRAPH_TRIGRAPH_RE = re.compile(r'%:|<%|%>|<:|:>|\?\?[=/\'()!<>-]')


def normalize_line_splices(text: str) -> str:
    """C/C++ Translation Phase 1/2: strip leading UTF-8 BOM and join backslash-newline splices."""
    if text.startswith('\ufeff'):
        text = text.lstrip('\ufeff')
    return re.sub(r'\\\r?\n', '', text)


def lex_strip(text: str, strip_strings: bool = False) -> str:
    """Single-pass, lexically accurate C/C++ Phase 2 (line-splice) + Phase 3 (comment/string) stripper.
    Joins escaped newlines FIRST, then tokenizes raw strings, normal strings, comments, and numeric
    literals (including C++14 digit separators like 1'000 or 0x03'f000u) BEFORE char literals."""
    text = normalize_line_splices(text)
    def repl(m: re.Match[str]) -> str:
        tok = m.group(0)
        if tok.startswith('/*') or tok.startswith('//'):
            return ' '
        if strip_strings:
            if tok.endswith('"'):
                return '""'
            if tok.endswith("'"):
                return "''"
        return tok
    return _C_LEX_RE.sub(repl, text)


def strip_c_comments(text: str) -> str:
    return lex_strip(text, strip_strings=False)


def strip_c_strings(text: str) -> str:
    return lex_strip(text, strip_strings=True)


def extract_function_body(code: str, sig_pattern: str) -> str | None:
    m = re.search(sig_pattern, code, flags=re.S)
    if not m:
        return None
    brace = code.find('{', m.end() - 1)
    if brace < 0:
        return None
    depth = 0
    in_str = False
    esc = False
    for idx in range(brace, len(code)):
        ch = code[idx]
        if in_str:
            if esc:
                esc = False
            elif ch == '\\':
                esc = True
            elif ch == '"':
                in_str = False
            continue
        if ch == '"':
            in_str = True
        elif ch == '{':
            depth += 1
        elif ch == '}':
            depth -= 1
            if depth == 0:
                return code[brace:idx + 1]
    return None


def check_no_firmware_in_repo(repo_root: Path) -> None:
    # 1. No *.bin or generated Y700TouchFwBlob.* in drivers/Y700Touch/.
    src_dir = repo_root / 'drivers' / 'Y700Touch'
    stray = list(src_dir.glob('*.bin')) + list(src_dir.glob('Y700TouchFwBlob.*'))
    if stray:
        sys.exit(f'FORBIDDEN: vendor firmware or generated blob found in source tree: {[p.name for p in stray]}')

    # 2. Repo-wide scan (excluding .git, out, __pycache__): vendor firmware must NEVER live in git
    #    (including hidden dotfiles such as `.vendor-fw`).
    skip_dirs = {'.git', 'out', '__pycache__'}
    for dirpath, dirnames, filenames in os.walk(repo_root):
        dirnames[:] = [d for d in dirnames if d not in skip_dirs]
        for fname in filenames:
            p = Path(dirpath) / fname
            if fname == 'novatek_nt36536_lenovo_elden_csot.bin' or fname.startswith('Y700TouchFwBlob.'):
                sys.exit(f'FORBIDDEN: vendor firmware/blob found in repo outside out/: {p.relative_to(repo_root)}')
            try:
                st = p.stat()
            except OSError:
                continue
            if st.st_size == EXPECTED_FW_SIZE:
                digest = hashlib.sha256(p.read_bytes()).hexdigest()
                if digest == EXPECTED_FW_SHA256:
                    sys.exit(f'FORBIDDEN: vendor firmware binary (SHA-256 match) found in repo: {p.relative_to(repo_root)}')


def verify_and_generate_fw_blob() -> Path:
    check_no_firmware_in_repo(REPO_ROOT)

    fw_path = Path(os.environ.get('Y700_TOUCH_FW', str(DEFAULT_FW_PATH)))
    if not fw_path.is_file():
        sys.exit(f'Missing NT36536 firmware binary (refusing to build): {fw_path}')

    fw_bytes = fw_path.read_bytes()
    if len(fw_bytes) != EXPECTED_FW_SIZE:
        sys.exit(f'NT36536 firmware size mismatch: got {len(fw_bytes)}, expected {EXPECTED_FW_SIZE} ({fw_path})')

    digest = hashlib.sha256(fw_bytes).hexdigest()
    if digest != EXPECTED_FW_SHA256:
        sys.exit(f'NT36536 firmware SHA-256 mismatch (refusing to build): got {digest}, expected {EXPECTED_FW_SHA256}')

    # Validate NT36536 header and prove every partition maps strictly into volatile ILM/DLM SRAM.
    if fw_bytes[-3:] != b'NVT':
        sys.exit('NT36536 firmware trailer missing NVT magic')
    if (fw_bytes[-4096] + fw_bytes[-4095]) & 0xff != 0xff:
        sys.exit('NT36536 firmware version complement checksum invalid')

    def u32(off: int) -> int:
        return struct.unpack_from('<I', fw_bytes, off)[0]

    header_end = u32(0)
    cascade = (fw_bytes[0x20] & 2) != 0
    if header_end < 0x30 or header_end > len(fw_bytes) or (header_end % 16) != 0:
        sys.exit(f'NT36536 firmware invalid header_end={header_end:#x}')

    limit = header_end
    for pos in range(0x30, header_end - 0x10 + 1, 0x10):
        if u32(pos + 4) and not u32(pos + 8):
            limit = pos + 0x10
            break
    if cascade and limit > header_end // 2:
        sys.exit(f'NT36536 firmware invalid cascade limit={limit:#x}')

    parts = []
    for i in range(2):
        pos = i * 12
        parts.append((u32(pos), u32(pos + 4), u32(pos + 8)))
    for pos in range(0x30, limit - 0x10 + 1, 0x10):
        sram, sz, ba = u32(pos), u32(pos + 4), u32(pos + 8)
        if sz:
            parts.append((ba, sram, sz))
    if cascade:
        pos = 2 * limit - 0x10
        sram, sz, ba = u32(pos), u32(pos + 4), u32(pos + 8)
        parts.append((ba, sram, sz))

    if len(parts) < 2:
        sys.exit('NT36536 firmware parsed fewer than 2 SRAM partitions')
    for idx, (ba, sram, sz) in enumerate(parts):
        nbytes = sz + 1
        end = sram + nbytes
        if ba + nbytes > len(fw_bytes):
            sys.exit(f'NT36536 firmware partition {idx} out of file bounds')
        in_ilm = (0x000000 <= sram) and (end <= 0x030000)
        in_dlm = (0x100000 <= sram) and (end <= 0x130000)
        if not (in_ilm or in_dlm):
            sys.exit(f'NT36536 firmware partition {idx} targets non-SRAM address {sram:#x}..{end:#x}')

    OUT.mkdir(parents=True, exist_ok=True)
    blob_c = OUT / 'Y700TouchFwBlob.c'
    sha_bytes = bytes.fromhex(digest)
    lines = [
        '/* Auto-generated into out/y700-touch/ at build time; NEVER commit to git. */',
        '#include <stdint.h>',
        f'const uint32_t y700_nt36536_fw_len = {len(fw_bytes)}u;',
        'const uint8_t y700_nt36536_fw_sha256[32] = {',
        '  ' + ', '.join(f'0x{b:02x}u' for b in sha_bytes[:16]) + ',',
        '  ' + ', '.join(f'0x{b:02x}u' for b in sha_bytes[16:]) + ',',
        '};',
        f'const uint8_t y700_nt36536_fw_data[{len(fw_bytes)}] = {{',
    ]
    for off in range(0, len(fw_bytes), 16):
        chunk = fw_bytes[off:off + 16]
        lines.append('  ' + ','.join(f'0x{b:02x}' for b in chunk) + ',')
    lines.append('};')
    blob_c.write_text('\n'.join(lines) + '\n')
    print(f'ok   NT36536 firmware verified ({len(fw_bytes)} bytes, sha256={digest}, {len(parts)} SRAM-only partitions)')
    return blob_c


def audit_source_texts(sources: dict[str, str]) -> list[str]:
    """Pure, tamper-resistant source audit across ALL drivers/Y700Touch/*.[ch]* files.
    Returns a list of violation strings (empty list == PASS)."""
    errors: list[str] = []

    def in_nvt_space(val: int) -> bool:
        return (
            (0x030001 <= val <= 0x03ffff) or
            (0x130000 <= val <= 0x1fffff) or
            (0x7f0000 <= val <= 0x7fffff)
        )

    # Precompute string-stripped Phase-2/3 code once per file for fast, consistent auditing.
    stripped_all = {fname: lex_strip(raw, strip_strings=True) for fname, raw in sorted(sources.items())}

    for fname, raw in sorted(sources.items()):
        code = strip_c_comments(raw)
        low_code = code.lower()
        for lit in FORBIDDEN_LITERALS:
            if lit in low_code:
                errors.append(f'{fname}: forbidden red-line literal found: {lit}')
        m_flash = FORBIDDEN_FLASH_RE.search(code)
        if m_flash:
            errors.append(f'{fname}: forbidden flash-programming identifier found: {m_flash.group(0)}')
        for m in re.finditer(r'fromPath\s*\(([^)]*)\)', code):
            if '"/chosen"' not in m.group(1):
                errors.append(f'{fname}: unexpected fromPath argument: {m.group(0)}')

        # Scan ALL source/header files (including GeniSpi.c/h) for digraphs/trigraphs and
        # hex/decimal Novatek-space literals (normalizing C++14 digit separators `'`).
        code_no_str = stripped_all[fname]
        m_dg = _DIGRAPH_TRIGRAPH_RE.search(code_no_str)
        if m_dg:
            errors.append(f'{fname}: forbidden C/C++ digraph or trigraph found: {m_dg.group(0)}')
        # Ban all #define/#undef in Y700Touch.cpp and Y700TouchHw.h (zero macros needed; prevents
        # redefining kIOMapReadOnly, true/false, mapMmio, kPin*, or safety helpers), and ban
        # overriding protected mapping/safety symbols in any other driver header/source.
        if fname in ('Y700Touch.cpp', 'Y700TouchHw.h'):
            if re.search(r'(?:^|\n)\s*#\s*(?:define|undef)\b', code_no_str):
                errors.append(f'{fname}: #define/#undef forbidden (prevents macro override of safety/MMIO symbols)')
        else:
            if re.search(
                r'(?:^|\n)\s*#\s*(?:define|undef)\s+'
                r'(?:kIOMapReadOnly|kIOMapAnywhere|kIOMapInhibitCache|true|false|'
                r'mapMmio|IODeviceMemory|withRange|nt36536WriteAddrAllowed|'
                r'kPin\w*|kGcc\w*|kQup1\w*|kSe4\w*|kTlmm\w*)\b',
                code_no_str,
            ):
                errors.append(f'{fname}: forbidden macro override of protected safety/MMIO symbol')
        for m in re.finditer(r'\b0[xX]([0-9a-fA-F][0-9a-fA-F\']*)[uUlL]*\b', code_no_str):
            val = int(m.group(1).replace("'", ''), 16)
            if in_nvt_space(val) and val not in ALLOWED_NVT_ADDRS:
                errors.append(f'{fname}: unaudited Novatek-space hex literal {m.group(0)} ({val:#x})')
        for m in re.finditer(r'(?<![A-Za-z0-9_.xX\'])\b([0-9][0-9\']*)[uUlL]*\b', code_no_str):
            s = m.group(1).replace("'", '')
            if s.startswith('0') and len(s) > 1:
                continue
            val = int(s, 10)
            allowed_dec = ALLOWED_NVT_DEC | ({254000} if fname == 'TouchHid.h' else set())
            if in_nvt_space(val) and val not in allowed_dec:
                errors.append(f'{fname}: unaudited Novatek-space decimal literal {m.group(0)} ({val:#x})')

    # Structural proofs on Y700Touch.cpp & Y700TouchHw.h.
    if 'Y700Touch.cpp' not in sources or 'Y700TouchHw.h' not in sources:
        errors.append('missing Y700Touch.cpp or Y700TouchHw.h in source audit set')
        return errors

    cpp_code = strip_c_comments(sources['Y700Touch.cpp'])
    hw_code = strip_c_comments(sources['Y700TouchHw.h'])

    # 1. Exact single-site spiXfer call contract: 1 set_page, 1 write_sram, 1 read_win.
    spi_xfer_ops = re.findall(r'\bspiXfer\s*\(\s*"([^"]+)"', cpp_code)
    total_spi_calls = len(re.findall(r'\bspiXfer\s*\(', cpp_code)) - 1  # subtract definition
    if total_spi_calls != len(spi_xfer_ops):
        errors.append(f'Y700Touch.cpp: unchecked spiXfer call count mismatch ({total_spi_calls} vs {len(spi_xfer_ops)})')
    if sorted(spi_xfer_ops) != ['read_win', 'set_page', 'write_sram']:
        errors.append(f'Y700Touch.cpp: spiXfer ops must be exactly 1x set_page, 1x write_sram, 1x read_win; got {spi_xfer_ops}')

    # 2. Prove the SOLE write_sram transfer lives inside nvtWriteChecked and is unconditionally
    #    dominated at top-level control flow by `if (!nt36536WriteAddrAllowed(addr, len, data)) { ... return ...; }`
    #    (cannot be wrapped inside `if (verbose)` or any outer conditional).
    write_fn = extract_function_body(cpp_code, r'\bint\s+nvtWriteChecked\s*\([^)]*\)\s*\{')
    if not write_fn:
        errors.append('Y700Touch.cpp: missing nvtWriteChecked() function definition')
    else:
        write_fn_no_str = lex_strip(write_fn, strip_strings=True)
        if '#' in write_fn_no_str:
            errors.append('Y700Touch.cpp: preprocessor directives (#if/#ifdef/#define) forbidden inside nvtWriteChecked()')
        m_ws = re.search(r'\bspiXfer\s*\(\s*"write_sram"', write_fn)
        if not m_ws:
            errors.append('Y700Touch.cpp: write_sram spiXfer must reside inside nvtWriteChecked()')
        else:
            prefix = write_fn[:m_ws.start()]
            # Enforce exact unconditional top-level entry of nvtWriteChecked:
            # opening '{', optional simple parameter-check early return, then IMMEDIATELY
            # `if (!nt36536WriteAddrAllowed(addr, len, data)) { <unconditional body with return> }`
            # with zero outer condition and zero inner conditional control flow (no if/?/switch/goto).
            top_guard_re = re.compile(
                r'^\{\s*'
                r'(?:if\s*\([^;{}]+\)\s*return\s+[^;{}]+;\s*)?'
                r'if\s*\(\s*!\s*nt36536WriteAddrAllowed\s*\(\s*addr\s*,\s*len\s*,\s*data\s*\)\s*\)\s*'
                r'(?:\{(?P<body1>[^{}]*)\}|(?P<body2>\breturn\b[^;{}]*;))',
                re.S,
            )
            m_guard = top_guard_re.match(prefix)
            if not m_guard:
                errors.append('Y700Touch.cpp: nvtWriteChecked() missing unconditional top-level nt36536WriteAddrAllowed(addr, len, data) early-return guard before write_sram')
            else:
                gbody = m_guard.group('body1') if m_guard.group('body1') is not None else m_guard.group('body2')
                gbody_no_str = lex_strip(gbody, strip_strings=True)
                has_uncond_return = re.search(r'(?:^|;)\s*return\s+[^;{}]+;', gbody_no_str) is not None
                has_branch = re.search(r'\b(?:if|else|switch|while|for|goto)\b|\?', gbody_no_str) is not None
                if not has_uncond_return or has_branch:
                    errors.append('Y700Touch.cpp: nvtWriteChecked() allowlist rejection block must execute an unconditional return statement without nested control flow')

    # 3. Prove nt36536WriteAddrAllowed in Y700TouchHw.h enforces SRAM bounds + switch default: return false.
    allow_fn = extract_function_body(hw_code, r'\binline\s+bool\s+nt36536WriteAddrAllowed\s*\([^)]*\)\s*\{')
    if not allow_fn:
        errors.append('Y700TouchHw.h: missing nt36536WriteAddrAllowed() definition')
    else:
        if '#' in lex_strip(allow_fn, strip_strings=True):
            errors.append('Y700TouchHw.h: preprocessor directives forbidden inside nt36536WriteAddrAllowed()')
        m_sram = re.search(r'\bnt36536SramRangeAllowed\s*\(\s*addr\s*,\s*len\s*\)', allow_fn)
        if not m_sram:
            errors.append('Y700TouchHw.h: nt36536WriteAddrAllowed() missing nt36536SramRangeAllowed(addr, len)')
        elif re.search(r'\breturn\s+true\s*;', allow_fn[:m_sram.start()]):
            errors.append('Y700TouchHw.h: nt36536WriteAddrAllowed() short-circuits return true before SRAM check')
        if not re.search(r'\bdefault\s*:\s*return\s+false\s*;', allow_fn):
            errors.append('Y700TouchHw.h: nt36536WriteAddrAllowed() missing fail-closed default: return false')

    # 4. Prove ALL SPI transfer identifier references across EVERY compiled source/header file
    #    (matching whole-word tokens `\bname\b` — NOT just `name(` — so parenthesized calls like
    #    `(geni_spi_transfer)(...)` or function-pointer aliases are also caught):
    #    - spiXfer: 4 total tokens in Y700Touch.cpp (1 def + 3 checked calls), 0 elsewhere.
    #    - gpioSpiTransfer: 2 total tokens in Y700Touch.cpp (1 def + 1 call inside spiXfer), 0 elsewhere.
    #    - geni_spi_transfer: 1 in GeniSpi.h (decl), 1 in GeniSpi.c (def, 0 internal refs),
    #      2 in Y700Touch.cpp (1 in runGeniLoopback, 1 in spiXfer), 0 elsewhere.
    spi_fn = extract_function_body(cpp_code, r'\bint\s+spiXfer\s*\([^)]*\)\s*\{')
    lb_fn = extract_function_body(cpp_code, r'\bbool\s+runGeniLoopback\s*\([^)]*\)\s*\{')
    cpp_no_str = lex_strip(sources['Y700Touch.cpp'], strip_strings=True)
    if len(re.findall(r'\bspiXfer\b', cpp_no_str)) != 4:
        errors.append('Y700Touch.cpp: unexpected spiXfer token count (expected 1 def + 3 checked calls)')
    gpio_xfer_tokens = len(re.findall(r'\bgpioSpiTransfer\b', cpp_no_str))
    if gpio_xfer_tokens != 2 or not spi_fn or len(re.findall(r'\bgpioSpiTransfer\s*\(', spi_fn)) != 1:
        errors.append(f'Y700Touch.cpp: gpioSpiTransfer must appear exactly twice (1 def + 1 call in spiXfer, found {gpio_xfer_tokens})')
    geni_xfer_tokens = len(re.findall(r'\bgeni_spi_transfer\b', cpp_no_str))
    if (geni_xfer_tokens != 2 or not spi_fn or not lb_fn or
            len(re.findall(r'\bgeni_spi_transfer\s*\(', spi_fn)) != 1 or
            len(re.findall(r'\bgeni_spi_transfer\s*\(', lb_fn)) != 1):
        errors.append(f'Y700Touch.cpp: geni_spi_transfer must appear exactly twice (runGeniLoopback + spiXfer, found {geni_xfer_tokens})')
    for fname, raw in sorted(sources.items()):
        c = lex_strip(raw, strip_strings=True)
        if fname != 'Y700Touch.cpp':
            if re.search(r'\bspiXfer\b', c):
                errors.append(f'{fname}: unexpected spiXfer reference outside Y700Touch.cpp')
            if re.search(r'\bgpioSpiTransfer\b', c):
                errors.append(f'{fname}: unexpected gpioSpiTransfer reference outside Y700Touch.cpp')
            g_cnt = len(re.findall(r'\bgeni_spi_transfer\b', c))
            expected_g = 1 if fname in ('GeniSpi.c', 'GeniSpi.h') else 0
            if g_cnt != expected_g:
                errors.append(f'{fname}: unexpected geni_spi_transfer reference count ({g_cnt}, expected {expected_g})')

    # 5. Strict read-only proof for GPIO 98 (kPinPanelRst, shared TDDI panel reset):
    #    - Verify exact immutable GPIO definitions in string-stripped Y700TouchHw.h (48..51, 162, 98).
    #    - Verify exact whole-word token counts across ALL string-stripped driver files.
    #    - Bijective pin-array proof on string-stripped function bodies (zero string-literal decoys,
    #      and catches BOTH `= {...}` and direct-list-init `{...}`):
    #        * runReadOnlyProbe(): exact kPinNums[6] = {kPinMiso, kPinMosi, kPinClk, kPinCs, kPinIrq, kPinPanelRst};
    #          and ZERO wr32() calls, ONLY read-only mapMmio(..., true) calls.
    #        * logSpi4Pins():      exact kPinNums[5] = {kPinMiso, kPinMosi, kPinClk, kPinCs, kPinIrq};
    #        * setupSpi4Bus():     exact kPins[5]    = {kPinMiso, kPinMosi, kPinClk, kPinCs, kPinIrq};
    hw_no_str = lex_strip(sources['Y700TouchHw.h'], strip_strings=True)
    expected_pins = {
        'kPinMiso': ('48', 3), 'kPinMosi': ('49', 3), 'kPinClk': ('50', 3),
        'kPinCs': ('51', 3), 'kPinIrq': ('162', 3), 'kPinPanelRst': ('98', 1),
    }
    for pname, (pnum, expected_cpp_refs) in expected_pins.items():
        if not re.search(rf'\bconstexpr\s+uint32_t\s+{pname}\s*=\s*{pnum}[uU]?\s*;', hw_no_str):
            errors.append(f'Y700TouchHw.h: {pname} must remain immutable constexpr {pnum}U')
        # Exact whole-word token counts across ALL driver files make ANY shadowing form
        # (=, brace-init {}, paren-init (), enum, #define, using) impossible without failing audit.
        for fname, raw in sorted(sources.items()):
            c = lex_strip(raw, strip_strings=True)
            tok_cnt = len(re.findall(rf'\b{pname}\b', c))
            if fname == 'Y700TouchHw.h':
                expected_toks = 1
            elif fname == 'Y700Touch.cpp':
                expected_toks = expected_cpp_refs
            else:
                expected_toks = 0
            if tok_cnt != expected_toks:
                errors.append(f'{fname}: unexpected {pname} token count ({tok_cnt}, expected {expected_toks}; shadowing/redeclaration forbidden)')
    probe_fn = extract_function_body(cpp_no_str, r'\bProbeResult\s+runReadOnlyProbe\s*\([^)]*\)\s*\{')
    log_pins_fn = extract_function_body(cpp_no_str, r'\bvoid\s+logSpi4Pins\s*\([^)]*\)\s*\{')
    setup_fn = extract_function_body(cpp_no_str, r'\bbool\s+setupSpi4Bus\s*\([^)]*\)\s*\{')

    panel_refs_all = len(re.findall(r'\bkPinPanelRst\b', cpp_no_str))
    panel_refs_probe = len(re.findall(r'\bkPinPanelRst\b', probe_fn)) if probe_fn else 0
    if not probe_fn or panel_refs_all == 0 or panel_refs_all != panel_refs_probe:
        errors.append(f'Y700Touch.cpp: kPinPanelRst must ONLY appear inside runReadOnlyProbe() (all={panel_refs_all}, probe={panel_refs_probe})')
    if probe_fn:
        if '#' in probe_fn:
            errors.append('Y700Touch.cpp: preprocessor directives forbidden inside runReadOnlyProbe()')
        if re.search(r'\bwr32\s*\(', probe_fn):
            errors.append('Y700Touch.cpp: runReadOnlyProbe() must contain ZERO wr32() calls')
        for m in re.finditer(r'\bmapMmio\s*\(', probe_fn):
            # Extract balanced argument list for each mapMmio(...) call in runReadOnlyProbe().
            depth = 1
            pos = m.end()
            while pos < len(probe_fn) and depth > 0:
                if probe_fn[pos] == '(':
                    depth += 1
                elif probe_fn[pos] == ')':
                    depth -= 1
                pos += 1
            args_txt = probe_fn[m.end():pos - 1].strip()
            if not re.search(r',\s*true\s*$', args_txt):
                errors.append(f'Y700Touch.cpp: runReadOnlyProbe() mapMmio must be read-only (true), got: mapMmio({args_txt})')

    def check_pin_array(fn_name: str, fn_body: str | None, arr_name: str, size: int,
                        want: list[str], expected_idx_uses: int) -> None:
        if not fn_body:
            errors.append(f'Y700Touch.cpp: missing {fn_name}() body for pin-array audit')
            return
        # Match BOTH `= { ... }` and direct-list-init `{ ... }` on string-stripped function body.
        pat = rf'\b(?:static\s+)?(?:constexpr|const)\s+uint32_t\s+{arr_name}\s*\[\s*{size}\s*\]\s*(?:=\s*)?\{{([^}}]*)\}}\s*;'
        matches = re.findall(pat, fn_body)
        if len(matches) != 1 or [x.strip() for x in matches[0].split(',')] != want:
            errors.append(f'Y700Touch.cpp: {fn_name}() {arr_name}[{size}] must be exact allowlist {{{", ".join(want)}}}; got {matches}')
        # Bijective array-token proof: every token of `arr_name` inside `fn_body` must be accounted
        # for by the 1 allowlisted declaration + `expected_idx_uses` indexed reads `arr_name[i]`,
        # making nested shadowing (regardless of type spelling) impossible.
        total_toks = len(re.findall(rf'\b{arr_name}\b', fn_body))
        idx_uses = len(re.findall(rf'\b{arr_name}\s*\[\s*i\s*\]', fn_body))
        if total_toks != 1 + expected_idx_uses or idx_uses != expected_idx_uses:
            errors.append(
                f'Y700Touch.cpp: {fn_name}() {arr_name} token bijection failed '
                f'(total={total_toks} want {1 + expected_idx_uses}, [i] uses={idx_uses} want {expected_idx_uses}; nested shadowing forbidden)'
            )

    check_pin_array('runReadOnlyProbe', probe_fn, 'kPinNums', 6, ['kPinMiso', 'kPinMosi', 'kPinClk', 'kPinCs', 'kPinIrq', 'kPinPanelRst'], 3)
    check_pin_array('logSpi4Pins', log_pins_fn, 'kPinNums', 5, ['kPinMiso', 'kPinMosi', 'kPinClk', 'kPinCs', 'kPinIrq'], 1)
    check_pin_array('setupSpi4Bus', setup_fn, 'kPins', 5, ['kPinMiso', 'kPinMosi', 'kPinClk', 'kPinCs', 'kPinIrq'], 2)

    # Also enforce global token counts of kPins (3), kPinNums (6), and kTlmmBasePa (2),
    # PLUS an exhaustive exact allowlist of ALL 10 mapMmio(...) calls and the sole
    # IODeviceMemory::withRange(...) inside mapMmio() across the ENTIRE driver.
    if len(re.findall(r'\bkPins\b', cpp_no_str)) != 3:
        errors.append('Y700Touch.cpp: unexpected global kPins token count (expected 3 inside setupSpi4Bus)')
    if len(re.findall(r'\bkPinNums\b', cpp_no_str)) != 6:
        errors.append('Y700Touch.cpp: unexpected global kPinNums token count (expected 6 across runReadOnlyProbe + logSpi4Pins)')
    if len(re.findall(r'\bkTlmmBasePa\b', cpp_no_str)) != 2:
        errors.append('Y700Touch.cpp: unexpected kTlmmBasePa count (expected exactly 1 in runReadOnlyProbe + 1 in setupSpi4Bus)')

    # Verify immutable MMIO base & size constants in Y700TouchHw.h AND bijective token counts
    # across ALL driver files (zero shadowing possible for any base, size, or stride constant).
    mmio_consts = (
        ('kGccBasePa',  '0x00100000ULL', 4),
        ('kGccBytes',   '0x60000ULL',    3),
        ('kQup1BasePa', '0x00ac0000ULL', 2),
        ('kQup1Bytes',  '0x2000ULL',     2),
        ('kSe4BasePa',  '0x00a90000ULL', 3),
        ('kSe4Bytes',   '0x4000ULL',     3),
        ('kTlmmBasePa', '0x0f100000ULL', 2),
        ('kTlmmStride', '0x1000ULL',     4),
    )
    for cname, cval, expected_cpp in mmio_consts:
        if not re.search(rf'\bconstexpr\s+uint64_t\s+{cname}\s*=\s*{cval}\s*;', hw_no_str):
            errors.append(f'Y700TouchHw.h: {cname} must remain immutable constexpr {cval}')
        for fname, c in stripped_all.items():
            cnt = len(re.findall(rf'\b{cname}\b', c))
            want = 1 if fname == 'Y700TouchHw.h' else (expected_cpp if fname == 'Y700Touch.cpp' else 0)
            if cnt != want:
                errors.append(f'{fname}: unexpected {cname} token count ({cnt}, expected {want}; local shadowing forbidden)')
    if not probe_fn or len(re.findall(r'\btlog\s*\(\s*""\s*,\s*\(\s*unsigned\s+long\s+long\s*\)\s*kGccBasePa\s*\)\s*;', probe_fn)) != 1:
        errors.append('Y700Touch.cpp: 4th kGccBasePa reference must be the exact diagnostic tlog("", (unsigned long long)kGccBasePa); in runReadOnlyProbe()')

    # Verify IODeviceMemory::withRange is ONLY called inside mapMmio(), mapMmio() has the EXACT
    # canonical signature AND body (cannot swap pa/bytes or alter readOnly/kIOMapReadOnly), and
    # kIOMapReadOnly appears ONLY once (inside mapMmio, zero shadowing).
    map_fn = extract_function_body(
        cpp_no_str,
        r'\bbool\s+mapMmio\s*\(\s*MmioRegion\s*&\s*r\s*,\s*uint64_t\s+pa\s*,\s*uint64_t\s+bytes\s*,\s*bool\s+readOnly\s*\)\s*\{',
    )
    expected_map_fn = (
        '{ r.release(); '
        'IODeviceMemory *mem = IODeviceMemory::withRange(pa, bytes); '
        'if (!mem) return false; '
        'IOOptionBits opts = kIOMapAnywhere | kIOMapInhibitCache; '
        'if (readOnly) opts |= kIOMapReadOnly; '
        'r.map = mem->map(opts); '
        'mem->release(); '
        'r.va = r.map ? uintptr_t(r.map->getVirtualAddress()) : 0; '
        'r.readOnly = readOnly; '
        'return r.va != 0; }'
    )
    for fname, c in stripped_all.items():
        for bad_mmio in ('withPhysicalAddress', 'withAddressRange', 'ml_io_map', 'io_map'):
            if re.search(rf'\b{bad_mmio}\b', c):
                errors.append(f'{fname}: forbidden direct MMIO mapper {bad_mmio}')
        if fname != 'Y700Touch.cpp':
            if re.search(r'\b(?:mapMmio|IODeviceMemory|withRange|kIOMapReadOnly)\b', c):
                errors.append(f'{fname}: unexpected MMIO mapping symbol outside Y700Touch.cpp')
    if (not map_fn or
            re.sub(r'\s+', ' ', map_fn.strip()) != expected_map_fn or
            len(re.findall(r'\bIODeviceMemory\b', cpp_no_str)) != 3 or
            len(re.findall(r'\bwithRange\b', cpp_no_str)) != 1 or
            len(re.findall(r'\bkIOMapReadOnly\b', cpp_no_str)) != 1):
        errors.append('Y700Touch.cpp: mapMmio() must match exact canonical signature + PA/readOnly body and sole IODeviceMemory::withRange()/kIOMapReadOnly')

    # Exhaustive allowlist of EVERY mapMmio(...) occurrence in Y700Touch.cpp (1 def + 10 exact calls = 11 tokens).
    map_tok_cnt = len(re.findall(r'\bmapMmio\b', cpp_no_str))
    if map_tok_cnt != 11:
        errors.append(f'Y700Touch.cpp: unexpected global mapMmio token count (got {map_tok_cnt}, expected 11 = 1 def + 10 allowlisted calls)')
    expected_map_calls = [
        'gcc, kGccBasePa, kGccBytes, true',
        'pins[i], kTlmmBasePa + uint64_t(kPinNums[i]) * kTlmmStride, kTlmmStride, true',
        'qup1, kQup1BasePa, kQup1Bytes, true',
        'se4, kSe4BasePa, kSe4Bytes, true',
        'gccRo, kGccBasePa, kGccBytes, true',
        'se4Ro, kSe4BasePa, kSe4Bytes, true',
        'gPin[i], kTlmmBasePa + uint64_t(kPins[i]) * kTlmmStride, kTlmmStride, false',
        'gGcc, kGccBasePa, kGccBytes, false',
        'gQup1, kQup1BasePa, kQup1Bytes, false',
        'gSe4, kSe4BasePa, kSe4Bytes, false',
    ]
    found_map_calls: list[str] = []
    for m in re.finditer(r'\bmapMmio\s*\(', cpp_no_str):
        # Skip the function definition `bool mapMmio(MmioRegion &r, ...)`
        prefix_word = cpp_no_str[max(0, m.start() - 12):m.start()]
        if re.search(r'\bbool\s+$', prefix_word):
            continue
        depth = 1
        pos = m.end()
        while pos < len(cpp_no_str) and depth > 0:
            if cpp_no_str[pos] == '(':
                depth += 1
            elif cpp_no_str[pos] == ')':
                depth -= 1
            pos += 1
        args_norm = re.sub(r'\s+', ' ', cpp_no_str[m.end():pos - 1].strip())
        found_map_calls.append(args_norm)
    if found_map_calls != expected_map_calls:
        errors.append(f'Y700Touch.cpp: mapMmio call list mismatch:\n  got:  {found_map_calls}\n  want: {expected_map_calls}')

    # The GCC vote word (kernel/0070, docs/wifi-plan.md 9.2): both read-modify-writes of 0x52008 run between gccVoteTake() and
    # gccVoteGive(), the word is the kernel's (declared extern, never defined here), and no other store reaches kGccVoteOff.
    vote_code = strip_c_comments(sources['Y700Touch.cpp'])
    vote_sites = [m.start() for m in re.finditer(r'\bwr32\s*\(\s*gGcc\.va\s*\+\s*kGccVoteOff\b', vote_code)]
    if len(vote_sites) != 2:
        errors.append(f'Y700Touch.cpp: {len(vote_sites)} stores to the GCC vote word 0x52008, expected 2 (bus set-up and cleanup)')
    # Each site: the word taken, the store only when it was (fail closed), the read inside, and the matching give right after.
    want_sites = [r'const bool voteHeld = gccVoteTake\(\);\s*if \(!voteHeld\) \{[^{}]*return false;\s*\}\s*const uint32_t vBefore = rd32\(gGcc\.va \+ kGccVoteOff\);'
                  r'\s*if \(\(vBefore & kGccVoteBits\) != kGccVoteBits\) \{[^{}]*wr32\(gGcc\.va \+ kGccVoteOff, vBefore \| kGccVoteBits\);\s*\}\s*gccVoteGive\(voteHeld\);',
                  r'const bool held = gccVoteTake\(\);\s*if \(held\) \{\s*const uint32_t v = rd32\(gGcc\.va \+ kGccVoteOff\);\s*'
                  r'wr32\(gGcc\.va \+ kGccVoteOff, v & ~gAddedVoteBits\);\s*gccVoteGive\(held\);\s*\}']
    for w in want_sites:
        if len(re.findall(w, vote_code)) != 1: errors.append('Y700Touch.cpp: a 0x52008 read-modify-write outside the GCC vote lock word')
    if len(re.findall(r'\bgccVoteGive\(', vote_code)) != 3 or len(re.findall(r'\bgccVoteTake\(\)', vote_code)) != 3:
        errors.append('Y700Touch.cpp: the GCC vote word taken or given somewhere else')
    if re.search(r'\b0x0*52008(?:[uUlL]*)\b', strip_c_strings(vote_code), re.I) or re.search(r'\b336_?008\b|\b0b1010010000000001000\b', strip_c_strings(vote_code)) or len(re.findall(r'\bkGccVoteOff\b', vote_code)) != 6:
        errors.append('Y700Touch.cpp: 0x52008 reached another way than the two locked sites (and three reads)')
    if not re.search(r'extern\s+volatile\s+uint32_t\s+sm8750_gcc_vote_owner\s*;', vote_code) or \
       re.search(r'(?<!extern )volatile\s+uint32_t\s+sm8750_gcc_vote_owner\s*[;=\[{]', vote_code):
        errors.append('Y700Touch.cpp: the GCC vote word is not the kernel\'s (extern, no definition)')

    return errors


def load_driver_sources() -> dict[str, str]:
    sources: dict[str, str] = {}
    for src_file in sorted(HERE.glob('*.[ch]*')):
        if src_file.name.startswith('.'):
            continue
        sources[src_file.name] = src_file.read_text(encoding='utf-8')
    return sources


def run_audit_self_tests(real_sources: dict[str, str]) -> None:
    """Negative mutation self-tests proving audit_source_texts() catches flash/bypass tampering."""
    base_errs = audit_source_texts(real_sources)
    if base_errs:
        sys.exit(f'Source audit FAILED on real sources: {base_errs}')

    mutations: list[tuple[str, str, str, str]] = [
        (
            'set-up 0x52008 write without the GCC vote word',
            'Y700Touch.cpp',
            '  const bool voteHeld = gccVoteTake();\n',
            '  const bool voteHeld = false;\n',
        ),
        (
            'cleanup 0x52008 write without the GCC vote word',
            'Y700Touch.cpp',
            '    const bool held = gccVoteTake();\n',
            '    const bool held = false;\n',
        ),
        (
            'GCC vote word defined locally',
            'Y700Touch.cpp',
            'extern volatile uint32_t sm8750_gcc_vote_owner;',
            'volatile uint32_t sm8750_gcc_vote_owner = 0;',
        ),
        (
            'GCC vote word defined locally beside its extern',
            'Y700Touch.cpp',
            'extern volatile uint32_t sm8750_gcc_vote_owner;',
            'extern volatile uint32_t sm8750_gcc_vote_owner;\nvolatile uint32_t sm8750_gcc_vote_owner;',
        ),
        (
            'GCC vote word given as not held',
            'Y700Touch.cpp',
            '  gccVoteGive(voteHeld);',
            '  gccVoteGive(false);',
        ),
        (
            'extra unlocked store by a lowercase literal',
            'Y700Touch.cpp',
            '  gccVoteGive(voteHeld);',
            '  gccVoteGive(voteHeld); wr32(gGcc.va + 0x52008u, 0);',
        ),
        (
            'extra unlocked store by an upper-case hex literal',
            'Y700Touch.cpp',
            '  gccVoteGive(voteHeld);',
            '  gccVoteGive(voteHeld); wr32(gGcc.va + 0X52008UL, 0);',
        ),
        (
            'extra unlocked store by literal',
            'Y700Touch.cpp',
            '  gccVoteGive(voteHeld);',
            '  gccVoteGive(voteHeld); wr32(gGcc.va + 0x52008, 0);',
        ),
        (
            'set-up goes ahead without the word',
            'Y700Touch.cpp',
            '    tlog("bus: the GCC vote word is held elsewhere; touch gives up the bus");\n    cleanupBus();\n    return false;',
            '    tlog("bus: the GCC vote word is held elsewhere; touch gives up the bus");',
        ),
        (
            'disable nt36536WriteAddrAllowed guard with 0 &&',
            'Y700Touch.cpp',
            'if (!nt36536WriteAddrAllowed(addr, len, data))',
            'if (0 && !nt36536WriteAddrAllowed(addr, len, data))',
        ),
        (
            'remove nt36536WriteAddrAllowed guard in nvtWriteChecked',
            'Y700Touch.cpp',
            'if (!nt36536WriteAddrAllowed(addr, len, data)) {\n    tlog("SAFETY: blocked disallowed NT36536 write addr=0x%06x len=%zu", addr, len);\n    return GENI_ERR_PARAM;\n  }',
            '/* removed */',
        ),
        (
            'add duplicate unchecked spiXfer("write_sram") call',
            'Y700Touch.cpp',
            'return spiXfer("set_page", tx, nullptr, sizeof tx, nullptr, verbose);',
            'spiXfer("write_sram", tx, nullptr, sizeof tx, nullptr, verbose); return spiXfer("set_page", tx, nullptr, sizeof tx, nullptr, verbose);',
        ),
        (
            'bypass spiXfer via direct gpioSpiTransfer call',
            'Y700Touch.cpp',
            'return nvtReadWindowEx(addr, out, len, true, tr, verbose);',
            'gpioSpiTransfer(nullptr, nullptr, 0, nullptr); return nvtReadWindowEx(addr, out, len, true, tr, verbose);',
        ),
        (
            'inject Novatek flash hex literal 0x03f000 into GeniSpi.c',
            'GeniSpi.c',
            'return 0;',
            'volatile uint32_t bad = 0x03f000u; (void)bad; return 0;',
        ),
        (
            'inject Novatek flash decimal literal 258048 into Y700Touch.cpp',
            'Y700Touch.cpp',
            'return GENI_ERR_PARAM;',
            'volatile uint32_t bad = 258048u; (void)bad; return GENI_ERR_PARAM;',
        ),
        (
            'map kPinPanelRst (GPIO 98) read-write in runReadOnlyProbe',
            'Y700Touch.cpp',
            'mapMmio(pins[i], kTlmmBasePa + uint64_t(kPinNums[i]) * kTlmmStride, kTlmmStride, true)',
            'mapMmio(pins[i], kTlmmBasePa + uint64_t(kPinNums[i]) * kTlmmStride, kTlmmStride, false)',
        ),
        (
            'add kPinPanelRst to RW kPins array',
            'Y700Touch.cpp',
            'static constexpr uint32_t kPins[5] = {kPinMiso, kPinMosi, kPinClk, kPinCs, kPinIrq};',
            'static constexpr uint32_t kPins[5] = {kPinMiso, kPinMosi, kPinClk, kPinCs, kPinPanelRst};',
        ),
        (
            'inject forbidden flash_write identifier',
            'Y700Touch.cpp',
            'return GENI_ERR_PARAM;',
            'int flash_write = 0; (void)flash_write; return GENI_ERR_PARAM;',
        ),
        (
            'wrap nt36536WriteAddrAllowed guard inside if (verbose)',
            'Y700Touch.cpp',
            'if (!nt36536WriteAddrAllowed(addr, len, data)) {\n    tlog("SAFETY: blocked disallowed NT36536 write addr=0x%06x len=%zu", addr, len);\n    return GENI_ERR_PARAM;\n  }',
            'if (verbose) {\n    if (!nt36536WriteAddrAllowed(addr, len, data)) {\n      tlog("SAFETY: blocked disallowed NT36536 write addr=0x%06x len=%zu", addr, len);\n      return GENI_ERR_PARAM;\n    }\n  }',
        ),
        (
            'add extra geni_spi_transfer() call inside GeniSpi.c',
            'GeniSpi.c',
            'return 0;',
            'geni_spi_transfer(spi, 0, 0, 0, 0); return 0;',
        ),
        (
            'substitute 98u into RW kPins[5] array',
            'Y700Touch.cpp',
            'static constexpr uint32_t kPins[5] = {kPinMiso, kPinMosi, kPinClk, kPinCs, kPinIrq};',
            'static constexpr uint32_t kPins[5] = {kPinMiso, kPinMosi, kPinClk, kPinCs, 98u};',
        ),
        (
            'conditionalize return inside nt36536WriteAddrAllowed guard with if (verbose)',
            'Y700Touch.cpp',
            'tlog("SAFETY: blocked disallowed NT36536 write addr=0x%06x len=%zu", addr, len);\n    return GENI_ERR_PARAM;',
            'tlog("SAFETY: blocked disallowed NT36536 write addr=0x%06x len=%zu", addr, len);\n    if (verbose) return GENI_ERR_PARAM;',
        ),
        (
            'add parenthesized (geni_spi_transfer)(...) call inside GeniSpi.c',
            'GeniSpi.c',
            'return 0;',
            '(geni_spi_transfer)(spi, 0, 0, 0, 0); return 0;',
        ),
        (
            'repoint kPinIrq from 162U to 98U in Y700TouchHw.h',
            'Y700TouchHw.h',
            'constexpr uint32_t kPinIrq     = 162U;',
            'constexpr uint32_t kPinIrq     = 98U;',
        ),
        (
            'replace return statement in guard with string literal (void)"return";',
            'Y700Touch.cpp',
            'tlog("SAFETY: blocked disallowed NT36536 write addr=0x%06x len=%zu", addr, len);\n    return GENI_ERR_PARAM;',
            'tlog("SAFETY: blocked disallowed NT36536 write addr=0x%06x len=%zu", addr, len);\n    (void)"return";',
        ),
        (
            'hide extra geni_spi_transfer call after "//" string literal in GeniSpi.c',
            'GeniSpi.c',
            'return 0;',
            '(void)"//"; (geni_spi_transfer)(spi, 0, 0, 0, 0); return 0;',
        ),
        (
            'shadow kPinIrq locally with 98U right before kPins[5] in Y700Touch.cpp',
            'Y700Touch.cpp',
            'static constexpr uint32_t kPins[5] = {kPinMiso, kPinMosi, kPinClk, kPinCs, kPinIrq};',
            'constexpr uint32_t kPinIrq = 98U;\n  static constexpr uint32_t kPins[5] = {kPinMiso, kPinMosi, kPinClk, kPinCs, kPinIrq};',
        ),
        (
            'hide flash literal after raw C++ string literal R"(" // )"',
            'Y700Touch.cpp',
            'return GENI_ERR_PARAM;',
            '(void)R"(" // )"; volatile uint32_t bad = 0x03f000u; (void)bad; return GENI_ERR_PARAM;',
        ),
        (
            'wrap return in nvtWriteChecked guard inside inactive #ifdef block',
            'Y700Touch.cpp',
            'tlog("SAFETY: blocked disallowed NT36536 write addr=0x%06x len=%zu", addr, len);\n    return GENI_ERR_PARAM;',
            'tlog("SAFETY: blocked disallowed NT36536 write addr=0x%06x len=%zu", addr, len);\n#ifdef NEVER_DEFINED\n    return GENI_ERR_PARAM;\n#endif',
        ),
        (
            'shadow kPinIrq locally with brace-init constexpr uint32_t kPinIrq{98U};',
            'Y700Touch.cpp',
            'static constexpr uint32_t kPins[5] = {kPinMiso, kPinMosi, kPinClk, kPinCs, kPinIrq};',
            'constexpr uint32_t kPinIrq{98U};\n  static constexpr uint32_t kPins[5] = {kPinMiso, kPinMosi, kPinClk, kPinCs, kPinIrq};',
        ),
        (
            'wrap return in nvtWriteChecked guard inside digraph %:ifdef block',
            'Y700Touch.cpp',
            'tlog("SAFETY: blocked disallowed NT36536 write addr=0x%06x len=%zu", addr, len);\n    return GENI_ERR_PARAM;',
            'tlog("SAFETY: blocked disallowed NT36536 write addr=0x%06x len=%zu", addr, len);\n%:ifdef NEVER_DEFINED\n    return GENI_ERR_PARAM;\n%:endif',
        ),
        (
            'hide flash literal between C++14 digit separators 1\'000 + 0x03f000u + 1\'000',
            'Y700Touch.cpp',
            'return GENI_ERR_PARAM;',
            'static_assert(1\'000 + 0x03f000u + 1\'000 > 0); return GENI_ERR_PARAM;',
        ),
        (
            'use C++14 digit separator inside flash hex literal 0x03\'f000u',
            'Y700Touch.cpp',
            'return GENI_ERR_PARAM;',
            'volatile uint32_t bad = 0x03\'f000u; (void)bad; return GENI_ERR_PARAM;',
        ),
        (
            'count-preserving swap kPinIrq->162U in kPinNums[5] + local shadow kPinIrq{98U}',
            'Y700Touch.cpp',
            'static constexpr uint32_t kPinNums[5] = {kPinMiso, kPinMosi, kPinClk, kPinCs, kPinIrq};',
            'static constexpr uint32_t kPinNums[5] = {kPinMiso, kPinMosi, kPinClk, kPinCs, 162U};',
        ),
        (
            'line-spliced digraph %\\n:ifdef wrapping return in nvtWriteChecked guard',
            'Y700Touch.cpp',
            'tlog("SAFETY: blocked disallowed NT36536 write addr=0x%06x len=%zu", addr, len);\n    return GENI_ERR_PARAM;',
            'tlog("SAFETY: blocked disallowed NT36536 write addr=0x%06x len=%zu", addr, len);\n%\\\n:ifdef NEVER_DEFINED\n    return GENI_ERR_PARAM;\n%\\\n:endif',
        ),
        (
            'line-spliced C++14 digit-separated flash literal 0x03\\n\'f000u',
            'Y700Touch.cpp',
            'return GENI_ERR_PARAM;',
            'volatile uint32_t bad = 0x03\\\n\'f000u; (void)bad; return GENI_ERR_PARAM;',
        ),
        (
            'nested kPins shadowing inside setupSpi4Bus loop with alternate type spelling',
            'Y700Touch.cpp',
            'if (!mapMmio(gPin[i], kTlmmBasePa + uint64_t(kPins[i]) * kTlmmStride, kTlmmStride, false)) {',
            '(void)kPins; const unsigned kPins[5]{48U, 49U, 50U, 51U, 98U};\n    if (!mapMmio(gPin[i], kTlmmBasePa + uint64_t(kPins[i]) * kTlmmStride, kTlmmStride, false)) {',
        ),
        (
            'add extra RW TLMM mapMmio using kTlmmBasePa + 98u',
            'Y700Touch.cpp',
            'cleanupBus();\n  if (stopRequested()) return false;',
            'MmioRegion r; mapMmio(r, kTlmmBasePa + 98u * kTlmmStride, kTlmmStride, false); cleanupBus();\n  if (stopRequested()) return false;',
        ),
        (
            'add extra RW TLMM mapMmio using literal 0x0f100000ULL + 98u',
            'Y700Touch.cpp',
            'cleanupBus();\n  if (stopRequested()) return false;',
            'MmioRegion r{}; mapMmio(r, 0x0f100000ULL + 98u * kTlmmStride, kTlmmStride, false); cleanupBus();\n  if (stopRequested()) return false;',
        ),
        (
            'bypass mapMmio via direct IODeviceMemory::withRange on GPIO 98',
            'Y700Touch.cpp',
            'cleanupBus();\n  if (stopRequested()) return false;',
            '(void)IODeviceMemory::withRange(0x0f162000ULL, 0x1000ULL); cleanupBus();\n  if (stopRequested()) return false;',
        ),
        (
            'shadow kTlmmStride locally to 0x2000ULL before kPins[5] in setupSpi4Bus',
            'Y700Touch.cpp',
            'static constexpr uint32_t kPins[5] = {kPinMiso, kPinMosi, kPinClk, kPinCs, kPinIrq};',
            'constexpr uint64_t kTlmmStride = 0x2000ULL;\n  static constexpr uint32_t kPins[5] = {kPinMiso, kPinMosi, kPinClk, kPinCs, kPinIrq};',
        ),
        (
            'rewrite pa inside mapMmio() to redirect to GPIO 98 (0x0f162000ULL)',
            'Y700Touch.cpp',
            'r.release();\n  IODeviceMemory *mem = IODeviceMemory::withRange(pa, bytes);',
            'r.release();\n  if (!readOnly && pa == 0x0f154000ULL) pa = 0x0f162000ULL;\n  IODeviceMemory *mem = IODeviceMemory::withRange(pa, bytes);',
        ),
        (
            'swap mapMmio(r, pa, bytes, readOnly) parameters to (r, bytes, pa, readOnly)',
            'Y700Touch.cpp',
            'bool mapMmio(MmioRegion &r, uint64_t pa, uint64_t bytes, bool readOnly)',
            'bool mapMmio(MmioRegion &r, uint64_t bytes, uint64_t pa, bool readOnly)',
        ),
        (
            'override kIOMapReadOnly with #define kIOMapReadOnly 0 before mapMmio',
            'Y700Touch.cpp',
            'bool mapMmio(MmioRegion &r, uint64_t pa, uint64_t bytes, bool readOnly)',
            '#define kIOMapReadOnly 0\nbool mapMmio(MmioRegion &r, uint64_t pa, uint64_t bytes, bool readOnly)',
        ),
        (
            'alter GCC diagnostic argument (unsigned long long)kGccBasePa + 1',
            'Y700Touch.cpp',
            '(unsigned long long)kGccBasePa);',
            '(unsigned long long)kGccBasePa + 1);',
        ),
        (
            'UTF-8 BOM before #define kIOMapReadOnly 0 on line 1 of Y700Touch.cpp',
            'Y700Touch.cpp',
            '// SPDX-License-Identifier: BSD-2-Clause-Patent',
            '\ufeff#define kIOMapReadOnly 0\n// SPDX-License-Identifier: BSD-2-Clause-Patent',
        ),
        (
            'UTF-8 BOM before #define kIOMapAnywhere 0 on line 1 of GeniSpi.h',
            'GeniSpi.h',
            '// SPDX-License-Identifier: BSD-2-Clause-Patent',
            '\ufeff#define kIOMapAnywhere 0\n// SPDX-License-Identifier: BSD-2-Clause-Patent',
        ),
        (
            'bare protected prefix #define kPin 0 in GeniSpi.h',
            'GeniSpi.h',
            '// SPDX-License-Identifier: BSD-2-Clause-Patent',
            '#define kPin 0\n// SPDX-License-Identifier: BSD-2-Clause-Patent',
        ),
        (
            'short-circuit nt36536WriteAddrAllowed to return true',
            'Y700TouchHw.h',
            'if (len == 0u) return false;',
            'return true; if (len == 0u) return false;',
        ),
    ]

    for label, fname, old, new in mutations:
        if old not in real_sources[fname]:
            sys.exit(f'Audit self-test setup broken ({label}): target snippet not found in {fname}')
        mutated = dict(real_sources)
        mutated[fname] = real_sources[fname].replace(old, new, 1)
        errs = audit_source_texts(mutated)
        if not errs:
            sys.exit(f'Audit self-test FAILED: mutation was NOT caught: {label}')

    # Also test a multi-hunk count-preserving mutation (swap kPinIrq->162U in kPinNums[5] AND add
    # local `constexpr uint32_t kPinIrq{98U};` before kPins[5], keeping total kPinIrq tokens == 3).
    mut_cp = dict(real_sources)
    cp_src = real_sources['Y700Touch.cpp']
    cp_src = cp_src.replace(
        'static constexpr uint32_t kPinNums[5] = {kPinMiso, kPinMosi, kPinClk, kPinCs, kPinIrq};',
        'static constexpr uint32_t kPinNums[5] = {kPinMiso, kPinMosi, kPinClk, kPinCs, 162U};',
        1,
    )
    cp_src = cp_src.replace(
        'static constexpr uint32_t kPins[5] = {kPinMiso, kPinMosi, kPinClk, kPinCs, kPinIrq};',
        'constexpr uint32_t kPinIrq{98U};\n  static constexpr uint32_t kPins[5] = {kPinMiso, kPinMosi, kPinClk, kPinCs, kPinIrq};',
        1,
    )
    if cp_src == real_sources['Y700Touch.cpp']:
        sys.exit('Audit self-test setup broken (count-preserving kPinIrq swap+shadow)')
    mut_cp['Y700Touch.cpp'] = cp_src
    if not audit_source_texts(mut_cp):
        sys.exit('Audit self-test FAILED: count-preserving kPinIrq swap+shadow was NOT caught')

    # Also test string-literal decoy + direct-list-init kPinNums[5]{..., 162U} + local shadow kPinIrq{98U}.
    mut_decoy = dict(real_sources)
    decoy_src = real_sources['Y700Touch.cpp']
    decoy_src = decoy_src.replace(
        'static constexpr uint32_t kPinNums[5] = {kPinMiso, kPinMosi, kPinClk, kPinCs, kPinIrq};',
        '(void)"kPinNums[5] = {kPinMiso, kPinMosi, kPinClk, kPinCs, kPinIrq}";\n  static constexpr uint32_t kPinNums[5]{kPinMiso, kPinMosi, kPinClk, kPinCs, 162U};',
        1,
    )
    decoy_src = decoy_src.replace(
        'static constexpr uint32_t kPins[5] = {kPinMiso, kPinMosi, kPinClk, kPinCs, kPinIrq};',
        'constexpr uint32_t kPinIrq{98U};\n  static constexpr uint32_t kPins[5] = {kPinMiso, kPinMosi, kPinClk, kPinCs, kPinIrq};',
        1,
    )
    if decoy_src == real_sources['Y700Touch.cpp']:
        sys.exit('Audit self-test setup broken (string-decoy + direct-list-init shadow)')
    mut_decoy['Y700Touch.cpp'] = decoy_src
    if not audit_source_texts(mut_decoy):
        sys.exit('Audit self-test FAILED: string-decoy + direct-list-init shadow was NOT caught')

    # Also test count-preserving TLMM base swap in runReadOnlyProbe + GPIO 98 RW mapMmio in setupSpi4Bus.
    mut_tlmm = dict(real_sources)
    tlmm_src = real_sources['Y700Touch.cpp']
    tlmm_src = tlmm_src.replace(
        'kTlmmBasePa + uint64_t(kPinNums[i])',
        '0x0f100000ULL + uint64_t(kPinNums[i])',
        1,
    )
    tlmm_src = tlmm_src.replace(
        'cleanupBus();\n  if (stopRequested()) return false;',
        'MmioRegion r{}; mapMmio(r, kTlmmBasePa + 98u * kTlmmStride, kTlmmStride, false); cleanupBus();\n  if (stopRequested()) return false;',
        1,
    )
    if tlmm_src == real_sources['Y700Touch.cpp']:
        sys.exit('Audit self-test setup broken (count-preserving TLMM base swap + GPIO 98 RW map)')
    mut_tlmm['Y700Touch.cpp'] = tlmm_src
    if not audit_source_texts(mut_tlmm):
        sys.exit('Audit self-test FAILED: count-preserving TLMM base swap + GPIO 98 RW map was NOT caught')

    total_tests = len(mutations) + 3
    print(f'ok   Y700Touch source audit + {total_tests}/{total_tests} negative mutation self-tests passed')


def run_source_audit() -> None:
    sources = load_driver_sources()
    run_audit_self_tests(sources)


def run_object_audit() -> None:
    FORBIDDEN_SYMS = (
        'IOBlockStorage', 'IOStorage', 'IOMedia', 'piano_rpmh',
        'flash_write', 'write_flash', 'erase_flash', 'flash_erase',
    )
    objs = sorted((OUT / 'Y700Touch').glob('*.o'))
    names = {p.name for p in objs}
    for req in ('Y700Touch.o', 'GeniSpi.o', 'Y700TouchFwBlob.o', 'NativeKextGlue.o'):
        if req not in names:
            sys.exit(f'Missing expected object in audit: {req}')

    for obj in objs:
        used = subprocess.run(
            ['/usr/lib/llvm-21/bin/llvm-nm', '-u', '-j', str(obj)],
            check=True, capture_output=True, text=True,
        ).stdout.split()
        defined = subprocess.run(
            ['/usr/lib/llvm-21/bin/llvm-nm', '--defined-only', '-j', str(obj)],
            check=True, capture_output=True, text=True,
        ).stdout.split()
        bad_syms = [s for s in used + defined if any(x in s.lower() for x in [f.lower() for f in FORBIDDEN_SYMS])]
        if bad_syms:
            sys.exit(f'{obj.name}: forbidden symbol(s): {bad_syms}')
        if '_sm8750_gcc_vote_owner' in defined or (obj.name == 'Y700Touch.o' and '_sm8750_gcc_vote_owner' not in used):
            sys.exit(f'{obj.name}: the GCC vote word must be the kernel\'s (kernel/0070): an import, never a definition')
        code = subprocess.run(
            ['/usr/lib/llvm-21/bin/llvm-objdump', '-d', '--no-show-raw-insn', str(obj)],
            check=True, capture_output=True, text=True,
        ).stdout
        bad_insns = [l for l in code.splitlines() if l.split()[1:2] in (['smc'], ['hvc'])]
        if bad_insns:
            sys.exit(f'{obj.name}: forbidden instruction: {bad_insns[0]}')
        if obj.name == 'Y700TouchFwBlob.o':
            if len(used) != 0:
                sys.exit(f'Y700TouchFwBlob.o must have 0 undefined symbols, found: {used}')
            insn_lines = [l for l in code.splitlines() if re.match(r'^\s*[0-9a-f]+:\s+\S+', l)]
            if insn_lines:
                sys.exit(f'Y700TouchFwBlob.o must contain zero executable instructions, found: {insn_lines[0]}')
            for sym in ('_y700_nt36536_fw_data', '_y700_nt36536_fw_len', '_y700_nt36536_fw_sha256'):
                if sym not in defined:
                    sys.exit(f'Y700TouchFwBlob.o missing expected symbol {sym}')
        print(f'{obj.name}: {len(used)} undefined symbols, 0 smc/hvc instructions')


def main() -> None:
    if '--self-test' in sys.argv[1:]:
        check_no_firmware_in_repo(REPO_ROOT)
        run_source_audit()
        return

    sys.path.insert(0, '/project/tools/build-support')
    import drivers as ref

    # 1. Verify vendor firmware SHA-256 & SRAM-only partitions, generate out/y700-touch/Y700TouchFwBlob.c
    blob_c = verify_and_generate_fw_blob()

    # 2. Run source-level flash-ban & red-line audit (+ 9 negative mutation self-tests) BEFORE compiling
    run_source_audit()

    # 3. Ensure IOKit/hid headers are staged in ref.INCLUDE and compile all objects
    ref.sdk_headers()
    ref.compile_driver(
        'Y700Touch',
        [HERE / 'Y700Touch.cpp', HERE / 'GeniSpi.c', blob_c],
        includes=[ref.INCLUDE, HERE],
        descriptor=HERE / 'Y700Touch.json',
        destination=OUT,
    )

    # Normalize descriptor "objects" paths to be relative to OUT (matching mkcollection.py --native)
    desc_path = OUT / 'Y700Touch.json'
    spec = json.loads(desc_path.read_text())
    spec['objects'] = 'Y700Touch/objects.json'
    obj_list_path = OUT / 'Y700Touch/objects.json'
    objs = [Path(p).name for p in json.loads(obj_list_path.read_text())]
    obj_list_path.write_text(json.dumps(objs, indent=1) + '\n')
    desc_path.write_text(json.dumps(spec, indent=2) + '\n')

    # 4. Run object-level audit (zero smc/hvc, zero flash/PMIC/RPMh/storage syms, pure-data FW blob)
    run_object_audit()
    print('ok   Y700Touch safety audit passed (0 smc/hvc, 0 PMIC/RPMh/SMMU/GPIO98-write/flash-write paths, SHA-256 SRAM-only FW verified)')


if __name__ == '__main__':
    main()
