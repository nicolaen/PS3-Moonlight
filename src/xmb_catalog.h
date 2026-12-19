#ifndef XMB_CATALOG_H
#define XMB_CATALOG_H

#include "handshake.h"

/** Write the XMB Games cache for this paired host, including box art.
 *  A failure must not affect connect or the in-app UI. */
int hv_sync_xmb_catalog(handshake_info_t *info);

/** Remove this host from xmb/hosts.ini and delete its xmb/<host_id> files. */
void xmb_catalog_remove_host(const char *address);

#endif
