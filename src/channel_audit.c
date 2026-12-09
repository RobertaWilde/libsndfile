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

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define CHANNEL_AUDIT_BLOCK_FRAMES	4096
#define CHANNEL_AUDIT_MIN_PAIRS	256
#define CHANNEL_AUDIT_REFERENCE_MIN_PAIRS	1024
#define CHANNEL_AUDIT_TARGET_PAIRS	16384

#define CHANNEL_AUDIT_SILENCE_RMS	1.0e-7
#define CHANNEL_AUDIT_EXACT_RATIO	0.999
#define CHANNEL_AUDIT_CORR_CONFIRM	-0.9999
#define CHANNEL_AUDIT_RESIDUAL_CONFIRM	1.0e-4
#define CHANNEL_AUDIT_RMS_RATIO_MAX	1.2

#define CHANNEL_AUDIT_REFERENCE_MATCH	0.999
#define CHANNEL_AUDIT_REFERENCE_MARGIN	0.01

typedef struct
{	sf_count_t	count ;
	double		sum_left ;
	double		sum_right ;
	double		sum_left_square ;
	double		sum_right_square ;
	double		sum_product ;
	double		energy ;
	double		plus_energy ;
	sf_count_t	nonzero_pairs ;
	sf_count_t	exact_negative_pairs ;
} STEREO_STATS ;

typedef struct
{	sf_count_t	count ;
	double		sum [4] ;
	double		sum_square [4] ;
	double		sum_product [4] ;
} MATCH_STATS ;

static const int match_pair_x [4] = { 0, 1, 0, 1 } ;
static const int match_pair_y [4] = { 2, 3, 3, 2 } ;

void
channel_audit_options_default (CHANNEL_AUDIT_OPTIONS *options)
{	if (options == NULL)
		return ;

	memset (options, 0, sizeof (CHANNEL_AUDIT_OPTIONS)) ;
	options->max_frames = 0 ;
	options->stride = 0 ;
	options->correlation_confirm = CHANNEL_AUDIT_CORR_CONFIRM ;
	options->residual_confirm = CHANNEL_AUDIT_RESIDUAL_CONFIRM ;
} /* channel_audit_options_default */

const char *
channel_audit_verdict_id (int verdict)
{	switch (verdict)
	{	case CHANNEL_AUDIT_OK :
			return "OK" ;
		case CHANNEL_AUDIT_POLARITY_REVERSED :
			return "POLARITY_REVERSED" ;
		case CHANNEL_AUDIT_SWAPPED :
			return "CHANNEL_SWAPPED" ;
		case CHANNEL_AUDIT_SILENT :
			return "SILENT" ;
		case CHANNEL_AUDIT_NOT_STEREO :
			return "NOT_STEREO" ;
		case CHANNEL_AUDIT_ERROR :
			return "ERROR" ;
		case CHANNEL_AUDIT_INCONCLUSIVE :
		default :
			return "INCONCLUSIVE" ;
		} ;
} /* channel_audit_verdict_id */

const char *
channel_audit_verdict_text (int verdict)
{	switch (verdict)
	{	case CHANNEL_AUDIT_OK :
			return "Channel order matches the reference." ;
		case CHANNEL_AUDIT_POLARITY_REVERSED :
			return "Polarity reversal is confirmed." ;
		case CHANNEL_AUDIT_SWAPPED :
			return "Left/right channel swap is confirmed." ;
		case CHANNEL_AUDIT_SILENT :
			return "The stereo pair is silent." ;
		case CHANNEL_AUDIT_NOT_STEREO :
			return "The file does not contain a stereo pair." ;
		case CHANNEL_AUDIT_ERROR :
			return "The file could not be audited." ;
		case CHANNEL_AUDIT_INCONCLUSIVE :
		default :
			return "The available evidence is insufficient for a definitive ordering decision." ;
		} ;
} /* channel_audit_verdict_text */

const char *
channel_audit_evidence_text (int evidence)
{	switch (evidence)
	{	case CHANNEL_AUDIT_EVIDENCE_EXACT_SIGN :
			return "exact sign inversion" ;
		case CHANNEL_AUDIT_EVIDENCE_CORRELATION :
			return "stable anti-correlation" ;
		case CHANNEL_AUDIT_EVIDENCE_REFERENCE :
			return "known-good reference mapping" ;
		case CHANNEL_AUDIT_EVIDENCE_NONE :
		default :
			return "none" ;
		} ;
} /* channel_audit_evidence_text */

