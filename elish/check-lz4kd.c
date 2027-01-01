// SPDX-License-Identifier: GPL-2.0-only
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lz4kd.h"

int main(void)
{
	unsigned char src[4096], compressed[8192], decoded[4096];
	void *state = malloc(lz4kd_encode_state_bytes_min());
	unsigned stored = 0, raw = 0;

	if (!state)
		return 1;
	srand(8250);
	for (int test = 0; test < 8192; ++test) {
		int period = 1 + test % 257;
		for (int i = 0; i < sizeof(src); ++i) {
			if (test % 4 == 0)
				src[i] = rand();
			else if (test % 4 == 1)
				src[i] = i < period ? rand() : src[i - period];
			else if (test % 4 == 2)
				src[i] = i < test % 4096 ? rand() : 0;
			else
				src[i] = rand() % 8;
		}
		int n = lz4kd_encode(state, src, compressed, sizeof(src),
				     sizeof(compressed), 0);
		if (n < 0)
			return 1;
		if (!n || n >= sizeof(src)) {
			raw++;
			continue;
		}
		unsigned char *payload = malloc(n);
		memcpy(payload, compressed, n);
		memset(decoded, 0xa5, sizeof(decoded));
		int len = lz4kd_decode(payload, decoded, n, sizeof(decoded));
		free(payload);
		if (len != sizeof(src) || memcmp(src, decoded, sizeof(src))) {
			fprintf(stderr, "LZ4KD mismatch: page=%d compressed=%d decoded=%d\n",
				test, n, len);
			return 1;
		}
		stored++;
	}
	free(state);
	printf("LZ4KD round trips: %u verified, %u raw\n", stored, raw);
	return !stored || !raw;
}
