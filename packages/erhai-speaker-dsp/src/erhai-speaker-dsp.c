// SPDX-License-Identifier: GPL-2.0-only
/*
 * erhai-speaker-dsp: the stock speaker processing of the OnePlus Pad 3 as
 * a LADSPA plugin, two channels in, one channel per amplifier TDM slot out.
 *
 * The stock firmware runs two speaker modules on the audio DSP, with the
 * "Music" tuning for media playback:
 *
 * 1. A stereo effect, in this order: channel mix, bass enhancer, phase
 *    shaping allpasses, equalizer, peak limiter. (Its other stages are
 *    switched off in the Music tuning.)
 * 2. After the device mixer has copied left to slots 0, 2, 4, 6 and right
 *    to slots 1, 3, 5, 7, a per speaker stage: an equalizer per slot (the
 *    crossover lives here), a dynamic equalizer on the main speakers, then
 *    the speaker protection.
 *
 * All filters are designed with the formulas of the stock filter designer,
 * and all values are the stock Music values. The stock code works in fixed
 * point with full scale 1.0 = 2^24; this works in double precision with
 * full scale 1.0.
 */

#include <ladspa.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define SLOTS		8
#define BLOCK		48	/* stock processing block, samples */
#define MAX_SECTIONS	12

/* ------------------------------------------------------------------ */
/* Filters                                                              */

enum ftype {
	F_HPF = 0,	/* Butterworth high pass, slope 6, 12, 24, ... dB/oct */
	F_LPF = 1,	/* Butterworth low pass */
	F_PEAK = 2,	/* peaking, bandwidth freq / Q */
	F_HSHELF = 3,
	F_LSHELF = 4,
	F_ALLPASS = 5,
	F_BANDPASS = 7,	/* 0 dB peak band pass */
	F_PEAK_DEQ = 10,	/* peaking, numerator divided by the gain */
};

struct fspec {
	int type;
	double freq, gain_db, q;
	int slope;
};

struct biquad {
	double b0, b1, b2, a1, a2;	/* denominator 1 + a1 z^-1 + a2 z^-2 */
	double s1, s2;
};

struct cascade {
	int n;
	struct biquad s[MAX_SECTIONS];
};

/* The stock designer computes some intermediate values in single precision. */
static double f32(double x)
{
	return (double)(float)x;
}

#define PI_F	((double)(float)M_PI)
#define TWO_PI_F	((double)(float)(2.0 * M_PI))

static void set_coeffs(struct biquad *b, double b0, double b1, double b2,
		       double a1, double a2)
{
	b->b0 = b0;
	b->b1 = b1;
	b->b2 = b2;
	b->a1 = a1;
	b->a2 = a2;
	b->s1 = b->s2 = 0.0;
}

static double q_or_min(double q)
{
	q = f32(q);
	if (q > -1e-9 && q < 1e-9)
		q = f32(0.001);
	return q;
}

/* Appends the sections of one filter; returns the number appended. */
static int design(struct cascade *c, const struct fspec *f, double fs)
{
	double freq = f32(f->freq), g = f32(f->gain_db);
	struct biquad *b = &c->s[c->n];

	switch (f->type) {
	case F_HPF:
	case F_LPF: {
		double half = fs * 0.5, K, K2;
		int m, j;

		if (freq >= half)
			freq = half;
		K = tan(freq * PI_F / fs);
		K2 = K * K;
		if (f->slope == 6) {
			double p = (K - 1.0) / (K + 1.0), b0;

			if (f->type == F_HPF) {
				b0 = (1.0 - p) * 0.5;
				set_coeffs(b, b0, -b0, 0.0, p, 0.0);
			} else {
				b0 = (p + 1.0) * 0.5;
				set_coeffs(b, b0, b0, 0.0, p, 0.0);
			}
			c->n++;
			return 1;
		}
		m = f->slope / 12;
		if (f->slope < 12 || m < 1 || c->n + m > MAX_SECTIONS)
			return 0;
		for (j = m - 1; j >= 0; j--) {
			double scale = pow(f32(f->q) / 0.707, 1.0 / m);
			double theta = ((2.0 * j + 1.0) * PI_F) / (m * 4.0);
			double qk = scale * (1.0 / (2.0 * sin(theta)));
			double a0 = K + (K2 + 1.0) * qk;
			double A1 = ((1.0 - K2) * (qk + qk)) / a0;
			double A2 = -(qk + (K2 * qk - K)) / a0;
			double b0;

			if (f->type == F_HPF) {
				b0 = qk / a0;
				set_coeffs(b, b0, -2.0 * b0, b0, -A1, -A2);
			} else {
				b0 = (K2 * qk) / a0;
				set_coeffs(b, b0, 2.0 * b0, b0, -A1, -A2);
			}
			b++;
			c->n++;
		}
		return m;
	}
	case F_PEAK:
	case F_PEAK_DEQ: {
		double A = pow(10.0, f32(g / 20.0));
		double w0 = f32(freq * (float)(2.0 * M_PI)) / fs;
		double fb = f32(freq / f32(f->q));
		double wb = f32(fb * (float)(2.0 * M_PI)) / fs;
		double cw = cos(w0), t = tan(wb * 0.5);
		double d = A < 1.0 ? A : 1.0;
		double a = (t - d) / (d + t);
		double ct = cw * (1.0 - a);
		double h = ((A - 1.0) * (a + 1.0)) * 0.5;
		double b0 = h + 1.0, b1 = -ct, b2 = -a - h;

		if (f->type == F_PEAK_DEQ) {
			b0 /= A;
			b1 /= A;
			b2 /= A;
		}
		set_coeffs(b, b0, b1, b2, -ct, -a);
		c->n++;
		return 1;
	}
	case F_HSHELF:
	case F_LSHELF: {
		double K = tan(f32(freq * (float)M_PI) / fs);
		double V = pow(10.0, f32(g / 20.0));
		double iq = 1.0 / q_or_min(f->q);
		double V0 = V < 1.0 ? 1.0 / V : V;
		double K2 = K * K, s = sqrt(V0);
		double b0, b1, b2, a1, a2;

		if (g > 0) {
			double nb = K * (iq * s), den = K2 + K * iq + 1.0;

			if (f->type == F_HSHELF) {
				b0 = (K2 + V0 + nb) / den;
				b1 = ((K2 - V0) + (K2 - V0)) / den;
				b2 = (K2 + (V0 - nb)) / den;
			} else {
				double vk = K2 * V0;

				b0 = (vk + nb + 1.0) / den;
				b1 = (vk - 1.0 + vk - 1.0) / den;
				b2 = (vk + (1.0 - nb)) / den;
			}
			a1 = (K2 - 1.0 + K2 - 1.0) / den;
			a2 = (K2 + (1.0 - K * iq)) / den;
		} else if (g < 0) {
			double kq = K * iq;

			if (f->type == F_HSHELF) {
				double den1 = K2 + V0 + K * (iq * s);
				double r = K2 / V0, nq = K * (iq / s);
				double den2 = r + nq + 1.0;

				b0 = (K2 + kq + 1.0) / den1;
				b1 = (K2 - 1.0 + K2 - 1.0) / den1;
				b2 = (K2 + (1.0 - kq)) / den1;
				a1 = ((r - 1.0) + (r - 1.0)) / den2;
				a2 = (r + (1.0 - nq)) / den2;
			} else {
				double nb = K * (iq * s), vk = K2 * V0;
				double den = vk + nb + 1.0;

				b0 = (K2 + kq + 1.0) / den;
				b1 = (K2 - 1.0 + K2 - 1.0) / den;
				b2 = (K2 + (1.0 - kq)) / den;
				a1 = (vk - 1.0 + vk - 1.0) / den;
				a2 = (vk + (1.0 - nb)) / den;
			}
		} else {
			b0 = V0;
			b1 = b2 = a1 = a2 = 0.0;
		}
		set_coeffs(b, b0, b1, b2, a1, a2);
		c->n++;
		return 1;
	}
	case F_ALLPASS: {
		double half = fs * 0.5, K1, cw, t, cc, dd;

		if (freq >= half)
			freq = half;
		K1 = tan(freq * PI_F / fs);
		cw = cos(freq * TWO_PI_F / fs);
		t = tan((freq / q_or_min(f->q)) * PI_F / fs);
		cc = (t - 1.0) / (t + 1.0);
		if (f->slope == 6) {
			double p = (K1 - 1.0) / (K1 + 1.0);

			set_coeffs(b, p, 1.0, 0.0, p, 0.0);
		} else {
			dd = cw * (1.0 - cc);
			set_coeffs(b, -cc, -dd, 1.0, -dd, -cc);
		}
		c->n++;
		return 1;
	}
	case F_BANDPASS: {
		double K = tan(f32(freq * (float)M_PI) / fs);
		double Q = f32(f->q), K2 = K * K, kq2 = K2 * Q;
		double den = K + kq2 + Q;
		double A1 = ((Q * -2.0) * (K2 - 1.0)) / den;
		double a2 = ((kq2 - K) + Q) / den;
		double b0 = K / den;

		set_coeffs(b, b0, 0.0, -b0, -A1, a2);
		c->n++;
		return 1;
	}
	}
	return 0;
}

