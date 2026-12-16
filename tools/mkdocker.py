# SPDX-License-Identifier: BSD-2-Clause-Patent
# Derive a retrying copy of the repo Dockerfile: same base, snapshot and packages; only apt downloads are retried.
import sys,re
s=open(sys.argv[1]).read()
setup='''ARG SNAPSHOT=20261119T000000Z
RUN printf 'Acquire::Retries "8";\\nAcquire::http::Timeout "60";\\nAcquire::https::Timeout "60";\\nAcquire::Queue-Mode "access";\\n' >/etc/apt/apt.conf.d/80y700-retry \\
 && printf '#!/bin/sh\\nn=0\\nuntil DEBIAN_FRONTEND=noninteractive apt-get "$@" --download-only >/dev/null; do n=$((n+1)); [ $n -ge 40 ] && exit 100; echo "apt retry $n" >&2; sleep 20; done\\nDEBIAN_FRONTEND=noninteractive exec apt-get "$@" >/dev/null\\n' >/usr/local/bin/apt-retry \\
 && printf '#!/bin/sh\\nn=0\\nuntil apt-get update -qq -o APT::Update::Error-Mode=any; do n=$((n+1)); [ $n -ge 40 ] && exit 100; echo "update retry $n" >&2; sleep 20; done\\n' >/usr/local/bin/apt-up \\
 && chmod 755 /usr/local/bin/apt-retry /usr/local/bin/apt-up
'''
assert s.count('ARG SNAPSHOT=20261119T000000Z\n')==1
s=s.replace('ARG SNAPSHOT=20261119T000000Z\n',setup)
s=s.replace('apt-get update -qq','apt-up')
# keep the helper's own definition intact
s=s.replace('until apt-up -o','until apt-get update -qq -o')
s=re.sub(r'DEBIAN_FRONTEND=noninteractive apt-get (install|dist-upgrade)',r'apt-retry \1',s)
s=re.sub(r'>/dev/null( \\\n && rm -rf /var/lib/apt/lists/\*)',r'\1',s)
# split the long first step so a late failure does not repeat the upgrade
a=' && rm -f /etc/apt/preferences.d/snapshot \\\n && apt-retry install'
assert s.count(a)==1
s=s.replace(a,' && rm -f /etc/apt/preferences.d/snapshot\nRUN apt-retry install')
s+='RUN rm -f /etc/apt/apt.conf.d/80y700-retry /usr/local/bin/apt-retry /usr/local/bin/apt-up\n'
open(sys.argv[2],'w').write(s)
