// kernel/io_bench_test.h: W7-I01 (Hiếu) — hằng số dùng chung cho protocol đo
// benchmark READ gộp và pilot. Chỉ dùng trong build test
// `-DIO_BENCH_SELFTEST` (Makefile: target `make test-week07-hieu-bench`).
// File header này không chứa code; production build không include nó.
#ifndef _IO_BENCH_TEST_H_
#define _IO_BENCH_TEST_H_

// Ma trận pilot (kế hoạch tuần 7, trang 4): 1 điểm = 4 reader, cùng 4 vCPU,
// cùng mức outstanding; 5 lượt đo/điểm + 1 lượt warm-up bị loại.
#define IO_BENCH_READERS 4
#define IO_BENCH_WINDOW 4          // outstanding/reader (4 x 4 = 16 = IO_NREQ)
#define IO_BENCH_READS_PER_WORKER 1024
#ifndef IO_BENCH_REPS
#define IO_BENCH_REPS 5
#endif
#ifndef IO_BENCH_WARMUP
#define IO_BENCH_WARMUP 1
#endif
#define IO_BENCH_TIME_HZ 10000000ULL // QEMU virt: timebase 10 MHz (rdtime)

// Điểm đo chọn bằng cờ build (host truyền qua EXTRA_CFLAGS):
//   IO_BENCH_POLICY   : 0 FCFS, 1 SCAN, 2 DEADLINE (pilot dùng FCFS)
//   IO_BENCH_MERGE    : 0 = tắt (max_blocks 1), 1 = bật (IOQ_MERGE_MAX_BLOCKS)
//   IO_BENCH_WORKLOAD : 0 = đọc tuần tự liền kề, 1 = đọc ngẫu nhiên theo seed
//   IO_BENCH_SEED     : seed 32-bit cho workload ngẫu nhiên
#ifndef IO_BENCH_POLICY
#define IO_BENCH_POLICY 0
#endif
#ifndef IO_BENCH_MERGE
#define IO_BENCH_MERGE 0
#endif
#ifndef IO_BENCH_WORKLOAD
#define IO_BENCH_WORKLOAD 0
#endif
#ifndef IO_BENCH_SEED
#define IO_BENCH_SEED 0x26128007U
#endif
#ifndef IO_BENCH_PROBES
#define IO_BENCH_PROBES 0
#endif

// Mã thao tác của syscall test-only SYS_io_selftest trong build benchmark.
#define IO_BENCH_OP_PROBES 1
#define IO_BENCH_OP_SETUP 2
#define IO_BENCH_OP_BEGIN 3
#define IO_BENCH_OP_FINISH 4
#define IO_BENCH_OP_SUMMARY 5
#define IO_BENCH_OP_WORKER_BASE 100

#endif // _IO_BENCH_TEST_H_
