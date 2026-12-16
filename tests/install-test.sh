#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# In the container as root (-u 0): install.sh against a fake card. A failed backup must leave the card's results alone.
set -u; cd "$(dirname "$0")/.."; export Y700_LOCAL_ENV=/dev/null Y700_ESP_UUID=1234-ABCD; W=$(mktemp -d); export ESP_DIR=$W/esp GRUB_DIR=$W/grub RESULTS_DIR=$W/results; bad=0
mkdir -p $W/bin $ESP_DIR $GRUB_DIR; printf '#!/bin/sh\nexit 0\n' > $W/bin/grub-script-check; chmod +x $W/bin/*; export PATH=$W/bin:$PATH
echo 'source custom.cfg' > $GRUB_DIR/grub.cfg; echo '# user entry' > $GRUB_DIR/custom.cfg
head -c 5000 /dev/urandom > $W/boot.bin; bash loader/package.sh $W/pkg $W/boot.bin >/dev/null || exit 1
t() { if eval "$2"; then echo "ok   $1"; else echo "FAIL $1"; bad=1; fi; }
D=$ESP_DIR/y700/run; results() { echo one > $D/ran; echo two > $D/done; echo log > $D/log2.txt; head -c 1048576 /dev/urandom > $D/retained.bin; }
t "first install" 'bash $W/pkg/install.sh retain >/dev/null && [ "$(cat $D/mode)" = retain ] && [ -e $D/go ] && grep -q "# user entry" $GRUB_DIR/custom.cfg'
results; S=$(sha256sum < $D/retained.bin)
t "second install keeps the results" 'bash $W/pkg/install.sh xnu >/dev/null && [ ! -e $D/ran ] && [ "$(cat $RESULTS_DIR/*/retained.bin | sha256sum)" = "$S" ] && cmp -s $D/BOOT.BIN $W/boot.bin'
t "one GRUB block" '[ $(grep -c ">>> y700-run" $GRUB_DIR/custom.cfg) = 1 ]'
results; S=$(sha256sum < $D/retained.bin); printf '#!/bin/sh\ncase "$1" in */retained.bin) exit 1;; esac\nexec /bin/cp "$@"\n' > $W/bin/cp; chmod +x $W/bin/cp; sleep 1
t "failed backup stops and deletes nothing" '! bash $W/pkg/install.sh retain >/dev/null 2>&1 && [ "$(sha256sum < $D/retained.bin)" = "$S" ] && [ -e $D/log2.txt ] && [ ! -e $D/go ]'
rm $W/bin/cp; t "unknown mode is refused" '! bash $W/pkg/install.sh foo >/dev/null 2>&1'
echo x >> $W/pkg/run.efi; t "a changed program is refused" '! bash $W/pkg/install.sh retain >/dev/null 2>&1'
rm -rf $W; exit $bad
