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

#define _POSIX_C_SOURCE 200809L

#include "channel_audit.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <math.h>
#include <unistd.h>

#ifndef M_PI
#define M_PI	3.14159265358979323846
#endif

#define TEST_FRAMES	8192

enum
{	PATTERN_DISTINCT = 0,
	PATTERN_DUAL_MONO = 1,
	PATTERN_SILENT = 2
} ;

static int failure_count = 0 ;

#define CHECK(condition, ...) \
	do { \
		if (!(condition)) \
		{	printf ("    FAIL %s:%d : ", __FILE__, __LINE__) ; \
			printf (__VA_ARGS__) ; \
			printf ("\n") ; \
			failure_count ++ ; \
		} ; \
	} while (0)

static int
write_fixture (const char *path, int format, int pattern, int swap_channels,
			int invert_right, int channels)
{	SF_INFO info ;
	SNDFILE *sndfile ;
	float *samples ;
	int frame ;

	memset (&info, 0, sizeof (info)) ;
	info.samplerate = 44100 ;
	info.channels = channels ;
	info.format = format ;

	sndfile = sf_open (path, SFM_WRITE, &info) ;
	if (sndfile == NULL)
	{	printf ("    skip write %s : %s\n", path, sf_strerror (NULL)) ;
		return -1 ;
		} ;

	samples = malloc ((size_t) TEST_FRAMES * (size_t) channels * sizeof (float)) ;
	if (samples == NULL)
	{	sf_close (sndfile) ;
		return -1 ;
		} ;

	for (frame = 0 ; frame < TEST_FRAMES ; frame ++)
	{	double time = (double) frame / 44100.0 ;
		double left = 0.30 * sin (2.0 * M_PI * 440.0 * time) +
				0.08 * sin (2.0 * M_PI * 1320.0 * time) ;
		double right = 0.24 * sin (2.0 * M_PI * 660.0 * time) +
				0.06 * sin (2.0 * M_PI * 1980.0 * time) ;

		if (pattern == PATTERN_DUAL_MONO)
			right = left ;
		else if (pattern == PATTERN_SILENT)
			left = right = 0.0 ;

		if (invert_right)
			right = -right ;

		if (channels == 1)
			samples [frame] = (float) (0.25 * sin (2.0 * M_PI * 440.0 * time)) ;
		else
		{	if (swap_channels)
			{	double temporary = left ;
				left = right ;
				right = temporary ;
				} ;

			samples [frame * 2] = (float) left ;
			samples [frame * 2 + 1] = (float) right ;
			} ;
		} ;

	if (sf_writef_float (sndfile, samples, TEST_FRAMES) != TEST_FRAMES)
	{	printf ("    short write %s : %s\n", path, sf_strerror (sndfile)) ;
		free (samples) ;
		sf_close (sndfile) ;
		return -1 ;
		} ;

	free (samples) ;
	sf_close (sndfile) ;
	return 0 ;
} /* write_fixture */

static int
audit_path (const char *path, const CHANNEL_AUDIT_OPTIONS *options,
			CHANNEL_AUDIT_RESULT *result)
{	int rc = channel_audit_analyze_file (path, options, result) ;

	if (rc != 0)
		printf ("    audit returned %d for %s\n", rc, path) ;
	return rc ;
} /* audit_path */

