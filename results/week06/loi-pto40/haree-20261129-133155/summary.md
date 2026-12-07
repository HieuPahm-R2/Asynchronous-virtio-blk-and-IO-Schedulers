# PTO-40 queue command/merge (MOCK)

- Status: PASS
- HEAD: `576ae7e9bab37416afdef84fc5e98a9639e97c94` (dirty: không)
- Máy: haree / Linux-6.18.58.1-microsoft-standard-WSL2-x86_64-with-glibc2.39
- Toolchain: {'riscv64-linux-gnu-gcc': 'riscv64-linux-gnu-gcc (Ubuntu 13.3.0-6ubuntu2~24.04.1) 13.3.0', 'qemu-system-riscv64': 'QEMU emulator version 8.2.2 (Debian 1:8.2.2+ds-0ubuntu1.18)'}

- merge-mock CPUS=1: PASS (merge lỗi 0, hồi quy lỗi 0; merge-cpus1.log)
- merge-mock CPUS=4: PASS (merge lỗi 0, hồi quy lỗi 0; merge-cpus4.log)
- mutant mg-m1-no-rekey: EXPECTED_FAIL (mg-m1-no-rekey-cpus1.log)
- mutant mg-m2-split-drop: EXPECTED_FAIL (mg-m2-split-drop-cpus1.log)
- mutant mg-m3-ignore-cap: EXPECTED_FAIL (mg-m3-ignore-cap-cpus1.log)
- mutant mg-m4-fallback-lowest: EXPECTED_FAIL (mg-m4-fallback-lowest-cpus1.log)
- mutant mg-m5-scan-head-start: EXPECTED_FAIL (mg-m5-scan-head-start-cpus1.log)
- mutant mg-m6-dl-age-newest: EXPECTED_FAIL (mg-m6-dl-age-newest-cpus1.log)
- mutant mg-m7-count-commands: EXPECTED_FAIL (mg-m7-count-commands-cpus1.log)
- production hooks absent: True
- production merged backend: False

MOCK driver (2 chain, 2 bounce) + đồng hồ giả: không phải bằng chứng DMA thật.
