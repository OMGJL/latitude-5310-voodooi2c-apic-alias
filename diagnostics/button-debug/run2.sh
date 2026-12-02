#!/bin/bash
# Button diagnostic round 3: does touching the pad first make a button release get lost?
# Needs diagnostic VoodooI2CHID v2 (mtdiag-ring). READ-ONLY, then reboots.
# Usage: sudo bash ~/Documents/OpenCore/diag_buttons/run2.sh
if [ "$(id -u)" != "0" ]; then echo "run with sudo"; exit 1; fi
DIR="$(cd "$(dirname "$0")" && pwd)"
OUT="$DIR/run2-$(date +%Y%m%d-%H%M%S)"
mkdir -p "$OUT"; cd "$OUT" || exit 1
shutdown -r +5 "button diagnostic fail-safe" >/dev/null 2>&1 &
T0=$(date +%s)
step() { echo "$(date +%H:%M:%S) T+$(( $(date +%s) - T0 ))s  STEP $1: $2" | tee -a timeline.txt; say "$3" >/dev/null 2>&1; }
snap() { ioreg -a -r -c VoodooI2CPrecisionTouchpadHIDEventDriver > "mt-$1.plist" 2>&1; ioreg -a -r -c VoodooI2CHIDDevice > "dev-$1.plist" 2>&1; echo "$(date +%H:%M:%S) snapshot $1" >> timeline.txt; }

step 0 "baseline, hands off" "Baseline. Do not touch."; sleep 4; snap 0
step 1 "ONE finger: touch, move a little, lift" "Step one. One finger, move, then lift."; sleep 4
step 2 "LEFT button, ONE click" "Step two. Left button, once."; sleep 4; snap 2
step 3 "TWO fingers: scroll, then lift" "Step three. Two finger scroll, then lift."; sleep 4
step 4 "LEFT button, ONE click" "Step four. Left button, once."; sleep 4; snap 4
step 5 "TWO fingers: scroll, then lift" "Step five. Two finger scroll, then lift."; sleep 4
step 6 "RIGHT button, ONE click" "Step six. Right button, once."; sleep 4; snap 6
step 7 "ONE finger: touch, move, lift" "Step seven. One finger, move, then lift."; sleep 4
step 8 "LEFT button, THREE clicks" "Step eight. Left button, three times."; sleep 5; snap 8
step 9 "HOLD left button, drag with ONE finger, LIFT FINGER first, then RELEASE button" "Step nine. Hold the left button, drag with one finger. Lift the finger first, then release the button."; sleep 8; snap 9
step 10 "HOLD left button, drag with ONE finger, RELEASE BUTTON first, then lift finger" "Step ten. Hold the left button, drag with one finger. Release the button first, then lift the finger."; sleep 8; snap 10
step 11 "HOLD left button, tap the SPACE key, then RELEASE the left button right away" "Step eleven. Hold the left button, tap the space bar, then release the left button right away."; sleep 6; snap 11
step 12 "done" "Done. Rebooting."
ioreg -rxl -n TPD1 > ioreg-TPD1-end.txt 2>&1
chown -R "${SUDO_USER:-$(stat -f %Su "$DIR")}" "$OUT"; sync
echo "saved to $OUT" | tee -a timeline.txt; sync
shutdown -r now
