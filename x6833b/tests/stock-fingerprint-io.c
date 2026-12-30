// SPDX-License-Identifier: GPL-2.0-only
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <linux/netlink.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <unistd.h>
#include "tran_fp_ioctl.h"

static unsigned int cases;
#define CHECK(x) do { cases++; if (!(x)) { fprintf(stderr,"STOCK-FINGERPRINT FAIL line=%d expr=%s errno=%d\n",__LINE__,#x,errno); exit(1); } } while (0)
static const char *parameters = "/sys/module/stock_fingerprint_fixture/parameters";
static ssize_t control(const char *name, const char *value)
{
	char path[200];
	int fd, saved;
	ssize_t ret;
	snprintf(path, sizeof(path), "%s/%s", parameters, name);
	fd = open(path, O_WRONLY); CHECK(fd >= 0);
	ret = write(fd, value, strlen(value)); saved = errno;
	close(fd); errno = saved; return ret;
}
static void put(const char *name, const char *value) { CHECK(control(name,value) == (ssize_t)strlen(value)); }
static int number(const char *name)
{
	char path[200], text[80];
	ssize_t bytes;
	int fd;
	snprintf(path, sizeof(path), "%s/%s", parameters, name);
	fd = open(path, O_RDONLY); CHECK(fd >= 0);
	bytes = read(fd,text,sizeof(text)-1); CHECK(bytes > 0); text[bytes] = 0;
	close(fd); return atoi(text);
}
static void text_equals(const char *path, const char *expected)
{
	char text[100];
	int fd = open(path, O_RDONLY);
	ssize_t bytes;
	CHECK(fd >= 0); bytes = read(fd,text,sizeof(text)-1); CHECK(bytes > 0); text[bytes] = 0; close(fd);
	CHECK(!strcmp(text, expected));
}
static int device_open(const char *name)
{
	char path[100], text[50];
	unsigned int major, minor;
	int fd;
	ssize_t bytes;
	snprintf(path,sizeof(path),"/sys/class/misc/%s/dev",name);
	fd = open(path,O_RDONLY); CHECK(fd >= 0); bytes = read(fd,text,sizeof(text)-1); CHECK(bytes > 0);
	close(fd); text[bytes] = 0; CHECK(sscanf(text,"%u:%u",&major,&minor)==2);
	snprintf(path,sizeof(path),"/dev/%s",name); unlink(path);
	CHECK(!mknod(path,S_IFCHR|0600,makedev(major,minor)));
	fd = open(path,O_RDWR|O_CLOEXEC); CHECK(fd >= 0); return fd;
}
static void no_ioctl(int fd, unsigned int command, void *arg, int error)
{ errno=0; CHECK(ioctl(fd, command, arg)==-1 && errno==error); }
static void netlink_register(int fd)
{
	struct { struct nlmsghdr header; unsigned char payload[16]; } message = {
		.header = { .nlmsg_len = NLMSG_LENGTH(16), .nlmsg_type = NLMSG_DONE, .nlmsg_pid = 12345 } };
	struct sockaddr_nl address = { .nl_family = AF_NETLINK };
	CHECK(sendto(fd,&message,sizeof(message),0,(struct sockaddr *)&address,sizeof(address))==(ssize_t)sizeof(message));
}
static int netlink_open(void)
{
	struct sockaddr_nl address = { .nl_family = AF_NETLINK };
	int fd = socket(AF_NETLINK,SOCK_RAW|SOCK_CLOEXEC,30);
	CHECK(fd>=0); CHECK(!bind(fd,(struct sockaddr *)&address,sizeof(address))); netlink_register(fd); return fd;
}
static void netlink_event(int fd, unsigned int event)
{
	unsigned char buffer[128];
	struct nlmsghdr *header = (struct nlmsghdr *)buffer;
	struct pollfd poller = { .fd=fd,.events=POLLIN };
	ssize_t bytes;
	CHECK(poll(&poller,1,500)==1 && poller.revents&POLLIN);
	bytes = recv(fd,buffer,sizeof(buffer),0); CHECK(bytes==NLMSG_SPACE(16));
	CHECK(header->nlmsg_len==NLMSG_LENGTH(16) && header->nlmsg_pid==0);
	CHECK(*(unsigned char *)NLMSG_DATA(header)==event);
	for (unsigned int i=1;i<16;i++) CHECK(((unsigned char *)NLMSG_DATA(header))[i]==0);
}
static void key_pulse(int fd, unsigned int command, void *argument, unsigned int code)
{
	int before=number("key_events"), presses=number("key_presses"), releases=number("key_releases");
	CHECK(!ioctl(fd,command,argument));
	CHECK(number("key_events")==before+2 && number("last_key")== (int)code);
	CHECK(number("key_presses")==presses+1 && number("key_releases")==releases+1);
}
static void exercise(unsigned int vendor)
{
	const char *names[] = {"goodix_fp","fpsensor","silead_fp"};
	const char *vendors[] = {"goodix_tee\n","chipone_tee\n","silead_tee\n"};
	const char *chips[] = {"GF3956\n","ICNF7316\n","GSL6157\n"};
	char scenario[10], path[100];
	uint32_t value;
	unsigned int init, enable, disable;
	unsigned char route = 0;
	struct pollfd poller;
	int fd, competitor, transactions, netlink;
	snprintf(scenario,sizeof(scenario),"%u",vendor+1); put("scenario",scenario);
	CHECK(number("bound")==1);
	text_equals("/sys/kernel/tran_fp/vendor_name",vendors[vendor]);
	text_equals("/sys/kernel/tran_fp/ic_name",chips[vendor]);
	fd = device_open(names[vendor]);
	netlink = netlink_open();
	snprintf(path,sizeof(path),"/dev/%s",names[vendor]); competitor=open(path,O_RDWR);
	CHECK(competitor==-1 && errno==EBUSY);
	init = vendor==0 ? TRAN_GF_INIT : vendor==1 ? TRAN_CF(0) : TRAN_SIF_IRQ_ON;
	enable = vendor==0 ? TRAN_GF_IRQ_ON : vendor==1 ? TRAN_CF(3) : TRAN_SIF_IRQ_ON;
	disable = vendor==0 ? TRAN_GF_IRQ_OFF : vendor==1 ? TRAN_CF(4) : TRAN_SIF_IRQ_OFF;
	CHECK(!ioctl(fd,init,&route));
	if (!vendor) CHECK(route==30);
	CHECK(!ioctl(fd,disable,0));
	CHECK(control("fire","1")==-1 && errno==EAGAIN);
	CHECK(!ioctl(fd,enable,0)); put("fire","1");
	netlink_event(netlink,1);
	poller = (struct pollfd){ .fd=fd,.events=POLLIN };
	CHECK(poll(&poller,1,500)==1 && poller.revents&POLLIN);
	CHECK(poll(&poller,1,0)==0);
	CHECK(!ioctl(fd,disable,0));
	CHECK(control("fire","1")==-1 && errno==EAGAIN);
	put("display","0");netlink_event(netlink,2);
	put("display","1");netlink_event(netlink,3);
	no_ioctl(fd,_IOWR('z',0, uint32_t),NULL,ENOTTY);
	no_ioctl(fd,enable ^ (1U<<16),NULL,ENOTTY);
	if (!vendor) {
		struct tran_fp_chip_info info={0};
		struct tran_fp_key key={.key=0xffffffff,.value=1};
		no_ioctl(fd,TRAN_GF_INFO,(void *)1,EFAULT);
		CHECK(!ioctl(fd,TRAN_GF_INFO,&info));
		text_equals("/sys/kernel/tran_fp/ic_name",chips[vendor]);
		no_ioctl(fd,TRAN_GF_KEY,&key,EINVAL);
		no_ioctl(fd,TRAN_GF_FW,&route,EOPNOTSUPP);
		for (value=3;value<=10;value++) {
			static const unsigned int keys[]={KEY_UP,KEY_DOWN,KEY_LEFT,KEY_RIGHT,KEY_VOLUMEDOWN,KEY_CHAT,KEY_SEARCH,KEY_VOLUMEUP};
			key_pulse(fd,TRAN_GF_NAV,&value,keys[value-3]);
		}
		value=0;no_ioctl(fd,TRAN_GF_NAV,&value,EINVAL);value=11;no_ioctl(fd,TRAN_GF_NAV,&value,EINVAL);
		key.key=2;key.value=1;key_pulse(fd,TRAN_GF_KEY,&key,KEY_POWER);
		key.key=5;key_pulse(fd,TRAN_GF_KEY,&key,KEY_CAMERA);
		key.key=KEY_POWER;no_ioctl(fd,TRAN_GF_KEY,&key,EINVAL);
		key.key=1;CHECK(!ioctl(fd,TRAN_GF_KEY,&key));CHECK(number("last_key")==254);
		key.value=0;CHECK(!ioctl(fd,TRAN_GF_KEY,&key));
		CHECK(!ioctl(fd,TRAN_GF_POWER_OFF,0));
		no_ioctl(fd,enable,0,EHOSTDOWN);no_ioctl(fd,TRAN_GF_CLOCK_ON,0,EHOSTDOWN);
		CHECK(!ioctl(fd,TRAN_GF_POWER_ON,0));CHECK(!ioctl(fd,TRAN_GF_SLEEP,0));
		no_ioctl(fd,enable,0,EHOSTDOWN);CHECK(!ioctl(fd,TRAN_GF_RESET,0));
	} else if (vendor==1) {
		CHECK(!ioctl(fd,TRAN_CF(19),&value) && value==1);
		value=2; no_ioctl(fd,TRAN_CF(21),&value,EINVAL);
		CHECK(!ioctl(fd,TRAN_CF(13),0)); poller.revents=0;
		CHECK(poll(&poller,1,0)==1 && poller.revents&POLLERR);
		no_ioctl(fd,TRAN_CF(21),(void *)1,EFAULT);
		value=1;CHECK(!ioctl(fd,TRAN_CF(21),&value));
		put("display","0");netlink_event(netlink,2);CHECK(poll(&poller,1,0)==0);
		put("display","1");netlink_event(netlink,3);
		CHECK(poll(&poller,1,0)==1 && (poller.revents&(POLLIN|POLLHUP))==(POLLIN|POLLHUP));
	} else {
		no_ioctl(fd,_IOR('s',0x0f,char[48]),NULL,ENOTTY);
		no_ioctl(fd,_IO('s',0x0b),NULL,ENOTTY); /* Sunwave CTRL_SPI_SPEED, NOT Silead IRQ */
		no_ioctl(fd,TRAN_SIF_INIT,NULL,EOPNOTSUPP);
		CHECK(!ioctl(fd,TRAN_SIF_SCREEN_STATUS,&route) && route==1);
		no_ioctl(fd,TRAN_SIF_SCREEN_STATUS,(void *)1,EFAULT);
	}
	/* A different UID may not steal events using a forged nlmsg_pid. */
	{
		pid_t child=fork();int result;
		CHECK(child>=0);
		if (!child) { close(netlink);CHECK(!setuid(65534));int untrusted=netlink_open();close(untrusted);_exit(0); }
		CHECK(waitpid(child,&result,0)==child && WIFEXITED(result) && !WEXITSTATUS(result));
		CHECK(!ioctl(fd,enable,0));put("fire","1");netlink_event(netlink,1);CHECK(!ioctl(fd,disable,0));
	}
	CHECK(!close(netlink));
	transactions=number("transactions");
	put("scenario","0"); CHECK(number("bound")==0);
	no_ioctl(fd,init,&route,ENODEV);
	poller.revents=0;CHECK(poll(&poller,1,0)==1 && (poller.revents&(POLLERR|POLLHUP))==(POLLERR|POLLHUP));
	/* Keep the old fd open across rebind; it must NEVER control the new device. */
	put("scenario",scenario);CHECK(number("bound")==1);
	no_ioctl(fd,enable,0,ENODEV);CHECK(!close(fd));
	fd=device_open(names[vendor]);CHECK(!close(fd));
	CHECK(number("transactions")==transactions);
	put("scenario","0");
}
int main(void)
{
	char model[40];
	int fd=open("/proc/device-tree/model",O_RDONLY);
	CHECK(fd>=0);CHECK(read(fd,model,sizeof(model))>0);close(fd);
	CHECK(!strcmp(model,"linux,dummy-virt"));
	CHECK(!access("/proc/device-tree/remaining17-fixture",F_OK));
	for(unsigned int pass=0;pass<3;pass++) for(unsigned int vendor=0;vendor<3;vendor++) exercise(vendor);
	put("scenario","4");CHECK(number("bound")==0);put("scenario","0");
	put("transfer_error","-121");put("scenario","1");CHECK(number("bound")==0);
	CHECK(number("transactions")==1);put("scenario","0");put("transfer_error","0");
	put("power_error","-5");put("scenario","1");CHECK(number("bound")==0);CHECK(number("transactions")==0);
	put("scenario","0");put("power_error","0");
	put("reset_error","-121");put("scenario","1");CHECK(number("bound")==0);CHECK(number("transactions")==0);
	put("scenario","0");put("reset_error","0");
	CHECK(!number("failures"));
	printf("STOCK-FINGERPRINT cases=%u result=0\n",cases);return 0;
}