static void design_all(struct cascade *c, const struct fspec *f, int n,
		       double fs)
{
	int i;

	c->n = 0;
	for (i = 0; i < n; i++)
		design(c, &f[i], fs);
}

static inline double biquad_run(struct biquad *b, double x)
{
	double y = b->b0 * x + b->s1;

	b->s1 = b->b1 * x - b->a1 * y + b->s2;
	b->s2 = b->b2 * x - b->a2 * y;
	return y;
}

static void cascade_run(struct cascade *c, double *x, int n)
{
	int i, k;

	for (k = 0; k < c->n; k++)
		for (i = 0; i < n; i++)
			x[i] = biquad_run(&c->s[k], x[i]);
}

/* ------------------------------------------------------------------ */
/* Stock Music tuning: the stereo effect                                */

/* Channel mix: out L = 0.999 L + 0.001 R, out R = 0.001 L + 0.999 R. */
#define MIX_DIRECT	0.999
#define MIX_CROSS	0.001

/*
 * Bass enhancer: a mono bass bus 0.2 (L + R) through a 100 Hz high pass and
 * a 2500 Hz low pass, then a 60 Hz high pass, the waveshaper
 * y = x + x|x| (0.3 / 4 + 0.7 x), and a 50 Hz high pass, 160 Hz low pass and
 * +2 dB at 120 Hz. The result is added to both channels.
 */
#define ABE_MIX_IN	0.2
#define ABE_KA		0.7
#define ABE_KB		(0.3 * 0.25)

static const struct fspec abe_mix[] = {
	{ F_HPF, 100, 0, 0.707, 12 },
	{ F_LPF, 2500, 0, 0.707, 12 },
};

static const struct fspec abe_pre[] = {
	{ F_HPF, 60, 0, 0.707, 12 },
};

static const struct fspec abe_post[] = {
	{ F_HPF, 50, 0, 0.707, 12 },
	{ F_LPF, 160, 0, 0.707, 12 },
	{ F_PEAK, 120, 2, 1.5, 12 },
};

/* Phase shaping: six second order allpasses per channel. */
static const struct fspec drum[] = {
	{ F_ALLPASS, 140, 0, 1, 12 },
	{ F_ALLPASS, 150, 0, 1, 12 },
	{ F_ALLPASS, 210, 0, 1, 12 },
	{ F_ALLPASS, 140, 0, 1, 12 },
	{ F_ALLPASS, 150, 0, 1, 12 },
	{ F_ALLPASS, 310, 0, 1, 12 },
};

/* Equalizer, both channels, output gain 0 dB. */
static const struct fspec eq[] = {
	{ F_HPF, 60, 0, 0.707, 24 },
	{ F_PEAK, 120, 4, 4, 12 },
	{ F_PEAK, 350, -3, 6, 12 },
	{ F_LPF, 20000, 0, 0.707, 12 },
};

/* ------------------------------------------------------------------ */
/* Stock Music tuning: per speaker                                      */

enum role { UNUSED, MAIN, HIGH };

struct slot_tuning {
	enum role role;
	double gain_db;		/* applied after the equalizer */
	int nf;
	struct fspec f[3];
};

static const struct slot_tuning slot_tuning[SLOTS] = {
	[0] = { MAIN, 3, 1, { { F_LPF, 2500, 0, 0.707, 24 } } },
	[1] = { MAIN, 3, 1, { { F_LPF, 2500, 0, 0.707, 24 } } },
	[2] = { MAIN, 3, 1, { { F_LPF, 2500, 0, 0.707, 24 } } },
	[3] = { MAIN, 3, 1, { { F_LPF, 2500, 0, 0.707, 24 } } },
	[4] = { UNUSED },
	[5] = { HIGH, 0, 3, {
		{ F_HPF, 2500, 0, 0.707, 24 },
		{ F_PEAK, 7500, -8, 6, 12 },
		{ F_PEAK, 13500, -6, 8, 12 } } },
	[6] = { HIGH, 0, 3, {
		{ F_HPF, 2500, 0, 0.707, 24 },
		{ F_PEAK, 7500, -8, 6, 12 },
		{ F_PEAK, 13000, -6, 8, 12 } } },
	[7] = { UNUSED },
};

/* ------------------------------------------------------------------ */
/* Peak limiter (stereo effect, last stage)                             */

/*
 * Per channel, unlinked. The audio is delayed by the lookahead. The
 * undelayed level, the maximum of every 8 samples, is held for the
 * lookahead (re-armed every 48 decimated samples) and put through a brick
 * wall gain computer at the ceiling with a 5 dB quadratic knee. The gain
 * in dB moves towards a reduction with a one pole attack of half the
 * lookahead plus a fixed push, and recovers linearly at 13.5 dB per
 * release time. The linear gain is ramped over 8 samples, smoothed by a
 * 1 kHz Butterworth low pass and applied to the delayed audio, which is
 * finally clipped at the ceiling.
 */
