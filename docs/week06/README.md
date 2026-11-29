# Tuần 6 — Hồ sơ nghiệm thu PTO-41 / PTO-42

Thư mục này chứa hồ sơ tuần 6 cho hai card đang làm trên nhánh tuần 6:

| File | Card | Nội dung | Trạng thái |
| :--- | :---: | :--- | :---: |
| [`hoang-pto41.md`](hoang-pto41.md) | **PTO-41** | Một lệnh virtio-blk đọc nhiều block, fan-out completion từng child; interface cho dispatcher (`virtio_disk_try_submit_merged_read`) | PASS trên QEMU CPU1/4; đang chờ review/integrate |
| [`hieu-pto42.md`](hieu-pto42.md) · [`PDF`](report-hieu-pto42.pdf) | **PTO-42** | Nghiệm thu nhánh ghép bằng **oracle độc lập** + **negative controls**: merge 2–4 block qua queue, lifecycle cancel/orphan/exit, 4 mutant, PASS/EXPECTED_FAIL/NOT RUN | PASS 16/16 ca CPU1/4; 4/4 mutant bị bắt; M8 NOT RUN |
| [`../plan/03_Tien_do_va_ke_hoach_tuan_6_23-29-11-2026.pdf`](../plan/03_Tien_do_va_ke_hoach_tuan_6_23-29-11-2026.pdf) | Kế hoạch | Bản kế hoạch tuần 6 (23–29/11/2026) của nhóm | — |
| [`../run-on-ubuntu.md`](../run-on-ubuntu.md) §11 | Runbook | Các bước tái lập PTO-42 trên laptop Ubuntu | — |

## Evidence

- PTO-42: `results/week06/hieu-pto42/run-<timestamp>/` — `summary.md`,
  `manifest.json`, serial logs (`accept-cpus1.log`, `accept-cpus4.log`,
  `mutant-*.log`, `production-cpus3.log`), build logs, `source.patch`.
- PTO-41 (backend): `results/week06/hoang-pto41/` (bản gốc của Hoàng) và
  `results/week06/hoang-pto41/verify-<timestamp>/` (lượt hồi quy lại trên nhánh
  tích hợp).

## Cách chạy lại

```bash
make clean && make -j4            # production
make test-fast                    # smoke 2 case
make test-week06-hieu             # toàn bộ PTO-42 (≈6–10 phút)
make test-week06-hoang            # backend PTO-41 (tuỳ chọn, hồi quy)
```

Chi tiết từng bước, output kỳ vọng và xử lý sự cố: xem
[`../run-on-ubuntu.md`](../run-on-ubuntu.md) §11.
