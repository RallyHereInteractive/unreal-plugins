/*
 * gha2.h: RallyHere Game Host Adapter, v2 C ABI.  Contract C2 (draft 1, 2026-12-14).
 *
 * Exported by game-host-adapter.dll / libgame-host-adapter.so, the same file that also exports v1's rallyhere_* API.
 * Plain C99. No C++ references, bitfields or unions; every struct passed across the boundary starts with struct_size.
 *
 * ABI rules (docs/C2-api.md "ABI stability"):
 *   - gha2_abi_version() returns (major << 16) | minor. Major is 1 and only changes if the ABI is broken, which the
 *     rules below forbid. Minor grows whenever a function, enum value, config key or struct field is added.
 *   - Exported functions are never removed and their signatures never change. Struct fields are never removed,
 *     reordered or retyped; new fields go at the end and are only read if the caller's struct_size covers them.
 *   - Each function and field below carries the minor version that added it ("since 1.0").
 *   - Callers resolve functions by name at run time (the `gha2` Rust crate does). A function newer than the loaded
 *     library is simply absent; callers treat it as optional or require a minimum minor.
 *
 * Threading: functions taking a non-const gha2_adapter* must not run concurrently on one adapter (it may move
 * between threads). Functions taking const gha2_adapter* read immutable state and may run from any thread at any time,
 * as may gha2_abi_version, gha2_version_string, gha2_status_text and gha2_request_soft_stop. gha2_request_soft_stop only stores an atomic flag and is async-signal-safe.
 * The library never calls game code from its own threads: the log sink is only called inside gha2_tick and
 * gha2_adapter_create on the calling thread.
 *
 * Memory: strings in are UTF-8 (ptr, len) pairs and need not be NUL-terminated; the library copies what it keeps.
 * Strings out are NUL-terminated and owned by the library; the comment on each function says how long they live.
 * No function returns memory the caller must free, except handles freed by their own destroy function.
 */
#ifndef GHA2_H
#define GHA2_H

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#  define GHA2_IMPORT __declspec(dllimport)
#else
#  define GHA2_IMPORT __attribute__((visibility("default")))
#endif
#ifndef GHA2_API
#  define GHA2_API GHA2_IMPORT
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define GHA2_ABI_VERSION_MAJOR 1
#define GHA2_ABI_VERSION_MINOR 2

/* ---- Basic types (since 1.0) ------------------------------------------------------------------------------- */

typedef struct gha2_str { const char *ptr; size_t len; } gha2_str;         /* UTF-8, not NUL-terminated */
typedef struct gha2_kv { gha2_str key; gha2_str value; } gha2_kv;
typedef struct gha2_adapter gha2_adapter;                                    /* opaque */
typedef struct gha2_config gha2_config;                                      /* opaque */
typedef uint64_t gha2_registration;                                          /* 0 = none / adapter-wide */
typedef uint64_t gha2_op;                                                    /* 0 = no operation started */

typedef int32_t gha2_status;
enum {
    GHA2_OK = 0,
    GHA2_ERR_INVALID_ARGUMENT = 1,     /* null handle, bad UTF-8, struct_size too small, ... */
    GHA2_ERR_CONFIG = 2,               /* unknown key, bad value, missing required key; message names the key */
    GHA2_ERR_STATE = 3,                /* call not valid in the current state (e.g. ready before connect) */
    GHA2_ERR_CAPACITY = 4,             /* provider has no free registration slot */
    GHA2_ERR_NOT_SUPPORTED = 5,        /* provider or metrics backend does not support this */
    GHA2_ERR_NOT_FOUND = 6,            /* unknown registration, key, ... */
    GHA2_ERR_IO = 7,                   /* socket / file error */
    GHA2_ERR_HTTP = 8,                 /* provider HTTP call failed; event carries http_status */
    GHA2_ERR_PROTOCOL = 9,             /* provider answered something unparseable */
    GHA2_ERR_TIMEOUT = 10,
    GHA2_ERR_CANCELLED = 11,           /* adapter destroyed or shutting down */
    GHA2_ERR_AUTH = 12,                /* provider credentials rejected */
    GHA2_ERR_INTERNAL = 13             /* a bug, including a caught Rust panic; message has details */
};

