#include "cs43131_ioctl.h"
#include "dac.h"

#include <alsa/asoundlib.h>
#include <stdio.h>
#include <syslog.h>

#define CARD "hw:0"
#define VOL_MAX 0xff

static snd_ctl_t *ctl;
static const char *const chips[] = { "L", "R" };

static int write_ctl(const char *chip, const char *name, int a, int b, bool two)
{
	char full[64];
	snd_ctl_elem_value_t *val;
	int r;

	snprintf(full, sizeof(full), "%s %s", chip, name);
	snd_ctl_elem_value_alloca(&val);
	snd_ctl_elem_value_set_interface(val, SND_CTL_ELEM_IFACE_MIXER);
	snd_ctl_elem_value_set_name(val, full);
	snd_ctl_elem_value_set_integer(val, 0, a);
	if (two)
		snd_ctl_elem_value_set_integer(val, 1, b);
	if ((r = snd_ctl_elem_write(ctl, val)) >= 0)
		return 0;
	syslog(LOG_ERR, "%s: %s", full, snd_strerror(r));
	return -1;
}

static bool has_ctl(const char *name)
{
	snd_ctl_elem_id_t *id;
	snd_ctl_elem_info_t *info;

	snd_ctl_elem_id_alloca(&id);
	snd_ctl_elem_info_alloca(&info);
	snd_ctl_elem_id_set_interface(id, SND_CTL_ELEM_IFACE_MIXER);
	snd_ctl_elem_id_set_name(id, name);
	snd_ctl_elem_info_set_id(info, id);
	return snd_ctl_elem_info(ctl, info) >= 0;
}

static int alsa_volume(int left, int right)
{
	return write_ctl("L", "Master Playback Volume", VOL_MAX - left, VOL_MAX - left, true) ||
	       write_ctl("R", "Master Playback Volume", VOL_MAX - right, VOL_MAX - right, true) ? -1 : 0;
}

static int alsa_filter(int filter)
{
	static const bool bits[][4] = { [CS43131_FILTER_FAST_LL] = { 0, 0, 0, 0 }, [CS43131_FILTER_SLOW_LL] = { 1, 0, 0, 0 },
					[CS43131_FILTER_SLOW_PC] = { 1, 1, 0, 0 }, [CS43131_FILTER_FAST_PC] = { 0, 1, 0, 0 },
					[CS43131_FILTER_NOS] = { 0, 0, 1, 0 },	   [CS43131_FILTER_WIDEBAND_FF] = { 0, 0, 0, 1 } };
	static const char *const names[] = { "PCM Filter Speed", "PCM Phase Compensation", "PCM Nonoversample Emulate", "PCM Wideband Flatness" };

	for (int i = 0; i < 2; i++)
		for (int k = 0; k < 4; k++)
			if (write_ctl(chips[i], names[k], bits[filter][k], 0, false))
				return -1;
	return 0;
}

static int alsa_dre(bool on)
{
	for (int i = 0; i < 2; i++)
		if (write_ctl(chips[i], "Dynamic Range Enhancement", on, 0, false))
			return -1;
	return 0;
}

static const struct dac_ops ops = {
	.pcm_proc = "/proc/asound/card0/pcm0p/sub0/",
	.init_filter = -1,
	.volume = alsa_volume,
	.filter = alsa_filter,
	.dre = alsa_dre,
};

const struct dac_ops *dac_alsa_probe(void)
{
	if (!ctl && snd_ctl_open(&ctl, CARD, 0) < 0)
		return NULL;
	if (!has_ctl("L Master Playback Volume") || !has_ctl("R Master Playback Volume")) {
		snd_ctl_close(ctl);
		ctl = NULL;
		return NULL;
	}
	syslog(LOG_INFO, "DAC through the cs43130 ASoC driver");
	return &ops;
}
