// Shared by both test images. Keep simulated peers out of the device's NVS.
#include "sdkconfig.h"
#include "osi/config.h"

#if !CONFIG_BT_CONTROLLER_DISABLED
#error "Test images must not contain a Bluetooth controller"
#endif

config_t *__wrap_config_new(const char *name)
{
    return config_new_empty();
}

bool __wrap_config_save(const config_t *config, const char *name)
{
    return true;
}
