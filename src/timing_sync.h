/*
** Timing base monotonicization and deviation detection for beat-synchronized
** playback.
**
** Beat synchronization driven from the system local (wall) clock runs at the
** wrong speed after a timezone change and is corrupted by manual system time
** jumps and by sleep/resume gaps. This module replaces that time base with a
** monotonic clock and keeps a per-session ledger that records both time bases
** plus the accumulated suspend duration.
**
** Requirement mapping:
**   playback session -> SfTimingSession.session_id
**   monotonic instant -> SfTimingSession.monotonic_ns
**   local instant -> SfTimingSession.local_ns
**   suspend total -> SfTimingSession.suspended_ns_total
**   update each advance -> sf_timing_advance() rewrites the row
**   deviation detection -> SfTimingVerdict events + alarm callback
**   performance gate -> tests/timing_sync_test.c (1000 advances <= 0.3 ms)
**
** Interval accounting (nanoseconds; the hot path is integer only):
**   dm   = wrap-safe monotonic delta (CLOCK_MONOTONIC)
**   db   = wrap-safe suspend-aware boot delta (CLOCK_BOOTTIME)
**   dl   = signed local wall-timeline delta (CLOCK_REALTIME + UTC offset)
**   tz   = change of the UTC offset between advances
**   susp = db - dm (time spent suspended; 0 without a boot clock)
**   jump = dl - dm - tz - susp (residual local clock step)
**
** Every local-base discontinuity therefore decomposes as
**   dl - dm = susp + tz + jump
** so system time jumps, sleep/wake, monotonic wraparound and timezone
** switches are detected separately and never perturb the monotonic beat base.
*/

#ifndef SF_TIMING_SYNC_H
#define SF_TIMING_SYNC_H

