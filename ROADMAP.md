# wattguard Roadmap

This project is structured into 5 progressive milestones—starting with read-only kernel interfaces in userspace and scaling up to event-driven kernel monitoring, `cgroups v2` control, and systemd packaging.

---

## Milestone 1: System Telemetry & Kernel Sysfs/Proc Reader
**Goal:** Read live hardware & kernel pressure signals cleanly with zero polling waste and print a structured snapshot (and live watch mode) from the CLI.
- Read AC/Battery status, wattage/current draw, and charge level from `/sys/class/power_supply/`
- Read CPU package & NVMe/board temperatures from `/sys/class/thermal/` and `/sys/class/hwmon/`
- Parse Linux **Pressure Stall Information (PSI)** from `/proc/pressure/{cpu,memory,io}` (`some` and `full` avg10/avg60/avg300)
- Add unit tests against fixture files so parsing works deterministically in CI and without root

## Milestone 2: Event-Driven Kernel Monitoring (`udev` / `epoll` / `netlink`)
**Goal:** Replace naïve sleep loops with a proper Linux event loop (`epoll` / `io_uring` / async reactor) that wakes up *only* when something changes.
- Listen to kernel **`udev` netlink** events for instant AC plug/unplug detection (zero polling!)
- Register **PSI unprivileged poll triggers** (`poll`/`epoll` on `/proc/pressure/*` with threshold writes) so the kernel wakes `wattguard` when CPU/memory stall crosses a threshold
- Detect active workload classes (e.g., `rustc`, `clang++`, `cc1plus`, `cmake`, `qemu-system-*`, browsers) via `/proc` scanning first, then optionally Linux **`cn_proc` netlink** or **eBPF** exec tracing

## Milestone 3: Policy Engine & Configuration
**Goal:** Make behavior declarative, inspectable, and dry-run testable before ever touching live system knobs.
- Design a clean TOML config schema (`~/.config/wattguard/config.toml` or `/etc/wattguard/config.toml`)
- Support rules matching `(power_state, thermal_state, psi_pressure, active_workloads)` -> target actions
- Add hysteresis / cooldown timers so rules never flap rapidly around a threshold
- Implement `--dry-run` and `wattguard status` / `wattguard explain` to show *why* a given profile/action is active

## Milestone 4: Actuators — `cgroups v2` & Power Profiles (D-Bus)
**Goal:** Actually govern system resources safely and reversibly.
- Talk to `power-profiles-daemon` over **D-Bus** (`net.hadess.PowerProfiles`) to switch between `power-saver`, `balanced`, and `performance`
- Integrate with systemd user/system **`cgroups v2`** slices (`/sys/fs/cgroup/...`) to adjust `cpu.weight`, `cpu.max`, `io.weight`, or `memory.high` for target scopes (e.g., boost compiler scope on AC, throttle heavy browsers during compiles or on battery)
- Guarantee safe cleanup & state restoration on `SIGINT`/`SIGTERM` or crash

## Milestone 5: Daemon, Systemd Service, Benchmarking & Packaging
**Goal:** Turn `wattguard` into a rock-solid, daily-driven Linux daemon you could publish to the AUR.
- Split cleanly into `wattguardd` (daemon) + `wattguard` (CLI client over a Unix domain socket)
- Add hardened `systemd` unit files (least privilege, capability bounding, sandboxed unit directives)
- Measure real overhead with `perf` and `strace` (verify near-0% idle CPU and zero unnecessary wakeups)
- Package a clean Arch `PKGBUILD` so it installs cleanly with `makepkg`
