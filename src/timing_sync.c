/*
** Timing base monotonicization and deviation detection.
** See timing_sync.h for the design and the requirement mapping.
*/

#if !defined(_WIN32)
/* Enable clock_gettime(), CLOCK_BOOTTIME and struct tm::tm_gmtoff under strict C99. */
#define _GNU_SOURCE 1
#endif

#include "timing_sync.h"

#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <time.h>
#endif


uint64_t
sf_timing_wrap_delta_u64 (uint64_t now, uint64_t previous)
{
	/* Unsigned subtraction is defined modulo 2^64, so this stays correct
	** when the monotonic counter wraps from UINT64_MAX to zero. */
	return now - previous ;
} /* sf_timing_wrap_delta_u64 */


/* Signed delta without relying on signed overflow. A delta outside the
** int64_t range is saturated; real clock intervals never approach this. */
static int64_t
u64_diff_i64 (uint64_t now, uint64_t previous)
{
	uint64_t delta ;

	if (now >= previous)
	{
		delta = now - previous ;
		return (delta <= (uint64_t) INT64_MAX) ? (int64_t) delta : INT64_MAX ;
	}

	delta = previous - now ;
	if (delta > (uint64_t) INT64_MAX)
		return INT64_MIN ;

	return -(int64_t) delta ;
} /* u64_diff_i64 */


static int64_t
i64_diff (int64_t now, int64_t previous)
{
	uint64_t delta ;

	if (now >= previous)
	{
		delta = (uint64_t) now - (uint64_t) previous ;
		return (delta <= (uint64_t) INT64_MAX) ? (int64_t) delta : INT64_MAX ;
	}

	delta = (uint64_t) previous - (uint64_t) now ;
	if (delta > (uint64_t) INT64_MAX)
		return INT64_MIN ;

	return -(int64_t) delta ;
} /* i64_diff */


static uint64_t
abs_i64_u (int64_t value)
{
	if (value >= 0)
		return (uint64_t) value ;

	/* Avoid negating INT64_MIN. */
	return (uint64_t) (-(value + 1)) + 1 ;
} /* abs_i64_u */


static int64_t
u64_to_i64_saturated (uint64_t value)
{
	return (value > (uint64_t) INT64_MAX) ? INT64_MAX : (int64_t) value ;
} /* u64_to_i64_saturated */


static int64_t
i64_add_saturated (int64_t a, int64_t b)
{
	if (b > 0 && a > INT64_MAX - b)
		return INT64_MAX ;
	if (b < 0 && a < INT64_MIN - b)
		return INT64_MIN ;
	return a + b ;
} /* i64_add_saturated */


static uint64_t
u64_add_saturated (uint64_t a, uint64_t b)
{
	return (UINT64_MAX - a < b) ? UINT64_MAX : a + b ;
} /* u64_add_saturated */


void
sf_timing_table_init (SfTimingTable *table, int64_t deviation_limit_ns,
		int64_t step_tolerance_ns, SfTimingAlarmFn alarm, void *user_data)
{
	if (table == NULL)
		return ;

	memset (table, 0, sizeof (*table)) ;

	table->deviation_limit_ns = (deviation_limit_ns > 0)
		? deviation_limit_ns : SF_TIMING_DEFAULT_DEVIATION_LIMIT_NS ;
	table->step_tolerance_ns = (step_tolerance_ns > 0)
		? step_tolerance_ns : SF_TIMING_DEFAULT_STEP_TOLERANCE_NS ;
	table->suspend_min_ns = SF_TIMING_DEFAULT_SUSPEND_MIN_NS ;
	table->alarm = alarm ;
	table->alarm_user_data = user_data ;
} /* sf_timing_table_init */


const SfTimingSession *
sf_timing_table_find (const SfTimingTable *table, SfTimingSessionId session_id)
{
	int i ;

	if (table == NULL)
		return NULL ;

	for (i = 0 ; i < SF_TIMING_MAX_SESSIONS ; i++)
	{
		const SfTimingSession *row = &table->sessions [i] ;
		if (row->active && row->session_id == session_id)
			return row ;
	}

	return NULL ;
} /* sf_timing_table_find */


