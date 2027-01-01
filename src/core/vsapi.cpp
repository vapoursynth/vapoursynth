/*
* Copyright (c) 2012-2020 Fredrik Mellbin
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

#include "vscore.h"
#include "cpufeatures.h"
#include "lockorder.h"
#include "VSHelper4.h"
#include "vstiled.h"
#include "vsvulkanframe.h"
#include "vsvulkanshader.h"
#include "VSVulkan4.h"
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>

using namespace vsh;

static constexpr int64_t staticZero = 0;
static constexpr int64_t staticOne = 1;

static int VS_CC configPlugin(const char *identifier, const char *defaultNamespace, const char *name, int pluginVersion, int apiVersion, int flags, VSPlugin *plugin) VS_NOEXCEPT {
    assert(identifier && defaultNamespace && name && plugin);
    return plugin->configPlugin(identifier, defaultNamespace, name, pluginVersion, apiVersion, flags);
}

static int VS_CC registerFunction(const char *name, const char *args, const char *returnType, VSPublicFunction argsFunc, void *functionData, VSPlugin *plugin) VS_NOEXCEPT {
    assert(name && args && returnType && argsFunc && plugin);
    return plugin->registerFunction(name, args, returnType, argsFunc, functionData);
}

static const VSFrame *VS_CC addFrameRef(const VSFrame *frame) VS_NOEXCEPT {
    assert(frame);
    const_cast<VSFrame *>(frame)->add_ref();
    return frame;
}

static VSNode *VS_CC addNodeRef(VSNode *node) VS_NOEXCEPT {
    assert(node);
    node->add_ref();
    return node;
}

static ptrdiff_t VS_CC getStride(const VSFrame *frame, int plane) VS_NOEXCEPT {
    assert(frame);
    return frame->getStride(plane);
}

static const uint8_t *VS_CC getReadPtr(const VSFrame *frame, int plane) VS_NOEXCEPT {
    assert(frame);
    return frame->getReadPtr(plane);
}

static uint8_t *VS_CC getWritePtr(VSFrame *frame, int plane) VS_NOEXCEPT {
    assert(frame);
    return frame->getWritePtr(plane);
}

static void VS_CC getFrameAsync(int n, VSNode *clip, VSFrameDoneCallback fdc, void *userData) VS_NOEXCEPT {
    assert(clip && fdc);
    int numFrames = (clip->getNodeType() == mtVideo) ? clip->getVideoInfo().numFrames : clip->getAudioInfo().numFrames;
    VSFrameContext *ctx = new VSFrameContext(n, clip, fdc, userData, true, false);

    if (n < 0 || n >= numFrames)
        ctx->setError("Invalid frame number " + std::to_string(n) + " requested, clip only has " + std::to_string(numFrames) + " frames");

    clip->getFrame(ctx);
}

struct GetFrameWaiter {
    std::mutex b;
    std::condition_variable a;
    const VSFrame *r = nullptr;
    bool done = false;
    char *errorMsg;
    int bufSize;
    GetFrameWaiter(char *errorMsg, int bufSize) : errorMsg(errorMsg), bufSize(bufSize) {}
};

static void VS_CC frameWaiterCallback(void *userData, const VSFrame *frame, int n, VSNode *node, const char *errorMsg) VS_NOEXCEPT {
    GetFrameWaiter *g = static_cast<GetFrameWaiter *>(userData);
    std::lock_guard<std::mutex> l(g->b);
    g->r = frame;
    if (g->errorMsg && g->bufSize > 0) {
        memset(g->errorMsg, 0, g->bufSize);
        if (errorMsg) {
            strncpy(g->errorMsg, errorMsg, g->bufSize);
            g->errorMsg[g->bufSize - 1] = 0;
        }
    }
    g->done = true;
    g->a.notify_one();
}

static const VSFrame *VS_CC getFrame(int n, VSNode *node, char *errorMsg, int bufSize) VS_NOEXCEPT {
    assert(node);
    int numFrames = (node->getNodeType() == mtVideo) ? node->getVideoInfo().numFrames : node->getAudioInfo().numFrames;
    if (n < 0 || n >= numFrames) {
        if (errorMsg && bufSize > 0) {
            memset(errorMsg, 0, bufSize);
            if (errorMsg) {
                strncpy(errorMsg, ("Invalid frame number " + std::to_string(n) + " requested, clip only has " + std::to_string(numFrames) + " frames").c_str(), bufSize);
                errorMsg[bufSize - 1] = 0;
            }
        }
        return nullptr;
    }

    GetFrameWaiter g(errorMsg, bufSize);
    std::unique_lock<std::mutex> l(g.b);
    node->getFrame(new VSFrameContext(n, node, &frameWaiterCallback, &g, false, true));
    g.a.wait(l, [&g] { return g.done; });
    return g.r;
}

static void VS_CC requestFrameFilter(int n, VSNode *node, VSFrameContext *frameCtx) VS_NOEXCEPT {
    assert(node && frameCtx);
    frameCtx->reqList.emplace_back(NodeOutputKey(node, node->clampFrameNumber(n)));
}

static const VSFrame *VS_CC getFrameFilter(int n, VSNode *node, VSFrameContext *frameCtx) VS_NOEXCEPT {
    assert(node && frameCtx);

    auto key = NodeOutputKey(node, node->clampFrameNumber(n));
    for (size_t i = 0; i < frameCtx->availableFrames.size(); i++) {
        const auto &tmp = frameCtx->availableFrames[i];
        if (tmp.first == key) {
            tmp.second->add_ref();
            return tmp.second.get();
        }
    }
    return nullptr;
}

static void VS_CC freeFrame(const VSFrame *frame) VS_NOEXCEPT {
    if (frame)
        const_cast<VSFrame *>(frame)->release();
}

static void VS_CC freeNode(VSNode *clip) VS_NOEXCEPT {
    if (clip)
        clip->release();
}

static VSFrame *VS_CC newVideoFrame(const VSVideoFormat *format, int width, int height, const VSFrame *propSrc, VSCore *core) VS_NOEXCEPT {
    assert(format && core);
    return new VSFrame(*format, width, height, propSrc, core);
}

static bool uniformPlaneSrcResidency(const VSVideoFormat &format, const VSFrame **planeSrc) {
    const VSFrame *first = nullptr;
    for (int i = 0; i < format.numPlanes; i++) {
        if (!planeSrc[i])
            continue;
        if (!first)
            first = planeSrc[i];
        else if (planeSrc[i]->isGPUResident() != first->isGPUResident())
            return false;
    }
    return true;
}

static VSFrame *VS_CC newVideoFrame2(const VSVideoFormat *format, int width, int height, const VSFrame **planeSrc, const int *planes, const VSFrame *propSrc, VSCore *core) VS_NOEXCEPT {
    assert(format && core);
    VSFrame::checkVideoFrameFormat(*format, width, height, core);
    if (!uniformPlaneSrcResidency(*format, planeSrc))
        return nullptr;
    return new VSFrame(*format, width, height, planeSrc, planes, propSrc, core);
}

static VSFrame *VS_CC copyFrame(const VSFrame *frame, VSCore *core) VS_NOEXCEPT {
    assert(frame && core);
    return new VSFrame(*frame);
}

static void VS_CC mapSetError(VSMap *map, const char *errorMessage) VS_NOEXCEPT {
    assert(map && errorMessage);
    map->setError(errorMessage ? errorMessage : "Error: no error specified");
}

static const char *VS_CC mapGetError(const VSMap *map) VS_NOEXCEPT {
    assert(map);
    return map->getErrorMessage();
}

static void VS_CC setFilterError(const char *errorMessage, VSFrameContext *context) VS_NOEXCEPT {
    assert(errorMessage && context);
    context->setError(errorMessage);
}

static const VSVideoInfo *VS_CC getVideoInfo(VSNode *node) VS_NOEXCEPT {
    assert(node && node->getNodeType() == mtVideo);
    return &node->getVideoInfo();
}

static const VSVideoFormat *VS_CC getVideoFrameFormat(const VSFrame *f) VS_NOEXCEPT {
    assert(f);
    return f->getVideoFormat();
}

static int VS_CC getFrameWidth(const VSFrame *f, int plane) VS_NOEXCEPT {
    assert(f);
    assert(plane >= 0);
    return f->getWidth(plane);
}

static int VS_CC getFrameHeight(const VSFrame *f, int plane) VS_NOEXCEPT {
    assert(f);
    assert(plane >= 0);
    return f->getHeight(plane);
}

static const VSMap *VS_CC getFramePropertiesRO(const VSFrame *frame) VS_NOEXCEPT {
    assert(frame);
    return &frame->getConstProperties();
}

static VSMap *VS_CC getFramePropertiesRW(VSFrame *frame) VS_NOEXCEPT {
    assert(frame);
    return &frame->getProperties();
}

static int VS_CC mapNumKeys(const VSMap *map) VS_NOEXCEPT {
    assert(map);
    return static_cast<int>(map->size());
}

static const char *VS_CC mapGetKey(const VSMap *map, int index) VS_NOEXCEPT {
    assert(map);
    return map->key(static_cast<size_t>(index));
}

static const char *remapColorRange(const char *key) {
    return !strcmp(key, "_ColorRange") ? "_Range" : key;
}

static int VS_CC mapNumElements(const VSMap *map, const char *key) VS_NOEXCEPT {
    assert(map && key);
    VSArrayBase *val = map->find(remapColorRange(key));
    return val ? static_cast<int>(val->size()) : -1;
}

static int VS_CC mapGetType(const VSMap *map, const char *key) VS_NOEXCEPT {
    assert(map && key);
    VSArrayBase *val = map->find(remapColorRange(key));
    return val ? val->type() : ptUnset;
}

static VSArrayBase *propGetShared(const VSMap *map, const char *key, int index, int *error, VSPropertyType propType) noexcept {
    assert(map && key && index >= 0);

    if (error)
        *error = peSuccess;

    if (map->hasError()) {
        if (error)
            *error = peError;
        else
            VS_FATAL_ERROR(("Property read unsuccessful on map with error set but no error output: " + std::string(key)).c_str());
        return nullptr;
    }

    VSArrayBase *arr = map->find(key);

    if (!arr) {
        if (error)
            *error = peUnset;
        else
            VS_FATAL_ERROR(("Property read unsuccessful due to missing key but no error output: " + std::string(key)).c_str());
        return nullptr;
    }

    if (index < 0 || index >= static_cast<int>(arr->size())) {
        if (error)
            *error = peIndex;
        else
            VS_FATAL_ERROR(("Property read unsuccessful due to out of bounds index but no error output: " + std::string(key)).c_str());
        return nullptr;
    }

    if (arr->type() != propType) {
        if (error)
            *error = peType;
        else
            VS_FATAL_ERROR(("Property read unsuccessful due to wrong type but no error output: " + std::string(key)).c_str());
        return nullptr;
    }

    return arr;
}

static int64_t flipRangeProperty(int64_t range) {
    if (range == 0)
        return 1;
    else if (range == 1)
        return 0;
    else
        return range;
}

static int64_t VS_CC mapGetInt(const VSMap *map, const char *key, int index, int *error) VS_NOEXCEPT {
    bool remapColorRange = !strcmp(key, "_ColorRange");
    VSArrayBase *arr = propGetShared(map, remapColorRange ? "_Range" : key, index, error, ptInt);
    if (arr)
        return remapColorRange ? flipRangeProperty(reinterpret_cast<const VSIntArray *>(arr)->at(index)) : reinterpret_cast<const VSIntArray *>(arr)->at(index);
    else
        return 0;
}

static int VS_CC mapGetIntSaturated(const VSMap *map, const char *key, int index, int *error) VS_NOEXCEPT {
    return int64ToIntS(mapGetInt(map, key, index, error));
}

static double VS_CC mapGetFloat(const VSMap *map, const char *key, int index, int *error) VS_NOEXCEPT {
    VSArrayBase *arr = propGetShared(map, key, index, error, ptFloat);
    if (arr)
        return reinterpret_cast<const VSFloatArray *>(arr)->at(index);
    else
        return 0;
}

static float VS_CC mapGetFloatSaturated(const VSMap *map, const char *key, int index, int *error) VS_NOEXCEPT {
    return doubleToFloatS(mapGetFloat(map, key, index, error));
}

static const char *VS_CC mapGetData(const VSMap *map, const char *key, int index, int *error) VS_NOEXCEPT {
    VSArrayBase *arr = propGetShared(map, key, index, error, ptData);
    if (arr)
        return reinterpret_cast<const VSDataArray *>(arr)->at(index).data.c_str();
    else
        return nullptr;
}

static int VS_CC mapGetDataSize(const VSMap *map, const char *key, int index, int *error) VS_NOEXCEPT {
    VSArrayBase *arr = propGetShared(map, key, index, error, ptData);
    if (arr)
        return static_cast<int>(reinterpret_cast<const VSDataArray *>(arr)->at(index).data.size());
    else
        return -1;
}

static int VS_CC mapGetDataTypeHint(const VSMap *map, const char *key, int index, int *error) VS_NOEXCEPT {
    VSArrayBase *arr = propGetShared(map, key, index, error, ptData);
    if (arr)
        return reinterpret_cast<const VSDataArray *>(arr)->at(index).typeHint;
    else
        return dtUnknown;
}

static VSNode *VS_CC mapGetNode(const VSMap *map, const char *key, int index, int *error) VS_NOEXCEPT {
    int dummyError;
    VSArrayBase *arr = propGetShared(map, key, index, &dummyError, ptVideoNode);
    if (arr) {
        VSNode *ref = reinterpret_cast<VSVideoNodeArray *>(arr)->at(index).get();
        ref->add_ref();
        if (error)
            *error = dummyError;
        return ref;
    } else {
        arr = propGetShared(map, key, index, error, ptAudioNode);
        if (arr) {
            VSNode *ref = reinterpret_cast<VSAudioNodeArray *>(arr)->at(index).get();
            ref->add_ref();
            return ref;
        } else {
            return nullptr;
        }
    }
}

static const VSFrame *VS_CC mapGetFrame(const VSMap *map, const char *key, int index, int *error) VS_NOEXCEPT {
    int dummyError;
    VSArrayBase *arr = propGetShared(map, key, index, &dummyError, ptVideoFrame);
    if (arr) {
        VSFrame *ref = reinterpret_cast<VSVideoFrameArray *>(arr)->at(index).get();
        ref->add_ref();
        if (error)
            *error = dummyError;
        return ref;
    } else {
        arr = propGetShared(map, key, index, error, ptAudioFrame);
        if (arr) {
            VSFrame *ref = reinterpret_cast<VSAudioFrameArray *>(arr)->at(index).get();
            ref->add_ref();
            return ref;
        } else {
            return nullptr;
        }
    }
}

static int VS_CC mapDeleteKey(VSMap *map, const char *key) VS_NOEXCEPT {
    assert(map && key);
    bool result = map->erase(key);
    if (!strcmp(key, "_ColorRange"))
        result = map->erase("_Range") || result;
    return result;
}

static inline bool isAlphaUnderscore(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static inline bool isAlphaNumUnderscore(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

static bool isValidVSMapKey(const char *s) {
    if (!s)
        return false;
    if (!isAlphaUnderscore(*s))
        return false;
    s++;
    while (*s) {
        if (!isAlphaNumUnderscore(*s))
            return false;
        s++;
    }
    return true;
}


static int VS_CC mapSetEmpty(VSMap *map, const char *key, int type) VS_NOEXCEPT {
    assert(map && key);
    if (!isValidVSMapKey(key))
        return 1;

    std::string skey = (type == ptInt) ? remapColorRange(key) : key;
    if (map->find(skey))
        return 1;
    if (map->isFrameProperties() && VSMap::refusedInFrameProperties(static_cast<VSPropertyType>(type)))
        return 1;

    switch (type) {
        case ptInt:
            map->insert(skey, new VSIntArray);
            break;
        case ptFloat:
            map->insert(skey, new VSFloatArray);
            break;
        case ptData:
            map->insert(skey, new VSDataArray);
            break;
        case ptVideoNode:
            map->insert(skey, new VSVideoNodeArray);
            break;
        case ptAudioNode:
            map->insert(skey, new VSAudioNodeArray);
            break;
        case ptVideoFrame:
            map->insert(skey, new VSVideoFrameArray);
            break;
        case ptAudioFrame:
            map->insert(skey, new VSAudioFrameArray);
            break;
        case ptFunction:
            map->insert(skey, new VSFunctionArray);
            break;
        default:
            return 1;
    }
    return 0;
}

template<typename T, VSPropertyType propType>
bool propSetShared(VSMap *map, const char *key, const T &val, int append) {
    assert(map && key);
    if (append != maReplace && append != maAppend)
        VS_FATAL_ERROR(("Invalid prop append mode given when setting key '" + std::string(key) + "'").c_str());

    if constexpr (VSMap::refusedInFrameProperties(propType)) {
        if (map->isFrameProperties())
            return false;
    }

    if (!isValidVSMapKey(key))
        return false;
    std::string skey = key;

    if (append == maReplace) {
        VSArray<T, propType> *v = new VSArray<T, propType>();
        v->push_back(val);
        map->insert(key, v);
        return true;
    } else {
        VSArrayBase *arr = map->find(skey);
        if (arr && arr->type() == propType) {
            arr = map->detach(skey);
            reinterpret_cast<VSArray<T, propType> *>(arr)->push_back(val);
            return true;
        } else if (arr) {
            return false;
        } else {
            VSArray<T, propType> *v = new VSArray<T, propType>();
            v->push_back(val);
            map->insert(key, v);
            return true;
        }
    }
}

static int VS_CC mapSetInt(VSMap *map, const char *key, int64_t i, int append) VS_NOEXCEPT {
    bool remapRange = !strcmp(key, "_ColorRange");
    const char *key_ = remapRange ? "_Range" : key;
    return !propSetShared<int64_t, ptInt>(map, key_, remapRange ? flipRangeProperty(i) : i, append);
}

static int VS_CC mapSetFloat(VSMap *map, const char *key, double d, int append) VS_NOEXCEPT {
    return !propSetShared<double, ptFloat>(map, key, d, append);
}

static int VS_CC mapSetData(VSMap *map, const char *key, const char *d, int length, int type, int append) VS_NOEXCEPT {
    return !propSetShared<VSMapData, ptData>(map, key, { static_cast<VSDataTypeHint>(type), (length >= 0) ? std::string(d, length) : std::string(d) }, append);
}

static int VS_CC mapSetNode(VSMap *map, const char *key, VSNode *node, int append) VS_NOEXCEPT {
    if (node == nullptr || node->getNodeType() == mtVideo)
        return !propSetShared<PVSNode, ptVideoNode>(map, key, { node, true }, append);
    else
        return !propSetShared<PVSNode, ptAudioNode>(map, key, { node, true }, append);
}

static int VS_CC mapConsumeNode(VSMap *map, const char *key, VSNode *node, int append) VS_NOEXCEPT {
    if (node == nullptr || node->getNodeType() == mtVideo)
        return !propSetShared<PVSNode, ptVideoNode>(map, key, {node, false}, append);
    else
        return !propSetShared<PVSNode, ptAudioNode>(map, key, {node, false}, append);
}

static int VS_CC mapSetFrame(VSMap *map, const char *key, const VSFrame *frame, int append) VS_NOEXCEPT {
    if (frame == nullptr || frame->getFrameType() == mtVideo)
        return !propSetShared<PVSFrame, ptVideoFrame>(map, key, { const_cast<VSFrame *>(frame), true }, append);
    else
        return !propSetShared<PVSFrame, ptAudioFrame>(map, key, { const_cast<VSFrame *>(frame), true }, append);
}

static int VS_CC mapConsumeFrame(VSMap *map, const char *key, const VSFrame *frame, int append) VS_NOEXCEPT {
    if (frame == nullptr || frame->getFrameType() == mtVideo)
        return !propSetShared<PVSFrame, ptVideoFrame>(map, key, {const_cast<VSFrame *>(frame), false}, append);
    else
        return !propSetShared<PVSFrame, ptAudioFrame>(map, key, {const_cast<VSFrame *>(frame), false}, append);
}

static VSMap *VS_CC invoke(VSPlugin *plugin, const char *name, const VSMap *args) VS_NOEXCEPT {
    assert(plugin && name && args);
    return plugin->invoke(name, *args);
}

static VSMap *VS_CC createMap() VS_NOEXCEPT {
    return new VSMap();
}

static void VS_CC freeMap(VSMap *map) VS_NOEXCEPT {
    delete map;
}

static void VS_CC clearMap(VSMap *map) VS_NOEXCEPT {
    assert(map);
    map->clear();
}

static void VS_CC copyMap(const VSMap *src, VSMap *dst) VS_NOEXCEPT {
    assert(src && dst);
    dst->copy(src);
}

static VSCore *VS_CC createCore(int flags) VS_NOEXCEPT {
    return new VSCore(flags);
}

static void VS_CC freeCore(VSCore *core) VS_NOEXCEPT {
    if (core)
        core->freeCore();
}

static VSPlugin *VS_CC getPluginByID(const char *identifier, VSCore *core) VS_NOEXCEPT {
    assert(identifier && core);
    return core->getPluginByID(identifier);
}

static VSPlugin *VS_CC getPluginByNamespace(const char *ns, VSCore *core) VS_NOEXCEPT {
    assert(ns && core);
    return core->getPluginByNamespace(ns);
}

static VSPlugin *VS_CC getNextPlugin(VSPlugin *plugin, VSCore *core) VS_NOEXCEPT {
    assert(core);
    return core->getNextPlugin(plugin);
}

const char *VS_CC getPluginName(VSPlugin *plugin) VS_NOEXCEPT {
    assert(plugin);
    return plugin->getName().c_str();
}

const char *VS_CC getPluginID(VSPlugin *plugin) VS_NOEXCEPT {
    assert(plugin);
    return plugin->getID().c_str();
}

const char *VS_CC getPluginNamespace(VSPlugin *plugin) VS_NOEXCEPT {
    assert(plugin);
    return plugin->getNamespace().c_str();
}

static VSPluginFunction *VS_CC getNextPluginFunction(VSPluginFunction *func, VSPlugin *plugin) VS_NOEXCEPT {
    assert(plugin);
    return plugin->getNextFunction(func);
}

static VSPluginFunction *VS_CC getPluginFunctionByName(const char *name, VSPlugin *plugin) VS_NOEXCEPT {
    assert(name && plugin);
    return plugin->getFunctionByName(name);
}

static const char *VS_CC getPluginFunctionName(VSPluginFunction *func) VS_NOEXCEPT {
    assert(func);
    return func->getName().c_str();
}

static const char *VS_CC getPluginFunctionArguments(VSPluginFunction *func) VS_NOEXCEPT {
    assert(func);
    return func->getArguments().c_str();
}

static const char *VS_CC getPluginFunctionReturnType(VSPluginFunction *func) VS_NOEXCEPT {
    assert(func);
    return func->getReturnType().c_str();
}

static VSFunction *VS_CC mapGetFunction(const VSMap *map, const char *key, int index, int *error) VS_NOEXCEPT {
    const VSArrayBase *arr = propGetShared(map, key, index, error, ptFunction);
    if (arr) {
        VSFunction *ref = reinterpret_cast<const VSFunctionArray *>(arr)->at(index).get();
        ref->add_ref();
        return ref;
    } else {
        return nullptr;
    }
}

static int VS_CC mapSetFunction(VSMap *map, const char *key, VSFunction *func, int append) VS_NOEXCEPT {
    return !propSetShared<PVSFunction, ptFunction>(map, key, { func, true }, append);
}

static int VS_CC mapConsumeFunction(VSMap *map, const char *key, VSFunction *func, int append) VS_NOEXCEPT {
    return !propSetShared<PVSFunction, ptFunction>(map, key, {func, false}, append);
}

static void VS_CC callFunction(VSFunction *func, const VSMap *in, VSMap *out) VS_NOEXCEPT {
    assert(func && in && out);
    func->call(in, out);
}

static VSFunction *VS_CC createFunction(VSPublicFunction func, void *userData, VSFreeFunctionData free, VSCore *core) VS_NOEXCEPT {
    assert(func && core);
    return new VSFunction(func, userData, free, core);
}

static void VS_CC freeFunction(VSFunction *f) VS_NOEXCEPT {
    if (f)
        f->release();
}

static void VS_CC releaseFrameEarly(VSNode *node, int n, VSFrameContext *frameCtx) VS_NOEXCEPT {
    assert(node && frameCtx);
    /* Not clamped: a request clamped onto an edge frame shares its entries, which this drops all of. */
    auto key = NodeOutputKey(node, n);
    for (size_t i = 0; i < frameCtx->availableFrames.size(); i++) {
        auto &tmp = frameCtx->availableFrames[i];
        if (tmp.first == key) {
            tmp.first = NodeOutputKey(nullptr, -1);
            tmp.second.reset();
        }
    }
}

