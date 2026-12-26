#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int fail(const char *what)
{
	fprintf(stderr, "copycat: %s: %s\n", what, strerror(errno));
	return 1;
}

static int copy(int in, int out)
{
	static char buf[65536];
	ssize_t n;
	while ((n = read(in, buf, sizeof(buf))) > 0)
		for (ssize_t done = 0, put; done < n; done += put)
			if ((put = write(out, buf + done, n - done)) < 0)
				return -1;
	return n || fsync(out) ? -1 : 0;
}

int main(int argc, char **argv)
{
	char image[32], temp[PATH_MAX];
	if (argc != 3) {
		fputs("usage: copycat pid file\n", stderr);
		return 2;
	}
	snprintf(image, sizeof(image), "/proc/%s/image", argv[1]);
	int in = open(image, O_RDONLY);
	if (in < 0)
		return fail(argv[1]);
	if (snprintf(temp, sizeof(temp), "%s.%d", argv[2], getpid()) >= (int)sizeof(temp)) {
		errno = ENAMETOOLONG;
		return fail(argv[2]);
	}
	int out = open(temp, O_WRONLY | O_CREAT | O_EXCL, 0700);
	if (out < 0)
		return fail(argv[2]);
	if (copy(in, out) || rename(temp, argv[2])) {
		fail(argv[2]);
		unlink(temp);
		return 1;
	}
	return 0;
}
