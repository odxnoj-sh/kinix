#include <netdb.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define UNIX_ERA 2208988800u

static int fail(const char *what)
{
	fprintf(stderr, "sntp: %s\n", what);
	return 1;
}

int main(int argc, char **argv)
{
	const char *server = argc > 1 ? argv[1] : "pool.ntp.org";
	struct addrinfo hint = { .ai_family = AF_INET, .ai_socktype = SOCK_DGRAM }, *found;
	uint8_t packet[48] = { 0x23 }, reply[48];
	if (argc > 2)
		return fail("usage: sntp [server]");
	if (getaddrinfo(server, "123", &hint, &found))
		return fail("cannot find the server");
	int s = socket(AF_INET, SOCK_DGRAM, 0);
	if (s < 0 || connect(s, found->ai_addr, found->ai_addrlen))
		return fail("no network");
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	memcpy(packet + 40, &now, 8);
	for (int attempt = 0; attempt < 3; attempt++) {
		struct pollfd ready = { s, POLLIN, 0 };
		if (write(s, packet, sizeof(packet)) != sizeof(packet))
			return fail("cannot send");
		if (poll(&ready, 1, 2000) < 1 || read(s, reply, sizeof(reply)) != sizeof(reply))
			continue;
		if ((reply[0] & 7) != 4 || reply[0] >> 6 == 3 || !reply[1] || memcmp(reply + 24, packet + 40, 8))
			continue;
		uint32_t seconds = (uint32_t)reply[40] << 24 | reply[41] << 16 | reply[42] << 8 | reply[43];
		struct timespec t = { seconds - UNIX_ERA, 0 };
		if (clock_settime(CLOCK_REALTIME, &t))
			return fail("cannot set the clock");
		fputs(asctime(gmtime(&t.tv_sec)), stdout);
		return 0;
	}
	return fail("no answer");
}
