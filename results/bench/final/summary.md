# ET4290 Final User-Space Benchmark Summary (CPUS=4, 5 reps/point)

- Git base SHA: `58be710`
- Repetitions per configuration: `5` (after 1 warm-up)
- Workload size: `4 workers × 64 blocks = 256 KiB/rep`
- Timer: QEMU `virt` `rdtime` (10 MHz), errors = `0` across all runs

| Workload | Policy | Merge | Throughput (KiB/s, mean ± std) | Mean Latency (µs, mean ± std) | Commands (mean) | Command Reduction (%) |
| :--- | :--- | :---: | ---: | ---: | ---: | ---: |
| seq | FCFS | 1 | 3793.2 ± 146.3 | 1055.0 ± 40.2 | 256.0 | 0.0% |
| seq | FCFS | 4 | 5997.6 ± 816.3 | 678.0 ± 107.0 | 64.0 | 75.0% |
| seq | SCAN | 1 | 3475.0 ± 229.5 | 1154.4 ± 79.2 | 256.0 | 0.0% |
| seq | SCAN | 4 | 5237.6 ± 1633.5 | 863.2 ± 408.0 | 64.0 | 75.0% |
| seq | DEADLINE | 1 | 3465.4 ± 489.4 | 1175.0 ± 190.6 | 256.0 | 0.0% |
| seq | DEADLINE | 4 | 4437.8 ± 1598.2 | 1017.6 ± 409.8 | 64.0 | 75.0% |
| rand | FCFS | 1 | 3430.0 ± 707.6 | 1219.0 ± 326.1 | 256.0 | 0.0% |
| rand | FCFS | 4 | 3692.0 ± 166.0 | 1084.4 ± 47.9 | 236.4 | 7.6% |
| rand | SCAN | 1 | 3626.4 ± 106.2 | 1103.2 ± 33.4 | 256.0 | 0.0% |
| rand | SCAN | 4 | 3701.6 ± 339.6 | 1087.2 ± 100.2 | 238.4 | 6.8% |
| rand | DEADLINE | 1 | 3602.2 ± 69.0 | 1110.2 ± 21.6 | 256.0 | 0.0% |
| rand | DEADLINE | 4 | 3654.2 ± 189.8 | 1096.4 ± 56.3 | 237.8 | 7.1% |