static void
set_reason (CHANNEL_AUDIT_RESULT *result, const char *reason)
{	snprintf (result->reason, sizeof (result->reason), "%s", reason) ;
} /* set_reason */

static int
map_index (const int *channel_map, int channels, int wanted)
{	int channel ;

	for (channel = 0 ; channel < channels ; channel ++)
		if (channel_map [channel] == wanted)
			return channel ;

	return -1 ;
} /* map_index */

static int
select_stereo_channels (SNDFILE *sndfile, int channels, int *left_channel,
			int *right_channel, int *map_used)
{	int *channel_map ;
	int left = 0 ;
	int right = 1 ;

	*left_channel = 0 ;
	*right_channel = 1 ;
	*map_used = 0 ;

	if (channels < 2)
		return 1 ;

	channel_map = calloc ((size_t) channels, sizeof (int)) ;
	if (channel_map != NULL)
	{	if (sf_command (sndfile, SFC_GET_CHANNEL_MAP_INFO, channel_map,
				(int) (channels * sizeof (int))) == SF_TRUE)
		{	left = map_index (channel_map, channels, SF_CHANNEL_MAP_LEFT) ;
			right = map_index (channel_map, channels, SF_CHANNEL_MAP_RIGHT) ;

			if (left < 0 || right < 0)
			{	left = map_index (channel_map, channels, SF_CHANNEL_MAP_FRONT_LEFT) ;
				right = map_index (channel_map, channels, SF_CHANNEL_MAP_FRONT_RIGHT) ;
				} ;

			if (left >= 0 && right >= 0 && left != right)
			{	*left_channel = left ;
				*right_channel = right ;
				*map_used = 1 ;
				} ;
			} ;

		free (channel_map) ;
		} ;

	return 0 ;
} /* select_stereo_channels */

static void
stereo_stats_add (STEREO_STATS *stats, float left_sample, float right_sample)
{	double left = left_sample ;
	double right = right_sample ;

	stats->count ++ ;
	stats->sum_left += left ;
	stats->sum_right += right ;
	stats->sum_left_square += left * left ;
	stats->sum_right_square += right * right ;
	stats->sum_product += left * right ;
	stats->energy += left * left + right * right ;
	stats->plus_energy += (left + right) * (left + right) ;

	if (left != 0.0 || right != 0.0)
		stats->nonzero_pairs ++ ;

	if (left != 0.0 && right == -left)
		stats->exact_negative_pairs ++ ;
} /* stereo_stats_add */

static double
stereo_correlation (const STEREO_STATS *stats)
{
	double count = (double) stats->count ;
	double covariance, variance_left, variance_right ;
	double denominator ;

	if (stats->count < 2)
		return 0.0 ;

	covariance = stats->sum_product - stats->sum_left * stats->sum_right / count ;
	variance_left = stats->sum_left_square - stats->sum_left * stats->sum_left / count ;
	variance_right = stats->sum_right_square - stats->sum_right * stats->sum_right / count ;

	denominator = sqrt (variance_left * variance_right) ;
	if (variance_left <= 0.0 || variance_right <= 0.0 ||
			denominator <= 1.0e-300)
		return 0.0 ;

	return covariance / denominator ;
} /* stereo_correlation */

static double
stereo_rms (const STEREO_STATS *stats, int left)
{
	if (stats->count == 0)
		return 0.0 ;

	return sqrt ((left ? stats->sum_left_square : stats->sum_right_square) /
			(double) stats->count) ;
} /* stereo_rms */

static void
match_stats_add (MATCH_STATS *stats, const double values [4])
{
	int channel, pair ;

	stats->count ++ ;

	for (channel = 0 ; channel < 4 ; channel ++)
	{	stats->sum [channel] += values [channel] ;
		stats->sum_square [channel] += values [channel] * values [channel] ;
		} ;

	for (pair = 0 ; pair < 4 ; pair ++)
	{	int x = match_pair_x [pair] ;
		int y = match_pair_y [pair] ;
		stats->sum_product [pair] += values [x] * values [y] ;
		} ;
} /* match_stats_add */

