/* SPDX-License-Identifier: BSD-3-Clause
 * Chapter 22: power_probe.c - walk the power API map and report what works.
 *
 * DPDK has five independent power knobs. This program calls each one on
 * lcore 1 and prints the REAL return code, then explains it. On bare metal
 * with the power drivers built, most of them succeed; here most of them fail,
 * and the failures teach what each knob needs underneath.
 *
 * Knobs 1 and 2 need TWO things, and both are missing here:
 *   a) a power DRIVER compiled into the application. In 26.11 the
 *      backends live in drivers/power/ (acpi, intel_pstate, cppc, amd_pstate,
 *      kvm_vm, intel_uncore, amd_uncore); each one registers itself with
 *      rte_power_register_cpufreq_ops() / rte_power_register_uncore_ops()
 *      from a constructor. This installation was configured with
 *      -Denable_drivers=... WITHOUT any power/ driver, so nothing registers, and
 *      rte_power_check_env_supported() returns 0 for every env no matter
 *      what the kernel offers (lib/power/rte_power_cpufreq.c).
 *   b) the kernel interface that driver talks to: cpufreq sysfs
 *      (/sys/devices/system/cpu/cpuN/cpufreq), intel_uncore_frequency sysfs,
 *      or, for the kvm_vm env, a virtio-serial channel to a host power
 *      agent (examples/vm_power_manager). This guest has none of them.
 * The same build on bare metal would fail identically, because of (a).
 *
 *   1. per-lcore frequency  rte_power_set_env/init/freq_*   needs a built power
 *                                                           driver + cpufreq sysfs
 *   2. uncore frequency     rte_power_uncore_init           needs a built uncore driver
 *                                                           + intel_uncore_frequency
 *   3. PM QoS               rte_power_qos_set_cpu_resume_latency
 *                                                           needs pm_qos_resume_latency_us
 *   4. CPU intrinsics       rte_power_monitor / rte_power_pause
 *                                                           needs WAITPKG (UMWAIT/TPAUSE)
 *   5. PMD power mgmt       rte_power_ethdev_pmgmt_queue_enable(MONITOR|PAUSE|SCALE)
 *                                                           uses 4 (or 1 for SCALE)
 *   +  rte_pmu_init (hardware counters)                     needs a PMU in the guest
 *
 *   ./power_probe -l 0-1 --no-pci --no-huge -m 128 --file-prefix=ch22-pp --vdev=net_ring0
 */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <inttypes.h>
#include <unistd.h>

#include <rte_eal.h>
#include <rte_common.h>
#include <rte_cycles.h>
#include <rte_errno.h>
#include <rte_log.h>
#include <rte_lcore.h>
#include <rte_ethdev.h>
#include <rte_mbuf.h>
#include <rte_cpuflags.h>
#include <rte_power_intrinsics.h>
#include <rte_power_cpufreq.h>
#include <rte_power_uncore.h>
#include <rte_power_qos.h>
#include <rte_power_pmd_mgmt.h>
#include <rte_pmu.h>

#define LCORE 1

/* Status column: some power calls return a negative errno (-ENODEV,
 * -ENOTSUP...), but rte_power_init() and rte_power_uncore_init() return a
 * plain -1 for "failed", which is NOT -EPERM. So strerror() only for rc < -1.
 */
static const char *
status(int rc)
{
	if (rc >= 0)
		return "OK";
	if (rc == -1)
		return "failed (plain -1)";
	return strerror(-rc);
}

static void
show(const char *call, int rc, const char *why)
{
	printf("  %-52s -> %4d %-22s %s\n", call, rc, status(rc), why);
}

/* like show(), but the explanation depends on whether the call failed */
static void
show2(const char *call, int rc, const char *why_ok, const char *why_fail)
{
	show(call, rc, rc < 0 ? why_fail : why_ok);
}

