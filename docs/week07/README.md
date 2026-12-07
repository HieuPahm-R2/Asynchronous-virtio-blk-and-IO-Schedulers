# Tuần 7 — Cổng nghiệm thu và benchmark của Hiếu (W7-I01)

Hồ sơ phần việc **Phạm Trung Hiếu** trong kế hoạch tuần 7
([`../plan/04_Ke_hoach_nhom_tuan_7_30-11_den_06-12-2026.pdf`](../plan/04_Ke_hoach_nhom_tuan_7_30-11_den_06-12-2026.pdf)):

- **P0 · Nghiệm thu đúng SHA**: chạy lại đầy đủ oracle PTO-42 + N1–N4 trên **bản tích hợp**
  (queue PTO-40 + backend PTO-41 + oracle PTO-42), so lại counter child/command và
  lifecycle; M8 ghi **NOT RUN**.
- **P1 · Protocol đo**: chốt fixture/seed/workload/timer/trường CSV; kiểm SCAN ở biên và
  tuổi DEADLINE bằng expected độc lập; chạy **pilot** rồi xác nhận bộ dữ liệu đủ dùng.

| File | Nội dung | Trạng thái |
| :--- | :--- | :---: |
| [`report-hieu.md`](report-hieu.md) · [`PDF`](report-hieu.pdf) | **Báo cáo tổng hợp tuần 7 của Hiếu**: P0 trên SHA tích hợp, P1 protocol + pilot, bảng PASS/FAIL/EXPECTED_FAIL/NOT RUN, giới hạn, tái lập, đối chiếu kế hoạch | Toàn bộ PASS (pilot) |
| [`hieu-acceptance.md`](hieu-acceptance.md) | Chi tiết **P0**: 16 ca + N1–N4 trên SHA `1eb9d79`, bảng counter child/command, lifecycle, M8 NOT RUN | **PASS** 16/16, 4/4 mutant bắt |
| [`benchmark-protocol.md`](benchmark-protocol.md) | Chi tiết **P1**: fixture, seed, workload, timer rdtime 10 MHz, đơn vị đo, trường CSV, mô hình oracle, expected SCAN biên/DEADLINE age, cách chạy | Đã chốt lần 1 |
| [`../plan/04_Ke_hoach_nhom_tuan_7_30-11_den_06-12-2026.pdf`](../plan/04_Ke_hoach_nhom_tuan_7_30-11_den_06-12-2026.pdf) | Kế hoạch tuần 7 (30/11–06/12/2026) của nhóm — nguồn phân công | — |
| [`../run-on-ubuntu.md` §12](../run-on-ubuntu.md) | Runbook từng bước chạy cổng tuần 7 trên laptop Ubuntu | — |

## Evidence

- **P0 — nghiệm thu SHA tích hợp**: `results/week07/hieu-oracle/run-20261207-2114/`
  (`summary.md`, `manifest.json`, `accept-cpus1.log`, `accept-cpus4.log`,
  `mutant-*.log`, `production-cpus3.log`, `source.patch`) — chạy trên SHA `1eb9d79`,
  manifest `dirty=""`.
- **P1 — benchmark pilot**: `results/week07/hieu-bench/run-20261207-2131/` (serial log
  probe + 24 boot pilot, `manifest.json`, `summary.md`, `raw.csv`, `source.patch`) — chạy
  trên commit `d143850`, manifest `dirty=""`; raw canonical + biểu đồ:
  `results/bench/hieu-week07/raw.csv`, `results/bench/hieu-week07/throughput-command-reduction.svg`.

## Cách chạy lại

```bash
# Toàn bộ cổng tuần 7 của Hiếu (~8–12 phút)
make test-week07-hieu

# Riêng từng phần
make test-week07-hieu-oracle   # P0: PTO-42 + N1-N4 trên SHA tích hợp (~5-8 phút)
make test-week07-hieu-bench    # P1: probe + pilot 4 điểm x 5 lượt (~3-5 phút)
```

Chi tiết từng bước, output kỳ vọng và xử lý sự cố: [`../run-on-ubuntu.md` §12](../run-on-ubuntu.md).

## Trạng thái và việc còn lại

- P0: xong trên SHA `1eb9d79` (head PR #16). Khi PR #16 được sửa (Reliability/Sonar,
  capacity/fallback) phải chạy lại P0 trên SHA mới — PR #16 vẫn **Open**.
- P1: protocol chốt lần 1 + pilot 20 lượt hợp lệ. **Ma trận chính thức** 7 cấu hình × 4
  workload × 5 lượt (~140 lượt/CPU) là việc tuần 8 theo kế hoạch chuyển tiếp.
- **M8 kill/EINTR vẫn NOT RUN** (chưa kill-aware); không tính PASS.
- Stress 30 phút là việc của Hoàng (W7-H02); Hiếu chỉ review cách đo/cảnh báo treo.
