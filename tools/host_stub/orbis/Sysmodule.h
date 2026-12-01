// Host stand-in for the PS4's sysmodule loader, so ola/source/web.cpp can be tested on a PC (tools/web_check.cpp).
#pragma once
#define ORBIS_SYSMODULE_INTERNAL_NET 0x80000018
static inline int sceSysmoduleLoadModuleInternal(unsigned) { return 0; }