#define LIM_DELAY_MAX	960

struct lim_tuning {
	double ceiling_db, lookahead_ms, release_ms, knee_db;
	int down;
};

static const struct lim_tuning fx_lim = {
	.ceiling_db = -0.1, .lookahead_ms = 8, .release_ms = 20,
	.knee_db = 5, .down = 8,
};

struct limiter {
	const struct lim_tuning *t;
	struct cascade smooth;
	double thr, knee, one_minus_att, bias, rel, clip;
	int delay, hold;
	/* state */
	double line[LIM_DELAY_MAX];
	int pos;
	int dec_cnt, det_cnt;
	double dec_max, peak, runmax, held_gain, att;
	double prev, step, gain;
	int ramp;
};

static void lim_setup(struct limiter *l, const struct lim_tuning *t, double fs)
{
	static const struct fspec smooth = { F_LPF, 1000, 0, 0.707, 12 };
	double la = f32(f32(t->lookahead_ms) / 1000.0f), na, nr, a;

	l->t = t;
	design_all(&l->smooth, &smooth, 1, fs);
	l->thr = f32(t->ceiling_db);
	l->knee = f32(t->knee_db);
	l->delay = (int)(fs * la + 0.5);
	if (l->delay > LIM_DELAY_MAX)
		l->delay = LIM_DELAY_MAX;
	l->hold = (int)(la * fs / t->down + 0.5);
	na = f32(f32(t->lookahead_ms) * 0.5f) / 1000.0 * fs / t->down;
	nr = f32(t->release_ms) / 1000.0 * fs / t->down;
	a = exp(-4.0 / na);
	l->one_minus_att = 1.0 - a;
	l->bias = 0.2 * (1.0 - a);
	l->rel = 13.5 / nr;
	l->clip = pow(10.0, f32(f32(t->ceiling_db) / 20.0f));

	memset(l->line, 0, sizeof(l->line));
	l->pos = 0;
	l->dec_cnt = t->down - 1;
	l->dec_max = 0.0;
	l->det_cnt = 1;
	l->peak = l->runmax = 0.0;
	l->held_gain = 0.0;
	l->att = 0.0;
	l->prev = l->gain = 1.0;
	l->step = 0.0;
	l->ramp = 0;
}

/* Brick wall gain computer with a quadratic knee: level dB to gain dB. */
static double lim_curve(const struct limiter *l, double db)
{
	double d = db - l->thr, w = l->knee;

	if (fabs(d) < w / 2)
		return -(d + w / 2) * (d + w / 2) / (2 * w);
	return d > 0 ? -d : 0.0;
}

static double lim_level(struct limiter *l, double v)
{
	const double lsb = 1.0 / 16777216.0;
	double g = l->held_gain, tgt;

	if (l->det_cnt < l->hold) {
		if (v > l->runmax)
			l->runmax = v;
		l->det_cnt++;
	} else {
		l->det_cnt = 1;
		l->peak = l->runmax > lsb ? l->runmax : lsb;
		g = lim_curve(l, 20.0 * log10(l->peak));
		l->runmax = 0.0;
	}
	if (v > l->peak) {
		l->peak = v > lsb ? v : lsb;
		g = lim_curve(l, 20.0 * log10(l->peak));
	}
	l->held_gain = g;

	tgt = -g;
	if (tgt > l->att) {
		double n = l->att + l->one_minus_att * (tgt - l->att) + l->bias;

		l->att = n < tgt ? n : tgt;
	} else {
		l->att -= l->rel;
		if (l->att < tgt)
			l->att = tgt;
	}
	return pow(10.0, -l->att / 20.0);
}

static void lim_run(struct limiter *l, double *x, int n)
{
	int i;

	for (i = 0; i < n; i++) {
		double v = fabs(x[i]), y, g;

		if (l->dec_cnt == 0 || v > l->dec_max)
			l->dec_max = v;
		if (++l->dec_cnt == l->t->down) {
			double target = lim_level(l, l->dec_max);

			l->dec_cnt = 0;
			l->prev = l->gain;
			l->step = (target - l->prev) / l->t->down;
			l->ramp = 0;
		}
		if (l->ramp < l->t->down)
			l->gain = l->prev + l->step * ++l->ramp;
		g = biquad_run(&l->smooth.s[0], l->gain);

		y = l->line[l->pos];
		l->line[l->pos] = x[i];
		if (++l->pos == l->delay)
			l->pos = 0;
		y *= g;
		x[i] = y > l->clip ? l->clip : y < -l->clip ? -l->clip : y;
	}
}

/* ------------------------------------------------------------------ */
/* Dynamic equalizer (main speakers)                                    */

/*
 * A side chain copy of the speaker signal goes through a 560 Hz +18 dB
 * peak (numerator divided by the gain, so 0 dB at 560 Hz and less beside
 * it). Its peak level, taken as the maximum of every 16 samples and held
 * for 10 ms, sets a gain on a static curve (3:1 above -15 dBFS, 1 dB knee).
 * That gain is smoothed (attack 10 ms one pole, release 13.5 dB per 100 ms
 * linear), limited to -12 dB and ramped linearly over the next 16 samples.
 * The output crossfades between the speaker signal and the signal through a
 * 560 Hz -12 dB peak (Q 3): at gain g the 560 Hz level changes by g.
 */
#define DEQ_POINTS	6

struct deq_tuning {
	struct fspec side, cut;
	double attack_ms, release_ms, knee_db, limit_db, detect_ms;
	int down;
	double in[DEQ_POINTS], out[DEQ_POINTS];
};

static const struct deq_tuning main_deq = {
	.side = { F_PEAK_DEQ, 560, 18, 3, 12 },
	.cut = { F_PEAK, 560, -12, 3, 12 },
	.attack_ms = 10, .release_ms = 100, .knee_db = 1, .limit_db = -12,
	.detect_ms = 10, .down = 16,
	.in = { 0, -15, -20, -35, -45, -68 },
	.out = { -10, -15, -20, -35, -45, -68 },
};

struct deq {
	const struct deq_tuning *t;
	struct cascade side, cut;
	/* static curve */
	double cin[DEQ_POINTS], cout[DEQ_POINTS], slope[DEQ_POINTS];
	double kq[DEQ_POINTS], kl[DEQ_POINTS], kc[DEQ_POINTS], hk;
	/* ballistics */
	double one_minus_att, rel, floor;
	int detect;
	/* state */
	int dec_cnt, det_cnt;
	double dec_max, det_hold, det_runmax, held_gain, att;
	double prev, step, gain;
	int ramp;
};

