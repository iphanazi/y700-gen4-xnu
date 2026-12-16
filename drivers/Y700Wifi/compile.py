#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Task WF: compile Y700Wifi into /w/out/y700-wifi with reference A's compile step (drivers/Y700Wifi/build.sh runs it in reference A's
build container). In order; the build stops at the first failure:
  1. The core: reference A's drivers/soc/wifi (onepluspad-2pro-macos@403128f) must hash to ORIGIN.toml's tree digest. It is copied with
     the rest of reference A's drivers/ (it includes neighbours by relative paths) and drivers/Y700Wifi/core.patch is applied with
     --fuzz=0; every hunk carries "Y700-WF".
  2. The board: data/y700-wifi-board.toml -> gen/ErhaiWifiBoard.h, the macros reference A's board-header.py writes, plus
     Y700_WIFI_HOST_SOL, and the firmware pins ([[wifi.firmware]]: the six files the core asks for, by size and SHA-256).
  2b. The firmware (stage_firmware): each file of the build host's inputs/firmware/y700-wifi-20261213 (mounted read only at /fw) is
     checked against its pin; the board ELF is cut out of board-2.bin (its one entry, named as pinned); gen/Y700WifiFw.c embeds them
     (.incbin) and gen/Y700WifiFwPins.h names them for Y700WifiFirmware.cpp, which replaces reference A's WifiFirmware.cpp.
  3. The source audit of the patched core and of our glue (audit_sources): the level only from y700_wifi_level(), the stage-1 guards
     in hwWrite / spmiWr / rpmhSend, no SMMU or BAR0 write below level 4, the stage cap of 8, the hooks where 5aaee9 put them, the
     shared lock words the kernel's (kernel/0070), both SMMU programming paths under the apps-SMMU word, four allow-listed tunables (WF10: phy),
     the ladder of levels 4-8 started by the holders or by a complete, pin-checked upload, never twice.
     `compile.py --self-test [CORE]` runs the board generator's checks and, with CORE (a patched PianoWifi.cpp), the audit against
     mutated copies: each must be refused for its reason.
  4. compile: PianoWifi.cpp, WifiQrtr.c, WifiProfileFile.c (reference A's tools/build-support/wifi-kexts.py list)
     with Y700WifiFirmware.cpp (the holders, or WM's upload: docs/wifi-macos.md 6.5) and gen/Y700WifiFw.c in place of WifiFirmware.cpp,
     and Y700WifiBoard.cpp. WM's drivers/Y700WifiNet takes these objects unchanged and adds PianoWifiEthernet (the macOS side).
  5. The object audit: no hvc, no smc; every undefined symbol is the kernel's. Reference A's Sm8750AossQmp.c (MIT, its PianoA830
     platform kit) is compiled in for 5aaee9's wlan_pdc messages, so Y700A830 is not needed beside Y700Wifi."""
import hashlib, json, re, shutil, subprocess, sys, tomllib
from pathlib import Path

HERE = Path(__file__).resolve().parent
MARK = 'Y700-WF'
FW_NAMES = ('amss20.bin', 'phy_ucode20.elf', 'aux_ucode20.elf', 'bdwlan.elf', 'regdb.bin', 'qdss_trace_config_v2.cfg')
CHOSEN_ORDER = ('const uint64_t want[16] = {kParf, kDbi, kAtu, kConfig, kPhy, kGcc, kTlmm, kSmmu, kRscDrv2, kCmdDb, kAossMsgRamPa, kIpccPa, '
                'ERHAI_WIFI_WLAN_EN, ERHAI_WIFI_PERST, ERHAI_WIFI_WAKE, 0};')
SUPPLIES = ('vddio', 'vddio1p2', 'vddaon', 'vdddig', 'vddrfa1p2', 'vddrfa1p8', 'vdda-phy', 'vdda-pll')
# Y700Wifi links against the kernel only: every undefined symbol must be the kernel's (no other kext is a library of it).
# WF3: the 25 register-write sites of reference A's WifiDp.h, whitespace and comments removed, with the bank's value kDpBankStationY700.
DP_WRITE_SITES = '54d341c94b575ae101b5f097522f73f9121e872d586e5cd902d6cc3fdb84bfca'
# WF4 (docs/wifi-plan.md section 12): the files core.patch changes, in order, and each one's hunks.
# WF6: WifiCe.h and WifiWlfw.h (the shadow registers, docs/wifi-plan.md section 14) after them.
# WF11: WifiSta.h last (the WPA3 hooks: docs/status/wf11.md). WF12: then WifiHw.h and WifiAssocSnapshot.h (reference A 4763145's one
# constant and one declaration: docs/status/wf12.md).
# OSS3: WifiAssoc.h and WifiLink.h are reference A's again; WifiHw.h also has Linux's flags2 (WF7).
PATCHED = ['PianoWifi/PianoWifi.cpp', 'PianoWifi/WifiDp.h', 'PianoWifi/WifiHtt.h', 'PianoWifi/WifiCe.h',
           'PianoWifi/WifiWlfw.h', 'PianoWifi/WifiSta.h', 'PianoWifi/WifiHw.h', 'PianoWifi/WifiAssocSnapshot.h']
HUNKS = {'PianoWifi/PianoWifi.cpp': 73, 'PianoWifi/WifiDp.h': 19, 'PianoWifi/WifiHtt.h': 2, 'PianoWifi/WifiCe.h': 5,
         'PianoWifi/WifiWlfw.h': 2, 'PianoWifi/WifiSta.h': 18, 'PianoWifi/WifiHw.h': 2, 'PianoWifi/WifiAssocSnapshot.h': 1}   # WF12: 75, 19, 18, 1, 1; WF5: 41, 8; WF6: 46, 11, 5, 2; WF7: 47, 15; WF8: 50; WF11: 56, 10
# WF5 (docs/wifi-plan.md section 13; Codex WF5 round 1 P1): every statement of the patched PianoWifi.cpp that reaches the chip (a BAR
# read or write, the window, the MHI, copy engine and data path helpers, the WMI send, the I/O tables gChipIo/gMhiIo, any .read/.write
# call), comments removed and white space dropped, as a sorted multiset: its SHA-256. A new access, a changed argument or a removed one
# changes it (a moved one does not: the reviewer's part). WF5 added exactly the three barRd of y700IdleRegs (pinned below).
ACCESS = re.compile(r'(?<![A-Za-z0-9_])(?:barRd|barWr|chipRead|chipWrite|chipIoRead|chipIoWrite|wr32|rd32|mhiHealth|rddmArm|rddmPoll|'
                    r'linkSendWmi|linkSend|dpSend|dpTxSetupPeer|dpTxSetup|dpProgram\w*|dpPoll|dpReapTx|ceProgram|cePostRx|hwWrite|hwRead|'
                    r'spmiWr|spmiRd|rpmhSend|smmuStream|iovaWindow|g(?:Chip|Mhi)Io)\s*[(.,)]|\.\s*(?:read|write)\s*\(')
ACCESS_SHA = 'fd059c100ffe5db39338728cc4a89f7c18e8678752421253f4fa945ec2c7badc'   # WF7: + the idle ring's 3 configuration reads, its head written again; WF12: + one WMI send (nameScanTurn's start-scan command), DHCP counted after dpSend; OSS3: - one WMI send (a statistics request), dpTxSetupPeer's radio kDpPdevSingle itself
# WF5: the idle link ring's registers, read only in the window the TCL head write left (no select of its own).
# WF6: with the shadow registers no TCL write selects the window any more, so the sample selects it itself (chipRead: the window
# register = 0x40000014, the value m1e's TCL/WBM writes wrote) and reads the head and the tail; no other access.
IDLE_REGS = '{out[3]=1;out[2]=barRd(nullptr,kChipWindowReg);out[0]=chipRead(kDpIdleLinkR2);out[1]=chipRead(kDpIdleLinkR2+4);returntrue;}'
# WF7 (docs/wifi-plan.md section 15): the idle ring's three configuration registers read (no write), the one write of a lost head
# (its block's register and value, once per association, only with the configuration ours), the idle ring's place and the link cookies,
# Linux's flags2 in the initialisation.
IDLE_CFG = ('{cfg[0]=chipRead(kDpIdleLinkR0);cfg[1]=chipRead(kDpIdleLinkR0+kRingBaseMsb);cfg[2]=chipRead(kDpIdleLinkR0+kRingMisc);'
            'constuint32_tsizeWords=gDp.idle.entries*gDp.idle.words;constuint32_tmsb=uint32_t((gDp.idle.bus>>kRingAddrHiShift)&kRingBaseMsbAddrHi)|'
            '(sizeWords&kRingBaseMsbSizeMask)<<kRingBaseMsbSizeShift;returncfg[0]==uint32_t(gDp.idle.bus&kRingAddrLowMask)&&cfg[1]==msb&&'
            'cfg[2]!=~0u&&(cfg[2]&kRingMiscEnable)!=0;}')   # Codex WF7 round 1 P0: an all-ones misc is no configuration
REARM_GUARD = 'if(!gDp.y700IdleDone||!up[3]||up[0]>=size||up[1]>=size||up[0]%words||up[1]%words){'   # Codex WF7 round 1 P0
REARM_WRITE = 'if(!y700IdleCfgOurs(cfg)){'
REARM_PTR = 'dpdetail::pointer(gDp,gChipIo,gDp.idle.r2,want);'
DP_ORDER = ('for(uint32_tplace=0;place<kDpBlocks;++place){if(place>lastBlock)return;constuint32_tblock=y700BlockAt(place);trace(block);switch(block){')
BLOCK_AT = '{if(place==kDpBlockProbe+1)returnkDpBlockIdle;returnplace>kDpBlockProbe&&place<=kDpBlockIdle?place-1:place;}'
LINK_COOKIE = ('{return(((i/kY700LinkPerPage)+kY700LinkCookieBase)<<kY700LinkCookieShift)|(i%kY700LinkPerPage);}',
               'constexpruint32_tkY700LinkCookieBase=0x400,kY700LinkCookieShift=9,kY700LinkPerPage=32;',
               'put32(e+4,uint32_t((bus>>32)&0xffu)|kDpRbmIdleDescDev0<<8|(y700LinkCookie(i)&0xfffffu)<<12);',
               'uint32_tindex=0;if(!dp.linkVa||!y700LinkIndex(cookieOf(e),index)||index>=dp.linkDescs||addrOf(e)!=dp.linkBus+uint64_t(index)*kDpLinkDescBytes){')
LINK_INDEX = ('{constuint32_tpage=cookie>>kY700LinkCookieShift;if(page<kY700LinkCookieBase||(cookie&((1u<<kY700LinkCookieShift)-1u)&~(kY700LinkPerPage-1u)))'
              'returnfalse;index=(page-kY700LinkCookieBase)*kY700LinkPerPage+(cookie%kY700LinkPerPage);returntrue;}')
WF7_FLAGS2 = 'constexpruint32_tkWmiCfgFlags2=(1u<<9)|(1u<<18)|2u<<4;static_assert(kWmiCfgFlags2==0x40220u,'
# WF8 (docs/wifi-plan.md section 16): the menu's wait for its join sampled as level 7's steps are (the track's own reads only), at most 16
# of the pass's 96 lines, from the idle loop only; the menu's access point not preferred when 5 GHz comes first, for a menu profile only.
TRACK_WAIT = ('{Y700IdleTrackState&t=gY700IdleTrack;if(t.waitLines>=kY700IdleWaitLines)return;constuint32_tbefore=t.lines;'
              'y700IdleTrack(7,kStaIdle,gLink.srngSent,gLink.commands+gLink.controlMessages,"waitingforthemenu\'sjoin(SET20)");'
              'if(t.lines!=before)++t.waitLines;}')
TRACK_WAIT_CALL = 'if(gArgs.level>=8)level8Turn(now);y700IdleTrackWait();if(request.nativeOwner&&gArgs.bgScanS){'
MENU_BSSID = ('menuBssidLeft=gProfileFromMenu&&(gProfile.flags&PianoWifiProfileBssid)&&(s.options.flags&kStaFlagPrefer5);'
              'handed=staSetProfile(s,gProfile.ssid,gProfile.ssid_len,gProfile.security,(gProfile.flags&PianoWifiProfileBssid)&&!menuBssidLeft?gProfile.bssid:nullptr);')
# WF6 (docs/wifi-plan.md section 14): the ring pointer updates through Linux's shadow registers. The pointer function of gChipIo whole,
# the WifiDp.h and WifiCe.h update sites (each exactly these), their helpers, the QMI list and the switch.
SHADOW_PTR = ('{constinti=y700ShadowLive?y700ShadowIndex(address):-1;if(i<0){chipWrite(address,value);return;}++gY700ShadowWrites;'
              'if(address==kDpIdleLinkR2)gY700ShadowIdle=value;dsb();barWr(nullptr,y700ShadowAt(i),value);}')   # Codex WF6 round 1 P1: the dsb
DP_POINTER_SITES = ['dp,io,r.r2+4,r.ours*r.words', 'dp,io,dp.idle.r2,dp.idle.ours*dp.idle.words', 'dp,io,r.r2,r.ours*r.words']
CE_POINTER_SITES = ['ce,io,pipe.dst.r2,pointerOf(pipe.dst,pipe.dst.ours)', 'ce,io,pipe.src.r2,pointerOf(pipe.src,pipe.src.ours)',
                    'ce,io,pipe.status.r2+4,pointerOf(pipe.status,pipe.status.ours)']
SHADOW_LIST = ['0xa3b04c', '0xa3b054', '0xa3b05c', '0xa3b064', '0xa3b06c', '0xa3b074', '0xa3b07c', '0xa3b084', '0xa3b08c', '0xa3b028', '0xa3b020',
               '0xa3b0ac', '0xa46000', '0xa46008', '0xa46010', '0xa46018', '0xa46020', '0xa46028', '0xa4604c', '0xa370b8', '0xa37010', '0xa370cc',
               '0xa370d4', '0xa370dc', '0xa370e4', '0xa370ec', '0xa370f4', '0xa370fc', '0xa37104', '0x1b80400', '0x1b83400', '0x1b8340c',
               '0x1b85400', '0x1b8540c', '0x1b86400', '0x1b88400']   # Linux ath12k on this tablet (L1 capture, decoded lines 3-38)
# WF5: drivers/Y700Wifi/Y700WifiRddm.h and Y700WifiDump.h, comments removed and white space dropped (a change is reviewed on purpose).
# WF5 (Codex WF5 rounds 2-3 P1): the five patched core files whole, byte for byte (line ends aside: a comment can hide code, e.g. a
# backslash-continued //): the reviewed sources. A change anywhere (an alias of a write, the dump's table or size, the arena's state)
# needs a deliberate new pin; the rules above and below stay to say what a change broke. The two new headers the same way.
# WF10: the 5 GHz probe (y700Probe5's body and its one use in profileToSta, whitespace and comments removed).
PROBE5 = ('{if(!gArgs.phy||!s.options.phy||!(s.options.flags&kStaFlagPrefer5)||s.options.scanFirst||!s.env.scan||!s.ssidLength)returnfalse;boolon24=false;'
          'for(uint32_ti=0;i<s.env.scan->count;++i){constScanEntry&e=s.env.scan->entries[i];if(e.hidden||!e.freq||e.ssidLength!=s.ssidLength)continue;'
          'boolsame=true;for(uint32_tk=0;k<s.ssidLength&&same;++k)same=e.ssidRaw[k]==s.ssid[k];if(!same)continue;if(e.freq>=4900)returnfalse;'
          'on24=true;}returnon24;}')
PROBE5_CALL = 'if(handed&&y700Probe5(s)){s.options.scanFirst=true;note('
CORE_SHA = {'PianoWifi.cpp': '0b869f2e64f862c1a7a74a4e6618076540526f2cdbd4c2c42d5ef9b1f2246608',   # WF8: the menu's wait sampled, its access point; WF10: the 5 GHz probe; WF11: WPA3 glue
            'WifiDp.h': '0b24765afcab707f58a87fbdcccff283acc107b0a53ddc11ece41a617d665c86',
            'WifiHtt.h': '6c230a622f7009011f7d9735507573faae11b6688dfa4dac4dec86e7acff43e7',
            'WifiCe.h': 'bfa2ce09f2dd8b763dabbdcf5907d08a7dea86856a65af4fd2d3c3b9d6969b62',
            'WifiWlfw.h': 'b4c63c2fb422c4f07da0c169da95ec76f1e5aff734891b35f31bfb692eaf17e0',
            'Y700WifiShadow.h': '2e4186582cbb25f783d19fae35a6f9b9ef71b628e73d2cd551f3e809973b6640',
            # WF11: WifiSta.h's hooks and the four WPA3 headers (drivers/Y700Wifi), the reviewed sources
            'WifiSta.h': 'a25bf5a44bce6ff84cffdf9b8bfd3c25515e729dc0053afcbaf86ce2727936e7', 'Y700WifiCrypto.h': '4e4ffa201f591d3ce57f897d5cab870e2e134bc0663712e58327a80fa18725b0', 'Y700WifiSae.h': 'e321c8091ddcd3f8d388f36b94c8a841588f59fbc74d8708eca7156093c2167f', 'Y700WifiRsn.h': 'efa457ea8a71301d271768eefd11277c4cad618b3d41b4f519440b96cca986e0', 'Y700WifiRsnSta.h': '0a566360f0b797c88dc038d648a7f8583f3b3d937d98829f52ba4eaf80d75023',
            # WF12 (docs/status/wf12.md): reference A 4763145's WifiNameScan.h, the protected management frames, the DHCP counts
            'WifiHw.h': '61b39760cf5e6b7324aa8068af2bec8821c595c0fe778c419863d2265a86e9a3', 'WifiAssocSnapshot.h': '6eb4e746067413e8f6cd7439508d66af0fd880e16e3d140f052062f728e914be', 'WifiNameScan.h': 'bd30a5fdf3f9a9e0b5c010486cb9d29d9d0711d830812ec794bc22513504e0f9', 'Y700WifiMfp.h': '0e74870c84adf8cfac4da1e92227740b3274f84b41b55ff9e681c8c45765c3e5', 'Y700WifiDhcpSeen.h': '872bc8f8403210e5a49e05e10b6b5cc168f4518eea88c9851790917798fe504b'}
# WF11 (docs/status/wf11.md): the WPA3 hooks in WifiSta.h, each exactly once; WPA2 (no permission bits) keeps reference A's path.
WF11_STA = ('y700StaCandidate(s);   // Y700-WF (WF11): no RSN element of ours, no SAE, unless chosen below\n'
            '  if (s.security == 1 && (s.y700.allow & kY700ProfileAkmMask)) return y700SecurityFits(s);',
            'if (s.y700.sae) return y700PostSae(s);',
            'if (length && s.y700.own) length = y700AssocRsn(s, d.va, d.bytes, length);',
            'a.pmf = s.y700.pmf;',
            'if (a.kind == kDot11AnsAuth && a.toUs && s.y700.sae) return y700SaeRx(s, rx.frame, rx.bytes, nowMs);',
            '#include "Y700WifiRsnSta.h"',
            '#include "Y700WifiRsn.h"')
WF11_HEADERS = ('Y700WifiCrypto.h', 'Y700WifiSae.h', 'Y700WifiRsn.h', 'Y700WifiRsnSta.h')
WF12_HEADERS = ('WifiNameScan.h', 'Y700WifiMfp.h', 'Y700WifiDhcpSeen.h')   # as WF11's: memory only
# WF12 (docs/status/wf12.md): lines that must each be there once: an A-MSDU's frames taken (only a frame over several buffers is not),
# the comeback and the protected deauthentication in the join machine, the received frames opened once before their readers, nothing
# protected before the pairwise key, the named scan's time limits.
WF12_DP = ('} else if (continuation) {   // Y700-WF (WF12)', 'if (!first || !last) ++dp.st.y700Amsdu, dp.st.y700AmsduBytes += length;')
WF12_STA = ('if (y700Comeback(s, rx.frame, rx.bytes, a.status, nowMs)) return true;', 'if (length) length = y700Protect(s, d.va, length, d.bytes);',
            'if (s.options.y700Ht20) y700Ht20Network(s.choice.net);', 'if (length && s.options.y700Ht20) y700Ht20Request(d.va, length);')
WF12_CORE = ('if (y700MfpEvent(id, payload, length)) return true;', 'if (length) length = y700Protect(gSta, f, length, kBaFrameSlot);',
             'if (ok && !group) gSta.y700.keyed = true, gSta.y700.mgmtTxPn = gSta.y700.mgmtRxPn = 0;',
             "if (id != uint32_t(kWmiEvtMgmtRx) || !r.own || !r.pmf || !r.keyed) return false;",
             'constexpr uint32_t kY700NameScanMs = 3000, kY700NameWaitMs = 7000;', 'if (o.phy == kY700PhyHt20) o.phy = kPhyHt, o.y700Ht20 = true;',
             'if (gArgs.phy > kPhyHe && gArgs.phy != kY700PhyHt20) gArgs.phy = 0;', 'wmiPut(header, 4, plain);',
             'if (nameScanActive(gNameScan) && now > gNameScanAt + kY700NameWaitMs) {')
# WF11: the level-8 glue: the client refused while the kernel owns the handshake, its profile not sent then, the keys only after our
# message left the queue, the kernel's RNG only in y700Random, the permission only from the profile's reserved byte.
WF11_CORE = ('if (y700KernelOwnsPort() && r.kind != kNetReqLinkQuery && r.kind != kNetReqNone) r.kind = kNetReqNone, r.error = EPERM, ++gY700PortRefused;',
             'if (!gProfileLock || y700KernelOwnsPort()) return;',
             'const bool left = gTxQueue.sent + gTxQueue.dropped >= p.mark, lost = gTxQueue.dropped != p.dropped;',
             'if (!left || now < p.at + 20) return;',
             'y700HsUnsent(gY700Hs, p.message4);',
             'static void y700Random(uint8_t *out, size_t n) { read_random(out, unsigned(n)); }',
             's.y700.allow = uint8_t(gProfile.reserved & kY700ProfileAkmMask);',
             'if (gY700Hs.active) {   // Y700-WF (WF11): AKM 6/8: the kernel\'s handshake takes it, the client is not asked',
             'if (fromAp) y700KernelEapol(pdu, pduLength, now);',
             'y700KernelTurn(now);   // Y700-WF (WF11): the kernel\'s keys once its message left, before the requests are served')
RDDM_H_SHA = '6d4a57138e5912e99618ae3dc27c4433f5f17c612ee49e5431b57de1b0d233b4'
DUMP_H_SHA = '9df29171a543d792340f2e14fffbd81868cd0b851578622644371e3c2a9ba2e5'


def access_sites(src: str) -> list[str]:
    flat = re.sub(r'/\*.*?\*/|//[^\n]*', '', src, flags=re.S)
    out = []
    for m in ACCESS.finditer(flat):
        a = max(flat.rfind(';', 0, m.start()), flat.rfind('{', 0, m.start()), flat.rfind('}', 0, m.start())) + 1
        b = flat.find(';', m.end())
        out.append(re.sub(r'\s+', '', flat[a:b if b >= 0 else len(flat)]))
    return sorted(out)


def flat_sha(src: str) -> str:   # WF5 (Codex round 3): exact bytes, only CR LF read as LF
    return hashlib.sha256(src.replace('\r\n', '\n').encode()).hexdigest()
# WF4: the start response's radio, for the log only since WF5: this device's successful start response only, word 6 plus one (Codex WF4 round 1: the event pinned).
START_RADIO = ('{if(id==uint32_t(kWmiEvtVdevStartResp)){uint32_tsize=0;constuint8_t*ev=wmiFind(payload,length,kWmiTagVdevStartRespEvent,&size);'
             'if(ev&&size>=4*4&&wmiGet(ev,0)==gLink.options.vdevId&&wmiGet(ev,1)==0&&wmiGet(ev,2)==0&&wmiGet(ev,3)==kWmiVdevStartOk)'
             'gY700StartRadio=size>=7*4?wmiGet(ev,6)+1:0;}if(level8Event(')
SHARED = ('_sm8750_gcc_vote_owner', '_sm8750_aoss_qmp_owner', '_sm8750_apps_smmu_owner', '_piano_wcn_pmu_owner', '_piano_wcn_rails_state',
          '_piano_spmi_words', '_sm8750_rpmh_drv2_owner')   # kernel/0070's words (and the kernel's DRV-2 word): imports, never ours


def board_header(board: dict) -> str:
    """ErhaiWifiBoard.h from the [wifi] table: the same macros as reference A's drivers/soc/wifi/board-header.py."""
    w = board['wifi']
    out = ['/* SPDX-License-Identifier: BSD-2-Clause-Patent */', '/* Generated by drivers/Y700Wifi/compile.py from data/y700-wifi-board.toml. */',
           '#pragma once']
    pins = {}
    for name in ('wlan_en', 'sw_ctrl', 'perst', 'clkreq', 'wake', 'host_sol'):
        v = int(w[name])
        if not 0 <= v < 216: raise ValueError(f'{name}: TLMM has pins 0..215')
        if v in pins.values(): raise ValueError(f'{name}: pin {v} used twice')
        pins[name] = v
        out.append(f'#define {"Y700_WIFI_HOST_SOL" if name == "host_sol" else "ERHAI_WIFI_" + name.upper()} {v}')
    sid, gpio = w['bt_en']
    if not (0 <= sid < 16 and 1 <= gpio <= 12): raise ValueError('bt_en: [SID, PMIC GPIO]')
    out += [f'#define ERHAI_WIFI_BT_SID {sid}', f'#define ERHAI_WIFI_BT_PAGE {0x88 + gpio - 1}']
    rails = {r['supply']: r for r in w['rails']}
    if tuple(r['supply'] for r in w['rails']) != SUPPLIES: raise ValueError(f'rails: expected exactly {SUPPLIES} in that order')
    rows = []
    for i, supply in enumerate(SUPPLIES):
        r = rails[supply]
        m = re.fullmatch(r'(ldo|smp)([a-p])([1-9][0-9]*)', r['resource'])
        if not m: raise ValueError(f'{supply}: bad cmd-db name {r["resource"]}')
        kind, pmic, number = m.groups()
        lo, hi = int(r['min_mv']), int(r['max_mv'])
        if not (300 <= lo <= hi <= 3300): raise ValueError(f'{supply}: bad range {lo}..{hi}')
        if r['initial_mode'] not in ('lpm', 'hpm'): raise ValueError(f'{supply}: initial_mode lpm or hpm')
        fields = [json.dumps(supply), json.dumps(r['regulator']), json.dumps(r['resource']), ord(pmic) - ord('a'),
                  number if kind == 'smp' else 0, number if kind == 'ldo' else 0, i + 1 if i < 6 else 0, lo, hi,
                  {'lpm': 4, 'hpm': 7}[r['initial_mode']]]
        rows.append('    X(' + ', '.join(map(str, fields)) + ')')
    out.append('#define ERHAI_WIFI_RAILS(X) \\\n' + ' \\\n'.join(rows))
    fw = {f['name']: f for f in w.get('firmware', [])}
    if sorted(fw) != sorted(FW_NAMES) or len(fw) != len(w.get('firmware', [])): raise ValueError(f'firmware: exactly {FW_NAMES}, once each')
    for f in fw.values():
        if not (0 < int(f['size']) < 16 << 20) or not re.fullmatch(r'[0-9a-f]{64}', f['sha256']): raise ValueError(f'{f["name"]}: size/sha256')
    if not re.fullmatch(r'[0-9a-f]{64}', fw['amss20.bin'].get('sbl_sha256', '')): raise ValueError('amss20.bin: sbl_sha256')
    dg = lambda h: '{' + ', '.join(f'0x{b:02x}' for b in bytes.fromhex(h)) + '}'
    out += [f'#define ERHAI_WIFI_AMSS_SIZE {fw["amss20.bin"]["size"]}', f'#define ERHAI_WIFI_AMSS_DIGEST {dg(fw["amss20.bin"]["sha256"])}',
            f'#define ERHAI_WIFI_SBL_DIGEST {dg(fw["amss20.bin"]["sbl_sha256"])}',
            '#define ERHAI_WIFI_IMAGES \\\n' + ' \\\n'.join(f'    {{{json.dumps(n)}, {fw[n]["size"]}, {dg(fw[n]["sha256"])}}},' for n in FW_NAMES)]
    return '\n'.join(out) + '\n'


def board_from_container(data: bytes, name: str) -> bytes:
    """The board ELF named `name` in an ath12k board-2 container (QCA-ATH12K-BOARD, IEs of u32 id, u32 length, padded to 4)."""
    import struct
    magic = b'QCA-ATH12K-BOARD\0'
    if not data.startswith(magic): raise ValueError('board-2: not a QCA-ATH12K-BOARD container')
    o, found = (len(magic) + 3) & ~3, []
    while o + 8 <= len(data):
        ie, n = struct.unpack_from('<II', data, o); o += 8; blob = data[o:o + n]; o += (n + 3) & ~3
        if ie != 0: continue
        p, bname, bdata = 0, None, None
        while p + 8 <= len(blob):
            sub, m = struct.unpack_from('<II', blob, p); p += 8; v = blob[p:p + m]; p += (m + 3) & ~3
            if sub == 0: bname = v.rstrip(b'\0').decode()
            elif sub == 1: bdata = v
        found.append(bname)
        if bname == name and bdata is not None:
            if not bdata.startswith(b'\x7fELF'): raise ValueError('board-2: the entry is not an ELF')
            return bdata
    raise ValueError(f'board-2: no entry {name!r} (entries: {found})')


FW_PART_BYTES = 1 << 20   # one holder kext per MiB of the blob (gaps of 2.7 MiB at most); even holders keep their part in __TEXT, odd in __DATA_CONST
FW_PARTS = 8              # the blob of this pin set is 7,471,104 bytes; the descriptors and the collection list name eight holders


def stage_firmware(board: dict, fwdir: Path, gen: Path) -> list:
    """Checks every pinned file under fwdir, cuts the board ELF out of its container, lays the files out page-aligned in gen/fwblob.bin,
    writes one holder source per MiB (gen/Y700WifiFwN.c, .incbin of its slice, an accessor function) and gen/Y700WifiFwPins.h."""
    blob, rows, staged = bytearray(), [], []
    for f in board['wifi']['firmware']:
        src = fwdir / f['source']
        data = src.read_bytes()
        if 'container_sha256' in f:
            if hashlib.sha256(data).hexdigest() != f['container_sha256']: raise ValueError(f'{src}: not the pinned board-2.bin')
            data = board_from_container(data, f['board'])
        if len(data) != f['size'] or hashlib.sha256(data).hexdigest() != f['sha256']: raise ValueError(f'{f["name"]} ({src}): not the pinned file')
        if f['name'] == 'amss20.bin' and hashlib.sha256(data[:512 * 1024]).hexdigest() != f['sbl_sha256']: raise ValueError('amss20.bin: boot loader pin')
        rows.append(f'    X({json.dumps(f["name"])}, {len(blob)}, {f["size"]}, {{{", ".join(f"0x{b:02x}" for b in bytes.fromhex(f["sha256"]))}}})')
        staged.append((f['name'], len(data)))
        blob += data + bytes(-len(data) % 4096)
    parts = -(-len(blob) // FW_PART_BYTES)
    if parts != FW_PARTS: raise ValueError(f'firmware blob {len(blob)} bytes needs {parts} holders, the descriptors name {FW_PARTS}')
    (gen / 'fwblob.bin').write_bytes(blob)
    for n in range(parts):
        at = n * FW_PART_BYTES; size = min(FW_PART_BYTES, len(blob) - at)
        (gen / f'Y700WifiFw{n}.cpp').write_text(
            f'// Generated by drivers/Y700Wifi/compile.py: bytes {at}..{at + size} of the Wi-Fi firmware blob (holder {n} of {parts}).\n'
            '// Its C++ constructor (run by OSKext::start, before Y700Wifi, which names this kext as a library) publishes the part as the\n'
            f'// IOResources property y700-wifi-fw-{n} (an OSData over the bytes, no copy): our collections refuse a call into another\n'
            '// native kext, so Y700Wifi finds the part through the registry instead.\n'
            '#include <IOKit/IOService.h>\n#include <libkern/c++/OSData.h>\n#include <stdint.h>\n'
            f'__asm__(".section {"__TEXT" if n % 2 == 0 else "__DATA"},__const\\n.p2align 12\\n_y700_wifi_fw_blob_{n}:\\n.incbin \\"{gen / "fwblob.bin"}\\", {at}, {size}\\n");\n'
            f'extern "C" const uint8_t y700_wifi_fw_blob_{n}[] __asm__("_y700_wifi_fw_blob_{n}");\n'
            'namespace {\nstruct Publish {\n  Publish()\n  {\n'
            f'    OSData *d = OSData::withBytesNoCopy(const_cast<uint8_t *>(y700_wifi_fw_blob_{n}), {size});\n'
            f'    IOService *r = IOService::getResourceService();\n'
            f'    if (d && r) r->setProperty("y700-wifi-fw-{n}", d);\n'
            '    if (d) d->release();\n  }\n} gPublish;\n}  // namespace\n')
    (gen / 'Y700WifiFwPins.h').write_text('// Generated by drivers/Y700Wifi/compile.py from data/y700-wifi-board.toml.\n#pragma once\n'
        f'#define Y700_WIFI_FW_PARTS {parts}\n#define Y700_WIFI_FW_PART_BYTES {FW_PART_BYTES}ull\n'
        '#define Y700_WIFI_FW_PART_LIST(X) ' + ' '.join(f'X({n})' for n in range(parts)) + '\n'
        '#define Y700_WIFI_FW(X) \\\n' + ' \\\n'.join(rows) + '\n')
    return staged


def body(text: str, signature: str) -> str:
    """The body of the first function whose definition starts with `signature` (brace matched), '' when absent."""
    at = text.find(signature)
    if at < 0: return ''
    i = text.find('{', at)
    depth = 0
    for j in range(i, len(text)):
        depth += {'{': 1, '}': -1}.get(text[j], 0)
        if depth == 0: return text[i:j + 1]
    return ''


def audit_sources(core: str, glue: str, level_h: str, patch: str, fw: str = '', dp: str = '', hdrs: dict | None = None) -> list[str]:
    """Problems in the patched core (PianoWifi.cpp, WifiDp.h and, WF4, the headers `hdrs` names), the glue, the firmware receiver and the patch; [] when every rule holds."""
    e = []
    files = re.findall(r'^\+\+\+ b/(\S+)$', patch, re.M)
    if files != PATCHED or len(re.findall(r'^\+\+\+ ', patch, re.M)) != len(PATCHED):
        e.append(f'core.patch: files besides {PATCHED}, or not in that order ({files})')
    parts = re.split(r'(?m)^(?=--- a/)', patch)
    per = {re.search(r'^\+\+\+ b/(\S+)$', x, re.M).group(1): re.split(r'\n(?=@@ )', x)[1:] for x in parts if re.search(r'^\+\+\+ b/', x, re.M)}
    for name, want in HUNKS.items():
        if len(per.get(name, [])) != want: e.append(f'core.patch: {len(per.get(name, []))} hunks in {name}, expected {want}')
    hunks = [h for x in per.values() for h in x]
    if any(MARK not in h for h in hunks): e.append(f'core.patch: a hunk without {MARK}')
    # WF3 (docs/wifi-plan.md section 11): the transmit side as the Y700 firmware's own host sets it (facts from UniXNU_elden): the station bank 0x204
    # (index lookup, no AddrX/AddrY, no vdev-ID check), transmit cookies from 1, nothing sent before 350 ms after the station's up.
    # WifiDp.h gains no register write (reference A's 25 write() sites), and the bank is the only value that changed.
    if dp:
        if 'constexpr uint32_t kDpBankStationY700 = kDpBankEncapEthernet | kDpBankIndexLookup;' not in dp or \
           'static_assert(kDpBankStationY700 == 0x204u, "the Y700 station bank");' not in dp:
            e.append('WifiDp.h: the Y700 station bank is not 0x204 (encapsulation and index lookup only)')
        su = body(dp, 'inline void dpTxSetup(Dp &dp, const ChipIo &io, uint32_t vdevId, uint32_t pdevId, uint32_t searchIndex, uint32_t cacheSet)')
        SU = ('{usingnamespacedpdetail;dp.vdevId=vdevId;dp.pdevId=pdevId;dp.bank=0;dp.tclMetadata=kDpTclMetaVdevType|(vdevId&0xffu)<<kDpTclMetaVdevShift|'
              '(pdevId&0x3u)<<kDpTclMetaPdevShift;dp.searchIndex=searchIndex&0xfffffu;dp.cacheSet=cacheSet&0xfu;'
              'write(dp,io,kDpTclBankConfig+4*dp.bank,kDpBankStationY700);dp.txReady=dp.programmed;}')   # Codex WF3 round 3: the whole body
        if re.sub(r'\s+', '', re.sub(r'//[^\n]*', '', su)) != SU or re.search(r'write\([^;]*\bkDpBankStation\b', dp):
            e.append('WifiDp.h: the transmit side does not write the OEM station bank (or writes kDpBankStation)')
        flat = re.sub(r'\s+', '', re.sub(r'//[^\n]*', '', dp))   # Codex WF3 round 1: whitespace and comments do not hide a write
        sites = re.findall(r'(?<![A-Za-z0-9_.>])write\(([^;]*)\);', flat)
        if hashlib.sha256('\n'.join(sites).encode()).hexdigest() != DP_WRITE_SITES or len(re.findall(r'\.write\(', flat)) != 1 or \
           len(re.findall(r'(?<![A-Za-z0-9_])write\(', flat)) != 23 or \
           re.sub(r'\s+', '', body(dp, 'inline void write(Dp &dp, const ChipIo &io, uint32_t address, uint32_t value)')) != '{++dp.writes;io.write(io.ctx,address,value);}':
            e.append('WifiDp.h: a new register write (the write sites are not reference A\'s with the bank value changed)')
        # WF6: reference A's three pointer updates (the tails we consume, the idle ring's head, the TCL head) through pointer(), nothing else
        if re.findall(r'(?<![A-Za-z0-9_.>])pointer\(([^;]*)\);', flat) != DP_POINTER_SITES or len(re.findall(r'(?<![A-Za-z0-9_])pointer\(', flat)) != 3 or \
           re.sub(r'\s+', '', body(dp, 'inline void pointer(Dp &dp, const ChipIo &io, uint32_t address, uint32_t value)')) != \
           '{++dp.writes;(io.pointer?io.pointer:io.write)(io.ctx,address,value);}' or '#include "Y700WifiShadow.h"' in dp:
            e.append('WifiDp.h: the ring pointer updates are not reference A\'s three through pointer() (WF6 shadow registers)')
        # WF7 (docs/wifi-plan.md section 15): the idle ring second (places counted) and the link cookies, read back by index
        if flat.count(DP_ORDER) != 1 or flat.count('dp.blocksDone=place+1;') != 1 or 'dp.blocksDone=block+1;' in flat or \
           re.sub(r'\s+', '', body(dp, 'constexpr uint32_t y700BlockAt(uint32_t place)')) != BLOCK_AT or \
           flat.count('dp.y700IdleDone=true;') != 1 or flat.count('dp.y700IdleDone=false;') != 1 or \
           re.sub(r'\s+', '', re.sub(r'//[^\n]*', '', body(dp, 'constexpr uint32_t y700LinkCookie(uint32_t i)'))) != LINK_COOKIE[0] or \
           any(flat.count(x) != 1 for x in LINK_COOKIE[1:]) or \
           re.sub(r'\s+', '', re.sub(r'//[^\n]*', '', body(dp, 'inline bool y700LinkIndex(uint32_t cookie, uint32_t &index)'))) != LINK_INDEX or \
           'static_assert(y700LinkCookie(0) == 0x80000u && y700LinkCookie(32766) == 0xffe1eu' not in dp or '(i & 0xfffffu) << 12' in dp:
            e.append('WifiDp.h: the idle link ring not programmed second with the link cookies (WF7)')
        sd = re.sub(r'\s+', '', re.sub(r'//[^\n]*', '', body(dp, 'inline bool dpSend(Dp &dp, const ChipIo &io, const uint8_t *frame, uint32_t length)')))
        if 'constexpr uint32_t kDpTxCookieBase = 1;' not in dp or \
           'put32(e+4,uint32_t((b.bus>>32)&0xffu)|kDpRbmSw0<<8|(uint32_t(buffer+kDpTxCookieBase)&0xfffffu)<<12);put32(e+8,(dp.bank&0x3fu)<<kDpTclBankShift);' not in sd:
            e.append('WifiDp.h: transmit cookies do not start at 1')
        rt = re.sub(r'//[^\n]*', '', body(dp, 'inline uint32_t dpReapTx(Dp &dp, const ChipIo &io)'))
        if not re.search(r'const uint32_t index = cookie - kDpTxCookieBase;\s*if \(index < kDpTxBuffers && dp\.tx\[index\]\.busy && addrOf\(e\) == dp\.tx\[index\]\.bus\) \{\s*'
                         r'dp\.tx\[index\]\.busy = false;\s*dp\.tx\[index\]\.nextFree = uint16_t\(dp\.freeTx\);\s*dp\.freeTx = index;\s*\} else \+\+dp\.st\.txBadCookie;', rt) or \
           len(re.findall(r'\bcookie\b', rt)) != 2 or 'const uint32_t cookie = cookieOf(e), info0 = get32(e + 8);' not in rt or \
           'inline uint32_t cookieOf(const uint8_t *e) { return get32(e + 4) >> 12; }' not in dp:
            e.append('WifiDp.h: completions are not read back with cookies from 1')
    else:
        e.append('WifiDp.h: not given to the audit')
    if 'constexpr uint64_t kY700TxSettleMs = 350;' not in core: e.append('level 8: the transmit settle is not 350 ms')
    fo = body(core, 'void level8Follow(uint64_t now)')
    cflat = re.sub(r'\s+', '', re.sub(r'//[^\n]*', '', core))   # Codex WF3 round 3: no spacing or comment hides an assignment
    up = fo[fo.find('if (up && !gL8.txUp) {'):]
    if not re.search(r'if \(gArgs\.l8 & kL8Tx\) dpTxSetupPeer\(gDp, gChipIo, gLink\.options\.vdevId, kDpPdevSingle, peer\);\s*//[^\n]*\n\s*const bool settling = gDp\.txReady;\s*'
                     r'gDp\.txReady = false;\s*gL8\.txOpenAt = settling \? now \+ kY700TxSettleMs : 0;', up):
        e.append('level 8: the transmit side opens at the station\'s up (no settle)')
    # WF5 (docs/wifi-plan.md section 13): the TCL metadata's radio and the descriptor's PMAC are Linux's pdev 0 / PMAC 0 (kDpPdevSingle, reference
    # A's); the radio the start response names (word 6 plus one, 0 when none) is only logged.
    if len(re.findall(r'\bdpTxSetupPeer\(', core)) != 1 or \
       START_RADIO not in re.sub(r'\s+', '', re.sub(r'//[^\n]*', '', body(core, 'bool staHook(void *, uint32_t id, const uint8_t *payload, uint32_t length, uint64_t now)'))) or \
       len(re.findall(r'(?<![A-Za-z0-9_])gY700StartRadio(=(?!=)|\+\+|--|[-+*/%|&^]=|<<=|>>=)|(\+\+|--)gY700StartRadio(?![A-Za-z0-9_])', cflat)) != 2 or \
       len(re.findall(r'(?<![A-Za-z0-9_])gY700StartRadio(?![A-Za-z0-9_])', cflat)) != 5:
        e.append('level 8: the TCL metadata\'s radio is not pdev 0, or the start response\'s radio is more than logged')
    if dp:
        sd4 = re.sub(r'\s+', '', re.sub(r'//[^\n]*', '', body(dp, 'inline bool dpSend(Dp &dp, const ChipIo &io, const uint8_t *frame, uint32_t length)')))
        if 'put32(e+20,kDpTclTidOverwrite|(dp.tid&0xfu)<<kDpTclTidShift|(dp.vdevId&0xffu)<<kDpTclVdevShift);' not in sd4 or \
           'put32(e+12,(dp.tclMetadata&0xffffu)<<kDpTclCmdNumShift);' not in sd4:
            e.append('WifiDp.h: the descriptor\'s PMAC is not 0, or its metadata not the set-up\'s')
    hd = hdrs or {}
    # WF7: the initialisation carries Linux's flags2 (0x40220): reference A's constant with the peer metadata's version 2; its builder is reference A's
    if WF7_FLAGS2 not in re.sub(r'\s+', '', re.sub(r'//[^\n]*', '', hd.get('WifiHw.h', ''))):
        e.append('WifiHw.h: the initialisation\'s flags2 not Linux\'s 0x40220 (WF7)')
    if not re.search(r'if \(up && gL8\.txUp && gL8\.txOpenAt && now >= gL8\.txOpenAt\) \{[^\n]*\n\s*gL8\.txOpenAt = 0;\s*gDp\.txReady = gDp\.programmed;', fo) or \
       len(re.findall(r'(?<![A-Za-z0-9_])gDp\.txReady=(?!=)', cflat)) != 2 or len(re.findall(r'(?<![A-Za-z0-9_])gL8\.txOpenAt=(?!=)', cflat)) != 2 or \
       re.search(r'(\+\+|--)(gDp\.txReady|gL8\.txOpenAt)(?![A-Za-z0-9_])|(?<![A-Za-z0-9_])(gDp\.txReady|gL8\.txOpenAt)(\+\+|--|[-+*/%|&^]=|<<=|>>=)', cflat):
        e.append('level 8: the transmit side is opened somewhere besides the end of the settle')
    if 'if (up && gSta.authorized && !gL8.txOpenAt && (!request.nativeOwner || result == 1) && !gL8.linkUpTold) {' not in fo:
        e.append('level 8: the link is told up during the settle (an open network: en0 would keep a closed transmit side)')
    # WF5 (docs/wifi-plan.md section 13): the crash dump in 12 segments (more DMA memory, the same BHIe registers), its text read from the
    # host's copy only (Y700WifiDump.h: no store, no register, no volatile access), and the new log lines read memory only.
    dh = hd.get('Y700WifiDump.h', '')
    dflat5 = re.sub(r'\s+', '', re.sub(r'/\*.*?\*/|//[^\n]*', '', dh, flags=re.S))
    rh5 = hd.get('Y700WifiRddm.h', '')
    if 'if (!gY700ArenaBytes) gY700ArenaBytes = gArena.bytes;   // Y700-WF (WF5)' not in core or core.count('gY700ArenaBytes = ') != 1 or \
       'const bool y700Top = y700RddmPlan(gRddm, gArena, gY700ArenaBytes);' not in core or core.count('y700RddmPlan(') != 1 or \
       'if (!y700Top && !rddmPlan(gRddm, gArena, kRddmBytes)) {' not in core or len(re.findall(r'(?<![A-Za-z0-9_])rddmPlan\(', core)) != 1 or \
       'constexpruint32_tkY700DumpSegments=12;' not in re.sub(r'\s+', '', rh5) or flat_sha(rh5) != RDDM_H_SHA:
        e.append('crash dump: not 12 segments of 512 KiB, reference A\'s 9 where they were and 3 at the window\'s top (Y700WifiRddm.h pinned)')
    if flat_sha(dh) != DUMP_H_SHA: e.append('Y700WifiDump.h: more than reading the dump through rddmRead (the reviewed source is pinned)')
    if not dh or re.search(r'volatile|asm|\bwrite\b|\.seg\b|\bseg\[|reinterpret_cast<(?!constuint8_t\*>\(run\))|const_cast|\bio\b', dflat5) or \
       dflat5.count('rddmRead(r,') != 1 or dflat5.count('copy(') != 0:
        e.append('Y700WifiDump.h: more than reading the dump through rddmRead')
    if core.count('y700DumpText(gRddm, *rep, scratch, [](uint8_t *to, const uint8_t *from, uint32_t n) { memcpy(to, from, n); }, serial,') != 1 or \
       len(re.findall(r'\by700DumpText\(', core)) != 1:
        e.append('crash dump: its text read besides the host\'s copy (memcpy out of the segments, once per crash)')
    # WF5: no network's name in the dump's text: the profile's and every scan list entry's masked before any line is printed
    ct = core[core.find('Y700DumpText *text = '):core.find('IOFreeData(text, sizeof(Y700DumpText));')]
    mn = re.sub(r'\s+', '', re.sub(r'//[^\n]*', '', body(core, 'uint32_t y700MaskNames(char *text)\n{')))
    # Codex WF5 round 4: on reference A's texts the secret check comes before the names' mask (a name must not hide a label)
    order = all(0 <= core.find(a) < core.find(b) for a, b in (
        ('y700DumpScrub(rep->reason, sizeof rep->reason);', 'uint32_t names = y700MaskNames(rep->reason);'),
        ('y700DumpScrub(rep->string[i].text, sizeof rep->string[i].text);', 'names += y700MaskNames(rep->string[i].text);'),
        ('y700DumpScrub(description, sizeof description);', 'names += y700MaskNames(name) + y700MaskNames(description);'),
        ('y700DumpScrub(sfrName, sizeof sfrName);', 'names += y700MaskNames(sfrName);')))
    if not order: e.append('crash dump: its text printed without the network names masked (or masked before the secret check)')
    if mn != ('{uint32_tnames=y700MaskName(text,gSta.ssid,gSta.ssidLength);for(uint32_ti=0;gSta.env.scan&&gSta.env.scan->entries&&'
              'i<gSta.env.scan->count;++i)names+=y700MaskName(text,gSta.env.scan->entries[i].ssidRaw,gSta.env.scan->entries[i].ssidLength);'
              'returnnames;}') or \
       '*text, [&names](char *t) { names += y700MaskNames(t); });' not in ct or core.count('y700MaskName(') != 2 or \
       len(re.findall(r'\by700MaskNames\(', core)) != 8 or len(re.findall(r'\by700DumpScrub\(', core)) != 5 or \
       'if (!t || !name || !length) return 0;' not in dh:
        e.append('crash dump: its text printed without the network names masked')
    if hashlib.sha256('\n'.join(access_sites(core)).encode()).hexdigest() != ACCESS_SHA:
        e.append('a new register access or command site (WF5: the statements that reach the chip are not the reviewed ones)')
    for name, src in (('PianoWifi.cpp', core), ('WifiDp.h', dp), *((n, hd.get(n, '')) for n in ('WifiHtt.h', 'WifiCe.h', 'WifiWlfw.h', 'Y700WifiShadow.h', 'WifiSta.h', 'WifiHw.h', 'WifiAssocSnapshot.h') + WF11_HEADERS + WF12_HEADERS)):
        if flat_sha(src) != CORE_SHA[name]: e.append(f'{name}: not the reviewed source (WF5 pins the patched core whole: a new register access or command site?)')
    if re.sub(r'\s+', '', re.sub(r'//[^\n]*', '', body(core, 'bool y700IdleRegs(uint32_t out[4])'))) != IDLE_REGS or \
       len(re.findall(r'\by700IdleRegs\(', core)) != 8:   # WF6: its declaration and the sample after the programming; WF7: the track, the re-write
        e.append('a new register access or command site (WF5: the idle ring\'s registers besides the TCL\'s window)')
    # WF7 (docs/wifi-plan.md section 15): the configuration read (three reads, no write), the head written again only in y700IdleRearm,
    # after the configuration was found ours, with its block's value; nothing else of dpdetail's writes from here.
    ra = re.sub(r'\s+', '', re.sub(r'//[^\n]*', '', body(core, 'void y700IdleRearm()')))
    if re.sub(r'\s+', '', re.sub(r'//[^\n]*', '', body(core, 'bool y700IdleCfgOurs(uint32_t cfg[3])'))) != IDLE_CFG or \
       len(re.findall(r'\by700IdleCfgOurs\(', core)) != 3 or cflat.count('dpdetail::pointer(') != 1 or ra.count(REARM_PTR) != 1 or \
       'constuint32_twant=gDp.idle.ours*gDp.idle.words;' not in ra or not (0 <= ra.find(REARM_GUARD) < ra.find('if(up[0]==want){') < ra.find(REARM_WRITE) < ra.find(REARM_PTR)) or ra.count('if(up[0]==want){') != 1 or \
       ra.count('return;') != 3 or re.search(r'dpdetail::(write|program)\b', cflat) or len(re.findall(r'\by700IdleRearm\(', core)) != 2:
        e.append('WF7: the idle ring\'s head written again besides once, with its value, after its configuration was found ours')
    # WF8 (docs/wifi-plan.md section 16): the menu's wait sampled (no access of its own, at most 16 lines, the idle loop only); the menu's
    # access point left to 5 GHz first
    tw = re.sub(r'\s+', '', re.sub(r'//[^\n]*', '', body(core, 'void y700IdleTrackWait()')))
    pt = re.sub(r'\s+', '', re.sub(r'//[^\n]*', '', body(core, 'bool profileToSta(Sta &s, uint32_t &generationSeen, uint64_t now)')))
    if tw != TRACK_WAIT or 'constexpruint32_tkY700IdleWaitLines=16;' not in cflat or len(re.findall(r'\by700IdleTrackWait\(', core)) != 2 or \
       cflat.count(TRACK_WAIT_CALL) != 1 or pt.count(MENU_BSSID) != 1 or pt.count('menuBssidLeft') != 4 or 'boolmenuBssidLeft=false;' not in pt:
        e.append('WF8: the menu\'s wait sampled beyond its 16 lines or outside the idle loop, or the menu\'s access point not left to 5 GHz first')
    # WF10: the 5 GHz probe: a pure look at the scan list (no access, the PHY wanted above legacy, 5 GHz first), whose one effect is the
    # rejoin's scanFirst, set once in profileToSta after a profile was handed over
    p5 = re.sub(r'\s+', '', re.sub(r'//[^\n]*', '', body(core, 'bool y700Probe5(const Sta &s)')))
    if p5 != PROBE5 or len(re.findall(r'\by700Probe5\(', core)) != 2 or pt.count(PROBE5_CALL) != 1 or \
       len(re.findall(r'scanFirst\s*=[^=]', cflat)) != 2 or cflat.count('o.scanFirst=gRejoinScanCause!=0;') != 1:
        e.append('WF10: the 5 GHz probe does more than one scan of our own before the choice, or without its conditions')
    # WF11 (docs/status/wf11.md): WPA3. The four new headers reach nothing (no access site, no kernel call, no volatile but the wipes);
    # WifiSta.h's hooks each once (WPA2 without the permission bits takes reference A's path; the device's start keeps PMF off, the peer's
    # association carries the negotiated PMF); the glue's rules (WF11_CORE).
    st = hd.get('WifiSta.h', '')
    if any(st.count(x) != 1 for x in WF11_STA) or st.count('y700SecurityFits(') != 1 or st.count('y700SaeRx(') != 1 or st.count('y700PostSae(') != 1 or \
       'v.pmf = false;' not in st or st.count('a.pmf = ') != 1 or 'a.pmf = false;' in st or st.count('y700AssocRsn(') != 1:
        e.append('WF11: WifiSta.h\'s WPA3 hooks are not each once with their conditions (WPA2 must take reference A\'s path)')
    for name in WF11_HEADERS + WF12_HEADERS:
        src = hd.get(name, '')
        flat11 = re.sub(r'/\*.*?\*/|//[^\n]*', '', src, flags=re.S)
        if not src or access_sites(src) or re.search(r'\b(read_random|IOLog|IOMalloc|kalloc|asm|__asm__|barRd|barWr|chipWrite|linkSendWmi|ml_io_map)\b', flat11) or \
           len(re.findall(r'\bvolatile\b', flat11)) != (2 if name == 'Y700WifiCrypto.h' else 0):
            e.append(f'WF11: {name} reaches beyond memory (an access, a kernel call or a volatile store)')
    rh11 = hd.get('Y700WifiRsn.h', '')
    if 'constexpr uint8_t kY700ProfileAkm6 = 1u << 0;' not in rh11 or 'constexpr uint8_t kY700ProfileSae = 1u << 1;' not in rh11:
        e.append('WF11: the profile\'s permission bits are not the front end\'s (1 PSK-SHA256, 2 SAE)')
    if any(core.count(x) != 1 for x in WF11_CORE) or core.count('read_random(') != 2 or core.count('y700KernelEapol(') != 2 or \
       '    if (lost) {   // Codex WF11 P1' not in core or \
       len(re.findall(r'y700\.allow\s*=[^=]', core)) != 1 or core.count('gPortAuthorizeSeq = kY700KernelSeq;') != 1:
        e.append('WF11: the kernel\'s handshake glue breaks a rule (the client refused, no profile sent, keys after our message, RNG, permission)')
    # WF12 (docs/status/wf12.md)
    if any(dp.count(x) != 1 for x in WF12_DP) or any(st.count(x) != 1 for x in WF12_STA) or any(core.count(x) != 1 for x in WF12_CORE) or \
       core.count('y700MfpOpen(') != 1 or core.count('y700MfpEvent(') != 2 or core.count('y700.keyed = ') != 1:
        e.append('WF12: A-MSDU, protected management frames, the comeback, the named scan or HT20: a rule is broken')
    # WF6 (docs/wifi-plan.md section 14): Linux's 36 shadow registers in the QMI WLAN configuration at stage 8 (y700-wifi-shadow=0: none),
    # used only once the exchange completed, only for the update writes (a ring's set-up writes its head and tail directly).
    ce, wl, sh = hd.get('WifiCe.h', ''), hd.get('WifiWlfw.h', ''), hd.get('Y700WifiShadow.h', '')
    ceflat = re.sub(r'\s+', '', re.sub(r'//[^\n]*', '', ce))
    if re.findall(r'(?<![A-Za-z0-9_.>])chipPointer\(([^;]*)\);', ceflat) != CE_POINTER_SITES or len(re.findall(r'(?<![A-Za-z0-9_])chipPointer\(', ceflat)) != 3 or \
       re.sub(r'\s+', '', body(ce, 'inline void chipPointer(Ce &ce, const ChipIo &io, uint32_t address, uint32_t value)')) != \
       '{++ce.writes;(io.pointer?io.pointer:io.write)(io.ctx,address,value);}' or \
       'void(*pointer)(void*ctx,uint32_taddress,uint32_tvalue)=nullptr;};' not in ceflat or ceflat.count('io.pointer') != 2:
        e.append('WifiCe.h: the copy engine\'s pointer updates are not reference A\'s three through chipPointer() (WF6 shadow registers)')
    shl = re.findall(r'0x[0-9a-f]+', re.sub(r'//[^\n]*', '', sh[sh.find('kY700Shadow[kY700ShadowCount] = {'):sh.find('};', sh.find('kY700Shadow[kY700ShadowCount] = {'))]))
    if shl != SHADOW_LIST or 'constexpr uint32_t kY700ShadowBase = 0x8fc, kY700ShadowCount = 36;' not in sh:
        e.append('Y700WifiShadow.h: not Linux\'s 36 shadow registers in its order from 0x8fc')
    if wl.count('c.shadowCount = c.shadow ? y700ShadowList(c.shadowRegisters, kShadowRegisters) : 0;') != 1 or 'shadowList(c.shadowRegisters' in wl or \
       len(re.findall(r'(?<![A-Za-z0-9_.>])shadowCount\s*=[^=]', wl)) != 1:
        e.append('WifiWlfw.h: the WLAN configuration does not carry Linux\'s shadow list')
    pt = re.sub(r'\s+', '', re.sub(r'//[^\n]*', '', body(core, 'void chipIoPointer(void *, uint32_t address, uint32_t value)')))
    if pt != SHADOW_PTR or 'const ChipIo gChipIo = {nullptr, chipIoRead, chipIoWrite, chipIoPointer};' not in core or \
       len(re.findall(r'\bchipIoPointer\b', core)) != 2 or len(re.findall(r'\by700ShadowAt\(', core)) != 1:
        e.append('the shadow registers: an update besides a listed register once the firmware took the list (chipIoPointer)')
    if 'gArgs.shadow = y700_wifi_shadow() == 1 ? 1u : 0u;' not in body(core, 'void readArgs()') or len(re.findall(r'gArgs\.shadow\s*=[^=]', core)) != 1 or \
       'y700ShadowLive = false;   // Y700-WF (WF6)' not in core or \
       'y700ShadowLive = done && gArgs.shadow && gClient.shadowCount == kY700ShadowCount;' not in core or \
       len(re.findall(r'(?<![A-Za-z0-9_])y700ShadowLive(=(?!=)|[-+*/%|&^]=|<<=|>>=|\+\+|--)|(\+\+|--)y700ShadowLive(?![A-Za-z0-9_])|&y700ShadowLive\b', cflat)) != 2 or \
       not (0 <= core.find('y700ShadowLive = false;   // Y700-WF (WF6)') < core.find('if (!wlfwStart(gClient, io, gArgs.mode, gArgs.shadow)) {') < \
            core.find('y700ShadowLive = done && gArgs.shadow')):
        e.append('the shadow registers: live besides the end of a completed exchange that sent the list')
    gs = re.sub(r'\s+', '', re.sub(r'//[^\n]*', '', body(glue, 'extern "C" uint32_t y700_wifi_shadow(void)')))
    if gs != ('{constuint32_ton=gLevel==8&&arg("y700-wifi-shadow",1)!=0?1u:0u;IOLog("Y700Wifi:shadowregisters%s(docs/wifi-plan.mdsection14)\\n",'
              'on?"on:Linux\'s36":"off");returnon;}') or \
       'arg("y700-wifi-shadow", 1) != 0' not in re.sub(r'//[^\n]*', '', body(glue, 'extern "C" uint32_t y700_wifi_shadow(void)')):   # Codex WF6 round 2   # Codex WF6 round 1 P2: the name's spaces
        e.append('glue: the shadow registers besides stage 8 (y700-wifi-shadow=0 off)')
    lg = body(core, 'void y700LogStaCommand(const uint8_t *msg, uint32_t n)')
    if not lg or re.search(r'\b(barRd|barWr|chipRead|chipWrite|linkSend\w*|wmiPut|wr32|post|staSent)\s*\(|\bmsg\s*\[[^]]*\]\s*=[^=]', lg):
        e.append('a new register access or command site (WF5: the commands\' read-back does more than read)')
    # The level, and no inherited tunable.
    if 'gArgs.level = y700_wifi_level();' not in core: e.append('readArgs: the level is not y700_wifi_level()')
    if re.search(r'bootArg\("piano-wifi",', core): e.append('readArgs: piano-wifi still read as the level')
    if len(re.findall(r'gArgs\.level\s*=[^=]', core)) != 1: e.append('gArgs.level assigned more than once')
    ba = body(core, 'uint32_t bootArg(const char *name, uint32_t fallback)')
    if not re.fullmatch(r'\{\s*(//[^\n]*\n\s*)*return y700_wifi_tunable\(name, fallback\);\s*\}', ba): e.append('bootArg: the core reads its piano-wifi-* tunables')
    tf = body(level_h, 'constexpr uint32_t y700WifiTunable(')
    # WF10: and phy (y700-wifi-phy: 0-3 as given, WF12: 4 HT20, above 4 legacy, 3 when not given)
    if re.findall(r'"([^"]+)"', tf) != ['piano-wifi-apple80211', 'piano-wifi-native-boot', 'piano-wifi-en0', 'piano-wifi-phy'] or tf.count('return') != 5 or \
       'return net == 2 ? 1u : 0u;' not in tf or 'return en0Given ? (en0 ? 1u : 0u) : fallback;' not in tf or \
       'return phyGiven ? (phy <= 4 ? phy : 0u) : kY700WifiPhyDefault;' not in tf or 'constexpr uint32_t kY700WifiPhyDefault = 3;' not in level_h:
        e.append('Y700WifiLevel.h: a tunable besides apple80211/native-boot (from y700-wifi-net), en0 (y700-wifi-en0) and phy (y700-wifi-phy)')
    gt = body(glue, 'extern "C" uint32_t y700_wifi_tunable(const char *name, uint32_t fallback)')
    if re.findall(r'\barg\("([^"]+)"', gt) != ['y700-wifi-net', 'y700-wifi-en0', 'y700-wifi-phy'] or \
       'return y700WifiTunable(name, fallback, net, en0Given, en0, phyGiven, phy);' not in gt or \
       'const uint32_t phy = arg("y700-wifi-phy", 0, &phyGiven);' not in gt or 'const uint32_t en0 = arg("y700-wifi-en0", 0, &en0Given);' not in gt:   # Codex WF10 round 1 P2
        e.append('glue: y700_wifi_tunable reads more than y700-wifi-net, y700-wifi-en0 and y700-wifi-phy')
    if re.findall(r'\bPE_parse_boot_arg\w*\("([^"]*)"', core) != ['piano-wifi-country'] or len(re.findall(r'\bPE_parse_boot_arg', core)) != 1:
        e.append('a boot-argument read besides piano-wifi-country (level 6 only)')
    # Stage 1 stores nothing.
    hw = body(core, 'void hwWrite(void *, unsigned win, uint32_t off, uint32_t value, const char *what)')
    if not re.match(r'\{\s*if \(gArgs\.level < 2\) \{\s*(//[^\n]*)?\s*\+\+gBadAccess;\s*note\([^;]*\);\s*return;\s*\}', hw): e.append('hwWrite: no stage-1 refusal first')
    sp = body(core, 'void spmiWr(void *, Window w, uint32_t off, uint32_t value)')
    if not re.match(r'\{\s*//[^\n]*\n\s*if \(gArgs\.level < 2 \|\| w != Window::obsv \|\| [^{}]*\) \{\s*\+\+gSpmiRefused;\s*return;\s*\}', sp):
        e.append('spmiWr: no stage-1 refusal first')
    rp = body(core, 'int rpmhSend(')
    if 'if (gArgs.level < 2) return -1;' not in rp or rp.find('if (gArgs.level < 2) return -1;') > rp.find('piano_rpmh_write_batch'):
        e.append('rpmhSend: no stage-1 refusal before the RPMh batch')
    if 'if (!runSurvey()) return;' not in body(core, 'void PianoWifi::run()'): e.append('run: the ladder does not stop after the survey')
    if not re.search(r'if \(gArgs\.level < 2\) \{\s*unmapAll\(\);\s*return false;\s*\}\s*return true;\s*\}', body(core, '__attribute__((noinline)) bool PianoWifi::runSurvey()')):
        e.append('runSurvey: stage 1 does not end after the survey')
    rpass = body(core, 'int PianoWifi::runPass(uint32_t pass, PowerState &power, const Options &opt)')
    for gate, first in (('if (gArgs.level < 3) return kPassEnd;', 'nocVote(true);'), ('if (gArgs.level < 4) return kPassEnd;', 'reportStack("level 4 begins");')):
        if core.count(gate) != 1 or not (0 <= rpass.find(gate) < rpass.find(first)): e.append(f'runPass: the gate "{gate}" is not there once, before {first}')
    if core.count('options.handOff = gArgs.level >= 7 && !(gArgs.l6pre & kPreNoScan);') != 1: e.append('level 6 hands its device to level 7 below level 7')
    if not (0 <= rpass.find('if (gArgs.level < 3) return kPassEnd;') < rpass.find('gPcieTouched = true;') < rpass.find('rc = linkUp(link, power, gHw, opt);')):
        e.append('runPass: PCIe0 marked as touched outside level 3')
    # No SMMU, DMA window or BAR0 store below level 4; no PCIe power-down by stage 2.
    for sig, guard, what in (('bool smmuStream(uint16_t stream)', 'if (gArgs.level < 4) return false;', 'smmuStream'),
                             ('bool dmaWindow()', 'if (gArgs.level < 4) return false;', 'dmaWindow'),
                             ('bool iovaWindow()', 'if (gArgs.level < 4) return false;', 'iovaWindow'),
                             ('void barWr(void *, uint32_t off, uint32_t value)', 'if (gArgs.level < 4) return;', 'barWr')):
        if not re.match(r'\{\s*' + re.escape(guard), body(core, sig)): e.append(f'{what}: writes possible below level 4')
    if '} else if (gArgs.smmu && gArgs.level >= 4) {' not in core: e.append('level 3: the SMMU tail runs below level 4')
    if not re.match(r'\{\s*if \(gArgs\.level < 3 \|\| !gPcieTouched\) return \{\};', body(core, 'PcieSleepState pcieDownNow()')):
        e.append('pcieDownNow: stage 2 can power PCIe0 down')
    if core.count('pciePowerDown(') != 1 or core.count('gPcieTouched = true;') != 1: e.append('PCIe0 powered down or marked from a new place')
    if not re.match(r'\{\s*if \(gArgs\.level <= 8\) return pianopower::kAckNow;', body(core, 'IOReturn PianoWifi::setPowerState(unsigned long state, IOService *)')):
        e.append('setPowerState: this build can stop the radio')
    if 'if (gArgs.level > 8 && (specifier == kIOMessageSystemWillPowerOff || specifier == kIOMessageSystemWillRestart)) stopRadio("shutdown");' not in core:
        e.append('systemWillShutdown: this build can stop the radio')
    if core.count('wr32(gSmmuVa') != 3: e.append('a new SMMU store site')
    if len(re.findall(r'\bwr32\s*\(', core)) != 6: e.append('a new MMIO store site (wr32)')
    if len(re.findall(r'"st[rp][a-z]*\s', core)) != 2: e.append('a new store site (inline asm)')
    if len(re.findall(r'\*\s*reinterpret_cast<volatile[^>]*>\([^)]*\)\s*=[^=]', core)) != 1: e.append('a new store site (volatile pointer)')
    if 'gArgs.iova = bootArg("piano-wifi-iova", 1);' not in core: e.append('readArgs: no 32-bit DMA window by default')
    if not re.search(r'const int end = runPass\(pass, power, opt\);\s*y700_wifi_ladder_end\(gPass\.level, gPass\.failed \? 1 : 0, piano_wifi_stage\);', core):
        e.append('run: no LADDER line after the pass')
    # The ladder: from start() for stages 1-3, and for 4-8 only with the holders; else from setProperties on a complete upload, at most once.
    st = body(core, 'bool PianoWifi::start(IOService *provider)')
    if not re.search(r'registerService\(\);\s*(//[^\n]*\n\s*){3}if \(gArgs\.level >= 1 && \(gArgs\.level <= 3 \|\| \(gArgs\.level <= 8 && y700_wifi_firmware_builtin\(\)\)\)\) \{\s*thread_t worker = nullptr;\s*retain\(\);', st):
        e.append('start: the ladder does not start for stages 1-3, or starts 4-8 without the holders')
    sp = body(core, 'IOReturn PianoWifi::setProperties(OSObject *properties)')
    if not re.search(r'bool idle = false;[^\n]*\n\s*if \(status == kIOReturnSuccess && complete && !__atomic_compare_exchange_n\(&hardwareWorkerStarted, &idle, true,', sp) or \
       not re.search(r'\} else if \(status == kIOReturnSuccess && complete\) \{\s*thread_t worker = nullptr;', sp) or \
       sp.count('kernel_thread_start(') != 1 or 'clientHasPrivilege(current_task(), kIOClientPrivilegeAdministrator)' not in sp:
        e.append('setProperties: the ladder may start twice, or an upload is taken without the administrator privilege')
    if 'y700_wifi_firmware_wait' in core: e.append('thread: an old firmware wait')
    # The shared words: both SMMU programming paths under the apps-SMMU word; no en0 hand-over.
    ss = body(core, 'bool smmuStream(uint16_t stream)')
    if not re.search(r'Sm8750AppsSmmuGuard smmuGuard\(0x57494630u\);\s*if \(!smmuGuard\.held\) \{[^{}]*return false;\s*\}\s*const SmmuPlan p = planSmmuStream', ss) or \
       ss.find('smmuGuard') > ss.find('applySmmuStream('):
        e.append('smmuStream: the bypass bank is chosen or programmed without the apps-SMMU word')
    if core.count('Sm8750AppsSmmuGuard smmuGuard(0x57494630u);') != 2: e.append('the apps-SMMU word: not taken by both SMMU paths')
    vl = body(core, 'int hwVoteLock(void *, int take)')
    tk = vl[vl.find('if (lockAcquire(&sm8750_gcc_vote_owner'):]
    if not re.search(r'if \(lockAcquire\(&sm8750_gcc_vote_owner, &waits, 5000\)\) \{\s*gVoteWaits = waits;[^\n]*\n\s*return 0;\s*\}', tk) or \
       not re.search(r'return 1;\s*\}$', vl.strip()):
        e.append('hwVoteLock: the GCC votes change without the kernel word, or it logs while the word is held')
    if core.count('kernel_thread_start(&PianoWifi::thread, this, &worker)') != 2: e.append('the ladder thread started from a new place')
    # The hooks, where 5aaee9 put them.
    if not re.search(r'piano_wcn_pmu_lock\(&gWcn\.rails, 1\);\s*if \(!rc\) \{\s*y700_wifi_before_rails\(\);[^\n]*\n\s*rc = piano_wcn_rails_get', core):
        e.append('y700_wifi_before_rails: not right before the rails, inside the PMU lock')
    if not re.search(r'rc = powerUp\(power, gHw, opt\);\s*if \(!rc\) y700_wifi_after_power\(\);', core):
        e.append('y700_wifi_after_power: not right after a successful power-up')
    if core.count('y700_wifi_before_rails()') != 1 or core.count('y700_wifi_after_power()') != 1: e.append('a hook called twice')
    # The glue.
    if 'constexpr uint32_t kY700WifiMaxStage = 8;' not in level_h: e.append('Y700WifiLevel.h: the stage cap is not 8')
    if 'if (asked > kY700WifiMaxStage) return (*why = kY700WifiAbove), 0u;' not in level_h: e.append('Y700WifiLevel.h: stages above 8 run')
    # kernel/0070: the shared words are declared, never defined, in the glue (a definition would be a copy nobody else sees).
    for w in ('piano_wcn_rails_state', 'piano_wcn_pmu_owner', 'sm8750_apps_smmu_owner', 'sm8750_gcc_vote_owner', 'sm8750_aoss_qmp_owner', 'piano_spmi_words'):
        if not re.search(r'extern "C" [^;\n]*\b' + w + r';', glue): e.append(f'glue: {w} is not declared extern "C"')
        if re.search(r'^(?!extern)[^\n/]*\b' + w + r'\s*(=|\{|;)', glue, re.M): e.append(f'glue: a local definition of {w} (the kernel\'s word, kernel/0070)')
    # The receiver (docs/wifi-macos.md 6.5): refused with the holders and below stage 4; published only after every pin matched.
    if fw:
        acc = body(fw, 'IOReturn erhai_wifi_accept_firmware(OSData *&upload, OSDictionary *input, uint64_t offset, bool *complete)')
        if not re.match(r'\{\s*\*complete = false;\s*if \(holders\(\)\) \{[^{}]*return kIOReturnUnsupported;\s*\}\s*if \(y700_wifi_stage\(\) < 4\) \{[^{}]*return kIOReturnUnsupported;\s*\}', acc):
            e.append('firmware: an upload is taken beside the holders or below stage 4')
        if not (0 <= acc.find('pianowifi::sha256Same(result, f.digest)') < acc.find('__atomic_store_n(&images, assembled, __ATOMIC_RELEASE);') < acc.find('*complete = true;')) or \
           acc.count('*complete = true;') != 1 or acc.count('__atomic_store_n(&images') != 1:
            e.append('firmware: an upload is published before every member matched its pin')
        if 'pianowifi::sha256Same(got, i.digest)' not in fw: e.append('firmware: the holders are not hashed against the pins')
        if not re.search(r'const bool same = sized && pianowifi::sha256Same\(result, f\.digest\);\s*IOLog\([^;]*;\s*if \(!same\) \{\s*assembled->release\(\);\s*return kIOReturnBadMedia;\s*\}', acc):
            e.append('firmware: a member that differs from its pin is not refused')
        if 'chunk->getLength() > kChunkMax' not in acc or 'constexpr uint32_t kChunkMax = 0x280000;' not in fw: e.append('firmware: chunks above 0x280000 bytes accepted')
    if not re.search(r'if \(gLevel < 2\) return;\s*if \(!arg\("y700-wifi-pdc", 1\)\)', glue): e.append('glue: QMP possible at stage 1')
    br = body(glue, 'extern "C" void y700_wifi_before_rails(void)')
    if not re.search(r'if \(!qmpTake\(\)\) \{[^{}]*return;\s*\}', br) or br.count('qmpGive();') != 1 or \
       not (0 <= br.find('qmpTake()') < br.find('Sm8750AossQmpInit(') < br.find('Sm8750AossQmpSend(') < br.find('qmpGive();')):
        e.append('glue: the QMP messages are sent without the AOSS lock word held throughout')
    if 'if (gLevel < 2 || arg("y700-wifi-sol", 0) != 1) return;' not in glue: e.append('glue: GPIO 202 driven without y700-wifi-sol=1')
    sol = body(glue, 'void surveyHostSol()')
    if not sol or re.search(r'\]\s*=[^=]|\n\s*\*', sol) or 'const volatile uint32_t *pin' not in sol: e.append('glue: the GPIO 202 survey stores')
    stores = re.findall(r'\bpin\[[01]\]\s*=[^=]', glue)
    if len(stores) != 2: e.append(f'glue: {len(stores)} GPIO stores, expected the two of y700_wifi_after_power')
    if re.search(r'\b(smc|hvc)\b', re.sub(r'//[^\n]*', '', glue)): e.append('glue: smc/hvc')
    if not re.search(r'const bool qualcomm = \(\(midr >> 24\) & 0xff\) == 0x51;\s*if \(!qualcomm\) gLevel = 0;', glue): e.append('glue: no emulator guard')
    if not re.search(r'const bool placed = gLevel && chosenMatches\(\);\s*if \(!placed\) gLevel = 0;', glue): e.append('glue: no /chosen/y700-wifi guard')
    # The order of /chosen/y700-wifi (tools/wifi/wificheck.py ORDER, then the three pins and the flags); tests/wifi_host.cpp holds the values.
    if CHOSEN_ORDER not in re.sub(r'\s+', ' ', glue): e.append('glue: /chosen/y700-wifi compared in another order')
    return e


def headers(where: Path) -> dict:
    """WF4: the patched headers of core.patch besides WifiDp.h, and our own."""
    h = {n: (where / n).read_text() for n in ('WifiHtt.h', 'WifiCe.h', 'WifiWlfw.h')}   # WF6: the last two
    h['Y700WifiShadow.h'] = (HERE / 'Y700WifiShadow.h').read_text()   # WF6
    h['Y700WifiDump.h'] = (HERE / 'Y700WifiDump.h').read_text()   # WF5
    h['Y700WifiRddm.h'] = (HERE / 'Y700WifiRddm.h').read_text()
    h['WifiSta.h'] = (where / 'WifiSta.h').read_text()   # WF11
    for n in ('WifiHw.h', 'WifiAssocSnapshot.h'): h[n] = (where / n).read_text()   # WF12
    for n in WF11_HEADERS + WF12_HEADERS: h[n] = (HERE / n).read_text()
    return h


def self_test(core_path: str | None) -> None:
    board = tomllib.loads((HERE.parent.parent / 'data/y700-wifi-board.toml').read_text())
    h = board_header(board)
    for want in ('#define ERHAI_WIFI_WLAN_EN 16', '#define ERHAI_WIFI_PERST 102', '#define ERHAI_WIFI_BT_PAGE 138', '#define Y700_WIFI_HOST_SOL 202',
                 'X("vddaon", "vreg_s4d_0p85", "smpd4", 3, 4, 0, 3, 876, 1036, 7)', 'X("vdda-pll", "vreg_l3g_1p2", "ldog3", 6, 0, 3, 0, 1200, 1256, 7)',
                 '#define ERHAI_WIFI_AMSS_SIZE 6959168'):
        if want not in h: sys.exit(f'self-test: board header lacks {want}')
    bad = 0
    for label, change in [('pin twice', lambda b: b['wifi'].__setitem__('perst', 16)), ('pin 216', lambda b: b['wifi'].__setitem__('wake', 216)),
                          ('rails order', lambda b: b['wifi']['rails'].reverse()), ('range', lambda b: b['wifi']['rails'][2].__setitem__('min_mv', 2000)),
                          ('resource', lambda b: b['wifi']['rails'][0].__setitem__('resource', 'bob1')),
                          ('firmware missing', lambda b: b['wifi']['firmware'].pop()),
                          ('firmware sha', lambda b: b['wifi']['firmware'][0].__setitem__('sha256', 'x' * 64))]:
        b = tomllib.loads((HERE.parent.parent / 'data/y700-wifi-board.toml').read_text()); change(b)
        try: board_header(b)
        except ValueError: bad += 1; continue
        sys.exit(f'self-test: board header accepted a damaged board ({label})')
    print(f'ok   board header: Y700 values, {bad} damaged boards refused')
    if not core_path: print('--   core audit self-test skipped (no patched PianoWifi.cpp given)'); return
    core, glue = Path(core_path).read_text(), (HERE / 'Y700WifiBoard.cpp').read_text()
    dp = (Path(core_path).parent / 'WifiDp.h').read_text()
    level_h, patch, fw = (HERE / 'Y700WifiLevel.h').read_text(), (HERE / 'core.patch').read_text(), (HERE / 'Y700WifiFirmware.cpp').read_text()
    hd = headers(Path(core_path).parent)
    if (p := audit_sources(core, glue, level_h, patch, fw, dp, hd)): sys.exit(f'self-test: the real sources fail: {p}')
    def sub(old, new, count=1):
        return lambda c, g, l, p, f: (c.replace(old, new, count), g, l, p, f)
    def gsub(old, new):
        return lambda c, g, l, p, f: (c, g.replace(old, new, 1), l, p, f)
    def lsub(old, new):
        return lambda c, g, l, p, f: (c, g, l.replace(old, new, 1), p, f)
    def fsub(old, new):
        return lambda c, g, l, p, f: (c, g, l, p, f.replace(old, new, 1))
    def dsub(old, new):   # WF3: WifiDp.h (the sixth part)
        return ('dp', old, new)
    def hsub(name, old, new):   # WF4: a patched header besides WifiDp.h, or one of ours
        return ('hdr', name, old, new)
    mutations = [
        ('level from piano-wifi', sub('gArgs.level = y700_wifi_level();', 'gArgs.level = bootArg("piano-wifi", 0);'), 'level is not'),
        ('level assigned again', sub('  gArgs.spmi = bootArg("piano-wifi-spmi", 0);', '  gArgs.level = 3; gArgs.spmi = bootArg("piano-wifi-spmi", 0);'), 'more than once'),
        ('tunables read', sub('  return y700_wifi_tunable(name, fallback);', '  uint32_t v = fallback; if (PE_parse_boot_argn(name, &v, sizeof v)) return v;\n  return y700_wifi_tunable(name, fallback);'), 'bootArg'),
        ('a fifth tunable', lsub('  if (y700WifiSame(name, "piano-wifi-en0"))', '  if (y700WifiSame(name, "piano-wifi-rxba")) return 3u;\n  if (y700WifiSame(name, "piano-wifi-en0"))'), 'a tunable besides'),
        ('phy default legacy', lsub('constexpr uint32_t kY700WifiPhyDefault = 3;', 'constexpr uint32_t kY700WifiPhyDefault = 0;'), 'a tunable besides'),   # WF10
        ('phy above 4 kept', lsub('(phy <= 4 ? phy : 0u)', '(phy <= 4 ? phy : 3u)'), 'a tunable besides'),
        ('phy always', lsub('return phyGiven ? (phy <= 4 ? phy : 0u) : kY700WifiPhyDefault;', 'return 3u;'), 'a tunable besides'),
        ('apple80211 always', lsub('return net == 2 ? 1u : 0u;', 'return 1u;'), 'a tunable besides'),
        ('glue reads another', gsub('  const uint32_t en0 = arg("y700-wifi-en0", 0, &en0Given);', '  const uint32_t en0 = arg("y700-wifi-en0", 0, &en0Given) | arg("y700-wifi-rxba", 0);'), 'reads more than'),
        ('glue phy never given', gsub('arg("y700-wifi-phy", 0, &phyGiven)', 'arg("y700-wifi-phy", 0)'), 'reads more than'),   # Codex WF10 round 1 P2
        ('glue en0 never given', gsub('arg("y700-wifi-en0", 0, &en0Given)', 'arg("y700-wifi-en0", 0)'), 'reads more than'),
        ('glue phy from another', gsub('arg("y700-wifi-phy", 0, &phyGiven)', 'arg("piano-wifi-phy", 0, &phyGiven)'), 'reads more than'),   # WF10
        ('hwWrite guard gone', sub('  if (gArgs.level < 2) {   // Y700-WF: stage 1 is read only', '  if (false) {   // Y700-WF: stage 1 is read only'), 'hwWrite'),
        ('hwWrite guard level 1', sub('  if (gArgs.level < 2) {   // Y700-WF: stage 1 is read only', '  if (gArgs.level < 1) {   // Y700-WF: stage 1 is read only'), 'hwWrite'),
        ('hwWrite no return', sub('(%s)", win < kWinCount ? gWin[win].name : "?", off, value, what);\n    return;', '(%s)", win < kWinCount ? gWin[win].name : "?", off, value, what);'), 'hwWrite'),
        ('spmiWr guard gone', sub('if (gArgs.level < 2 || w != Window::obsv', 'if (w != Window::obsv'), 'spmiWr'),
        ('spmiWr no return', lambda c, g, l, p, f: (re.sub(r'(void spmiWr\(void \*, Window w, uint32_t off, uint32_t value\)\n\{.*?\+\+gSpmiRefused;)\n    return;', r'\1', c, count=1, flags=re.S), g, l, p, f), 'spmiWr'),
        ('rpmh guard gone', sub('  if (gArgs.level < 2) return -1;   // Y700-WF: no RPMh at stage 1\n', ''), 'rpmhSend'),
        ('survey does not stop', sub('  if (!runSurvey()) return;', '  runSurvey();'), 'after the survey'),
        ('stage 1 goes on', sub('  if (gArgs.level < 2) {\n    unmapAll();\n    return false;\n  }\n  return true;', '  return true;'), 'stage 1 does not end'),
        ('level 4 opened', sub('  if (gArgs.level < 4) return kPassEnd;\n', ''), 'gate'),
        ('level 7 opened', sub('options.handOff = gArgs.level >= 7 &&', 'options.handOff = gArgs.level >= 6 &&'), 'level 7'),
        ('smmu guard gone', sub('  if (gArgs.level < 4) return false;   // Y700-WF: no SMMU', '  // Y700-WF: no SMMU'), 'smmuStream'),
        ('dma guard gone', sub('  if (gArgs.level < 4) return false;   // Y700-WF: no DMA', '  // Y700-WF: no DMA'), 'dmaWindow'),
        ('iova guard gone', sub('  if (gArgs.level < 4) return false;   // Y700-WF: no translating', '  // Y700-WF: no translating'), 'iovaWindow'),
        ('bar guard gone', sub('  if (gArgs.level < 4) return;   // Y700-WF', '  // Y700-WF'), 'barWr'),
        ('smmu tail at 3', sub('} else if (gArgs.smmu && gArgs.level >= 4) {', '} else if (gArgs.smmu) {'), 'SMMU tail'),
        ('pcie guard gone', sub('  if (gArgs.level < 3 || !gPcieTouched) return {};', ''), 'pcieDownNow'),
        ('pcie touched early', lambda c, g, l, p, f: (c.replace('  gPcieTouched = true;   // Y700-WF\n', '', 1).replace('  reportStack("level 2 begins");', '  gPcieTouched = true;   // Y700-WF\n  reportStack("level 2 begins");', 1), g, l, p, f), 'touched outside'),
        ('stage-2 exit after the NoC vote', lambda c, g, l, p, f: (c.replace('  if (gArgs.level < 3) return kPassEnd;\n', '', 1).replace('  nocVote(true);\n', '  nocVote(true);\n  if (gArgs.level < 3) return kPassEnd;\n', 1), g, l, p, f), 'before nocVote'),
        ('power state at 4', sub('  if (gArgs.level <= 8) return pianopower::kAckNow;', '  if (gArgs.level <= 3) return pianopower::kAckNow;'), 'setPowerState'),
        ('shutdown stop at 4', sub('if (gArgs.level > 8 && (specifier', 'if (gArgs.level > 3 && (specifier'), 'systemWillShutdown'),
        ('shutdown stop at 7', sub('if (gArgs.level > 8 && (specifier', 'if (gArgs.level > 6 && (specifier'), 'systemWillShutdown'),
        ('iova off', sub('bootArg("piano-wifi-iova", 1)', 'bootArg("piano-wifi-iova", 0)'), '32-bit DMA'),
        ('no ladder line', sub('    y700_wifi_ladder_end(gPass.level, gPass.failed ? 1 : 0, piano_wifi_stage);', ''), 'LADDER'),
        ('another boot arg', sub('PE_parse_boot_argn("piano-wifi-country"', 'PE_parse_boot_argn("piano-wifi-gen"'), 'boot-argument read'),
        ('new store site', sub('  wr32(gWin[win].va + off, value);', '  wr32(gWin[win].va + off, value); wr32 (gWin[win].va, 0);'), 'store site'),
        ('new asm store', sub('void hwStep(void *, int step, const char *what)\n{', 'void hwStep(void *, int step, const char *what)\n{\n  __asm__ volatile("stp xzr, xzr, [%0]" :: "r"(gWin[0].va));'), 'inline asm'),
        ('new pointer store', sub('void hwStep(void *, int step, const char *what)\n{', 'void hwStep(void *, int step, const char *what)\n{\n  *reinterpret_cast<volatile uint32_t *>(gWin[0].va) = 0;'), 'volatile pointer'),
        ('worker not started', sub('  if (gArgs.level >= 1 && (gArgs.level <= 3 || (gArgs.level <= 8 && y700_wifi_firmware_builtin()))) {', '  if (false) {'), 'ladder does not start'),
        ('levels 4-8 without holders', sub('(gArgs.level <= 8 && y700_wifi_firmware_builtin())', '(gArgs.level <= 8)'), 'without the holders'),
        ('thread twice', sub('  if (status == kIOReturnSuccess && complete && !__atomic_compare_exchange_n(&hardwareWorkerStarted, &idle, true,', '  if (false && !__atomic_compare_exchange_n(&hardwareWorkerStarted, &idle, true,'), 'start twice'),
        ('upload without privilege', sub('clientHasPrivilege(current_task(), kIOClientPrivilegeAdministrator) != kIOReturnSuccess', 'false'), 'administrator'),
        ('upload beside the holders', fsub('  if (holders()) {\n    IOLog("Y700Wifi: firmware upload refused', '  if (false) {\n    IOLog("Y700Wifi: firmware upload refused'), 'beside the holders'),
        ('upload at stage 2', fsub('  if (y700_wifi_stage() < 4) {', '  if (y700_wifi_stage() < 2) {'), 'below stage 4'),
        ('upload unhashed', fsub('    const bool same = sized && pianowifi::sha256Same(result, f.digest);', '    const bool same = sized;'), 'before every member'),
        ('holders unhashed', fsub('pianowifi::sha256Same(got, i.digest)', 'true'), 'holders are not hashed'),
        ('a differing member kept', fsub('    if (!same) {\n      assembled->release();', '    if (false) {\n      assembled->release();'), 'not refused'),
        ('big chunks', fsub('chunk->getLength() > kChunkMax', 'chunk->getLength() > files[0].size'), 'above 0x280000'),
        ('a bigger chunk limit', fsub('constexpr uint32_t kChunkMax = 0x280000;', 'constexpr uint32_t kChunkMax = 0x280001;'), 'above 0x280000'),
        ('GCC votes after a timeout', lambda c, g, l, p, f: (c.replace('no vote changed, the step fails (Y700-WF)",\n       __atomic_load_n(&sm8750_gcc_vote_owner, __ATOMIC_ACQUIRE));\n  return 1;', 'no vote changed, the step fails (Y700-WF)",\n       __atomic_load_n(&sm8750_gcc_vote_owner, __ATOMIC_ACQUIRE));\n  return 0;', 1), g, l, p, f), 'hwVoteLock'),
        ('GCC lock logs while held', sub('    gVoteWaits = waits;   // Y700-WF: nothing logged while the word is held\n', '    note("GCC vote lock taken after %u waits", waits);\n'), 'hwVoteLock'),
        ('thread without a complete upload', sub('  } else if (status == kIOReturnSuccess && complete) {', '  } else if (status == kIOReturnSuccess) {'), 'start twice'),
        ('bypass bank without the SMMU word', sub('  if (!smmuGuard.held) {\n    note("SMMU stream', '  if (false) {\n    note("SMMU stream'), 'apps-SMMU word'),
        ('bypass bank: the guard after the programming', lambda c, g, l, p, f: (c.replace('  Sm8750AppsSmmuGuard smmuGuard(0x57494630u);\n  if (!smmuGuard.held) {\n    note("SMMU stream %#x: the apps-SMMU word stayed held by %#x: not touched", stream, sm8750_apps_smmu_owner);\n    return false;\n  }\n', '', 1), g, l, p, f), 'apps-SMMU word'),
        ('qmp outside the lock', sub('    y700_wifi_before_rails();   // Y700-WF', '    // Y700-WF'), 'before_rails'),
        ('gpio 202 always', sub('      if (!rc) y700_wifi_after_power();', '      y700_wifi_after_power();'), 'after_power'),
        ('stage cap 9', lsub('constexpr uint32_t kY700WifiMaxStage = 8;', 'constexpr uint32_t kY700WifiMaxStage = 9;'), 'cap'),
        ('a local GCC word', gsub('extern "C" volatile uint32_t sm8750_gcc_vote_owner;', 'extern "C" volatile uint32_t sm8750_gcc_vote_owner;\nvolatile uint32_t sm8750_gcc_vote_owner = 0;'), 'local definition of sm8750_gcc_vote_owner'),
        ('a local SPMI block', gsub('extern "C" Y700SpmiWords piano_spmi_words;', 'extern "C" Y700SpmiWords piano_spmi_words;\nY700SpmiWords piano_spmi_words = {};'), 'local definition of piano_spmi_words'),
        ('the SMMU word not declared', gsub('extern "C" volatile uint32_t sm8750_apps_smmu_owner;', 'volatile uint32_t sm8750_apps_smmu_owner;'), 'sm8750_apps_smmu_owner'),
        ('qmp at stage 1', gsub('  if (gLevel < 2) return;\n  if (!arg("y700-wifi-pdc", 1))', '  if (!arg("y700-wifi-pdc", 1))'), 'QMP possible'),
        ('qmp without its lock', gsub('  if (!qmpTake()) {', '  if (false) {'), 'AOSS lock'),
        ('qmp lock never given', gsub('  qmpGive();\n  for (unsigned i = 0; i < tried; ++i)', '  for (unsigned i = 0; i < tried; ++i)'), 'AOSS lock'),
        ('sol default on', gsub('if (gLevel < 2 || arg("y700-wifi-sol", 0) != 1) return;', 'if (gLevel < 2 || arg("y700-wifi-sol", 1) != 1) return;'), 'GPIO 202 driven'),
        ('survey stores', gsub('const uint32_t cfg = pin[0], io = pin[1];', 'const uint32_t cfg = pin[0], io = pin[1]; ((volatile uint32_t *)pin)[1] = io;'), 'survey'),
        ('no emulator guard', gsub('  if (!qualcomm) gLevel = 0;', ''), 'emulator'),
        ('no chosen guard', gsub('  if (!placed) gLevel = 0;', ''), 'chosen'),
        ('chosen order', gsub('kAossMsgRamPa, kIpccPa,', 'kIpccPa, kAossMsgRamPa,'), 'another order'),
        ('hunk unmarked', lambda c, g, l, p, f: (c, g, l, (lambda h: h[0] + '\n@@ ' + h[1].replace(MARK, 'Y700') + '\n@@ ' + h[2])(p.split('\n@@ ', 2)), f), 'without'),
        # WF3 (docs/wifi-plan.md section 11): the transmit side
        ('a third patched file', lambda c, g, l, p, f: (c, g, l, p + '--- a/PianoWifi/WifiLink.h\n+++ b/PianoWifi/WifiLink.h\n@@ -1 +1 @@ Y700-WF\n', f), 'files besides'),
        ('a WifiDp.h hunk unmarked', lambda c, g, l, p, f: (c, g, l, p[:p.find('--- a/PianoWifi/WifiDp.h')] + p[p.find('--- a/PianoWifi/WifiDp.h'):].replace('Y700-WF', 'Y700', 2), f), 'without'),
        ('a WifiDp.h hunk dropped', lambda c, g, l, p, f: (c, g, l, (lambda a: p[:p.rfind('\n@@ ', 0, a)] + '\n' + p[a:])(p.find('--- a/PianoWifi/WifiHtt.h')), f), 'hunks in PianoWifi/WifiDp.h'),
        ('the bank back to Linux\'s', dsub('kDpBankStationY700);   // Y700-WF', 'kDpBankStation);   // Y700-WF'), 'OEM station bank'),
        ('the bank with AddrY', dsub('kDpBankStationY700 = kDpBankEncapEthernet | kDpBankIndexLookup;', 'kDpBankStationY700 = kDpBankEncapEthernet | kDpBankIndexLookup | kDpBankAddrY;'), 'not 0x204'),
        ('the bank written twice', dsub('  dp.txReady = dp.programmed;\n}', '  write(dp, io, kDpTclBankConfig, kDpBankStation);\n  dp.txReady = dp.programmed;\n}'), 'kDpBankStation'),
        ('a new ring write', dsub('  dp.txReady = dp.programmed;\n}', '  write(dp, io, kDpTclBankConfig + 4, 0);\n  dp.txReady = dp.programmed;\n}'), 'new register write'),
        ('cookies from 0', dsub('(uint32_t(buffer + kDpTxCookieBase) & 0xfffffu) << 12', '(uint32_t(buffer) & 0xfffffu) << 12'), 'start at 1'),
        ('cookie base 0', dsub('constexpr uint32_t kDpTxCookieBase = 1;', 'constexpr uint32_t kDpTxCookieBase = 0;'), 'start at 1'),
        ('completions read as from 0', dsub('const uint32_t index = cookie - kDpTxCookieBase;', 'const uint32_t index = cookie;'), 'read back'),
        ('no settle', sub('    gDp.txReady = false;\n    gL8.txOpenAt', '    gL8.txOpenAt'), 'no settle'),
        ('a short settle', sub('constexpr uint64_t kY700TxSettleMs = 350;', 'constexpr uint64_t kY700TxSettleMs = 35;'), 'not 350 ms'),
        ('opened early', sub('  if (up && gL8.txUp && gL8.txOpenAt && now >= gL8.txOpenAt) {', '  if (up && gL8.txUp && gL8.txOpenAt) {'), 'besides the end of the settle'),
        ('deadline overwritten', sub('    gL8.firstTxTold = gL8.firstTxPending = false;\n', '    gL8.txOpenAt = now;\n'), 'besides the end of the settle'),
        ('a deadline pushed', sub('    gL8.firstTxTold = gL8.firstTxPending = false;\n', '    gL8.txOpenAt += 5000;\n'), 'besides the end of the settle'),
        ('a deadline incremented', sub('    gL8.firstTxTold = gL8.firstTxPending = false;\n', '    ++gL8.txOpenAt;\n'), 'besides the end of the settle'),
        ('txReady or-ed', sub('    gL8.firstTxTold = gL8.firstTxPending = false;\n', '    gDp.txReady |= true;\n'), 'besides the end of the settle'),
        ('the write helper changed', dsub('  io.write(io.ctx, address, value);', '  io.write(io.ctx, address, 0);'), 'new register write'),
        ('the cookie read shifted', dsub('const uint32_t cookie = cookieOf(e), info0 = get32(e + 8);', 'const uint32_t cookie = cookieOf(e) + 1, info0 = get32(e + 8);'), 'read back'),
        ('cookieOf changed', dsub('inline uint32_t cookieOf(const uint8_t *e) { return get32(e + 4) >> 12; }', 'inline uint32_t cookieOf(const uint8_t *e) { return (get32(e + 4) >> 12) + 1; }'), 'read back'),
        ('another bank', dsub('  dp.bank = 0;', '  dp.bank = 1;'), 'OEM station bank'),
        ('a cookie bit added', dsub('(uint32_t(buffer + kDpTxCookieBase) & 0xfffffu) << 12)', '(uint32_t(buffer + kDpTxCookieBase) & 0xfffffu) << 12 | 1u << 12)'), 'start at 1'),
        ('txReady spaced', sub('    gL8.firstTxTold = gL8.firstTxPending = false;\n', '    gDp . txReady |= true;\n'), 'besides the end of the settle'),
        ('deadline spaced', sub('    gL8.firstTxTold = gL8.firstTxPending = false;\n', '    gL8 . txOpenAt = now;\n'), 'besides the end of the settle'),
        ('a squeezed write', dsub('  dp.txReady = dp.programmed;\n}', '  write(dp,io,kDpTclBankConfig,0);\n  dp.txReady = dp.programmed;\n}'), 'new register write'),
        ('a write on two lines', dsub('  dp.txReady = dp.programmed;\n}', '  write(dp, io,\n        kDpTclBankConfig + 8, 0);\n  dp.txReady = dp.programmed;\n}'), 'new register write'),
        ('a write value changed', dsub('write(dp, io, kDpReoDestIx3, kDpReoHashAllSw1);', 'write(dp, io, kDpReoDestIx3, 0);'), 'new register write'),
        ('a raw io write', dsub('  dp.txReady = dp.programmed;\n}', '  io.write(io.ctx, kDpTclBankConfig, 0);\n  dp.txReady = dp.programmed;\n}'), 'new register write'),
        ('freed by the raw cookie', dsub('      dp.freeTx = index;', '      dp.freeTx = cookie;'), 'read back'),
        ('the link told up in the settle', sub('if (up && gSta.authorized && !gL8.txOpenAt && (!request.nativeOwner', 'if (up && gSta.authorized && (!request.nativeOwner'), 'told up during the settle'),
        ('opened elsewhere', sub('  level8Selection();\n  level8Follow(now);', '  level8Selection();\n  gDp.txReady = gDp.programmed;\n  level8Follow(now);'), 'besides the end of the settle'),
        # WF4, WF5 (docs/wifi-plan.md sections 12, 13): the radio and the PMAC 0, the start response's only logged
        ('the start response\'s radio used', sub('dpTxSetupPeer(gDp, gChipIo, gLink.options.vdevId, kDpPdevSingle, peer);', 'dpTxSetupPeer(gDp, gChipIo, gLink.options.vdevId, gY700StartRadio ? gY700StartRadio - 1 : 0, peer);'), 'no settle'),
        ('the radio overwritten', sub('    if (gArgs.l8 & kL8Tx) dpTxSetupPeer(', '    gY700StartRadio = 1;\n    if (gArgs.l8 & kL8Tx) dpTxSetupPeer('), 'start response\'s'),
        ('the radio from word 5', sub('? wmiGet(ev, 6) + 1 : 0;', '? wmiGet(ev, 5) + 1 : 0;'), 'start response\'s'),
        ('a second set-up', sub('  if (up && gL8.txUp && gL8.txOpenAt && now >= gL8.txOpenAt) {', '  if (false) dpTxSetupPeer(gDp, gChipIo, 0, 0, nullptr);\n  if (up && gL8.txUp && gL8.txOpenAt && now >= gL8.txOpenAt) {'), 'start response\'s'),
        ('a PMAC from the radio', dsub('<< kDpTclTidShift | (dp.vdevId & 0xffu)', '<< kDpTclTidShift | (dp.pdevId & 0x3u) << kDpTclPmacShift | (dp.vdevId & 0xffu)'), 'PMAC'),
        # Codex WF4 round 1: the escapes it found
        ('the radio from another event', sub('  if (id == uint32_t(kWmiEvtVdevStartResp)) {   // Y700-WF', '  if (id == uint32_t(kWmiEvtVdevStopped)) {   // Y700-WF'), 'start response\'s'),
        ('the radio of a failed start', sub(' && wmiGet(ev, 3) == kWmiVdevStartOk)', ')'), 'start response\'s'),
        ('a stale radio kept', sub('gY700StartRadio = size >= 7 * 4 ? wmiGet(ev, 6) + 1 : 0;', 'if (size >= 7 * 4) gY700StartRadio = wmiGet(ev, 6) + 1;'), 'start response\'s'),
        # WF5 (docs/wifi-plan.md section 13): the radio back to pdev 0, the dump in 12 segments, read-only diagnostics
        ('the dump back to 9 segments', sub('const bool y700Top = y700RddmPlan(gRddm, gArena, gY700ArenaBytes);', 'const bool y700Top = false;'), 'not 12 segments'),
        ('the dump at 9 segments', hsub('Y700WifiRddm.h', 'constexpr uint32_t kY700DumpSegments = 12;', 'constexpr uint32_t kY700DumpSegments = 9;'), 'not 12 segments'),
        ('the extra segments bottom-up', hsub('Y700WifiRddm.h', '  arena.bytes = fullBytes - kY700RddmTopBytes;\n', '  arena.bytes = fullBytes;\n'), 'not 12 segments'),
        ('the arena size re-read each pass', sub('if (!gY700ArenaBytes) gY700ArenaBytes = gArena.bytes;', 'gY700ArenaBytes = gArena.bytes;'), 'not 12 segments'),
        ('the dump text writes the table', hsub('Y700WifiDump.h', '    done += got;\n', '    done += got;\n    r.table[0] = 0;\n'), 'more than reading'),
        ('the dump planned twice', sub('  rddmArm(gRddm, gMhiIo, b.bhie, uint32_t(nowMs() * 2654435761u) | 1u);', '  (void)rddmPlan(gRddm, gArena, kRddmBytes);\n  rddmArm(gRddm, gMhiIo, b.bhie, uint32_t(nowMs() * 2654435761u) | 1u);'), 'not 12 segments'),
        ('the dump text writes a segment', hsub('Y700WifiDump.h', '    done += got;\n', '    done += got;\n    *const_cast<uint8_t *>(r.seg[0]) = 0;\n'), 'more than reading'),
        ('the dump text volatile', hsub('Y700WifiDump.h', '    done += got;\n', '    done += got;\n    (void)*(volatile const uint8_t *)scratch;\n'), 'more than reading'),
        ('the dump text copies by itself', hsub('Y700WifiDump.h', '    done += got;\n', '    done += got;\n    copy(scratch, scratch, 0);\n'), 'more than reading'),
        ('the dump text from the device', sub('rddmDecode(gRddm, scratch, [](uint8_t *to, const uint8_t *from, uint32_t n) { memcpy(to, from, n); }, serial, *rep);', 'rddmDecode(gRddm, scratch, [](uint8_t *to, const uint8_t *from, uint32_t n) { memcpy(to, from, n); }, serial, *rep);\n      (void)barRd(nullptr, 0);'), 'register access'),
        ('another read in the idle sample', sub('  out[1] = chipRead(kDpIdleLinkR2 + 4);\n', '  out[1] = chipRead(kDpIdleLinkR2 + 4);\n  (void)chipRead(kDpTcl1R2);\n'), 'register access'),   # WF6
        ('the idle sample writes the ring', sub('  out[0] = chipRead(kDpIdleLinkR2);', '  chipWrite(kDpIdleLinkR2, 0); out[0] = chipRead(kDpIdleLinkR2);'), 'register access'),
        ('the idle ring read once more', sub('            (void)y700IdleRegs(gL8.y700IdleAfter);', '            (void)y700IdleRegs(gL8.y700IdleAfter);\n            (void)y700IdleRegs(gL8.y700IdleAfter);'), 'register access'),
        # WF6 (docs/wifi-plan.md section 14): Linux's shadow registers
        ('the shadow list not sent', hsub('WifiWlfw.h', 'c.shadowCount = c.shadow ? y700ShadowList(c.shadowRegisters, kShadowRegisters) : 0;', 'c.shadowCount = c.shadow ? shadowList(c.shadowRegisters, kShadowRegisters, kShadowRingsPlanned, kShadowRingsPlannedCount) : 0;'), 'carry Linux'),
        ('a shadow entry changed', hsub('Y700WifiShadow.h', '0xa370b8,', '0xa370bc,'), 'Linux\'s 36'),
        ('two shadow entries swapped', hsub('Y700WifiShadow.h', '0x1b86400,  ', '0x1b88400,  '), 'Linux\'s 36'),
        ('the idle head through the window', dsub('pointer(dp, io, dp.idle.r2, dp.idle.ours * dp.idle.words);', 'write(dp, io, dp.idle.r2, dp.idle.ours * dp.idle.words);'), 'pointer updates are not'),
        ('a set-up through the shadow', dsub('  write(dp, io, r.r2, 0);\n', '  pointer(dp, io, r.r2, 0);\n'), 'pointer updates are not'),
        ('the DP pointer helper writes twice', dsub('{\n  ++dp.writes;\n  (io.pointer', '{\n  ++dp.writes;\n  io.write(io.ctx, address, value);\n  (io.pointer'), 'pointer updates are not'),
        ('a CE head through the window', hsub('WifiCe.h', '  chipPointer(ce, io, pipe.src.r2,', '  chipWrite(ce, io, pipe.src.r2,'), 'copy engine'),
        ('a CE set-up through the shadow', hsub('WifiCe.h', '  chipWrite(ce, io, r.r2, 0);\n', '  chipPointer(ce, io, r.r2, 0);\n'), 'copy engine'),
        ('the CE pointer helper writes twice', hsub('WifiCe.h', '  (io.pointer ? io.pointer : io.write)(io.ctx, address, value);\n', '  io.write(io.ctx, address, value);\n  (io.pointer ? io.pointer : io.write)(io.ctx, address, value);\n'), 'copy engine'),
        ('shadow live from the start', sub('  y700ShadowLive = false;   // Y700-WF (WF6)', '  y700ShadowLive = true;   // Y700-WF (WF6)'), 'live besides'),
        ('shadow live without the list', sub('y700ShadowLive = done && gArgs.shadow && gClient.shadowCount == kY700ShadowCount;', 'y700ShadowLive = done;'), 'live besides'),
        ('shadow live set again', sub('    uint32_t idle[4] = {};\n', '    uint32_t idle[4] = {};\n    y700ShadowLive = true;\n'), 'live besides'),
        ('a shadow write of any register', sub('  const int i = y700ShadowLive ? y700ShadowIndex(address) : -1;', '  const int i = y700ShadowLive ? int(address & 31) : -1;'), 'chipIoPointer'),
        ('a shadow write besides the pointer', sub('  if (address == kDpIdleLinkR2) gY700ShadowIdle = value;\n', '  if (address == kDpIdleLinkR2) gY700ShadowIdle = value;\n  barWr(nullptr, y700ShadowAt(0), 0);\n'), 'chipIoPointer'),
        ('no pointer callback', sub('const ChipIo gChipIo = {nullptr, chipIoRead, chipIoWrite, chipIoPointer};', 'const ChipIo gChipIo = {nullptr, chipIoRead, chipIoWrite};'), 'chipIoPointer'),
        ('shadow at every stage', gsub('gLevel == 8 && arg("y700-wifi-shadow", 1)', 'arg("y700-wifi-shadow", 1)'), 'besides stage 8'),
        ('no barrier before the shadow write', sub('  dsb();   // Codex WF6 round 1 P1', '  //   // Codex WF6 round 1 P1'), 'chipIoPointer'),
        ('a spaced shadow switch', gsub('arg("y700-wifi-shadow", 1) != 0', 'arg("y700-wifi-shadow ", 1) != 0'), 'besides stage 8'),
        ('a spaced shadow switch behind a comment', gsub('arg("y700-wifi-shadow", 1) != 0 ? 1u : 0u;', 'arg("y700-wifi-shadow ", 1) != 0 ? 1u : 0u;   // arg("y700-wifi-shadow", 1) != 0'), 'besides stage 8'),
        ('shadow from piano-wifi-shadow', sub('gArgs.shadow = y700_wifi_shadow() == 1 ? 1u : 0u;', 'gArgs.shadow = bootArg("piano-wifi-shadow", 1);'), 'live besides'),
        # WF7 (docs/wifi-plan.md section 15): the idle ring's place and the cookies, the configuration read, the head written again, flags2
        ('the idle ring sixth again', dsub('const uint32_t block = y700BlockAt(place);', 'const uint32_t block = place;'), 'programmed second'),
        ('the idle ring after TCL', dsub('if (place == kDpBlockProbe + 1) return kDpBlockIdle;', 'if (place == kDpBlockProbe + 2) return kDpBlockIdle;'), 'programmed second'),
        ('blocks counted by number', dsub('    dp.blocksDone = place + 1;', '    dp.blocksDone = block + 1;'), 'programmed second'),
        ('link cookies by index', dsub('(y700LinkCookie(i) & 0xfffffu) << 12', '(i & 0xfffffu) << 12'), 'programmed second'),
        ('link cookies from page 0', dsub('constexpr uint32_t kY700LinkCookieBase = 0x400,', 'constexpr uint32_t kY700LinkCookieBase = 0,'), 'programmed second'),
        ('link cookies read as the index', dsub('!y700LinkIndex(cookieOf(e), index) ||', '!((index = cookieOf(e)), true) ||'), 'programmed second'),
        ('link index bits ignored', dsub('if (page < kY700LinkCookieBase || (cookie', 'if (page < kY700LinkCookieBase || false && (cookie'), 'programmed second'),
        ('the idle flag never set', dsub('      dp.y700IdleDone = true;   // Y700-WF (WF7)\n', ''), 'programmed second'),
        ('a write in the configuration read', sub('  cfg[2] = chipRead(kDpIdleLinkR0 + kRingMisc);', '  cfg[2] = chipRead(kDpIdleLinkR0 + kRingMisc);\n  chipWrite(kDpIdleLinkR0 + kRingMisc, 0x43);'), 'register access'),
        ('the configuration not checked', sub('  if (!y700IdleCfgOurs(cfg)) {\n    note("level 8: the WBM idle link ring\'s head at the station\'s up: %s, NOT ours, and NOT', '  if (false) {\n    note("level 8: the WBM idle link ring\'s head at the station\'s up: %s, NOT ours, and NOT'), 'written again besides once'),
        ('the head written with 0', sub('  dpdetail::pointer(gDp, gChipIo, gDp.idle.r2, want);', '  dpdetail::pointer(gDp, gChipIo, gDp.idle.r2, 0);'), 'written again besides once'),
        ('the head written twice', sub('  dpdetail::pointer(gDp, gChipIo, gDp.idle.r2, want);', '  dpdetail::pointer(gDp, gChipIo, gDp.idle.r2, want);\n  dpdetail::pointer(gDp, gChipIo, gDp.idle.r2, want);'), 'written again besides once'),
        ('the head written in the track', sub('  const bool ours = y700IdleCfgOurs(cfg);\n', '  const bool ours = y700IdleCfgOurs(cfg);\n  if (!ours) dpdetail::pointer(gDp, gChipIo, gDp.idle.r2, 0);\n'), 'written again besides once'),
        ('re-written after a failed read', sub('|| up[0] >= size || up[1] >= size ||', '||'), 'written again besides once'),   # Codex WF7 round 1 P0
        ('an all-ones misc taken', sub('cfg[2] != ~0u && (cfg[2] & kRingMiscEnable)', '(cfg[2] & kRingMiscEnable)'), 'register access'),
        ('the head written even when ours', sub('  if (up[0] == want) {\n', '  if (false) {\n'), 'written again besides once'),
        ('re-written at every turn', sub('  level8Selection();\n  level8Follow(now);', '  level8Selection();\n  y700IdleRearm();\n  level8Follow(now);'), 'written again besides once'),
        ('flags2 with the AST bit off', hsub('WifiHw.h', 'kWmiCfgFlags2 = (1u << 9) | (1u << 18) | 2u << 4;', 'kWmiCfgFlags2 = (1u << 9) | 2u << 4;'), 'flags2 not Linux'),
        ('flags2 left as reference A\'s', hsub('WifiHw.h', 'kWmiCfgFlags2 = (1u << 9) | (1u << 18) | 2u << 4;', 'kWmiCfgFlags2 = (1u << 9) | (1u << 18);'), 'flags2 not Linux'),
        # WF8 (docs/wifi-plan.md section 16): the menu's wait and its access point
        ('the wait sampled without a cap', sub('  if (t.waitLines >= kY700IdleWaitLines) return;\n', ''), 'WF8: the menu'),
        ('the wait cap raised', sub('constexpr uint32_t kY700IdleWaitLines = 16;', 'constexpr uint32_t kY700IdleWaitLines = 96;'), 'WF8: the menu'),
        ('the wait not sampled', sub('    y700IdleTrackWait();   // Y700-WF (WF8)', '    // y700IdleTrackWait();'), 'WF8: the menu'),
        ('the wait sampled in the join too', sub('    staRunOnce(now);\n', '    staRunOnce(now);\n    y700IdleTrackWait();\n'), 'WF8: the menu'),
        ('the menu\'s access point preferred', sub('&& !menuBssidLeft ? gProfile.bssid', '? gProfile.bssid'), 'WF8: the menu'),
        ('every profile\'s access point left', sub('menuBssidLeft = gProfileFromMenu && (gProfile.flags', 'menuBssidLeft = (gProfile.flags'), 'WF8: the menu'),
        ('left without 5 GHz first', sub(' && (s.options.flags & kStaFlagPrefer5);', ';'), 'WF8: the menu'),
        # WF10: the 5 GHz probe
        ('probe at legacy', sub('  if (!gArgs.phy || !s.options.phy || !(s.options.flags & kStaFlagPrefer5)', '  if (!(s.options.flags & kStaFlagPrefer5)'), 'WF10'),
        ('probe by the sysctl', sub('  if (!gArgs.phy || !s.options.phy ||', '  if (!s.options.phy ||'), 'WF10'),   # Codex WF10 round 1 P1
        ('probe without 5 GHz first', sub(' || !(s.options.flags & kStaFlagPrefer5) || s.options.scanFirst', ' || s.options.scanFirst'), 'WF10'),
        ('probe beside 5 GHz', sub('    if (e.freq >= 4900) return false;   // on 5 GHz already', '    if (e.freq >= 4900) continue;   // on 5 GHz already'), 'WF10'),
        ('probe for every profile', sub('  if (handed && y700Probe5(s)) {', '  if (handed) {'), 'WF10'),
        ('probe twice', sub('  if (handed && y700Probe5(s)) {', '  if (y700Probe5(s)) {'), 'WF10'),
        ('probe sets more', sub('    s.options.scanFirst = true;\n    note("level 7: the profile', '    s.options.scanFirst = true;\n    s.options.rescans = 9;\n    note("level 7: the profile'), 'WF10'),
        ('scanFirst set elsewhere', sub('  o.kickoutEnds = gArgs.kickoutEnds != 0;', '  o.kickoutEnds = gArgs.kickoutEnds != 0;\n  o.scanFirst = true;'), 'WF10'),
        # Codex WF5 round 1 P1: the three escapes it found
        ('a spaced BAR write', sub('  out[3] = 1;\n  out[2] = barRd', '  out[3] = 1;\n  barWr (nullptr, 0, 0);\n  out[2] = barRd'), 'register access'),
        ('a write through the I/O table', sub('    note("level 7: PEER_ASSOC went out', '    gChipIo.write(gChipIo.ctx, 0, 0);\n    note("level 7: PEER_ASSOC went out'), 'register access'),
        ('an MHI health read', sub('    note("level 7: PEER_ASSOC went out', '    (void)mhiHealth(gMhiIo, gBoot.bhi);\n    note("level 7: PEER_ASSOC went out'), 'register access'),
        ('a register argument changed', sub('  rddmArm(gRddm, gMhiIo, b.bhie, uint32_t(nowMs() * 2654435761u) | 1u);', '  rddmArm(gRddm, gMhiIo, b.bhi, uint32_t(nowMs() * 2654435761u) | 1u);'), 'register access'),
        ('a command from the read-back', sub('  if (id != uint32_t(kWmiCmdPeerAssoc)) return;\n', '  if (id != uint32_t(kWmiCmdPeerAssoc)) return;\n  (void)linkSendWmi(gLink, msg, n);\n'), 'register access'),
        ('the read-back changes the command', sub('  if (id != uint32_t(kWmiCmdPeerAssoc)) return;\n', '  if (id != uint32_t(kWmiCmdPeerAssoc)) return;\n  wmiPut(const_cast<uint8_t *>(msg), 1, 0);\n'), 'register access'),
        ('a window select in the diagnostics', sub('    (void)y700IdleRegs(gL8.y700IdleUp);', '    barWr(nullptr, kChipWindowReg, 0);\n    (void)y700IdleRegs(gL8.y700IdleUp);'), 'register access'),
        ('the dump text unmasked', sub('*text, [&names](char *t) { names += y700MaskNames(t); });', '*text, [](char *) {});'), 'names masked'),
        ('the profile name unmasked', sub('  uint32_t names = y700MaskName(text, gSta.ssid, gSta.ssidLength);', '  uint32_t names = 0;'), 'names masked'),
        ('scan names unmasked', sub('    names += y700MaskName(text, gSta.env.scan->entries[i].ssidRaw, gSta.env.scan->entries[i].ssidLength);', '    names += 0;'), 'names masked'),
        ('the reason unmasked', sub('      uint32_t names = y700MaskNames(rep->reason);', '      uint32_t names = 0;'), 'names masked'),
        ('the reason unscrubbed', sub('      y700DumpScrub(rep->reason, sizeof rep->reason);\n', ''), 'names masked'),
        ('names masked before the secret check', sub('      y700DumpScrub(rep->reason, sizeof rep->reason);\n      uint32_t names = y700MaskNames(rep->reason);\n', '      uint32_t names = y700MaskNames(rep->reason);\n      y700DumpScrub(rep->reason, sizeof rep->reason);\n'), 'masked before the secret check'),
        ('the file names printed raw', sub('          y700DumpScrub(name, sizeof name);\n', ''), 'names masked'),
        # Codex WF5 round 3: a comment that hides code, a replacement longer than a file name's room
        ('a continued comment hides an assignment', sub('  gArena.used = 0;\n', '  // \\\n  gArena.used = 0;\n'), 'not the reviewed source'),
        ('the replacement past the room', hsub('Y700WifiDump.h', '    for (; i + 1 < room && said[i]; ++i) text[i] = said[i];', '    for (; said[i]; ++i) text[i] = said[i];'), 'more than reading'),
        ('names masked from 9 bytes', hsub('Y700WifiDump.h', 'if (!t || !name || !length) return 0;', 'if (!t || !name || length < 9) return 0;'), 'names masked'),
        # Codex WF5 round 2 P1: five more escapes, refused by the pinned core
        ('a write through an alias', sub('  rddmArm(gRddm, gMhiIo, b.bhie, uint32_t(nowMs() * 2654435761u) | 1u);', '  auto writeBar = barWr; writeBar(nullptr, 0, 0);\n  rddmArm(gRddm, gMhiIo, b.bhie, uint32_t(nowMs() * 2654435761u) | 1u);'), 'not the reviewed source'),
        ('the table length changed', sub('  rddmArm(gRddm, gMhiIo, b.bhie, uint32_t(nowMs() * 2654435761u) | 1u);', '  gRddm.tableBytes = 144;\n  rddmArm(gRddm, gMhiIo, b.bhie, uint32_t(nowMs() * 2654435761u) | 1u);'), 'not the reviewed source'),
        ('a table entry changed', sub('  rddmArm(gRddm, gMhiIo, b.bhie, uint32_t(nowMs() * 2654435761u) | 1u);', '  gRddm.table[0] = 0;\n  rddmArm(gRddm, gMhiIo, b.bhie, uint32_t(nowMs() * 2654435761u) | 1u);'), 'not the reviewed source'),
        ('an allocation before the arm', sub('  rddmArm(gRddm, gMhiIo, b.bhie, uint32_t(nowMs() * 2654435761u) | 1u);', '  arenaAlloc(gArena, 4096, nullptr);\n  rddmArm(gRddm, gMhiIo, b.bhie, uint32_t(nowMs() * 2654435761u) | 1u);'), 'not the reviewed source'),
        ('the top reservation undone', sub('  rddmArm(gRddm, gMhiIo, b.bhie, uint32_t(nowMs() * 2654435761u) | 1u);', '  gArena.bytes = gY700ArenaBytes;\n  rddmArm(gRddm, gMhiIo, b.bhie, uint32_t(nowMs() * 2654435761u) | 1u);'), 'not the reviewed source'),
        ('a WifiDp.h line changed', dsub('  dp.bank = 0;', '  dp.bank = 0; dp.vdevId = 1;'), 'not the reviewed source'),
        ('a header hunk unmarked', lambda c, g, l, p, f: (c, g, l, p[:p.find('--- a/PianoWifi/WifiHtt.h')] + p[p.find('--- a/PianoWifi/WifiHtt.h'):].replace('Y700-WF', 'Y700', 3), f), 'without'),
        ('the headers in another order', lambda c, g, l, p, f: (c, g, l, (lambda a, b: p[:a] + p[b:] + p[a:b])(p.find('--- a/PianoWifi/WifiHtt.h'), p.find('--- a/PianoWifi/WifiCe.h')), f), 'not in that order'),
        # WF11 (docs/status/wf11.md)
        ('WF11 SAE without the permission', hsub('WifiSta.h', 'if (s.security == 1 && (s.y700.allow & kY700ProfileAkmMask)) return', 'if (s.security == 1) return'), 'WF11'),
        ('WF11 the device started with PMF', hsub('WifiSta.h', '  v.pmf = false;', '  v.pmf = s.y700.pmf;'), 'WF11'),
        ('WF11 the peer always PMF', hsub('WifiSta.h', 'a.pmf = s.y700.pmf;', 'a.pmf = true;'), 'WF11'),
        ('WF11 every authentication to SAE', hsub('WifiSta.h', 'a.toUs && s.y700.sae) return y700SaeRx', 'a.toUs) return y700SaeRx'), 'WF11'),
        ('WF11 our element for WPA2', hsub('WifiSta.h', 'if (length && s.y700.own) length = y700AssocRsn', 'if (length) length = y700AssocRsn'), 'WF11'),
        ('WF11 a register write in the SAE header', hsub('Y700WifiSae.h', 'inline void y700SaeWipe(Y700Sae &s) {', 'inline void y700SaeWipe(Y700Sae &s) { barWr(nullptr, 0, 0);'), 'WF11'),
        ('WF11 a volatile in the handshake', hsub('Y700WifiSae.h', 'inline void y700HsReset(Y700Hs &h) {', 'inline void y700HsReset(Y700Hs &h) { *(volatile uint8_t *)h.pmk = 0;'), 'WF11'),
        ('WF11 the crypto changed', hsub('Y700WifiCrypto.h', 'for (int i = 0; i < 7; ++i) inv *= 2 - x * inv;', 'for (int i = 0; i < 6; ++i) inv *= 2 - x * inv;'), 'not the reviewed source'),
        ('WF11 the permission bits swapped', hsub('Y700WifiRsn.h', 'constexpr uint8_t kY700ProfileSae = 1u << 1;', 'constexpr uint8_t kY700ProfileSae = 1u << 0;'), 'permission bits'),
        ('WF11 the client not refused', sub('  if (y700KernelOwnsPort() && r.kind != kNetReqLinkQuery && r.kind != kNetReqNone) r.kind = kNetReqNone, r.error = EPERM, ++gY700PortRefused;\n', ''), 'WF11'),
        ('WF11 the profile sent to the client', sub('if (!gProfileLock || y700KernelOwnsPort()) return;', 'if (!gProfileLock) return;'), 'WF11'),
        ('WF11 keys before our message left', sub('if (!left || now < p.at + 20) return;', 'if (now < p.at) return;'), 'WF11'),
        ('WF11 the RNG used elsewhere', sub('  y700HsReset(gY700Hs);\n  gY700Pending = Y700Pending{};\n  __atomic_store_n(&gY700KernelPort, 0u, __ATOMIC_RELEASE);\n  Y700StaRsn &r',
                                             '  y700HsReset(gY700Hs);\n  read_random(gY700Hs.snonce, 32);\n  gY700Pending = Y700Pending{};\n  __atomic_store_n(&gY700KernelPort, 0u, __ATOMIC_RELEASE);\n  Y700StaRsn &r'), 'WF11'),
        ('WF11 every profile allowed SAE', sub('s.y700.allow = uint8_t(gProfile.reserved & kY700ProfileAkmMask);', 's.y700.allow = kY700ProfileAkmMask;'), 'WF11'),
        ('WF11 EAPOL of anyone to the kernel', sub('if (fromAp) y700KernelEapol(pdu, pduLength, now);', 'y700KernelEapol(pdu, pduLength, now);'), 'WF11'),
        ('WF11 keys after a dropped message', sub('    if (lost) {   // Codex WF11 P1', '    if (false) {   // Codex WF11 P1'), 'WF11'),
        ('WF11 SAE without the AP\'s PMF', hsub('Y700WifiRsnSta.h', 'groupCcmp && (sec.rsnCaps & y700rsn::kCapMfpc) &&\n', 'groupCcmp &&\n'), 'not the reviewed source'),
        ('WF11 a WifiSta.h hunk unmarked', lambda c, g, l, p, f: (c, g, l, p[:p.find('--- a/PianoWifi/WifiSta.h')] + p[p.find('--- a/PianoWifi/WifiSta.h'):].replace('Y700-WF', 'Y700', 1000), f), 'without'),
        # WF12 (docs/status/wf12.md)
        ('WF12 an A-MSDU dropped again', dsub('} else if (continuation) {   // Y700-WF (WF12)', '} else if (!first || !last || continuation) {   // Y700-WF (WF12)'), 'WF12'),
        ('WF12 a frame over several buffers taken', dsub('} else if (continuation) {   // Y700-WF (WF12)', '} else if (false) {   // Y700-WF (WF12)'), 'WF12'),
        ('WF12 no comeback', hsub('WifiSta.h', '        if (y700Comeback(s, rx.frame, rx.bytes, a.status, nowMs)) return true;', '       '), 'WF12'),
        ('WF12 the deauthentication in the clear', hsub('WifiSta.h', 'if (length) length = y700Protect(s, d.va, length, d.bytes);', ''), 'WF12'),
        ('WF12 the block-ack answer in the clear', sub('if (length) length = y700Protect(gSta, f, length, kBaFrameSlot);', ''), 'WF12'),
        ('WF12 protected frames not opened', sub('  if (y700MfpEvent(id, payload, length)) return true;', ' '), 'WF12'),
        ('WF12 opened before the key', sub('!r.own || !r.pmf || !r.keyed) return false;', '!r.own || !r.pmf) return false;'), 'WF12'),
        ('WF12 keyed by the group key', sub('if (ok && !group) gSta.y700.keyed', 'if (ok) gSta.y700.keyed'), 'WF12'),
        ('WF12 HT20 read as legacy', sub(' && gArgs.phy != kY700PhyHt20', ''), 'WF12'),   # Codex WF12
        ('WF12 the MIC left in the frame', sub('  wmiPut(header, 4, plain);\n', ''), 'WF12'),
        ('WF12 the named scan holds airportd 45 s', sub('kY700NameWaitMs = 7000;', 'kY700NameWaitMs = 45000;'), 'WF12'),
        ('WF12 another chip command in the named scan', sub('    nameScanBegin(gNameScan, ssid, length);\n', '    nameScanBegin(gNameScan, ssid, length);\n    (void)linkSendWmi(gLink, gL8Out, 8);\n'), 'new register access'),
        ('WF12 a register read in the frame opener', hsub('Y700WifiMfp.h', '  if (pn <= lastPn) return kY700MfpReplay;', '  if (barRd(nullptr, 0) || pn <= lastPn) return kY700MfpReplay;'), 'WF11: Y700WifiMfp.h'),
        ('WF12 no replay check', hsub('Y700WifiMfp.h', '  if (pn <= lastPn) return kY700MfpReplay;\n', ''), 'Y700WifiMfp.h: not the reviewed source'),
        ('WF12 reference A\'s scan machine changed', hsub('WifiNameScan.h', '  ++n.refused;\n  ++n.kind;', '  ++n.refused;'), 'WifiNameScan.h: not the reviewed source'),
    ]
    for label, change, why in mutations:
        if isinstance(change, tuple) and change[0] == 'hdr':
            _, name, old, new = change
            if hd[name].count(old) != 1: sys.exit(f'self-test: mutation "{label}" does not apply to {name}')
            problems = audit_sources(core, glue, level_h, patch, fw, dp, {**hd, name: hd[name].replace(old, new, 1)})
        elif isinstance(change, tuple):
            _, old, new = change
            if dp.count(old) != 1: sys.exit(f'self-test: mutation "{label}" does not apply to WifiDp.h')
            problems = audit_sources(core, glue, level_h, patch, fw, dp.replace(old, new, 1), hd)
        else:
            problems = audit_sources(*change(core, glue, level_h, patch, fw), dp, hd)
        if not any(why in x for x in problems): sys.exit(f'self-test: mutation "{label}" not refused for "{why}": {problems}')
    print(f'ok   source audit: the real sources pass, {len(mutations)} mutated copies refused for their reasons')


def build() -> None:
    sys.path.insert(0, '/project/tools/build-support'); import drivers as ref
    OUT, W = Path('/w/out/y700-wifi'), Path('/w')
    LLVM = '/usr/lib/llvm-21/bin/'
    run = lambda *a: subprocess.run([str(x) for x in a], check=True, capture_output=True, text=True).stdout
    origin = tomllib.loads((HERE / 'ORIGIN.toml').read_text())
    src = Path('/project/drivers/soc/wifi')
    lines = ''.join(f'{hashlib.sha256(p.read_bytes()).hexdigest()}  ./{p.relative_to(src)}\n'
                    for p in sorted((q for q in src.rglob('*') if q.is_file()), key=lambda q: str(q.relative_to(src)).encode()))
    if (digest := hashlib.sha256(lines.encode()).hexdigest()) != origin['core']['tree_sha256']: sys.exit(f'{src} is not the core of ORIGIN.toml ({digest})')
    shutil.rmtree('/build/wifi', ignore_errors=True); shutil.copytree('/project/drivers', '/build/wifi/drivers')
    core = Path('/build/wifi/drivers/soc/wifi')
    subprocess.run(['patch', '-p1', '--fuzz=0', '--no-backup-if-mismatch', '-i', HERE / 'core.patch'], cwd=core, check=True, capture_output=True)
    print(f'ok   core: tree {digest[:16]}..., core.patch applied')
    gen = Path('/build/wifi/gen'); gen.mkdir()
    (gen / 'ErhaiWifiBoard.h').write_text(board_header(tomllib.loads((W / 'data/y700-wifi-board.toml').read_text())))
    print('ok   board: gen/ErhaiWifiBoard.h from data/y700-wifi-board.toml')
    shutil.rmtree(OUT, ignore_errors=True); OUT.mkdir(parents=True)
    staged = stage_firmware(tomllib.loads((W / 'data/y700-wifi-board.toml').read_text()), Path('/fw'), gen)
    print(f'ok   firmware: {len(staged)} files checked against their pins and staged for .incbin: {staged}')
    p = audit_sources((core / 'PianoWifi/PianoWifi.cpp').read_text(), (HERE / 'Y700WifiBoard.cpp').read_text(),
                      (HERE / 'Y700WifiLevel.h').read_text(), (HERE / 'core.patch').read_text(), (HERE / 'Y700WifiFirmware.cpp').read_text(),
                      (core / 'PianoWifi/WifiDp.h').read_text(), headers(core / 'PianoWifi'))
    if p: sys.exit(f'source audit: {p}')
    print('ok   source audit: level from y700-wifi (cap 8), stage 1 stores nothing, no SMMU/BAR0 store below level 4, hooks in place, '
          'shared words the kernel\'s, both SMMU paths locked, 3 allow-listed tunables, the upload receiver pin-checked, the Y700 transmit side '
          '(bank 0x204, cookies from 1, 350 ms settle, pdev 0 and PMAC 0, no new register write); the crash dump in 12 segments, its text and '
          'the WF5 diagnostics read only')
    wifi = core / 'PianoWifi'
    qmp = Path('/build/wifi/drivers/soc/gpu/PianoA830/adreno830/platform/sm8750')
    for n in range(FW_PARTS):   # the holders: one source, no personality, an exported accessor
        name = f'Y700WifiFw{n}'
        spec = dict(name=name, bundle=f'com.y700.driver.{name}', version='1.0.0', objects=f'{name}/objects.json', start='_native_kext_start',
                    stop='_native_kext_stop', libraries={f'com.apple.kpi.{k}': '18.0.0' for k in ('iokit', 'libkern')}, personalities={})
        (gen / f'{name}.json').write_text(json.dumps(spec, indent=2) + '\n')
        ref.compile_driver(name, [gen / f'{name}.cpp'], [gen, ref.INCLUDE], descriptor=gen / f'{name}.json', destination=OUT)
        d = OUT / f'{name}.json'; s = json.loads(d.read_text()); s['objects'] = f'{name}/objects.json'; d.write_text(json.dumps(s, indent=2) + '\n')
        lst = OUT / f'{name}/objects.json'; lst.write_text(json.dumps([Path(x).name for x in json.loads(lst.read_text())], indent=1) + '\n')
    sources = [wifi / 'PianoWifi.cpp', HERE / 'Y700WifiFirmware.cpp', wifi / 'WifiQrtr.c', wifi / 'WifiProfileFile.c', qmp / 'Sm8750AossQmp.c',
               HERE / 'Y700WifiBoard.cpp']
    includes = [gen, HERE, wifi, core / 'include', Path('/build/wifi/drivers/soc/power/include'),
                Path('/build/wifi/drivers/soc/gpu/PianoA830/adreno830/platform/sm8750'), ref.INCLUDE]
    ref.compile_driver('Y700Wifi', sources, includes, descriptor=HERE / 'Y700Wifi.json', destination=OUT)
    d = OUT / 'Y700Wifi.json'; spec = json.loads(d.read_text()); spec['objects'] = 'Y700Wifi/objects.json'; d.write_text(json.dumps(spec, indent=2) + '\n')
    lst = OUT / 'Y700Wifi/objects.json'; lst.write_text(json.dumps([Path(x).name for x in json.loads(lst.read_text())], indent=1) + '\n')
    kernel = set(run(LLVM + 'llvm-nm', '-j', '--defined-only', '/build/builder/out/k27/kernel.macho').split())
    audit_objects(sorted((OUT / 'Y700Wifi').glob('*.o')) + sorted(OUT.glob('Y700WifiFw[0-9]/*.o')), kernel, run, LLVM, OUT / 'imports.txt')
    for n in range(FW_PARTS):
        fwo = OUT / f'Y700WifiFw{n}/Y700WifiFw{n}.o'
        if f'y700-wifi-fw-{n}'.encode() not in fwo.read_bytes(): sys.exit(f'{fwo.name}: does not publish y700-wifi-fw-{n}')
    if sum((OUT / f'Y700WifiFw{n}/Y700WifiFw{n}.o').stat().st_size for n in range(FW_PARTS)) < sum(n for _, n in staged):
        sys.exit('the holders are smaller than the firmware they should hold')


def audit_objects(objects, kernel, run, LLVM, imports):
    """No smc or hvc; every import the kernel's; the shared lock words imports, never defined here (kernel/0070)."""
    print(f'ok   compiled: {len(objects)} objects')
    defined, undefined = set(), set()
    for o in objects:
        for l in run(LLVM + 'llvm-objdump', '-d', '--no-show-raw-insn', o).splitlines():
            f = l.split()
            if len(f) > 1 and f[1] in ('smc', 'hvc'): sys.exit(f'{o.name}: {f[1]}: {l.strip()}')
        defined |= set(run(LLVM + 'llvm-nm', '-j', '--defined-only', o).split())
        undefined |= set(run(LLVM + 'llvm-nm', '-j', '-u', o).split())
    need = sorted(undefined - defined)
    if (other := [s for s in need if s not in kernel]): sys.exit(f'undefined and not the kernel\'s: {other}')
    if (own := [s for s in SHARED if s in defined]): sys.exit(f'shared lock words defined here (must be the kernel\'s): {own}')
    if (gone := [s for s in SHARED[:6] if s not in need]): sys.exit(f'shared lock words not imported: {gone}')
    imports.write_text('\n'.join(need) + '\n')
    print(f'ok   object audit: no smc, no hvc; {len(need)} imports, all the kernel\'s; the shared words imported (kernel/0070), none defined')


if __name__ == '__main__':
    if sys.argv[1:2] == ['--self-test']: self_test(sys.argv[2] if len(sys.argv) > 2 else None)
    else: build()
