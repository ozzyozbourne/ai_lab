/* SPDX-License-Identifier: BSD-3-Clause
 *
 * solutions/overhead.c - Exercise 1: what does an rte_malloc block cost?
 *
 * Allocates N objects of 1 KB and compares heap statistics before and after.
 * The difference per object = requested size + malloc_elem header (128 B,
 * two cache lines on x86-64 in 26.11: sizeof(struct malloc_elem) rounded up
 * to the cache line) + rounding of the size up to a cache-line multiple.
 *
 *   ./solutions/overhead -l 0 --no-pci --no-huge -m 64 --file-prefix=ch04-ex1 [-- N SIZE]
 */
#include <stdio.h>
#include <stdlib.h>

#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_malloc.h>

int main(int argc, char **argv)
{
	int ret = rte_eal_init(argc, argv);
	if (ret < 0) {
		fprintf(stderr, "rte_eal_init: %s\n", rte_strerror(rte_errno));
		return 1;
	}
	argc -= ret;
	argv += ret;
	int n = argc > 1 ? atoi(argv[1]) : 100;
	size_t size = argc > 2 ? strtoul(argv[2], NULL, 0) : 1024;
	if (n < 2 || n > 100000)  /* need two objects to measure the spacing */
		n = 100;

	void **obj = calloc(n, sizeof(*obj));
	if (obj == NULL) {
		perror("calloc");
		rte_eal_cleanup();
		return 1;
	}
	struct rte_malloc_socket_stats a = { 0 }, b = { 0 };

	if (rte_malloc_get_socket_stats(0, &a) != 0) {
		fprintf(stderr, "rte_malloc_get_socket_stats failed\n");
		free(obj);
		rte_eal_cleanup();
		return 1;
	}
	for (int i = 0; i < n; i++) {
		obj[i] = rte_malloc(NULL, size, 0);
		if (obj[i] == NULL) {
			fprintf(stderr, "rte_malloc #%d failed: heap exhausted\n", i);
			for (int j = 0; j < i; j++)
				rte_free(obj[j]);
			free(obj);
			rte_eal_cleanup();
			return 1;
		}
	}
	rte_malloc_get_socket_stats(0, &b);

	size_t used = b.heap_allocsz_bytes - a.heap_allocsz_bytes;
	size_t usable = size;
	rte_malloc_validate(obj[0], &usable);
	printf("%d x rte_malloc(%zu): heap_allocsz grew by %zu bytes\n", n, size, used);
	size_t per = used / n;
	/* Two separate costs: the size is rounded up to a cache-line multiple
	 * (usable - size), and every block carries a malloc_elem header
	 * (per - usable). The percentage is the header relative to the usable
	 * size, i.e. the same number the "overhead" column prints. */
	printf("  per object: %zu bytes = %zu usable + %zu overhead (%.1f%% of usable)\n",
	       per, usable, per - usable, 100.0 * (per - usable) / usable);
	printf("  requested %zu, usable %zu: %zu bytes lost to cache-line rounding\n",
	       size, usable, usable - size);
	printf("  alloc_count %u -> %u, free elements %u -> %u\n",
	       a.alloc_count, b.alloc_count, a.free_count, b.free_count);
	printf("  neighbours are %td bytes apart\n", (char *)obj[0] - (char *)obj[1]);

	for (int i = 0; i < n; i++)
		rte_free(obj[i]);
	free(obj);
	rte_eal_cleanup();
	return 0;
}