static void deq_setup(struct deq *d, const struct deq_tuning *t, double fs)
{
	double ratio[DEQ_POINTS], inv2k;
	int i;

	d->t = t;
	design_all(&d->side, &t->side, 1, fs);
	design_all(&d->cut, &t->cut, 1, fs);
	for (i = 0; i < DEQ_POINTS; i++) {
		d->cin[i] = f32(t->in[i]);
		d->cout[i] = f32(t->out[i]);
	}
	ratio[0] = 1000.0;
	for (i = 1; i < DEQ_POINTS; i++) {
		if (d->cout[i - 1] == d->cout[i])
			ratio[i] = 1000.0;
		else
			ratio[i] = (d->cin[i - 1] - d->cin[i]) /
				   (d->cout[i - 1] - d->cout[i]);
		d->slope[i] = 1.0 / ratio[i];
	}
	d->hk = f32(t->knee_db) * 0.5;
	inv2k = 1.0 / f32(2.0 * f32(t->knee_db));
	for (i = 0; i < DEQ_POINTS - 1; i++) {
		double sp = 1.0 / ratio[i], sn = 1.0 / ratio[i + 1];

		d->kq[i] = inv2k * (sp - sn);
		d->kl[i] = sn;
		d->kc[i] = d->cout[i] - d->hk * sn;
	}
	d->one_minus_att = 1.0 - exp(-4.0 / (t->attack_ms / 1000.0 * fs / t->down));
	d->rel = 13.5 / (t->release_ms / 1000.0 * fs / t->down);
	d->detect = (int)floor(fs * (t->detect_ms / 1000.0) / t->down + 0.5);
	d->floor = pow(10.0, t->limit_db / 20.0);

	d->dec_cnt = t->down - 1;
	d->dec_max = 0.0;
	d->det_cnt = 1;
	d->det_hold = 0.0;
	d->det_runmax = 0.0;
	d->held_gain = 0.0;
	d->att = 0.0;
	d->prev = 1.0;
	d->gain = 1.0;
	d->step = 0.0;
	d->ramp = 0;
}

/* Static curve: level in dB to gain in dB. */
static double deq_curve(const struct deq *d, double x)
{
	double y, t;
	int j = 0, k;

	for (k = 1; k < DEQ_POINTS; k++)
		if (x > d->cin[k]) {
			j = k;
			break;
		}
	if (j == 0)
		return 0.0;
	if (x > d->cin[j] + d->hk) {
		if (x > d->cin[j - 1] - d->hk) {
			if (j == 1) {
				y = d->cout[1] + d->slope[1] * (x - d->cin[1]);
			} else {
				t = x + d->hk - d->cin[j - 1];
				y = t * t * d->kq[j - 1] + d->kl[j - 1] * t +
				    d->kc[j - 1];
			}
		} else {
			y = d->cout[j] + d->slope[j] * (x - d->cin[j]);
		}
	} else if (j == DEQ_POINTS - 1) {
		y = d->cout[j] + d->slope[j] * (x - d->cin[j]);
	} else {
		t = x - d->cin[j] + d->hk;
		y = t * t * d->kq[j] + d->kl[j] * t + d->kc[j];
	}
	return y - x;
}

/* One decimated level: returns the new linear gain target. */
static double deq_level(struct deq *d, double v)
{
	/* a level of 0 reads as one least significant bit of the stock format */
	const double lsb = 1.0 / 16777216.0;
	double g = d->held_gain, tgt;

	if (d->detect > d->det_cnt) {
		if (v > d->det_runmax)
			d->det_runmax = v;
		d->det_cnt++;
	} else {
		d->det_cnt = 1;
		d->det_hold = d->det_runmax > lsb ? d->det_runmax : lsb;
		g = deq_curve(d, 20.0 * log10(d->det_hold));
		d->det_runmax = 0.0;
	}
	if (v > d->det_hold) {
		d->det_hold = v > lsb ? v : lsb;
		g = deq_curve(d, 20.0 * log10(d->det_hold));
	}
	d->held_gain = g;

	/* ballistics on the attenuation in dB */
	tgt = -g;
	if (tgt > d->att) {
		d->att += d->one_minus_att * (tgt - d->att);
		if (d->att > tgt)
			d->att = tgt;
	} else {
		d->att -= d->rel;
		if (d->att < tgt)
			d->att = tgt;
	}
	g = pow(10.0, -d->att / 20.0);
	if (g < d->floor)
		g = d->floor;
	else if (g > 1.0)
		g = 1.0;
	return g;
}

static void deq_run(struct deq *d, double *x, int n)
{
	double sc[BLOCK], cut[BLOCK];
	int i;

	memcpy(sc, x, n * sizeof(*x));
	cascade_run(&d->side, sc, n);
	memcpy(cut, x, n * sizeof(*x));
	cascade_run(&d->cut, cut, n);

	for (i = 0; i < n; i++) {
		double v = fabs(sc[i]), w;

		if (v > d->dec_max)
			d->dec_max = v;
		if (++d->dec_cnt == d->t->down) {
			double target = deq_level(d, d->dec_max);

			d->dec_cnt = 0;
			d->dec_max = 0.0;
			d->prev = d->gain;
			d->step = (target - d->prev) / d->t->down;
			d->ramp = 0;
		}
		if (d->ramp < d->t->down)
			d->gain = d->prev + d->step * ++d->ramp;
		w = (d->gain - d->floor) / (1.0 - d->floor);
		x[i] = cut[i] + w * (x[i] - cut[i]);
	}
}

/* ------------------------------------------------------------------ */
/* Speaker protection                                                   */

/*
 * The stock protection works from the audio alone, with fixed speaker
 * models from the tuning. Full scale is 9 V peak at the speaker (scale
 * gain 0.9). In order:
 *
 * - a dynamic 750 Hz low shelf, down to -6 dB, driven by the modelled
 *   cone excursion (main speakers; on the high speakers its ratio is 1
 *   and only its 2 ms delay remains);
 * - a pre-limiter without lookahead, 2:1 (2.5:1 on slot 5) from 0 dBFS
 *   with a 5 dB knee;
 * - a lookahead limiter on the peak voltage (8.5 V main, 8 V high) and,
 *   on the main speakers, on the modelled excursion (0.45 mm);
 * - on the main speakers, a thermal model of the voice coil that turns
 *   the speaker down before the coil passes 95 C.
 */
#define FULL_SCALE_V	9.0	/* 10 V times the scale gain 0.9 */
#define XMAX_MM		0.45
#define MODEL_GAIN	0.009229
#define PROT_DELAY_MAX	480

/* Excursion model: resonance (Q25 in the tuning) and a 25.6 Hz high pass. */
static const double model_res[5] = { 3.45913, 0.465127, 0.604556, 1.75901, -0.839549 };
static const double model_hp[5] = { 1.00164, -1.98106, 0.979685, 1.98106, -0.981326 };

