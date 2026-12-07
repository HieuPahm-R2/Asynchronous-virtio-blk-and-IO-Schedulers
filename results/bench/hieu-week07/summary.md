# W7-I01 (Hiếu) — benchmark protocol + pilot READ gộp

- Status: **PASS**
- HEAD: `d143850fc53aa43f354d038cc89acb0ef20e72ce` (`week7/hieu-oracle-benchmark`)
- Toolchain: `riscv64-linux-gnu-`; QEMU: `QEMU emulator version 8.2.2 (Debian 1:8.2.2+ds-0ubuntu1.18)`
- Host: `Linux-5.15.167.4-microsoft-standard-WSL2-x86_64-with-glibc2.39`
- Điểm đo: 4 (FCFS x merge off/on x tuần tự/ngẫu nhiên), CPU4, 4 reader, outstanding 4, seed `0x26128007`, 5 lượt/điểm (+1 boot warm-up bị loại); mỗi lượt = 1 boot độc lập
- CSV: `results/bench/hieu-week07/raw.csv`; biểu đồ: `results/bench/hieu-week07/throughput-command-reduction.svg`

## Probe độc lập — **PASS**

- SCAN ở biên: `[('D', 1200, 1, 0), ('D', 1400, 2, 0), ('B', 1999, 1, -1, 1401, 1), ('D', 900, 1, 0)]`
- DEADLINE tuổi qua switch: `[('S', 2, 0, 3), ('S', 0, 2, 4), ('D', 1400, 2, 1), ('D', 1500, 2, 2)]`

## Pilot (5 lượt/điểm)

| Điểm | Policy | Merge | Workload | MiB/s (mean±std) | Giảm lệnh (%) | Commands (mean) | Merged cmds (mean) | max_inflight |
| :--- | :--- | :---: | :--- | ---: | ---: | ---: | ---: | ---: |
| `p0-m0-w0` | FCFS | off | tuần tự | 2.787 ± 0.054 | 0.00 ± 0.00 | 4096.0 | 0.0 | 2 |
| `p0-m1-w0` | FCFS | on | tuần tự | 2.937 ± 0.050 | 9.52 ± 0.96 | 3706.0 | 304.4 | 8 |
| `p0-m0-w1` | FCFS | off | ngẫu nhiên | 2.806 ± 0.056 | 0.00 ± 0.00 | 4096.0 | 0.0 | 2 |
| `p0-m1-w1` | FCFS | on | ngẫu nhiên | 2.769 ± 0.037 | 2.87 ± 0.23 | 3978.4 | 109.6 | 6 |

## Kết luận pilot

- 20 lượt đo hợp lệ (4 điểm x 5) trên 5 boot độc lập mỗi điểm; 1 boot warm-up/điểm bị loại khỏi thống kê nhưng giữ trong raw CSV.
- Workload/seed/checksum được host tính lại độc lập; mọi worker khớp block và FNV-1a dữ liệu DMA thật.
- Điều kiện drain: Q=I=D=X=0, free_req=16, free_desc=8, free_bounce=2 được kiểm ở từng lượt.
- Số liệu pilot đủ để chốt protocol; ma trận chính thức (7 cấu hình x 4 workload) để tuần 8 theo kế hoạch chuyển tiếp.

