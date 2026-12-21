# Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
# mk_agx_dtb.sh OUT.dtb: raw.dtb (the J713 tree cut from boot.bin) with the GPU filled in the way m1n1 does it
F=$1; cp raw.dtb $F; g=/soc/gpu@302600000
r(){ fdtput -t x $F /reserved-memory/$1 reg $2; fdtput -t s $F /reserved-memory/$1 status okay; }
r uat-ttbs "101 0 0 4000"; r uat-pagetables "101 4000 0 20000"; r uat-l2 "101 24000 0 4000"; r uat-handoff "101 28000 0 4000"; r gpu-firmware "101 1000000 0 400000"
o(){ fdtput -c $F /opp-table-gpu/$1; fdtput -t x $F /opp-table-gpu/$1 opp-hz 0 $(printf %x $2); fdtput -t x $F /opp-table-gpu/$1 apple,alternate-opp-hz 0 $(printf %x $3); fdtput -t u $F /opp-table-gpu/$1 opp-microvolt $4; fdtput -t u $F /opp-table-gpu/$1 apple,sram-microvolt $5; }
o opp00 0 0 400000 700000; o opp01 338000000 338000000 610000 700000; o opp02 900000000 800000000 750000 750000; o opp03 1470000000 1400000000 990000 990000
fdtput -t u $F $g apple,firmware-compat 26 6 2; fdtput -t s $F $g apple,firmware-build mBoot-18000.161.10; fdtput -t s $F $g status okay
