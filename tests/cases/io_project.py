"""ET4290 production user-space test cases: projecttests (28 cases), iosched, iobench."""

CASES = [
    {
        "name": "projecttests-cpus1",
        "cpus": 1,
        "tags": ["fast", "project", "ci"],
        "timeout": 180,
        "reject": [r"PROJECTTEST .*: FAIL", r"^panic:"],
        "steps": [
            {
                "send": "projecttests",
                "expect": [r"^PROJECTTESTS SUMMARY: 28 PASS / 0 FAIL$"],
                "timeout": 150,
            }
        ],
        "note": "28 ca user-space (syscalls, error paths, lifecycle, M8 EINTR, merge, stress 10x, leak check) trên CPUS=1",
    },
    {
        "name": "projecttests-cpus4",
        "cpus": 4,
        "tags": ["fast", "project", "ci"],
        "timeout": 180,
        "reject": [r"PROJECTTEST .*: FAIL", r"^panic:"],
        "steps": [
            {
                "send": "projecttests",
                "expect": [r"^PROJECTTESTS SUMMARY: 28 PASS / 0 FAIL$"],
                "timeout": 150,
            }
        ],
        "note": "28 ca user-space (syscalls, error paths, lifecycle, M8 EINTR, merge, stress 10x, leak check) trên CPUS=4",
    },
    {
        "name": "iosched-iobench-demo",
        "cpus": 4,
        "tags": ["fast", "project", "ci"],
        "timeout": 180,
        "reject": [r"failed", r"^panic:"],
        "steps": [
            {"send": "iosched", "expect": [r"policy=FCFS"], "timeout": 30},
            {"send": "iosched scan", "expect": [r"policy=SCAN"], "timeout": 30},
            {"send": "iosched deadline", "expect": [r"policy=DEADLINE"], "timeout": 30},
            {"send": "iosched merge 4", "expect": [r"merge_max=4"], "timeout": 30},
            {"send": "iosched fcfs", "expect": [r"policy=FCFS"], "timeout": 30},
            {"send": "iosched merge 1", "expect": [r"merge_max=1"], "timeout": 30},
            {
                "send": "iobench demo 32",
                "expect": [
                    r"IOBENCH policy=STOCK",
                    r"IOBENCH policy=FCFS merge=1 workload=seq",
                    r"IOBENCH policy=FCFS merge=4 workload=seq",
                    r"IOBENCH policy=SCAN merge=4 workload=seq",
                    r"IOBENCH policy=DEADLINE merge=4 workload=seq",
                    r"=== DEMO COMPLETE ===",
                ],
                "timeout": 120,
            },
        ],
        "note": "CLI iosched chuyển policy/merge runtime + iobench demo so sánh stock/FCFS/SCAN/DEADLINE",
    },
]