#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C"
{
#endif

/** Maximum number of playback sessions tracked in one SfTimingTable. */
#define SF_TIMING_MAX_SESSIONS 16

/** Default threshold for the per-advance monotonic step error (2 ms). */
#define SF_TIMING_DEFAULT_STEP_TOLERANCE_NS 2000000

/** Default |cumulative local-minus-monotonic deviation| that raises an alarm (50 ms). */
#define SF_TIMING_DEFAULT_DEVIATION_LIMIT_NS 50000000

/** Gaps shorter than this are not booked as suspend intervals (100 ms). */
#define SF_TIMING_DEFAULT_SUSPEND_MIN_NS 100000000

/** Sentinel for SfTimingSample.tz_offset_ns when the timezone offset is unknown. */
#define SF_TIMING_OFFSET_UNKNOWN INT64_MIN

/** Sentinel for SfTimingSample.boot_ns when no suspend-aware boot clock is available. */
#define SF_TIMING_CLOCK_NO_BOOT UINT64_MAX

/** Event flags reported by sf_timing_advance() in SfTimingVerdict.events. */
enum SfTimingEvent
{
	SF_TIMING_EVT_START = 1u << 0,               /**< first advance of a new/reset session */
	SF_TIMING_EVT_MONO_WRAP = 1u << 1,           /**< monotonic counter wrapped */
	SF_TIMING_EVT_LOCAL_JUMP_FORWARD = 1u << 2,  /**< local clock stepped forward */
	SF_TIMING_EVT_LOCAL_JUMP_BACKWARD = 1u << 3, /**< local clock stepped backward */
	SF_TIMING_EVT_SUSPEND = 1u << 4,             /**< sleep/resume gap detected and booked */
	SF_TIMING_EVT_TIMEZONE_SHIFT = 1u << 5,      /**< UTC offset changed (timezone switch) */
	SF_TIMING_EVT_STEP_DEVIATION = 1u << 6,      /**< monotonic interval differs from nominal step */
	SF_TIMING_EVT_ANOMALY = 1u << 7              /**< composite: at least one detection fired */
} ;

/** Identifier of a playback session (caller-assigned, e.g. a file/stream handle). */
typedef uint32_t SfTimingSessionId ;

/**
** One clock sample for an advance. All values are nanoseconds.
** The fields are injected so the boundary cases (jump, suspend, wrap, TZ)
** can be tested deterministically without touching the system clocks.
*/
typedef struct SfTimingSample
{
	uint64_t monotonic_ns ;   /**< CLOCK_MONOTONIC reading in the raw wrap domain */
	int64_t local_ns ;        /**< local wall timeline: CLOCK_REALTIME ns + UTC offset ns */
	uint64_t boot_ns ;        /**< CLOCK_BOOTTIME reading, or SF_TIMING_CLOCK_NO_BOOT */
	int64_t tz_offset_ns ;    /**< UTC offset of local_ns, or SF_TIMING_OFFSET_UNKNOWN */
} SfTimingSample ;

/** Result of one judgment; every delta describes the interval since the previous advance. */
typedef struct SfTimingVerdict
{
	uint32_t events ;                /**< bitmask of SfTimingEvent flags */
	uint64_t monotonic_delta_ns ;    /**< wrap-safe dm */
	int64_t local_delta_ns ;         /**< signed dl */
	uint64_t suspend_delta_ns ;      /**< suspend booked for this interval */
	int64_t timezone_shift_ns ;      /**< tz offset change this interval */
	int64_t jump_ns ;                /**< residual local clock step (forward positive) */
	int64_t step_error_ns ;          /**< dm - nominal_step_ns */
	int64_t deviation_ns ;           /**< cumulative local-minus-monotonic bias */
} SfTimingVerdict ;

/**
** One row of the session ledger:
** "playback session - monotonic instant - local instant - suspended cumulative".
** The four headline columns are session_id, monotonic_ns, local_ns and
** suspended_ns_total; they are rewritten by every sf_timing_advance() call.
*/
typedef struct SfTimingSession
{
	SfTimingSessionId session_id ;   /**< playback session identifier */
	int active ;                     /**< non-zero once the row is in use */

	/* ---- the required ledger columns, updated on every advance ---- */
	uint64_t monotonic_ns ;          /**< latest monotonic instant */
	int64_t local_ns ;               /**< latest local wall timeline instant */
	uint64_t suspended_ns_total ;    /**< cumulative suspend duration */

	/* ---- progress and cumulative accounting ---- */
	uint32_t advance_count ;         /**< number of advances processed */
	uint64_t monotonic_start_ns ;    /**< monotonic instant at session start */
	int64_t local_start_ns ;         /**< local instant at session start */
	uint64_t monotonic_elapsed_ns ;  /**< wrap-corrected cumulative monotonic time */
	int64_t local_elapsed_ns ;       /**< signed cumulative local time */
	int64_t timezone_shift_total_ns ;/**< cumulative UTC offset change */
	int64_t jump_total_ns ;          /**< cumulative residual local clock steps */
	int64_t deviation_ns ;           /**< local_elapsed_ns - monotonic_elapsed_ns */

	/* ---- boundary event counters ---- */
	uint32_t wrap_count ;
	uint32_t jump_forward_count ;
	uint32_t jump_backward_count ;
	uint32_t suspend_count ;
	uint32_t timezone_shift_count ;
	uint32_t step_deviation_count ;
	int out_of_bounds ;              /**< latest advance carried an anomaly */
	int deviation_alarm_latched ;    /**< hysteresis latch for the cumulative alarm */

	/* ---- internal delta state ---- */
	int64_t tz_offset_ns ;
	uint64_t last_monotonic_ns ;
	int64_t last_local_ns ;
	uint64_t last_boot_ns ;
	uint64_t nominal_step_ns ;
} SfTimingSession ;

/** Alarm callback invoked on every advance that detects an anomaly. */
typedef void (*SfTimingAlarmFn) (SfTimingSessionId session_id, uint32_t events,
		int64_t deviation_ns, void *user_data) ;

/** The session table: a fixed array of ledger rows plus judgment configuration. */
typedef struct SfTimingTable
{
	SfTimingSession sessions [SF_TIMING_MAX_SESSIONS] ;
	int64_t deviation_limit_ns ;     /**< cumulative/jump report threshold */
	int64_t step_tolerance_ns ;      /**< allowed |dm - nominal_step| */
	uint64_t suspend_min_ns ;        /**< minimum gap booked as suspend */
	SfTimingAlarmFn alarm ;          /**< may be NULL */
	void *alarm_user_data ;
} SfTimingTable ;

/**
** Initialize a table. Pass 0 for any threshold to select the default.
** The alarm callback may be NULL.
*/
void sf_timing_table_init (SfTimingTable *table, int64_t deviation_limit_ns,
		int64_t step_tolerance_ns, SfTimingAlarmFn alarm, void *user_data) ;

/**
** Run one timing judgment for a session and update its ledger row in place.
** O(1), no allocation and no syscall; safe for a 1 kHz advance loop.
** A new session id allocates a fresh row; a full table returns -1.
** @param nominal_step_ns Expected monotonic spacing between advances
**        (e.g. 1,000,000 for a 1 kHz scheduler tick); 0 disables step checks.
** @param verdict Optional output of the per-interval decomposition.
** @return 0 on success, -1 on invalid arguments or a full table.
*/
int sf_timing_advance (SfTimingTable *table, SfTimingSessionId session_id,
		const SfTimingSample *sample, uint64_t nominal_step_ns,
		SfTimingVerdict *verdict) ;

/** Sample the platform clocks and run sf_timing_advance(). */
int sf_timing_advance_now (SfTimingTable *table, SfTimingSessionId session_id,
		uint64_t nominal_step_ns, SfTimingVerdict *verdict) ;

/**
** Fill @p sample from the platform clocks: CLOCK_MONOTONIC as the master
** base, CLOCK_BOOTTIME for suspend accounting (where available), and
** CLOCK_REALTIME plus the current UTC offset for the local timeline.
** @return 0 on success, -1 if no monotonic clock is available.
*/
int sf_timing_clock_sample (SfTimingSample *sample) ;

/** Return the row for a session, or NULL if the id is not tracked. */
const SfTimingSession * sf_timing_table_find (const SfTimingTable *table,
		SfTimingSessionId session_id) ;

/** Reset one session's ledger (e.g. playback restart or file switch). */
void sf_timing_session_reset (SfTimingTable *table, SfTimingSessionId session_id) ;

/** Remove all session rows while keeping the table configuration. */
void sf_timing_table_clear (SfTimingTable *table) ;

/** Print the "session / monotonic / local / suspended cumulative" ledger. */
void sf_timing_table_dump (const SfTimingTable *table, FILE *stream) ;

/** Human-readable name for a single SfTimingEvent flag. */
const char * sf_timing_event_name (uint32_t event) ;

/** Wrap-safe unsigned delta: (uint64_t)(now - previous) modulo 2^64. */
uint64_t sf_timing_wrap_delta_u64 (uint64_t now, uint64_t previous) ;

#ifdef __cplusplus
}
#endif

#endif /* SF_TIMING_SYNC_H */
