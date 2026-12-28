// Defaults of the Orchid Radio build. The hardware hooks are in src/main.cpp, the battery in src/bridge/.
#include "configuration.h"

#include "NodeDB.h"

/// Defaults for a fresh device only. Users can change all of them from the app.
void variantDefaultConfig()
{
    config.bluetooth.mode = meshtastic_Config_BluetoothConfig_PairingMode_RANDOM_PIN;
    // Orchid Radio decides when to sleep (Core::idle()), because only it knows what the screen is doing.
    config.power.is_power_saving = false;
}