void VS_CC cacheFrame(const VSFrame *frame, int n, VSFrameContext *frameCtx) VS_NOEXCEPT {
    assert(frame && n >= 0 && frameCtx);
    frameCtx->key.first->cacheFrame(frame, n);
}

static VSFunction *VS_CC addFunctionRef(VSFunction *func) VS_NOEXCEPT {
    assert(func);
    func->add_ref();
    return func;
}

static int64_t VS_CC setMaxCacheSize(int64_t bytes, VSCore *core) VS_NOEXCEPT {
    assert(core);
    if (bytes <= 0)
        return core->memory->limit();
    return core->memory->set_limit(bytes);
}

static int VS_CC setThreadCount(int threads, VSCore *core) VS_NOEXCEPT {
    assert(core);
    return static_cast<int>(core->threadPool->setThreadCount(std::max(threads, 0)));
}

static const char *VS_CC getPluginPath(const VSPlugin *plugin) VS_NOEXCEPT {
    assert(plugin);
    if (!plugin)
        return nullptr;
    if (!plugin->getFilename().empty())
        return plugin->getFilename().c_str();
    else
        return nullptr;
}

static int VS_CC getPluginVersion(const VSPlugin *plugin) VS_NOEXCEPT {
    assert(plugin);
    if (!plugin)
        return -1;
    return plugin->getPluginVersion();
}

