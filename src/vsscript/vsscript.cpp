/*
* Copyright (c) 2013-2025 Fredrik Mellbin
*
* This file is part of VapourSynth.
*
* VapourSynth is free software; you can redistribute it and/or
* modify it under the terms of the GNU Lesser General Public
* License as published by the Free Software Foundation; either
* version 2.1 of the License, or (at your option) any later version.
*
* VapourSynth is distributed in the hope that it will be useful,
* but WITHOUT ANY WARRANTY; without even the implied warranty of
* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
* Lesser General Public License for more details.
*
* You should have received a copy of the GNU Lesser General Public
* License along with VapourSynth; if not, write to the Free Software
* Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA
*/

#include "VapourSynth4.h"
#include "VSHelper4.h"
#include "VSScript4.h"
#include "vsscript_internal.h"
#include "cython/vapoursynth_api.h"
#include <mutex>
#include <atomic>
#include <filesystem>
#include <vector>
#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <string>
#include <cstring>
#include <cstdlib>

#ifdef VS_TARGET_OS_WINDOWS
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#else
#include <dlfcn.h>
#endif

static std::once_flag flag;

static std::mutex vsscriptlock;
static std::atomic<int> scriptID(1000);
static bool initialized = false;
static PyThreadState *ts = nullptr;
static PyGILState_STATE s;

#ifdef VS_TARGET_OS_WINDOWS
#define MODULE_HANDLE_TYPE HMODULE
#define LOAD_LIBRARY(x) LoadLibraryExW(x,nullptr,LOAD_WITH_ALTERED_SEARCH_PATH)
#define GET_FUNCTION_ADDRESS(x,y) GetProcAddress(x,y)
#define FREE_LIBRARY(x) FreeLibrary(x)
#else
#define MODULE_HANDLE_TYPE void*
#define LOAD_LIBRARY(x) dlopen(x, RTLD_LAZY | RTLD_GLOBAL)
#define GET_FUNCTION_ADDRESS(x, y) dlsym(x, y)
#define FREE_LIBRARY(x) dlclose(x)
#endif

/* The path this library was loaded from, as the loader recorded it. That needn't be the path the
   configuration names it by: a distribution's /usr/lib/libvapoursynth-script.so is a symlink to
   the wheel's library, and the path can also lead through a symlinked directory or a junction. */
static std::filesystem::path getLibraryPath() {
#ifdef VS_TARGET_OS_WINDOWS
    HMODULE module;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&getLibraryPath), &module)) {
        std::vector<wchar_t> pathBuf(65536);
        GetModuleFileNameW(module, pathBuf.data(), (DWORD)pathBuf.size());
        return pathBuf.data();
    }
#else
    Dl_info info = {};
    if (dladdr(reinterpret_cast<void *>(&getLibraryPath), &info))
        return std::filesystem::path(info.dli_fname).lexically_normal();
#endif
    return {};
}

#ifdef VS_TARGET_OS_WINDOWS
static std::filesystem::path lowercasePath(const std::filesystem::path &path) {
    std::wstring s = path.wstring();
    LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, s.data(), static_cast<int>(s.size()), s.data(), static_cast<int>(s.size()), nullptr, nullptr, 0);
    return s;
}
#endif

/* A library path in the form `vapoursynth config` writes it as a key, see _mangle_vsscript_key in
   _utils.py: lowercased on Windows, with /lib64/ folded into /lib/ elsewhere. */
static std::string configKey(const std::filesystem::path &path) {
#ifdef VS_TARGET_OS_WINDOWS
    return lowercasePath(path).u8string();
#else
    std::string s = path.u8string();
    auto pos = s.find("/lib64/");
    if (pos != std::string::npos)
        s.replace(pos, 7, "/lib/");
    return s;
#endif
}

/* A path with every symlink and junction on it resolved, so that two paths to the same file come
   out the same; the path itself when it can't be resolved, as for a key whose library is gone.
   Case is ignored on Windows, as in the keys. */
static std::string resolvedPath(const std::filesystem::path &path) {
    std::error_code ec;
    std::filesystem::path resolved = std::filesystem::canonical(path, ec);
    if (ec)
        resolved = path.lexically_normal();
#ifdef VS_TARGET_OS_WINDOWS
    resolved = lowercasePath(resolved);
#endif
    return resolved.u8string();
}