/* (major << 16) | minor. */
GHA2_API uint32_t gha2_abi_version(void);
/* Semver plus build, e.g. "2.0.0+g1a2b3c4". Static, NUL-terminated. */
GHA2_API const char *gha2_version_string(void);
/* Static, NUL-terminated name such as "GHA2_ERR_CONFIG". Unknown codes give "GHA2_ERR_UNKNOWN". */
GHA2_API const char *gha2_status_text(gha2_status status);

/* ---- Logging (since 1.0) ---------------------------------------------------------------------------------- */

typedef enum gha2_log_level {
    GHA2_LOG_ERROR = 0, GHA2_LOG_WARN = 1, GHA2_LOG_INFO = 2, GHA2_LOG_DEBUG = 3, GHA2_LOG_TRACE = 4
} gha2_log_level;
/* Called only on the thread calling gha2_tick / gha2_adapter_create. `message` is valid during the call only. */
typedef void (*gha2_log_fn)(void *user, gha2_log_level level, gha2_str target, gha2_str message);

/* ---- Configuration (since 1.0) ---------------------------------------------------------------------------- */
/* Keys are the dotted names of docs/C2-api.md "Config namespace". Sources, lowest to highest precedence:
 * built-in defaults < gha2_config_set_default (since 1.2) < config file < GHA2_* environment
 * < gha2 command-line arguments < gha2_config_set. */

GHA2_API gha2_status gha2_config_create(gha2_config **out);
GHA2_API void gha2_config_destroy(gha2_config *config);
/* Set one key from a string; parsed and validated at gha2_adapter_create. */
GHA2_API gha2_status gha2_config_set(gha2_config *config, gha2_str key, gha2_str value);
/* Set a key only for when nobody else does: a config file, the environment, the command line and gha2_config_set all
 * override it, whatever the call order. For values a game or SDK supplies itself. Since 1.2. */
GHA2_API gha2_status gha2_config_set_default(gha2_config *config, gha2_str key, gha2_str value);
/* Read a TOML file. Unknown keys are errors. */
GHA2_API gha2_status gha2_config_load_file(gha2_config *config, gha2_str path);
/* Read GHA2_<KEY> variables (key upper-cased, '.' -> "__"), plus GHA2_CONFIG naming a file to load first. */
GHA2_API gha2_status gha2_config_load_env(gha2_config *config);
/* Scan a whole command line; only tokens "-gha2.<key>=<value>" or "--gha2.<key>=<value>" are read, everything
 * else (including v1 arguments) is ignored. "-gha2.config=<path>" loads a file first. */
GHA2_API gha2_status gha2_config_load_args(gha2_config *config, gha2_str command_line);

/* ---- Adapter lifecycle (since 1.0) ------------------------------------------------------------------------ */

typedef struct gha2_adapter_options {
    uint32_t struct_size;              /* sizeof(gha2_adapter_options) */
    gha2_log_fn log;                   /* may be NULL: logs go to stderr at log.level */
    void *log_user;
} gha2_adapter_options;

/* Validates the config (all errors at once in the log; the first is returned), starts the provider's I/O thread
 * and the metrics endpoint. Does not contact the provider yet. The config may be destroyed afterwards. */
GHA2_API gha2_status gha2_adapter_create(const gha2_config *config, const gha2_adapter_options *options,
                                         gha2_adapter **out);
/* Cancels outstanding operations, tells the provider the process is going away if the provider has such a call
 * (Agones: shutdown, bounded by shutdown.timeout_ms), stops threads, frees everything. NULL is ignored. */
GHA2_API void gha2_adapter_destroy(gha2_adapter *adapter);

/* Run due work: deliver finished I/O, renew reservations, poll for allocations, flush logs. Never blocks on the
 * network. Call every frame or at least every 100 ms. Health is reported by the I/O thread only while the last tick
 * was less than health.max_tick_gap_ms ago (0 = only from inside gha2_tick). */
GHA2_API gha2_status gha2_tick(gha2_adapter *adapter);

/* Asynchronous operations return an op id (non-zero) and later produce one GHA2_EVENT_OP_COMPLETED.
 * A synchronous failure (bad argument, wrong state) returns 0 and sets *status; then no event follows. */

