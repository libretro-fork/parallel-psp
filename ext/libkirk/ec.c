/* Copyright 2007-2022  Segher Boessenkool  <segher@kernel.crashing.org>
 * Licensed under the terms of the GNU GPL, either version 2 or version 3
 * https://www.gnu.org/licenses/old-licenses/gpl-2.0.txt
 * https://www.gnu.org/licenses/gpl-3.0.html
 * Updated and simplified for use by Kirk Engine - July 2011 */

#include <string.h>

#include "kirk_engine.h"

/* The largest number: N has 21 bytes. libretro-common's curves have other fields, and its big numbers
 * come with RSA and the rest, for more than this. */
#define MAX_BYTES 21

/* All of the curves have a = p - 3. */
static const u8 ec_p[20] =
{
	0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00,
	0x00, 0x01, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF
};
/* In Montgomery form */
static const u8 ec_a[20] =
{
	0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFC, 0x00, 0x00,
	0x00, 0x07, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFC
};

typedef struct
{
	u8 x[20];
	u8 y[20];
} point_t;

/* Numbers below n, big endian and of size bytes */

static int bn_compare(const u8 *a, const u8 *b, int size)
{
	return memcmp(a, b, size);
}

static int bn_add_raw(u8 *d, const u8 *a, const u8 *b, int size)
{
	int carry = 0;
	int i;

	for (i = size - 1; i >= 0; i--)
	{
		carry += a[i] + b[i];
		d[i]   = (u8)carry;
		carry >>= 8;
	}
	return carry;
}

static int bn_sub_raw(u8 *d, const u8 *a, const u8 *b, int size)
{
	int carry = 1;
	int i;

	for (i = size - 1; i >= 0; i--)
	{
		carry += a[i] + 255 - b[i];
		d[i]   = (u8)carry;
		carry >>= 8;
	}
	return 1 - carry;
}

static void bn_reduce(u8 *d, const u8 *n, int size)
{
	if (bn_compare(d, n, size) >= 0)
		bn_sub_raw(d, d, n, size);
}

static void bn_add(u8 *d, const u8 *a, const u8 *b, const u8 *n, int size)
{
	if (bn_add_raw(d, a, b, size))
		bn_sub_raw(d, d, n, size);
	bn_reduce(d, n, size);
}

static void bn_sub(u8 *d, const u8 *a, const u8 *b, const u8 *n, int size)
{
	if (bn_sub_raw(d, a, b, size))
		bn_add_raw(d, d, n, size);
}

/* -1 / n, modulo 256 */
static u8 bn_inverse_byte(const u8 *n, int size)
{
	const u32 last = n[size - 1];
	u32 inverse    = last;  /* good for 3 bits, and twice as many every time */

	inverse *= 2 - last * inverse;
	inverse *= 2 - last * inverse;
	return (u8)(0 - inverse);
}

static void bn_mon_mul(u8 *d, const u8 *a, const u8 *b, const u8 *n, int size)
{
	const u8 inverse = bn_inverse_byte(n, size);
	u8 t[MAX_BYTES];
	int i, k;

	memset(t, 0, size);
	for (i = size - 1; i >= 0; i--)
	{
		const u32 z = (u8)((t[size - 1] + a[size - 1] * b[i]) * inverse);
		u32 carry   = (t[size - 1] + (u32)a[size - 1] * b[i] + n[size - 1] * z) >> 8;

		for (k = size - 2; k >= 0; k--)
		{
			carry   += t[k] + (u32)a[k] * b[i] + n[k] * z;
			t[k + 1] = (u8)carry;
			carry  >>= 8;
		}
		t[0] = (u8)carry;
		if (carry >> 8)
			bn_sub_raw(t, t, n, size);
		bn_reduce(t, n, size);
	}
	memcpy(d, t, size);
}

static void bn_to_mon(u8 *d, const u8 *n, int size)
{
	int i;

	for (i = 0; i < 8 * size; i++)
		bn_add(d, d, d, n, size);
}

