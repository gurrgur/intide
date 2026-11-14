/* SPDX-License-Identifier: MIT */
#ifndef WFDE_PERFORMANCE_INSPECTOR_H
#define WFDE_PERFORMANCE_INSPECTOR_H
#include <stdint.h>
#define WFDE_INSPECTOR_VERSION 1u
#define WFDE_INSPECTOR_MAGIC 0x57465049u
#define WFDE_INSPECTOR_FD_ENV "WFDE_INSPECTOR_FD"
#define WFDE_INSPECTOR_PATH "/usr/lib/labwc/performance-inspector"
#define WFDE_INSPECTOR_TEXT 128
/* Native endian, private same-host SOCK_SEQPACKET; exactly sizeof packet. */
enum wfde_inspector_type { WFDE_PI_HELLO=1, WFDE_PI_SURFACE, WFDE_PI_DESTROY,
 WFDE_PI_CALLBACK, WFDE_PI_COMMIT, WFDE_PI_READY, WFDE_PI_STATUS,
 WFDE_PI_CLIENT_HELLO=128 };
enum wfde_inspector_ready { WFDE_PI_UNKNOWN=0, WFDE_PI_SHM=1,
 WFDE_PI_EXPLICIT=2, WFDE_PI_IMPLICIT=3 };
enum wfde_inspector_flags { WFDE_PI_PAIRED=1u, WFDE_PI_BATCHED=2u,
 WFDE_PI_SUPERSEDED=4u, WFDE_PI_UNSOLICITED=8u, WFDE_PI_CACHED=16u,
 WFDE_PI_FENCE_ERROR=32u, WFDE_PI_LIMIT=64u,
 WFDE_PI_ROOT=128u, WFDE_PI_SUBSURFACE=256u, WFDE_PI_POPUP=512u };
struct wfde_inspector_packet {
 uint32_t magic, version, type, flags;
 uint64_t session, sequence, dropped, timestamp_ns;
 uint64_t client_id, surface_id, parent_id, view_id, sample_id;
 uint64_t callback_ns, commit_ns, ready_ns;
 uint32_t commit_seq, callback_count, ready_kind;
 int32_t pid;
 char app_id[WFDE_INSPECTOR_TEXT], title[WFDE_INSPECTOR_TEXT];
};
#endif
