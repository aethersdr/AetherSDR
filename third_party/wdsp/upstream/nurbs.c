/*  nurbs.c

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2026 Warren Pratt, NR0V

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA.

The author can be reached by email at

warren@pratt.one

*/


#include "comm.h"
#include <float.h>

static int nurbs_find_span(int n, int p, const double* U, double u)
{
	if (u >= U[n + 1])
		return n;
	int s = p;
	while (s < n && u >= U[s + 1])
		s++;

	return s;
}

static void nurbs_basis_funs(int s, int p, const double* U,
	double u, double* N)
{
	double prev[32] = { 0.0 };
	double curr[32] = { 0.0 };

	prev[0] = 1.0;

	int d, r;
	for (d = 1; d <= p; d++)
	{
		for (r = 0; r <= d; r++) curr[r] = 0.0;
		for (r = 0; r <= d; r++)
		{
			if (r > 0)
			{
				double u_lo = U[s - d + r];
				double u_hi = U[s + r];
				double denom = u_hi - u_lo;
				double alpha = (denom > 1e-300) ? (u - u_lo) / denom : 0.0;
				curr[r] += alpha * prev[r - 1];
			}
			if (r < d)
			{
				double u_lo = U[s - d + r + 1];
				double u_hi = U[s + r + 1];
				double denom = u_hi - u_lo;
				double beta = (denom > 1e-300) ? (u - u_lo) / denom : 0.0;
				curr[r] += (1.0 - beta) * prev[r];
			}
		}
		for (r = 0; r <= d; r++) prev[r] = curr[r];
	}
	for (r = 0; r <= p; r++) N[r] = prev[r];
}

static void NURBSpoint(int n, int p, int r,
	double* U, double* CP, double* W, double u,
	double* x, double* y)
{
	double N[32] = { 0.0 };
	int    s, i;
	s = nurbs_find_span(n, p, U, u);
	nurbs_basis_funs(s, p, U, u, N);
	*x = 0.0;
	*y = 0.0;
	if (r)
	{
		double W_sum = 0.0;
		for (i = 0; i <= p; i++)
			W_sum += N[i] * W[s - p + i];
		if (W_sum < 1e-300) W_sum = 1e-300;

		for (i = 0; i <= p; i++)
		{
			double Ri = N[i] * W[s - p + i] / W_sum;
			*x += Ri * CP[2 * (s - p + i) + 0];
			*y += Ri * CP[2 * (s - p + i) + 1];
		}
	}
	else
	{
		for (i = 0; i <= p; i++)
		{
			*x += N[i] * CP[2 * (s - p + i) + 0];
			*y += N[i] * CP[2 * (s - p + i) + 1];
		}
	}
}


static void Space (int inpoints, int outpoints, double* Xin, double* Yin, double* Xout, double* Yout)
{
	double Xrange = Xin[inpoints - 1] - Xin[0];
	if (Xrange < 1e-300) 
	{
		for (int k = 0; k < outpoints; k++) { Xout[k] = Xin[0]; Yout[k] = Yin[0]; }
		return;
	}
	double out_delta = Xrange / (double)(outpoints - 1);
	double Xout_value = Xin[0] + out_delta;
	double in_frac = 0.0;
	int i = 1, j = 1;
	Xout[0] = Xin[0];
	Yout[0] = Yin[0];
	while (j < outpoints)
	{
		if (i >= inpoints)
		{
			Xout[j] = Xin[inpoints - 1];
			Yout[j] = Yin[inpoints - 1];
			j++;
			continue;
		}
		if (Xout_value <= Xin[i])
		{
			in_frac = (Xout_value - Xin[i - 1]) / (Xin[i] - Xin[i - 1]);
			Xout[j] = Xout_value;
			Yout[j] = Yin[i - 1] + in_frac * (Yin[i] - Yin[i - 1]);
			Xout_value += out_delta;
			if (Xout_value > Xin[inpoints - 1]) Xout_value = Xin[inpoints - 1];
			j++;
		}
		else 
			i++;
	}
}

