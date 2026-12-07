/*
** Unit and boundary tests for the monotonic timing base / deviation detector
** (src/timing_sync.c).
**
** Covers the required boundary cases one by one:
**   1. system time jump      (forward +10 s / backward -20 s)
**   2. sleep / wake          (30 s suspend booked via boot-minus-monotonic)
**   3. monotonic wrap        (counter crosses UINT64_MAX, delta stays exact)
**   4. timezone switch       (+08:00 -> +00:00 -> +09:00, offset channel)
** Plus the session ledger structure, multi-session isolation, cumulative drift
** alarm, the real clock sampler and the performance budget
** (1000 advances judgment must cost <= 0.3 ms).
**
** All simulated boundaries use injected clock samples, so the tests are
** deterministic and need no root, no clock changes and no audio hardware.
*/

#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#include <windows.h>
#endif

#include "timing_sync.h"

#define MS_NS        1000000LL
#define S_NS         1000000000LL
#define MS_NS_U      UINT64_C (1000000)
#define S_NS_U       UINT64_C (1000000000)
#define HOUR_NS      (3600LL * S_NS)

static int g_failures = 0 ;
static int g_checks = 0 ;

#define CHECK(cond) do { \
	++g_checks ; \
	if (!(cond)) { \
		printf ("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond) ; \
		++g_failures ; \
	} \
} while (0)


static uint64_t
bench_now_ns (void)
{
#if defined(_WIN32)
	LARGE_INTEGER frequency, counter ;
	QueryPerformanceFrequency (&frequency) ;
	QueryPerformanceCounter (&counter) ;
	return (uint64_t) counter.QuadPart * 1000000000ULL
		/ (uint64_t) frequency.QuadPart ;
#else
	struct timespec ts ;
	clock_gettime (CLOCK_MONOTONIC, &ts) ;
	return (uint64_t) ts.tv_sec * S_NS_U + (uint64_t) ts.tv_nsec ;
#endif
} /* bench_now_ns */


static SfTimingSample
sample_make (uint64_t monotonic_ns, int64_t local_ns,
		uint64_t boot_ns, int64_t tz_offset_ns)
{
	SfTimingSample s ;
	s.monotonic_ns = monotonic_ns ;
	s.local_ns = local_ns ;
	s.boot_ns = boot_ns ;
	s.tz_offset_ns = tz_offset_ns ;
	return s ;
} /* sample_make */

#define SMP(m, l, b, tz) (&(SfTimingSample) { (m), (l), (b), (tz) })


#define MAX_ALARM_EVENTS 64

typedef struct
{
	SfTimingSessionId session ;
	uint32_t events ;
	int64_t deviation_ns ;
} AlarmRecord ;

static AlarmRecord g_alarms [MAX_ALARM_EVENTS] ;
static int g_alarm_count ;

static void
record_alarm (SfTimingSessionId session_id, uint32_t events,
		int64_t deviation_ns, void *user_data)
{
	(void) user_data ;
	if (g_alarm_count < MAX_ALARM_EVENTS)
	{
		g_alarms [g_alarm_count].session = session_id ;
		g_alarms [g_alarm_count].events = events ;
		g_alarms [g_alarm_count].deviation_ns = deviation_ns ;
	}
	++g_alarm_count ;
} /* record_alarm */


static void
test_ledger_table (void)
{
	SfTimingTable table ;
	SfTimingVerdict verdict ;
	const SfTimingSession *row ;
	SfTimingSample s0, s1 ;
	int i ;

	printf ("Test: ledger structure (session / monotonic / local / suspend table)\n") ;

	sf_timing_table_init (&table, 0, 0, NULL, NULL) ;

	s0 = sample_make (10 * S_NS_U, 1700000000LL * S_NS, 10 * S_NS_U, 0) ;
	CHECK (sf_timing_advance (&table, 42, &s0, MS_NS_U, &verdict) == 0) ;
	CHECK ((verdict.events & SF_TIMING_EVT_START) != 0) ;

	row = sf_timing_table_find (&table, 42) ;
	CHECK (row != NULL) ;
	CHECK (row->session_id == 42) ;
	CHECK (row->monotonic_ns == 10 * S_NS_U) ;
	CHECK (row->local_ns == 1700000000LL * S_NS) ;
	CHECK (row->suspended_ns_total == 0) ;
	CHECK (row->advance_count == 1) ;

	s1 = sample_make (10 * S_NS_U + MS_NS_U,
			1700000000LL * S_NS + MS_NS,
			10 * S_NS_U + MS_NS_U, 0) ;
	CHECK (sf_timing_advance (&table, 42, &s1, MS_NS_U, &verdict) == 0) ;
	row = sf_timing_table_find (&table, 42) ;
	CHECK (row->monotonic_ns == 10 * S_NS_U + MS_NS_U) ;
	CHECK (row->local_ns == 1700000000LL * S_NS + MS_NS) ;
	CHECK (row->advance_count == 2) ;

	CHECK (sf_timing_advance (&table, 7, &s0, MS_NS_U, &verdict) == 0) ;
	row = sf_timing_table_find (&table, 7) ;
	CHECK (row != NULL && row->advance_count == 1) ;
	CHECK (sf_timing_table_find (&table, 42)->advance_count == 2) ;

	for (i = 0 ; i < SF_TIMING_MAX_SESSIONS - 2 ; i++)
	{
		CHECK (sf_timing_advance (&table, (SfTimingSessionId) (100 + i),
				&s0, MS_NS_U, &verdict) == 0) ;
	}
	CHECK (sf_timing_advance (&table, 999, &s0, MS_NS_U, &verdict) == -1) ;

	sf_timing_session_reset (&table, 42) ;
	row = sf_timing_table_find (&table, 42) ;
	CHECK (row != NULL && row->active == 1) ;
	CHECK (row->advance_count == 0 && row->suspended_ns_total == 0) ;
	CHECK (sf_timing_table_find (&table, 7)->advance_count == 1) ;

	sf_timing_table_clear (&table) ;
	CHECK (sf_timing_table_find (&table, 42) == NULL) ;
	CHECK (sf_timing_advance (&table, 42, &s0, MS_NS_U, &verdict) == 0) ;

	sf_timing_table_dump (&table, stdout) ;
} /* test_ledger_table */


static void
test_system_clock_jump (void)
{
	SfTimingTable table ;
	SfTimingVerdict verdict ;
	const SfTimingSession *row ;
	uint64_t mono, boot ;
	int64_t local ;
	int i ;

	printf ("Test: boundary 1/4 - system time jump (+10 s forward, -20 s backward)\n") ;

	sf_timing_table_init (&table, 10 * MS_NS, 500000, NULL, NULL) ;

	mono = 100 * S_NS_U ;
	boot = mono ;
	local = 1700000000LL * S_NS ;

	CHECK (sf_timing_advance (&table, 1,
			SMP(mono, local, boot, 0), MS_NS_U, &verdict) == 0) ;

	for (i = 0 ; i < 100 ; i++)
	{
		mono += MS_NS_U ;
		boot += MS_NS_U ;
		local += MS_NS ;
		CHECK (sf_timing_advance (&table, 1,
				SMP(mono, local, boot, 0), MS_NS_U, &verdict) == 0) ;
		CHECK (verdict.events == 0) ;
	}

	row = sf_timing_table_find (&table, 1) ;
	CHECK (row->advance_count == 101) ;
	CHECK (row->monotonic_elapsed_ns == 100 * MS_NS_U) ;
	CHECK (row->deviation_ns == 0) ;
	CHECK (row->suspended_ns_total == 0) ;

	mono += MS_NS_U ;
	boot += MS_NS_U ;
	local += MS_NS + 10LL * S_NS ;
	CHECK (sf_timing_advance (&table, 1,
			SMP(mono, local, boot, 0), MS_NS_U, &verdict) == 0) ;
	CHECK ((verdict.events & SF_TIMING_EVT_LOCAL_JUMP_FORWARD) != 0) ;
	CHECK ((verdict.events & SF_TIMING_EVT_ANOMALY) != 0) ;
	CHECK (verdict.jump_ns == 10LL * S_NS) ;
	CHECK (verdict.suspend_delta_ns == 0) ;
	CHECK (verdict.timezone_shift_ns == 0) ;

	row = sf_timing_table_find (&table, 1) ;
	CHECK (row->jump_forward_count == 1) ;
	CHECK (row->jump_backward_count == 0) ;
	CHECK (row->suspend_count == 0) ;
	CHECK (row->suspended_ns_total == 0) ;
	CHECK (row->monotonic_elapsed_ns == 101 * MS_NS_U) ;
	CHECK (row->deviation_ns == 10LL * S_NS) ;
	CHECK (row->jump_total_ns == 10LL * S_NS) ;

	mono += MS_NS_U ;
	boot += MS_NS_U ;
	local += MS_NS - 20LL * S_NS ;
	CHECK (sf_timing_advance (&table, 1,
			SMP(mono, local, boot, 0), MS_NS_U, &verdict) == 0) ;
	CHECK ((verdict.events & SF_TIMING_EVT_LOCAL_JUMP_BACKWARD) != 0) ;
	CHECK (verdict.jump_ns == -20LL * S_NS) ;
	CHECK (verdict.suspend_delta_ns == 0) ;

	row = sf_timing_table_find (&table, 1) ;
	CHECK (row->jump_backward_count == 1) ;
	CHECK (row->monotonic_elapsed_ns == 102 * MS_NS_U) ;
	CHECK (row->deviation_ns == -10LL * S_NS) ;

	mono += MS_NS_U ;
	boot += MS_NS_U ;
	local += MS_NS ;
	CHECK (sf_timing_advance (&table, 1,
			SMP(mono, local, boot, 0), MS_NS_U, &verdict) == 0) ;
	CHECK (verdict.events == 0) ;
	CHECK (sf_timing_table_find (&table, 1)->out_of_bounds == 0) ;

	row = sf_timing_table_find (&table, 1) ;
	CHECK (row->deviation_ns == (int64_t) row->suspended_ns_total
			+ row->timezone_shift_total_ns + row->jump_total_ns) ;

	sf_timing_table_dump (&table, stdout) ;
} /* test_system_clock_jump */


static void
test_sleep_wake (void)
{
	SfTimingTable table ;
	SfTimingTable fallback_table ;
	SfTimingVerdict verdict ;
	const SfTimingSession *row ;
	uint64_t mono, boot ;
	int64_t local ;
	int i ;

	printf ("Test: boundary 2/4 - sleep/wake (30 s suspend accumulation)\n") ;

	sf_timing_table_init (&table, 0, 0, NULL, NULL) ;

	mono = 200 * S_NS_U ;
	boot = mono ;
	local = 1700000000LL * S_NS ;

	CHECK (sf_timing_advance (&table, 2,
			SMP(mono, local, boot, 0), MS_NS_U, &verdict) == 0) ;

	for (i = 0 ; i < 50 ; i++)
	{
		mono += MS_NS_U ;
		boot += MS_NS_U ;
		local += MS_NS ;
		CHECK (sf_timing_advance (&table, 2,
				SMP(mono, local, boot, 0), MS_NS_U, &verdict) == 0) ;
		CHECK (verdict.events == 0) ;
	}

	mono += MS_NS_U ;
	boot += 30 * S_NS_U + MS_NS_U ;
	local += 30LL * S_NS + MS_NS ;
	CHECK (sf_timing_advance (&table, 2,
			SMP(mono, local, boot, 0), MS_NS_U, &verdict) == 0) ;
	CHECK ((verdict.events & SF_TIMING_EVT_SUSPEND) != 0) ;
	CHECK (verdict.suspend_delta_ns == 30 * S_NS_U) ;
	CHECK (verdict.jump_ns == 0) ;
	CHECK (verdict.timezone_shift_ns == 0) ;
	CHECK ((verdict.events & (SF_TIMING_EVT_LOCAL_JUMP_FORWARD
			| SF_TIMING_EVT_LOCAL_JUMP_BACKWARD)) == 0) ;

	row = sf_timing_table_find (&table, 2) ;
	CHECK (row->suspend_count == 1) ;
	CHECK (row->suspended_ns_total == 30 * S_NS_U) ;
	CHECK (row->jump_forward_count == 0) ;
	CHECK (row->jump_backward_count == 0) ;
	CHECK (row->timezone_shift_count == 0) ;
	CHECK (row->monotonic_elapsed_ns == 51 * MS_NS_U) ;
	CHECK (row->deviation_ns == 30LL * S_NS) ;
	CHECK (row->deviation_ns == (int64_t) row->suspended_ns_total
			+ row->timezone_shift_total_ns + row->jump_total_ns) ;

	for (i = 0 ; i < 20 ; i++)
	{
		mono += MS_NS_U ;
		boot += MS_NS_U ;
		local += MS_NS ;
		CHECK (sf_timing_advance (&table, 2,
				SMP(mono, local, boot, 0), MS_NS_U, &verdict) == 0) ;
		CHECK (verdict.events == 0) ;
	}
	row = sf_timing_table_find (&table, 2) ;
	CHECK (row->suspended_ns_total == 30 * S_NS_U) ;
	CHECK (row->suspend_count == 1) ;
	CHECK (row->monotonic_elapsed_ns == 71 * MS_NS_U) ;

	sf_timing_table_init (&fallback_table, 0, 0, NULL, NULL) ;
	mono = 5 * S_NS_U ;
	local = 1700000000LL * S_NS ;
	CHECK (sf_timing_advance (&fallback_table, 3,
			SMP(mono, local, SF_TIMING_CLOCK_NO_BOOT, 0),
			MS_NS_U, &verdict) == 0) ;

	local += 45LL * S_NS ;
	CHECK (sf_timing_advance (&fallback_table, 3,
			SMP(mono, local, SF_TIMING_CLOCK_NO_BOOT, 0),
			MS_NS_U, &verdict) == 0) ;
	CHECK ((verdict.events & SF_TIMING_EVT_SUSPEND) != 0) ;
	CHECK (verdict.suspend_delta_ns == 45 * S_NS_U) ;
	CHECK (sf_timing_table_find (&fallback_table, 3)->suspended_ns_total
			== 45 * S_NS_U) ;

	sf_timing_table_dump (&table, stdout) ;
} /* test_sleep_wake */


static void
test_monotonic_wrap (void)
{
	SfTimingTable table ;
	SfTimingVerdict verdict ;
	const SfTimingSession *row ;
	const uint64_t wrap_start = UINT64_MAX - 5 * S_NS_U ;
	const int64_t local_base = 1700000000LL * S_NS ;
	int wrap_events = 0 ;
	int i ;

	printf ("Test: boundary 3/4 - monotonic clock wraparound at UINT64_MAX\n") ;

	sf_timing_table_init (&table, 0, 0, NULL, NULL) ;

	CHECK (sf_timing_advance (&table, 3,
			SMP(wrap_start, local_base, wrap_start, 0),
			MS_NS_U, &verdict) == 0) ;

	for (i = 1 ; i <= 6000 ; i++)
	{
		uint64_t mono = wrap_start + (uint64_t) i * MS_NS_U ;
		int64_t local = local_base + (int64_t) i * MS_NS ;

		CHECK (sf_timing_advance (&table, 3,
				SMP(mono, local, mono, 0), MS_NS_U, &verdict) == 0) ;
		CHECK (verdict.monotonic_delta_ns == MS_NS_U) ;
		CHECK (verdict.suspend_delta_ns == 0) ;
		CHECK ((verdict.events & (SF_TIMING_EVT_LOCAL_JUMP_FORWARD
				| SF_TIMING_EVT_LOCAL_JUMP_BACKWARD | SF_TIMING_EVT_SUSPEND
				| SF_TIMING_EVT_TIMEZONE_SHIFT)) == 0) ;
		if ((verdict.events & SF_TIMING_EVT_MONO_WRAP) != 0)
			wrap_events++ ;
	}

	CHECK (wrap_events == 1) ;
	row = sf_timing_table_find (&table, 3) ;
	CHECK (row->wrap_count == 1) ;
	CHECK (row->advance_count == 6001) ;
	CHECK (row->monotonic_elapsed_ns == 6000 * MS_NS_U) ;
	CHECK (row->deviation_ns == 0) ;
	CHECK (row->suspended_ns_total == 0) ;

	CHECK (sf_timing_wrap_delta_u64 (1000, UINT64_MAX - 100) == 1101) ;
	CHECK (sf_timing_wrap_delta_u64 (5000, 1000) == 4000) ;

	sf_timing_table_dump (&table, stdout) ;
} /* test_monotonic_wrap */


static void
test_timezone_switch (void)
{
	SfTimingTable table ;
	SfTimingTable unknown_tz_table ;
	SfTimingTable negative_tz_table ;
	SfTimingVerdict verdict ;
	const SfTimingSession *row ;
	const int64_t offset_cn = 8 * HOUR_NS ;
	const int64_t offset_utc = 0 ;
	const int64_t offset_tokyo = 9 * HOUR_NS ;
	const int64_t offset_west = -5 * HOUR_NS ;
	uint64_t mono, boot ;
	int64_t realtime, local, offset ;
	int i ;

	printf ("Test: boundary 4/4 - timezone switch (+08:00 -> +00:00 -> +09:00)\n") ;

	sf_timing_table_init (&table, 10 * MS_NS, 500000, NULL, NULL) ;

	mono = 400 * S_NS_U ;
	boot = mono ;
	realtime = 1700000000LL * S_NS ;
	offset = offset_cn ;
	local = realtime + offset ;

	CHECK (sf_timing_advance (&table, 4,
			SMP(mono, local, boot, offset), MS_NS_U, &verdict) == 0) ;

	for (i = 0 ; i < 30 ; i++)
	{
		mono += MS_NS_U ;
		boot += MS_NS_U ;
		realtime += MS_NS ;
		local = realtime + offset ;
		CHECK (sf_timing_advance (&table, 4,
				SMP(mono, local, boot, offset), MS_NS_U, &verdict) == 0) ;
		CHECK (verdict.events == 0) ;
	}
	row = sf_timing_table_find (&table, 4) ;
	CHECK (row->timezone_shift_count == 0) ;
	CHECK (row->deviation_ns == 0) ;

	mono += MS_NS_U ;
	boot += MS_NS_U ;
	realtime += MS_NS ;
	offset = offset_utc ;
	local = realtime + offset ;
	CHECK (sf_timing_advance (&table, 4,
			SMP(mono, local, boot, offset), MS_NS_U, &verdict) == 0) ;
	CHECK ((verdict.events & SF_TIMING_EVT_TIMEZONE_SHIFT) != 0) ;
	CHECK (verdict.timezone_shift_ns == -offset_cn) ;
	CHECK (verdict.jump_ns == 0) ;
	CHECK ((verdict.events & SF_TIMING_EVT_LOCAL_JUMP_BACKWARD) == 0) ;

	row = sf_timing_table_find (&table, 4) ;
	CHECK (row->timezone_shift_count == 1) ;
	CHECK (row->jump_backward_count == 0) ;
	CHECK (row->timezone_shift_total_ns == -offset_cn) ;
	CHECK (row->deviation_ns == -8LL * HOUR_NS) ;
	CHECK (row->monotonic_elapsed_ns == 31 * MS_NS_U) ;

	mono += MS_NS_U ;
	boot += MS_NS_U ;
	realtime += MS_NS ;
	offset = offset_tokyo ;
	local = realtime + offset ;
	CHECK (sf_timing_advance (&table, 4,
			SMP(mono, local, boot, offset), MS_NS_U, &verdict) == 0) ;
	CHECK ((verdict.events & SF_TIMING_EVT_TIMEZONE_SHIFT) != 0) ;
	CHECK (verdict.timezone_shift_ns == offset_tokyo) ;
	CHECK (verdict.jump_ns == 0) ;
	CHECK ((verdict.events & SF_TIMING_EVT_LOCAL_JUMP_FORWARD) == 0) ;

	row = sf_timing_table_find (&table, 4) ;
	CHECK (row->timezone_shift_count == 2) ;
	CHECK (row->jump_forward_count == 0) ;
	CHECK (row->timezone_shift_total_ns == offset_tokyo - offset_cn) ;
	CHECK (row->deviation_ns == HOUR_NS) ;
	CHECK (row->deviation_ns == (int64_t) row->suspended_ns_total
			+ row->timezone_shift_total_ns + row->jump_total_ns) ;
	CHECK (row->monotonic_elapsed_ns == 32 * MS_NS_U) ;

	sf_timing_table_init (&unknown_tz_table, 10 * MS_NS, 500000, NULL, NULL) ;
	mono = 10 * S_NS_U ;
	boot = mono ;
	local = 1700000000LL * S_NS ;
	CHECK (sf_timing_advance (&unknown_tz_table, 5,
			SMP(mono, local, boot, SF_TIMING_OFFSET_UNKNOWN),
			MS_NS_U, &verdict) == 0) ;
	mono += MS_NS_U ;
	boot += MS_NS_U ;
	local += MS_NS + 3LL * HOUR_NS ;
	CHECK (sf_timing_advance (&unknown_tz_table, 5,
			SMP(mono, local, boot, SF_TIMING_OFFSET_UNKNOWN),
			MS_NS_U, &verdict) == 0) ;
	CHECK ((verdict.events & SF_TIMING_EVT_LOCAL_JUMP_FORWARD) != 0) ;
	CHECK (verdict.jump_ns == 3LL * HOUR_NS) ;

	sf_timing_table_init (&negative_tz_table, 10 * MS_NS, 500000, NULL, NULL) ;
	mono = 11 * S_NS_U ;
	boot = mono ;
	realtime = 1700000000LL * S_NS ;
	offset = offset_west ;
	local = realtime + offset ;
	CHECK (sf_timing_advance (&negative_tz_table, 8,
			SMP(mono, local, boot, offset), MS_NS_U, &verdict) == 0) ;
	mono += MS_NS_U ;
	boot += MS_NS_U ;
	realtime += MS_NS ;
	offset = offset_utc ;
	local = realtime + offset ;
	CHECK (sf_timing_advance (&negative_tz_table, 8,
			SMP(mono, local, boot, offset), MS_NS_U, &verdict) == 0) ;
	CHECK ((verdict.events & SF_TIMING_EVT_TIMEZONE_SHIFT) != 0) ;
	CHECK (verdict.timezone_shift_ns == -offset_west) ;
	CHECK (verdict.jump_ns == 0) ;
	CHECK (sf_timing_table_find (&negative_tz_table, 8)->timezone_shift_count == 1) ;

	sf_timing_table_dump (&table, stdout) ;
} /* test_timezone_switch */


static void
test_drift_and_alarm (void)
{
	SfTimingTable table ;
	SfTimingVerdict verdict ;
	SfTimingVerdict crossing_verdict = { 0 } ;
	int have_crossing = 0 ;
	const SfTimingSession *row ;
	uint64_t mono, boot ;
	int64_t local ;
	int i ;

	printf ("Test: deviation detection - drifting local base raises alarm once\n") ;

	g_alarm_count = 0 ;
	memset (g_alarms, 0, sizeof (g_alarms)) ;

	sf_timing_table_init (&table, 10 * MS_NS, MS_NS, record_alarm, NULL) ;

	mono = 1 * S_NS_U ;
	boot = mono ;
	local = 1700000000LL * S_NS ;

	CHECK (sf_timing_advance (&table, 6,
			SMP(mono, local, boot, 0), MS_NS_U, &verdict) == 0) ;

	for (i = 1 ; i <= 200 ; i++)
	{
		mono += MS_NS_U ;
		boot += MS_NS_U ;
		local += MS_NS + 100000 ;
		CHECK (sf_timing_advance (&table, 6,
				SMP(mono, local, boot, 0), MS_NS_U, &verdict) == 0) ;
		if (g_alarm_count == 1 && !have_crossing)
		{
			crossing_verdict = verdict ;
			have_crossing = 1 ;
		}
	}

	CHECK (g_alarm_count == 1) ;
	CHECK (g_alarms [0].session == 6) ;
	CHECK (g_alarms [0].deviation_ns > 10 * MS_NS) ;
	CHECK ((g_alarms [0].events & SF_TIMING_EVT_ANOMALY) != 0) ;
	CHECK (have_crossing) ;
	CHECK ((crossing_verdict.events & SF_TIMING_EVT_ANOMALY) != 0) ;
	CHECK (crossing_verdict.deviation_ns > 10 * MS_NS) ;

	row = sf_timing_table_find (&table, 6) ;
	CHECK (row->deviation_ns == 200 * 100000) ;
	CHECK (row->out_of_bounds == 0) ;

	for (i = 0 ; i < 50 ; i++)
	{
		mono += MS_NS_U ;
		boot += MS_NS_U ;
		local += MS_NS ;
		CHECK (sf_timing_advance (&table, 6,
				SMP(mono, local, boot, 0), MS_NS_U, &verdict) == 0) ;
	}
	CHECK (g_alarm_count == 1) ;
	CHECK (sf_timing_table_find (&table, 6)->deviation_ns == 200 * 100000) ;

	sf_timing_table_dump (&table, stdout) ;
} /* test_drift_and_alarm */


static void
test_real_clock_smoke (void)
{
	SfTimingTable table ;
	SfTimingVerdict verdict ;
	SfTimingSample sample ;
	const SfTimingSession *row ;

	printf ("Test: real clock sampler / sf_timing_advance_now smoke\n") ;

	sf_timing_table_init (&table, 0, 0, NULL, NULL) ;

	CHECK (sf_timing_clock_sample (&sample) == 0) ;
	CHECK (sample.monotonic_ns > 0) ;
	printf ("  sample: mono=%llu ns local=%lld ns boot=%llu ns tz=%lld ns\n",
			(unsigned long long) sample.monotonic_ns,
			(long long) sample.local_ns,
			(unsigned long long) sample.boot_ns,
			(long long) sample.tz_offset_ns) ;

	CHECK (sf_timing_advance_now (&table, 1, MS_NS_U, &verdict) == 0) ;
	CHECK (sf_timing_advance_now (&table, 1, MS_NS_U, &verdict) == 0) ;
	row = sf_timing_table_find (&table, 1) ;
	CHECK (row != NULL && row->advance_count == 2) ;
	CHECK (row->monotonic_ns > 0) ;

	sf_timing_table_dump (&table, stdout) ;
} /* test_real_clock_smoke */


static void
test_performance_budget (void)
{
	SfTimingTable table ;
	SfTimingVerdict verdict ;
	enum { ITERS = 20000, ROUNDS = 5 } ;
	double best_ns_per_advance = 1.0e18 ;
	uint64_t sink = 0 ;
	int round, i ;

	printf ("Test: performance budget (1000 advances judgment <= 0.3 ms)\n") ;

	for (round = 0 ; round < ROUNDS ; round++)
	{
		uint64_t t0, t1 ;

		sf_timing_table_init (&table,
				SF_TIMING_DEFAULT_DEVIATION_LIMIT_NS,
				SF_TIMING_DEFAULT_STEP_TOLERANCE_NS, NULL, NULL) ;

		t0 = bench_now_ns () ;
		for (i = 0 ; i < ITERS ; i++)
		{
			SfTimingSample s ;
			s.monotonic_ns = 1000000000ULL + (uint64_t) i * MS_NS_U ;
			s.local_ns = 1700000000LL * S_NS + (int64_t) i * MS_NS ;
			s.boot_ns = s.monotonic_ns ;
			s.tz_offset_ns = 0 ;

			if (sf_timing_advance (&table, 1, &s, MS_NS_U, &verdict) != 0)
			{
				CHECK (0) ;
				break ;
			}
			sink += verdict.events ;
		}
		t1 = bench_now_ns () ;

		{
			double ns_per_advance = (double) (t1 - t0) / (double) ITERS ;
			if (ns_per_advance < best_ns_per_advance)
				best_ns_per_advance = ns_per_advance ;
		}
	}

	{
		double cost_1000_ms = best_ns_per_advance * 1000.0 / 1.0e6 ;
		printf ("  best %.1f ns/advance -> 1000 advances cost %.4f ms "
				"(budget 0.3000 ms); sink=%llu\n",
				best_ns_per_advance, cost_1000_ms,
				(unsigned long long) sink) ;
		CHECK (cost_1000_ms <= 0.3) ;
	}
} /* test_performance_budget */


int
main (void)
{
	test_ledger_table () ;
	test_system_clock_jump () ;
	test_sleep_wake () ;
	test_monotonic_wrap () ;
	test_timezone_switch () ;
	test_drift_and_alarm () ;
	test_real_clock_smoke () ;
	test_performance_budget () ;

	printf ("\n%d checks, %d failure(s)\n", g_checks, g_failures) ;
	if (g_failures == 0)
	{
		printf ("All timing sync tests PASSED.\n") ;
		return 0 ;
	}

	printf ("timing sync test(s) FAILED.\n") ;
	return 1 ;
} /* main */
