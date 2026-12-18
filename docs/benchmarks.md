# WattGuard Performance & Syscall Audit

Measured on `Linux x86_64` (Debug ASan+UBSan `./build/wattguardd --dry-run --config config/wattguard.example.toml`, `1000ms` fallback timer).

- **`strace -c` (5 s idle run):** `1,856` total syscalls (`0.011344 s` kernel time, **0.23%** syscall CPU), only **`5` `epoll_wait` wakeups** (`39 us` total -> 1 Hz idle cadence, zero busy waiting); top calls: `read` (392), `openat` (277), `close` (271), `newfstatat` (224).
- **`perf stat` (3 s idle run):** `30.28 msec task-clock:u` over `3.0115 s` elapsed (~**1.0%** CPU including ASan startup), `0.0107 s` user / `0.0232 s` sys, `3,582` `page-faults:u`, `0` `cpu-migrations:u`.
- **Release builds (`-O2`, sanitizers off):** remove ASan shadow page faults while preserving the 1 Hz `epoll_wait` idle loop.
