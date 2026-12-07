/*
 * s8gpud_ram.c: memory exerciser of the helper daemon (RAM module, "all handed-over memory works under load").
 * Only when the file /var/mobile/s8ramhog exists; it holds the size in MiB (default 1800). A thread of s8gpud allocates that much anonymous
 * memory, fills it with an address-dependent pattern, verifies it, sleeps, verifies it again and reports; with the iOS image already using about
 * 1.1 GB of the 3.6 GB the kernel shows, a few GiB cannot be served from the original 2 GiB bank alone, so the ranges handed over by s8ram2 are
 * exercised. Lines "S8GPUD: ram ..." in the daemon log and the kernel log.
 * NOT built or run before 2026-12-07.
 */
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <unistd.h>

extern void say(const char *fmt, ...);                                  /* s8gpud.c */
extern int memorystatus_control(uint32_t command, int32_t pid, uint32_t flags, void *buffer, size_t buffersize);

struct ram_limit {
	int32_t active;
	uint32_t active_attr;
	int32_t inactive;
	uint32_t inactive_attr;
};

static uint64_t
pattern(uint64_t word, uint64_t pass)
{
	uint64_t x = (word + 1) * 0x9e3779b97f4a7c15ULL ^ (pass * 0xd1b54a32d192ed03ULL);

	x ^= x >> 29;
	return x * 0xbf58476d1ce4e5b9ULL;
}

static uint64_t
now_ms(void)
{
	static mach_timebase_info_data_t tb;

	if (tb.denom == 0) {
		mach_timebase_info(&tb);
	}
	return mach_absolute_time() * tb.numer / tb.denom / 1000000;
}

static uint64_t
free_pages(void)
{
	vm_statistics64_data_t st;
	mach_msg_type_number_t n = HOST_VM_INFO64_COUNT;

	if (host_statistics64(mach_host_self(), HOST_VM_INFO64, (host_info64_t)&st, &n) != KERN_SUCCESS) {
		return 0;
	}
	return st.free_count;
}

static uint64_t
verify(const uint64_t *p, uint64_t words, uint64_t pass)
{
	uint64_t bad = 0;

	for (uint64_t i = 0; i < words; i++) {
		if (p[i] != pattern(i, pass)) {
			if (++bad <= 3) {
				say("S8GPUD: ram word %llu is %016llx, wanted %016llx", (unsigned long long)i, (unsigned long long)p[i],
				    (unsigned long long)pattern(i, pass));
			}
		}
	}
	return bad;
}

static void *
hog(void *arg)
{
	size_t mb = (size_t)(uintptr_t)arg;
	struct ram_limit lim = { (int32_t)(mb + 600), 0, (int32_t)(mb + 600), 0 };
	uint64_t words = ((uint64_t)mb << 20) / 8, t0, bad;
	uint64_t *p;
	uint64_t f0, f1;

	say("S8GPUD: ram: limit %zu MiB rc %d", mb + 600, memorystatus_control(7, (int32_t)getpid(), 0, &lim, sizeof(lim)));
	f0 = free_pages();
	p = mmap(NULL, (size_t)mb << 20, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
	if (p == MAP_FAILED) {
		say("S8GPUD: ram: mmap of %zu MiB failed", mb);
		return NULL;
	}
	t0 = now_ms();
	for (uint64_t i = 0; i < words; i++) {
		p[i] = pattern(i, 1);
	}
	f1 = free_pages();
	say("S8GPUD: ram: %zu MiB written in %llu ms; free pages %llu -> %llu (%lld MiB taken)", mb, (unsigned long long)(now_ms() - t0),
	    (unsigned long long)f0, (unsigned long long)f1, (long long)(((int64_t)f0 - (int64_t)f1) * (int64_t)getpagesize() >> 20));
	t0 = now_ms();
	bad = verify(p, words, 1);
	say("S8GPUD: ram: verify 1: %llu wrong words in %llu ms", (unsigned long long)bad, (unsigned long long)(now_ms() - t0));
	sleep(20);
	t0 = now_ms();
	bad += verify(p, words, 1);
	say("S8GPUD: ram: verify 2 after 20 s: %llu wrong words in total, %llu ms", (unsigned long long)bad, (unsigned long long)(now_ms() - t0));
	/* second pattern over everything, to catch stuck bits */
	for (uint64_t i = 0; i < words; i++) {
		p[i] = pattern(i, 2);
	}
	bad += verify(p, words, 2);
	say(bad == 0 ? "S8GPUD: ram test PASS (%zu MiB, free pages left %llu)" : "S8GPUD: ram test FAIL (%zu MiB, free pages left %llu)", mb,
	    (unsigned long long)free_pages());
	munmap(p, (size_t)mb << 20);
	return NULL;
}

/* called by s8gpud once the ring is up */
void
s8ram_start(void)
{
	char args[1024];
	size_t len = sizeof(args);
	const char *at;
	int mb = 1800;
	pthread_t t;

	/* the size comes from the kernel boot-arg s8ramhog=<MiB> (kern.bootargs), so no file has to be put into the root image */
	memset(args, 0, sizeof(args));
	if (sysctlbyname("kern.bootargs", args, &len, NULL, 0) != 0 || (at = strstr(args, "s8ramhog=")) == NULL) {
		return;
	}
	mb = atoi(at + strlen("s8ramhog="));
	if (mb < 64 || mb > 3400) {
		mb = 1800;
	}
	if (pthread_create(&t, NULL, hog, (void *)(uintptr_t)mb) == 0) {
		pthread_detach(t);
	}
}
