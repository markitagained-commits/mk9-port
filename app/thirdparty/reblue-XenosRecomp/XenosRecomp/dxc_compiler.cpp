#include "dxc_compiler.h"

#ifdef XENOS_RECOMP_DXC_PIPE
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <algorithm>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

// The same arguments the in-process path passes, as UTF-8 for the server (tools/linux/dxc_pipe/dxc_server.cpp).
namespace
{
bool WriteAll(int fd, const void* data, size_t n)
{
    auto* p = static_cast<const char*>(data);
    while (n)
    {
        const ssize_t done = write(fd, p, n);
        if (done <= 0)
            return false;
        p += done;
        n -= size_t(done);
    }
    return true;
}

bool ReadAll(int fd, void* data, size_t n)
{
    auto* p = static_cast<char*>(data);
    while (n)
    {
        const ssize_t done = read(fd, p, n);
        if (done <= 0)
            return false;
        p += done;
        n -= size_t(done);
    }
    return true;
}
}

namespace
{
// The server is restarted after this many compiles (XENOS_RECOMP_DXC_RESTART overrides): DXC under an emulator grows
// to over a gigabyte in a few hundred compiles.
int RestartInterval()
{
    const char* value = std::getenv("XENOS_RECOMP_DXC_RESTART");
    return value && *value ? std::max(1, std::atoi(value)) : 150;
}

void StartServer(int& toServer, int& fromServer, int& serverPid)
{
    const char* server = std::getenv("XENOS_RECOMP_DXC_SERVER");
    if (server == nullptr || *server == '\0')
    {
        fprintf(stderr, "XENOS_RECOMP_DXC_SERVER is not set (the DXC server command)\n");
        std::abort();
    }
    signal(SIGPIPE, SIG_IGN);
    int down[2], up[2];
    if (pipe(down) != 0 || pipe(up) != 0)
        std::abort();
    serverPid = fork();
    if (serverPid == 0)
    {
        dup2(down[0], 0);
        dup2(up[1], 1);
        close(down[0]); close(down[1]); close(up[0]); close(up[1]);
        execl("/bin/sh", "sh", "-c", server, (char*)nullptr);
        _exit(127);
    }
    close(down[0]);
    close(up[1]);
    toServer = down[1];
    fromServer = up[0];
}

void StopServer(int& toServer, int& fromServer, int& serverPid)
{
    if (toServer >= 0)
        close(toServer);
    if (fromServer >= 0)
        close(fromServer);
    if (serverPid > 0)
    {
        kill(serverPid, SIGTERM);
        waitpid(serverPid, nullptr, 0);
    }
    toServer = fromServer = serverPid = -1;
}
}

DxcCompiler::DxcCompiler()
{
    StartServer(toServer, fromServer, serverPid);
}

DxcCompiler::~DxcCompiler()
{
    StopServer(toServer, fromServer, serverPid);
}

IDxcBlob* DxcCompiler::compile(const std::string& shaderSource, bool compilePixelShader, bool compileLibrary, bool compileSpirv,
                               bool deko3d)
{
    std::vector<std::string> args;
    if (compileLibrary)
        args.push_back("-T lib_6_3");
    else
        args.push_back(compilePixelShader ? "-T ps_6_0" : "-T vs_6_0");
    args.push_back("-HV 2021");
    args.push_back("-all-resources-bound");
    if (compileSpirv)
    {
        args.push_back("-spirv");
        args.push_back("-fvk-use-dx-layout");
        if (!compilePixelShader && !deko3d)
            args.push_back("-fvk-invert-y");
        if (deko3d)
            args.push_back("-DBANJO_DEKO3D");
    }
    else
    {
        args.push_back("-Wno-ignored-attributes");
        args.push_back("-Qstrip_reflect");
    }
    args.push_back("-Qstrip_debug");
#ifdef REBLUE_RECOMP
    args.push_back("-DREBLUE_RECOMP");
#elif defined(RENUT_RECOMP)
    args.push_back("-DRENUT_RECOMP");
#elif defined(UNLEASHED_RECOMP)
    args.push_back("-DUNLEASHED_RECOMP");
#endif
    std::string packed;
    for (const std::string& arg : args)
    {
        packed += arg;
        packed.push_back('\0');
    }
    const uint32_t header[4] = {0x51435844u, uint32_t(args.size()), uint32_t(packed.size()), uint32_t(shaderSource.size())};
    static thread_local int compiles = 0;
    if (++compiles % RestartInterval() == 0)
    {
        StopServer(toServer, fromServer, serverPid);
        StartServer(toServer, fromServer, serverPid);
    }
    for (int attempt = 0; attempt < 2; ++attempt)
    {
        if (attempt)
        {
            // The server died (out of memory, usually): a new one, and the same shader again.
            fprintf(stderr, "DXC server: lost, restarting\n");
            StopServer(toServer, fromServer, serverPid);
            StartServer(toServer, fromServer, serverPid);
        }
        uint32_t reply[2];
        if (!WriteAll(toServer, header, sizeof(header)) || !WriteAll(toServer, packed.data(), packed.size()) ||
            !WriteAll(toServer, shaderSource.data(), shaderSource.size()) || !ReadAll(fromServer, reply, sizeof(reply)))
            continue;
        auto* blob = new IDxcBlob;
        blob->data.resize(reply[1]);
        if (reply[1] && !ReadAll(fromServer, blob->data.data(), reply[1]))
        {
            blob->Release();
            continue;
        }
        if (reply[0] != 0)
        {
            fwrite(blob->data.data(), 1, blob->data.size(), stderr);
            fputc('\n', stderr);
            blob->Release();
            return nullptr;
        }
        return blob;
    }
    fprintf(stderr, "DXC server: no reply twice; shader skipped\n");
    return nullptr;
}

