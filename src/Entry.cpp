// clap_entry for every format clap-wrapper builds (CLAP, VST3, AUv2, standalone).
#include <clap/clap.h>

bool breadboard_entry_init(const char *);
void breadboard_entry_deinit();
const void *breadboard_entry_get_factory(const char *);

extern "C" {
CLAP_EXPORT const clap_plugin_entry clap_entry = {
	.clap_version = CLAP_VERSION_INIT,
	.init = breadboard_entry_init,
	.deinit = breadboard_entry_deinit,
	.get_factory = breadboard_entry_get_factory,
};
}
