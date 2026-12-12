# wattguard Roadmap

This project is structured into 5 progressive milestones—warming up with C++20 userspace kernel-interface readers in Milestone 1, building a real out-of-tree **Linux Kernel Module (`kmod/wattguard_kmod.ko`)** in C during Milestone 2, and wiring everything together into a policy-driven, daily-usable Linux daemon by Milestone 5.

---

## Milestone 1: System Telemetry & Kernel Sysfs/Proc Reader (C++20)
**Goal:** Build your C++20/CMake foundation and read live hardware & kernel pressure signals cleanly with deterministic fixture-based tests.
- **#1** Initialize C++20 + CMake + Ninja + ASan/UBSan + CTest skeleton *(Done)*
- **#2** Read AC/Battery state, capacity, and wattage from `/sys/class/power_supply/`
- **#3** Read CPU & system temperatures from `/sys/class/hwmon/` and `/sys/class/thermal/`
- **#4** Parse Linux **Pressure Stall Information (PSI)** from `/proc/pressure/{cpu,memory,io}`
- **#5** Wire into `wattguard status` (text + `--json`) and `wattguard watch`

## Milestone 2: Linux Kernel Module (`wattguard_kmod.ko`) & Event Loop (C + C++20)
**Goal:** Cross into Ring 0 by building a real Linux kernel character driver in C (tested safely inside `vng -r` KVM) and connect it to an event-driven C++20 `epoll` reactor.
- **#7** **Kernel Module Part 1:** Register a `/dev/wattguard` `miscdevice` char driver (`open`, `read`, `release`, `copy_to_user`, `ioctl`) + `vng -r` automated smoke test
- **#11** **Kernel Module Part 2:** Attach to kernel scheduler tracepoints (`sched_process_exec` / `sched_process_exit`), push workload events into a `spinlock`-protected kernel ring buffer, and implement `wait_queue` + `poll()`
- **#6** **Userspace `epoll` Event Loop:** Build `UniqueFd` RAII wrapper and an `epoll` reactor waking up on `/dev/wattguard` (`EPOLLIN`), `udev` netlink AC/battery events, and kernel PSI triggers (`EPOLLPRI`)

## Milestone 3: Policy Engine & Configuration (C++20)
**Goal:** Make decisions declarative, deterministic, and dry-run inspectable before touching live system knobs.
- **#8** TOML config schema, pure policy evaluator with priority & hysteresis/cooldown timers, `--dry-run`, and `wattguard explain`

## Milestone 4: Actuators — `cgroups v2` & Power Profiles (C++20)
**Goal:** Apply resource governance safely and reversibly.
- **#9** D-Bus `power-profiles-daemon` control + delegated `cgroups v2` weight/limit tuning + RAII rollback on `SIGINT`/`SIGTERM`

## Milestone 5: Daemon, Systemd, Benchmarks & Arch Packaging
**Goal:** Harden and package both the userspace daemon and kernel module for daily Arch/EndeavourOS use.
- **#10** `wattguardd` daemon + Unix domain socket CLI, hardened `systemd` unit, `perf`/`strace` overhead audit, and Arch `PKGBUILD` (+ DKMS for `wattguard_kmod`)
