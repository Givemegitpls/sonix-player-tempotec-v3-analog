#define _GNU_SOURCE 1

#include "socks5.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

static void set_err(char *err, size_t size, const char *text) {
	if (err && size) {
		snprintf(err, size, "%s", text);
	}
}

bool socks5_parse_proxy(const char *url, char *host, size_t host_size, int *port) {
	if (!url || !host || host_size == 0 || !port) {
		return false;
	}
	host[0] = '\0';
	*port = 1080;
	const char *rest = NULL;
	if (strncasecmp(url, "socks5://", 9) == 0) {
		rest = url + 9;
	} else if (strncasecmp(url, "socks5h://", 10) == 0) {
		rest = url + 10;
	} else {
		return false;
	}
	if (!rest[0]) {
		return false;
	}

	const char *colon = strrchr(rest, ':');
	const char *slash = strchr(rest, '/');
	if (slash && (!colon || slash < colon)) {
		colon = NULL; // a trailing path, no port
	}
	size_t host_len;
	int value = 1080;
	if (colon) {
		host_len = (size_t)(colon - rest);
		if (colon[1] == '\0') {
			return false;
		}
		char *end = NULL;
		long parsed = strtol(colon + 1, &end, 10);
		if (!end || *end != '\0' || parsed < 1 || parsed > 65535) {
			return false;
		}
		value = (int)parsed;
	} else {
		const char *end = slash ? slash : rest + strlen(rest);
		host_len = (size_t)(end - rest);
	}
	if (host_len == 0 || host_len >= host_size) {
		return false;
	}
	memcpy(host, rest, host_len);
	host[host_len] = '\0';
	*port = value;
	return true;
}

static bool send_all(int fd, const void *buf, size_t len) {
	const unsigned char *p = buf;
	while (len > 0) {
		ssize_t n = send(fd, p, len, MSG_NOSIGNAL);
		if (n < 0 && errno == EINTR) {
			continue;
		}
		if (n <= 0) {
			return false;
		}
		p += n;
		len -= (size_t)n;
	}
	return true;
}

static bool recv_all(int fd, void *buf, size_t len) {
	unsigned char *p = buf;
	while (len > 0) {
		ssize_t n = recv(fd, p, len, 0);
		if (n < 0 && errno == EINTR) {
			continue;
		}
		if (n <= 0) {
			return false;
		}
		p += n;
		len -= (size_t)n;
	}
	return true;
}

int socks5_connect(const char *proxy_host, int proxy_port, const char *target_host, int target_port, int timeout_secs,
				   char *err, size_t err_size) {
	set_err(err, err_size, "proxy unavailable");
	if (!proxy_host || !proxy_host[0] || proxy_port < 1 || proxy_port > 65535 || !target_host || !target_host[0] ||
		target_port < 1 || target_port > 65535) {
		set_err(err, err_size, "bad proxy or target");
		return -1;
	}

	char service[16];
	snprintf(service, sizeof(service), "%d", proxy_port);
	struct addrinfo hints;
	memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;
	struct addrinfo *list = NULL;
	if (getaddrinfo(proxy_host, service, &hints, &list) != 0 || !list) {
		set_err(err, err_size, "proxy name does not resolve");
		return -1;
	}

	int fd = -1;
	for (struct addrinfo *a = list; a; a = a->ai_next) {
		fd = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
		if (fd < 0) {
			continue;
		}
		struct timeval tv = {.tv_sec = timeout_secs, .tv_usec = 0};
		setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
		setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
		if (connect(fd, a->ai_addr, a->ai_addrlen) == 0) {
			break;
		}
		close(fd);
		fd = -1;
	}
	freeaddrinfo(list);
	if (fd < 0) {
		set_err(err, err_size, "proxy refused the connection");
		return -1;
	}

	// Greeting: version 5, one method, no authentication.
	const unsigned char greeting[3] = {0x05, 0x01, 0x00};
	unsigned char reply[2];
	if (!send_all(fd, greeting, sizeof(greeting)) || !recv_all(fd, reply, sizeof(reply))) {
		set_err(err, err_size, "proxy did not answer");
		close(fd);
		return -1;
	}
	if (reply[0] != 0x05 || reply[1] != 0x00) {
		set_err(err, err_size, "proxy refused authentication (no-auth not offered)");
		close(fd);
		return -1;
	}

	// CONNECT. An IPv4 literal goes as ATYP 1; every name goes as a name, so
	// the proxy resolves it, not this device.
	unsigned char request[4 + 1 + 255 + 2];
	size_t used = 0;
	request[used++] = 0x05;
	request[used++] = 0x01; // CONNECT
	request[used++] = 0x00;
	struct in_addr addr4;
	if (inet_pton(AF_INET, target_host, &addr4) == 1) {
		request[used++] = 0x01;
		memcpy(request + used, &addr4, 4);
		used += 4;
	} else {
		size_t host_len = strlen(target_host);
		if (host_len == 0 || host_len > 255) {
			set_err(err, err_size, "target name too long for SOCKS5");
			close(fd);
			return -1;
		}
		request[used++] = 0x03;
		request[used++] = (unsigned char)host_len;
		memcpy(request + used, target_host, host_len);
		used += host_len;
	}
	request[used++] = (unsigned char)(target_port >> 8);
	request[used++] = (unsigned char)(target_port & 0xFF);
	if (!send_all(fd, request, used)) {
		set_err(err, err_size, "proxy rejected the request");
		close(fd);
		return -1;
	}

	unsigned char head[4];
	if (!recv_all(fd, head, sizeof(head)) || head[0] != 0x05) {
		set_err(err, err_size, "proxy sent a malformed reply");
		close(fd);
		return -1;
	}
	if (head[1] != 0x00) {
		set_err(err, err_size, "proxy could not reach the target");
		close(fd);
		return -1;
	}
	// Consume the bound address and port; the socket is a plain byte stream
	// from here on.
	size_t extra;
	switch (head[3]) {
	case 0x01:
		extra = 4 + 2;
		break;
	case 0x03: {
		unsigned char len = 0;
		if (!recv_all(fd, &len, 1)) {
			set_err(err, err_size, "proxy sent a truncated reply");
			close(fd);
			return -1;
		}
		extra = (size_t)len + 2;
		break;
	}
	case 0x04:
		extra = 16 + 2;
		break;
	default:
		set_err(err, err_size, "proxy sent an unknown address type");
		close(fd);
		return -1;
	}
	if (extra > 0) {
		unsigned char discard[260];
		if (extra > sizeof(discard) || !recv_all(fd, discard, extra)) {
			set_err(err, err_size, "proxy sent a truncated reply");
			close(fd);
			return -1;
		}
	}
	set_err(err, err_size, "");
	return fd;
}
