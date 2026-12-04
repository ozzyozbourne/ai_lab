/* SPDX-License-Identifier: BSD-3-Clause
 *
 * census.c - Chapter 27: count the devices of every DPDK device class, then
 * run the rawdev skeleton self-test and poke the classes that have no
 * driver here (gpudev, mldev, regexdev) to show what "0 devices" means.
 *
 * Every device class has the same shape: a library (lib/<class>) with a
 * *_count() call, and drivers (drivers/<class>/...) that register devices
 * when the bus probes them. --vdev=... creates software devices on the vdev
 * bus; whether a name is accepted depends only on which drivers were linked.
 *
 * Run: ./census -l 0 --no-pci --no-huge -m 128 --file-prefix=ch27-census \
 *        --vdev=crypto_null0 --vdev=compress_zlib0 --vdev=dma_skeleton0 \
 *        --vdev=event_sw0 --vdev=baseband_null0 \
 *        --vdev=rawdev_skeleton0 --vdev=net_null0
 *
 * (rawdev_skeleton0,selftest=1 would run the same self-test at probe time;
 *  a second run from main() then fails 2 of 12 tests, because the first
 *  run left attributes and queue config changed.)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_ethdev.h>
#include <rte_cryptodev.h>
#include <rte_compressdev.h>
#include <rte_dmadev.h>
#include <rte_eventdev.h>
#include <rte_bbdev.h>
#include <rte_gpudev.h>
#include <rte_mldev.h>
#include <rte_regexdev.h>
#include <rte_rawdev.h>

int main(int argc, char **argv)
{
	int n = rte_eal_init(argc, argv);
	if (n < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");
	argc -= n;
	argv += n;

	struct { const char *cls, *call; unsigned n; const char *unit; } t[] = {
		{ "ethdev",     "rte_eth_dev_count_avail", rte_eth_dev_count_avail(), "packet (mbuf burst)" },
		{ "cryptodev",  "rte_cryptodev_count",     rte_cryptodev_count(),     "rte_crypto_op + session" },
		{ "compressdev","rte_compressdev_count",   rte_compressdev_count(),   "rte_comp_op + private_xform/stream" },
		{ "dmadev",     "rte_dma_count_avail",     rte_dma_count_avail(),     "copy/fill descriptor (ring_idx)" },
		{ "eventdev",   "rte_event_dev_count",     rte_event_dev_count(),     "rte_event (scheduled)" },
		{ "bbdev",      "rte_bbdev_count",         rte_bbdev_count(),         "rte_bbdev_enc/dec/fft_op" },
		{ "gpudev",     "rte_gpu_count_avail",     rte_gpu_count_avail(),     "GPU memory + comm list" },
		{ "mldev",      "rte_ml_dev_count",        rte_ml_dev_count(),        "rte_ml_op + model" },
		{ "regexdev",   "rte_regexdev_count",      rte_regexdev_count(),      "rte_regex_op + rule db" },
		{ "rawdev",     "rte_rawdev_count",        rte_rawdev_count(),        "driver-defined buffers" },
	};
	printf("%-12s %-26s %5s  %s\n", "class", "count call", "count", "unit of work");
	for (unsigned i = 0; i < RTE_DIM(t); i++)
		printf("%-12s %-26s %5u  %s\n", t[i].cls, t[i].call, t[i].n, t[i].unit);

	/* rawdev: a generic container for devices that fit no other class.
	 * Its API is attribute get/set, enqueue/dequeue of opaque buffers,
	 * firmware load, xstats and a driver self-test. */
	if (rte_rawdev_count() > 0) {
		int id = rte_rawdev_get_dev_id("rawdev_skeleton0");
		if (id < 0)
			id = 0;
		printf("\nrte_rawdev_selftest(%d):\n", id);
		fflush(stdout);
		int rc = rte_rawdev_selftest((uint16_t)id);
		printf("rte_rawdev_selftest -> %d\n", rc);
	}

	/* Classes without a driver here: the library is linked, calls fail
	 * cleanly with an invalid device id. */
	void *g = rte_gpu_mem_alloc(0, 4096, 0);
	printf("\nrte_gpu_mem_alloc(dev 0) -> %p, rte_errno=%d (%s)\n", g, rte_errno,
	       rte_strerror(rte_errno));

	/* Guard per-device calls with the count. In 26.11 the mldev device
	 * array is only allocated when a driver probes (or the application
	 * calls rte_ml_dev_init()). With no ML driver at all,
	 * rte_ml_dev_info_get(0, ...) dereferences that NULL array inside
	 * rte_ml_dev_is_valid_dev() and the process gets SIGSEGV. Pass
	 * "-- unsafe" to watch it happen (run.sh does, once). */
	int unsafe = argc > 1 && strcmp(argv[argc - 1], "unsafe") == 0;
	struct rte_ml_dev_info mi;
	if (rte_ml_dev_count() > 0 || unsafe) {
		printf("calling rte_ml_dev_info_get(0) with %u ML devices...\n",
		       rte_ml_dev_count());
		fflush(stdout);
		printf("rte_ml_dev_info_get(dev 0) -> %d\n", rte_ml_dev_info_get(0, &mi));
	} else {
		printf("mldev: count is 0, per-device calls skipped\n");
	}
	struct rte_regexdev_info ri;
	if (rte_regexdev_count() > 0)
		printf("rte_regexdev_info_get(dev 0) -> %d\n", rte_regexdev_info_get(0, &ri));
	else
		printf("regexdev: count is 0, per-device calls skipped\n");

	rte_eal_cleanup();
	return 0;
}