static SfTimingSession *
find_or_create_session (SfTimingTable *table, SfTimingSessionId session_id)
{
	int i ;
	SfTimingSession *free_row = NULL ;

	for (i = 0 ; i < SF_TIMING_MAX_SESSIONS ; i++)
	{
		SfTimingSession *row = &table->sessions [i] ;
		if (row->active && row->session_id == session_id)
			return row ;
		if (!row->active && free_row == NULL)
			free_row = row ;
	}

	return free_row ;
} /* find_or_create_session */


void
sf_timing_session_reset (SfTimingTable *table, SfTimingSessionId session_id)
{
	int i ;

	if (table == NULL)
		return ;

	for (i = 0 ; i < SF_TIMING_MAX_SESSIONS ; i++)
	{
		SfTimingSession *row = &table->sessions [i] ;
		if (!row->active || row->session_id != session_id)
			continue ;

		memset (row, 0, sizeof (*row)) ;
		row->session_id = session_id ;
		row->active = 1 ;
		return ;
	}
} /* sf_timing_session_reset */


void
sf_timing_table_clear (SfTimingTable *table)
{
	if (table == NULL)
		return ;

	memset (table->sessions, 0, sizeof (table->sessions)) ;
} /* sf_timing_table_clear */


int
sf_timing_advance (SfTimingTable *table, SfTimingSessionId session_id,
		const SfTimingSample *sample, uint64_t nominal_step_ns,
		SfTimingVerdict *verdict)
{
	SfTimingSession *row ;
	SfTimingVerdict local_verdict ;
	uint32_t events = 0 ;
	uint64_t mono_delta, boot_delta, suspend_delta = 0 ;
	int64_t local_delta, tz_delta, shift, unexplained, jump, step_error ;
	int has_boot, cumulative_bad ;

	if (verdict != NULL)
		memset (verdict, 0, sizeof (*verdict)) ;

	if (table == NULL || sample == NULL)
		return -1 ;

	row = find_or_create_session (table, session_id) ;
	if (row == NULL)
		return -1 ;

	memset (&local_verdict, 0, sizeof (local_verdict)) ;

	/* First advance for this row: seed every ledger column and baseline. */
	if (!row->active || row->advance_count == 0)
	{
		memset (row, 0, sizeof (*row)) ;
		row->session_id = session_id ;
		row->active = 1 ;
		row->monotonic_ns = sample->monotonic_ns ;
		row->local_ns = sample->local_ns ;
		row->suspended_ns_total = 0 ;
		row->advance_count = 1 ;
		row->monotonic_start_ns = sample->monotonic_ns ;
		row->local_start_ns = sample->local_ns ;
		row->last_monotonic_ns = sample->monotonic_ns ;
		row->last_local_ns = sample->local_ns ;
		row->last_boot_ns = sample->boot_ns ;
		row->tz_offset_ns = sample->tz_offset_ns ;
		row->nominal_step_ns = nominal_step_ns ;

		local_verdict.events = SF_TIMING_EVT_START ;
		local_verdict.deviation_ns = 0 ;
		if (verdict != NULL)
			*verdict = local_verdict ;
		return 0 ;
	}

	/* ---- interval deltas: monotonic arithmetic is wrap safe ---- */
	mono_delta = sf_timing_wrap_delta_u64 (sample->monotonic_ns, row->last_monotonic_ns) ;
	local_delta = i64_diff (sample->local_ns, row->last_local_ns) ;

	if (sample->monotonic_ns < row->last_monotonic_ns)
	{
		/* Raw counter went backwards: a wraparound (or a wrapped fake clock).
		** The modular delta above already gives the correct elapsed span. */
		events |= SF_TIMING_EVT_MONO_WRAP ;
		row->wrap_count++ ;
	}

	/* ---- timezone offset channel ---- */
	tz_delta = 0 ;
	if (sample->tz_offset_ns != SF_TIMING_OFFSET_UNKNOWN)
	{
		if (row->tz_offset_ns != SF_TIMING_OFFSET_UNKNOWN)
			tz_delta = i64_diff (sample->tz_offset_ns, row->tz_offset_ns) ;
		row->tz_offset_ns = sample->tz_offset_ns ;
	}

	/* ---- suspend accounting ----
	** CLOCK_BOOTTIME includes suspend time while CLOCK_MONOTONIC does not,
	** so their wrap-safe difference is the authoritative suspend duration. */
	has_boot = (sample->boot_ns != SF_TIMING_CLOCK_NO_BOOT) ;
	if (has_boot)
	{
		int64_t suspend_signed ;
		boot_delta = sf_timing_wrap_delta_u64 (sample->boot_ns, row->last_boot_ns) ;

		/* The two clocks are read sequentially, so a sub-microsecond skew is
		** expected; only gaps at/above suspend_min are booked as suspend.
		** The residual stays in the jump term, keeping decomposition exact. */
		suspend_signed = u64_diff_i64 (boot_delta, mono_delta) ;
		suspend_delta = (suspend_signed >= (int64_t) table->suspend_min_ns)
			? (uint64_t) suspend_signed : 0 ;
		shift = local_delta - u64_to_i64_saturated (mono_delta) ;
		jump = shift - tz_delta - (int64_t) suspend_delta ;
	}
	else
	{
		/* No boot clock: a large positive local-vs-monotonic gap with the
		** monotonic interval collapsed (the monotonic clock paused across
		** sleep) is booked as suspend; otherwise the residual is a jump. */
		shift = local_delta - u64_to_i64_saturated (mono_delta) ;
		unexplained = shift - tz_delta ;
		if (unexplained > 0
				&& mono_delta <= (uint64_t) table->step_tolerance_ns
				&& (uint64_t) unexplained >= table->suspend_min_ns)
		{
			suspend_delta = (uint64_t) unexplained ;
			jump = 0 ;
		}
		else
		{
			suspend_delta = 0 ;
			jump = unexplained ;
		}
	}

	if (suspend_delta >= table->suspend_min_ns)
	{
		events |= SF_TIMING_EVT_SUSPEND ;
		row->suspend_count++ ;
	}

	if (jump >= table->deviation_limit_ns)
	{
		events |= SF_TIMING_EVT_LOCAL_JUMP_FORWARD ;
		row->jump_forward_count++ ;
	}
	else if (jump <= -table->deviation_limit_ns)
	{
		events |= SF_TIMING_EVT_LOCAL_JUMP_BACKWARD ;
		row->jump_backward_count++ ;
	}

	if (tz_delta != 0)
	{
		events |= SF_TIMING_EVT_TIMEZONE_SHIFT ;
		row->timezone_shift_count++ ;
	}

	step_error = 0 ;
	if (nominal_step_ns > 0)
	{
		step_error = u64_diff_i64 (mono_delta, nominal_step_ns) ;
		if (abs_i64_u (step_error) > (uint64_t) table->step_tolerance_ns)
		{
			events |= SF_TIMING_EVT_STEP_DEVIATION ;
			row->step_deviation_count++ ;
		}
	}

	/* ---- update the ledger columns and cumulative accounting ---- */
	row->monotonic_ns = sample->monotonic_ns ;
	row->local_ns = sample->local_ns ;
	row->last_monotonic_ns = sample->monotonic_ns ;
	row->last_local_ns = sample->local_ns ;
	row->last_boot_ns = sample->boot_ns ;
	row->advance_count++ ;

	row->monotonic_elapsed_ns = u64_add_saturated (row->monotonic_elapsed_ns, mono_delta) ;
	row->local_elapsed_ns = i64_add_saturated (row->local_elapsed_ns, local_delta) ;
	row->suspended_ns_total = u64_add_saturated (row->suspended_ns_total, suspend_delta) ;
	row->timezone_shift_total_ns = i64_add_saturated (row->timezone_shift_total_ns, tz_delta) ;
	row->jump_total_ns = i64_add_saturated (row->jump_total_ns, jump) ;
	row->deviation_ns = i64_diff (row->local_elapsed_ns,
		u64_to_i64_saturated (row->monotonic_elapsed_ns)) ;

	/* Cumulative deviation alarm with a one-shot latch on crossing. */
	cumulative_bad = abs_i64_u (row->deviation_ns) > (uint64_t) table->deviation_limit_ns ;
	if (cumulative_bad && !row->deviation_alarm_latched)
	{
		events |= SF_TIMING_EVT_ANOMALY ;
		row->deviation_alarm_latched = 1 ;
	}
	else if (!cumulative_bad)
	{
		row->deviation_alarm_latched = 0 ;
	}

	if (events & (SF_TIMING_EVT_MONO_WRAP | SF_TIMING_EVT_LOCAL_JUMP_FORWARD
			| SF_TIMING_EVT_LOCAL_JUMP_BACKWARD | SF_TIMING_EVT_SUSPEND
			| SF_TIMING_EVT_TIMEZONE_SHIFT | SF_TIMING_EVT_STEP_DEVIATION))
		events |= SF_TIMING_EVT_ANOMALY ;

	row->out_of_bounds = (events & SF_TIMING_EVT_ANOMALY) ? 1 : 0 ;

	local_verdict.events = events ;
	local_verdict.monotonic_delta_ns = mono_delta ;
	local_verdict.local_delta_ns = local_delta ;
	local_verdict.suspend_delta_ns = suspend_delta ;
	local_verdict.timezone_shift_ns = tz_delta ;
	local_verdict.jump_ns = jump ;
	local_verdict.step_error_ns = step_error ;
	local_verdict.deviation_ns = row->deviation_ns ;

	if (verdict != NULL)
		*verdict = local_verdict ;

	if (table->alarm != NULL && (events & SF_TIMING_EVT_ANOMALY))
		table->alarm (session_id, events, row->deviation_ns, table->alarm_user_data) ;

	return 0 ;
} /* sf_timing_advance */