static const int64_t *VS_CC mapGetIntArray(const VSMap *map, const char *key, int *error) VS_NOEXCEPT {
    bool remapRange = !strcmp(key, "_ColorRange");
    const VSArrayBase *arr = propGetShared(map, remapRange ? "_Range" : key, 0, error, ptInt);
    if (arr) {
        if (remapRange) {
            auto *intArr = reinterpret_cast<const VSIntArray *>(arr);
            if (intArr->size() == 1)
                return flipRangeProperty(intArr->at(0)) == 1 ? &staticOne : &staticZero;
            else
                return intArr->getDataPointer();

        } else {
            return reinterpret_cast<const VSIntArray *>(arr)->getDataPointer();
        }
    } else {
        return nullptr;
    }
}

static const double *VS_CC mapGetFloatArray(const VSMap *map, const char *key, int *error) VS_NOEXCEPT {
    const VSArrayBase *arr = propGetShared(map, key, 0, error, ptFloat);
    if (arr) {
        return reinterpret_cast<const VSFloatArray *>(arr)->getDataPointer();
    } else {
        return nullptr;
    }
}

static int VS_CC mapSetIntArray(VSMap *map, const char *key, const int64_t *i, int size) VS_NOEXCEPT {
    assert(map && key && size >= 0);
    if (size < 0)
        return 1;
    if (!isValidVSMapKey(key))
        return 1;
    bool remapRange = !strcmp(key, "_ColorRange");
    if (remapRange) {
        std::vector<int64_t> flipped;
        flipped.resize(size);
        for (int j = 0; j < size; j++)
            flipped[j] = flipRangeProperty(i[j]);
        map->insert("_Range", new VSIntArray(flipped.data(), size));
    } else {
        map->insert(key, new VSIntArray(i, size));
    }
    return 0;
}

static int VS_CC mapSetFloatArray(VSMap *map, const char *key, const double *d, int size) VS_NOEXCEPT {
    assert(map && key && size >= 0);
    if (size < 0)
        return 1;
    if (!isValidVSMapKey(key))
        return 1;
    map->insert(key, new VSFloatArray(d, size));
    return 0;
}

static void VS_CC logMessage(int msgType, const char *msg, VSCore *core) VS_NOEXCEPT {
    assert(msg && core);
    core->logMessage(static_cast<VSMessageType>(msgType), msg);
}

static VSLogHandle *VS_CC addLogHandler(VSLogHandler handler, VSLogHandlerFree free, void *userData, VSCore *core) VS_NOEXCEPT {
    assert(handler && core);
    return core->addLogHandler(handler, free, userData);
}

static int VS_CC removeLogHandler(VSLogHandle *handle, VSCore *core) VS_NOEXCEPT {
    assert(handle && core);
    return core->removeLogHandler(reinterpret_cast<VSLogHandle *>(handle));
}

static void VS_CC getCoreInfo(VSCore *core, VSCoreInfo *info) VS_NOEXCEPT {
    assert(core && info);
    core->getCoreInfo(*info);
}

static void VS_CC getCoreInfo2(VSCore *core, VSCoreInfo2 *info) VS_NOEXCEPT {
    assert(core && info);
    core->getCoreInfo2(*info);
}

static void VS_CC createVideoFilter(VSMap *out, const char *name, const VSVideoInfo *vi, VSFilterGetFrame getFrame, VSFilterFree free, int filterMode, const VSFilterDependency *dependencies, int numDeps, void *instanceData, VSCore *core) VS_NOEXCEPT {
    assert(out && name && vi && getFrame && core);
    core->createVideoFilter(out, name, vi, getFrame, free, static_cast<VSFilterMode>(filterMode), dependencies, numDeps, instanceData, false);
}

static VSNode *VS_CC createVideoFilter2(const char *name, const VSVideoInfo *vi, VSFilterGetFrame getFrame, VSFilterFree free, int filterMode, const VSFilterDependency *dependencies, int numDeps, void *instanceData, VSCore *core) VS_NOEXCEPT {
    assert(name && vi && getFrame && core);
    return core->createVideoFilter(name, vi, getFrame, free, static_cast<VSFilterMode>(filterMode), dependencies, numDeps, instanceData, false);
}

static void VS_CC createAudioFilter(VSMap *out, const char *name, const VSAudioInfo *ai, VSFilterGetFrame getFrame, VSFilterFree free, int filterMode, const VSFilterDependency *dependencies, int numDeps, void *instanceData, VSCore *core) VS_NOEXCEPT {
    assert(out && name && ai && getFrame && core);
    core->createAudioFilter(out, name, ai, getFrame, free, static_cast<VSFilterMode>(filterMode), dependencies, numDeps, instanceData);
}

static VSNode *VS_CC createAudioFilter2(const char *name, const VSAudioInfo *ai, VSFilterGetFrame getFrame, VSFilterFree free, int filterMode, const VSFilterDependency *dependencies, int numDeps, void *instanceData, VSCore *core) VS_NOEXCEPT {
    assert(name && ai && getFrame && core);
    return core->createAudioFilter(name, ai, getFrame, free, static_cast<VSFilterMode>(filterMode), dependencies, numDeps, instanceData);
}

static void VS_CC createVideoFilterEx(VSMap *out, const char *name, const VSVideoInfo *vi, VSFilterGetFrame getFrame, VSFilterFree free, int filterMode, int flags, const VSFilterDependency *dependencies, int numDeps, void *instanceData, VSCore *core) VS_NOEXCEPT {
    assert(out && name && vi && getFrame && core);
    if (flags & ~static_cast<int>(ffGPUOutput)) {
        vs_internal_vsapi.mapSetError(out, (std::string(name) + ": unknown filter flags passed to createVideoFilterEx").c_str());
        return;
    }
    /* Passed into construction rather than set on the finished node: the constructor
       registers the node with the cache sweeps, so a flag set out here would be a plain bool
       written after other threads could already read it. */
    core->createVideoFilter(out, name, vi, getFrame, free, static_cast<VSFilterMode>(filterMode), dependencies, numDeps, instanceData, (flags & ffGPUOutput) != 0);
}

static VSNode *VS_CC createVideoFilterEx2(const char *name, const VSVideoInfo *vi, VSFilterGetFrame getFrame, VSFilterFree free, int filterMode, int flags, const VSFilterDependency *dependencies, int numDeps, void *instanceData, VSCore *core) VS_NOEXCEPT {
    assert(name && vi && getFrame && core);
    if (flags & ~static_cast<int>(ffGPUOutput)) {
        core->logMessage(mtCritical, std::string(name) + ": unknown filter flags passed to createVideoFilterEx2");
        return nullptr;
    }
    return core->createVideoFilter(name, vi, getFrame, free, static_cast<VSFilterMode>(filterMode), dependencies, numDeps, instanceData, (flags & ffGPUOutput) != 0);
}

/* createTiledVideoFilter, createFrameMapVideoFilter and createPlaneMapVideoFilter, which differ in
   the description alone, and their variants returning the node. */
template<typename Desc>
static void VS_CC createFusableVideoFilter(VSMap *out, const char *name, const Desc *desc, VSCore *core) VS_NOEXCEPT {
    assert(out && name && desc && core);
    std::string error;
    VSNode *node = createFusableFilterNode(name, desc, core, error);
    if (node)
        vs_internal_vsapi.mapConsumeNode(out, "clip", node, maAppend);
    else
        vs_internal_vsapi.mapSetError(out, error.c_str());
}

