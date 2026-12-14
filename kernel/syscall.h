// System call numbers
#define SYS_fork   1
#define SYS_exit   2
#define SYS_wait   3
#define SYS_pipe   4
#define SYS_read   5
#define SYS_kill   6
#define SYS_exec   7
#define SYS_fstat  8
#define SYS_chdir  9
#define SYS_dup    10
#define SYS_getpid 11
#define SYS_sbrk   12
#define SYS_pause  13
#define SYS_uptime 14
#define SYS_open   15
#define SYS_write  16
#define SYS_mknod  17
#define SYS_unlink 18
#define SYS_link   19
#define SYS_mkdir  20
#define SYS_close  21
#define SYS_sync   22
// Test-only syscall (W2-I02, only actionable in -DIO_SELFTEST builds): runs the
// kernel request-layer poll/wait selftest from process context. Production
// builds return -1. Used by user/init.c under -DIO_SELFTEST.
#define SYS_io_selftest 23
// ET4290 production async I/O & scheduler control syscalls
#define SYS_aio_submit    24
#define SYS_aio_poll      25
#define SYS_aio_wait      26
#define SYS_aio_release   27
#define SYS_aio_cancel    28
#define SYS_io_set_policy 29
#define SYS_io_set_merge  30
#define SYS_io_stats      31
#define SYS_aio_submit_batch 32
