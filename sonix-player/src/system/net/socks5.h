#ifndef SOCKS5_H
#define SOCKS5_H

#include <stdbool.h>
#include <stddef.h>

// A SOCKS5 CONNECT client for the player's HTTP layer. No authentication, and
// names go to the proxy as names (ATYP 3), so the lookup happens on the proxy's
// side of the tunnel -- which is the point when the proxy is a WireGuard
// endpoint and the reason a station or an API is only reachable through it.

// Parses "socks5://host[:port]" or "socks5h://host[:port]" into its parts.
// The default port is 1080. Returns false for any other scheme or a malformed
// address.
bool socks5_parse_proxy(const char *url, char *host, size_t host_size, int *port);

// Opens a TCP connection to `target_host:target_port` through the SOCKS5 proxy
// at `proxy_host:proxy_port`. Returns the connected socket, or -1 with a short
// reason in `err`.
int socks5_connect(const char *proxy_host, int proxy_port, const char *target_host, int target_port, int timeout_secs,
				   char *err, size_t err_size);

#endif /* SOCKS5_H */
