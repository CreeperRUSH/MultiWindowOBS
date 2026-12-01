// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <obs-module.h>
#include <filesystem>
#include <stdexcept>
#include <string>

namespace amwc::test {
inline void load_builtin(const std::string &root, const std::string &name)
{
    const auto directory = root + "/core/" + name;
    auto dll = directory + "/" + name + ".dll";
    auto data = directory + "/data";
    if (!std::filesystem::is_regular_file(std::filesystem::u8path(dll))) {
        dll = root + "/obs-plugins/64bit/" + name + ".dll";
        data = root + "/data/obs-plugins/" + name;
    }
    obs_module_t *module = nullptr;
    if (obs_open_module(&module, dll.c_str(), data.c_str()) != MODULE_SUCCESS || !obs_init_module(module))
        throw std::runtime_error("Could not load OBS test module: " + dll);
}
} // namespace amwc::test
