# ET4290 Final User-Space Benchmark Summary (CPUS=4, 5 reps/point)

- Git base SHA: `6ff4546`
- Repetitions per configuration: `5` (after 1 warm-up)
- Workload size: `4 workers × 64 blocks = 256 KiB/rep`
- Timer: QEMU `virt` `rdtime` (10 MHz), errors = `0` across all runs

| Workload | Policy | Merge | Throughput (KiB/s, mean ± std) | Mean Latency (µs, mean ± std) | Commands (mean) | Command Reduction (%) |
| :--- | :--- | :---: | ---: | ---: | ---: | ---: |
| seq | FCFS | 1 | 3357.6 ± 129.4 | 1192.0 ± 47.7 | 256.0 | 0.0% |
| seq | FCFS | 4 | 5293.6 ± 859.9 | 772.4 ± 134.3 | 64.0 | 75.0% |
| seq | SCAN | 1 | 3531.4 ± 326.1 | 1139.8 ± 101.0 | 256.0 | 0.0% |
| seq | SCAN | 4 | 5537.0 ± 921.1 | 739.0 ± 129.8 | 64.0 | 75.0% |
| seq | DEADLINE | 1 | 3386.8 ± 164.4 | 1183.0 ± 59.7 | 256.0 | 0.0% |
| seq | DEADLINE | 4 | 5760.2 ± 391.6 | 696.4 ± 44.5 | 64.0 | 75.0% |
| rand | FCFS | 1 | 3487.8 ± 104.6 | 1147.0 ± 33.9 | 256.0 | 0.0% |
| rand | FCFS | 4 | 3343.6 ± 369.6 | 1208.2 ± 141.0 | 236.2 | 7.7% |
| rand | SCAN | 1 | 3450.4 ± 237.4 | 1163.0 ± 81.1 | 256.0 | 0.0% |
| rand | SCAN | 4 | 3438.4 ± 233.7 | 1167.4 ± 84.7 | 237.0 | 7.4% |
| rand | DEADLINE | 1 | 3386.4 ± 362.3 | 1192.4 ± 138.0 | 256.0 | 0.0% |
| rand | DEADLINE | 4 | 3484.4 ± 200.1 | 1150.4 ± 64.7 | 237.6 | 7.2% |