static std::string unescapeTOMLString(const std::string &input) {
    std::string output;
    output.reserve(input.size());
    bool escape = false;
    for (auto c : input) {
        escape = !escape && (c == '\\');
        if (!escape)
            output += c;
    }
    return output;
}

static std::pair<std::string, size_t> getTOMLString(const std::string &line, size_t offset = 0) {
    auto start = line.find('"', offset);
    if (start == std::string::npos)
        return {};
    auto end = line.find('"', start + 1);
    std::string s = line.substr(start + 1, end - start - 1);
    return std::make_pair(unescapeTOMLString(s), end + 1);
}

static std::pair<std::filesystem::path, std::filesystem::path> readEnvConfig(const std::filesystem::path &vsscriptPath) {
#ifdef VS_TARGET_OS_WINDOWS
    std::filesystem::path directPythonExePath = vsscriptPath.parent_path().parent_path().parent_path().parent_path();
    std::filesystem::path directPythonDLLPath = directPythonExePath / L"python3.dll";
    directPythonExePath /= L"python.exe";

    std::error_code ec;
    if (std::filesystem::exists(directPythonExePath, ec) && std::filesystem::exists(directPythonDLLPath, ec))
        return { directPythonExePath, directPythonDLLPath };

    const wchar_t *appData = _wgetenv(L"APPDATA");
    std::filesystem::path configPath = appData ? appData : L"";
#else
    std::filesystem::path configPath;
    const auto xdg_config_home = std::getenv("XDG_CONFIG_HOME");

    if (xdg_config_home && *xdg_config_home) {
        configPath = xdg_config_home;
    } else {
        const auto home = std::getenv("HOME");
        configPath = std::filesystem::path(home ? home : "") / ".config";
    }
#endif
    configPath /= "vapoursynth";
    configPath /= "vapoursynth.toml";

    std::ifstream configFile(configPath);
    if (!configFile.is_open())
        return {};
    std::string line;
    const std::string vsscriptKey = configKey(vsscriptPath);
    std::string vsscriptResolved;
    /* An entry names the library the way `vapoursynth config` found it, which is the file in the
       wheel. This library may have been loaded by another path to that file, so where the key
       doesn't match as written, the two paths are compared resolved. */
    auto namesThisLibrary = [&](const std::string &key) {
        if (key == vsscriptKey)
            return true;
        if (vsscriptResolved.empty())
            vsscriptResolved = resolvedPath(vsscriptPath);
        return resolvedPath(std::filesystem::u8path(key)) == vsscriptResolved;
    };
    while (std::getline(configFile, line)) {
        if (line.empty() || line[0] == '#')
            continue;
        
        auto s1 = getTOMLString(line);

        if (namesThisLibrary(s1.first)) {
            auto s2 = getTOMLString(line, s1.second);
            auto s3 = getTOMLString(line, s2.second);
            auto s4 = getTOMLString(line, s3.second);

#ifdef VS_TARGET_OS_WINDOWS
            struct _stat64 buffer = {};
            _wstati64(std::filesystem::u8path(s2.first).c_str(), &buffer);
            time_t mtime = buffer.st_mtime;
#else
            struct stat buffer = {};
            stat(std::filesystem::u8path(s2.first).c_str(), &buffer);
            time_t mtime = buffer.st_mtime;
#endif
            if (atoll(s4.first.c_str()) == mtime)
                return { std::filesystem::u8path(s2.first), std::filesystem::u8path(s3.first) };
        }
    }
    return {};
}

static std::string extendedErrorMessage;

/* The pending Python exception as text, cleared on the way; empty when the optional symbols
   are missing or nothing is pending. */
static std::string pendingPythonError() {
    if (!p_PyErr_Fetch || !p_PyObject_Str || !p_PyUnicode_AsUTF8AndSize)
        return "";
    PyObject *type = nullptr, *value = nullptr, *traceback = nullptr;
    p_PyErr_Fetch(&type, &value, &traceback);
    std::string text;
    if (value) {
        if (PyObject *str = p_PyObject_Str(value)) {
            Py_ssize_t len = 0;
            if (const char *utf8 = p_PyUnicode_AsUTF8AndSize(str, &len))
                text.assign(utf8, static_cast<size_t>(len));
            p_Py_DecRef(str);
        }
    }
    for (PyObject *o : { type, value, traceback })
        if (o)
            p_Py_DecRef(o);
    return text;
}