static void bn_from_mon(u8 *d, const u8 *n, int size)
{
	u8 one[MAX_BYTES];

	memset(one, 0, size);
	one[size - 1] = 1;
	bn_mon_mul(d, d, one, n, size);
}

/* a to the power of n - 2 */
static void bn_mon_inv(u8 *d, const u8 *a, const u8 *n, int size)
{
	u8 power[MAX_BYTES];
	u8 result[MAX_BYTES];
	int i;

	/* n is odd and doesn't end in 01. */
	memcpy(power, n, size);
	power[size - 1] -= 2;
	memset(result, 0, size);
	result[size - 1] = 1;
	bn_to_mon(result, n, size);
	for (i = 0; i < size * 8; i++)
	{
		bn_mon_mul(result, result, result, n, size);
		if (power[i / 8] & (0x80 >> (i % 8)))
			bn_mon_mul(result, result, a, n, size);
	}
	memcpy(d, result, size);
}

/* The field of the points, all in Montgomery form */

static bool elt_is_zero(const u8 *d)
{
	int i;

	for (i = 0; i < 20; i++)
		if (d[i] != 0)
			return false;
	return true;
}

static void elt_add(u8 *d, const u8 *a, const u8 *b) { bn_add(d, a, b, ec_p, 20); }
static void elt_sub(u8 *d, const u8 *a, const u8 *b) { bn_sub(d, a, b, ec_p, 20); }
static void elt_mul(u8 *d, const u8 *a, const u8 *b) { bn_mon_mul(d, a, b, ec_p, 20); }

static void point_load(point_t *p, const u8 *from)
{
	memcpy(p->x, from, 20);
	memcpy(p->y, from + 20, 20);
	bn_to_mon(p->x, ec_p, 20);
	bn_to_mon(p->y, ec_p, 20);
}

static void point_from_mon(point_t *p)
{
	bn_from_mon(p->x, ec_p, 20);
	bn_from_mon(p->y, ec_p, 20);
}

static bool point_is_zero(const point_t *p)
{
	return elt_is_zero(p->x) && elt_is_zero(p->y);
}

/* r gets the third point of the line of slope s through p and one with the x of q, mirrored. */
static void point_on_line(point_t *r, const u8 *s, const point_t *p, const u8 *qx)
{
	point_t result;
	u8 t[20];

	elt_mul(result.x, s, s);
	elt_add(t, p->x, qx);
	elt_sub(result.x, result.x, t);  /* s * s - (px + qx) */
	elt_sub(t, p->x, result.x);
	elt_mul(result.y, s, t);
	elt_sub(result.y, result.y, p->y);  /* -s * (rx - px) - py */
	*r = result;
}

static void point_double(point_t *r, const point_t *p)
{
	u8 s[20], t[20];

	if (elt_is_zero(p->y))
	{
		memset(r, 0, sizeof(*r));
		return;
	}
	elt_mul(t, p->x, p->x);
	elt_add(s, t, t);
	elt_add(s, s, t);
	elt_add(s, s, ec_a);
	elt_add(t, p->y, p->y);
	bn_mon_inv(t, t, ec_p, 20);
	elt_mul(s, s, t);  /* (3 * px * px + a) / (2 * py) */
	point_on_line(r, s, p, p->x);
}

static void point_add(point_t *r, const point_t *p, const point_t *q)
{
	u8 s[20], t[20];

	if (point_is_zero(p))
	{
		*r = *q;
		return;
	}
	if (point_is_zero(q))
	{
		*r = *p;
		return;
	}
	elt_sub(t, q->x, p->x);
	if (elt_is_zero(t))
	{
		elt_sub(t, q->y, p->y);
		if (elt_is_zero(t))
			point_double(r, p);
		else
			memset(r, 0, sizeof(*r));
		return;
	}
	bn_mon_inv(t, t, ec_p, 20);
	elt_sub(s, q->y, p->y);
	elt_mul(s, t, s);  /* (qy - py) / (qx - px) */
	point_on_line(r, s, p, q->x);
}

