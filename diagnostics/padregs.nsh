@echo -off
# Read-only: GPIO pad registers for touchpad (GPP_B3, pin 35) and touchscreen (GPP_C23, pin 279)
# SBREG=0xFD000000, community 0 port 0x6E (GPP_B), community 4 port 0x6A (GPP_C)
echo "B3_DW0"      >  padregs.txt
mm 0xFD6E07C0 -w 4 -MMIO -n >> padregs.txt
echo "B3_DW1"      >> padregs.txt
mm 0xFD6E07C4 -w 4 -MMIO -n >> padregs.txt
echo "B_HOSTSW"    >> padregs.txt
mm 0xFD6E00B4 -w 4 -MMIO -n >> padregs.txt
echo "B_LOCK"      >> padregs.txt
mm 0xFD6E0088 -w 4 -MMIO -n >> padregs.txt
echo "B_LOCKTX"    >> padregs.txt
mm 0xFD6E008C -w 4 -MMIO -n >> padregs.txt
echo "B_GPI_IS"    >> padregs.txt
mm 0xFD6E0104 -w 4 -MMIO -n >> padregs.txt
echo "B_GPI_IE"    >> padregs.txt
mm 0xFD6E0124 -w 4 -MMIO -n >> padregs.txt
echo "C23_DW0"     >> padregs.txt
mm 0xFD6A0770 -w 4 -MMIO -n >> padregs.txt
echo "C23_DW1"     >> padregs.txt
mm 0xFD6A0774 -w 4 -MMIO -n >> padregs.txt
echo "C_HOSTSW"    >> padregs.txt
mm 0xFD6A00B0 -w 4 -MMIO -n >> padregs.txt
echo "C_LOCK"      >> padregs.txt
mm 0xFD6A0080 -w 4 -MMIO -n >> padregs.txt
echo "C_LOCKTX"    >> padregs.txt
mm 0xFD6A0084 -w 4 -MMIO -n >> padregs.txt
echo "C_GPI_IS"    >> padregs.txt
mm 0xFD6A0100 -w 4 -MMIO -n >> padregs.txt
echo "C_GPI_IE"    >> padregs.txt
mm 0xFD6A0120 -w 4 -MMIO -n >> padregs.txt
echo "done, saved padregs.txt"
