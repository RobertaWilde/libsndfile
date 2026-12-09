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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <inttypes.h>

#include "channel_audit.h"

typedef enum
{	OUTPUT_TEXT = 0,
	OUTPUT_JSON,
	OUTPUT_CSV
} OUTPUT_FORMAT ;

static void
usage_exit (const char *program_name, int status)
{	FILE *stream = status == 0 ? stdout : stderr ;

	fprintf (stream,
		"Usage : %s [options] FILE [FILE ...]\n"
		"\n"
		"Detect confirmed stereo polarity reversal and left/right channel swap.\n"
		"Files are decoded through libsndfile, so every format supported by this\n"
		"build can be audited.\n"
		"\n"
		"Options :\n"
		"  --text                Human-readable report (default).\n"
		"  --json                One JSON object per file (JSON Lines).\n"
		"  --csv                 CSV report with a header row.\n"
		"  --reference FILE      Compare channel order against a known-correct file.\n"
		"  --max-frames N        Scan at most N frames per file (0 = all frames).\n"
		"  --stride N            Evaluate every N-th frame; 0 selects adaptive sampling.\n"
		"  --strict-review       Return exit code 3 for inconclusive/silent/mono files.\n"
		"  --help, -h            Show this help.\n"
		"  --version             Show version.\n"
		"\n"
		"Exit codes : 0 no confirmed reversal, 1 usage or decode error,\n"
		"             2 confirmed reversal/swap, 3 review required with --strict-review.\n"
		"\n"
		"Examples :\n"
		"  %s field-recording.wav batch/*.wav\n"
		"  %s --json --reference known-good.wav take-001.wav take-002.wav\n"
		"  %s --csv batch/*.wav > channel-report.csv\n",
		program_name, program_name, program_name, program_name) ;

	exit (status) ;
} /* usage_exit */

static const char *
verdict_chinese (int verdict)
{	switch (verdict)
	{	case CHANNEL_AUDIT_OK :
			return "已证实声道顺序与参考一致" ;
		case CHANNEL_AUDIT_POLARITY_REVERSED :
			return "已证实反相：存在极性反转，可对相应声道取反修复" ;
		case CHANNEL_AUDIT_SWAPPED :
			return "已证实左右声道接反：按参考映射交换 L/R 后返工" ;
		case CHANNEL_AUDIT_SILENT :
			return "素材静音或接近静音，无法判定声道方向" ;
		case CHANNEL_AUDIT_NOT_STEREO :
			return "非立体声素材，没有可判定的左右声道对" ;
		case CHANNEL_AUDIT_ERROR :
			return "文件打开或解码失败" ;
		case CHANNEL_AUDIT_INCONCLUSIVE :
		default :
			return "证据不足：普通立体声与左右互换在纯音频统计上对称，需参考文件或校准信号才能零误判" ;
		} ;
} /* verdict_chinese */

static void
print_json_string (FILE *stream, const char *text)
{	const unsigned char *cursor = (const unsigned char *) text ;

	fputc ('"', stream) ;
	while (*cursor != 0)
	{	unsigned char character = *cursor ++ ;

		switch (character)
		{	case '"' :
				fputs ("\\\"", stream) ;
				break ;
			case '\\' :
				fputs ("\\\\", stream) ;
				break ;
			case '\b' :
				fputs ("\\b", stream) ;
				break ;
			case '\f' :
				fputs ("\\f", stream) ;
				break ;
			case '\n' :
				fputs ("\\n", stream) ;
				break ;
			case '\r' :
				fputs ("\\r", stream) ;
				break ;
			case '\t' :
				fputs ("\\t", stream) ;
				break ;
			default :
				if (character < 0x20)
					fprintf (stream, "\\u%04x", character) ;
				else
					fputc ((int) character, stream) ;
				break ;
			} ;
		} ;
	fputc ('"', stream) ;
} /* print_json_string */

