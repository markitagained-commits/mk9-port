#pragma once
// android-port (2026-11-28): XENOS_RECOMP_DXC_PIPE: the DXC result as main.cpp uses it (pointer, size, Release),
// without the COM headers (the compiler runs in another process: dxc_compiler.cpp).
#include <cstddef>
#include <cstdint>
#include <vector>

struct IDxcBlob
{
    std::vector<uint8_t> data;
    void* GetBufferPointer() { return data.data(); }
    size_t GetBufferSize() const { return data.size(); }
    void Release() { delete this; }
};