static void set_model(struct biquad *b, const double *c)
{
	/* the tuning stores b0, b1, b2 and the negated a1, a2 */
	set_coeffs(b, f32(c[0]), f32(c[1]), f32(c[2]), -f32(c[3]), -f32(c[4]));
}

struct delay {
	double buf[PROT_DELAY_MAX];
	int len, pos;
};

static void delay_setup(struct delay *d, int len)
{
	memset(d, 0, sizeof(*d));
	d->len = len > PROT_DELAY_MAX ? PROT_DELAY_MAX : len;
}

static void delay_run(struct delay *d, double *x, int n)
{
	int i;

	for (i = 0; i < n && d->len; i++) {
		double y = d->buf[d->pos];

		d->buf[d->pos] = x[i];
		x[i] = y;
		if (++d->pos == d->len)
			d->pos = 0;
	}
}

/* Keeps every down-th sample; the phase carries across blocks. */
struct decim {
	int down, phase;
};

static int decim_run(struct decim *d, const double *x, int n, double *out)
{
	int skip = 0, m = 0, i;

	if (d->phase) {
		skip = d->down - d->phase;
		if (n < skip) {
			d->phase += n;
			return 0;
		}
	}
	for (i = skip; i < n; i += d->down)
		out[m++] = x[i];
	d->phase = (n - skip) & (d->down - 1);
	return m;
}

/* Linear ramps from the previous gain to each new one over down samples. */
struct upsample {
	int down;
	double last;
};

static void upsample_run(struct upsample *u, const double *v, int m, double *g)
{
	double prev = u->last;
	int i, k;

	for (i = 0; i < m; i++) {
		double step = (v[i] - prev) / u->down;

		for (k = 1; k <= u->down; k++)
			g[i * u->down + k - 1] = prev + k * step;
		prev = v[i];
	}
	if (m)
		u->last = v[m - 1];
}

static double level_db(double v)
{
	const double lsb = 1.0 / 16777216.0;

	return 20.0 * log10(v > lsb ? v : lsb);
}

/* Peak hold, limiter curve and ballistics of the voltage and excursion limiters. */
struct peak_gc {
	double thr, kh, inv_w, one_minus_att, bias, rel;
	int hold_n;
	double hold, runmax, saved, s;
	int cnt;
};

static void peak_gc_setup(struct peak_gc *p, double thr, double knee_db,
			  int hold_n, double na, double nr)
{
	double a = exp(-4.0 / na);

	memset(p, 0, sizeof(*p));
	p->thr = thr;
	p->kh = f32(knee_db) * 0.5;
	p->inv_w = 1.0 / (2.0 * f32(knee_db));
	p->hold_n = hold_n;
	p->one_minus_att = 1.0 - a;
	p->bias = 0.2 * (1.0 - a);
	p->rel = 13.5 / nr;
}

static double peak_gc_curve(const struct peak_gc *p, double L)
{
	double d = L - p->thr;

	if (fabs(d) < p->kh)
		return -(d + p->kh) * (d + p->kh) * p->inv_w;
	return d > 0 ? -d : 0.0;
}

static void peak_gc_run(struct peak_gc *p, const double *lev, int m, double *out)
{
	const double lsb = 1.0 / 16777216.0;
	double prev = p->saved;
	int i;

	for (i = 0; i < m; i++) {
		double x = lev[i], o, A, s;

		if (p->hold_n > p->cnt) {
			if (x > p->runmax)
				p->runmax = x;
			p->cnt++;
			o = prev;
			if (x > p->hold) {
				p->hold = x > lsb ? x : lsb;
				o = p->saved = peak_gc_curve(p, level_db(p->hold));
			}
		} else {
			p->cnt = 1;
			p->hold = p->runmax > lsb ? p->runmax : lsb;
			o = p->saved = peak_gc_curve(p, level_db(p->hold));
			p->runmax = 0.0;
			if (x > p->hold) {
				p->hold = x > lsb ? x : lsb;
				o = p->saved = peak_gc_curve(p, level_db(p->hold));
			}
		}
		prev = o;

		A = -o;
		s = p->s;
		if (s < A) {
			s = p->bias + s + p->one_minus_att * (A - s);
			if (s > A)
				s = A;
		} else {
			s -= p->rel;
			if (s < A)
				s = A;
		}
		p->s = s;
		out[i] = -s;
	}
}

/* Voltage limiter and, on the main speakers, the excursion limiter. */
struct vlim {
	int excursion;
	struct delay delay;
	struct decim vdec, xdec;
	struct peak_gc vgc, xgc;
	struct biquad aa[2], res, hp;
	struct cascade model_eq;
	struct upsample up;
	struct biquad smooth;
};

static void vlim_setup(struct vlim *v, double vmax, int excursion, int odd,
		       double fs)
{
	static const struct fspec lp4k = { F_LPF, 4000, 0, 0.707, 12 };
	static const struct fspec lp1k = { F_LPF, 1000, 0, 0.707, 12 };
	const struct fspec meq[] = {
		{ F_LSHELF, 140, -1.5, 0.707, 12 },
		{ F_PEAK, 700, 0.5, 3.5, 12 },
	};
	const int down = 4;
	double la = 10.0, na, nr;
	int hold = (int)floor(fs * la / 1000.0 / down + 0.5);
	struct cascade c;

	memset(v, 0, sizeof(*v));
	v->excursion = excursion;
	delay_setup(&v->delay, (int)floor(la * fs / 1000.0 + 0.5));
	na = la * 0.5 / 1000.0 * fs / down;
	nr = 20.0 / 1000.0 * fs / down;
	peak_gc_setup(&v->vgc, 20.0 * log10(f32(vmax) / FULL_SCALE_V), 0.1,
		      hold, na, nr);
	v->vdec.down = down;
	v->vdec.phase = down - 1;
	if (excursion) {
		peak_gc_setup(&v->xgc,
			      20.0 * log10(f32(XMAX_MM) / f32(0.9)), 0.1,
			      hold, na, nr);
		v->xdec.down = down;
		design_all(&c, &lp4k, 1, fs);
		v->aa[0] = v->aa[1] = c.s[0];
		set_model(&v->res, model_res);
		set_model(&v->hp, model_hp);
		design_all(&v->model_eq, meq, odd ? 2 : 1, fs / down);
	}
	v->up.down = down;
	v->up.last = 1.0;
	design_all(&c, &lp1k, 1, fs);
	v->smooth = c.s[0];
}