static void
test_core_decisions (const char *directory)
{	char reference_path [256] ;
	char order_ok_path [256] ;
	char swapped_path [256] ;
	char swapped_only_path [256] ;
	char polarity_path [256] ;
	char normal_path [256] ;
	char silent_path [256] ;
	char mono_path [256] ;
	CHANNEL_AUDIT_OPTIONS options ;
	CHANNEL_AUDIT_RESULT result ;

	snprintf (reference_path, sizeof (reference_path), "%s/reference.wav", directory) ;
	snprintf (order_ok_path, sizeof (order_ok_path), "%s/order-ok.wav", directory) ;
	snprintf (swapped_path, sizeof (swapped_path), "%s/swapped-reference.wav", directory) ;
	snprintf (swapped_only_path, sizeof (swapped_only_path), "%s/swapped-only.wav", directory) ;
	snprintf (polarity_path, sizeof (polarity_path), "%s/polarity.wav", directory) ;
	snprintf (normal_path, sizeof (normal_path), "%s/normal.wav", directory) ;
	snprintf (silent_path, sizeof (silent_path), "%s/silent.wav", directory) ;
	snprintf (mono_path, sizeof (mono_path), "%s/mono.wav", directory) ;

	CHECK (write_fixture (reference_path, SF_FORMAT_WAV | SF_FORMAT_PCM_16,
			PATTERN_DISTINCT, 0, 0, 2) == 0, "write reference") ;
	CHECK (write_fixture (order_ok_path, SF_FORMAT_WAV | SF_FORMAT_PCM_16,
			PATTERN_DISTINCT, 0, 0, 2) == 0, "write order-ok") ;
	CHECK (write_fixture (swapped_path, SF_FORMAT_WAV | SF_FORMAT_PCM_16,
			PATTERN_DISTINCT, 1, 0, 2) == 0, "write swapped") ;
	CHECK (write_fixture (swapped_only_path, SF_FORMAT_WAV | SF_FORMAT_PCM_16,
			PATTERN_DISTINCT, 1, 0, 2) == 0, "write swapped-only") ;
	CHECK (write_fixture (polarity_path, SF_FORMAT_WAV | SF_FORMAT_PCM_16,
			PATTERN_DUAL_MONO, 0, 1, 2) == 0, "write polarity") ;
	CHECK (write_fixture (normal_path, SF_FORMAT_WAV | SF_FORMAT_PCM_16,
			PATTERN_DISTINCT, 0, 0, 2) == 0, "write normal") ;
	CHECK (write_fixture (silent_path, SF_FORMAT_WAV | SF_FORMAT_PCM_16,
			PATTERN_SILENT, 0, 0, 2) == 0, "write silent") ;
	CHECK (write_fixture (mono_path, SF_FORMAT_WAV | SF_FORMAT_PCM_16,
			PATTERN_DISTINCT, 0, 0, 1) == 0, "write mono") ;

	channel_audit_options_default (&options) ;

	memset (&result, 0, sizeof (result)) ;
	CHECK (audit_path (polarity_path, &options, &result) == 0, "polarity audit rc") ;
	printf ("    polarity : verdict=%s evidence=%s exact=%.6f corr=%.9f residual=%.3g\n",
		channel_audit_verdict_id (result.verdict),
		channel_audit_evidence_text (result.evidence),
		result.exact_negative_ratio, result.correlation, result.anti_residual) ;
	CHECK (result.verdict == CHANNEL_AUDIT_POLARITY_REVERSED,
		"expected polarity reversal, got %s", channel_audit_verdict_id (result.verdict)) ;
	CHECK ((result.defect_mask & CHANNEL_AUDIT_DEFECT_POLARITY) != 0,
		"polarity defect mask") ;
	CHECK (result.exact_negative_ratio > 0.99, "exact negative ratio %.6f",
		result.exact_negative_ratio) ;

	memset (&result, 0, sizeof (result)) ;
	CHECK (audit_path (swapped_only_path, &options, &result) == 0, "swap-only audit rc") ;
	printf ("    swap-only: verdict=%s corr=%.6f mask=0x%x\n",
		channel_audit_verdict_id (result.verdict), result.correlation, result.defect_mask) ;
	CHECK (result.verdict == CHANNEL_AUDIT_INCONCLUSIVE,
		"content-only swap must be inconclusive, got %s",
		channel_audit_verdict_id (result.verdict)) ;
	CHECK (result.defect_mask == 0, "content-only swap must not set a defect mask") ;

	memset (&result, 0, sizeof (result)) ;
	CHECK (audit_path (normal_path, &options, &result) == 0, "normal audit rc") ;
	CHECK (result.verdict == CHANNEL_AUDIT_INCONCLUSIVE,
		"normal stereo without reference must not be called swapped, got %s",
		channel_audit_verdict_id (result.verdict)) ;
	CHECK (result.defect_mask == 0, "normal stereo defect mask") ;

	memset (&result, 0, sizeof (result)) ;
	CHECK (audit_path (silent_path, &options, &result) == 0, "silent audit rc") ;
	CHECK (result.verdict == CHANNEL_AUDIT_SILENT, "silent verdict got %s",
		channel_audit_verdict_id (result.verdict)) ;

	memset (&result, 0, sizeof (result)) ;
	CHECK (audit_path (mono_path, &options, &result) == 0, "mono audit rc") ;
	CHECK (result.verdict == CHANNEL_AUDIT_NOT_STEREO, "mono verdict got %s",
		channel_audit_verdict_id (result.verdict)) ;

	options.reference_path = reference_path ;

	memset (&result, 0, sizeof (result)) ;
	CHECK (audit_path (order_ok_path, &options, &result) == 0, "reference ok audit rc") ;
	printf ("    reference-ok : verdict=%s forward=%.9f swapped=%.9f\n",
		channel_audit_verdict_id (result.verdict),
		result.reference_abs_forward, result.reference_abs_swapped) ;
	CHECK (result.verdict == CHANNEL_AUDIT_OK, "reference match verdict got %s",
		channel_audit_verdict_id (result.verdict)) ;
	CHECK (result.reference_abs_forward > 0.999, "forward match %.9f",
		result.reference_abs_forward) ;

	memset (&result, 0, sizeof (result)) ;
	CHECK (audit_path (swapped_path, &options, &result) == 0, "reference swap audit rc") ;
	printf ("    reference-swap: verdict=%s forward=%.9f swapped=%.9f\n",
		channel_audit_verdict_id (result.verdict),
		result.reference_abs_forward, result.reference_abs_swapped) ;
	CHECK (result.verdict == CHANNEL_AUDIT_SWAPPED, "reference swap verdict got %s",
		channel_audit_verdict_id (result.verdict)) ;
	CHECK ((result.defect_mask & CHANNEL_AUDIT_DEFECT_SWAPPED) != 0, "swap mask") ;
	CHECK (result.reference_abs_swapped > 0.999, "swapped match %.9f",
		result.reference_abs_swapped) ;
	CHECK (result.reference_abs_swapped - result.reference_abs_forward > 0.01,
		"swap margin %.9f",
		result.reference_abs_swapped - result.reference_abs_forward) ;

	memset (&result, 0, sizeof (result)) ;
	CHECK (audit_path (polarity_path, &options, &result) == 0, "polarity with mismatched reference rc") ;
	CHECK (result.verdict == CHANNEL_AUDIT_POLARITY_REVERSED,
		"confirmed auto polarity must survive a weak reference comparison, got %s",
		channel_audit_verdict_id (result.verdict)) ;
	CHECK ((result.defect_mask & CHANNEL_AUDIT_DEFECT_POLARITY) != 0,
		"polarity mask survives reference mismatch") ;

	options.reference_path = NULL ;

	remove (reference_path) ;
	remove (order_ok_path) ;
	remove (swapped_path) ;
	remove (swapped_only_path) ;
	remove (polarity_path) ;
	remove (normal_path) ;
	remove (silent_path) ;
	remove (mono_path) ;
} /* test_core_decisions */