/* Contact the provider (log in, register the process, check whether it is already allocated).
 * If the hosting system allocated this process before it started (today's Agones setup), connect is followed by
 * GHA2_EVENT_ALLOCATED for registration 1 without any ready call. */
GHA2_API gha2_op gha2_connect(gha2_adapter *adapter, gha2_status *status);

/* Name the provider in use ("agones", "sic", "multiplay", "i3d", "simulator", "local"). Static string. */
GHA2_API const char *gha2_provider_name(const gha2_adapter *adapter);
/* How many registrations the provider can hold at once (1 for every production provider today). */
GHA2_API uint32_t gha2_capacity(const gha2_adapter *adapter);

/* ---- Registrations: one per session the process serves (since 1.0) ---------------------------------------- */

typedef enum gha2_registration_state {
    GHA2_REG_IDLE = 0,                 /* created, not offered for allocation */
    GHA2_REG_READY = 1,                /* offered: the provider may allocate it */
    GHA2_REG_RESERVED = 2,             /* held back from allocation until a time or until released */
    GHA2_REG_ALLOCATED = 3,            /* the provider gave it a session; GHA2_EVENT_ALLOCATED was delivered */
    GHA2_REG_RELEASING = 4             /* release in progress; the id is invalid after its op completes */
} gha2_registration_state;

/* Add a registration. Fails with GHA2_ERR_CAPACITY when gha2_capacity() are in use. Registration ids are never
 * reused within an adapter; the first is 1. */
GHA2_API gha2_status gha2_registration_add(gha2_adapter *adapter, gha2_registration *out);
GHA2_API gha2_status gha2_registration_state_get(const gha2_adapter *adapter, gha2_registration reg,
                                                 gha2_registration_state *out);
/* Offer the registration for allocation. */
GHA2_API gha2_op gha2_ready(gha2_adapter *adapter, gha2_registration reg, gha2_status *status);
/* Hold the registration back from allocation. seconds = 0: until released or readied again (renewed
 * automatically while ticking); otherwise it returns to READY after `seconds` and GHA2_EVENT_RESERVATION_ENDED
 * is delivered. */
GHA2_API gha2_op gha2_reserve(gha2_adapter *adapter, gha2_registration reg, uint32_t seconds, gha2_status *status);
/* The game accepts the allocation delivered by GHA2_EVENT_ALLOCATED (records it in metrics, stops reservations). */
GHA2_API gha2_status gha2_allocation_accept(gha2_adapter *adapter, gha2_registration reg);
/* The game allocated the registration itself, typically to a session it created after gha2_reserve(.., 0, ..).
 * Valid from IDLE, READY or RESERVED: the registration becomes ALLOCATED and accepted, reservations stop, and the
 * hosting system is told if it has a call for it (Agones: POST /allocate). No GHA2_EVENT_ALLOCATED follows; the op
 * completes when the hosting system answered. If it fails, the registration stays ALLOCATED. Since 1.2. */
GHA2_API gha2_op gha2_self_allocate(gha2_adapter *adapter, gha2_registration reg, gha2_status *status);
/* The session is over. Single-session providers end the process's hosting (Agones: shutdown); multi-session
 * providers free the slot. The registration id is invalid once the op completes. */
GHA2_API gha2_op gha2_release(gha2_adapter *adapter, gha2_registration reg, gha2_status *status);

/* Ask for a soft stop as if the hosting system had (e.g. from a SIGTERM handler). Any thread, signal-safe. */
GHA2_API void gha2_request_soft_stop(gha2_adapter *adapter);

/* ---- Events (since 1.0) ----------------------------------------------------------------------------------- */

typedef enum gha2_event_kind {
    GHA2_EVENT_OP_COMPLETED = 1,       /* op, status, message, http_status */
    GHA2_EVENT_ALLOCATED = 2,          /* registration, values = allocation info (keys in docs/C2-api.md) */
    GHA2_EVENT_SOFT_STOP = 3,          /* registration = 0: the whole process should wind down */
    GHA2_EVENT_RESERVATION_ENDED = 4,  /* registration went back to READY */
    GHA2_EVENT_PROVIDER_LOST = 5,      /* the provider stopped answering past its failure limit; status, message */
    GHA2_EVENT_DEALLOCATED = 6         /* the provider took the session away (multi-session providers only) */
} gha2_event_kind;

