// Host test for the SOCKS5 connector the HTTP layer uses when an addon sets a
// proxy: parsing, a domain CONNECT (ATYP 3), an IPv4 CONNECT (ATYP 1), a
// refused authentication and a refused CONNECT all behave, and the proxy
// failing refuses the connection rather than falling back.
//
//   gcc -Isonix-player sonix-player/tools/socks5_test.c sonix-player/src/system/net/socks5.c -lpthread -o /tmp/socks5_test
//   /tmp/socks5_test

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "src/system/net/socks5.h"

static int failures;

#define CHECK(cond, ...)                                                                                               \
	do {                                                                                                               \
		if (!(cond)) {                                                                                                 \
			failures++;                                                                                                \
			fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);                                                       \
			fprintf(stderr, __VA_ARGS__);                                                                              \
			fprintf(stderr, "\n");                                                                                     \
		}                                                                                                              \
	} while (0)

typedef struct {
	int listen_fd;
	int mode; // 0 ok, 1 auth refused, 2 connect refused
	unsigned char atyp;
	char domain[128];
	int port;
} server_t;

static int read_exact(int fd, void *buf, size_t len) {
	unsigned char *p = buf;
	while (len) {
		ssize_t n = recv(fd, p, len, 0);
		if (n <= 0) {
			return 0;
		}
		p += n;
		len -= (size_t)n;
	}
	return 1;
}

static int write_exact(int fd, const void *buf, size_t len) {
	const unsigned char *p = buf;
	while (len) {
		ssize_t n = send(fd, p, len, 0);
		if (n <= 0) {
			return 0;
		}
		p += n;
		len -= (size_t)n;
	}
	return 1;
}

static void *server_main(void *arg) {
	server_t *s = arg;
	int c = accept(s->listen_fd, NULL, NULL);
	if (c < 0) {
		return NULL;
	}
	unsigned char greeting[3];
	if (!read_exact(c, greeting, sizeof(greeting)) || greeting[0] != 5 || greeting[1] != 1 || greeting[2] != 0) {
		close(c);
		return NULL;
	}
	unsigned char gr[2] = {5, s->mode == 1 ? 0xFF : 0x00};
	write_exact(c, gr, sizeof(gr));
	if (s->mode == 1) {
		close(c);
		return NULL;
	}
	unsigned char head[4];
	if (!read_exact(c, head, sizeof(head)) || head[0] != 5 || head[1] != 1) {
		close(c);
		return NULL;
	}
	s->atyp = head[3];
	if (head[3] == 1) {
		unsigned char addr[6];
		read_exact(c, addr, sizeof(addr));
	} else if (head[3] == 3) {
		unsigned char len = 0;
		read_exact(c, &len, 1);
		unsigned char rest[258];
		read_exact(c, rest, (size_t)len + 2);
		memcpy(s->domain, rest, len);
		s->domain[len] = '\0';
		s->port = (rest[len] << 8) | rest[len + 1];
	}
	unsigned char rep[10] = {5, s->mode == 2 ? 0x05 : 0x00, 0, 1, 127, 0, 0, 1, 0, 0};
	write_exact(c, rep, sizeof(rep));
	if (s->mode == 0) {
		write_exact(c, "hi", 2);
	}
	close(c);
	return NULL;
}

static int start_listener(server_t *s, pthread_t *thread) {
	s->listen_fd = socket(AF_INET, SOCK_STREAM, 0);
	int one = 1;
	setsockopt(s->listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = 0};
	inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
	if (bind(s->listen_fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(s->listen_fd, 1) != 0) {
		return -1;
	}
	socklen_t len = sizeof(addr);
	getsockname(s->listen_fd, (struct sockaddr *)&addr, &len);
	int port = ntohs(addr.sin_port);
	pthread_create(thread, NULL, server_main, s);
	return port;
}

int main(void) {
	char host[96];
	int port = 0;
	CHECK(socks5_parse_proxy("socks5://127.0.0.1:1080", host, sizeof(host), &port) && strcmp(host, "127.0.0.1") == 0 &&
			  port == 1080,
		  "plain socks5 url");
	CHECK(socks5_parse_proxy("socks5h://localhost", host, sizeof(host), &port) && strcmp(host, "localhost") == 0 &&
			  port == 1080,
		  "socks5h default port");
	CHECK(!socks5_parse_proxy("http://127.0.0.1:8080", host, sizeof(host), &port), "http is not a socks5 proxy");

	// Domain: the proxy, not this host, resolves the name.
	{
		server_t s = {.mode = 0};
		pthread_t t;
		int pport = start_listener(&s, &t);
		CHECK(pport > 0, "listener");
		char err[64];
		int fd = socks5_connect("127.0.0.1", pport, "example.test", 443, 2, err, sizeof(err));
		CHECK(fd >= 0, "domain connect failed: %s", err);
		if (fd >= 0) {
			char buf[2];
			CHECK(recv(fd, buf, 2, MSG_WAITALL) == 2 && buf[0] == 'h' && buf[1] == 'i', "data after handshake");
			close(fd);
		}
		pthread_join(t, NULL);
		close(s.listen_fd);
		CHECK(s.atyp == 3 && strcmp(s.domain, "example.test") == 0 && s.port == 443,
			  "ATYP 3 expected (got %u, %s:%d)", s.atyp, s.domain, s.port);
	}

	// IPv4 literal goes as ATYP 1.
	{
		server_t s = {.mode = 0};
		pthread_t t;
		int pport = start_listener(&s, &t);
		char err[64];
		int fd = socks5_connect("127.0.0.1", pport, "1.2.3.4", 80, 2, err, sizeof(err));
		CHECK(fd >= 0, "ipv4 connect failed: %s", err);
		if (fd >= 0) {
			close(fd);
		}
		pthread_join(t, NULL);
		close(s.listen_fd);
		CHECK(s.atyp == 1, "ATYP 1 expected, got %u", s.atyp);
	}

	// Auth refused.
	{
		server_t s = {.mode = 1};
		pthread_t t;
		int pport = start_listener(&s, &t);
		char err[64];
		int fd = socks5_connect("127.0.0.1", pport, "example.test", 443, 2, err, sizeof(err));
		CHECK(fd < 0, "auth refused must fail");
		pthread_join(t, NULL);
		close(s.listen_fd);
	}

	// CONNECT refused by the proxy.
	{
		server_t s = {.mode = 2};
		pthread_t t;
		int pport = start_listener(&s, &t);
		char err[64];
		int fd = socks5_connect("127.0.0.1", pport, "example.test", 443, 2, err, sizeof(err));
		CHECK(fd < 0, "connect refused must fail");
		pthread_join(t, NULL);
		close(s.listen_fd);
	}

	// Dead proxy: refused, not direct.
	{
		int l = socket(AF_INET, SOCK_STREAM, 0);
		struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = 0};
		inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
		bind(l, (struct sockaddr *)&addr, sizeof(addr));
		socklen_t len = sizeof(addr);
		getsockname(l, (struct sockaddr *)&addr, &len);
		int dead_port = ntohs(addr.sin_port);
		close(l);
		char err[64];
		int fd = socks5_connect("127.0.0.1", dead_port, "example.test", 443, 2, err, sizeof(err));
		CHECK(fd < 0, "dead proxy must fail");
	}

	if (failures) {
		fprintf(stderr, "%d failure(s)\n", failures);
		return 1;
	}
	printf("socks5: parse, domain/IPv4 CONNECT, refusals and fail-closed passed.\n");
	return 0;
}