static void vlim_run(struct vlim *v, double *x, int n)
{
	double a[BLOCK], b[BLOCK], d[BLOCK], ga[BLOCK], gb[BLOCK], g[BLOCK];
	int i, m;

	for (i = 0; i < n; i++)
		a[i] = b[i] = x[i];
	delay_run(&v->delay, x, n);

	for (i = 0; i < n; i++)
		a[i] = fabs(a[i]);
	m = decim_run(&v->vdec, a, n, d);
	peak_gc_run(&v->vgc, d, m, ga);

	if (v->excursion) {
		for (i = 0; i < n; i++)
			b[i] = biquad_run(&v->aa[0], b[i]);
		for (i = 0; i < n; i++)
			b[i] = biquad_run(&v->aa[1], b[i]);
		m = decim_run(&v->xdec, b, n, d);
		for (i = 0; i < m; i++) {
			double e = d[i] * MODEL_GAIN;

			e = biquad_run(&v->res, e);
			e = biquad_run(&v->hp, e);
			d[i] = e;
		}
		cascade_run(&v->model_eq, d, m);
		for (i = 0; i < m; i++)
			d[i] = fabs(d[i]);
		peak_gc_run(&v->xgc, d, m, gb);
		for (i = 0; i < m; i++)
			if (gb[i] < ga[i])
				ga[i] = gb[i];
	}
	for (i = 0; i < m; i++)
		ga[i] = pow(10.0, ga[i] / 20.0);
	upsample_run(&v->up, ga, m, g);
	for (i = 0; i < n; i++)
		x[i] *= biquad_run(&v->smooth, g[i]);
}

/* Excursion driven dynamic low shelf. */
struct spc {
	struct delay delay;
	struct cascade lp;
	struct decim dec;
	struct biquad res, hp, shelf;
	struct upsample up;
	double thr, kh, one_minus_inv_r, k4, a, r, range, floor;
	int hold_n, cnt;
	double held, run, s;
};

static void spc_setup(struct spc *p, double offset_db, double ratio,
		      double att_ms, double rel_ms, double range_db, double fs)
{
	static const struct fspec lp = { F_LPF, 4000, 0, 0.707, 24 };
	const struct fspec shelf = { F_LSHELF, 750, range_db, 0.8, 12 };
	const int down = 4;
	const double knee = 6.0;
	struct cascade c;

	memset(p, 0, sizeof(*p));
	delay_setup(&p->delay, (int)floor(2.0 * fs / 1000.0 + 0.5));
	design_all(&p->lp, &lp, 1, fs);
	p->dec.down = down;
	set_model(&p->res, model_res);
	set_model(&p->hp, model_hp);
	design_all(&c, &shelf, 1, fs);
	p->shelf = c.s[0];
	p->up.down = down;
	p->up.last = 1.0;
	p->thr = 20.0 * log10(f32(XMAX_MM) / f32(0.9)) + f32(offset_db);
	p->kh = knee / 2;
	p->one_minus_inv_r = 1.0 - 1.0 / ratio;
	p->k4 = (1.0 / ratio - 1.0) / (2.0 * knee);
	p->hold_n = (int)floor(fs * 10.0 / 1000.0 / down + 0.5);
	p->cnt = 1;
	p->a = exp(-4.0 / (att_ms / 1000.0 * fs / down));
	p->r = exp(-4.0 / (rel_ms / 1000.0 * fs / down));
	p->range = range_db;
	p->floor = pow(10.0, range_db / 20.0);
}

static double spc_curve(const struct spc *p, double L)
{
	double d;

	if (L < p->thr - p->kh)
		return 0.0;
	if (L > p->thr + p->kh)
		return (p->thr - L) * p->one_minus_inv_r;
	d = L - (p->thr - p->kh);
	return d * d * p->k4;
}

static void spc_run(struct spc *p, double *x, int n)
{
	double sc[BLOCK], d[BLOCK], gl[BLOCK], g[BLOCK];
	int i, m;

	memcpy(sc, x, n * sizeof(*x));
	delay_run(&p->delay, x, n);
	cascade_run(&p->lp, sc, n);
	m = decim_run(&p->dec, sc, n, d);
	for (i = 0; i < m; i++) {
		double e = d[i] * MODEL_GAIN, gi, s;
		int c;

		e = biquad_run(&p->res, e);
		e = biquad_run(&p->hp, e);
		gi = spc_curve(p, level_db(fabs(e) > 17.0 / 16777216.0 ?
					   fabs(e) : 17.0 / 16777216.0));

		/* minimum hold */
		c = p->cnt++;
		if (c % p->hold_n == 0) {
			p->cnt = 1;
			p->held = p->run;
			p->run = 0.0;
		} else if (gi < p->run) {
			p->run = gi;
		}
		if (gi < p->held)
			p->held = gi;

		/* attack and release */
		s = p->s;
		if (p->held < s) {
			double y = p->held + (s - p->held) * p->a;

			s = y > p->held ? y : p->held;
		} else {
			double y = p->held + (s - p->held) * p->r;

			s = y < p->held ? y : p->held;
		}
		p->s = s;
		gl[i] = pow(10.0, (s > p->range ? s : p->range) / 20.0);
	}
	upsample_run(&p->up, gl, m, g);
	for (i = 0; i < n; i++) {
		double yb = biquad_run(&p->shelf, x[i]);
		double w = (g[i] - p->floor) / (1.0 - p->floor);

		x[i] = yb + w * (x[i] - yb);
	}
}

/* Pre-limiter, without lookahead. */
struct prelim {
	struct decim dec;
	struct upsample up;
	struct biquad smooth;
	double thr, kh, inv_w, slope, a, r, range;
	int hold_n, cnt;
	double held, run, prev, s;
};

static void prelim_setup(struct prelim *p, double ratio, double range_db,
			 double fs)
{
	static const struct fspec lp1k = { F_LPF, 1000, 0, 0.707, 12 };
	const int down = 8;
	const double knee = 5.0;
	struct cascade c;

	memset(p, 0, sizeof(*p));
	p->dec.down = down;
	p->dec.phase = down - 1;
	p->up.down = down;
	p->up.last = 1.0;
	design_all(&c, &lp1k, 1, fs);
	p->smooth = c.s[0];
	p->thr = 0.0;
	p->kh = knee / 2;
	p->inv_w = 1.0 / (2 * knee);
	p->slope = 1.0 / ratio - 1.0;
	p->hold_n = (int)floor(fs * 11.0 / 1000.0 / down + 0.5);
	p->cnt = 1;
	p->a = exp(-4.0 / (50.0 / 1000.0 * fs / down));
	p->r = 13.5 / (650.0 / 1000.0 * fs / down);
	p->range = range_db;
}

static double prelim_curve(const struct prelim *p, double L)
{
	double d = L - p->thr, t;

	if (fabs(d) < p->kh)
		t = (d + p->kh) * (d + p->kh) * p->inv_w;
	else
		t = d > 0 ? d : 0.0;
	return p->slope * t;
}