/* Allocation info keys in GHA2_EVENT_ALLOCATED values (docs/C2-api.md). */
#define GHA2_ALLOC_ALLOCATION_ID "allocation_id"
#define GHA2_ALLOC_SESSION_ID "session_id"
#define GHA2_ALLOC_INSTANCE_ID "instance_id"
#define GHA2_ALLOC_PUBLIC_HOST "public_host"
#define GHA2_ALLOC_PUBLIC_PORT "public_port"
#define GHA2_ALLOC_PROVIDER_PREFIX "provider."

typedef struct gha2_event {
    uint32_t struct_size;              /* caller sets sizeof(gha2_event) before polling */
    uint32_t kind;                     /* gha2_event_kind; callers ignore kinds they do not know */
    gha2_op op;
    gha2_registration registration;
    gha2_status status;
    int32_t http_status;               /* 0 if not an HTTP failure */
    gha2_str message;                  /* empty if none */
    const gha2_kv *values;             /* allocation info etc.; values_len entries */
    size_t values_len;
} gha2_event;

/* Take the next event. Returns 1 and fills *out, or 0 when the queue is empty. Pointers in *out stay valid until
 * the next gha2_poll_event or gha2_adapter_destroy on this adapter. */
GHA2_API int gha2_poll_event(gha2_adapter *adapter, gha2_event *out);

/* ---- Hosting metadata (since 1.0) ------------------------------------------------------------------------- */
/* Adapter-wide, as the hosting systems hold them per process. Each set replaces the whole map and returns an op. */

typedef enum gha2_map_kind {
    GHA2_MAP_LABELS = 1, GHA2_MAP_ANNOTATIONS = 2, GHA2_MAP_ADDITIONAL_INFO = 3
} gha2_map_kind;
GHA2_API gha2_op gha2_map_set(gha2_adapter *adapter, gha2_map_kind which, const gha2_kv *entries, size_t len,
                              gha2_status *status);
/* Current map. *entries stays valid until the next gha2_map_get / gha2_map_set of the same kind or destroy. */
GHA2_API gha2_status gha2_map_get(gha2_adapter *adapter, gha2_map_kind which, const gha2_kv **entries,
                                  size_t *len);

/* Public address players connect to, as the provider reports it (or public.host / public.port config).
 * Strings live until destroy. Returns GHA2_ERR_NOT_FOUND before the provider has reported one. */
typedef struct gha2_endpoint {
    uint32_t struct_size;
    gha2_str host;
    uint16_t port;
} gha2_endpoint;
GHA2_API gha2_status gha2_public_endpoint(gha2_adapter *adapter, gha2_endpoint *out);

/* User agent the adapter sends, NUL-terminated, lives until destroy. */
GHA2_API const char *gha2_user_agent(const gha2_adapter *adapter);
/* Effective rallyhere.url (used by GHA's own SIC / simulator calls), or NULL if unset. Lives until destroy. */
GHA2_API const char *gha2_rallyhere_url(const gha2_adapter *adapter);

/* ---- Server stats and metrics (since 1.0) ----------------------------------------------------------------- */

/* Reported to the hosting system, A2S, and the Prometheus info metrics. A field is used only if its bit is set in
 * `provided` (GHA2_STATS_*). */
enum {
    GHA2_STATS_NAME = 1u << 0, GHA2_STATS_MAP = 1u << 1, GHA2_STATS_FOLDER = 1u << 2, GHA2_STATS_GAME = 1u << 3,
    GHA2_STATS_ID = 1u << 4, GHA2_STATS_PLAYERS = 1u << 5, GHA2_STATS_MAX_PLAYERS = 1u << 6,
    GHA2_STATS_BOTS = 1u << 7, GHA2_STATS_SERVER_TYPE = 1u << 8, GHA2_STATS_ENVIRONMENT = 1u << 9,
    GHA2_STATS_VISIBILITY = 1u << 10, GHA2_STATS_ANTICHEAT = 1u << 11, GHA2_STATS_VERSION = 1u << 12
};
typedef struct gha2_stats {
    uint32_t struct_size;
    uint32_t provided;                 /* GHA2_STATS_* bits */
    gha2_str name, map, folder, game, version;
    int32_t id;
    uint32_t players, max_players, bots;
    uint8_t server_type, environment, visibility, anticheat;
} gha2_stats;
GHA2_API gha2_op gha2_stats_set(gha2_adapter *adapter, gha2_registration reg, const gha2_stats *stats,
                                gha2_status *status);

