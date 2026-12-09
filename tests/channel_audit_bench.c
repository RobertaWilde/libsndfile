/*
** Copyright (C) 2026 libsndfile contributors
**
** This program is free software; you can redistribute it and/or modify
** it under the terms of the GNU Lesser General Public License as published by
** the Free Software Foundation; either version 2.1 of the License, or
** (at your option) any later version.
**
** This program is distributed in the hope that it will be useful,
** but WITHOUT ANY WARRANTY; without even the implied warranty of
** MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
** GNU Lesser General Public License for more details.
**
** You should have received a copy of the GNU Lesser General Public License
** along with this program; if not, write to the Free Software
** Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA 02111-1307, USA.
*/

#include "channel_audit.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>

#ifndef M_PI
#define M_PI	3.14159265358979323846
#endif

#define BENCH_FRAMES	5000000
#define BENCH_BLOCK_FRAMES	4096
#define BENCH_RUNS	11
#define BENCH_LIMIT	1.05

static double
now_cpu_ms (void)
{	clock_t ticks = clock () ;
	return 1000.0 * (double) ticks / (double) CLOCKS_PER_SEC ;
} /* now_cpu_ms */

static int
generate_fixture (const char *path)
{	SF_INFO info ;
	SNDFILE *sndfile ;
	float *samples ;
	int frame ;

	memset (&info, 0, sizeof (info)) ;
	info.samplerate = 44100 ;
	info.channels = 2 ;
	info.format = SF_FORMAT_WAV | SF_FORMAT_PCM_16 ;

	sndfile = sf_open (path, SFM_WRITE, &info) ;
	if (sndfile == NULL)
	{	fprintf (stderr, "Cannot create benchmark fixture: %s\n", sf_strerror (NULL)) ;
		return -1 ;
		} ;

	samples = malloc ((size_t) BENCH_BLOCK_FRAMES * 2 * sizeof (float)) ;
	if (samples == NULL)
	{	sf_close (sndfile) ;
		return -1 ;
		} ;

	for (frame = 0 ; frame < BENCH_FRAMES ; frame += BENCH_BLOCK_FRAMES)
	{	int count = BENCH_BLOCK_FRAMES ;
		int offset ;

		if (frame + count > BENCH_FRAMES)
			count = BENCH_FRAMES - frame ;

		for (offset = 0 ; offset < count ; offset ++)
		{	double time = (double) (frame + offset) / 44100.0 ;
			double left = 0.25 * sin (2.0 * M_PI * 440.0 * time) +
					0.05 * sin (2.0 * M_PI * 1100.0 * time) ;
			double right = 0.22 * sin (2.0 * M_PI * 660.0 * time) +
					0.04 * sin (2.0 * M_PI * 1760.0 * time) ;

			samples [offset * 2] = (float) left ;
			samples [offset * 2 + 1] = (float) right ;
			} ;

		if (sf_writef_float (sndfile, samples, count) != count)
		{	fprintf (stderr, "Short benchmark fixture write\n") ;
			free (samples) ;
			sf_close (sndfile) ;
			return -1 ;
			} ;
		} ;

	free (samples) ;
	sf_close (sndfile) ;
	return 0 ;
} /* generate_fixture */

static double
read_only_pass (const char *path)
{	SF_INFO info ;
	SNDFILE *sndfile ;
	float buffer [BENCH_BLOCK_FRAMES * 2] ;
	volatile double checksum = 0.0 ;
	double start = now_cpu_ms () ;
	sf_count_t frames_read ;

	memset (&info, 0, sizeof (info)) ;
	sndfile = sf_open (path, SFM_READ, &info) ;
	if (sndfile == NULL)
	{	fprintf (stderr, "Cannot open benchmark fixture: %s\n", sf_strerror (NULL)) ;
		exit (1) ;
		} ;

	while ((frames_read = sf_readf_float (sndfile, buffer, BENCH_BLOCK_FRAMES)) > 0)
	{	checksum += buffer [0] ;
		checksum += buffer [frames_read * info.channels - 1] ;
		} ;

	sf_close (sndfile) ;
	(void) checksum ;
	return now_cpu_ms () - start ;
} /* read_only_pass */

static double
audit_pass (const char *path)
{	CHANNEL_AUDIT_OPTIONS options ;
	CHANNEL_AUDIT_RESULT result ;
	double start = now_cpu_ms () ;
	int rc ;

	channel_audit_options_default (&options) ;
	memset (&result, 0, sizeof (result)) ;
	rc = channel_audit_analyze_file (path, &options, &result) ;
	if (rc != 0 || result.verdict == CHANNEL_AUDIT_ERROR)
	{	fprintf (stderr, "Audit benchmark failed: rc=%d reason=%s\n",
			rc, result.reason) ;
		exit (1) ;
		} ;

	return now_cpu_ms () - start ;
} /* audit_pass */

int
main (int argc, char *argv [])
{	const char *path = argc > 1 ? argv [1] : "channel_audit_bench_fixture.wav" ;
	int generated = 0 ;
	double read_times [BENCH_RUNS] ;
	double audit_times [BENCH_RUNS] ;
	double read_best = 1.0e9 ;
	double audit_best = 1.0e9 ;
	double read_sum = 0.0 ;
	double audit_sum = 0.0 ;
	int run ;

	if (argc <= 1)
	{	if (generate_fixture (path) != 0)
			return 1 ;
		generated = 1 ;
		} ;

	for (run = 0 ; run < BENCH_RUNS ; run ++)
	{	read_times [run] = read_only_pass (path) ;
		audit_times [run] = audit_pass (path) ;

		if (read_times [run] < read_best)
			read_best = read_times [run] ;
		if (audit_times [run] < audit_best)
			audit_best = audit_times [run] ;
		read_sum += read_times [run] ;
		audit_sum += audit_times [run] ;
		} ;

	printf ("channel_audit_bench: runs=%d read_best_ms=%.3f read_mean_ms=%.3f "
		"audit_best_ms=%.3f audit_mean_ms=%.3f ratio_best=%.4f ratio_mean=%.4f "
		"limit=%.2f\n",
		BENCH_RUNS, read_best, read_sum / BENCH_RUNS,
		audit_best, audit_sum / BENCH_RUNS,
		audit_best / read_best, (audit_sum / BENCH_RUNS) / (read_sum / BENCH_RUNS),
		BENCH_LIMIT) ;

	if (generated)
		remove (path) ;

	if (audit_best / read_best > BENCH_LIMIT)
	{	printf ("channel_audit_bench: FAIL overhead ratio exceeds %.2f\n", BENCH_LIMIT) ;
		return 1 ;
		} ;

	puts ("channel_audit_bench: ok") ;
	return 0 ;
} /* main */