static void prelim_run(struct prelim *p, double *x, int n)
{
	const double lsb = 1.0 / 16777216.0;
	double a[BLOCK], d[BLOCK], gl[BLOCK], g[BLOCK];
	int i, m;

	for (i = 0; i < n; i++)
		a[i] = fabs(x[i]);
	m = decim_run(&p->dec, a, n, d);
	for (i = 0; i < m; i++) {
		double v = d[i], o, s;

		if (p->cnt < p->hold_n) {
			if (v > p->run)
				p->run = v;
			p->cnt++;
			o = p->prev;
		} else {
			p->cnt = 1;
			p->held = p->run > lsb ? p->run : lsb;
			o = p->prev = prelim_curve(p, level_db(p->held));
			p->run = 0.0;
		}
		if (p->held < v) {
			p->held = v > lsb ? v : lsb;
			o = p->prev = prelim_curve(p, level_db(p->held));
		}

		s = p->s;
		if (o < s) {
			double y = o + (s - o) * p->a;

			s = y > o ? y : o;
		} else {
			s = s + p->r < o ? s + p->r : o;
		}
		p->s = s;
		gl[i] = pow(10.0, (s > p->range ? s : p->range) / 20.0);
	}
	upsample_run(&p->up, gl, m, g);
	for (i = 0; i < n; i++)
		x[i] *= biquad_run(&p->smooth, g[i]);
}

/*
 * Thermal model of a main speaker's voice coil, fed by the power of the
 * signal (through the tuning's power model equalizer) into the speaker's
 * calibrated resistance. Above a coil rise of 40 K it steers the coil to
 * 95 C, down to -20 dB.
 */
#define TPC_DS	64

struct tpc {
	struct cascade eq;
	double a1, a2, R1, R2, c, A, Rl;
	double re0, re, T1, T2, Ps, g, tgt, acc, gprev;
	int cnt, nblk, rpos;
	double ramp[TPC_DS];
};

static void tpc_setup(struct tpc *t, double re0, double fs)
{
	static const struct fspec eqf[] = {
		{ F_PEAK, 400, -5.11, 1.0, 12 },
		{ F_PEAK, 600, -1.14, 2.01, 12 },
		{ F_HSHELF, 12600, -1.38, 0.707, 12 },
		{ F_LSHELF, 4200, 0.3, 0.707, 12 },
	};
	double dt = TPC_DS / fs;
	int i;

	memset(t, 0, sizeof(*t));
	design_all(&t->eq, eqf, 4, fs);
	t->R1 = 37.5025;
	t->R2 = 19.5949;
	t->a1 = exp(-dt / (0.10141 * t->R1));
	t->a2 = exp(-dt / (1.68817 * t->R2));
	t->c = exp(-dt / (0.10141 * t->R1 * 0.3));
	t->A = exp(-4.0 / (800.0 * fs / TPC_DS / 1000.0));
	t->Rl = exp(-4.0 / (1000.0 * fs / TPC_DS / 1000.0));
	t->re0 = t->re = re0;
	t->g = t->tgt = t->gprev = 1.0;
	for (i = 0; i < TPC_DS; i++)
		t->ramp[i] = 1.0;
	t->rpos = TPC_DS;
}

static void tpc_block(struct tpc *t)
{
	const double alpha = 0.00393, amb = 25.0, tlim = 95.0, margin = 30.0;
	double P = t->acc / TPC_DS * FULL_SCALE_V * FULL_SCALE_V / t->re;
	double ps, rise, D = tlim - amb, target;
	int i;

	t->acc = 0.0;
	t->Ps += (P - t->Ps) / 128.0;
	ps = t->Ps > 0.001 ? t->Ps : 0.001;
	t->T1 = t->a1 * t->T1 + t->R1 * (1 - t->a1) * t->g * t->g * P;
	t->T2 = t->a2 * t->T2 + t->R2 * (1 - t->a2) * t->g * t->g * P;
	rise = t->T1 + t->T2;
	if (++t->nblk % 64 == 0)
		t->re = t->re0 * (1 + alpha * rise);
	if (rise < D - margin) {
		target = 1.0;
	} else {
		double ts = D + (rise - D) * t->c;
		double pa = (ts - (t->a1 * t->T1 + t->a2 * t->T2)) /
			    (t->R1 * (1 - t->a1) + t->R2 * (1 - t->a2));

		if (pa <= 0)
			target = 0.1;
		else {
			target = sqrt(pa / ps);
			target = target > 1.0 ? 1.0 : target < 0.1 ? 0.1 : target;
		}
	}
	if (target < t->g) {
		t->tgt = target;
		t->g += (target - t->g) * (1 - t->A);
	} else {
		if (rise <= D)
			t->tgt -= (t->tgt - target) / 256.0;
		t->g += (t->tgt - t->g) * (1 - t->Rl);
	}
	for (i = 0; i < TPC_DS; i++)
		t->ramp[i] = t->gprev + (t->g - t->gprev) * (i + 1) / TPC_DS;
	t->rpos = 0;
	t->gprev = t->g;
}

static void tpc_run(struct tpc *t, double *x, int n)
{
	double v[BLOCK];
	int i;

	memcpy(v, x, n * sizeof(*x));
	cascade_run(&t->eq, v, n);
	for (i = 0; i < n; i++) {
		double g = t->rpos < TPC_DS ? t->ramp[t->rpos++] : t->gprev;

		t->acc += v[i] * v[i];
		x[i] *= g;
		if (++t->cnt == TPC_DS) {
			t->cnt = 0;
			tpc_block(t);
		}
	}
}

struct protect {
	struct spc spc;
	struct prelim prelim;
	struct vlim vlim;
	struct tpc tpc;
	int thermal;
};

static void protect_setup(struct protect *p, int slot, double fs)
{
	/* calibrated coil resistance per main speaker, ohm */
	static const double re0[4] = { 7.00, 6.92, 6.84, 6.92 };

	if (slot_tuning[slot].role == MAIN) {
		spc_setup(&p->spc, slot < 2 ? -0.5 : -1.0, 6.0, 1.0, 80.0, -6.0,
			  fs);
		prelim_setup(&p->prelim, 2.0, -10.0, fs);
		vlim_setup(&p->vlim, 8.5, 1, slot & 1, fs);
		tpc_setup(&p->tpc, re0[slot], fs);
		p->thermal = 1;
	} else {
		spc_setup(&p->spc, 0.0, 1.0, 10.0, 100.0,
			  slot == 5 ? -12.0 : -6.0, fs);
		prelim_setup(&p->prelim, slot == 5 ? 2.5 : 2.0,
			     slot == 5 ? -12.0 : -10.0, fs);
		vlim_setup(&p->vlim, 8.0, 0, 0, fs);
		p->thermal = 0;
	}
}

static void protect_run(struct protect *p, double *x, int n)
{
	spc_run(&p->spc, x, n);
	prelim_run(&p->prelim, x, n);
	vlim_run(&p->vlim, x, n);
	if (p->thermal)
		tpc_run(&p->tpc, x, n);
}

/* ------------------------------------------------------------------ */
/* Plugin                                                               */

enum {
	PORT_IN_L,
	PORT_IN_R,
	PORT_OUT0,
	PORT_COUNT = PORT_OUT0 + SLOTS,
};

struct speaker {
	double fs;
	const LADSPA_Data *in[2];
	LADSPA_Data *out[SLOTS];

