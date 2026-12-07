# Tài liệu dự án ET4290 — 26128

| File | Nội dung |
| --- | --- |
| [`plan/01_Bao_cao_ke_hoach_26128.pdf`](plan/01_Bao_cao_ke_hoach_26128.pdf) | Bản kế hoạch gốc 10 tuần (đề tài 26128) |
| [`plan/02_Checklist_tuan_1.pdf`](plan/02_Checklist_tuan_1.pdf) · [`bản text`](plan/02_Checklist_tuan_1.txt) | Checklist tuần 1, bộ bằng chứng và DoD tuần 1 |
| [`plan/03_Tien_do_va_ke_hoach_tuan_6_23-29-11-2026.pdf`](plan/03_Tien_do_va_ke_hoach_tuan_6_23-29-11-2026.pdf) | Kế hoạch tuần 6 (23–29/11): merge/error path, lifecycle, nghiệm thu |
| [`plan/04_Ke_hoach_nhom_tuan_7_30-11_den_06-12-2026.pdf`](plan/04_Ke_hoach_nhom_tuan_7_30-11_den_06-12-2026.pdf) | Kế hoạch tuần 7 (30/11–06/12): đo/stress/hồi quy, cổng nghiệm thu SHA tích hợp, protocol benchmark |
| [`environment.md`](environment.md) | Môi trường chuẩn trên Windows (WSL2 Ubuntu), toolchain, GDB, sự cố |
| [`run-on-ubuntu.md`](run-on-ubuntu.md) | **Runbook laptop Ubuntu**: clone → cài → env-check → boot → test → baseline |
| [`demo.md`](demo.md) | **Kịch bản demo cho GV**: check-in tuần 1 (10') và final 20' |
| [`architecture.md`](architecture.md) | Đường I/O stock xv6, thiết kế async + scheduler + merging |
| [`testing.md`](testing.md) | Chiến lược test, ma trận CPUS, oracle, benchmark, stress |
| [`baseline.md`](baseline.md) | Giao thức và kết quả baseline stock |
| [`environment.md`](environment.md) | Môi trường, pin xv6-riscv và cách cập nhật (thay link `upstream.md` đã xoá) |
| [`week1.md`](week1.md) | Việc tuần 1: môi trường, baseline, thiết kế, phân công |
| [`week01/README.md`](week01/) | **Hồ sơ tuần 1** (thư mục; file README cũ đã xoá, xem `week01/kickoff.md`) |
| [`week02/interface.md`](week02/interface.md) | **Contract W2-G01** (30/10): interface async READ, buffer ownership, lock domain, state machine, 3 kịch bản review, câu hỏi GV/PTO |
| [`week02/progress-i01.md`](week02/progress-i01.md) | **Tiến độ W2-I01** (30/10): request pool hữu hạn, handle + generation, kernel selftest `make test-io`, bằng chứng PASS/negative-control |
| [`week02/progress-i02.md`](week02/progress-i02.md) | **Tiến độ W2-I02** (30/10): `aio_poll`/`aio_wait`/`aio_release` + harness test process-context (T05/T06a/T06b, negative control lost-wakeup) |
| [`week02/report-hieu.md`](week02/report-hieu.md) | **Báo cáo phần việc của Hiếu** (01/11): W2-G01/I01/I02, bằng chứng/test, việc tuần 1, blocker và kế hoạch tiếp theo |
| [`week03/README.md`](week03/README.md) | **Hồ sơ tuần 3**: contract SCAN D11–D20, lifecycle owner/cancel, proposal (Hiếu) |
| [`week04/README.md`](week04/README.md) | **Hồ sơ tuần 4**: contract D21–D27, oracle độc lập + snapshot, evidence index, thiết kế merge/owner, báo cáo Hiếu |
| [`week04/report-hieu.md`](week04/report-hieu.md) | **Báo cáo hoàn thiện tuần 4 của Hiếu**: W4-G01/I01/I02, kết quả PASS/EXPECTED_FAIL/NOT RUN, giới hạn, cách tái lập |
| [`week05/README.md`](week05/README.md) | **Hồ sơ tuần 5 (Hiếu + Lợi)**: rà trạng thái/chốt candidate, máy hai, tích hợp main, chốt merge/owner-cancel, demo |
| [`week06/README.md`](week06/README.md) | **Hồ sơ tuần 6**: PTO-41 (một lệnh DMA nhiều block) và PTO-42 (oracle độc lập + negative controls cho merge/lifecycle), evidence tuần 6 |
| [`week06/hieu-pto42.md`](week06/hieu-pto42.md) · [`PDF`](week06/report-hieu-pto42.pdf) | **Báo cáo PTO-42 của Hiếu**: 16 ca merge/lifecycle, 4 mutant EXPECTED_FAIL, kết quả PASS CPU1/4, giới hạn (M8 NOT RUN), đối chiếu tiêu chí |
| [`week07/README.md`](week07/README.md) | **Hồ sơ tuần 7 (Hiếu)**: nghiệm thu PTO-42 trên SHA tích hợp (P0) + protocol đo và pilot benchmark READ gộp (P1) |
| [`week07/report-hieu.md`](week07/report-hieu.md) · [`PDF`](week07/report-hieu.pdf) | **Báo cáo tuần 7 của Hiếu**: P0 PASS 16/16 + 4/4 mutant trên SHA `1eb9d79`; P1 protocol + pilot 20 lượt; bảng PASS/FAIL/NOT RUN và việc chuyển tiếp tuần 8 |
| [`week07/hieu-acceptance.md`](week07/hieu-acceptance.md) | Chi tiết P0: bảng counter child/command, lifecycle cancel/owner/orphan/exit trên SHA tích hợp, M8 NOT RUN |
| [`week07/benchmark-protocol.md`](week07/benchmark-protocol.md) | Chi tiết P1: fixture/seed/workload/timer rdtime, 15 trường CSV, oracle host, expected SCAN biên/DEADLINE age |
| [`run-on-ubuntu.md` §11](run-on-ubuntu.md) | **Hướng dẫn từng bước kiểm chứng PTO-42** trên laptop Ubuntu (output kỳ vọng + sự cố) |
| [`run-on-ubuntu.md` §12](run-on-ubuntu.md) | **Hướng dẫn chạy cổng tuần 7 của Hiếu**: nghiệm thu SHA tích hợp + benchmark pilot |

## Quy ước

- Tài liệu viết bằng tiếng Việt, thuật ngữ kỹ thuật giữ tiếng Anh.
- Mọi số liệu phải dẫn tới file bằng chứng trong `results/`.
- Khi interface/kernel thay đổi: cập nhật `architecture.md` cùng PR.
- Sơ đồ dùng Mermaid (render trên GitHub/VS Code) hoặc ảnh trong `docs/diagrams/`.
- Ảnh FigJam: dán URL bản chỉnh sửa ở đầu `architecture.md` khi có.