static void
print_csv_field (FILE *stream, const char *text, int first_field)
{	int needs_quoting ;
	const char *cursor ;

	if (!first_field)
		fputc (',', stream) ;

	needs_quoting = strpbrk (text, ",\"\r\n") != NULL ;
	if (needs_quoting)
		fputc ('"', stream) ;

	for (cursor = text ; *cursor != 0 ; cursor ++)
	{	if (*cursor == '"')
			fputc ('"', stream) ;
		fputc (*cursor, stream) ;
		} ;

	if (needs_quoting)
		fputc ('"', stream) ;
} /* print_csv_field */

static void
print_text_report (const char *path, const CHANNEL_AUDIT_OPTIONS *options,
			const CHANNEL_AUDIT_RESULT *result)
{	printf ("================================================================\n") ;
	printf ("File          : %s\n", path) ;
	printf ("Format        : 0x%08X\n", result->format) ;
	printf ("Sample rate   : %d Hz\n", result->samplerate) ;
	printf ("Channels      : %d\n", result->channel_count) ;
	printf ("Channel pair  : left=%d right=%d (channel map %s)\n",
		result->left_channel, result->right_channel,
		result->channel_map_used ? "used" : "default 0/1") ;
	printf ("Frames        : %" PRId64 " in file, %" PRId64 " scanned, %" PRId64 " pairs\n",
		result->frames_in_file, result->frames_scanned, result->pairs_evaluated) ;
	printf ("RMS           : left=%.9f right=%.9f balance=%+.3f dB\n",
		result->left_rms, result->right_rms, result->balance_db) ;
	printf ("L/R correlation: %.9f\n", result->correlation) ;
	printf ("Exact -L ratio: %.4f%%\n", 100.0 * result->exact_negative_ratio) ;
	printf ("Anti residual : %.9g\n", result->anti_residual) ;

	if (options->reference_path != NULL)
	{	printf ("Reference     : %s\n", options->reference_path) ;
		printf ("Reference map : forward signed=%.9f abs=%.9f ; swapped signed=%.9f abs=%.9f\n",
			result->reference_forward, result->reference_abs_forward,
			result->reference_swapped, result->reference_abs_swapped) ;
		} ;

	printf ("Verdict       : %s\n", channel_audit_verdict_id (result->verdict)) ;
	printf ("Conclusion    : %s\n", verdict_chinese (result->verdict)) ;
	printf ("Evidence      : %s | reason=%s\n",
		channel_audit_evidence_text (result->evidence), result->reason) ;
} /* print_text_report */

static void
print_json_report (FILE *stream, const char *path,
			const CHANNEL_AUDIT_OPTIONS *options,
			const CHANNEL_AUDIT_RESULT *result)
{	fputs ("{\"path\":", stream) ;
	print_json_string (stream, path) ;
	fprintf (stream,
		",\"verdict\":\"%s\",\"conclusion\":",
		channel_audit_verdict_id (result->verdict)) ;
	print_json_string (stream, verdict_chinese (result->verdict)) ;
	fprintf (stream,
		",\"evidence\":\"%s\",\"reason\":",
		channel_audit_evidence_text (result->evidence)) ;
	print_json_string (stream, result->reason) ;
	fprintf (stream,
		",\"defect_mask\":%d,\"format\":%d,\"samplerate\":%d,\"channels\":%d,"
		"\"left_channel\":%d,\"right_channel\":%d,\"channel_map_used\":%d,"
		"\"frames_in_file\":%" PRId64 ",\"frames_scanned\":%" PRId64 ","
		"\"pairs_evaluated\":%" PRId64 ",\"left_rms\":%.12g,\"right_rms\":%.12g,"
		"\"balance_db\":%.12g,\"correlation\":%.12g,"
		"\"exact_negative_ratio\":%.12g,\"anti_residual\":%.12g,",
		result->defect_mask, result->format, result->samplerate, result->channel_count,
		result->left_channel, result->right_channel, result->channel_map_used,
		result->frames_in_file, result->frames_scanned, result->pairs_evaluated,
		result->left_rms, result->right_rms, result->balance_db, result->correlation,
		result->exact_negative_ratio, result->anti_residual) ;

	if (options->reference_path != NULL)
	{	fputs ("\"reference\":", stream) ;
		print_json_string (stream, options->reference_path) ;
		fprintf (stream,
			",\"reference_forward\":%.12g,\"reference_swapped\":%.12g,"
			"\"reference_abs_forward\":%.12g,\"reference_abs_swapped\":%.12g,"
			"\"polarity_left\":%d,\"polarity_right\":%d",
			result->reference_forward, result->reference_swapped,
			result->reference_abs_forward, result->reference_abs_swapped,
			result->polarity_left, result->polarity_right) ;
		}
	else
		fputs ("\"reference\":null", stream) ;

	fputs ("}\n", stream) ;
} /* print_json_report */