/* Gauge in the Prometheus endpoint. labels may be NULL. */
GHA2_API gha2_status gha2_gauge_set(gha2_adapter *adapter, gha2_str name, const gha2_kv *labels, size_t labels_len,
                                    double value);
/* Opaque named blob reported to the hosting system where supported (v1 "arbitrary stats"). */
GHA2_API gha2_op gha2_stats_arbitrary(gha2_adapter *adapter, gha2_str name, gha2_str data, gha2_status *status);

/* Push-style metrics (statsd, graphite). */
typedef enum gha2_metric_type {
    GHA2_METRIC_COUNTER = 0, GHA2_METRIC_GAUGE = 1, GHA2_METRIC_TIMER = 2, GHA2_METRIC_SET = 3
} gha2_metric_type;
typedef enum gha2_metric_action_type {
    GHA2_ACTION_INCREMENT = 0, GHA2_ACTION_SET = 1, GHA2_ACTION_UNIQUE = 2
} gha2_metric_action_type;
typedef struct gha2_metric {
    uint32_t struct_size;
    uint32_t type;                     /* gha2_metric_type */
    gha2_str name, help;
    const gha2_kv *labels; size_t labels_len;
    uint32_t action;                   /* gha2_metric_action_type */
    double value;                      /* INCREMENT: change; SET: value */
    double sample_rate;                /* 0 or 1 = unsampled */
    gha2_str unique;                   /* UNIQUE */
    double timestamp;                  /* unix seconds; 0 = now */
} gha2_metric;
/* Record into the configured push backends (metrics.statsd.*, metrics.graphite.*). flush != 0 sends now. */
GHA2_API gha2_status gha2_metric_record(gha2_adapter *adapter, const gha2_metric *metric, int flush);
/* Bytes buffered for a backend that has no destination configured (for games that send them themselves).
 * Valid until the next call that records or reads metrics. */
typedef enum gha2_metric_backend { GHA2_BACKEND_STATSD = 0, GHA2_BACKEND_GRAPHITE = 1 } gha2_metric_backend;
GHA2_API gha2_status gha2_metric_take_output(gha2_adapter *adapter, gha2_metric_backend backend, gha2_str *out);

/* ---- Long loads (since 1.1) ------------------------------------------------------------------------------- */

typedef uint64_t gha2_load;                                                  /* 0 = none */

/* Declare that the game is about to stop calling gha2_tick for a long load (a map load on the game thread).
 * Until gha2_load_end, or until `max_ms` after this call, the I/O thread counts the process as alive and keeps
 * reporting health although no tick happens. `max_ms` is capped by health.max_load_ms; 0 = that cap.
 * Loads may nest or overlap: each has its own id and deadline, and the process counts as alive while any load is
 * inside its deadline. Once every load has ended or passed its deadline, normal hang detection applies again
 * (health.max_tick_gap_ms, counted from the last gha2_tick, gha2_load_begin or gha2_load_end): a load that never
 * ends looks like a hang once its deadline passes. Returns GHA2_ERR_NOT_SUPPORTED when health.max_load_ms is 0.
 * Same thread as gha2_tick. Only health sent from the I/O thread is held (Agones); see C2 for providers. */
GHA2_API gha2_status gha2_load_begin(gha2_adapter *adapter, uint32_t max_ms, gha2_load *out);
/* End a load. Ending one that passed its deadline is not an error (it is logged). An unknown or already ended
 * id gives GHA2_ERR_NOT_FOUND. */
GHA2_API gha2_status gha2_load_end(gha2_adapter *adapter, gha2_load load);

/* ---- Testing (since 1.0) ---------------------------------------------------------------------------------- */
/* Only the "local" provider: allocate `reg` now with the given allocation info, as a hosting system would. */
GHA2_API gha2_status gha2_local_allocate(gha2_adapter *adapter, gha2_registration reg, const gha2_kv *values,
                                         size_t len);

#ifdef __cplusplus
}
#endif
#endif /* GHA2_H */
