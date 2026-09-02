#ifndef ANTIBOT_ANTIBOT_INTERFACE_H
#define ANTIBOT_ANTIBOT_INTERFACE_H

#include <base/dynamic.h>

#ifndef ANTIBOTAPI
#define ANTIBOTAPI DYNAMIC_IMPORT
#endif

#include "antibot_data.h"

extern "C" ANTIBOTAPI const CAntibotCallbacks *AntibotCallbacks();

#endif // ANTIBOT_ANTIBOT_INTERFACE_H
