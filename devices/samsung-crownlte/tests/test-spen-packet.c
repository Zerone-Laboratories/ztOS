/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "packet.h"
int main(void)
{
	unsigned char p[14] = {0};
	struct crown_pen_point out;
	p[0] = 0x90; p[1] = 0x10; p[2] = 0x00; p[3] = 0x08; p[4] = 0;
	p[5] = 0x08; p[6] = 0;
	assert(crown_pen_decode(p, &out) == CROWN_PEN_POINT);
	assert(out.x == 2048 && out.y == 14563 - 4096 && out.pressure == 2048 && out.touch);
	/* Regression: release with a status/soft-key high bit must not be dropped. */
	p[0] = 0; p[12] = 0x80;
	assert(crown_pen_decode(p, &out) == CROWN_PEN_RELEASE);
	p[0] = 0x90;
	assert(crown_pen_decode(p, &out) == CROWN_PEN_RELEASE);
	p[12] = 0; p[1] = 0xff;
	assert(crown_pen_decode(p, &out) == CROWN_PEN_INVALID);
	p[0] = 0x0f;
	assert(crown_pen_decode(p, &out) == CROWN_PEN_IGNORE);
	memset(p, 0, sizeof(p)); p[0] = 0xc0;
	assert(crown_pen_decode(p, &out) == CROWN_PEN_POINT);
	assert(out.eraser && !out.touch && !out.pressure);
	puts("SPEN_PACKET_RELEASE_AND_RANGE_TESTS_PASSED");
	return 0;
}
