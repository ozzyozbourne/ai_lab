/* SPDX-License-Identifier: BSD-3-Clause
 *
 * ml_quantize.c - Chapter 27: mldev's data-type helpers work WITHOUT any ML
 * device. DPDK 26.11 ships no software mldev driver, so rte_ml_dev_count()
 * is 0 here, yet rte_ml_io_float32_to_int8() and friends are plain library
 * functions an application uses to prepare model inputs for an inference
 * accelerator (which usually wants int8 / uint8 / float16 tensors).
 *
 * Quantization rule (lib/mldev/mldev_utils_scalar.c):
 *     q = clamp( round(x / scale) + zero_point, -128, 127 )
 * Dequantization:
 *     x' = (q - zero_point) * scale
 *
 * Run: ./ml_quantize -l 0 --no-pci --no-huge -m 64 --file-prefix=ch27-ml
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>

#include <rte_eal.h>
#include <rte_mldev.h>

#define N 8

int main(int argc, char **argv)
{
	if (rte_eal_init(argc, argv) < 0)
		rte_exit(EXIT_FAILURE, "EAL init failed\n");

	printf("ML devices: %u (no software mldev driver exists in 26.11)\n",
	       rte_ml_dev_count());

	const float x[N] = { 0.5f, -1.0f, 2.0f, 100.0f, 0.024f, 0.026f, -7.0f, -9.0f };
	int8_t q[N];
	float back[N];
	uint16_t h[N];

	/* scale 0.05: one int8 step is 0.05, so the int8 range covers
	 * -6.40 .. +6.35. Anything outside saturates. */
	const float scale = 0.05f;
	for (int zp = 0; zp <= 20; zp += 20) {
		int rc = rte_ml_io_float32_to_int8(x, q, N, scale, (int8_t)zp);
		rte_ml_io_int8_to_float32(q, back, N, scale, (int8_t)zp);
		printf("\nfloat32 -> int8, scale=%.2f zero_point=%d (rc=%d)\n", scale, zp, rc);
		printf("  %9s %6s %10s %s\n", "x", "q", "back", "");
		for (int i = 0; i < N; i++)
			printf("  %9.3f %6d %10.3f %s\n", x[i], q[i], back[i],
			       (q[i] == 127 || q[i] == -128) ? "<- saturated" : "");
	}

	/* the helpers validate their arguments like any library call */
	printf("\nscale=0 -> rc=%d (-EINVAL)\n", rte_ml_io_float32_to_int8(x, q, N, 0.0f, 0));

	/* float16: no scale, just fewer mantissa bits */
	rte_ml_io_float32_to_float16(x, h, N);
	rte_ml_io_float16_to_float32(h, back, N);
	printf("float32 -> float16 -> float32: 0.024 -> 0x%04x -> %.6f, 100 -> 0x%04x -> %.1f\n",
	       h[4], back[4], h[3], back[3]);

	rte_eal_cleanup();
	return 0;
}