static void
print_csv_header (FILE *stream)
{	const char *columns [] =
	{	"path", "verdict", "evidence", "defect_mask", "format", "samplerate",
		"channels", "left_channel", "right_channel", "channel_map_used",
		"frames_in_file", "frames_scanned", "pairs_evaluated",
		"left_rms", "right_rms", "balance_db", "correlation",
		"exact_negative_ratio", "anti_residual", "reference",
		"reference_abs_forward", "reference_abs_swapped", "reason"
	} ;
	unsigned int index ;

	for (index = 0 ; index < sizeof (columns) / sizeof (columns [0]) ; index ++)
		print_csv_field (stream, columns [index], index == 0) ;
	fputc ('\n', stream) ;
} /* print_csv_header */

static void
print_csv_report (FILE *stream, const char *path,
			const CHANNEL_AUDIT_OPTIONS *options,
			const CHANNEL_AUDIT_RESULT *result)
{	char number [64] ;

	print_csv_field (stream, path, 1) ;
	print_csv_field (stream, channel_audit_verdict_id (result->verdict), 0) ;
	print_csv_field (stream, channel_audit_evidence_text (result->evidence), 0) ;
	snprintf (number, sizeof (number), "%d", result->defect_mask) ;
	print_csv_field (stream, number, 0) ;
	snprintf (number, sizeof (number), "0x%08X", result->format) ;
	print_csv_field (stream, number, 0) ;
	snprintf (number, sizeof (number), "%d", result->samplerate) ;
	print_csv_field (stream, number, 0) ;
	snprintf (number, sizeof (number), "%d", result->channel_count) ;
	print_csv_field (stream, number, 0) ;
	snprintf (number, sizeof (number), "%d", result->left_channel) ;
	print_csv_field (stream, number, 0) ;
	snprintf (number, sizeof (number), "%d", result->right_channel) ;
	print_csv_field (stream, number, 0) ;
	snprintf (number, sizeof (number), "%d", result->channel_map_used) ;
	print_csv_field (stream, number, 0) ;
	snprintf (number, sizeof (number), "%" PRId64, result->frames_in_file) ;
	print_csv_field (stream, number, 0) ;
	snprintf (number, sizeof (number), "%" PRId64, result->frames_scanned) ;
	print_csv_field (stream, number, 0) ;
	snprintf (number, sizeof (number), "%" PRId64, result->pairs_evaluated) ;
	print_csv_field (stream, number, 0) ;
	snprintf (number, sizeof (number), "%.12g", result->left_rms) ;
	print_csv_field (stream, number, 0) ;
	snprintf (number, sizeof (number), "%.12g", result->right_rms) ;
	print_csv_field (stream, number, 0) ;
	snprintf (number, sizeof (number), "%.12g", result->balance_db) ;
	print_csv_field (stream, number, 0) ;
	snprintf (number, sizeof (number), "%.12g", result->correlation) ;
	print_csv_field (stream, number, 0) ;
	snprintf (number, sizeof (number), "%.12g", result->exact_negative_ratio) ;
	print_csv_field (stream, number, 0) ;
	snprintf (number, sizeof (number), "%.12g", result->anti_residual) ;
	print_csv_field (stream, number, 0) ;
	print_csv_field (stream, options->reference_path != NULL ?
			options->reference_path : "", 0) ;
	snprintf (number, sizeof (number), "%.12g", result->reference_abs_forward) ;
	print_csv_field (stream, number, 0) ;
	snprintf (number, sizeof (number), "%.12g", result->reference_abs_swapped) ;
	print_csv_field (stream, number, 0) ;
	print_csv_field (stream, result->reason, 0) ;
	fputc ('\n', stream) ;
} /* print_csv_report */

