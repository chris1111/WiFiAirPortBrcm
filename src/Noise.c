/*
 * WiFiAirPortBrcm - the noise the card's radio measured by itself (its regular
 * upkeep keeps the last eight values). Nothing is asked of the card here.
 */
#include "Glue.h"
#include "../engine/core/core.h"
#include <bcm4360/phy.h>

int wab_noise(struct bcm4360_core *core)
{
	const struct bcm4360_phy_interference *in;
	int sum = 0, count = 0;
	u32 i;

	if (!core || !core->phy)
		return 0;
	in = &core->phy->interference;
	for (i = 0; i < sizeof(in->noise_window); i++) {
		s8 v = (s8)in->noise_window[i];

		if (v < 0)
			sum += v, count++;
	}
	return count ? sum / count : 0;
}