template<typename Desc>
static VSNode *VS_CC createFusableVideoFilter2(const char *name, const Desc *desc, VSCore *core) VS_NOEXCEPT {
    assert(name && desc && core);
    std::string error;
    VSNode *node = createFusableFilterNode(name, desc, core, error);
    if (!node)
        core->logMessage(mtCritical, error);
    return node;
}

static int VS_CC setLinearFilter(VSNode *node) VS_NOEXCEPT {
    return node->setLinear();
}

static const VSVULKANAPI *VS_CC getVulkanAPIImpl(void) VS_NOEXCEPT;

static int VS_CC getNodeResidency(VSNode *node) VS_NOEXCEPT {
    assert(node);
    return node->isGPUOutput() ? nrGPU : nrCPU;
}

static int VS_CC getFrameResidency(const VSFrame *frame) VS_NOEXCEPT {
    assert(frame);
    return frame->isGPUResident() ? nrGPU : nrCPU;
}

static VSFrame *VS_CC newAudioFrame(const VSAudioFormat *format, int numSamples, const VSFrame *propSrc, VSCore *core) VS_NOEXCEPT {
    assert(format && core);
    return new VSFrame(*format, numSamples, propSrc, core);
}

static VSFrame *VS_CC newAudioFrame2(const VSAudioFormat *format, int numSamples, const VSFrame **channelSrc, const int *channels, const VSFrame *propSrc, VSCore *core) VS_NOEXCEPT {
    assert(format && core && channelSrc && channels);
    return new VSFrame(*format, numSamples, channelSrc, channels, propSrc, core);
}

static int VS_CC queryAudioFormat(VSAudioFormat *format, int sampleType, int bitsPerSample, uint64_t channelLayout, VSCore *core) VS_NOEXCEPT {
    assert(format);
    return core->queryAudioFormat(*format, static_cast<VSSampleType>(sampleType), bitsPerSample, channelLayout);
}

static int VS_CC queryVideoFormat(VSVideoFormat *format, int colorFamily, int sampleType, int bitsPerSample, int subSamplingW, int subSamplingH, VSCore *core) VS_NOEXCEPT {
    assert(format);
    return core->queryVideoFormat(*format, static_cast<VSColorFamily>(colorFamily), static_cast<VSSampleType>(sampleType), bitsPerSample, subSamplingW, subSamplingH);
}

static uint32_t VS_CC queryVideoFormatID(int colorFamily, int sampleType, int bitsPerSample, int subSamplingW, int subSamplingH, VSCore *core) VS_NOEXCEPT {
    assert(core);
    return core->queryVideoFormatID(static_cast<VSColorFamily>(colorFamily), static_cast<VSSampleType>(sampleType), bitsPerSample, subSamplingW, subSamplingH);
}

static int VS_CC getVideoFormatByID(VSVideoFormat *format, uint32_t id, VSCore *core) VS_NOEXCEPT {
    assert(format && core);
    return core->getVideoFormatByID(*format, id);
}

static int VS_CC getAudioFormatName(const VSAudioFormat *format, char *buffer) VS_NOEXCEPT {
    assert(format && buffer);
    return VSCore::getAudioFormatName(*format, buffer);
}

static int VS_CC getVideoFormatName(const VSVideoFormat *format, char *buffer) VS_NOEXCEPT {
    assert(format && buffer);
    return VSCore::getVideoFormatName(*format, buffer);
}

static const VSAudioInfo *VS_CC getAudioInfo(VSNode *node) VS_NOEXCEPT {
    assert(node && node->getNodeType() == mtAudio);
    return &node->getAudioInfo();
}

static const VSAudioFormat *VS_CC getAudioFrameFormat(const VSFrame *f) VS_NOEXCEPT {
    return f->getAudioFormat();
}

static int VS_CC getNodeType(VSNode *node) VS_NOEXCEPT {
    assert(node);
    return node->getNodeType();
}

static void VS_CC setCacheMode(VSNode *node, int mode) VS_NOEXCEPT {
    assert(node && mode >= cmAuto && mode <= cmForceEnable);
    node->setCacheMode(mode);
}

static void VS_CC setCacheOptions(VSNode *node, int fixedSize, int maxSize, int maxHistorySize) VS_NOEXCEPT {
    assert(node);
    node->setCacheOptions(fixedSize, maxSize, maxHistorySize);
}

static int VS_CC getFrameType(const VSFrame *f) VS_NOEXCEPT {
    assert(f);
    return f->getFrameType();
}

static int VS_CC getFrameLength(const VSFrame *f) VS_NOEXCEPT {
    assert(f);
    return f->getFrameLength();
}

static int VS_CC getAPIVersion(void) VS_NOEXCEPT{
    return VAPOURSYNTH_API_VERSION;
}

static const char *VS_CC getNodeCreationFunctionName(VSNode *node, int level) VS_NOEXCEPT {
    assert(node);
    return node->getCreationFunctionName(level);
}

static const char *VS_CC getNodeCreationPluginID(VSNode *node, int level) VS_NOEXCEPT {
    assert(node);
    return node->getNodeCreationPluginID(level);
}

static const char *VS_CC getNodeCreationPluginNS(VSNode *node, int level) VS_NOEXCEPT {
    assert(node);
    return node->getNodeCreationPluginNS(level);
}

static const VSMap *VS_CC getNodeCreationFunctionArguments(VSNode *node, int level) VS_NOEXCEPT {
    assert(node);
    return node->getCreationFunctionArguments(level);
}

static VSMap *VS_CC getTiledPlan(VSNode *node, int n) VS_NOEXCEPT {
    assert(node);
    return explainTiledPlan(node, n);
}

static VSMap *VS_CC getNodeUnitMembers(VSNode *node) VS_NOEXCEPT {
    assert(node);
    VSMap *out = vs_internal_vsapi.createMap();
    vs_internal_vsapi.mapSetEmpty(out, "nodes", ptVideoNode);
    vs_internal_vsapi.mapSetEmpty(out, "frames", ptInt);
    for (const auto &member : node->getUnitMembers()) {
        vs_internal_vsapi.mapSetNode(out, "nodes", member.first, maAppend);
        vs_internal_vsapi.mapSetInt(out, "frames", member.second, maAppend);
    }
    return out;
}

static const char *VS_CC getNodeName(VSNode *node) VS_NOEXCEPT {
    assert(node);
    return node->getName().c_str();
}

static int VS_CC getNodeFilterMode(VSNode *node) VS_NOEXCEPT {
    assert(node);
    return node->getFilterMode();
}

static int64_t VS_CC getNodeProcessingTime(VSNode *node, int reset) VS_NOEXCEPT {
    assert(node);
    return node->getProcessingTime(!!reset);
}

static int64_t VS_CC getFreedNodeProcessingTime(VSCore *core, int reset) VS_NOEXCEPT {
    assert(core);
    return core->getFreedNodeProcessingTime(!!reset);
}

static int VS_CC getNumNodeDependencies(VSNode *node) VS_NOEXCEPT {
    assert(node);
    return static_cast<int>(node->getNumDependencies());
}

static const VSFilterDependency *VS_CC getNodeDependency(VSNode *node, int index) VS_NOEXCEPT {
    return node->getDependency(index);
}

static void VS_CC clearNodeCache(VSNode *node) VS_NOEXCEPT {
    assert(node);
    node->clearCache(false);
}

static void VS_CC clearCoreCaches(VSCore *core) VS_NOEXCEPT {
    assert(core);
    core->clearCaches(false);
    core->releaseGPUMemory();
}

static int VS_CC getCoreNodeTiming(VSCore *core) VS_NOEXCEPT {
    assert(core);
    return core->getNodeTiming();
}

static void VS_CC setCoreNodeTiming(VSCore *core, int enable) VS_NOEXCEPT {
    assert(core);
    core->setNodeTiming(!!enable);
}

const VSPLUGINAPI vs_internal_vspapi {
    &getAPIVersion,
    &configPlugin,
    &registerFunction
};

const VSAPI vs_internal_vsapi = {
    &createVideoFilter,
    &createVideoFilter2,
    &createAudioFilter,
    &createAudioFilter2,
    &setLinearFilter,
    &setCacheMode,
    &setCacheOptions,

    &freeNode,
    &addNodeRef,
    &getNodeType,
    &getVideoInfo,
    &getAudioInfo,

    &newVideoFrame,
    &newVideoFrame2,
    &newAudioFrame,
    &newAudioFrame2,
    &freeFrame,
    &addFrameRef,
    &copyFrame,
    &getFramePropertiesRO,
    &getFramePropertiesRW,

    &getStride,
    &getReadPtr,
    &getWritePtr,

    &getVideoFrameFormat,
    &getAudioFrameFormat,
    &getFrameType,
    &getFrameWidth,
    &getFrameHeight,
    &getFrameLength,

    &getVideoFormatName,
    &getAudioFormatName,
    &queryVideoFormat,
    &queryAudioFormat,
    &queryVideoFormatID,
    &getVideoFormatByID,

    &getFrame,
    &getFrameAsync,
    &getFrameFilter,
    &requestFrameFilter,
    &releaseFrameEarly,
    &cacheFrame,
    &setFilterError,

    &createFunction,
    &freeFunction,
    &addFunctionRef,
    &callFunction,

    &createMap,
    &freeMap,
    &clearMap,
    &copyMap,

    &mapSetError,
    &mapGetError,

    &mapNumKeys,
    &mapGetKey,
    &mapDeleteKey,
    &mapNumElements,
    &mapGetType,
    &mapSetEmpty,

    &mapGetInt,
    &mapGetIntSaturated,
    &mapGetIntArray,
    &mapSetInt,
    &mapSetIntArray,

    &mapGetFloat,
    &mapGetFloatSaturated,
    &mapGetFloatArray,
    &mapSetFloat,
    &mapSetFloatArray,

    &mapGetData,
    &mapGetDataSize,
    &mapGetDataTypeHint,
    &mapSetData,

    &mapGetNode,
    &mapSetNode,
    &mapConsumeNode,

    &mapGetFrame,
    &mapSetFrame,
    &mapConsumeFrame,

    &mapGetFunction,
    &mapSetFunction,
    &mapConsumeFunction,

    &registerFunction,
    &getPluginByID,
    &getPluginByNamespace,
    &getNextPlugin,
    &getPluginName,
    &getPluginID,
    &getPluginNamespace,
    &getNextPluginFunction,
    &getPluginFunctionByName,
    &getPluginFunctionName,
    &getPluginFunctionArguments,
    &getPluginFunctionReturnType,
    &getPluginPath,
    &getPluginVersion,
    &invoke,

    &createCore,
    &freeCore,
    &setMaxCacheSize,
    &setThreadCount,
    &getCoreInfo,
    &getAPIVersion,

    &logMessage,
    &addLogHandler,
    &removeLogHandler,

    &clearNodeCache,
    &clearCoreCaches,

    &getNodeName,
    &getNodeFilterMode,
    &getNumNodeDependencies,
    &getNodeDependency,

    &getCoreNodeTiming,
    &setCoreNodeTiming,
    &getNodeProcessingTime,
    &getFreedNodeProcessingTime,

    &getCoreInfo2,

    &createVideoFilterEx,
    &createVideoFilterEx2,
    &getVulkanAPIImpl,
    &getNodeResidency,
    &getFrameResidency,

    &createFusableVideoFilter<VSTiledFilterDesc>,
    &createFusableVideoFilter2<VSTiledFilterDesc>,
    &createFusableVideoFilter<VSFrameMapFilterDesc>,
    &createFusableVideoFilter2<VSFrameMapFilterDesc>,
    &createFusableVideoFilter<VSPlaneMapFilterDesc>,
    &createFusableVideoFilter2<VSPlaneMapFilterDesc>,

    &getNodeCreationFunctionName,
    &getNodeCreationPluginID,
    &getNodeCreationPluginNS,
    &getNodeCreationFunctionArguments,
    &getTiledPlan,
    &getNodeUnitMembers
};

