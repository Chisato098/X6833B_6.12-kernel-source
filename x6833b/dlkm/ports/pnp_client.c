// SPDX-License-Identifier: GPL-2.0-only
/* V908 service ABI, built for 32- and 64-bit Android calling conventions. */
#include <nolibc.h>

#define THREADS 0xc0046b1a
#define AMS "/sys/pnpmgr/ams/"
#define BOOST "/sys/pnpmgr/fpsgo_boost/"
#define FBT BOOST "fbt/"
#define FSTB BOOST "fstb/"

static int count;

static void check(int result, int line)
{
	if (!result) {
		printf("PNP-FAIL:%d errno=%d\n", line, errno);
		exit(1);
	}
	count++;
}

#define TEST(test) check(!!(test), __LINE__)

static void expect(const char *file, const char *value)
{
	char buf[1024];
	int fd = open(file, O_RDONLY);
	int n;

	TEST(fd >= 0);
	n = read(fd, buf, sizeof(buf) - 1);
	TEST(n > 0);
	buf[n] = 0;
	if (strcmp(buf, value))
		printf("PNP-FAIL:%s got <%s> expected <%s>\n", file, buf, value);
	TEST(!strcmp(buf, value));
	TEST(!close(fd));
}

static void send(const char *file, const char *value, int error)
{
	int fd = open(file, O_WRONLY);
	int n;

	TEST(fd >= 0);
	n = write(fd, value, strlen(value));
	if (error ? (n != -1 || errno != error) : n != (int)strlen(value))
		printf("PNP-FAIL:%s write <%s> n=%d errno=%d\n", file, value, n, errno);
	TEST(error ? (n == -1 && errno == error) : n == (int)strlen(value));
	TEST(!close(fd));
}

static void test_foreground(void)
{
	char buf[32];
	const char *file = AMS "foreground";
	const char *event = "112,10013,1,com.test.app";
	struct pollfd pfd = { .fd = open(file, O_RDONLY), .events = POLLPRI };

	TEST(pfd.fd >= 0);
	TEST(read(pfd.fd, buf, sizeof(buf)) > 0);
	TEST(!poll(&pfd, 1, 0));
	send(file, "0,1,2,bad", EINVAL);
	send(file, "3,4,missing", EINVAL);
	send(file, "112,10013,0,alpha", 0);
	TEST(poll(&pfd, 1, 1000) == 1 && (pfd.revents & POLLPRI));
	TEST(!close(pfd.fd));
	for (int i = 0; i < 511; i++)
		send(file, event, 0);
	send(file, event, ENOSPC);
	expect(AMS "foreground_list", "112,10013,0,alpha");
	send(file, "112,10013,-1,end", 0);
	for (int i = 0; i < 511; i++)
		expect(AMS "foreground_list", event);
	expect(AMS "foreground_list", "112,10013,-1,end");
	expect(AMS "foreground_list", "0,0,0,default");
}

static void test_tids(void)
{
	int list[512] = {};
	int fd = open("/dev/pnpmgr", O_RDWR);

	TEST(fd >= 0);
	list[0] = getpid();
	list[511] = 0x12345678;
	TEST(!ioctl(fd, THREADS, list));
	TEST(list[0] == getpid() && !list[1] && list[511] == 0x12345678);
	TEST(ioctl(fd, THREADS, NULL) == -1 && errno == EFAULT);
	list[0] = 0;
	TEST(ioctl(fd, THREADS, list) == -1 && errno == EINVAL);
	TEST(ioctl(fd, 0, list) == -1 && errno == ENOTTY);
	TEST(!close(fd));
}

struct knob {
	const char *path;
	const char *input;
	const char *value;
};