static void Ucalc (int n, int p, int umethod, double* U, double* CP)
{
	int m = n + p + 1;
	int total_knots = m + 1;
	int unique_knots = total_knots - 2 * p;
	int i = 0, j = 0;
	double u = 0.0, udelta = 0.0;
	double x_range = 0.0, frac_urange = 0.0, pos_ptsrange = 0.0, pos_frac = 0.0;
	int pos_floor = 0;
	if (umethod == 0 && !(CP[2 * n + 0] - CP[0] > 0.0))
		umethod = 1;
	switch (umethod)
	{
	case 0:
		i = 0;
		x_range = CP[2 * n + 0] - CP[0];
		while (i <= p)
			U[i++] = 0.0;
		for (i = p + 1, j = 1; i < p + unique_knots - 1; i++, j++)
		{
			frac_urange = (double)j / (double)(unique_knots - 1);
			pos_ptsrange = frac_urange * (double)n;
			pos_floor = (int)pos_ptsrange;
			pos_frac = pos_ptsrange - (double)pos_floor;
			U[i] = ((1.0 - pos_frac) * CP[2 * pos_floor] + pos_frac * CP[2 * pos_floor + 2]
				- CP[0]) / x_range;
		}
		while (i < total_knots)
			U[i++] = 1.0;
		break;
	case 1:
		i = 0;
		udelta = 1.0 / (double)(unique_knots - 1);
		u = udelta;
		while (i <= p)
			U[i++] = 0.0;
		while (i < p + unique_knots - 1)
		{
			U[i++] = u;
			u += udelta;
		}
		while (i < total_knots)
			U[i++] = 1.0;
		break;
	case 2:
	default:
		break;
	}
}

void BuildSpline (int n, int p, int r, int umethod, double* U, double* CP, double* W, 
	int upts, double* Xs, double* Ys, double* Uout, int fpts, double* Xf, double* Yf)
{
	int m;
	double u = 0.0;
	if (n < 0)
	{
		for (int i = 0; i < fpts; i++) { Xf[i] = 0.0; Yf[i] = 0.0; }
		return;
	}
	if (p > n) p = n;
	m = n + p + 1;
	Ucalc(n, p, umethod, U, CP);
	for (int i = 0; i < upts; i++)
	{
		u = ((double)i / (double)(upts - 1)) * (U[m] - U[0]);
		Uout[i] = u;
		NURBSpoint (n, p, r, U, CP, W, u, &Xs[i], &Ys[i]);
	}
	Space (upts, fpts, Xs, Ys, Xf, Yf);
}

static void nurbs_point_d (int n, int p, int r, const double* U, const double* CP, const double* W,
	double u, double* x, double* y, double* xd, double* yd)
{
	double Np[32], Nq[32], tmp[32];
	double ax = 0.0, ay = 0.0, aw = 0.0, dax = 0.0, day = 0.0, daw = 0.0, wi, wj, den, c;
	int s, lo, hi, d, k, i;
	if (u >= U[n + 1]) s = n;
	else
	{
		lo = p; hi = n;
		while (lo < hi)
		{
			int m = (lo + hi + 1) / 2;
			if (u >= U[m]) lo = m; else hi = m - 1;
		}
		s = lo;
	}
	Np[0] = 1.0; Nq[0] = 1.0;
	for (d = 1; d <= p; d++)
	{
		if (d == p) for (k = 0; k < p; k++) Nq[k] = Np[k];
		for (k = 0; k <= d; k++)
		{
			tmp[k] = 0.0;
			if (k > 0)
			{
				den = U[s + k] - U[s - d + k];
				if (den > 1e-300) tmp[k] += (u - U[s - d + k]) / den * Np[k - 1];
			}
			if (k < d)
			{
				den = U[s + k + 1] - U[s - d + k + 1];
				if (den > 1e-300) tmp[k] += (U[s + k + 1] - u) / den * Np[k];
				else              tmp[k] += Np[k];
			}
		}
		for (k = 0; k <= d; k++) Np[k] = tmp[k];
	}
	for (k = 0; k <= p; k++)
	{
		i = s - p + k;
		wi = r ? W[i] : 1.0;
		ax += Np[k] * wi * CP[2 * i + 0];
		ay += Np[k] * wi * CP[2 * i + 1];
		aw += Np[k] * wi;
	}
	for (k = 0; k < p; k++)
	{
		i = s - p + k;
		den = U[i + p + 1] - U[i + 1];
		if (!(den > 1e-300)) continue;
		c = (double)p * Nq[k] / den;
		wi = r ? W[i] : 1.0;  wj = r ? W[i + 1] : 1.0;
		dax += c * (wj * CP[2 * (i + 1) + 0] - wi * CP[2 * i + 0]);
		day += c * (wj * CP[2 * (i + 1) + 1] - wi * CP[2 * i + 1]);
		daw += c * (wj - wi);
	}
	if (aw < 1e-300) aw = 1e-300;
	*x = ax / aw;
	*y = ay / aw;
	*xd = (dax - daw * (*x)) / aw;
	*yd = (day - daw * (*y)) / aw;
}