//////////////////////////////////////////
// Vulkan API

static void copyVulkanError(const std::string &message, char *errorMessage, int errorMessageSize) VS_NOEXCEPT {
    if (errorMessage && errorMessageSize > 0)
        snprintf(errorMessage, static_cast<size_t>(errorMessageSize), "%s", message.c_str());
}

static int VS_CC vkSetVulkanDevice(VSCore *core, int deviceIndex, char *errorMessage, int errorMessageSize) VS_NOEXCEPT {
    assert(core);
    std::string err;
    if (!core->setVulkanDevice(deviceIndex, err)) {
        copyVulkanError(err, errorMessage, errorMessageSize);
        return 1;
    }
    return 0;
}

static int VS_CC vkGetVulkanHandles(VSCore *core, VSVulkanCoreHandles *handles, char *errorMessage, int errorMessageSize) VS_NOEXCEPT {
    assert(core && handles);
    std::string err;
    VSVulkanDevice *dev = core->vulkanDevice(err);
    if (!dev) {
        copyVulkanError(err, errorMessage, errorMessageSize);
        return 1;
    }
    handles->instance = dev->instance();
    handles->physicalDevice = dev->physicalDevice();
    handles->device = dev->device();
    handles->getInstanceProcAddr = dev->getInstanceProcAddr();
    handles->computeQueueFamily = dev->computeQueue().familyIndex();
    handles->computeQueueIndex = dev->computeQueue().queueIndex();
    handles->transferQueueFamily = dev->transferQueue().familyIndex();
    handles->transferQueueIndex = dev->transferQueue().queueIndex();
    return 0;
}

static int VS_CC vkGetVulkanCoreInfo(VSCore *core, VSVulkanCoreInfo *info, char *errorMessage, int errorMessageSize) VS_NOEXCEPT {
    assert(core && info);
    std::string err;
    VSVulkanDevice *dev = core->vulkanDevice(err);
    if (!dev) {
        copyVulkanError(err, errorMessage, errorMessageSize);
        return 1;
    }
    snprintf(info->deviceName, sizeof(info->deviceName), "%s", dev->properties().deviceName);
    const VkPhysicalDeviceMemoryProperties &memProps = dev->memoryProperties();
    VkDeviceSize largest = 0;
    for (uint32_t i = 0; i < memProps.memoryHeapCount; i++) {
        if ((memProps.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) && memProps.memoryHeaps[i].size > largest)
            largest = memProps.memoryHeaps[i].size;
    }
    info->deviceMemory = static_cast<int64_t>(largest);
    info->budget = static_cast<int64_t>(dev->memoryBudget());
    info->allocated = static_cast<int64_t>(core->memory->gpu_allocated_bytes());
    info->limit = static_cast<int64_t>(core->memory->gpu_limit());
    memcpy(info->deviceUUID, dev->deviceUUID(), VK_UUID_SIZE);
    memcpy(info->deviceLUID, dev->deviceLUID(), VK_LUID_SIZE);
    info->deviceNodeMask = dev->deviceNodeMask();
    info->deviceLUIDValid = dev->deviceLUIDValid() ? 1 : 0;
    info->unifiedMemory = dev->unifiedMemory() ? 1 : 0;
    info->exportHandleType = static_cast<int>(dev->exportHandleType());
    info->semaphoreExportHandleType = static_cast<int>(dev->semaphoreExportHandleType());
    return 0;
}

static int VS_CC vkIsVulkanExtensionEnabled(VSCore *core, const char *name) VS_NOEXCEPT {
    assert(core && name);
    std::string err;
    VSVulkanDevice *dev = core->vulkanDevice(err);
    return dev && dev->extensionEnabled(name);
}

static const char *const *VS_CC vkGetVulkanExtensions(VSCore *core, int *numExtensions, char *errorMessage, int errorMessageSize) VS_NOEXCEPT {
    assert(core);
    std::string err;
    VSVulkanDevice *dev = core->vulkanDevice(err);
    if (numExtensions)
        *numExtensions = dev ? static_cast<int>(dev->enabledExtensions().size()) - 1 : 0; /* not the null */
    if (!dev) {
        copyVulkanError(err, errorMessage, errorMessageSize);
        return nullptr;
    }
    return dev->enabledExtensions().data();
}

static int64_t VS_CC vkSetMaxVRAMUse(int64_t bytes, VSCore *core) VS_NOEXCEPT {
    assert(core);
    if (bytes <= 0)
        return static_cast<int64_t>(core->memory->gpu_limit());
    /* Floored like every other path that sets the limit: anything under one allocator block
       leaves the pool permanently over its limit, see VSCore::minGPULimit. */
    int64_t limit = static_cast<int64_t>(core->memory->set_gpu_limit(
        std::max(static_cast<size_t>(bytes), VSCore::minGPULimit)));
    /* The in-flight retention budget follows the limit; a no-op until the device exists,
       whose creation derives it from the same place. */
    core->refreshVulkanExecBudget();
    return limit;
}

static void VS_CC vkLockVulkanQueue(VSCore *core, int queue) VS_NOEXCEPT {
    assert(core);
    std::string err;
    VSVulkanDevice *dev = core->vulkanDevice(err);
    if (!dev)
        return;
    (queue == vqTransfer ? dev->transferQueue() : dev->computeQueue()).lock();
    VS_LOCK_ACQUIRED(vsLockQueue);
}

static void VS_CC vkUnlockVulkanQueue(VSCore *core, int queue) VS_NOEXCEPT {
    assert(core);
    /* Not vulkanDevice(), which takes vulkanDeviceLock: the queue is still locked here, and that
       lock is a leaf (I28). */
    VSVulkanDevice *dev = core->vulkanDeviceIfUp();
    if (!dev)
        return;
    VS_LOCK_RELEASING(vsLockQueue);
    (queue == vqTransfer ? dev->transferQueue() : dev->computeQueue()).unlock();
}

static VSFrame *VS_CC vkNewGPUVideoFrame(const VSVideoFormat *format, int width, int height, const VSFrame *propSrc, VSCore *core) VS_NOEXCEPT {
    assert(format && core);
    std::string err;
    if (!core->vulkanDevice(err))
        return nullptr;
    return new VSFrame(*format, width, height, propSrc, core, true);
}

static int VS_CC vkGetGPUPlane(const VSFrame *frame, int plane, VSVulkanPlaneInfo *info) VS_NOEXCEPT {
    assert(frame && info);
    const VSVulkanPlane *gpuPlane = frame->getGPUPlane(plane);
    if (!gpuPlane)
        return 1;
    info->buffer = gpuPlane->buffer.buffer;
    info->bufferSize = gpuPlane->buffer.size;
    const VSVulkanProducer producer = gpuPlane->producer();
    info->readySemaphore = producer.timeline ? producer.timeline->semaphore() : VK_NULL_HANDLE;
    info->readyValue = producer.value;
    return 0;
}

static void failIfPlaneShared(const VSFrame *frame, int plane, const char *what) {
    if (frame->planeIsUnique(plane))
        return;
    std::string message = std::string(what) + " called on plane " + std::to_string(plane) +
        " of a frame that shares it with another frame; a GPU plane has no copy on write, so the"
        " write would land in the other frame too. Take a new frame with the properties of the"
        " old one instead of copying it.";
    vulkanFatal(message.c_str());
}

static void VS_CC vkSetGPUPlaneProducer(const VSFrame *frame, int plane, VSGPUTimeline *timeline, uint64_t value) VS_NOEXCEPT {
    assert(frame);
    /* Const because an input from getExportableFrameFilter is one, and a pair is bookkeeping on
       the plane, not a write to the frame, as a take-back publishes on a returned const frame. */
    VSVulkanPlane *gpuPlane = const_cast<VSFrame *>(frame)->getGPUPlane(plane);
    if (!gpuPlane)
        return;
    /* An input from getExportableFrameFilter is read, never written, and never comes back, and
       when it is a shared copy other requests may be waiting on its pair right now: the pair is
       the completion of foreign reads, which freeing the plane waits for, and is recorded as that
       rather than published. */
    if (gpuPlane->handOff.load(std::memory_order_acquire) == VSVulkanPlane::HandOff::Input) {
        addPlaneReader(*frame->getGPUDevice(), *gpuPlane, reinterpret_cast<VSVulkanTimeline *>(timeline), value);
        return;
    }
    failIfPlaneShared(frame, plane, "setGPUPlaneProducer");
    setPlaneProducer(*gpuPlane, reinterpret_cast<VSVulkanTimeline *>(timeline), value);
}

static const VSVulkanFunctions *VS_CC vkGetVulkanFunctions(VSCore *core, char *errorMessage, int errorMessageSize) VS_NOEXCEPT {
    assert(core);
    std::string err;
    VSVulkanDevice *dev = core->vulkanDevice(err);
    if (!dev) {
        copyVulkanError(err, errorMessage, errorMessageSize);
        return nullptr;
    }
    return &dev->vk;
}

static VSGPUBuffer *VS_CC vkCreateGPUBuffer(VSCore *core, VkDeviceSize size, VkBufferUsageFlags usage,
    VkMemoryPropertyFlags requiredFlags, VkMemoryPropertyFlags preferredFlags,
    VSVulkanBufferInfo *info, char *errorMessage, int errorMessageSize) VS_NOEXCEPT {
    assert(core && info);
    if (size == 0) {
        copyVulkanError("A GPU buffer needs a nonzero size", errorMessage, errorMessageSize);
        return nullptr;
    }
    std::string err;
    VSVulkanDevice *dev = core->vulkanDevice(err);
    if (!dev) {
        copyVulkanError(err, errorMessage, errorMessageSize);
        return nullptr;
    }
    /* Nothing exports a VSGPUBuffer, so export buys a device local one nothing but sharing
       blocks with frame planes, which spares a block of its own where both land in the same
       memory type. A buffer that prefers host visibility gives that up where export would rule
       host visibility out (exportNarrowsHostVisible), as one that requires it always does. */
    const bool exportable = (requiredFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) &&
        !((preferredFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) && dev->exportNarrowsHostVisible());
    auto handle = std::make_unique<VSGPUBuffer>();
    if (!dev->createBufferPooled(handle->buffer, size, usage, requiredFlags, preferredFlags, exportable, err)) {
        copyVulkanError(err, errorMessage, errorMessageSize);
        return nullptr;
    }
    /* The reference makes a late destroy free memory instead of crashing, same as frames;
       being late on purpose is still wrong, per the destruction rule in the header. */
    handle->device = dev;
    dev->addRef();
    info->buffer = handle->buffer.buffer;
    info->address = handle->buffer.address;
    info->mapped = handle->buffer.mapped;
    info->size = handle->buffer.size;
    info->memoryFlags = handle->buffer.memoryFlags;
    return handle.release();
}