int
main(int argc, char **argv)
{
	static const char *const env_name[] = {
		"NOT_SET", "ACPI_CPUFREQ", "KVM_VM", "PSTATE_CPUFREQ",
		"CPPC_CPUFREQ", "AMD_PSTATE_CPUFREQ"
	};
	static const char *const mode_name[] = {"", "MONITOR", "PAUSE", "SCALE"};
	struct rte_cpu_intrinsics intr = {0};
	struct rte_eth_conf conf = {0};
	struct rte_mempool *pool;
	char path[128];
	int rc, e, lat_before;

	setvbuf(stdout, NULL, _IOLBF, 0);   /* keep order with the POWER: logs */
	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");

	printf("1. Per-lcore frequency (lib/power/rte_power_cpufreq.h)\n");
	snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cpufreq", LCORE);
	printf("  %s exists: %s\n", path, access(path, F_OK) == 0 ? "yes" : "NO");
	/* Which drivers are compiled in? rte_power_set_env() succeeds only if
	 * a driver with that env's name registered itself, so try each one and
	 * undo it. Its "Invalid Power Management Environment" error log is
	 * silenced for the probe. */
	rte_log_set_level_pattern("lib.power*", RTE_LOG_CRIT);
	printf("  cpufreq drivers registered in this binary:");
	{
		int any = 0;

		for (e = PM_ENV_ACPI_CPUFREQ; e <= PM_ENV_AMD_PSTATE_CPUFREQ; e++)
			if (rte_power_set_env(e) == 0) {
				printf(" %s", env_name[e]);
				rte_power_unset_env();
				any = 1;
			}
		printf("%s\n", any ? "" :
		       " NONE (drivers/power/* not built in this DPDK)");
	}
	rte_log_set_level_pattern("lib.power*", RTE_LOG_INFO);
	for (e = PM_ENV_ACPI_CPUFREQ; e <= PM_ENV_AMD_PSTATE_CPUFREQ; e++) {
		char call[64];

		snprintf(call, sizeof(call), "rte_power_check_env_supported(%s)", env_name[e]);
		rc = rte_power_check_env_supported(e);
		/* returns 1 = supported, 0 = not, <0 = error */
		show(call, rc, rc == 1 ? "supported" : "no driver (and no sysfs)");
	}
	rc = rte_power_init(LCORE);
	show2("rte_power_init(1)  (auto-detect env)", rc,
	      "a cpufreq env was initialised", "no env could be initialised");
	if (rc == 0) {
		rc = rte_power_freq_up(LCORE);
		show("rte_power_freq_up(1)", rc, "");
	} else {
		/* Do NOT call it: rte_power_freq_up() jumps through
		 * global_cpufreq_ops, which is still NULL after a failed init
		 * (the RTE_ASSERT is compiled out). We tried: SIGSEGV. */
		printf("  %-52s    skipped: init failed, the call would SIGSEGV\n",
		       "rte_power_freq_up(1)");
	}

	printf("2. Uncore frequency (lib/power/rte_power_uncore.h)\n");
	rte_log_set_level_pattern("lib.power*", RTE_LOG_CRIT);
	{
		static const struct { int env; const char *name; } un[] = {
			{RTE_UNCORE_PM_ENV_INTEL_UNCORE, "intel-uncore"},
			{RTE_UNCORE_PM_ENV_AMD_HSMP, "amd-hsmp"},
		};
		unsigned int i;
		int any = 0;

		printf("  uncore drivers registered:");
		for (i = 0; i < RTE_DIM(un); i++)
			if (rte_power_set_uncore_env(un[i].env) == 0) {
				printf(" %s", un[i].name);
				rte_power_unset_uncore_env();
				any = 1;
			}
		printf("%s;  /sys/devices/system/cpu/intel_uncore_frequency exists: %s\n",
		       any ? "" : " NONE",
		       access("/sys/devices/system/cpu/intel_uncore_frequency",
			      F_OK) == 0 ? "yes" : "NO");
	}
	rte_log_set_level_pattern("lib.power*", RTE_LOG_INFO);
	rc = rte_power_set_uncore_env(RTE_UNCORE_PM_ENV_AUTO_DETECT);
	show2("rte_power_set_uncore_env(AUTO_DETECT)", rc,
	      "an uncore driver was found", "no uncore driver to probe");
	rc = rte_power_uncore_init(0, 0);
	show2("rte_power_uncore_init(pkg 0, die 0)", rc,
	      "uncore frequency control ready", "no uncore env was set");

	printf("3. PM QoS resume latency (lib/power/rte_power_qos.h)\n");
	lat_before = rte_power_qos_get_cpu_resume_latency(LCORE);
	show("rte_power_qos_get_cpu_resume_latency(1)", lat_before,
	     "us (INT32_MAX = no constraint)");
	rc = rte_power_qos_set_cpu_resume_latency(LCORE, RTE_POWER_QOS_STRICT_LATENCY_VALUE);
	show("rte_power_qos_set_cpu_resume_latency(1, 0)", rc,
	     "0 = forbid deep C-states on CPU 1");
	rc = rte_power_qos_get_cpu_resume_latency(LCORE);
	show("rte_power_qos_get_cpu_resume_latency(1)", rc, "read back");
	if (lat_before >= 0) {
		rc = rte_power_qos_set_cpu_resume_latency(LCORE, lat_before);
		show("rte_power_qos_set_cpu_resume_latency(1, old)", rc, "restored");
	}

	printf("4. CPU power intrinsics (generic/rte_power_intrinsics.h)\n");
	rte_cpu_get_intrinsics_support(&intr);
	printf("  rte_cpu_get_intrinsics_support: power_monitor=%u power_pause=%u "
	       "power_monitor_multi=%u  (WAITPKG flag: %d)\n",
	       intr.power_monitor, intr.power_pause, intr.power_monitor_multi,
	       rte_cpu_get_flag_enabled(RTE_CPUFLAG_WAITPKG));
	{
		volatile uint64_t word = 0;
		struct rte_power_monitor_cond pmc = {
			.addr = &word, .size = sizeof(uint64_t),
		};
		uint64_t until = rte_get_tsc_cycles() + rte_get_tsc_hz() / 1000;

		rc = rte_power_monitor(&pmc, until);
		show2("rte_power_monitor(&word, now+1ms)", rc,
		      "woke up (UMONITOR/UMWAIT)", "UMONITOR/UMWAIT missing");
		rc = rte_power_pause(until);
		show2("rte_power_pause(now+1ms)", rc, "woke up (TPAUSE)",
		      "TPAUSE missing");
	}

	printf("5. PMD power management (lib/power/rte_power_pmd_mgmt.h), port 0 = net_ring0\n");
	pool = rte_pktmbuf_pool_create("pool", 1023, 0, 0,
				       RTE_MBUF_DEFAULT_BUF_SIZE, rte_socket_id());
	if (pool == NULL || rte_eth_dev_configure(0, 1, 1, &conf) < 0 ||
	    rte_eth_rx_queue_setup(0, 0, 256, 0, NULL, pool) < 0 ||
	    rte_eth_tx_queue_setup(0, 0, 256, 0, NULL) < 0)
		rte_exit(EXIT_FAILURE, "port 0 setup failed (need --vdev=net_ring0)\n");
	/* enable must happen while the queue is stopped: before dev_start */
	for (e = RTE_POWER_MGMT_TYPE_MONITOR; e <= RTE_POWER_MGMT_TYPE_SCALE; e++) {
		char call[80];

		snprintf(call, sizeof(call),
			 "rte_power_ethdev_pmgmt_queue_enable(1,0,0,%s)", mode_name[e]);
		rc = rte_power_ethdev_pmgmt_queue_enable(LCORE, 0, 0, e);
		show2(call, rc,
		      e == RTE_POWER_MGMT_TYPE_MONITOR ? "UMONITOR/UMWAIT on the Rx ring" :
		      e == RTE_POWER_MGMT_TYPE_PAUSE ?
		      (intr.power_pause ? "TPAUSE between empty polls" :
		       "falls back to rte_pause loop") :
		      "frequency follows the load",
		      e == RTE_POWER_MGMT_TYPE_MONITOR ?
		      "no WAITPKG (or no get_monitor_addr)" :
		      e == RTE_POWER_MGMT_TYPE_PAUSE ? "pause mode refused" :
		      "needs a cpufreq driver (rte_power_init)");
		if (rc == 0)
			rte_power_ethdev_pmgmt_queue_disable(LCORE, 0, 0);
	}
	printf("  emptypoll_max=%u (consecutive empty polls before sleeping), "
	       "pause_duration=%u us\n", rte_power_pmd_mgmt_get_emptypoll_max(),
	       rte_power_pmd_mgmt_get_pause_duration());

	printf("6. Hardware counters (lib/pmu/rte_pmu.h)\n");
	rc = rte_pmu_init();
	show2("rte_pmu_init()", rc, "PMU events available",
	      "guest has no usable PMU / perf_event access");
	if (rc == 0) {
		rc = rte_pmu_add_event("cpu-cycles");
		show("rte_pmu_add_event(\"cpu-cycles\")", rc, "");
		rte_pmu_fini();
	}

	rte_eth_dev_close(0);
	rte_eal_cleanup();
	return 0;
}