static int
parse_nonnegative_count (const char *text, sf_count_t *value)
{	char *end = NULL ;
	long long parsed ;

	errno = 0 ;
	parsed = strtoll (text, &end, 10) ;
	if (errno != 0 || end == text || *end != 0 || parsed < 0)
		return -1 ;

	*value = (sf_count_t) parsed ;
	return 0 ;
} /* parse_nonnegative_count */

static int
parse_positive_int (const char *text, int *value)
{	char *end = NULL ;
	long parsed ;

	errno = 0 ;
	parsed = strtol (text, &end, 10) ;
	if (errno != 0 || end == text || *end != 0 || parsed < 1 || parsed > 1000000)
		return -1 ;

	*value = (int) parsed ;
	return 0 ;
} /* parse_positive_int */

int
main (int argc, char *argv [])
{	CHANNEL_AUDIT_OPTIONS options ;
	OUTPUT_FORMAT output_format = OUTPUT_TEXT ;
	int strict_review = 0 ;
	const char **files ;
	int file_count = 0 ;
	int index ;
	int confirmed_count = 0 ;
	int review_count = 0 ;
	int error_count = 0 ;
	int overall_status = 0 ;

	channel_audit_options_default (&options) ;
	files = calloc ((size_t) (argc > 0 ? argc : 1), sizeof (const char *)) ;
	if (files == NULL)
	{	fprintf (stderr, "%s: out of memory\n", argv [0]) ;
		return 1 ;
		} ;

	for (index = 1 ; index < argc ; index ++)
	{	const char *argument = argv [index] ;

		if (strcmp (argument, "--help") == 0 || strcmp (argument, "-h") == 0)
		{	free (files) ;
			usage_exit (argv [0], 0) ;
			} ;

		if (strcmp (argument, "--version") == 0)
		{	printf ("sndfile-channel-check %s\n", sf_version_string ()) ;
			free (files) ;
			return 0 ;
			} ;

		if (strcmp (argument, "--text") == 0)
		{	output_format = OUTPUT_TEXT ;
			continue ;
			} ;

		if (strcmp (argument, "--json") == 0)
		{	output_format = OUTPUT_JSON ;
			continue ;
			} ;

		if (strcmp (argument, "--csv") == 0)
		{	output_format = OUTPUT_CSV ;
			continue ;
			} ;

		if (strcmp (argument, "--strict-review") == 0)
		{	strict_review = 1 ;
			continue ;
			} ;

		if (strcmp (argument, "--reference") == 0)
		{	if (index + 1 >= argc)
			{	fprintf (stderr, "%s: --reference requires a file path\n", argv [0]) ;
				free (files) ;
				usage_exit (argv [0], 1) ;
				} ;
			options.reference_path = argv [++ index] ;
			continue ;
			} ;

		if (strncmp (argument, "--reference=", 12) == 0)
		{	options.reference_path = argument + 12 ;
			continue ;
			} ;

		if (strcmp (argument, "--max-frames") == 0)
		{	if (index + 1 >= argc ||
					parse_nonnegative_count (argv [index + 1], &options.max_frames) != 0)
			{	fprintf (stderr, "%s: --max-frames requires a non-negative integer\n", argv [0]) ;
				free (files) ;
				usage_exit (argv [0], 1) ;
				} ;
			index ++ ;
			continue ;
			} ;

		if (strncmp (argument, "--max-frames=", 13) == 0)
		{	if (parse_nonnegative_count (argument + 13, &options.max_frames) != 0)
			{	fprintf (stderr, "%s: invalid --max-frames value\n", argv [0]) ;
				free (files) ;
				usage_exit (argv [0], 1) ;
				} ;
			continue ;
			} ;

		if (strcmp (argument, "--stride") == 0)
		{	if (index + 1 >= argc ||
					parse_positive_int (argv [index + 1], &options.stride) != 0)
			{	fprintf (stderr, "%s: --stride requires a positive integer\n", argv [0]) ;
				free (files) ;
				usage_exit (argv [0], 1) ;
				} ;
			index ++ ;
			continue ;
			} ;

		if (strncmp (argument, "--stride=", 9) == 0)
		{	if (parse_positive_int (argument + 9, &options.stride) != 0)
			{	fprintf (stderr, "%s: invalid --stride value\n", argv [0]) ;
				free (files) ;
				usage_exit (argv [0], 1) ;
				} ;
			continue ;
			} ;

		if (strncmp (argument, "--", 2) == 0)
		{	fprintf (stderr, "%s: unknown option '%s'\n", argv [0], argument) ;
			free (files) ;
			usage_exit (argv [0], 1) ;
			} ;

		files [file_count ++] = argument ;
		} ;

	if (file_count == 0)
	{	fprintf (stderr, "%s: no input files\n", argv [0]) ;
		free (files) ;
		usage_exit (argv [0], 1) ;
		} ;

	if (output_format == OUTPUT_CSV)
		print_csv_header (stdout) ;

	for (index = 0 ; index < file_count ; index ++)
	{	CHANNEL_AUDIT_RESULT result ;
		int audit_rc ;

		memset (&result, 0, sizeof (result)) ;
		audit_rc = channel_audit_analyze_file (files [index], &options, &result) ;

		if (audit_rc != 0 || result.verdict == CHANNEL_AUDIT_ERROR)
		{	error_count ++ ;
			fprintf (stderr, "%s: audit failed for %s: %s\n",
				argv [0], files [index], result.reason [0] != 0 ?
					result.reason : sf_strerror (NULL)) ;
			if (output_format == OUTPUT_TEXT)
				printf ("%s: ERROR (%s)\n", files [index], result.reason) ;
			continue ;
			} ;

		if (output_format == OUTPUT_TEXT)
			print_text_report (files [index], &options, &result) ;
		else if (output_format == OUTPUT_JSON)
			print_json_report (stdout, files [index], &options, &result) ;
		else
			print_csv_report (stdout, files [index], &options, &result) ;

		if ((result.defect_mask & (CHANNEL_AUDIT_DEFECT_POLARITY |
					CHANNEL_AUDIT_DEFECT_SWAPPED)) != 0)
			confirmed_count ++ ;
		else if (result.verdict == CHANNEL_AUDIT_INCONCLUSIVE ||
				result.verdict == CHANNEL_AUDIT_SILENT ||
				result.verdict == CHANNEL_AUDIT_NOT_STEREO)
			review_count ++ ;
		} ;

	free (files) ;

	if (output_format == OUTPUT_TEXT)
		printf ("----------------------------------------------------------------\n"
			"Summary: %d file(s), %d confirmed reversal, %d review, %d error\n",
			file_count, confirmed_count, review_count, error_count) ;
	else
		fprintf (stderr, "Summary: %d file(s), %d confirmed reversal, "
			"%d review, %d error\n",
			file_count, confirmed_count, review_count, error_count) ;

	if (error_count > 0)
		overall_status = 1 ;
	else if (confirmed_count > 0)
		overall_status = 2 ;
	else if (strict_review && review_count > 0)
		overall_status = 3 ;

	return overall_status ;
} /* main */