static double
match_correlation (const MATCH_STATS *stats, int pair)
{
	double count = (double) stats->count ;
	int x = match_pair_x [pair] ;
	int y = match_pair_y [pair] ;
	double covariance = stats->sum_product [pair] - stats->sum [x] * stats->sum [y] / count ;
	double variance_x = stats->sum_square [x] - stats->sum [x] * stats->sum [x] / count ;
	double variance_y = stats->sum_square [y] - stats->sum [y] * stats->sum [y] / count ;
	double denominator = sqrt (variance_x * variance_y) ;

	if (variance_x <= 0.0 || variance_y <= 0.0 ||
			denominator <= 1.0e-300)
		return 0.0 ;

	return covariance / denominator ;
} /* match_correlation */

static int
analyze_auto (const char *path, const CHANNEL_AUDIT_OPTIONS *options,
			CHANNEL_AUDIT_RESULT *result)
{	SF_INFO info ;
	SNDFILE *sndfile ;
	float *buffer ;
	STEREO_STATS stats ;
	int block_items ;
	int stride ;
	int adaptive_stride = 1 ;
	sf_count_t frames_scanned = 0 ;
	sf_count_t pairs_evaluated = 0 ;

	memset (&info, 0, sizeof (info)) ;
	memset (&stats, 0, sizeof (stats)) ;

	sndfile = sf_open (path, SFM_READ, &info) ;
	if (sndfile == NULL)
	{	result->verdict = CHANNEL_AUDIT_ERROR ;
		set_reason (result, "open_failed") ;
		return -1 ;
		} ;

	result->format = info.format ;
	result->samplerate = info.samplerate ;
	result->channel_count = info.channels ;
	result->frames_in_file = info.frames ;

	if (select_stereo_channels (sndfile, info.channels, &result->left_channel,
				&result->right_channel, &result->channel_map_used) != 0)
	{	result->verdict = CHANNEL_AUDIT_NOT_STEREO ;
		set_reason (result, "channel_count_below_two") ;
		sf_close (sndfile) ;
		return 0 ;
		} ;

	block_items = CHANNEL_AUDIT_BLOCK_FRAMES * info.channels ;
	buffer = malloc ((size_t) block_items * sizeof (float)) ;
	if (buffer == NULL)
	{	result->verdict = CHANNEL_AUDIT_ERROR ;
		set_reason (result, "allocation_failed") ;
		sf_close (sndfile) ;
		return -1 ;
		} ;

	if (options->stride > 0)
		stride = options->stride ;
	else
	{	sf_count_t expected_frames = options->max_frames > 0 ?
				options->max_frames : info.frames ;
		sf_count_t stride_count ;

		if (expected_frames > CHANNEL_AUDIT_TARGET_PAIRS)
		{	stride_count = expected_frames / CHANNEL_AUDIT_TARGET_PAIRS ;
			if (stride_count > CHANNEL_AUDIT_BLOCK_FRAMES)
				stride_count = CHANNEL_AUDIT_BLOCK_FRAMES ;
			adaptive_stride = (int) stride_count ;
			} ;
		stride = adaptive_stride > 1 ? adaptive_stride : 1 ;
		} ;

	while (1)
	{	int wanted = CHANNEL_AUDIT_BLOCK_FRAMES ;
		sf_count_t frames_read ;
		sf_count_t frame ;

		if (options->max_frames > 0 && frames_scanned >= options->max_frames)
			break ;

		if (options->max_frames > 0 &&
				frames_scanned + wanted > options->max_frames)
			wanted = (int) (options->max_frames - frames_scanned) ;

		frames_read = sf_readf_float (sndfile, buffer, wanted) ;
		if (frames_read <= 0)
			break ;

		for (frame = 0 ; frame < frames_read ; frame += stride)
		{	float left = buffer [frame * info.channels + result->left_channel] ;
			float right = buffer [frame * info.channels + result->right_channel] ;

			stereo_stats_add (&stats, left, right) ;
			pairs_evaluated ++ ;
			} ;

		frames_scanned += frames_read ;
		if (frames_read < wanted)
			break ;
		} ;

	free (buffer) ;
	sf_close (sndfile) ;

	result->frames_scanned = frames_scanned ;
	result->pairs_evaluated = pairs_evaluated ;

	if (stats.count < CHANNEL_AUDIT_MIN_PAIRS)
	{	result->verdict = CHANNEL_AUDIT_INCONCLUSIVE ;
		set_reason (result, "too_few_samples") ;
		return 0 ;
		} ;

	result->left_rms = stereo_rms (&stats, 1) ;
	result->right_rms = stereo_rms (&stats, 0) ;
	result->correlation = stereo_correlation (&stats) ;
	result->anti_residual = stats.energy > 0.0 ?
		stats.plus_energy / stats.energy : 0.0 ;
	result->exact_negative_ratio = stats.nonzero_pairs > 0 ?
		(double) stats.exact_negative_pairs / (double) stats.nonzero_pairs : 0.0 ;

	if (result->left_rms > 0.0 && result->right_rms > 0.0)
		result->balance_db = 20.0 * log10 (result->left_rms / result->right_rms) ;

	if (result->left_rms < CHANNEL_AUDIT_SILENCE_RMS &&
			result->right_rms < CHANNEL_AUDIT_SILENCE_RMS)
	{	result->verdict = CHANNEL_AUDIT_SILENT ;
		set_reason (result, "both_channels_silent") ;
		return 0 ;
		} ;

	{	double rms_min = result->left_rms < result->right_rms ?
				result->left_rms : result->right_rms ;
		double rms_max = result->left_rms > result->right_rms ?
				result->left_rms : result->right_rms ;
		int balanced = rms_min > 0.0 && rms_max / rms_min <= CHANNEL_AUDIT_RMS_RATIO_MAX ;
		int exact_enough = stats.exact_negative_pairs >=
				(sf_count_t) (stats.nonzero_pairs * CHANNEL_AUDIT_EXACT_RATIO) ;

		if (exact_enough && result->correlation <= CHANNEL_AUDIT_CORR_CONFIRM && balanced)
		{	result->verdict = CHANNEL_AUDIT_POLARITY_REVERSED ;
			result->evidence = CHANNEL_AUDIT_EVIDENCE_EXACT_SIGN ;
			result->defect_mask |= CHANNEL_AUDIT_DEFECT_POLARITY ;
			set_reason (result, "exact_left_equals_negative_right") ;
		}
		else if (result->correlation <= options->correlation_confirm &&
				result->anti_residual <= options->residual_confirm && balanced &&
				pairs_evaluated >= CHANNEL_AUDIT_REFERENCE_MIN_PAIRS)
		{	result->verdict = CHANNEL_AUDIT_POLARITY_REVERSED ;
			result->evidence = CHANNEL_AUDIT_EVIDENCE_CORRELATION ;
			result->defect_mask |= CHANNEL_AUDIT_DEFECT_POLARITY ;
			set_reason (result, "stable_negative_correlation") ;
		}
		else
		{	result->verdict = CHANNEL_AUDIT_INCONCLUSIVE ;
			set_reason (result, "no_confirmed_reversal_evidence") ;
			} ;
		} ;

	return 0 ;
} /* analyze_auto */

