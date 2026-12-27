#pragma once
#include <stdbool.h>

struct dac_ops {
	const char *pcm_proc;
	int init_filter;
	int (*open)(void);
	void (*close)(void);
	int (*mute)(bool on);
	int (*volume)(int left, int right);
	int (*rate)(int code);
	int (*filter)(int filter);
	int (*dre)(bool on);
};

const struct dac_ops *dac_ioctl_probe(void);
const struct dac_ops *dac_alsa_probe(void);
