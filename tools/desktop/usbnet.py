#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""usbnet.py OUT_DIR [--mac MAC] [--bsd en1] [--address 172.16.43.1] [--mask 255.255.255.0] [--router 172.16.43.2] [--dns 192.0.2.53]
[--twin]: task S1, the macOS end of the USB cable
(Y700Usb's CDC-NCM function, N1) as a fixed network service in the Data seed, so that sshd is reachable at a known address.

Writes OUT_DIR/NetworkInterfaces.plist and OUT_DIR/preferences.plist for the recipe's [[file]] entries at
Library/Preferences/SystemConfiguration/ (mode 0644, root:wheel); the Data template of 26C5035r has neither file there (only com.apple.Boot.plist),
so configd would otherwise make both at first boot and give each new Ethernet interface a DHCP service.

- NetworkInterfaces.plist: one entry, the NCM interface by MAC (default 02:59:37:30:30:02, Y700UsbNet's kNetDeviceMac in
  drivers/Y700Usb/UsbDescriptors.h, N1; reference A's own is 02:50:49:41:4e:02, onepluspad-2pro-macos@403128f
  drivers/soc/usb/PianoDwc3/PianoUsbNet.cpp:7), pinned to en1. configd's InterfaceNamer finds a known
  interface by name prefix and MAC alone (configd Plugins/InterfaceNamer/ifnamer.c lookupInterfaceByAddress; IOPathMatch is compared only for
  built-in units), so no IOKit path is needed. en0 stays Y700NullEthernet's built-in one (drivers/Y700Services/Y700NullEthernet.cpp), named by
  configd as before.
- preferences.plist: one set ("Automatic") with one service on en1: IPv4 Manual ADDRESS/MASK with ROUTER, DNS servers DNS,
  IPv6 Automatic (link-local fe80::, which reference A's own transfer uses: docs/BUILD.en.md:173-186). No "Model" key, so configd has no
  other model to migrate from; interfaces it finds later (en0) are added to the set as new ones, with its defaults.
  desk-7s2: the router matters for DNS, not only for the default route. configd's IPMonitor makes only a service with an IPv4 router
  primary; without a primary service there is no default resolver, and a service's DNS servers become a resolver scoped to its interface,
  which ordinary lookups never use ("Unknown host", no packet sent: desk7n on the tablet, 2026-12-13). The computer at the
  other end of the cable does the NAT (172.16.43.2, MASQUERADE). --dns has no default of its own: Y700_USBNET_DNS of tools/local.env.
- --twin: the service on en0 instead (the emulator has Y700NullEthernet's en0 and no NCM), so that configd's DNS and routing can be seen there.
If the interface is not en1 after all, tools/desktop/usbnet.sh (LaunchDaemon com.y700.usbnet) adds the address by MAC at run time."""
import argparse, ipaddress, plistlib, re, sys, uuid
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import localenv

VERSION = 20191120                       # configd's current preferences format (__VERSION__ of a macOS 26/27 Mac's files)
# Fixed identifiers, so that the same arguments give the same bytes (uuid5 of a private namespace)
NS = uuid.UUID('9f6c1f0e-5a3b-4c7d-8e21-7930300001a7')


def ident(name):
    return str(uuid.uuid5(NS, name)).upper()


def interfaces(mac, bsd):
    unit = int(bsd[2:])
    return {'__VERSION__': VERSION, 'Interfaces': [{
        'BSD Name': bsd, 'IOBuiltin': False, 'IOInterfaceNamePrefix': 'en', 'IOInterfaceType': 6, 'IOInterfaceUnit': unit,
        'IOMACAddress': bytes.fromhex(mac.replace(':', '')), 'SCNetworkInterfaceType': 'Ethernet',
        'SCNetworkInterfaceInfo': {'UserDefinedName': 'Y700 USB Ethernet'}}]}


def preferences(bsd, address, mask, router, dns):
    service, set_id = ident('service ' + bsd), ident('set')
    name = 'Y700 USB Ethernet'
    svc = {
        'Interface': {'DeviceName': bsd, 'Hardware': 'Ethernet', 'Type': 'Ethernet', 'UserDefinedName': name},
        'IPv4': {'ConfigMethod': 'Manual', 'Addresses': [address], 'SubnetMasks': [mask], **({'Router': router} if router else {})},
        'IPv6': {'ConfigMethod': 'Automatic'},
        'DNS': {'ServerAddresses': dns} if dns else {}, 'Proxies': {'ExceptionsList': ['*.local', '169.254/16'], 'FTPPassive': 1}, 'SMB': {},
        'UserDefinedName': name,
    }
    return {
        '__VERSION__': VERSION,
        'CurrentSet': '/Sets/' + set_id,
        'NetworkServices': {service: svc},
        'Sets': {set_id: {'UserDefinedName': 'Automatic', 'Network': {
            'Global': {'IPv4': {'ServiceOrder': [service]}},
            'Interface': {bsd: {}},
            'Service': {service: {'__LINK__': '/NetworkServices/' + service}}}}},
        'System': {'System': {'ComputerName': 'Y700', 'ComputerNameEncoding': 0},
                   'Network': {'HostNames': {'LocalHostName': 'y700'}}},
    }


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('out', type=Path)
    p.add_argument('--mac', default='02:59:37:30:30:02')
    p.add_argument('--bsd', default='en1')
    p.add_argument('--address', default='172.16.43.1')
    p.add_argument('--mask', default='255.255.255.0')
    p.add_argument('--router', default='172.16.43.2', help="'' for none")
    p.add_argument('--dns', help="comma-separated IPv4/IPv6 servers, '' for none (default: Y700_USBNET_DNS of tools/local.env)")
    p.add_argument('--twin', action='store_true', help='emulator only: the service on en0')
    a = p.parse_args()
    if a.dns is None: a.dns = localenv.need('Y700_USBNET_DNS', "the name servers of the USB network, or give --dns ''")
    if not re.fullmatch(r'([0-9a-f]{2}:){5}[0-9a-f]{2}', a.mac) or int(a.mac[:2], 16) & 1:
        p.error('--mac: a unicast MAC in lower case, aa:bb:cc:dd:ee:ff')
    if not re.fullmatch(r'en[1-9][0-9]?', a.bsd):
        p.error('--bsd: en1 .. en99 (en0 is the built-in one)')
    net = ipaddress.IPv4Network(f'{a.address}/{a.mask}', strict=False)     # raises on a bad address or mask
    a.mask = str(net.netmask)                                             # 24 -> 255.255.255.0
    if a.router and (ipaddress.IPv4Address(a.router) not in net or a.router == a.address):
        p.error('--router: another address in the same subnet')
    dns = [str(ipaddress.ip_address(s.strip())) for s in a.dns.split(',') if s.strip()]
    service_bsd = 'en0' if a.twin else a.bsd
    a.out.mkdir(parents=True, exist_ok=True)
    for name, value in (('NetworkInterfaces.plist', interfaces(a.mac, a.bsd)), ('preferences.plist', preferences(service_bsd, a.address, a.mask, a.router, dns))):
        (a.out / name).write_bytes(plistlib.dumps(value, fmt=plistlib.FMT_XML, sort_keys=True))
        print(a.out / name)


if __name__ == '__main__':
    main()