static int
compare_with_reference (const char *path, const char *reference_path,
			CHANNEL_AUDIT_RESULT *result)
{	SF_INFO candidate_info ;
	SF_INFO reference_info ;
	SNDFILE *candidate ;
	SNDFILE *reference ;
	float *candidate_buffer ;
	float *reference_buffer ;
	MATCH_STATS stats ;
	int reference_left, reference_right, reference_map_used ;
	int candidate_items, reference_items ;
	sf_count_t pairs = 0 ;

	memset (&candidate_info, 0, sizeof (candidate_info)) ;
	memset (&reference_info, 0, sizeof (reference_info)) ;
	memset (&stats, 0, sizeof (stats)) ;

	candidate = sf_open (path, SFM_READ, &candidate_info) ;
	if (candidate == NULL)
	{	result->verdict = CHANNEL_AUDIT_ERROR ;
		set_reason (result, "candidate_reopen_failed") ;
		return -1 ;
		} ;

	reference = sf_open (reference_path, SFM_READ, &reference_info) ;
	if (reference == NULL)
	{	result->verdict = CHANNEL_AUDIT_ERROR ;
		set_reason (result, "reference_open_failed") ;
		sf_close (candidate) ;
		return -1 ;
		} ;

	if (candidate_info.channels < 2 || reference_info.channels < 2)
	{	set_reason (result, "reference_requires_stereo") ;
		sf_close (reference) ;
		sf_close (candidate) ;
		return 0 ;
		} ;

	if (candidate_info.samplerate != reference_info.samplerate)
	{	set_reason (result, "reference_sample_rate_mismatch") ;
		sf_close (reference) ;
		sf_close (candidate) ;
		return 0 ;
		} ;

	select_stereo_channels (reference, reference_info.channels, &reference_left,
			&reference_right, &reference_map_used) ;

	candidate_items = CHANNEL_AUDIT_BLOCK_FRAMES * candidate_info.channels ;
	reference_items = CHANNEL_AUDIT_BLOCK_FRAMES * reference_info.channels ;
	candidate_buffer = malloc ((size_t) candidate_items * sizeof (float)) ;
	reference_buffer = malloc ((size_t) reference_items * sizeof (float)) ;

	if (candidate_buffer == NULL || reference_buffer == NULL)
	{	free (candidate_buffer) ;
		free (reference_buffer) ;
		sf_close (reference) ;
		sf_close (candidate) ;
		result->verdict = CHANNEL_AUDIT_ERROR ;
		set_reason (result, "allocation_failed") ;
		return -1 ;
		} ;

	while (1)
	{	sf_count_t candidate_read ;
		sf_count_t reference_read ;
		sf_count_t frames ;
		sf_count_t frame ;

		candidate_read = sf_readf_float (candidate, candidate_buffer,
					CHANNEL_AUDIT_BLOCK_FRAMES) ;
		if (candidate_read <= 0)
			break ;

		reference_read = sf_readf_float (reference, reference_buffer,
					CHANNEL_AUDIT_BLOCK_FRAMES) ;
		if (reference_read <= 0)
			break ;

		frames = candidate_read < reference_read ? candidate_read : reference_read ;

		for (frame = 0 ; frame < frames ; frame ++)
		{	double values [4] ;

			values [0] = candidate_buffer [frame * candidate_info.channels +
						result->left_channel] ;
			values [1] = candidate_buffer [frame * candidate_info.channels +
						result->right_channel] ;
			values [2] = reference_buffer [frame * reference_info.channels +
						reference_left] ;
			values [3] = reference_buffer [frame * reference_info.channels +
						reference_right] ;

			match_stats_add (&stats, values) ;
			pairs ++ ;
			} ;

		if (candidate_read < CHANNEL_AUDIT_BLOCK_FRAMES ||
				reference_read < CHANNEL_AUDIT_BLOCK_FRAMES)
			break ;
		} ;

	free (candidate_buffer) ;
	free (reference_buffer) ;
	sf_close (reference) ;
	sf_close (candidate) ;

	if (pairs < CHANNEL_AUDIT_REFERENCE_MIN_PAIRS)
	{	set_reason (result, "reference_too_short") ;
		return 0 ;
		} ;

	result->reference_forward = (match_correlation (&stats, 0) +
					match_correlation (&stats, 1)) / 2.0 ;
	result->reference_swapped = (match_correlation (&stats, 2) +
					match_correlation (&stats, 3)) / 2.0 ;
	result->reference_abs_forward = (fabs (match_correlation (&stats, 0)) +
					fabs (match_correlation (&stats, 1))) / 2.0 ;
	result->reference_abs_swapped = (fabs (match_correlation (&stats, 2)) +
					fabs (match_correlation (&stats, 3))) / 2.0 ;

	if (result->reference_abs_forward >= CHANNEL_AUDIT_REFERENCE_MATCH &&
			result->reference_abs_forward - result->reference_abs_swapped >=
				CHANNEL_AUDIT_REFERENCE_MARGIN)
	{	if (match_correlation (&stats, 0) <= -CHANNEL_AUDIT_REFERENCE_MATCH ||
				match_correlation (&stats, 1) <= -CHANNEL_AUDIT_REFERENCE_MATCH)
		{	result->verdict = CHANNEL_AUDIT_POLARITY_REVERSED ;
			result->evidence = CHANNEL_AUDIT_EVIDENCE_REFERENCE ;
			result->defect_mask |= CHANNEL_AUDIT_DEFECT_POLARITY ;
			result->polarity_left = match_correlation (&stats, 0) <=
					-CHANNEL_AUDIT_REFERENCE_MATCH ;
			result->polarity_right = match_correlation (&stats, 1) <=
					-CHANNEL_AUDIT_REFERENCE_MATCH ;
			set_reason (result, "reference_polarity_reversed") ;
			}
		else
		{	result->verdict = CHANNEL_AUDIT_OK ;
			result->evidence = CHANNEL_AUDIT_EVIDENCE_REFERENCE ;
			set_reason (result, "reference_order_matches") ;
			} ;
		}
	else if (result->reference_abs_swapped >= CHANNEL_AUDIT_REFERENCE_MATCH &&
			result->reference_abs_swapped - result->reference_abs_forward >=
				CHANNEL_AUDIT_REFERENCE_MARGIN)
	{	result->verdict = CHANNEL_AUDIT_SWAPPED ;
		result->evidence = CHANNEL_AUDIT_EVIDENCE_REFERENCE ;
		result->defect_mask |= CHANNEL_AUDIT_DEFECT_SWAPPED ;
		result->polarity_left = match_correlation (&stats, 2) <=
				-CHANNEL_AUDIT_REFERENCE_MATCH ;
		result->polarity_right = match_correlation (&stats, 3) <=
				-CHANNEL_AUDIT_REFERENCE_MATCH ;
		if (result->polarity_left || result->polarity_right)
			result->defect_mask |= CHANNEL_AUDIT_DEFECT_POLARITY ;
		set_reason (result, "reference_order_swapped") ;
		}
	else if (result->reference_abs_forward >= CHANNEL_AUDIT_REFERENCE_MATCH &&
			result->reference_abs_swapped >= CHANNEL_AUDIT_REFERENCE_MATCH)
	{	if (result->verdict == CHANNEL_AUDIT_INCONCLUSIVE)
			set_reason (result, "reference_dual_mono_order_ambiguous") ;
		}
	else
	{	if (result->verdict == CHANNEL_AUDIT_INCONCLUSIVE)
			set_reason (result, "reference_content_does_not_match") ;
		} ;

	return 0 ;
} /* compare_with_reference */

