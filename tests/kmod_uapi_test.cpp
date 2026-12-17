#include "wattguard/kmod_uapi.h"

#include <cstddef>
#include <cstdlib>
#include <iostream>
#include <string_view>

static_assert(sizeof(struct wg_proc_event) == 40, "wg_proc_event must be 40 bytes");
static_assert(sizeof(struct wg_kmod_stats) == 40, "wg_kmod_stats must be 40 bytes");
static_assert(offsetof(struct wg_proc_event, timestamp_ns) == 0);
static_assert(offsetof(struct wg_proc_event, pid) == 8);
static_assert(offsetof(struct wg_proc_event, tgid) == 12);
static_assert(offsetof(struct wg_proc_event, event_type) == 16);
static_assert(offsetof(struct wg_proc_event, reserved) == 20);
static_assert(offsetof(struct wg_proc_event, comm) == 24);
static_assert(offsetof(struct wg_kmod_stats, abi_version) == 0);
static_assert(offsetof(struct wg_kmod_stats, active_opens) == 4);
static_assert(offsetof(struct wg_kmod_stats, total_opens) == 8);
static_assert(offsetof(struct wg_kmod_stats, total_reads) == 16);
static_assert(offsetof(struct wg_kmod_stats, events_emitted) == 24);
static_assert(offsetof(struct wg_kmod_stats, events_dropped) == 32);
static_assert(WG_COMM_LEN == 16U);
static_assert(WG_KMOD_ABI_VERSION == 1U);
static_assert(WG_EVT_HEARTBEAT == WG_EVENT_HEARTBEAT);
static_assert(WG_EVT_EXEC == WG_EVENT_EXEC);
static_assert(WG_EVT_EXIT == WG_EVENT_EXIT);
static_assert(WG_IOC_GET_STATS != WG_IOC_RESET_STATS);
static_assert(_IOC_DIR(WG_IOC_GET_STATS) == _IOC_READ);
static_assert(_IOC_SIZE(WG_IOC_GET_STATS) == sizeof(struct wg_kmod_stats));
static_assert(_IOC_DIR(WG_IOC_RESET_STATS) == _IOC_NONE);

namespace {

int g_failures = 0;

void check(bool cond, std::string_view expr, int line) {
  if (!cond) {
    std::cerr << "FAIL (line " << line << "): " << expr << '\n';
    ++g_failures;
  }
}

#define WG_CHECK(cond) check((cond), #cond, __LINE__)

} // namespace

int main() {
  WG_CHECK(std::string_view(WG_DEVICE_NAME) == "wattguard");
  WG_CHECK(std::string_view(WG_DEVICE_PATH) == "/dev/wattguard");
  WG_CHECK(WG_EVENT_HEARTBEAT == 0U);
  WG_CHECK(WG_EVENT_EXEC == 1U);
  WG_CHECK(WG_EVENT_EXIT == 2U);
  WG_CHECK(_IOC_TYPE(WG_IOC_GET_STATS) == WG_IOC_MAGIC);
  WG_CHECK(_IOC_TYPE(WG_IOC_RESET_STATS) == WG_IOC_MAGIC);

  if (g_failures > 0) {
    std::cerr << g_failures << " check(s) failed\n";
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