/* factor has 21 bytes. */
static void point_mul(point_t *r, const u8 *factor, const point_t *p)
{
	point_t result;
	int i;

	memset(&result, 0, sizeof(result));
	for (i = 0; i < 21 * 8; i++)
	{
		point_double(&result, &result);
		if (factor[i / 8] & (0x80 >> (i % 8)))
			point_add(&result, &result, p);
	}
	*r = result;
}

/* 20 bytes to 21, below the order of the curve */
static void load_scalar(u8 *d, const u8 *from, const u8 *n)
{
	d[0] = 0;
	memcpy(d + 1, from, 20);
	bn_reduce(d, n, 21);
}

bool ecdsa_verify(const kirk_curve_t *curve, const u8 *public_key, const u8 *hash, const u8 *r, const u8 *s)
{
	const u8 *n = curve->n;
	point_t base, key;
	u8 e[21], inverse[21], w[21], expected[21], result[21];

	load_scalar(e, hash, n);
	load_scalar(expected, r, n);
	load_scalar(inverse, s, n);
	bn_to_mon(inverse, n, 21);
	bn_mon_inv(inverse, inverse, n, 21);

	/* hash / s * G + r / s * Q. With one factor in Montgomery form, the product isn't in it. */
	bn_mon_mul(w, e, inverse, n, 21);
	point_load(&base, curve->g);
	point_mul(&base, w, &base);
	bn_mon_mul(w, expected, inverse, n, 21);
	point_load(&key, public_key);
	point_mul(&key, w, &key);
	point_add(&base, &base, &key);
	point_from_mon(&base);
	load_scalar(result, base.x, n);
	return bn_compare(result, expected, 21) == 0;
}

void ecdsa_sign(const kirk_curve_t *curve, const u8 *private_key, const u8 *random, const u8 *hash, u8 *r, u8 *s)
{
	const u8 *n = curve->n;
	point_t point;
	u8 e[21], k[21], m[21], rr[21], ss[21];

	load_scalar(e, hash, n);
	load_scalar(k, private_key, n);
	m[0] = 0;
	memcpy(m + 1, random, 20);

	point_load(&point, curve->g);
	point_mul(&point, m, &point);
	point_from_mon(&point);
	rr[0] = 0;
	memcpy(rr + 1, point.x, 20);

	/* s = (hash + r * k) / m */
	bn_to_mon(m, n, 21);
	bn_to_mon(e, n, 21);
	bn_to_mon(rr, n, 21);
	bn_to_mon(k, n, 21);
	bn_mon_mul(ss, rr, k, n, 21);
	bn_add(ss, ss, e, n, 21);
	bn_mon_inv(m, m, n, 21);
	bn_mon_mul(ss, m, ss, n, 21);
	bn_from_mon(rr, n, 21);
	bn_from_mon(ss, n, 21);
	memcpy(r, rr + 1, 20);
	memcpy(s, ss + 1, 20);
}

void ec_make_keys(const kirk_curve_t *curve, const u8 *random, u8 *private_key, u8 *public_key)
{
	point_t point;
	u8 k[21];

	k[0] = 0;
	memcpy(k + 1, random, 20);
	bn_to_mon(k, curve->n, 21);
	memcpy(private_key, k + 1, 20);
	point_load(&point, curve->g);
	point_mul(&point, k, &point);
	point_from_mon(&point);
	memcpy(public_key, &point, 40);
}

void ec_multiply(const u8 *factor, const u8 *point, u8 *out)
{
	point_t p;
	u8 k[21];

	k[0] = 0;
	memcpy(k + 1, factor, 20);
	point_load(&p, point);
	point_mul(&p, k, &p);
	point_from_mon(&p);
	memcpy(out, &p, 40);
}