#else

DxcCompiler::DxcCompiler()
{
    HRESULT hr = DxcCreateInstance(CLSID_DxcCompiler, IID_PPV_ARGS(&dxcCompiler));
    assert(SUCCEEDED(hr));
}

DxcCompiler::~DxcCompiler()
{
    dxcCompiler->Release();
}

IDxcBlob* DxcCompiler::compile(const std::string& shaderSource, bool compilePixelShader, bool compileLibrary, bool compileSpirv,
                               bool deko3d)
{
    DxcBuffer source{};
    source.Ptr = shaderSource.c_str();
    source.Size = shaderSource.size();

    const wchar_t* args[32]{};
    uint32_t argCount = 0;

    const wchar_t* target = nullptr;
    if (compileLibrary)
    {
        assert(!compileSpirv);
        target = L"-T lib_6_3";
    }
    else
    {
        if (compilePixelShader)
            target = L"-T ps_6_0";
        else
            target = L"-T vs_6_0";
    }

    args[argCount++] = target;
    args[argCount++] = L"-HV 2021";
    args[argCount++] = L"-all-resources-bound";

    if (compileSpirv)
    {
        args[argCount++] = L"-spirv";
        args[argCount++] = L"-fvk-use-dx-layout";

        // banjo-nx: deko3d 0.5.0 with its upper-left origin maps D3D's clip space (y up) to the top row as it is.
        if (!compilePixelShader && !deko3d)
            args[argCount++] = L"-fvk-invert-y";
        if (deko3d)
            args[argCount++] = L"-DBANJO_DEKO3D";
    }
    else
    {
        args[argCount++] = L"-Wno-ignored-attributes";
        args[argCount++] = L"-Qstrip_reflect";
    }

    args[argCount++] = L"-Qstrip_debug";

    // Keep the HLSL preprocessor in step with how this tool was built so
    // shader_common.h selects the matching constant layout.
#ifdef REBLUE_RECOMP
    args[argCount++] = L"-DREBLUE_RECOMP";
#elif defined(RENUT_RECOMP)
    args[argCount++] = L"-DRENUT_RECOMP";
#elif defined(UNLEASHED_RECOMP)
    args[argCount++] = L"-DUNLEASHED_RECOMP";
#endif

    IDxcResult* result = nullptr;
    HRESULT hr = dxcCompiler->Compile(&source, args, argCount, nullptr, IID_PPV_ARGS(&result));

    IDxcBlob* object = nullptr;
    if (SUCCEEDED(hr))
    {
        assert(result != nullptr);

        HRESULT status;
        hr = result->GetStatus(&status);
        assert(SUCCEEDED(hr));

        if (FAILED(status))
        {
            if (result->HasOutput(DXC_OUT_ERRORS))
            {
                IDxcBlobUtf8* errors = nullptr;
                hr = result->GetOutput(DXC_OUT_ERRORS, IID_PPV_ARGS(&errors), nullptr);
                assert(SUCCEEDED(hr) && errors != nullptr);

                fputs(errors->GetStringPointer(), stderr);

                errors->Release();
            }
        }
        else
        {
            hr = result->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(&object), nullptr);
            assert(SUCCEEDED(hr) && object != nullptr);
        }

        result->Release();
    }
    else
    {
        assert(result == nullptr);
    }

    return object;
}

#endif // XENOS_RECOMP_DXC_PIPE