static void VS_CC vkDestroyGPUBuffer(VSGPUBuffer *buffer) VS_NOEXCEPT {
    if (!buffer)
        return;
    buffer->device->destroyBuffer(buffer->buffer);
    buffer->device->release();
    delete buffer;
}

static VSGPUMemory *VS_CC vkAllocateGPUMemory(VSCore *core, const VkMemoryRequirements *requirements,
    VkMemoryPropertyFlags requiredFlags, VkMemoryPropertyFlags preferredFlags,
    VSVulkanMemoryInfo *info, char *errorMessage, int errorMessageSize) VS_NOEXCEPT {
    assert(core && requirements && info);
    if (requirements->size == 0) {
        copyVulkanError("A GPU allocation needs a nonzero size", errorMessage, errorMessageSize);
        return nullptr;
    }
    std::string err;
    VSVulkanDevice *dev = core->vulkanDevice(err);
    if (!dev) {
        copyVulkanError(err, errorMessage, errorMessageSize);
        return nullptr;
    }
    if (!dev->poolAllowsMixedResourceTypes()) {
        copyVulkanError("This device's buffer/image granularity is coarser than the pool's regions, "
            "so a resource cannot safely share them; use your own vkAllocateMemory",
            errorMessage, errorMessageSize);
        return nullptr;
    }
    auto handle = std::make_unique<VSGPUMemory>();
    /* Never exportable: the caller's resource was created without external memory info, and
       binding it to an exportable block is invalid. */
    if (!dev->allocatePooled(*requirements, requiredFlags, preferredFlags, false, handle->region, err)) {
        copyVulkanError(err, errorMessage, errorMessageSize);
        return nullptr;
    }
    /* Same as buffers: the reference makes a late free reclaim memory rather than crash. */
    handle->device = dev;
    dev->addRef();
    const VSVulkanPooledRegion &region = handle->region;
    info->memory = region.block->memory;
    /* Where the resource binds, which is the region's own start unless the requirement was
       coarser than a region and it had to be aligned up inside one. */
    info->offset = region.usableOffset;
    info->size = region.size - (region.usableOffset - region.offset);
    info->mapped = region.block->mapped
        ? static_cast<uint8_t *>(region.block->mapped) + region.usableOffset : nullptr;
    info->memoryFlags = dev->memoryProperties().memoryTypes[region.block->typeIndex].propertyFlags;
    return handle.release();
}

static void VS_CC vkFreeGPUMemory(VSGPUMemory *memory) VS_NOEXCEPT {
    if (!memory)
        return;
    memory->device->freePooled(memory->region);
    memory->device->release();
    delete memory;
}

static int VS_CC vkExportGPUPlane(const VSFrame *frame, int plane, VSVulkanExportedMemory *out,
    char *errorMessage, int errorMessageSize) VS_NOEXCEPT {
    assert(frame && out);
    const VSVulkanPlane *gpuPlane = frame->getGPUPlane(plane);
    VSVulkanDevice *dev = frame->getGPUDevice();
    if (!gpuPlane || !dev) {
        copyVulkanError("The frame is not GPU resident or the plane does not exist", errorMessage, errorMessageSize);
        return 1;
    }
    if (!dev->exportHandleType()) {
        copyVulkanError("Memory export is not available on this device", errorMessage, errorMessageSize);
        return 1;
    }
    /* The rule first, so a plane refused for what it is gets the message saying how to export
       it, whichever memory it happens to sit in: an upload's may not be exportable at all. */
    if (!frame->planeExportable(plane)) {
        copyVulkanError("Only a plane handed to the foreign API can be exported: a fresh plane of a new frame "
            "only you hold, or a plane of a frame from getExportableFrameFilter. Take input frames with "
            "getExportableFrameFilter, and an _Alpha frame as a clip of its own (std.PropToClip).",
            errorMessage, errorMessageSize);
        return 1;
    }
    VSVulkanAllocator::Block *block = gpuPlane->buffer.poolBlock;
    if (!block || !block->exportable) {
        copyVulkanError("The plane is not backed by exportable pooled memory", errorMessage, errorMessageSize);
        return 1;
    }
    std::string err;
    intptr_t handle = 0;
    if (!dev->exportPooledBlock(block, handle, err)) {
        copyVulkanError(err, errorMessage, errorMessageSize);
        return 1;
    }
    frame->handPlaneToForeign(plane);
    out->memoryId = block->exportId;
    out->memorySize = block->size;
    out->memoryTypeIndex = block->typeIndex;
    out->offset = gpuPlane->buffer.poolBindOffset;
    out->size = gpuPlane->buffer.size;
    out->handleType = static_cast<int>(dev->exportHandleType());
    out->handle = handle;
    return 0;
}

static int VS_CC vkWaitGPUFrame(const VSFrame *frame, char *errorMessage, int errorMessageSize) VS_NOEXCEPT {
    assert(frame);
    VSVulkanDevice *dev = frame->getGPUDevice();
    if (!dev) {
        copyVulkanError("The frame is not GPU resident", errorMessage, errorMessageSize);
        return 1;
    }
    /* The producer pairs ride the flush submission as device side waits, which is what pulls
       the producers' writes into the availability operation's scope; deduplicated to the
       highest value per timeline. */
    const VSVideoFormat *fmt = frame->getVideoFormat();
    VkSemaphore sems[3] = {};
    uint64_t values[3] = {};
    uint32_t waitCount = 0;
    for (int p = 0; p < fmt->numPlanes; p++) {
        const VSVulkanPlane *gpuPlane = frame->getGPUPlane(p);
        if (!gpuPlane)
            continue;
        const VSVulkanProducer producer = gpuPlane->producer();
        if (!producer.timeline)
            continue;
        VkSemaphore planeSem = producer.timeline->semaphore();
        uint32_t w = 0;
        for (; w < waitCount; w++) {
            if (sems[w] == planeSem) {
                if (producer.value > values[w])
                    values[w] = producer.value;
                break;
            }
        }
        if (w == waitCount) {
            sems[waitCount] = planeSem;
            values[waitCount] = producer.value;
            waitCount++;
        }
    }
    std::string err;
    if (!dev->flushDeviceWrites(sems, values, waitCount, err)) {
        copyVulkanError(err, errorMessage, errorMessageSize);
        return 1;
    }
    return 0;
}

static const VSFrame *VS_CC vkGetExportableFrameFilter(int n, VSNode *node, VSFrameContext *frameCtx,
    char *errorMessage, int errorMessageSize) VS_NOEXCEPT {
    assert(node && frameCtx);
    auto key = NodeOutputKey(node, node->clampFrameNumber(n));
    for (size_t i = 0; i < frameCtx->availableFrames.size(); i++) {
        auto &entry = frameCtx->availableFrames[i];
        if (!(entry.first == key))
            continue;
        const VSFrame *frame = entry.second.get();
        VSVulkanDevice *dev = frame->getGPUDevice();
        if (frame->getFrameType() != mtVideo || !frame->isGPUResident() || !dev) {
            copyVulkanError("getExportableFrameFilter needs a GPU resident video frame", errorMessage, errorMessageSize);
            return nullptr;
        }
        if (!dev->exportHandleType()) {
            copyVulkanError("Memory export is not available on this device", errorMessage, errorMessageSize);
            return nullptr;
        }
        /* Preparing takes a context from one of the core's pools, and waiting for one while
           holding another is the cycle I26 rules out; refused always, not only when it waits. */
        dev->failIfHoldingForeignContext(nullptr, "getExportableFrameFilter");
        std::string err;
        VSFrame *prepared = frame->prepareForForeign(err);
        if (!prepared) {
            copyVulkanError(err, errorMessage, errorMessageSize);
            return nullptr;
        }
        /* Consumed the way releaseFrameEarly drops a frame, so later calls for it find nothing;
           also what leaves a frame prepared in place with the caller's reference alone. */
        entry.first = NodeOutputKey(nullptr, -1);
        entry.second.reset();
        return prepared;
    }
    copyVulkanError("The frame was not requested, or getExportableFrameFilter already took it", errorMessage, errorMessageSize);
    return nullptr;
}

static int VS_CC vkExportGPUSemaphore(VSCore *core, VkSemaphore semaphore, VSVulkanExportedSemaphore *out,
    char *errorMessage, int errorMessageSize) VS_NOEXCEPT {
    assert(core && out);
    if (!semaphore) {
        copyVulkanError("Cannot export a null semaphore", errorMessage, errorMessageSize);
        return 1;
    }
    std::string err;
    VSVulkanDevice *dev = core->vulkanDevice(err);
    if (!dev) {
        copyVulkanError(err, errorMessage, errorMessageSize);
        return 1;
    }
    intptr_t handle = 0;
    if (!dev->exportTimelineSemaphore(semaphore, handle, err)) {
        copyVulkanError(err, errorMessage, errorMessageSize);
        return 1;
    }
    out->handleType = static_cast<int>(dev->semaphoreExportHandleType());
    out->handle = handle;
    return 0;
}

static VSGPUShader *VS_CC vkCompileGPUShader(VSCore *core, int language, const char *source, char *errorLog, int errorLogSize) VS_NOEXCEPT {
    assert(core && source);
    std::string err;
    auto code = core->compileShaderCached(language, source, err);
    if (!code) {
        copyVulkanError(err, errorLog, errorLogSize);
        return nullptr;
    }
    return new VSGPUShader{ std::move(code) };
}

static const uint32_t *VS_CC vkGetGPUShaderCode(const VSGPUShader *shader, size_t *sizeInBytes) VS_NOEXCEPT {
    assert(shader);
    if (sizeInBytes)
        *sizeInBytes = shader->code->size() * sizeof(uint32_t);
    return shader->code->data();
}

static void VS_CC vkFreeGPUShader(VSGPUShader *shader) VS_NOEXCEPT {
    delete shader;
}

/* Release callbacks for whatever a context was told to keep alive; all run once the
   submission that used them has completed. VS_CC because the retention list holds
   VSGPUReleaseFunc, the same type gpuExecRetain takes from a filter. */
static void VS_CC releaseRetainedFrame(void *object) {
    static_cast<VSFrame *>(object)->release();
}

static void VS_CC releaseRetainedBuffer(void *object) {
    VSGPUBuffer *buffer = static_cast<VSGPUBuffer *>(object);
    buffer->device->destroyBuffer(buffer->buffer);
    buffer->device->release();
    delete buffer;
}

static void VS_CC releaseRetainedMemory(void *object) {
    VSGPUMemory *memory = static_cast<VSGPUMemory *>(object);
    memory->device->freePooled(memory->region);
    memory->device->release();
    delete memory;
}