static const struct knob knobs[] = {
	{ "/sys/pnpmgr/mwn", "1", "1" },
	{ AMS "activity", "com.test/.Main", "com.test/.Main" },
	{ AMS "usage", "-1 2 3", "-1 2 3" },
	{ AMS "mode_ctl", "stage", "stage" },
	{ BOOST "boost_mode", "main,mode1", "main,mode1" },
	{ BOOST "usrscn_conf", "1", "disabled\n" },
	{ BOOST "usrscn_notify", "1", "disabled\n" },
	{ FSTB "fstb_soft_level", "1 90-30", "1 90-30" },
	{ FSTB "fstb_fps_list", "example 2 120-90 60-30", "default 0\n" },
	{ FSTB "margin_mode", "1", "1\n" },
	{ FSTB "margin_mode_dbnc_a", "3", "3\n" },
	{ FSTB "margin_mode_dbnc_b", "4", "4\n" },
	{ FSTB "fstb_tune_error_threshold", "3", "3\n" },
	{ FSTB "fstb_tune_quantile", "80", "80\n" },
	{ FSTB "fstb_fix_fps", "90", "90\n" },
	{ FSTB "fstb_fix_fps_comm", "test.app", "test.app\n" },
	{ FSTB "fstb_self_ctrl_fps_enable", "1", "1" },
	{ FBT "adjust_loading", "1", "1" },
	{ FBT "loading_th", "33", "33" },
	{ FBT "light_loading_policy", "67", "67\n" },
	{ FBT "bhr", "4", "4" },
	{ FBT "bhr_opp", "2", "2" },
	{ FBT "floor_bound", "3", "3" },
	{ FBT "floor_opp", "2", "2" },
	{ FBT "kmin", "2", "2" },
	{ FBT "variance", "20", "20" },
	{ FBT "ultra_rescue", "1", "1\n" },
	{ FBT "rescue_percent", "40", "40" },
	{ FBT "min_rescue_percent", "12", "12" },
	{ FBT "short_rescue_ns", "1000", "1000" },
	{ FBT "rescue_enhance_f", "15", "15\n" },
	{ FBT "rescue_opp_c", "1", "1" },
	{ FBT "rescue_opp_f", "2", "2" },
	{ FBT "deqtime_bound", "1000", "1000\n" },
	{ FBT "dyn_tgt_time_en", "1", "1\n" },
	{ FBT "dyn_tgt_time_offset_a", "2000000", "2000000\n" },
	{ FBT "dyn_tgt_time_offset_b", "2000000", "2000000\n" },
	{ FBT "aa_retarget", "1", "1" },
	{ FBT "gcc_enable", "1", "1" },
	{ FBT "qr_enable", "1", "1" },
	{ FBT "enable_ceiling", "1", "1" },
	{ FBT "rescue_second_enable", "1", "1" },
	{ FBT "rescue_second_g_enable", "1", "1" },
	{ FBT "boost_affinity", "1", "1" },
	{ FBT "gbe_enable1", "1", "1" },
	{ FBT "gbe_enable2", "1", "1" },
};

int main(void)
{
	test_tids();
	expect(AMS "foreground", "-1,-1,-1,default");
	expect(AMS "foreground_list", "0,0,0,default");
	test_foreground();
	send(BOOST "boost_enable", "0\n", 0);
	send(FSTB "margin_mode", "1", 0);
	expect(FSTB "margin_mode", "-1");
	expect(FSTB "fstb_soft_level", "1 120-10");
	expect(FBT "bhr", "-1");
	expect(FBT "fre_db_cmd", "0");
	send(BOOST "boost_enable", "1\n", 0);
	expect(BOOST "boost_enable", "1");
	for (int i = 0; i < sizeof(knobs) / sizeof(*knobs); i++) {
		send(knobs[i].path, knobs[i].input, 0);
		expect(knobs[i].path, knobs[i].value);
	}
	expect("/sys/kernel/fpsgo/fstb/margin_mode", "1\n");
	send(FSTB "fstb_fps_list", "a 2 120-90 95-60", EINVAL);
	send(FSTB "fstb_fps_list", "a 1 30-60", EINVAL);
	send(FSTB "fstb_soft_level", "1 0-0", EINVAL);
	send(FSTB "fstb_fix_fps_comm", "1234567890123456", EINVAL);
	send(FSTB "fstb_fix_fps", "241", EINVAL);
	send(FBT "dyn_tgt_time_offset_a", "9000001", EINVAL);
	send(FBT "rescue_percent", "-1", EINVAL);
	send(FBT "floor_bound", "21", EINVAL);
	send(FBT "bhr", "101", EINVAL);
	send(FBT "ultra_rescue", "2", EINVAL);
	expect(FBT "bhr", "4");
	expect(FSTB "fstb_fix_fps", "90\n");
	expect(FSTB "fstb_soft_level", "1 90-30");
	printf("PNP-OK:%d %d\n", (int)sizeof(void *) * 8, count);
	return 0;
}