static void Spline_grid (int n, int p, int r, double* U, double* CP, double* W,
	int upts, double* Xs, double* Ys, double* Uout, int fpts, double x0, double dx, double* Xf, double* Yf)
{
	int i = 1, j, it, have_last = 0;
	double x, ua, ub, u, du, xu, yu, xdu, ydu, f, g, tol;
	double u_last = 0.0, x_last = 0.0, xd_last = 1.0;
	tol = (upts > 0) ? 1.0e-12 * max (fabs (Xs[0]), fabs (Xs[upts - 1])) : 0.0;
	for (j = 0; j < fpts; j++)
	{
		x = x0 + (double)j * dx;
		Xf[j] = x;
		if (upts < 1)                { Yf[j] = 0.0;          continue; }
		if (x <= Xs[0])              { Yf[j] = Ys[0];        continue; }
		if (x >= Xs[upts - 1])       { Yf[j] = Ys[upts - 1]; continue; }
		while (i > 1 && Xs[i - 1] >= x) i--;
		while (i < upts - 1 && Xs[i] < x) i++;
		if (x == Xs[i])              { Yf[j] = Ys[i];        continue; }
		ua = Uout[i - 1];
		ub = Uout[i];
		u = ua + (x - Xs[i - 1]) / (Xs[i] - Xs[i - 1]) * (ub - ua);
		if (have_last)
		{
			g = u_last + (x - x_last) / xd_last;
			if (g > ua && g < ub) u = g;
		}
		for (it = 0; it < 40; it++)
		{
			nurbs_point_d (n, p, r, U, CP, W, u, &xu, &yu, &xdu, &ydu);
			f = xu - x;
			du = (xdu > 0.0) ? -f / xdu : 0.0;
			if (fabs (f) <= tol || fabs (du) <= 1.0e-4 * (Uout[i] - Uout[i - 1])) break;
			if (f < 0.0) ua = u; else ub = u;
			if (xdu > 0.0 && u + du > ua && u + du < ub) u += du;
			else { u = 0.5 * (ua + ub); du = 0.0; }
		}
		Yf[j] = yu + ydu * du;
		if (xdu > 0.0) { have_last = 1; u_last = u + du; x_last = x; xd_last = xdu; }
		else             have_last = 0;
	}
}