#if defined(_WIN32)

int
sf_timing_clock_sample (SfTimingSample *sample)
{
	LARGE_INTEGER frequency, counter ;
	FILETIME file_time ;
	ULARGE_INTEGER epoch_100ns ;
	TIME_ZONE_INFORMATION tz_info ;
	DWORD tz_state ;
	int64_t total_bias_minutes ;

	if (sample == NULL)
		return -1 ;

	if (!QueryPerformanceFrequency (&frequency) || frequency.QuadPart <= 0
			|| !QueryPerformanceCounter (&counter))
		return -1 ;

	sample->monotonic_ns = (uint64_t) counter.QuadPart * 1000000000ULL
		/ (uint64_t) frequency.QuadPart ;
	sample->boot_ns = SF_TIMING_CLOCK_NO_BOOT ;

	GetSystemTimeAsFileTime (&file_time) ;
	epoch_100ns.LowPart = file_time.dwLowDateTime ;
	epoch_100ns.HighPart = file_time.dwHighDateTime ;
	/* FILETIME counts 100 ns intervals since 1601-01-01; 11644473600 seconds to 1970. */
	if (epoch_100ns.QuadPart > 116444736000000000ULL)
		sample->local_ns = (int64_t) ((epoch_100ns.QuadPart - 116444736000000000ULL) * 100ULL) ;
	else
		sample->local_ns = 0 ;

	tz_state = GetTimeZoneInformation (&tz_info) ;
	if (tz_state != TIME_ZONE_ID_INVALID)
	{
		/* Bias is minutes local minus UTC; the UTC offset is -Bias minutes. */
		total_bias_minutes = (int64_t) tz_info.Bias ;
		if (tz_state == TIME_ZONE_ID_DAYLIGHT)
			total_bias_minutes += (int64_t) tz_info.DaylightBias ;
		sample->tz_offset_ns = -total_bias_minutes * 60LL * 1000000000LL ;
	}
	else
		sample->tz_offset_ns = SF_TIMING_OFFSET_UNKNOWN ;

	return 0 ;
} /* sf_timing_clock_sample */

