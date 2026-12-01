#!/bin/sh
# Read-only checks for the APIC alias touchpad driver. Safe to run any time.
# Usage: sh check-apic-alias.sh [ACPI device name, default TPD1]
DEV="${1:-TPD1}"

echo "== 1. Driver state for $DEV (want: Interrupt Mode = APIC, apic-alias = Yes)"
ioreg -rxl -n "$DEV" | grep -E '"Interrupt Mode"|"apic-alias[^"]*"|IOInterruptSpecifiers'

echo
echo "== 2. Interrupt counter, 10 s apart. Do NOT touch the trackpad."
echo "   (counters refresh about every 8 s; a storm would add thousands per second)"
a=$(ioreg -rxl -n "$DEV" | awk '/"apic-alias-irqs"/{print $NF}')
sleep 10
b=$(ioreg -rxl -n "$DEV" | awk '/"apic-alias-irqs"/{print $NF}')
echo "   before=$a after=$b"

echo
echo "== 3. IOAPIC inputs (GSIs) macOS has handed out. First 4 bytes of each specifier, little endian."
echo "   Pick your spare GSI from 16..47 that is NOT in this list (and not used by Windows)."
echo "   Values above your IOAPIC size (e.g. 256, 512...) are GPIO/MSI cookies, not IOAPIC pins; ignore them."
ioreg -lw0 | grep -o '"IOInterruptSpecifiers" = (<[0-9a-f]*' | sed 's/.*<//' | cut -c1-8 \
  | while read h; do printf '%d\n' "0x$(echo $h | sed 's/\(..\)\(..\)\(..\)\(..\)/\4\3\2\1/')"; done | sort -n | uniq | tr '\n' ' '
echo
echo
echo "== 4. CPU time of kernel_task since boot (a storm burns minutes of it per hour)"
echo "   uptime: $(uptime | sed 's/.*up \([^,]*\),.*/\1/')"
top -l 1 -pid 0 -stats pid,command,time | tail -1