int
channel_audit_analyze_file (const char *path, const CHANNEL_AUDIT_OPTIONS *options,
			CHANNEL_AUDIT_RESULT *result)
{	CHANNEL_AUDIT_OPTIONS default_options ;
	CHANNEL_AUDIT_OPTIONS normalized ;
	int audit_rc ;

	if (path == NULL || result == NULL)
		return -1 ;

	memset (result, 0, sizeof (*result)) ;
	result->verdict = CHANNEL_AUDIT_INCONCLUSIVE ;

	if (options == NULL)
	{	channel_audit_options_default (&default_options) ;
		options = &default_options ;
		} ;

	normalized = *options ;
	if (normalized.stride < 0)
		normalized.stride = 1 ;
	if (normalized.correlation_confirm >= 0.0)
		normalized.correlation_confirm = CHANNEL_AUDIT_CORR_CONFIRM ;
	if (normalized.residual_confirm <= 0.0)
		normalized.residual_confirm = CHANNEL_AUDIT_RESIDUAL_CONFIRM ;

	audit_rc = analyze_auto (path, &normalized, result) ;
	if (audit_rc != 0)
		return audit_rc ;

	if (normalized.reference_path != NULL && normalized.reference_path [0] != 0)
	{	audit_rc = compare_with_reference (path, normalized.reference_path, result) ;
		if (audit_rc != 0)
			return audit_rc ;
		} ;

	if ((result->defect_mask & CHANNEL_AUDIT_DEFECT_SWAPPED) &&
			result->verdict != CHANNEL_AUDIT_SWAPPED)
		result->verdict = CHANNEL_AUDIT_SWAPPED ;
	else if ((result->defect_mask & CHANNEL_AUDIT_DEFECT_POLARITY) &&
			result->verdict == CHANNEL_AUDIT_INCONCLUSIVE)
		result->verdict = CHANNEL_AUDIT_POLARITY_REVERSED ;

	return 0 ;
} /* channel_audit_analyze_file */