#else /* !_WIN32 */

int
sf_timing_clock_sample (SfTimingSample *sample)
{
	struct timespec ts ;
	int64_t realtime_ns ;

	if (sample == NULL)
		return -1 ;

	if (clock_gettime (CLOCK_MONOTONIC, &ts) != 0)
		return -1 ;

	sample->monotonic_ns = (uint64_t) ts.tv_sec * 1000000000ULL
		+ (uint64_t) ts.tv_nsec ;

#ifdef CLOCK_BOOTTIME
	if (clock_gettime (CLOCK_BOOTTIME, &ts) == 0)
		sample->boot_ns = (uint64_t) ts.tv_sec * 1000000000ULL
			+ (uint64_t) ts.tv_nsec ;
	else
#endif
		sample->boot_ns = SF_TIMING_CLOCK_NO_BOOT ;

	if (clock_gettime (CLOCK_REALTIME, &ts) != 0)
		return -1 ;

	realtime_ns = (int64_t) ts.tv_sec * 1000000000LL + (int64_t) ts.tv_nsec ;
	sample->tz_offset_ns = SF_TIMING_OFFSET_UNKNOWN ;

#if defined(__GLIBC__) || defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) \
		|| defined(__OpenBSD__) || defined(__DragonFly__)
	{
		struct tm tm_buf ;
		time_t now_sec = ts.tv_sec ;
		struct tm *local_tm = localtime_r (&now_sec, &tm_buf) ;
		if (local_tm != NULL)
		{
			sample->tz_offset_ns = (int64_t) local_tm->tm_gmtoff * 1000000000LL ;
			sample->local_ns = realtime_ns + sample->tz_offset_ns ;
			return 0 ;
		}
	}
#endif

	/* Fallback: use the UTC epoch wall clock without an offset correction. */
	sample->local_ns = realtime_ns ;
	return 0 ;
} /* sf_timing_clock_sample */

