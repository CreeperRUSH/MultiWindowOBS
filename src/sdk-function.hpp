// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <windows.h>
#include <cstring>
#include <type_traits>

namespace amwc {
// Resolve an optional DLL entry point using its official header's function type.
// This copies an address; it does not inspect exports to infer an API signature.
template<class Function> Function sdk_function(HMODULE module,const char *name) noexcept {
    static_assert(std::is_pointer_v<Function> && std::is_function_v<std::remove_pointer_t<Function>>,
                  "An SDK-declared function pointer is required");
    static_assert(sizeof(Function)==sizeof(FARPROC));
    Function result{};
    if(module) {
        const auto address=GetProcAddress(module,name);
        std::memcpy(&result,&address,sizeof(result));
    }
    return result;
}
}

// Keep the symbol name and its type tied to the same declared identifier. This
// does not take the function's address at runtime or create a mandatory import.
#define AMWC_SDK_FUNCTION(module,function) \
    ::amwc::sdk_function<decltype(&function)>((module),#function)
