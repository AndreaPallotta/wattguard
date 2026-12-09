# wattguard

An adaptive Linux laptop resource, thermal, and build governor.

`wattguard` watches real-time Linux kernel signals—power state (`AC`/`Battery`), Pressure Stall Information (`/proc/pressure`), thermal zones, and active workloads (compilers, VMs, browsers)—and dynamically adjusts `cgroups v2` weights, CPU/IO limits, and system power profiles so builds fly on AC and battery lasts when unplugged.

## Goals
- **Real daily utility:** Built for and tested on a real EndeavourOS / KDE Plasma laptop.
- **Zero-magic Linux internals:** Directly uses Linux kernel interfaces (`/sys/class/power_supply`, `/sys/class/thermal`, `/proc/pressure`, `udev` netlink, `cgroups v2`, D-Bus, and eventually `cn_proc` / eBPF).
- **Clean, reproducible engineering:** Written from scratch as a learning project in low-level Linux systems programming.

## Roadmap
See [ROADMAP.md](./ROADMAP.md) and the repository's **GitHub Milestones & Issues** for the full breakdown from Milestone 1 (Telemetry Reader) through Milestone 5 (Daemon, Rules Engine & Packaging).
