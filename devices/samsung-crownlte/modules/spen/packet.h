/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CROWN_SPEN_PACKET_H
#define CROWN_SPEN_PACKET_H
#define CROWN_PEN_MAX_X 14563
#define CROWN_PEN_MAX_Y 7085
#define CROWN_PEN_PRESSURE 4095
enum crown_pen_packet_kind { CROWN_PEN_IGNORE, CROWN_PEN_RELEASE, CROWN_PEN_POINT, CROWN_PEN_INVALID };
struct crown_pen_point { int x, y, pressure, distance, touch, stylus, eraser; };
static inline enum crown_pen_packet_kind crown_pen_decode(const unsigned char p[14], struct crown_pen_point *out)
{
	int x, y, pressure;
	if (p[0] == 0x0f) return CROWN_PEN_IGNORE;
	/* Out-of-range and soft-key packets release the tool even when byte 12
	 * has its high bit set. Filtering that byte first loses tip-up. */
	if (!(p[0] & 0x80) || (p[12] & 0x80)) return CROWN_PEN_RELEASE;
	x = (p[1] << 8) | p[2]; y = (p[3] << 8) | p[4]; pressure = (p[5] << 8) | p[6];
	if (x > CROWN_PEN_MAX_X || y > CROWN_PEN_MAX_Y || pressure > CROWN_PEN_PRESSURE)
		return CROWN_PEN_INVALID;
	out->x = y; out->y = CROWN_PEN_MAX_X - x;
	out->pressure = pressure; out->distance = p[7];
	out->touch = !!(p[0] & 0x10); out->stylus = !!(p[0] & 0x20); out->eraser = !!(p[0] & 0x40);
	return CROWN_PEN_POINT;
}
#endif
