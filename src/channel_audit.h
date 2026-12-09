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

#ifndef CHANNEL_AUDIT_H
#define CHANNEL_AUDIT_H

#include <sndfile.h>

#ifdef __cplusplus
extern "C" {
#endif

enum
{	CHANNEL_AUDIT_INCONCLUSIVE = 0,
	CHANNEL_AUDIT_OK,
	CHANNEL_AUDIT_POLARITY_REVERSED,
	CHANNEL_AUDIT_SWAPPED,
	CHANNEL_AUDIT_SILENT,
	CHANNEL_AUDIT_NOT_STEREO,
	CHANNEL_AUDIT_ERROR
} ;

enum
{	CHANNEL_AUDIT_EVIDENCE_NONE = 0,
	CHANNEL_AUDIT_EVIDENCE_EXACT_SIGN,
	CHANNEL_AUDIT_EVIDENCE_CORRELATION,
	CHANNEL_AUDIT_EVIDENCE_REFERENCE
} ;

#define CHANNEL_AUDIT_REASON_LENGTH	192

#define CHANNEL_AUDIT_DEFECT_POLARITY	0x01
#define CHANNEL_AUDIT_DEFECT_SWAPPED	0x02

typedef struct
{	const char *reference_path ;
	sf_count_t	max_frames ;
	int			stride ;
	double		correlation_confirm ;
	double		residual_confirm ;
} CHANNEL_AUDIT_OPTIONS ;

typedef struct
{	int			verdict ;
	int			evidence ;
	int			defect_mask ;
	int			format ;
	int			samplerate ;
	int			channel_count ;
	int			left_channel ;
	int			right_channel ;
	int			channel_map_used ;
	sf_count_t	frames_in_file ;
	sf_count_t	frames_scanned ;
	sf_count_t	pairs_evaluated ;
	double		left_rms ;
	double		right_rms ;
	double		balance_db ;
	double		correlation ;
	double		exact_negative_ratio ;
	double		anti_residual ;
	double		reference_forward ;
	double		reference_swapped ;
	double		reference_abs_forward ;
	double		reference_abs_swapped ;
	int			polarity_left ;
	int			polarity_right ;
	char		reason [CHANNEL_AUDIT_REASON_LENGTH] ;
} CHANNEL_AUDIT_RESULT ;

void	channel_audit_options_default (CHANNEL_AUDIT_OPTIONS *options) ;

/* Returns zero when the file was decoded and audited. A negative return means
** that the input could not be opened or the audit could not run. The result
** verdict still distinguishes an unprovable ordering from a confirmed defect.
*/
int		channel_audit_analyze_file (const char *path,
					const CHANNEL_AUDIT_OPTIONS *options,
					CHANNEL_AUDIT_RESULT *result) ;

const char *	channel_audit_verdict_id (int verdict) ;
const char *	channel_audit_verdict_text (int verdict) ;
const char *	channel_audit_evidence_text (int evidence) ;

#ifdef __cplusplus
}
#endif

#endif