void BuildSplineGrid (int n, int p, int r, int umethod, double* U, double* CP, double* W,
	int upts, double* Xs, double* Ys, double* Uout, int fpts, double x0, double dx, double* Xf, double* Yf)
{
	int i, k, m, c, nspan;
	double t, u;
	if (n < 0)
	{
		for (i = 0; i < fpts; i++) { Xf[i] = x0 + (double)i * dx; Yf[i] = 0.0; }
		return;
	}
	if (p > n) p = n;
	Ucalc (n, p, umethod, U, CP);
	if (upts < 1) upts = 0;
	else
	{
		nspan = n - p + 1;
		if (upts - 1 >= nspan)
		{
			for (k = 0, i = 0; k < nspan; k++)
			{
				c = (int)(((long long)(k + 1) * (upts - 1)) / nspan) - (int)(((long long)k * (upts - 1)) / nspan);
				for (m = 0; m < c; m++, i++)
				{
					u = U[p + k] + ((double)m / (double)c) * (U[p + k + 1] - U[p + k]);
					Uout[i] = u;
					NURBSpoint (n, p, r, U, CP, W, u, &Xs[i], &Ys[i]);
				}
			}
		}
		else
		{
			for (i = 0; i < upts - 1; i++)
			{
				t = (double)i / (double)(upts - 1) * (double)nspan;
				k = (int)t;
				if (k > nspan - 1) k = nspan - 1;
				u = U[p + k] + (t - (double)k) * (U[p + k + 1] - U[p + k]);
				Uout[i] = u;
				NURBSpoint (n, p, r, U, CP, W, u, &Xs[i], &Ys[i]);
			}
		}
		Uout[upts - 1] = U[n + 1];
		NURBSpoint (n, p, r, U, CP, W, U[n + 1], &Xs[upts - 1], &Ys[upts - 1]);
	}
	Spline_grid (n, p, r, U, CP, W, upts, Xs, Ys, Uout, fpts, x0, dx, Xf, Yf);
}

int checkSplineInputs(int ncp, int p, int r, int umethod, double* W)
{
	int warning = 0b0000;
	if (p > 0)
	{
		if (p >= ncp)
			warning |= 0b0001;
		if (r != 0)
			for (int i = 0; i < ncp; i++)
				if (W[i] <= 0.0)
					warning |= 0b0010;
		if (umethod < 0 || umethod > 1)
			warning |= 0b0100;
	}
	return warning;
}


int checkSplineWeights (int n, double* W)
{
	int i;
	for (i = 0; i < n; i++)
		if (!(W[i] > 0.0 && W[i] <= DBL_MAX))
			return 1;
	return 0;
}

NURBS create_nurbs (int n, int p, int r, int umethod, int upts,
	int max_cp, int max_deg, int max_upts, int max_fpts)
{
	NURBS a = (NURBS)malloc0 (sizeof(nurbs));
	
	a->n = n;
	a->p = p;
	a->r = r;
	a->umethod = umethod;
	a->upts = upts;
	a->fpts = 0;
	a->max_cp = max_cp;
	a->max_p = max_deg;
	a->max_upts = max_upts;
	a->max_fpts = max_fpts;
	a->max_knots = a->max_cp + a->max_p + 1;

	a->U    = (double*)malloc0 (a->max_knots  * sizeof(double));
	a->CP   = (double*)malloc0 (a->max_cp * 2 * sizeof(double));
	a->W    = (double*)malloc0 (a->max_cp     * sizeof(double));
	a->Xs   = (double*)malloc0 (a->max_upts   * sizeof(double));
	a->Ys   = (double*)malloc0 (a->max_upts   * sizeof(double));
	a->Uout = (double*)malloc0 (a->max_upts   * sizeof(double));
	a->Xf   = (double*)malloc0 (a->max_fpts   * sizeof(double));
	a->Yf   = (double*)malloc0 (a->max_fpts   * sizeof(double));

	for (int i = 0; i < a->max_cp; i++)
		a->W[i] = 1.0;
	return a;
}

void destroy_nurbs (NURBS a)
{
	_aligned_free (a->Yf);
	_aligned_free (a->Xf);
	_aligned_free (a->Uout);
	_aligned_free (a->Ys);
	_aligned_free (a->Xs);
	_aligned_free (a->W);
	_aligned_free (a->CP);
	_aligned_free (a->U);
	_aligned_free (a);
}