static void
test_supported_formats (const char *directory)
{	struct FormatCase
	{	int format ;
		const char *extension ;
		const char *name ;
	} formats [] =
	{	{ SF_FORMAT_WAV | SF_FORMAT_PCM_16, ".wav", "wav-pcm16" },
		{ SF_FORMAT_WAV | SF_FORMAT_PCM_24, ".wav", "wav-pcm24" },
		{ SF_FORMAT_WAV | SF_FORMAT_PCM_32, ".wav", "wav-pcm32" },
		{ SF_FORMAT_WAV | SF_FORMAT_FLOAT, ".wav", "wav-float" },
		{ SF_FORMAT_W64 | SF_FORMAT_PCM_16, ".w64", "w64-pcm16" },
		{ SF_FORMAT_AIFF | SF_FORMAT_PCM_16, ".aiff", "aiff-pcm16" },
		{ SF_FORMAT_AIFF | SF_FORMAT_PCM_24, ".aiff", "aiff-pcm24" },
		{ SF_FORMAT_AU | SF_FORMAT_PCM_16, ".au", "au-pcm16" },
		{ SF_FORMAT_CAF | SF_FORMAT_PCM_16, ".caf", "caf-pcm16" },
		{ SF_FORMAT_CAF | SF_FORMAT_FLOAT, ".caf", "caf-float" },
		{ SF_FORMAT_VOC | SF_FORMAT_PCM_16, ".voc", "voc-pcm16" },
		{ SF_FORMAT_IRCAM | SF_FORMAT_PCM_16, ".ircam", "ircam-pcm16" },
		{ SF_FORMAT_NIST | SF_FORMAT_PCM_16, ".nist", "nist-pcm16" }
	} ;
	CHANNEL_AUDIT_OPTIONS options ;
	unsigned int index ;
	int tested = 0 ;

	channel_audit_options_default (&options) ;

	for (index = 0 ; index < sizeof (formats) / sizeof (formats [0]) ; index ++)
	{	char path [256] ;
		CHANNEL_AUDIT_RESULT result ;

		snprintf (path, sizeof (path), "%s/format-%s%s", directory,
			formats [index].name, formats [index].extension) ;

		if (write_fixture (path, formats [index].format, PATTERN_DUAL_MONO,
				0, 1, 2) != 0)
			continue ;

		memset (&result, 0, sizeof (result)) ;
		if (audit_path (path, &options, &result) != 0)
		{	failure_count ++ ;
			continue ;
			} ;

		tested ++ ;
		printf ("    format %-14s verdict=%-20s exact=%.4f corr=%.7f\n",
			formats [index].name, channel_audit_verdict_id (result.verdict),
			result.exact_negative_ratio, result.correlation) ;
		CHECK (result.verdict == CHANNEL_AUDIT_POLARITY_REVERSED,
			"%s should detect polarity, got %s", formats [index].name,
			channel_audit_verdict_id (result.verdict)) ;
		CHECK (result.frames_scanned == TEST_FRAMES,
			"%s scanned %" PRId64 " frames", formats [index].name,
			result.frames_scanned) ;
		remove (path) ;
		} ;

	printf ("    format matrix tested %d/%u containers/subtypes\n", tested,
		(unsigned int) (sizeof (formats) / sizeof (formats [0]))) ;
	CHECK (tested >= 8, "at least eight built-in format cases must run, tested=%d", tested) ;
} /* test_supported_formats */

int
main (void)
{	char directory [] = "channel_audit_test_XXXXXX" ;

	printf ("Testing channel audit\n") ;

	if (mkdtemp (directory) == NULL)
	{	perror ("mkdtemp") ;
		return 1 ;
		} ;

	test_core_decisions (directory) ;
	test_supported_formats (directory) ;

	rmdir (directory) ;

	if (failure_count != 0)
	{	printf ("\nChannel audit tests failed : %d error(s)\n", failure_count) ;
		return 1 ;
		} ;

	puts ("ok") ;
	return 0 ;
} /* main */
