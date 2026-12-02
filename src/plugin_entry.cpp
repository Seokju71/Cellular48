#include "CellularPlugin.hpp"

#include <clap/clap.h>
#include <cstring>

namespace {

uint32_t factoryGetPluginCount(const clap_plugin_factory* /*factory*/) {
    return 1;
}

const clap_plugin_descriptor* factoryGetPluginDescriptor(const clap_plugin_factory* /*factory*/, uint32_t index) {
    if (index == 0) {
        return cellular48::CellularPlugin::getDescriptor();
    }
    return nullptr;
}

const clap_plugin* factoryCreatePlugin(const clap_plugin_factory* /*factory*/,
                                       const clap_host* host,
                                       const char* pluginId) {
    if (!clap_version_is_compatible(host->clap_version)) {
        return nullptr;
    }
    if (!pluginId || std::strcmp(pluginId, cellular48::CellularPlugin::getDescriptor()->id) != 0) {
        return nullptr;
    }
    auto* plugin = new cellular48::CellularPlugin(host);
    return plugin->clapPlugin();
}

const clap_plugin_factory kPluginFactory = {
    factoryGetPluginCount,
    factoryGetPluginDescriptor,
    factoryCreatePlugin
};

bool entryInit(const char* /*pluginPath*/) {
    return true;
}

void entryDeinit() {}

const void* entryGetFactory(const char* factoryId) {
    if (factoryId && std::strcmp(factoryId, CLAP_PLUGIN_FACTORY_ID) == 0) {
        return &kPluginFactory;
    }
    return nullptr;
}

} // namespace

extern "C" {

CLAP_EXPORT const clap_plugin_entry clap_entry = {
    CLAP_VERSION,
    entryInit,
    entryDeinit,
    entryGetFactory
};

} // extern "C"