	struct cascade abe_mix, abe_pre, abe_post;
	struct cascade drum[2], eq[2];
	struct limiter lim[2];
	struct cascade slot_eq[SLOTS];
	double slot_gain[SLOTS];
	struct deq deq[SLOTS];
	struct protect prot[SLOTS];

	/* the stock code works in blocks of 48 samples */
	float fifo_in[2][BLOCK], fifo_out[SLOTS][BLOCK];
	int fill;
};

static void setup(struct speaker *s)
{
	int c, k;

	design_all(&s->abe_mix, abe_mix, 2, s->fs);
	design_all(&s->abe_pre, abe_pre, 1, s->fs);
	design_all(&s->abe_post, abe_post, 3, s->fs);
	for (c = 0; c < 2; c++) {
		design_all(&s->drum[c], drum, 6, s->fs);
		design_all(&s->eq[c], eq, 4, s->fs);
		lim_setup(&s->lim[c], &fx_lim, s->fs);
	}
	for (k = 0; k < SLOTS; k++) {
		design_all(&s->slot_eq[k], slot_tuning[k].f, slot_tuning[k].nf,
			   s->fs);
		s->slot_gain[k] = pow(10.0, slot_tuning[k].gain_db / 20.0);
		if (slot_tuning[k].role == MAIN)
			deq_setup(&s->deq[k], &main_deq, s->fs);
		if (slot_tuning[k].role != UNUSED)
			protect_setup(&s->prot[k], k, s->fs);
	}
	memset(s->fifo_in, 0, sizeof(s->fifo_in));
	memset(s->fifo_out, 0, sizeof(s->fifo_out));
	s->fill = 0;
}

static LADSPA_Handle instantiate(const LADSPA_Descriptor *d,
				 unsigned long rate)
{
	struct speaker *s = calloc(1, sizeof(*s));

	if (!s)
		return NULL;
	s->fs = rate;
	setup(s);
	return s;
}

static void connect_port(LADSPA_Handle h, unsigned long port,
			 LADSPA_Data *data)
{
	struct speaker *s = h;

	if (port <= PORT_IN_R)
		s->in[port] = data;
	else if (port < PORT_COUNT)
		s->out[port - PORT_OUT0] = data;
}

static void activate(LADSPA_Handle h)
{
	struct speaker *s = h;

	setup(s);
}

static double clamp1(double x)
{
	return x > 1.0 ? 1.0 : x < -1.0 ? -1.0 : x;
}

/* One stock block: fifo_in to fifo_out. */
static void process_block(struct speaker *s)
{
	const int n = BLOCK;
	double l[BLOCK], r[BLOCK], m[BLOCK], x[BLOCK];
	int i, k;

	/*
	 * The stock path carries the stream in fixed point, which cannot
	 * exceed full scale.
	 */
	for (i = 0; i < n; i++) {
		double a = clamp1(s->fifo_in[0][i]);
		double b = clamp1(s->fifo_in[1][i]);

		l[i] = MIX_DIRECT * a + MIX_CROSS * b;
		r[i] = MIX_CROSS * a + MIX_DIRECT * b;
	}

	/* Bass enhancer. */
	for (i = 0; i < n; i++)
		m[i] = ABE_MIX_IN * (l[i] + r[i]);
	cascade_run(&s->abe_mix, m, n);
	cascade_run(&s->abe_pre, m, n);
	for (i = 0; i < n; i++)
		m[i] += m[i] * fabs(m[i]) * (ABE_KB + ABE_KA * m[i]);
	cascade_run(&s->abe_post, m, n);
	for (i = 0; i < n; i++) {
		l[i] += m[i];
		r[i] += m[i];
	}

	cascade_run(&s->drum[0], l, n);
	cascade_run(&s->drum[1], r, n);
	cascade_run(&s->eq[0], l, n);
	cascade_run(&s->eq[1], r, n);
	lim_run(&s->lim[0], l, n);
	lim_run(&s->lim[1], r, n);

	/* Device mixer: left to the even slots, right to the odd ones. */
	for (k = 0; k < SLOTS; k++) {
		if (slot_tuning[k].role == UNUSED) {
			memset(s->fifo_out[k], 0, sizeof(s->fifo_out[k]));
			continue;
		}
		memcpy(x, k & 1 ? r : l, n * sizeof(*x));
		cascade_run(&s->slot_eq[k], x, n);
		for (i = 0; i < n; i++)
			x[i] *= s->slot_gain[k];
		if (slot_tuning[k].role == MAIN)
			deq_run(&s->deq[k], x, n);
		protect_run(&s->prot[k], x, n);
		for (i = 0; i < n; i++)
			s->fifo_out[k][i] = x[i];
	}
}

/*
 * Samples go through a block FIFO, so the stock block processing always
 * sees whole blocks, whatever the host's buffer size: one block of latency.
 */
static void run(LADSPA_Handle h, unsigned long count)
{
	struct speaker *s = h;
	unsigned long i;
	int k;

	for (i = 0; i < count; i++) {
		s->fifo_in[0][s->fill] = s->in[0][i];
		s->fifo_in[1][s->fill] = s->in[1][i];
		for (k = 0; k < SLOTS; k++)
			if (s->out[k])
				s->out[k][i] = s->fifo_out[k][s->fill];
		if (++s->fill == BLOCK) {
			s->fill = 0;
			process_block(s);
		}
	}
}

static void cleanup(LADSPA_Handle h)
{
	free(h);
}

static const LADSPA_PortDescriptor port_desc[PORT_COUNT] = {
	[PORT_IN_L] = LADSPA_PORT_INPUT | LADSPA_PORT_AUDIO,
	[PORT_IN_R] = LADSPA_PORT_INPUT | LADSPA_PORT_AUDIO,
	[PORT_OUT0 ... PORT_COUNT - 1] = LADSPA_PORT_OUTPUT | LADSPA_PORT_AUDIO,
};

static const char *const port_names[PORT_COUNT] = {
	"In L", "In R",
	"Out 0", "Out 1", "Out 2", "Out 3",
	"Out 4", "Out 5", "Out 6", "Out 7",
};

static const LADSPA_PortRangeHint port_hints[PORT_COUNT];

static const LADSPA_Descriptor descriptor = {
	.UniqueID = 0x45726801,
	.Label = "speaker",
	.Properties = LADSPA_PROPERTY_HARD_RT_CAPABLE,
	.Name = "OnePlus Pad 3 speaker processing",
	.Maker = "erhai",
	.Copyright = "GPL-2.0-only",
	.PortCount = PORT_COUNT,
	.PortDescriptors = port_desc,
	.PortNames = port_names,
	.PortRangeHints = port_hints,
	.instantiate = instantiate,
	.connect_port = connect_port,
	.activate = activate,
	.run = run,
	.cleanup = cleanup,
};

const LADSPA_Descriptor *ladspa_descriptor(unsigned long index)
{
	return index == 0 ? &descriptor : NULL;
}