static VSGPUExecPool *VS_CC vkCreateGPUExecPool(VSCore *core, int queue,
    char *errorMessage, int errorMessageSize) VS_NOEXCEPT {
    assert(core);
    std::string err;
    VSVulkanDevice *dev = core->vulkanDevice(err);
    if (!dev) {
        copyVulkanError(err, errorMessage, errorMessageSize);
        return nullptr;
    }
    auto pool = std::make_unique<VSGPUExecPool>();
    VSVulkanQueue &q = (queue == vqTransfer) ? dev->transferQueue() : dev->computeQueue();
    /* Worker threads bound how many recordings can be concurrent; two is the floor that
       overlaps recording with execution at all, and past eight a single node is a fan-in point
       where extra depth only queues. A context costs a command pool and buffer, deliberately
       cheap since the bytes queued submissions pin are bounded separately by the device's
       admission gate. Sized at creation: later setThreadCount calls do not resize a pool. */
    size_t threads = core->threadPool->threadCount();
    uint32_t contextCount = static_cast<uint32_t>(threads < 2 ? 2 : (threads > 8 ? 8 : threads));
    if (!pool->pool.init(*dev, q, contextCount, err)) {
        copyVulkanError(err, errorMessage, errorMessageSize);
        return nullptr;
    }
    /* Same late destroy safety net frames and buffers have. */
    pool->device = dev;
    dev->addRef();
    pool->pool.bindHandles(pool.get());
    return pool.release();
}

static void VS_CC vkFreeGPUExecPool(VSGPUExecPool *pool) VS_NOEXCEPT {
    if (!pool)
        return;
    VSVulkanDevice *dev = pool->device;
    delete pool; /* the exec pool destructor drains the GPU and releases what it holds */
    dev->release();
}

static VSGPUExecContext *VS_CC vkGPUExecAcquire(VSGPUExecPool *pool, char *errorMessage, int errorMessageSize) VS_NOEXCEPT {
    assert(pool);
    std::string err;
    VSVulkanExecContext *inner = pool->pool.acquire(err);
    if (!inner) {
        copyVulkanError(err, errorMessage, errorMessageSize);
        return nullptr;
    }
    /* The handle lives in the slot; its lists are reset here, under the claim, so nothing of
       the previous recording leaks into this one. */
    VSGPUExecContext *ctx = &inner->handle;
    ctx->reset();
    return ctx;
}

/* Every entry point taking a handle starts here. The handle is a slot of the pool for the
   pool's whole life, so a stale one -- used after the submit or abandon that ended its
   recording -- is caught by the claim it no longer holds rather than read out of freed
   memory, and before any of its lists is touched. */
static void checkExecHandle(const VSGPUExecContext *context, const char *what) {
    assert(context);
    context->owner->pool.failUnlessOwner(*context->context, what);
}

static VkCommandBuffer VS_CC vkGPUExecCommandBuffer(VSGPUExecContext *context) VS_NOEXCEPT {
    checkExecHandle(context, "gpuExecCommandBuffer");
    return context->context->commandBuffer();
}

/* A plane handed to a foreign API is that API's until a frame containing it is returned from
   getFrame or passed to cacheFrame, which is where the core acquires it back; a recording using it
   before then would touch it without the acquire. */
static void failIfHandedOver(int plane, const char *what) {
    if (plane < 0)
        return;
    std::string message = std::string(what) + " called on plane " + std::to_string(plane) +
        " while a foreign API owns it: a fresh plane exported with exportGPUPlane stays the"
        " foreign API's until a frame containing it is returned from getFrame or passed to"
        " cacheFrame, and an input taken with getExportableFrameFilter is the foreign API's for"
        " good. A filter exports a plane or records work on it, never both; the filter that"
        " receives a returned frame can do the latter.";
    vulkanFatal(message.c_str());
}

static void VS_CC vkGPUExecReadsFrame(VSGPUExecContext *context, const VSFrame *frame) VS_NOEXCEPT {
    assert(frame);
    checkExecHandle(context, "gpuExecReadsFrame");
    failIfHandedOver(frame->foreignOwnedPlane(), "gpuExecReadsFrame");
    const VSVideoFormat *fmt = frame->getVideoFormat();
    for (int p = 0; fmt && p < fmt->numPlanes; p++) {
        const VSVulkanPlane *plane = frame->getGPUPlane(p);
        if (plane)
            addProducerWait(context->waits, *plane);
    }
    /* The context's own reference, so the caller's lifetime stays its own business. The
       frame's bytes count against the device's in-flight retention budget while queued. */
    VSFrame *owned = const_cast<VSFrame *>(frame);
    owned->add_ref();
    context->owner->pool.retain(*context->context, releaseRetainedFrame, owned,
        frame->isGPUResident() ? owned->totalByteSize() : 0);
}

static void VS_CC vkGPUExecWritesPlane(VSGPUExecContext *context, VSFrame *frame, int plane) VS_NOEXCEPT {
    assert(frame);
    checkExecHandle(context, "gpuExecWritesPlane");
    failIfPlaneShared(frame, plane, "gpuExecWritesPlane");
    const VSVulkanPlane *gpuPlane = frame->getGPUPlane(plane);
    failIfHandedOver(gpuPlane && gpuPlane->handedOver() ? plane : -1, "gpuExecWritesPlane");
    /* The context's own reference, as gpuExecReadsFrame takes. Submit dereferences every
       declared write AFTER the submission to publish the producer pair, so a caller that dropped
       its frame between declaring and submitting -- an error path, typically -- handed submit a
       dangling pointer: a use-after-free in getGPUPlane, a segfault without a sanitizer.
       Found by api_fuzz (L22). Released once the pair is published, or on abandon. */
    frame->add_ref();
    context->publish.push_back({ frame, plane });
}

static void VS_CC vkGPUExecUsesBuffer(VSGPUExecContext *context, VSGPUBuffer *buffer) VS_NOEXCEPT {
    checkExecHandle(context, "gpuExecUsesBuffer");
    if (buffer)
        context->owner->pool.retain(*context->context, releaseRetainedBuffer, buffer, buffer->buffer.poolSize);
}

static void VS_CC vkGPUExecUsesMemory(VSGPUExecContext *context, VSGPUMemory *memory) VS_NOEXCEPT {
    checkExecHandle(context, "gpuExecUsesMemory");
    if (memory)
        context->owner->pool.retain(*context->context, releaseRetainedMemory, memory, memory->region.size);
}

/* The filter's callback goes straight onto the retention list: the list holds exactly this
   type, so nothing is wrapped and nothing is allocated to carry it. */
static void VS_CC vkGPUExecRetain(VSGPUExecContext *context, VSGPUReleaseFunc release,
    void *object, VkDeviceSize bytes) VS_NOEXCEPT {
    assert(release);
    checkExecHandle(context, "gpuExecRetain");
    if (release)
        context->owner->pool.retain(*context->context, release, object, bytes);
}

/* Publishing the total and applying its accounting delta are one operation, because doing them
   in two steps is not enough however atomically each step is done: the header promises that
   concurrent updates are safe and that the last total wins, and two updates whose exchanges
   ordered one way could still reach accountAllocation the other way round, subtracting bytes
   that had not been added yet. The GPU counter is unsigned, so that underflowed to something
   astronomical, `is_gpu_over_limit` went true and the next pressure sweep evicted every cached
   GPU frame; and MemoryUse counts one lifetime unit per accounted byte, so a subtraction
   arriving before its addition could consume the core's own unit and delete the accounting
   object under a live core. */
static void reservationSetBytes(VSGPUMemoryReservation *reservation, int64_t bytes) {
    int64_t delta;
    {
        std::lock_guard<std::mutex> lock(reservation->lock);
        delta = bytes - reservation->bytes;
        if (!delta)
            return;
        reservation->bytes = bytes;
        reservation->device->accountAllocation(delta);
    }
    /* Outside that lock: eviction runs release callbacks, and a callback must never come to
       depend on a reservation's lock. Only an increase gets here, which is also what keeps the
       core out of the release path -- see the handle's comment. */
    if (delta > 0) {
        const size_t limit = reservation->core->memory->gpu_limit();
        if (limit && reservation->core->memory->gpu_allocated_bytes() > limit)
            reservation->core->notifyCaches(false, true);
    }
}

static VSGPUMemoryReservation *VS_CC vkReserveGPUMemory(VSCore *core, int64_t bytes,
    char *errorMessage, int errorMessageSize) VS_NOEXCEPT {
    assert(core);
    std::string err;
    VSVulkanDevice *dev = core->vulkanDevice(err);
    if (!dev) {
        copyVulkanError(err, errorMessage, errorMessageSize);
        return nullptr;
    }
    auto handle = std::make_unique<VSGPUMemoryReservation>();
    handle->device = dev;
    handle->core = core;
    dev->addRef();
    if (bytes > 0)
        reservationSetBytes(handle.get(), bytes);
    return handle.release();
}

static void VS_CC vkUpdateGPUMemoryReservation(VSGPUMemoryReservation *reservation, int64_t bytes) VS_NOEXCEPT {
    assert(reservation);
    reservationSetBytes(reservation, bytes > 0 ? bytes : 0);
}

static void VS_CC vkReleaseGPUMemoryReservation(VSGPUMemoryReservation *reservation) VS_NOEXCEPT {
    if (!reservation)
        return;
    /* Through the same path as an update, so a release and an update cannot land their
       accounting out of order either. The delta is never positive here, so nothing reaches the
       core. Releasing concurrently with an update of the same handle stays the caller's error:
       the handle is destroyed below. */
    reservationSetBytes(reservation, 0);
    reservation->device->release();
    delete reservation;
}

static int VS_CC vkGPUExecSubmit(VSGPUExecContext *context, uint64_t *signaledValue, char *errorMessage, int errorMessageSize) VS_NOEXCEPT {
    checkExecHandle(context, "gpuExecSubmit");
    /* Moved out while the claim is still held: submit drops the claim, and from then on the
       slot, its handle included, belongs to whoever acquires it next. */
    VSVulkanWaitList waits = std::move(context->waits);
    std::vector<VSGPUExecContext::PublishTarget> publish = std::move(context->publish);
    context->reset();
    std::string err;
    uint64_t value = 0;
    if (!context->owner->pool.submit(*context->context, err, &value, waits.data(), waits.size())) {
        copyVulkanError(err, errorMessage, errorMessageSize);
        for (const auto &target : publish)
            target.frame->release(); /* nothing was published; drop what gpuExecWritesPlane took */
        return 1;
    }
    if (signaledValue)
        *signaledValue = value;
    for (const auto &target : publish) {
        VSVulkanPlane *plane = target.frame->getGPUPlane(target.plane);
        if (plane)
            setPlaneProducer(*plane, context->owner->pool.timelineObject(), value);
        /* The reference gpuExecWritesPlane took. If it was the last one the frame goes now and
           its plane waits out the pair just published, which is this very submission. */
        target.frame->release();
    }
    return 0;
}

static void VS_CC vkGPUExecAbandon(VSGPUExecContext *context) VS_NOEXCEPT {
    if (!context)
        return;
    checkExecHandle(context, "gpuExecAbandon");
    for (const auto &target : context->publish)
        target.frame->release(); /* what gpuExecWritesPlane took; nothing gets published */
    context->reset();
    context->owner->pool.abandon(*context->context);
}