#endif /* _WIN32 */


int
sf_timing_advance_now (SfTimingTable *table, SfTimingSessionId session_id,
		uint64_t nominal_step_ns, SfTimingVerdict *verdict)
{
	SfTimingSample sample ;

	if (sf_timing_clock_sample (&sample) != 0)
		return -1 ;

	return sf_timing_advance (table, session_id, &sample, nominal_step_ns, verdict) ;
} /* sf_timing_advance_now */


const char *
sf_timing_event_name (uint32_t event)
{
	switch (event)
	{
	case SF_TIMING_EVT_START:
		return "start" ;
	case SF_TIMING_EVT_MONO_WRAP:
		return "monotonic-wrap" ;
	case SF_TIMING_EVT_LOCAL_JUMP_FORWARD:
		return "local-jump-forward" ;
	case SF_TIMING_EVT_LOCAL_JUMP_BACKWARD:
		return "local-jump-backward" ;
	case SF_TIMING_EVT_SUSPEND:
		return "suspend" ;
	case SF_TIMING_EVT_TIMEZONE_SHIFT:
		return "timezone-shift" ;
	case SF_TIMING_EVT_STEP_DEVIATION:
		return "step-deviation" ;
	case SF_TIMING_EVT_ANOMALY:
		return "anomaly" ;
	default:
		return "none" ;
	}
} /* sf_timing_event_name */


void
sf_timing_table_dump (const SfTimingTable *table, FILE *stream)
{
	int i ;
	int shown = 0 ;

	if (table == NULL || stream == NULL)
		return ;

	fprintf (stream, "SfTiming session ledger (session | monotonic_ns | local_ns | "
			"suspended_ns_total | advances | wraps | jumps+f/b | suspend | tz):\n") ;

	for (i = 0 ; i < SF_TIMING_MAX_SESSIONS ; i++)
	{
		const SfTimingSession *row = &table->sessions [i] ;
		if (!row->active)
			continue ;

		shown++ ;
		fprintf (stream, "  session=%-6u mono=%-20llu local=%-20lld suspend=%-20llu "
				"advances=%-5u wraps=%u jumps=%u/%u suspends=%u tzshifts=%u%s\n",
				(unsigned) row->session_id,
				(unsigned long long) row->monotonic_ns,
				(long long) row->local_ns,
				(unsigned long long) row->suspended_ns_total,
				(unsigned) row->advance_count,
				(unsigned) row->wrap_count,
				(unsigned) row->jump_forward_count,
				(unsigned) row->jump_backward_count,
				(unsigned) row->suspend_count,
				(unsigned) row->timezone_shift_count,
				row->out_of_bounds ? "  [ANOMALY]" : "") ;
	}

	if (shown == 0)
		fprintf (stream, "  (no active sessions)\n") ;
} /* sf_timing_table_dump */
