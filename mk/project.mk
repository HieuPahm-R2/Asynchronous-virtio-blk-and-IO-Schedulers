# Mục tiêu build/test/đo của dự án ET4290.
#
# File này KHÔNG chứa rule build của xv6. Nó được include ở cuối Makefile
# upstream (xem khối "ET4290 project targets"). Khi cập nhật xv6 lên tag mới,
# scripts/update-xv6.sh sẽ nối lại include này.

PYTHON ?= python3
TEST_ARGS ?=
BASELINE_ARGS ?=
DEMO_ARGS ?=
IO_TEST_TIMEOUT ?= 30

.PHONY: help env-check list-tests demo test test-fast test-slow baseline clean-all check-text check-mermaid test-io print-toolprefix test-week02 test-week03-stress test-week07-hieu test-week07-hieu-oracle test-week07-hieu-bench

help:
	@echo "ET4290 — Async virtio-blk & I/O schedulers trên xv6-riscv"
	@echo ""
	@echo "  make qemu              boot xv6 (đặt CPUS=1..4, mặc định 3)"
	@echo "  make qemu-gdb          boot và chờ gdb-multiarch kết nối"
	@echo "  make env-check         kiểm tra toolchain + build + boot"
	@echo "  make demo              demo ngắn 6 phần: môi trường/build/boot/test/baseline (~25 giây)"
	@echo "  make test              suite mặc định (nhanh + stock usertests -q, CPUS=1/4)"
	@echo "  make test-fast         smoke test: boot + shell (~8 giây)"
	@echo "  make test-slow         stock usertests đầy đủ (rất lâu, chạy có chủ đích)"
	@echo "  make test-io           build -DIO_SELFTEST + boot QEMU, chạy kernel selftest pool/handle (W2-I01)"
	@echo "  make baseline          đo baseline stock, ghi kết quả vào results/baseline/"
	@echo "  make list-tests        liệt kê test case đã đăng ký"
	@echo "  make check-text        kiểm tra encoding tài liệu/script (UTF-8, mojibake, CRLF)"
	@echo "  make check-mermaid     lint cú pháp các khối Mermaid trong docs"
	@echo "  make clean-all         make clean + xoá kết quả test cục bộ"
	@echo ""
	@echo "  Ví dụ: make qemu CPUS=1 | make test TEST_ARGS='--verbose'"

env-check:
	@bash scripts/check-env.sh

demo:
	@bash scripts/demo.sh $(DEMO_ARGS)

check-text:
	@$(PYTHON) scripts/check_text.py

check-mermaid:
	@$(PYTHON) scripts/check_mermaid.py

list-tests:
	@$(PYTHON) tests/runner.py --list

test:
	@$(PYTHON) tests/runner.py $(TEST_ARGS)

test-fast:
	@$(PYTHON) tests/runner.py --tag fast $(TEST_ARGS)

test-slow:
	@$(PYTHON) tests/runner.py --tag slow $(TEST_ARGS)

# W2-I01: kernel self-test cho request pool + generation handle.
# Build riêng với -DIO_SELFTEST (không nằm trong build production), boot QEMU
# với CPUS=1, chờ kernel in các dòng IO-SELFTEST rồi kiểm kết quả PASS/FAIL.
# Lưu ý: mục tiêu này để lại kernel build bằng -DIO_SELFTEST;
# chạy `make clean && make` để trở về build production.
test-io:
	$(MAKE) clean
	@echo "== build kernel với -DIO_SELFTEST =="
	$(MAKE) IO_SELFTEST=1 kernel/kernel fs.img
	@echo "== boot QEMU (CPUS=1, timeout $(IO_TEST_TIMEOUT)s) + kernel selftest =="
	@bash scripts/io-selftest.sh --cpus 1 --timeout $(IO_TEST_TIMEOUT) \
		--log results/local/io-selftest.log > /dev/null 2>&1 || true
	@grep -q "IO-SELFTEST: PASS" results/local/io-selftest.log \
		&& grep -q "IO-SELFTEST: USER PASS" results/local/io-selftest.log \
		&& grep -q "IO-USER-TEST: PASS" results/local/io-selftest.log \
		&& ! grep -q "IO-SELFTEST: .*FAIL" results/local/io-selftest.log \
		&& echo "== IO selftest: PASS (boot pool + process-context poll/wait; log: results/local/io-selftest.log) ==" \
		|| { echo "== IO selftest: FAIL =="; grep -E "IO-SELFTEST|IO-USER-TEST" results/local/io-selftest.log; tail -n 40 results/local/io-selftest.log; exit 1; }
	@echo "Lưu ý: build hiện có -DIO_SELFTEST; chạy 'make clean && make' để về production."

baseline:
	@bash scripts/baseline.sh $(BASELINE_ARGS)

clean-all: clean
	rm -rf results/local

# Hoàng: real virtio READ + independent pool/queue suites, then production build.
print-toolprefix:
	@echo "$(TOOLPREFIX)"

.PHONY: test-week02 test-week03-stress
test-week02:
	$(PYTHON) scripts/check-week02-hoang.py $(WEEK02_ARGS)

test-week03-stress:
	$(PYTHON) scripts/check-week03-stress.py $(STRESS_ARGS)

# W4-H01/H02: real FCFS/SCAN/deadline + loaded switch stress. Serial builds.
.PHONY: test-week04-hoang
test-week04-hoang:
	$(PYTHON) scripts/check-week04-hoang.py $(HOANG_W4_ARGS)

# W6-H02 (PTO-41): one real DMA command carrying several READ children.
.PHONY: test-week06-hoang
test-week06-hoang:
	$(PYTHON) scripts/check-week06-hoang.py --outdir results/week06/hoang-pto41/verify-$(shell date +%Y%m%d-%H%M%S)

# W6-I02 (PTO-42): merged READ + lifecycle acceptance, independent host oracle
# and four negative-control mutants. Serial builds; production runs last.
.PHONY: test-week06-hieu
test-week06-hieu:
	$(PYTHON) scripts/check-week06-hieu.py --outdir results/week06/hieu-pto42/run-$(shell date +%Y%m%d-%H%M%S)

# W7-I01 (Hiếu): nghiệm thu lại PTO-42 (16 ca + N1-N4) trên SHA tích hợp
# (PR #16: queue PTO-40 + backend PTO-41 + oracle PTO-42). ~5-8 phút.
.PHONY: test-week07-hieu-oracle
test-week07-hieu-oracle:
	$(PYTHON) scripts/check-week06-hieu.py --outdir results/week07/hieu-oracle/run-$(shell date +%Y%m%d-%H%M%S)

# W7-I01 (Hiếu): protocol đo + pilot benchmark READ gộp: 4 điểm FCFS
# merge off/on x workload tuần tự/ngẫu nhiên, 5 lượt/điểm trên CPU4.
.PHONY: test-week07-hieu-bench
test-week07-hieu-bench:
	$(PYTHON) scripts/check-week07-hieu.py --outdir results/week07/hieu-bench/run-$(shell date +%Y%m%d-%H%M%S)

# Cổng tuần 7 của Hiếu: oracle PTO-42 trên SHA tích hợp + pilot benchmark.
.PHONY: test-week07-hieu
test-week07-hieu: test-week07-hieu-oracle test-week07-hieu-bench