static VSGPUTimeline *VS_CC vkGPUExecPoolTimeline(VSGPUExecPool *pool) VS_NOEXCEPT {
    assert(pool);
    return reinterpret_cast<VSGPUTimeline *>(pool->pool.timelineObject());
}

static VSGPUTimeline *VS_CC vkCreateGPUTimeline(VSCore *core, char *errorMessage, int errorMessageSize) VS_NOEXCEPT {
    assert(core);
    std::string err;
    VSVulkanDevice *dev = core->vulkanDevice(err);
    if (!dev) {
        copyVulkanError(err, errorMessage, errorMessageSize);
        return nullptr;
    }
    VSVulkanTimeline *timeline = VSVulkanTimeline::create(*dev, err);
    if (!timeline) {
        copyVulkanError(err, errorMessage, errorMessageSize);
        return nullptr;
    }
    return reinterpret_cast<VSGPUTimeline *>(timeline);
}

static void VS_CC vkFreeGPUTimeline(VSGPUTimeline *timeline) VS_NOEXCEPT {
    if (timeline)
        reinterpret_cast<VSVulkanTimeline *>(timeline)->release();
}

static void VS_CC vkAddGPUTimelineRef(VSGPUTimeline *timeline) VS_NOEXCEPT {
    if (timeline)
        reinterpret_cast<VSVulkanTimeline *>(timeline)->addRef();
}

static VkSemaphore VS_CC vkGetGPUTimelineSemaphore(VSGPUTimeline *timeline) VS_NOEXCEPT {
    return timeline ? reinterpret_cast<VSVulkanTimeline *>(timeline)->semaphore() : VK_NULL_HANDLE;
}

static int VS_CC vkGPUExecPoolWaitIdle(VSGPUExecPool *pool, char *errorMessage, int errorMessageSize) VS_NOEXCEPT {
    assert(pool);
    std::string err;
    if (!pool->pool.waitAll(err)) {
        copyVulkanError(err, errorMessage, errorMessageSize);
        /* Which failure it was, since that is the whole of what a caller can do differently
           about it: after a reset nothing is executing, so what the pool was keeping alive for
           the GPU may go. */
        return pool->device->deviceLost() ? gdDeviceLost : gdIncomplete;
    }
    return gdDrained;
}

static int VS_CC vkGPUExecWaitValue(VSGPUExecPool *pool, uint64_t value, char *errorMessage, int errorMessageSize) VS_NOEXCEPT {
    assert(pool);
    /* Every other entry point that can wait on a pool refuses from inside a release callback,
       and this one has to as well: waitValue itself cannot check, since acquire calls it from
       within its own release batch. Without it a callback waiting on a value only a blocked
       thread can submit hangs silently instead of naming the caller. */
    pool->device->failIfRunningReleases("gpuExecWaitValue");
    /* The wait below is unbounded, so a value nothing will ever signal is not an error the
       caller gets told about -- it is the calling thread gone for good, with no diagnostic and
       nothing to point at. A stale value, one from another pool, an uninitialised variable:
       all of them land here. The ceiling is published before each submit and never lowered, so
       every value a caller can legitimately hold is at or below it and this cannot fire on a
       correct program. It does not catch everything -- a failed submit leaves the ceiling one
       high, so that one burned value still waits forever -- but it turns the whole open-ended
       class of wild values into a named failure, which is what the other handle checks here
       do. */
    if (value > pool->pool.submittedCeiling())
        vulkanFatal("gpuExecWaitValue called with a value past everything the pool has submitted, which nothing will ever signal");
    std::string err;
    /* Straight to the pool's own wait, which is the core's single wait policy: the reset check
       and the retry come with it rather than being anything the caller has to remember. */
    if (!pool->pool.waitValue(value, err)) {
        copyVulkanError(err, errorMessage, errorMessageSize);
        /* Which failure it was, exactly as the pool drain reports it: after a reset nothing is
           executing, so what the submission named may go. */
        return pool->device->deviceLost() ? gdDeviceLost : gdIncomplete;
    }
    return gdDrained;
}

/* The same wait for a filter that records and submits on a timeline of its own, which the
   pool wait cannot serve and which otherwise had nothing but vkWaitSemaphores -- the call the
   header tells filters not to make, since a reset force-signals their timeline too. */
static int VS_CC vkGPUTimelineWaitValue(VSGPUTimeline *timeline, uint64_t value,
    char *errorMessage, int errorMessageSize) VS_NOEXCEPT {
    assert(timeline);
    VSVulkanTimeline *inner = reinterpret_cast<VSVulkanTimeline *>(timeline);
    VSVulkanDevice &dev = inner->device();
    dev.failIfRunningReleases("gpuTimelineWaitValue");
    /* Bounded only where the core knows the bound. A pool's timeline is signalled by its
       submits alone, so a value past the newest is one nothing will ever signal; a timeline
       the filter signals itself has no such bound, since the thread that submits the value may
       not be this one. */
    if (inner->isPoolOwned() && value > inner->lastSubmitted())
        vulkanFatal("gpuTimelineWaitValue called with a value past everything the pool submitted on this timeline");
    if (dev.deviceLost()) {
        copyVulkanError(VSVulkanDevice::deviceLostMessage(), errorMessage, errorMessageSize);
        return gdDeviceLost;
    }
    VkSemaphore semaphore = inner->semaphore();
    if (!dev.waitTimelines(&semaphore, &value, 1)) {
        const bool lost = dev.deviceLost();
        copyVulkanError(lost ? std::string(VSVulkanDevice::deviceLostMessage())
            : std::string("waiting for a GPU submission failed and could not be retried"),
            errorMessage, errorMessageSize);
        return lost ? gdDeviceLost : gdIncomplete;
    }
    return gdDrained;
}

static int VS_CC vkEnumerateVulkanDevices(VSVulkanDeviceListEntry *entries, int maxEntries, char *errorMessage, int errorMessageSize) VS_NOEXCEPT {
    std::vector<VSVulkanDeviceInfo> devices;
    std::string err;
    if (!VSVulkanDevice::enumerateDevices(devices, err)) {
        copyVulkanError(err, errorMessage, errorMessageSize);
        return -1;
    }
    for (int i = 0; i < maxEntries && i < static_cast<int>(devices.size()); i++) {
        VSVulkanDeviceListEntry &entry = entries[i];
        snprintf(entry.deviceName, sizeof(entry.deviceName), "%s", devices[i].name.c_str());
        entry.apiVersion = devices[i].apiVersion;
        entry.deviceType = static_cast<int>(devices[i].type);
        entry.deviceMemory = static_cast<int64_t>(devices[i].deviceLocalMemory);
        entry.usable = devices[i].usable ? 1 : 0;
        snprintf(entry.unusableReason, sizeof(entry.unusableReason), "%s", devices[i].reason.c_str());
        memcpy(entry.deviceUUID, devices[i].uuid, VK_UUID_SIZE);
        memcpy(entry.deviceLUID, devices[i].luid, VK_LUID_SIZE);
        entry.deviceNodeMask = devices[i].nodeMask;
        entry.deviceLUIDValid = devices[i].luidValid ? 1 : 0;
    }
    return static_cast<int>(devices.size());
}

const VSVULKANAPI vs_internal_vsvulkanapi = {
    .enumerateVulkanDevices = &vkEnumerateVulkanDevices,
    .setVulkanDevice = &vkSetVulkanDevice,
    .getVulkanCoreInfo = &vkGetVulkanCoreInfo,
    .setMaxVRAMUse = &vkSetMaxVRAMUse,

    .getVulkanHandles = &vkGetVulkanHandles,
    .getVulkanFunctions = &vkGetVulkanFunctions,
    .lockVulkanQueue = &vkLockVulkanQueue,
    .unlockVulkanQueue = &vkUnlockVulkanQueue,

    .newGPUVideoFrame = &vkNewGPUVideoFrame,
    .getGPUPlane = &vkGetGPUPlane,
    .setGPUPlaneProducer = &vkSetGPUPlaneProducer,

    .createGPUTimeline = &vkCreateGPUTimeline,
    .freeGPUTimeline = &vkFreeGPUTimeline,
    .addGPUTimelineRef = &vkAddGPUTimelineRef,
    .getGPUTimelineSemaphore = &vkGetGPUTimelineSemaphore,
    .gpuTimelineWaitValue = &vkGPUTimelineWaitValue,

    .createGPUBuffer = &vkCreateGPUBuffer,
    .destroyGPUBuffer = &vkDestroyGPUBuffer,
    .allocateGPUMemory = &vkAllocateGPUMemory,
    .freeGPUMemory = &vkFreeGPUMemory,
    .reserveGPUMemory = &vkReserveGPUMemory,
    .updateGPUMemoryReservation = &vkUpdateGPUMemoryReservation,
    .releaseGPUMemoryReservation = &vkReleaseGPUMemoryReservation,

    .compileGPUShader = &vkCompileGPUShader,
    .getGPUShaderCode = &vkGetGPUShaderCode,
    .freeGPUShader = &vkFreeGPUShader,

    .createGPUExecPool = &vkCreateGPUExecPool,
    .freeGPUExecPool = &vkFreeGPUExecPool,
    .gpuExecPoolWaitIdle = &vkGPUExecPoolWaitIdle,
    .gpuExecWaitValue = &vkGPUExecWaitValue,
    .gpuExecPoolTimeline = &vkGPUExecPoolTimeline,

    .gpuExecAcquire = &vkGPUExecAcquire,
    .gpuExecCommandBuffer = &vkGPUExecCommandBuffer,
    .gpuExecReadsFrame = &vkGPUExecReadsFrame,
    .gpuExecWritesPlane = &vkGPUExecWritesPlane,
    .gpuExecUsesBuffer = &vkGPUExecUsesBuffer,
    .gpuExecUsesMemory = &vkGPUExecUsesMemory,
    .gpuExecRetain = &vkGPUExecRetain,
    .gpuExecSubmit = &vkGPUExecSubmit,
    .gpuExecAbandon = &vkGPUExecAbandon,

    .exportGPUPlane = &vkExportGPUPlane,
    .exportGPUSemaphore = &vkExportGPUSemaphore,
    .waitGPUFrame = &vkWaitGPUFrame,
    .getExportableFrameFilter = &vkGetExportableFrameFilter,

    .isVulkanExtensionEnabled = &vkIsVulkanExtensionEnabled,
    .getVulkanExtensions = &vkGetVulkanExtensions
};

static const VSVULKANAPI *VS_CC getVulkanAPIImpl(void) VS_NOEXCEPT {
    return &vs_internal_vsvulkanapi;
}

///////////////////////////////

const VSAPI *VS_CC getVapourSynthAPI(int version) VS_NOEXCEPT {
    int apiMajor = version;
    int apiMinor = 0;
    if (apiMajor >= 0x10000) {
        apiMinor = (apiMajor & 0xFFFF);
        apiMajor >>= 16;
    }

    if (!getCPUFeatures()->can_run_vs) {
        return nullptr;
    } else if (apiMajor == VAPOURSYNTH_API_MAJOR && apiMinor <= VAPOURSYNTH_API_LATEST_MINOR) {
        return &vs_internal_vsapi;
    } else {
        return nullptr;
    }
}