#ifdef VS_TARGET_OS_WINDOWS
/* The config tool is looked up on PATH here and run without a console, where cmd.exe would
   look in the current directory first and flash a window in a GUI host. */
static void runConfigTool() {
    DWORD pathLen = GetEnvironmentVariableW(L"PATH", nullptr, 0);
    if (!pathLen)
        return;
    std::wstring rawPath(pathLen, L'\0');
    rawPath.resize(GetEnvironmentVariableW(L"PATH", rawPath.data(), pathLen));
    /* Only the real directories: an empty entry, which a trailing semicolon leaves behind, or a
       "." means the current directory, the very place this must not look. */
    std::wstring path;
    for (size_t start = 0; start <= rawPath.size();) {
        size_t end = rawPath.find(L';', start);
        if (end == std::wstring::npos)
            end = rawPath.size();
        std::wstring entry = rawPath.substr(start, end - start);
        if (!entry.empty() && entry != L"." && entry != L".\\")
            path += (path.empty() ? L"" : L";") + entry;
        start = end + 1;
    }
    std::vector<wchar_t> exe(32768);
    if (path.empty() || !SearchPathW(path.c_str(), L"vapoursynth", L".exe", static_cast<DWORD>(exe.size()), exe.data(), nullptr))
        return;
    std::wstring commandLine = L"\"" + std::wstring(exe.data()) + L"\" config";
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(exe.data(), commandLine.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
        return;
    WaitForSingleObject(pi.hProcess, INFINITE);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
}
#endif

static void realInit() VS_NOEXCEPT {
    extendedErrorMessage.clear();

    MODULE_HANDLE_TYPE libraryHandle = nullptr;

    std::filesystem::path vsscriptPath = getLibraryPath();

    auto [pythonExePath, pythonSymbolPath] = readEnvConfig(vsscriptPath);

    if (pythonExePath.empty() || pythonSymbolPath.empty()) {
#ifdef VS_TARGET_OS_WINDOWS
        runConfigTool();
#else
        system("vapoursynth config >/dev/null 2>&1");
#endif
        std::tie(pythonExePath, pythonSymbolPath) = readEnvConfig(vsscriptPath);
    }

    if (pythonExePath.empty() || pythonSymbolPath.empty()) {
        extendedErrorMessage = "Python executable and library path couldn't be determined despite automatic configuration. Run `vapoursynth config` to set it for this Python installation and then try again.";
        return;
    }

    libraryHandle = LOAD_LIBRARY(pythonSymbolPath.c_str());
    if (!libraryHandle) {
        extendedErrorMessage = "Python library failed to load from " + pythonSymbolPath.u8string();
        return;
    }

    p_Py_DecRef = reinterpret_cast<decltype(_Py_DecRef) *>(GET_FUNCTION_ADDRESS(libraryHandle, "_Py_DecRef"));
    p_PyObject_GetAttrString = reinterpret_cast<decltype(PyObject_GetAttrString) *>(GET_FUNCTION_ADDRESS(libraryHandle, "PyObject_GetAttrString"));
    p_PyDict_GetItemString = reinterpret_cast<decltype(PyDict_GetItemString) *>(GET_FUNCTION_ADDRESS(libraryHandle, "PyDict_GetItemString"));
    p_PyCapsule_IsValid = reinterpret_cast<decltype(PyCapsule_IsValid) *>(GET_FUNCTION_ADDRESS(libraryHandle, "PyCapsule_IsValid"));
    p_PyCapsule_GetPointer = reinterpret_cast<decltype(PyCapsule_GetPointer) *>(GET_FUNCTION_ADDRESS(libraryHandle, "PyCapsule_GetPointer"));
    p_PyImport_ImportModule = reinterpret_cast<decltype(PyImport_ImportModule) *>(GET_FUNCTION_ADDRESS(libraryHandle, "PyImport_ImportModule"));
    p_Py_IsInitialized = reinterpret_cast<decltype(Py_IsInitialized) *>(GET_FUNCTION_ADDRESS(libraryHandle, "Py_IsInitialized"));
    p_Py_InitializeEx = reinterpret_cast<decltype(Py_InitializeEx) *>(GET_FUNCTION_ADDRESS(libraryHandle, "Py_InitializeEx"));
    p_PyGILState_Ensure = reinterpret_cast<decltype(PyGILState_Ensure) *>(GET_FUNCTION_ADDRESS(libraryHandle, "PyGILState_Ensure"));
    p_PyEval_SaveThread = reinterpret_cast<decltype(PyEval_SaveThread) *>(GET_FUNCTION_ADDRESS(libraryHandle, "PyEval_SaveThread"));
    p_Py_SetProgramName = reinterpret_cast<decltype(Py_SetProgramName) *>(GET_FUNCTION_ADDRESS(libraryHandle, "Py_SetProgramName"));

    if (!p_Py_DecRef || !p_PyObject_GetAttrString || !p_PyDict_GetItemString || !p_PyCapsule_IsValid || !p_PyCapsule_GetPointer || !p_PyImport_ImportModule
        || !p_Py_IsInitialized || !p_Py_InitializeEx || !p_PyGILState_Ensure || !p_PyEval_SaveThread || !p_Py_SetProgramName) {
        FREE_LIBRARY(libraryHandle);
        extendedErrorMessage = "Failed to load required Python API functions from " + pythonSymbolPath.u8string();
        return;
    }
    p_PyErr_Fetch = reinterpret_cast<decltype(p_PyErr_Fetch)>(GET_FUNCTION_ADDRESS(libraryHandle, "PyErr_Fetch"));
    p_PyObject_Str = reinterpret_cast<decltype(p_PyObject_Str)>(GET_FUNCTION_ADDRESS(libraryHandle, "PyObject_Str"));
    p_PyUnicode_AsUTF8AndSize = reinterpret_cast<decltype(p_PyUnicode_AsUTF8AndSize)>(GET_FUNCTION_ADDRESS(libraryHandle, "PyUnicode_AsUTF8AndSize"));

    int preInitialized = p_Py_IsInitialized();
    if (!preInitialized) {
        p_Py_SetProgramName(pythonExePath.wstring().c_str());
        p_Py_InitializeEx(0);
    }
    s = p_PyGILState_Ensure();
    if (import_vapoursynth()) {
        std::string reason = pendingPythonError();
        p_PyEval_SaveThread();
        FREE_LIBRARY(libraryHandle);
        extendedErrorMessage = "Failed to import the VapourSynth Python module" + (reason.empty() ? std::string(".") : ": " + reason);
        return;
    }
    // everything below asks for this version and relies on getting it
    if (!vpy4_getVSAPI(VAPOURSYNTH_API_VERSION)) {
        p_PyEval_SaveThread();
        FREE_LIBRARY(libraryHandle);
        extendedErrorMessage = "The VapourSynth Python module is older than this VSScript library, which needs API R" + std::to_string(VAPOURSYNTH_API_MAJOR) + "." + std::to_string(VAPOURSYNTH_API_MINOR) + ". Install the same version of both.";
        return;
    }
    if (vpy4_initVSScript()) {
        std::string reason = pendingPythonError();
        p_PyEval_SaveThread();
        FREE_LIBRARY(libraryHandle);
        extendedErrorMessage = "Failed to initialize the VapourSynth Python module for VSScript use" + (reason.empty() ? std::string(".") : ": " + reason);
        return;
    }
    ts = p_PyEval_SaveThread();
    initialized = true;
}

static int VS_CC getAPIVersion(void) VS_NOEXCEPT {
    return VSSCRIPT_API_VERSION;
}

static VSScript *VS_CC createScript(VSCore *core) VS_NOEXCEPT {
    VSScript *handle = new VSScript();
    handle->core = core;
    handle->id = ++scriptID;
    if (vpy4_createScript(handle)) {
        const VSAPI *vsapi = vpy4_getVSAPI(VAPOURSYNTH_API_VERSION);
        vsapi->freeCore(core);
        delete handle;
        return nullptr;
    } else {
        return handle;
    }
}

static int VS_CC evaluateBuffer(VSScript *handle, const char *buffer, const char *scriptFilename) VS_NOEXCEPT {
    assert(handle);
    std::lock_guard<std::mutex> lock(vsscriptlock);
    return vpy4_evaluateBuffer(handle, buffer, scriptFilename);
}

static int VS_CC evaluateFile(VSScript *handle, const char *scriptFilename) VS_NOEXCEPT {
    assert(handle);
    std::lock_guard<std::mutex> lock(vsscriptlock);
    return vpy4_evaluateFile(handle, scriptFilename);
}

static void VS_CC freeScript(VSScript *handle) VS_NOEXCEPT {
    std::lock_guard<std::mutex> lock(vsscriptlock);
    if (handle) {
        vpy4_freeScript(handle);
        delete handle;
    }
}

static const char *VS_CC getError(VSScript *handle) VS_NOEXCEPT {
    std::lock_guard<std::mutex> lock(vsscriptlock);
    if (handle)
        return vpy4_getError(handle);
    else
        return "Invalid handle (NULL)";
}

static int VS_CC getExitCode(VSScript *handle) VS_NOEXCEPT {
    std::lock_guard<std::mutex> lock(vsscriptlock);
    if (handle)
        return handle->exitCode;
    else
        return 0;
}

static const VSAPI *VS_CC getVSApi(int version) VS_NOEXCEPT {
    std::lock_guard<std::mutex> lock(vsscriptlock);
    return vpy4_getVSAPI(version);
}

static VSNode *downloadIfGPUResident(VSScript *handle, VSNode *node) {
    if (!node)
        return nullptr;
    const VSAPI *vsapi = vpy4_getVSAPI(VAPOURSYNTH_API_VERSION);
    if (vsapi->getNodeResidency(node) != nrGPU)
        return node;
    VSCore *core = vpy4_getCore(handle);
    VSMap *args = vsapi->createMap();
    vsapi->mapConsumeNode(args, "clip", node, maAppend);
    VSMap *result = vsapi->invoke(vsapi->getPluginByID(VSH_STD_PLUGIN_ID, core), "GPUDownload", args);
    vsapi->freeMap(args);
    VSNode *wrapped = nullptr;
    /* The caller's node has already been consumed into the arguments, so a failure here
       cannot be handed back: the callers report it as a missing output node or a bare
       nonzero, neither of which says why. Log what GPUDownload actually complained about
       while the map that holds the string is still alive. */
    const char *invokeError = vsapi->mapGetError(result);
    if (!invokeError)
        wrapped = vsapi->mapGetNode(result, "clip", 0, nullptr);
    else
        vsapi->logMessage(mtCritical, (std::string("Failed to automatically insert GPUDownload for a GPU resident script output: ") + invokeError).c_str(), core);
    vsapi->freeMap(result);
    if (wrapped)
        vsapi->logMessage(mtInformation, "GPUDownload automatically inserted for a GPU resident script output; pass sgfAllowGPUResident to consume it directly", core);
    return wrapped;
}

static VSNode *VS_CC getOutputNodeEx(VSScript *handle, int index, int flags) VS_NOEXCEPT {
    std::lock_guard<std::mutex> lock(vsscriptlock);
    VSNode *node = vpy4_getOutput(handle, index);
    return (flags & sgfAllowGPUResident) ? node : downloadIfGPUResident(handle, node);
}

static VSNode *VS_CC getOutputAlphaNodeEx(VSScript *handle, int index, int flags) VS_NOEXCEPT {
    std::lock_guard<std::mutex> lock(vsscriptlock);
    VSNode *node = vpy4_getAlphaOutput(handle, index);
    return (flags & sgfAllowGPUResident) ? node : downloadIfGPUResident(handle, node);
}

static VSNode *VS_CC getOutputNode(VSScript *handle, int index) VS_NOEXCEPT {
    return getOutputNodeEx(handle, index, 0);
}

static VSNode *VS_CC getOutputAlphaNode(VSScript *handle, int index) VS_NOEXCEPT {
    return getOutputAlphaNodeEx(handle, index, 0);
}

static int VS_CC getAltOutputMode(VSScript *handle, int index) VS_NOEXCEPT {
    std::lock_guard<std::mutex> lock(vsscriptlock);
    return vpy4_getAltOutputMode(handle, index);
}

static VSCore *VS_CC getCore(VSScript *handle) VS_NOEXCEPT {
    std::lock_guard<std::mutex> lock(vsscriptlock);
    return vpy4_getCore(handle);
}

static int VS_CC getVariableEx(VSScript *handle, const char *name, VSMap *dst, int flags) VS_NOEXCEPT {
    std::lock_guard<std::mutex> lock(vsscriptlock);
    int result = vpy4_getVariable(handle, name, dst);
    if (result || (flags & sgfAllowGPUResident))
        return result;

    const VSAPI *vsapi = vpy4_getVSAPI(VAPOURSYNTH_API_VERSION);
    const int type = vsapi->mapGetType(dst, name);
    const int num = vsapi->mapNumElements(dst, name);

    if (type == ptVideoFrame) {
        /* A frame has already left its node, so there is nothing to wrap a download around;
           failing is the only answer that does not hand a caller memory it cannot read. */
        for (int i = 0; i < num; i++) {
            const VSFrame *frame = vsapi->mapGetFrame(dst, name, i, nullptr);
            const bool gpu = vsapi->getFrameResidency(frame) == nrGPU;
            vsapi->freeFrame(frame);
            if (gpu) {
                vsapi->mapDeleteKey(dst, name);
                return 1;
            }
        }
    } else if (type == ptVideoNode) {
        std::vector<VSNode *> nodes(num, nullptr);
        bool anyWrapped = false;
        for (int i = 0; i < num; i++) {
            nodes[i] = vsapi->mapGetNode(dst, name, i, nullptr);
            if (vsapi->getNodeResidency(nodes[i]) == nrGPU) {
                nodes[i] = downloadIfGPUResident(handle, nodes[i]);
                anyWrapped = true;
                if (!nodes[i]) {
                    for (VSNode *n : nodes)
                        vsapi->freeNode(n);
                    vsapi->mapDeleteKey(dst, name);
                    return 1;
                }
            }
        }
        if (anyWrapped) {
            for (int i = 0; i < num; i++)
                vsapi->mapConsumeNode(dst, name, nodes[i], i == 0 ? maReplace : maAppend);
        } else {
            for (VSNode *n : nodes)
                vsapi->freeNode(n);
        }
    }
    return 0;
}

static int VS_CC getVariable(VSScript *handle, const char *name, VSMap *dst) VS_NOEXCEPT {
    return getVariableEx(handle, name, dst, 0);
}

static int VS_CC setVariable(VSScript *handle, const VSMap *vars) VS_NOEXCEPT {
    std::lock_guard<std::mutex> lock(vsscriptlock);
    return vpy4_setVariables(handle, vars);
}

static void VS_CC evalSetWorkingDir(VSScript *handle, int setCWD) VS_NOEXCEPT {
    assert(handle);
    std::lock_guard<std::mutex> lock(vsscriptlock);
    handle->setCWD = setCWD;
}

static int VS_CC getAvailableOutputNodesEx(VSScript *handle, int size, int *dst, [[maybe_unused]] int flags) VS_NOEXCEPT {
    assert(size <= 0 || dst);
    std::lock_guard<std::mutex> lock(vsscriptlock);
    int count = vpy4_getAvailableOutputNodes(handle, size, dst);
    if (size > 0)
        std::sort(dst, dst + std::min(size, count));
    return count;
}

static int VS_CC getAvailableOutputNodes(VSScript *handle, int size, int *dst) VS_NOEXCEPT {
    return getAvailableOutputNodesEx(handle, size, dst, 0);
}

static VSSCRIPTAPI vsscript_api = {
    &getAPIVersion,
    &getVSApi,
    &createScript,
    &getCore,
    &evaluateBuffer,
    &evaluateFile,
    &getError,
    &getExitCode,
    &getVariable,
    &setVariable,
    &getOutputNode,
    &getOutputAlphaNode,
    &getAltOutputMode,
    &freeScript,
    &evalSetWorkingDir,
    &getAvailableOutputNodes,
    &getOutputNodeEx,
    &getOutputAlphaNodeEx,
    &getAvailableOutputNodesEx,
    &getVariableEx
};

static const std::string versionErrorText = "The requested VSScript API version is not provided by this library, which implements R" + std::to_string(VSSCRIPT_API_MAJOR) + "." + std::to_string(VSSCRIPT_API_LATEST_MINOR);
static std::atomic<const char *> versionError = nullptr;

const VSSCRIPTAPI *VS_CC getVSScriptAPI(int version) VS_NOEXCEPT {
    int apiMajor = (version >> 16);
    int apiMinor = (version & 0xFFFF);

    if (apiMajor == VSSCRIPT_API_MAJOR && apiMinor <= VSSCRIPT_API_LATEST_MINOR) {
        std::call_once(flag, realInit);
        if (initialized) {
            return &vsscript_api;
        }
    } else {
        versionError = versionErrorText.c_str();
    }
    return nullptr;
}

const char *VS_CC getVSScriptAPILastError() VS_NOEXCEPT {
    if (!extendedErrorMessage.empty())
        return extendedErrorMessage.c_str();
    return versionError;
}