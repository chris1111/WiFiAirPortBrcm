#include <mach/mach_types.h>
#include <mach/kmod.h>

extern kern_return_t _start(kmod_info_t *, void *);
extern kern_return_t _stop(kmod_info_t *, void *);

static kern_return_t wabModule(kmod_info_t *info, void *data) { (void)info; (void)data; return KERN_SUCCESS; }

__attribute__((visibility("default"))) KMOD_EXPLICIT_DECL(com.chris1111.WiFiAirPortBrcm, "0.10.6", _start, _stop)
__private_extern__ kmod_start_func_t *_realmain = wabModule;
__private_extern__ kmod_stop_func_t *_antimain = wabModule;
__private_extern__ int _kext_apple_cc = __APPLE_CC__;
