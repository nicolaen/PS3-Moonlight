#ifndef XMB_CATALOG_H
#define XMB_CATALOG_H

#include "handshake.h"

/** Write the XMB Games cache for this paired host, including box art.
 *  A failure must not affect connect or the in-app UI. */
int hv_sync_xmb_catalog(handshake_info_t *info);

/** Remove this host from xmb/hosts.ini and delete its xmb/<host_id> files. */
void xmb_catalog_remove_host(const char *address);

typedef struct {
    char address[64];
    char app_name[128];
    int app_id;
} xmb_direct_launch_t;

/** Read xmb/launch.ini once.
 *  Returns 1 after unlinking a file that is origin=xmb with an address and app id.
 *  Returns 0 when the file is missing.
 *  Returns 0 after unlinking a file that exists but is not a direct launch.
 *  Returns 0 without launching when the file cannot be removed. */
int xmb_take_direct_launch(xmb_direct_launch_t *out);

#endif
