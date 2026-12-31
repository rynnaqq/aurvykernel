// SPDX-License-Identifier: GPL-2.0
/* First program of tools/aurvy/test_boot.sh: says that the kernel runs, then switches off. */
static long sys(long n, long a, long b, long c, long d, long e)
{
	register long x8 asm("x8") = n;
	register long x0 asm("x0") = a;
	register long x1 asm("x1") = b;
	register long x2 asm("x2") = c;
	register long x3 asm("x3") = d;
	register long x4 asm("x4") = e;

	asm volatile("svc 0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4) : "memory");
	return x0;
}

static void say(const char *s, long n)
{
	sys(64, 1, (long)s, n, 0, 0);			/* write */
}

static void show(const char *path)
{
	static char buf[1024];
	long fd = sys(56, -100, (long)path, 0, 0, 0);	/* openat */
	long n;

	while (fd >= 0 && (n = sys(63, fd, (long)buf, sizeof(buf), 0, 0)) > 0)
		say(buf, n);
}

void _start(void)
{
	sys(34, -100, (long)"/proc", 0755, 0, 0);	/* mkdirat */
	sys(34, -100, (long)"/sys", 0755, 0, 0);
	sys(40, (long)"proc", (long)"/proc", (long)"proc", 0, 0);	/* mount */
	sys(40, (long)"sysfs", (long)"/sys", (long)"sysfs", 0, 0);
	show("/proc/version");
	show("/sys/kernel/aurvy/features");
	say("\nAURVY_BOOT_OK\n", 15);
	sys(142, 0xfee1deadL, 672274793, 0x4321fedc, 0, 0);	/* reboot: power off */
	for (;;)
		;
}
