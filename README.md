# wattguard

An adaptive Linux laptop resource, thermal, and build governor—built as a **hybrid C Linux Kernel Module (Ring 0) + C++20 Userspace Daemon (Ring 3)**.

```
┌──────────────────────────────────────────────────────────────────────┐
│ Ring 3 — Userspace (C++20 + CMake/Ninja)                             │
│  wattguard / wattguardd                                              │
│   ├── Telemetry readers: /sys/class/power_supply, hwmon, /proc/psi   │
│   ├── epoll reactor: /dev/wattguard + udev netlink + PSI triggers    │
│   ├── TOML Policy Engine (hysteresis, dry-run, explain)              │
│   └── Actuators: cgroups v2 + D-Bus power-profiles-daemon            │
└──────────────────────────▲──────────────────────────┬────────────────┘
              read/poll/ioctl (/dev/wattguard)        │ sysfs / cgroupfs / D-Bus
┌──────────────────────────┴──────────────────────────▼────────────────┐
│ Ring 0 — Linux Kernel (C + Kbuild, tested safely in virtme-ng KVM)   │
│  kmod/wattguard_kmod.ko                                              │
│   ├── Kernel tracepoints (sched_process_exec / sched_process_exit)   │
│   ├── Spinlock-protected ring buffer + wait_queue                    │
│   └── Character device (/dev/wattguard) + ioctl / sysfs              │
└──────────────────────────────────────────────────────────────────────┘
```

## Quick Commands
```bash
make help        # Show all build, test, and kmod targets
make test        # Build C++20 userspace (ASan/UBSan) and run CTest
make kmod        # Build kmod/wattguard_kmod.ko + compile_commands.json (via bear)
make kmod-test   # Safely load, check dmesg, and unload wattguard_kmod.ko inside KVM (vng -r)
```

## Milestone 1 CLI Usage
```bash
./build/wattguard --help
./build/wattguard status
./build/wattguard status --json | jq .
./build/wattguard watch --interval 1s
```

## Roadmap
See [ROADMAP.md](./ROADMAP.md) and the repository's **GitHub Milestones & Issues** (`gh issue list`).
