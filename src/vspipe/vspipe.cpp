/*
* Copyright (c) 2013-2026 Fredrik Mellbin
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
#include "../core/version.h"
#include "printgraph.h"
#include "vsjson.h"
#include "matroska.h"
#include <string>
#include <map>
#include <vector>
#include <deque>
#include <mutex>
#include <condition_variable>
#include <algorithm>
#include <chrono>
#include <charconv>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <filesystem>
#include "../common/wave.h"
#ifdef VS_TARGET_OS_WINDOWS
#include <io.h>
#include <fcntl.h>
#else
#include <signal.h>
#include <unistd.h>
#endif

#define __STDC_FORMAT_MACROS
#include <cstdio>
#include <cinttypes>

// fixme, add a more verbose graph mode with filter times included

// Needed so windows doesn't drool on itself when ctrl-c is pressed
#ifdef VS_TARGET_OS_WINDOWS
#include <windows.h>
static BOOL WINAPI HandlerRoutine(DWORD dwCtrlType) {
    switch (dwCtrlType) {
    case CTRL_C_EVENT:
    case CTRL_BREAK_EVENT:
    case CTRL_CLOSE_EVENT:
        _exit(1);
    default:
        return FALSE;
    }
}
#else
static void HandlerRoutine(int sig) {
    _exit(1);
}
#endif

using namespace vsh;

static FILE *OpenFile(const std::filesystem::path &Path) {
#ifdef VS_TARGET_OS_WINDOWS
    return _wfopen(Path.c_str(), L"wb");
#else
    return fopen(Path.c_str(), "wb");
#endif
}

/////////////////////////////////////////////
/* Ownership holders. main leaves through two dozen different returns and used to have to name
   every resource it still held on each of them, which is how a file opened just before a failing
   one leaked and how a map ended up released twice. Holding them like this makes releasing them
   a property of leaving the scope rather than something each exit has to remember. */

/* Frees through the API it was handed, which is the only way to reach the free function. */
struct NodeDeleter {
    const VSAPI *vsapi = nullptr;
    void operator()(VSNode *node) const { if (vsapi) vsapi->freeNode(node); }
};

struct MapDeleter {
    const VSAPI *vsapi = nullptr;
    void operator()(VSMap *map) const { if (vsapi) vsapi->freeMap(map); }
};

struct ScriptDeleter {
    const VSSCRIPTAPI *vssapi = nullptr;
    void operator()(VSScript *script) const { if (vssapi) vssapi->freeScript(script); }
};

typedef std::unique_ptr<VSNode, NodeDeleter> NodeHandle;
typedef std::unique_ptr<VSMap, MapDeleter> MapHandle;
typedef std::unique_ptr<VSScript, ScriptDeleter> ScriptHandle;

static NodeHandle wrapNode(VSNode *node, const VSAPI *vsapi) { return NodeHandle(node, NodeDeleter{ vsapi }); }
static MapHandle wrapMap(VSMap *map, const VSAPI *vsapi) { return MapHandle(map, MapDeleter{ vsapi }); }
static ScriptHandle wrapScript(VSScript *script, const VSSCRIPTAPI *vssapi) { return ScriptHandle(script, ScriptDeleter{ vssapi }); }

/* Not every handle vspipe writes to is one it may close: stdout has to survive, and a named pipe
   on Windows is closed through the handle it was created from. */
class OutputFile {
public:
    OutputFile() = default;
    OutputFile(FILE *file, bool owned) : file(file), owned(owned) {}
    OutputFile(OutputFile &&other) noexcept : file(other.file), owned(other.owned) { other.file = nullptr; other.owned = false; }
    OutputFile &operator=(OutputFile &&other) noexcept {
        if (this != &other) {
            close();
            file = other.file;
            owned = other.owned;
            other.file = nullptr;
            other.owned = false;
        }
        return *this;
    }
    OutputFile(const OutputFile &) = delete;
    OutputFile &operator=(const OutputFile &) = delete;
    ~OutputFile() { close(); }

    FILE *get() const { return file; }
    explicit operator bool() const { return file != nullptr; }

    /* Returns whether the close succeeded: the last buffered bytes are written by it, so a
       destination that has run out of room fails here and nowhere else. The destructor ignores
       the result on purpose, being a fallback for paths that already failed. */
    bool close() {
        bool ok = true;
        if (file && owned)
            ok = fclose(file) == 0;
        file = nullptr;
        owned = false;
        return ok;
    }

private:
    FILE *file = nullptr;
    bool owned = false;
};

/* Finishes one output and says whether everything reached it. stdio reports a write as
   successful the moment it lands in the buffer, so a destination that is full, gone or
   disconnected only fails when that buffer is emptied -- at the flush, and for the last partial
   buffer at the close. Neither result may be dropped: an output whose tail was never written is
   not a successful run, however many bytes fwrite claimed to have taken. */
static bool finishOutput(FILE *file, OutputFile &holder, const char *what) {
    if (!file)
        return true;
    bool ok = true;
    if (fflush(file) != 0) {
        fprintf(stderr, "Error: failed to write the %s: %s\n", what, strerror(errno));
        ok = false;
    }
    if (!holder.close() && ok) {
        fprintf(stderr, "Error: failed to write the %s: %s\n", what, strerror(errno));
        ok = false;
    }
    return ok;
}

/////////////////////////////////////////////

enum class VSPipeMode {
    Output,
    PrintVersion,
    PrintHelp,
    PrintInfo,
    PrintSimpleGraph,
    PrintFullGraph
};

enum class VSPipeHeaders {
    None,
    Y4M,
    WAVE,
    WAVE64,
    MATROSKA
};

// Struct used to return the parsed command line options
struct VSPipeOptions {
    VSPipeMode mode = VSPipeMode::Output;
    VSPipeHeaders outputHeaders = VSPipeHeaders::None;
    int64_t startPos = 0;
    int64_t endPos = -1;
    int outputIndex = 0;
    bool outputIndexExplicit = false;
    int requests = 0;
    bool printProgress = false;
    bool frameRefDebug = false;
    bool printFilterTime = false;
    std::filesystem::path scriptFilename;
    std::filesystem::path outputFilename;
    std::filesystem::path timecodesFilename;
    std::filesystem::path jsonFilename;
    std::filesystem::path filterTimeGraphFilename;
    std::map<std::string, std::string> scriptArgs;
};

// All state used for outputting frames

struct VSPipeOutputData {
    /* Core fields */
    const VSAPI *vsapi = nullptr;
    VSPipeHeaders outputHeaders = VSPipeHeaders::None;
    FILE *outFile = nullptr;
    VSNode *node = nullptr;
    VSNode *alphaNode = nullptr;

    struct Request {
        VSPipeOutputData *data;
        bool alpha;
    };
    Request mainRequest{this, false};
    Request alphaRequest{this, true};

    /* Total number of frames and samples */
    int totalFrames = -1;
    int64_t totalSamples = -1;

    /* Fields used for keeping track of how many frames have been requested and completed and how to reorder them */
    int outputFrames = 0;
    int requestedFrames = 0;
    int completedFrames = 0;
    int completedAlphaFrames = 0;
    std::map<int, std::pair<const VSFrame *, const VSFrame *>> reorderMap;

    /* Error reporting */
    bool outputError = false;
    std::string errorMessage;

    /* Only used to keep the main thread waiting during processing */
    std::condition_variable condition;
    std::mutex mutex;

    /* Buffer used to interleave audio or to pack together video where the rowsize isn't the same as pitch due to multiple calls to stdout being very slow */
    std::vector<uint8_t> buffer;

    bool printProgress = false;
    std::chrono::time_point<std::chrono::steady_clock> startTime = std::chrono::steady_clock::now();
    std::chrono::time_point<std::chrono::steady_clock> lastFPSReportTime;

    /* Timecode output */
    FILE *timecodesFile = nullptr;
    std::map<std::pair<int64_t, int64_t>, int64_t> currentTimecode;
    double getCurrentTimecode() {        
        double sum = 0;
        for (const auto &iter : currentTimecode)
            sum += iter.second * (static_cast<double>(iter.first.first) / iter.first.second);
        return sum;
    }

    /* JSON output */
    FILE *jsonFile = nullptr;
};

/////////////////////////////////////////////

static std::string channelMaskToName(uint64_t v) {
    std::string s;
    auto checkConstant = [&s, v](uint64_t c, const char *name) {
        if ((static_cast<uint64_t>(1) << c) & v) {
            if (!s.empty())
                s += ", ";
            s += name;
        }
    };

    checkConstant(acFrontLeft, "Front Left");
    checkConstant(acFrontRight, "Front Right");
    checkConstant(acFrontCenter, "Center");
    checkConstant(acLowFrequency, "LFE");
    checkConstant(acBackLeft, "Back Left");
    checkConstant(acBackRight, "Back Right");
    checkConstant(acFrontLeftOFCenter, "Front Left of Center");
    checkConstant(acFrontRightOFCenter, "Front Right of Center");
    checkConstant(acBackCenter, "Back Center");
    checkConstant(acSideLeft, "Side Left");
    checkConstant(acSideRight, "Side Right");
    checkConstant(acTopCenter, "Top Center");
    checkConstant(acTopFrontLeft, "Top Front Left");
    checkConstant(acTopFrontCenter, "Top Front Center");
    checkConstant(acTopFrontRight, "Top Front Right");
    checkConstant(acTopBackLeft, "Top Back Left");
    checkConstant(acTopBackCenter, "Top Back Center");
    checkConstant(acTopBackRight, "Top Back Right");
    checkConstant(acStereoLeft, "Stereo Left");
    checkConstant(acStereoRight, "Stereo Right");
    checkConstant(acWideLeft, "Wide Left");
    checkConstant(acWideRight, "Wide Right");
    checkConstant(acSurroundDirectLeft, "Surround Direct Left");
    checkConstant(acSurroundDirectRight, "Surround Direct Right");
    checkConstant(acLowFrequency2, "LFE2");

    return s;
}

static const char *messageTypeToString(int msgType) {
    switch (msgType) {
        case mtDebug: return "Debug";
        case mtInformation: return "Information";
        case mtWarning: return "Warning";
        case mtCritical: return "Critical";
        case mtFatal: return "Fatal";
        default: return "";
    }
}

static void VS_CC logMessageHandler(int msgType, const char *msg, void *userData) {
#ifdef NDEBUG
    if (msgType >= mtInformation)
#else
    if (msgType >= mtDebug)
#endif
        fprintf(stderr, "%s: %s\n", messageTypeToString(msgType), msg);
}

static bool isCompletedFrame(const std::pair<const VSFrame *, const VSFrame *> &f, bool hasAlpha) {
    return (f.first && (!hasAlpha || f.second));
}

/* Writes the payload of one frame, video planes or interleaved audio, through the compaction
   buffer. Shared by every output path, single output and Matroska muxing alike, which is also what
   keeps their bytes identical for the same frame by construction. */
static bool writeFrameData(const VSFrame *frame, const VSAPI *vsapi, FILE *outFile, std::vector<uint8_t> &buffer, std::string &errorMessage) {
    if (!outFile)
        return true;

    if (vsapi->getFrameType(frame) == mtVideo) {
        const VSVideoFormat *fi = vsapi->getVideoFrameFormat(frame);

        /* RGB goes out G, B, R whereas VapourSynth holds R, G, B, a convention this output has
           always had, and the one the planar RGB fourccs describe. Only the write order of the
           planes differs, no pixel is touched. */
        const int rgbRemap[] = { 1, 2, 0 };

        for (int i = 0; i < fi->numPlanes; i++) {
            int p = (fi->colorFamily == cfRGB) ? rgbRemap[i] : i;
            ptrdiff_t stride = vsapi->getStride(frame, p);
            const uint8_t *readPtr = vsapi->getReadPtr(frame, p);
            ptrdiff_t rowSize = static_cast<ptrdiff_t>(vsapi->getFrameWidth(frame, p)) * fi->bytesPerSample;
            int height = vsapi->getFrameHeight(frame, p);

            /* Padded rows have to be compacted first, since a single large write beats one call
               per row by a wide margin when the target is a pipe. */
            if (rowSize != stride) {
                bitblt(buffer.data(), rowSize, readPtr, stride, rowSize, height);
                readPtr = buffer.data();
            }

            size_t toWrite = static_cast<size_t>(rowSize) * height;
            if (fwrite(readPtr, 1, toWrite, outFile) != toWrite) {
                errorMessage = "Error: fwrite() call failed when writing video plane " + std::to_string(p) + ", errno: " + std::to_string(errno);
                return false;
            }
        }
        return true;
    }

    const VSAudioFormat *fi = vsapi->getAudioFrameFormat(frame);
    int numChannels = fi->numChannels;
    int numSamples = vsapi->getFrameLength(frame);
    size_t bytesPerOutputSample = (fi->bitsPerSample + 7) / 8;
    size_t toOutput = bytesPerOutputSample * numSamples * numChannels;

    std::vector<const uint8_t *> srcPtrs;
    srcPtrs.reserve(numChannels);
    for (int channel = 0; channel < numChannels; channel++)
        srcPtrs.push_back(vsapi->getReadPtr(frame, channel));

    /* Every raw audio format is carried interleaved, whereas VapourSynth keeps one plane per
       channel. */
    if (bytesPerOutputSample == 2)
        PackChannels16to16le(srcPtrs.data(), buffer.data(), numSamples, numChannels);
    else if (bytesPerOutputSample == 3)
        PackChannels32to24le(srcPtrs.data(), buffer.data(), numSamples, numChannels);
    else if (bytesPerOutputSample == 4)
        PackChannels32to32le(srcPtrs.data(), buffer.data(), numSamples, numChannels);

    if (fwrite(buffer.data(), 1, toOutput, outFile) != toOutput) {
        errorMessage = "Error: fwrite() call failed when writing audio, errno: " + std::to_string(errno);
        return false;
    }

    return true;
}

static int outputNodeFlags(const FILE *outFile) {
    return outFile ? 0 : sgfAllowGPUResident;
}

static void outputFrame(const VSFrame *frame, VSPipeOutputData *data) {
    if (data->outputError || !data->outFile)
        return;

    std::string errorMessage;
    if (!writeFrameData(frame, data->vsapi, data->outFile, data->buffer, errorMessage)) {
        if (data->errorMessage.empty())
            data->errorMessage = errorMessage + ", frame: " + std::to_string(data->outputFrames);
        data->totalFrames = data->requestedFrames;
        data->outputError = true;
    }
}

/* Timecodes, in milliseconds. Nine decimals is picosecond resolution: six already resolve
   finer than Matroska stores, its timestamp scale bottoming out at one nanosecond, and the
   counts these come from are exact integers per timebase so nothing meaningful is lost by
   stopping there. Twenty decimals -- what this printed before -- was both useless and fatal:
   the digits past ten are the decimal expansion of the binary double rather than any
   measurement, and mkvmerge parses the fractional part into an int64, which twenty digits
   overflow, so it rejected the file outright. */
static std::string doubleToString(double v) {
    /* Sized so to_chars cannot run out of room: at worst a sign, the 309 digits DBL_MAX needs
       ahead of the point, the point, and the nine after it. The result is checked regardless,
       because a failed to_chars leaves ptr at the end of the buffer, and copying that out would
       put a stretch of uninitialised stack into the timecodes file. */
    char buffer[1 + 309 + 1 + 9];
    auto res = std::to_chars(buffer, buffer + sizeof(buffer), v, std::chars_format::fixed, 9);
    if (res.ec != std::errc{})
        return {};
    return std::string(buffer, res.ptr - buffer);
}

/* The mkv path times everything in whole nanoseconds, and a nanosecond is a millionth of a
   millisecond, so the quotient and the six digit remainder spell the value out in milliseconds
   with nothing rounded at all -- where handing it to a double first would reintroduce the very
   artifact digits doubleToString exists to cut away. Trailing zeros go, and the point along with
   them when the time lands on a whole millisecond. */
static std::string nanosecondsToTimecodeString(int64_t ns) {
    const char *sign = (ns < 0) ? "-" : "";
    const uint64_t mag = (ns < 0) ? ~static_cast<uint64_t>(ns) + 1 : static_cast<uint64_t>(ns);
    std::string result = sign + std::to_string(mag / 1000000);
    std::string frac = std::to_string(mag % 1000000);
    frac.insert(0, 6 - frac.size(), '0');
    while (!frac.empty() && frac.back() == '0')
        frac.pop_back();
    if (!frac.empty())
        result += "." + frac;
    return result;
}

static void VS_CC frameDoneCallback(void *userData, const VSFrame *f, int n, VSNode *rnode, const char *errorMsg) {
    const VSPipeOutputData::Request *request = reinterpret_cast<VSPipeOutputData::Request *>(userData);
    VSPipeOutputData *data = request->data;
    const bool isAlpha = request->alpha;

    bool printToConsole = false;
    bool hasMeaningfulFPS = false;
    double fps = 0;

    if (data->printProgress) {
        printToConsole = (n == 0);

        std::chrono::time_point<std::chrono::steady_clock> currentTime(std::chrono::steady_clock::now());
        std::chrono::duration<double> elapsedSeconds = currentTime - data->lastFPSReportTime;
        std::chrono::duration<double> elapsedSecondsFromStart = currentTime - data->startTime;

        if (elapsedSeconds.count() > .5) {
            printToConsole = true;
            data->lastFPSReportTime = currentTime;
        }

        if (elapsedSecondsFromStart.count() > 8) {
            hasMeaningfulFPS = true;
            fps = data->completedFrames / elapsedSecondsFromStart.count();
        }
    }

    if (f) {
        if (!isAlpha)
            data->reorderMap[n].first = f;
        else
            data->reorderMap[n].second = f;

        bool completed = isCompletedFrame(data->reorderMap[n], !!data->alphaNode);

        if (completed && data->requestedFrames < data->totalFrames) {
            data->vsapi->getFrameAsync(data->requestedFrames, data->node, frameDoneCallback, &data->mainRequest);
            if (data->alphaNode)
                data->vsapi->getFrameAsync(data->requestedFrames, data->alphaNode, frameDoneCallback, &data->alphaRequest);
            data->requestedFrames++;
        }

        while (data->reorderMap.count(data->outputFrames) && isCompletedFrame(data->reorderMap[data->outputFrames], !!data->alphaNode)) {
            const VSFrame *frame = data->reorderMap[data->outputFrames].first;
            const VSFrame *alphaFrame = data->reorderMap[data->outputFrames].second;
            data->reorderMap.erase(data->outputFrames);
            if (!data->outputError) {
                if (data->outputHeaders == VSPipeHeaders::Y4M && data->outFile) {
                    if (fwrite("FRAME\n", 1, 6, data->outFile) != 6) {
                        if (data->errorMessage.empty())
                            data->errorMessage = "Error: fwrite() call failed when writing header, errno: " + std::to_string(errno);
                        data->totalFrames = data->requestedFrames;
                        data->outputError = true;
                    }
                }

                outputFrame(frame, data);
                if (alphaFrame)
                    outputFrame(alphaFrame, data);

                if (data->timecodesFile && !data->outputError) {

                    if (fprintf(data->timecodesFile, "%s\n", doubleToString(data->getCurrentTimecode() * 1000).c_str()) < 0) {
                        if (data->errorMessage.empty())
                            data->errorMessage = "Error: failed to write timecode for frame " + std::to_string(data->outputFrames) + ". errno: " + std::to_string(errno);
                        data->totalFrames = data->requestedFrames;
                        data->outputError = true;
                    } else {
                        const VSMap *props = data->vsapi->getFramePropertiesRO(frame);
                        int err_num, err_den;
                        int64_t duration_num = data->vsapi->mapGetInt(props, "_DurationNum", 0, &err_num);
                        int64_t duration_den = data->vsapi->mapGetInt(props, "_DurationDen", 0, &err_den);

                        if (err_num || err_den || duration_den <= 0 || duration_num <= 0) {
                            if (data->errorMessage.empty()) {
                                if (err_num || err_den)
                                    data->errorMessage = "Error: missing duration at frame ";
                                else if (duration_num <= 0)
                                    data->errorMessage = "Error: duration numerator is zero or negative at frame ";
                                else if (duration_den <= 0)
                                    data->errorMessage = "Error: duration denominator is zero or negative at frame ";
                                data->errorMessage += std::to_string(data->outputFrames);
                            }

                            data->totalFrames = data->requestedFrames;
                            data->outputError = true;
                        } else {
                            ++data->currentTimecode[std::make_pair(duration_num, duration_den)];
                        }
                    }
                }

                if (data->jsonFile && !data->outputError) {
                    if (fprintf(data->jsonFile, "\t%s%s\n", convertVSMapToJSON(data->vsapi->getFramePropertiesRO(frame), data->vsapi).c_str(), (data->totalFrames - 1 != data->outputFrames) ? "," : "") < 0) {
                        if (data->errorMessage.empty())
                            data->errorMessage = "Error: failed to write JSON for frame " + std::to_string(data->outputFrames) + ". errno: " + std::to_string(errno);
                        data->totalFrames = data->requestedFrames;
                        data->outputError = true;
                    }
                }
            }
            data->vsapi->freeFrame(frame);
            data->vsapi->freeFrame(alphaFrame);
            data->outputFrames++;
        }
    } else {
        data->outputError = true;
        data->totalFrames = data->requestedFrames;
        if (data->errorMessage.empty()) {
            if (errorMsg)
                data->errorMessage = "Error: Failed to retrieve frame " + std::to_string(n) + " with error: " + errorMsg;
            else
                data->errorMessage = "Error: Failed to retrieve frame " + std::to_string(n);
        }
    }

    if (printToConsole && !data->outputError) {
        /* This frame counted in; the counter itself only moves below, once everything is done. */
        const int completed = data->completedFrames + (isAlpha ? 0 : 1);
        if (data->vsapi->getNodeType(rnode) == mtVideo) {
            if (hasMeaningfulFPS)
                fprintf(stderr, "Frame: %d/%d (%.2f fps)\r", completed, data->totalFrames, fps);
            else
                fprintf(stderr, "Frame: %d/%d\r", completed, data->totalFrames);
        } else {
            if (hasMeaningfulFPS)
                fprintf(stderr, "Sample: %" PRId64 "/%" PRId64 " (%.2f sps)\r", static_cast<int64_t>(completed) * VS_AUDIO_FRAME_SAMPLES, static_cast<int64_t>(data->totalFrames) * VS_AUDIO_FRAME_SAMPLES, fps);
            else
                fprintf(stderr, "Sample: %" PRId64 "/%" PRId64 "\r", static_cast<int64_t>(completed) * VS_AUDIO_FRAME_SAMPLES, static_cast<int64_t>(data->totalFrames) * VS_AUDIO_FRAME_SAMPLES);
        }
    }

    /* Counted last and under the mutex: outputNode reads the counters reaching the total as
       "every frame written and released" and tears the output down on it, so nothing in this
       callback may follow the increment, and it checks under the same mutex, so the increment
       cannot land between its check and its wait. Counting at entry, as this used to, let the
       waiter return while the last frame was still being written. */
    {
        std::lock_guard<std::mutex> lock(data->mutex);
        if (!isAlpha) {
            data->completedFrames++;
            if (!data->alphaNode)
                data->completedAlphaFrames++;
        } else {
            data->completedAlphaFrames++;
        }
        if (data->totalFrames == data->completedFrames && data->totalFrames == data->completedAlphaFrames)
            data->condition.notify_one();
    }
}

static bool initializeVideoOutput(VSPipeOutputData *data) {
    if (data->outputHeaders != VSPipeHeaders::None && data->outputHeaders != VSPipeHeaders::Y4M) {
        fprintf(stderr, "Error: can't apply selected header type to video\n");
        return false;
    }

    const VSVideoInfo *vi = data->vsapi->getVideoInfo(data->node);

    if (data->outputHeaders == VSPipeHeaders::Y4M && ((vi->format.colorFamily != cfGray && vi->format.colorFamily != cfYUV) || data->alphaNode)) {
        fprintf(stderr, "Error: can only apply y4m headers to YUV and Gray format clips without alpha\n");
        return false;
    }

    if (data->outputHeaders == VSPipeHeaders::Y4M && vi->format.sampleType == stFloat) {
        fprintf(stderr, "Error: y4m has no way to describe float formats\n");
        return false;
    }

    std::string y4mFormat;

    if (data->outputHeaders == VSPipeHeaders::Y4M) {
        if (vi->format.colorFamily == cfGray) {
            y4mFormat = "mono";
            if (vi->format.bitsPerSample > 8)
                y4mFormat = y4mFormat + std::to_string(vi->format.bitsPerSample);
        } else if (vi->format.colorFamily == cfYUV) {
            if (vi->format.subSamplingW == 1 && vi->format.subSamplingH == 1)
                y4mFormat = "420";
            else if (vi->format.subSamplingW == 1 && vi->format.subSamplingH == 0)
                y4mFormat = "422";
            else if (vi->format.subSamplingW == 0 && vi->format.subSamplingH == 0)
                y4mFormat = "444";
            else if (vi->format.subSamplingW == 2 && vi->format.subSamplingH == 2)
                y4mFormat = "410";
            else if (vi->format.subSamplingW == 2 && vi->format.subSamplingH == 0)
                y4mFormat = "411";
            else if (vi->format.subSamplingW == 0 && vi->format.subSamplingH == 1)
                y4mFormat = "440";
            else {
                fprintf(stderr, "Error: no y4m identifier exists for current format\n");
                return false;
            }

            if (vi->format.bitsPerSample > 8)
                y4mFormat += "p" + std::to_string(vi->format.bitsPerSample);
        } else {
            fprintf(stderr, "Error: no y4m identifier exists for current format\n");
            return false;
        }

        if (!y4mFormat.empty())
            y4mFormat = " C" + y4mFormat;

        std::string header = "YUV4MPEG2" + y4mFormat
            + " W" + std::to_string(vi->width)
            + " H" + std::to_string(vi->height)
            + " F" + std::to_string(vi->fpsNum) + ":" + std::to_string(vi->fpsDen)
            + " Ip A0:0"
            + " XLENGTH=" + std::to_string(vi->numFrames) + "\n";

        if (data->outFile) {
            if (fwrite(header.c_str(), 1, header.size(), data->outFile) != header.size()) {
                fprintf(stderr, "Error: fwrite() call failed when writing initial header, errno: %d\n", errno);
                return false;
            }
        }
    }

    if (data->timecodesFile && !data->outputError) {
        if (fprintf(data->timecodesFile, "# timecode format v2\n") < 0) {
            fprintf(stderr, "Error: failed to write timecodes file header, errno: %d\n", errno);
            return false;
        }
    }

    if (data->jsonFile && !data->outputError) {
        if (fprintf(data->jsonFile, "%s", "[\n") < 0) {
            fprintf(stderr, "Error: failed to write JSON file header, errno: %d\n", errno);
            return false;
        }
    }

    data->buffer.resize(static_cast<size_t>(vi->width) * vi->height * vi->format.bytesPerSample);
    return true;
}

static bool finalizeVideoOutput(VSPipeOutputData *data) {
    if (data->jsonFile && !data->outputError) {
        if (fprintf(data->jsonFile, "%s", "]\n") < 0) {
            fprintf(stderr, "Error: failed to finalize JSON file, errno: %d\n", errno);
            return false;
        }
    }

    return true;
}

static bool initializeAudioOutput(VSPipeOutputData *data) {
    if (data->outputHeaders != VSPipeHeaders::None && data->outputHeaders != VSPipeHeaders::WAVE && data->outputHeaders != VSPipeHeaders::WAVE64) {
        fprintf(stderr, "Error: can't apply apply selected header type to audio\n");
        return false;
    }

    const VSAudioInfo *ai = data->vsapi->getAudioInfo(data->node);

    if (data->outputHeaders == VSPipeHeaders::WAVE64) {
        Wave64Header header;
        if (!CreateWave64Header(header, ai->format.sampleType == stFloat, ai->format.bitsPerSample, ai->sampleRate, ai->format.channelLayout, ai->numSamples)) {
            fprintf(stderr, "Error: cannot create valid w64 header\n");
            return false;
        }
        if (data->outFile) {
            if (fwrite(&header, 1, sizeof(header), data->outFile) != sizeof(header)) {
                fprintf(stderr, "Error: fwrite() call failed when writing initial header, errno: %d\n", errno);
                return false;
            }
        }
    } else if (data->outputHeaders == VSPipeHeaders::WAVE) {
        WaveHeader header;
        if (!CreateWaveHeader(header, ai->format.sampleType == stFloat, ai->format.bitsPerSample, ai->sampleRate, ai->format.channelLayout, ai->numSamples)) {
            fprintf(stderr, "Error: cannot create valid wav header\n");
            return false;
        }

        if (data->outFile) {
            if (fwrite(&header, 1, sizeof(header), data->outFile) != sizeof(header)) {
                fprintf(stderr, "Error: fwrite() call failed when writing initial header, errno: %d\n", errno);
                return false;
            }
        }
    }

    data->buffer.resize(ai->format.numChannels * VS_AUDIO_FRAME_SAMPLES * ai->format.bytesPerSample);
    return true;
}

static bool outputNode(const VSPipeOptions &opts, VSPipeOutputData *data, VSCore *core) {
    int requests = opts.requests;
    if (requests < 1) {
        VSCoreInfo info;
        data->vsapi->getCoreInfo(core, &info);
        requests = info.numThreads;
    }

    data->startTime = std::chrono::steady_clock::now();
    data->lastFPSReportTime = std::chrono::steady_clock::now();

    std::unique_lock<std::mutex> lock(data->mutex);

    int intitalRequestSize = std::min(requests, data->totalFrames);
    data->requestedFrames = intitalRequestSize;
    for (int n = 0; n < intitalRequestSize; n++) {
        data->vsapi->getFrameAsync(n, data->node, frameDoneCallback, &data->mainRequest);
        if (data->alphaNode)
            data->vsapi->getFrameAsync(n, data->alphaNode, frameDoneCallback, &data->alphaRequest);
    }

    data->condition.wait(lock, [&]() { return data->totalFrames == data->completedFrames && data->totalFrames == data->completedAlphaFrames; });

    if (data->outputError) {
        for (auto &iter : data->reorderMap) {
            data->vsapi->freeFrame(iter.second.first);
            data->vsapi->freeFrame(iter.second.second);
        }
        fprintf(stderr, "%s\n", data->errorMessage.c_str());
    }

    return data->outputError;
}

/////////////////////////////////////////////
/* Matroska muxing. Unlike the other container types, which wrap a single selected output, this
   takes every output the script set and interleaves them into one file. */

namespace {

/* Shared by every stream being muxed. Frames arrive on the worker threads and are written on the
   thread running the mux loop, so everything here is guarded. */
struct MuxContext {
    std::mutex mutex;
    std::condition_variable condition;
    bool error = false;
    std::string errorMessage;

    void fail(std::string message) {
        if (!error) {
            errorMessage = std::move(message);
            error = true;
        }
    }
};

struct MuxStream {
    VSNode *node = nullptr;
    int outputIndex = -1;
    int trackIndex = -1;
    bool isVideo = false;
    const VSVideoInfo *vi = nullptr;
    const VSAudioInfo *ai = nullptr;

    /* Set for formats VapourSynth does not already hold in the layout the fourcc describes, which
       have to be interleaved into a buffer before they can be written. */

    int frameIndex = 0;
    int64_t framesWritten = 0;
    int64_t samplesWritten = 0;
    /* Running position in nanoseconds, only used by clips with no nominal frame rate. */
    int64_t currentTimeNs = 0;

    const VSFrame *pendingFrame = nullptr;
    int64_t pendingTimeNs = 0;

    /* Requests are in flight on every stream at once rather than one stream at a time. The stream
       context itself is handed to the callback as its user data, instead of looking the stream up
       from the node it reports, because two outputs are allowed to be the same node. */
    MuxContext *ctx = nullptr;
    int requestCursor = 0;
    int inFlight = 0;
    std::map<int, const VSFrame *> arrived;

    /* An alpha clip becomes a fourth plane of the same track. Its frames are requested alongside
       the video ones and a frame is only usable once both halves have turned up. Which half a
       completion belongs to is carried by the request, not deduced from its node: a gray clip
       may be its own alpha, and then the two nodes are the same pointer. */
    VSNode *alphaNode = nullptr;
    struct Request {
        MuxStream *stream;
        bool alpha;
    };
    Request mainRequest{this, false};
    Request alphaRequest{this, true};
    /* The requests point back at this object, so it has to stay where it was constructed: the
       stream list is a deque, which never relocates what it holds, and a stream cannot be copied
       or moved, so the compiler refuses the one thing that would leave the requests behind. */
    MuxStream() = default;
    MuxStream(const MuxStream &) = delete;
    MuxStream &operator=(const MuxStream &) = delete;
    std::map<int, const VSFrame *> arrivedAlpha;
    const VSFrame *pendingAlphaFrame = nullptr;

    /* What the track header says about the colour, field order and aspect ratio, taken from the
       first frame. A track cannot change it partway, so a later frame that disagrees is still
       written, with a warning the first time it happens. */
    MatroskaVideoDescription description;
    bool descriptionChangeReported = false;

    int frameCount() const {
        return isVideo ? vi->numFrames : ai->numFrames;
    }

    bool exhausted() const {
        return frameIndex >= frameCount();
    }

    /* Frames already delivered plus those still outstanding. Capping this is what stops a stream
       whose timestamps run ahead from buffering while the muxer waits on a slower one. */
    int held() const {
        /* Counted in logical frames. With an alpha attached every frame exists as two halves that
           are requested and delivered independently, so both maps and the in flight count are
           summed as halves rather than guessed at from the in flight count alone, which would
           miss a half that has arrived while its partner is still out. */
        if (alphaNode)
            return (static_cast<int>(arrived.size() + arrivedAlpha.size()) + inFlight + (pendingFrame ? 2 : 0)) / 2;
        return static_cast<int>(arrived.size()) + inFlight + (pendingFrame ? 1 : 0);
    }
};

void VS_CC muxFrameDoneCallback(void *userData, const VSFrame *f, int n, VSNode *rnode, const char *errorMsg) {
    const MuxStream::Request *request = static_cast<MuxStream::Request *>(userData);
    MuxStream *stream = request->stream;
    MuxContext *ctx = stream->ctx;

    std::lock_guard<std::mutex> lock(ctx->mutex);
    stream->inFlight--;

    if (f) {
        if (request->alpha)
            stream->arrivedAlpha[n] = f;
        else
            stream->arrived[n] = f;
    } else {
        std::string message = "Error: failed to retrieve frame " + std::to_string(n) + " from output " + std::to_string(stream->outputIndex);
        if (errorMsg)
            message += std::string(": ") + errorMsg;
        ctx->fail(std::move(message));
    }

    ctx->condition.notify_all();
}

size_t muxVideoFrameSize(const VSVideoInfo *vi, bool hasAlpha) {
    size_t size = 0;
    for (int p = 0; p < vi->format.numPlanes; p++) {
        int width = vi->width >> ((p == 1 || p == 2) ? vi->format.subSamplingW : 0);
        int height = vi->height >> ((p == 1 || p == 2) ? vi->format.subSamplingH : 0);
        size += static_cast<size_t>(width) * static_cast<size_t>(height) * vi->format.bytesPerSample;
    }
    /* The alpha plane is full resolution at the same depth, so it matches plane zero. */
    if (hasAlpha)
        size += static_cast<size_t>(vi->width) * static_cast<size_t>(vi->height) * vi->format.bytesPerSample;
    return size;
}

size_t muxAudioFrameSize(const VSFrame *frame, const VSAPI *vsapi) {
    const VSAudioFormat *fi = vsapi->getAudioFrameFormat(frame);
    size_t bytesPerOutputSample = (fi->bitsPerSample + 7) / 8;
    return bytesPerOutputSample * static_cast<size_t>(vsapi->getFrameLength(frame)) * static_cast<size_t>(fi->numChannels);
}

/* Count of events at some per second rate converted to nanoseconds, equal to
   count * 1000000000 / rate. The division is split so the intermediate product stays in range
   for every real rate: multiplying a large count by a billion first would overflow after a day
   or two of audio samples. A rate past about 9.2e9, which only a contrived rational reaches,
   overflows the remainder's product too and takes the double route for that part instead:
   the remainder is below the rate, so the result is under a second and double carries it to
   well within a nanosecond, at the cost of the last nanosecond being rounded rather than
   exact. The timecodes file has always been computed in double the same way. */
int64_t muxRateToNs(int64_t count, int64_t rate) {
    const int64_t seconds = count / rate;
    const int64_t remainder = count % rate;
    if (remainder <= INT64_MAX / 1000000000LL)
        return seconds * 1000000000LL + (remainder * 1000000000LL) / rate;
    return seconds * 1000000000LL + static_cast<int64_t>(std::floor(static_cast<double>(remainder) * 1e9 / static_cast<double>(rate)));
}

/* Exact presentation time of a frame in a constant rate clip. Derived from the frame index rather
   than by adding up a per frame duration, so the rounding of one frame never carries into the
   next and the last frame of a long clip is as accurate as the first. The index times the
   denominator fits for every real rate; a denominator so large that it would not, again only a
   contrived rational, takes the double route for the whole expression. */
int64_t muxCfrTimeNs(int64_t frameIndex, int64_t fpsNum, int64_t fpsDen) {
    if (frameIndex == 0 || fpsDen <= INT64_MAX / frameIndex)
        return muxRateToNs(frameIndex * fpsDen, fpsNum);
    return static_cast<int64_t>(std::floor(static_cast<double>(frameIndex) * static_cast<double>(fpsDen) / static_cast<double>(fpsNum) * 1e9));
}

/* Only used for clips with no nominal rate, where the timeline has to be built by accumulating
   what each frame says its own duration is. */
bool muxFrameDurationNs(const VSFrame *frame, const VSAPI *vsapi, int64_t &durationNs) {
    const VSMap *props = vsapi->getFramePropertiesRO(frame);
    int errNum = 0;
    int errDen = 0;
    int64_t durationNum = vsapi->mapGetInt(props, "_DurationNum", 0, &errNum);
    int64_t durationDen = vsapi->mapGetInt(props, "_DurationDen", 0, &errDen);
    if (errNum || errDen || durationNum <= 0 || durationDen <= 0)
        return false;
    durationNs = muxRateToNs(durationNum, durationDen);
    return true;
}

} // namespace

/* Collects every output the script set, describes each one to the muxer, and then writes frames in
   timestamp order until all of them run out. Returns true on failure to match outputNode(). */
static bool outputMatroska(const VSPipeOptions &opts, FILE *outFile, FILE *timecodesFile, FILE *jsonFile, VSScript *se, const VSAPI *vsapi, const VSSCRIPTAPI *vssapi,
    VSNode *singleNode, VSNode *singleAlphaNode) {
    std::string errorMessage;

    /* Either one already prepared node, which the caller may have trimmed, or every output the
       script set. */
    std::vector<int> outputIndices;
    if (singleNode) {
        outputIndices.push_back(opts.outputIndex);
    } else {
        int numOutputs = vssapi->getAvailableOutputNodes(se, 0, nullptr);
        if (numOutputs < 1) {
            fprintf(stderr, "Error: no outputs set for Matroska muxing\n");
            return true;
        }
        outputIndices.resize(numOutputs);
        vssapi->getAvailableOutputNodes(se, numOutputs, outputIndices.data());
    }

    /* A deque rather than a vector: the streams hand out pointers to themselves and must not move. */
    std::deque<MuxStream> streams;
    std::vector<MatroskaTrackInfo> trackInfos;
    size_t maxBufferSize = 0;
    bool failed = false;

    for (int outputIndex : outputIndices) {
        VSNode *node = singleNode ? singleNode : vssapi->getOutputNodeEx(se, outputIndex, outputNodeFlags(outFile));
        if (!node) {
            fprintf(stderr, "Error: failed to retrieve output node %d\n", outputIndex);
            failed = true;
            break;
        }

        /* Built in place, and listed from the start: the cleanup at the end frees every listed
           stream's nodes, so one that fails setup is simply left there half filled in. */
        MuxStream &stream = streams.emplace_back();
        stream.node = node;
        stream.outputIndex = outputIndex;
        stream.trackIndex = static_cast<int>(streams.size()) - 1;
        stream.isVideo = vsapi->getNodeType(node) == mtVideo;

        /* An attached alpha clip is carried as a fourth plane of the same track, when the format
           has a fourcc that says so. Where it does not, the alpha is dropped rather than the whole
           output being refused, but never silently. */
        stream.alphaNode = singleNode ? singleAlphaNode : vssapi->getOutputAlphaNodeEx(se, outputIndex, outputNodeFlags(outFile));

        MatroskaTrackInfo info;
        info.isVideo = stream.isVideo;

        if (stream.isVideo) {
            stream.vi = vsapi->getVideoInfo(node);
            if (!isConstantVideoFormat(stream.vi)) {
                fprintf(stderr, "Error: output %d has varying dimensions or format\n", outputIndex);
                failed = true;
                break;
            }
            /* Alpha only survives if the format has a layout that can carry a fourth plane. Where
               it does not, the video is still written and only the alpha is dropped, with a word
               about it rather than in silence. */
            if (stream.alphaNode && !MatroskaWriter::getVideoFourCC(stream.vi->format, true, info.fourCC)) {
                fprintf(stderr, "Warning: output %d has an alpha clip attached but its format has no layout that can carry one, the alpha will not be written\n", outputIndex);
                vsapi->freeNode(stream.alphaNode);
                stream.alphaNode = nullptr;
            }
            if (!MatroskaWriter::getVideoFourCC(stream.vi->format, stream.alphaNode != nullptr, info.fourCC)) {
                fprintf(stderr, "Error: output %d uses a video format Matroska has no raw layout for\n", outputIndex);
                failed = true;
                break;
            }
            info.width = stream.vi->width;
            info.height = stream.vi->height;
            info.frameDurationNum = stream.vi->fpsDen;
            info.frameDurationDen = stream.vi->fpsNum;
            if (stream.vi->fpsNum > 0 && stream.vi->fpsDen > 0)
                info.durationNs = muxCfrTimeNs(stream.vi->numFrames, stream.vi->fpsNum, stream.vi->fpsDen);
            /* The buffer only ever holds one plane at a time, to compact rows whose stride is
               padded, so the largest plane is all it has to fit. */
            maxBufferSize = std::max(maxBufferSize, static_cast<size_t>(stream.vi->width) * stream.vi->height * stream.vi->format.bytesPerSample);
        } else {
            stream.ai = vsapi->getAudioInfo(node);
            if (!MatroskaWriter::isAudioFormatSupported(stream.ai->format)) {
                fprintf(stderr, "Error: output %d uses an unsupported audio format\n", outputIndex);
                failed = true;
                break;
            }
            info.sampleRate = stream.ai->sampleRate;
            info.channels = stream.ai->format.numChannels;
            info.bitsPerSample = stream.ai->format.bitsPerSample;
            info.isFloat = stream.ai->format.sampleType == stFloat;
            if (stream.ai->sampleRate > 0)
                info.durationNs = muxRateToNs(stream.ai->numSamples, stream.ai->sampleRate);
            maxBufferSize = std::max(maxBufferSize, static_cast<size_t>(stream.ai->format.numChannels) * VS_AUDIO_FRAME_SAMPLES * stream.ai->format.bytesPerSample);
        }

        trackInfos.push_back(info);
    }

    /* Timecodes and the frame property dump both describe a single video track, so they need
       exactly one to exist among whatever is being muxed. Audio tracks alongside it are fine,
       they simply do not participate. */
    if (!failed && (timecodesFile || jsonFile)) {
        int videoTracks = 0;
        for (const auto &stream : streams)
            videoTracks += stream.isVideo ? 1 : 0;
        if (videoTracks != 1) {
            fprintf(stderr, "Error: %s with mkv output requires exactly one video track\n", timecodesFile ? "--timecodes" : "--json");
            failed = true;
        }
    }

    std::vector<uint8_t> buffer(maxBufferSize);
    MatroskaWriter writer;
    bool headerWritten = false;

    if (!failed && timecodesFile && fprintf(timecodesFile, "# timecode format v2\n") < 0) {
        fprintf(stderr, "Error: failed to write timecodes file header, errno: %d\n", errno);
        failed = true;
    }

    if (!failed && jsonFile && fprintf(jsonFile, "%s", "[\n") < 0) {
        fprintf(stderr, "Error: failed to write JSON file header, errno: %d\n", errno);
        failed = true;
    }

    /* Caching is pointless here, every frame is requested exactly once. */
    for (const auto &stream : streams)
        vsapi->setCacheMode(stream.node, cmForceDisable);

    MuxContext ctx;
    for (auto &stream : streams)
        stream.ctx = &ctx;

    /* How many frames a stream may hold. The cap is per stream rather than global so that the one
       the muxer is about to need can never be crowded out by a stream running ahead of it. Every
       stream gets the full number, not a share of it: filters that run together make a video frame
       a single task, so with fewer frames than threads some threads have nothing to do, and the
       audio frames requested next to them take no time worth mentioning. */
    int perStream = opts.requests;
    if (perStream < 1) {
        VSCoreInfo info;
        vsapi->getCoreInfo(vssapi->getCore(se), &info);
        perStream = info.numThreads;
    }
    std::vector<std::pair<MuxStream *, int>> toRequest;
    std::vector<std::pair<MuxStream *, int>> toRequestAlpha;

    auto startTime = std::chrono::steady_clock::now();
    auto lastReportTime = startTime;

    while (!failed) {
        int nextStream = -1;
        toRequest.clear();
        toRequestAlpha.clear();

        {
            std::unique_lock<std::mutex> lock(ctx.mutex);

            for (;;) {
                /* Take delivery of whatever turned up and work out what is still missing. A stream
                   only reveals the timestamp of a frame once it holds it, so every stream that has
                   not run out needs one in hand before the next frame to write can be chosen. */
                bool allReady = true;
                for (auto &stream : streams) {
                    if (!stream.pendingFrame && !stream.exhausted()) {
                        auto it = stream.arrived.find(stream.frameIndex);
                        auto alphaIt = stream.alphaNode ? stream.arrivedAlpha.find(stream.frameIndex) : stream.arrivedAlpha.end();
                        if (it != stream.arrived.end() && (!stream.alphaNode || alphaIt != stream.arrivedAlpha.end())) {
                            stream.pendingFrame = it->second;
                            stream.arrived.erase(it);
                            if (stream.alphaNode) {
                                stream.pendingAlphaFrame = alphaIt->second;
                                stream.arrivedAlpha.erase(alphaIt);
                            }

                            if (stream.isVideo && stream.vi->fpsNum > 0) {
                                stream.pendingTimeNs = muxCfrTimeNs(stream.frameIndex, stream.vi->fpsNum, stream.vi->fpsDen);
                            } else if (stream.isVideo) {
                                /* No nominal rate, so the timeline is whatever the frames add up
                                   to. Safe to accumulate here because a frame is only taken once
                                   its predecessor has been written. */
                                stream.pendingTimeNs = stream.currentTimeNs;
                                int64_t durationNs = 0;
                                if (!muxFrameDurationNs(stream.pendingFrame, vsapi, durationNs)) {
                                    ctx.fail("Error: frame " + std::to_string(stream.frameIndex) + " of output " + std::to_string(stream.outputIndex) +
                                        " has no usable duration and the clip has no frame rate");
                                    break;
                                }
                                stream.currentTimeNs += durationNs;
                            } else {
                                stream.pendingTimeNs = muxRateToNs(stream.samplesWritten, stream.ai->sampleRate);
                            }
                        }
                    }
                    if (!stream.pendingFrame && !stream.exhausted())
                        allReady = false;
                }

                if (ctx.error)
                    break;

                /* Top up what is in flight, nearest required frame first. */
                for (auto &stream : streams) {
                    while (stream.held() < perStream && stream.requestCursor < stream.frameCount()) {
                        toRequest.emplace_back(&stream, stream.requestCursor);
                        stream.inFlight++;
                        if (stream.alphaNode) {
                            /* Queued as a pair so the two halves never drift apart. */
                            toRequestAlpha.emplace_back(&stream, stream.requestCursor);
                            stream.inFlight++;
                        }
                        stream.requestCursor++;
                    }
                }

                if (!toRequest.empty())
                    break;

                if (allReady) {
                    /* Lowest timestamp wins, with track order breaking ties so output is stable. */
                    for (size_t i = 0; i < streams.size(); i++) {
                        if (!streams[i].pendingFrame)
                            continue;
                        if (nextStream < 0 || streams[i].pendingTimeNs < streams[nextStream].pendingTimeNs)
                            nextStream = static_cast<int>(i);
                    }
                    break;
                }

                ctx.condition.wait(lock);
            }
        }

        /* Issued with the lock released, since the callback takes it and can run before the call
           requesting the frame has even returned. */
        for (const auto &request : toRequest)
            vsapi->getFrameAsync(request.second, request.first->node, muxFrameDoneCallback, &request.first->mainRequest);
        for (const auto &request : toRequestAlpha)
            vsapi->getFrameAsync(request.second, request.first->alphaNode, muxFrameDoneCallback, &request.first->alphaRequest);
        if (!toRequest.empty())
            continue;

        if (ctx.error || nextStream < 0)
            break;

        MuxStream &stream = streams[nextStream];

        /* The header waits until here, the first point at which every stream holds its first
           frame, since that frame's properties are where each video track's colour, field order
           and aspect ratio come from. */
        if (!headerWritten) {
            for (auto &iter : streams) {
                if (iter.isVideo && iter.pendingFrame) {
                    iter.description = MatroskaWriter::describeVideoFrame(iter.pendingFrame, vsapi);
                    trackInfos[iter.trackIndex].description = iter.description;
                }
            }
            if (!writer.initialize(outFile, trackInfos, errorMessage)) {
                fprintf(stderr, "%s\n", errorMessage.c_str());
                failed = true;
                break;
            }
            headerWritten = true;
        } else if (stream.isVideo && !stream.descriptionChangeReported &&
            MatroskaWriter::describeVideoFrame(stream.pendingFrame, vsapi) != stream.description) {
            fprintf(stderr, "Warning: frame %d of output %d has different colour, field order or aspect ratio properties than its first frame, which the Matroska track header describes\n",
                stream.frameIndex, stream.outputIndex);
            stream.descriptionChangeReported = true;
        }

        size_t frameSize = stream.isVideo ? muxVideoFrameSize(stream.vi, stream.alphaNode != nullptr) : muxAudioFrameSize(stream.pendingFrame, vsapi);

        if (!writer.writeFrameHeader(stream.trackIndex, stream.pendingTimeNs, frameSize, true, errorMessage) ||
            !writeFrameData(stream.pendingFrame, vsapi, outFile, buffer, errorMessage) ||
            (stream.pendingAlphaFrame && !writeFrameData(stream.pendingAlphaFrame, vsapi, outFile, buffer, errorMessage))) {
            fprintf(stderr, "%s\n", errorMessage.c_str());
            failed = true;
            break;
        }
        writer.notePayloadWritten(frameSize);

        if (stream.isVideo) {
            stream.framesWritten++;

            /* Written from the same timestamp that went into the container, so the timecodes file
               describes the mkv exactly rather than being derived a second way. */
            if (timecodesFile && fprintf(timecodesFile, "%s\n", nanosecondsToTimecodeString(stream.pendingTimeNs).c_str()) < 0) {
                fprintf(stderr, "Error: failed to write timecode for frame %d, errno: %d\n", stream.frameIndex, errno);
                failed = true;
                break;
            }

            if (jsonFile && fprintf(jsonFile, "\t%s%s\n", convertVSMapToJSON(vsapi->getFramePropertiesRO(stream.pendingFrame), vsapi).c_str(), (stream.frameIndex != stream.frameCount() - 1) ? "," : "") < 0) {
                fprintf(stderr, "Error: failed to write JSON for frame %d, errno: %d\n", stream.frameIndex, errno);
                failed = true;
                break;
            }
        } else {
            stream.samplesWritten += vsapi->getFrameLength(stream.pendingFrame);
        }

        vsapi->freeFrame(stream.pendingFrame);
        stream.pendingFrame = nullptr;
        if (stream.pendingAlphaFrame) {
            vsapi->freeFrame(stream.pendingAlphaFrame);
            stream.pendingAlphaFrame = nullptr;
        }
        stream.frameIndex++;

        if (opts.printProgress) {
            auto now = std::chrono::steady_clock::now();
            if (std::chrono::duration<double>(now - lastReportTime).count() > .5) {
                lastReportTime = now;
                int64_t done = 0;
                int64_t total = 0;
                for (const auto &iter : streams) {
                    done += iter.frameIndex;
                    total += iter.frameCount();
                }
                fprintf(stderr, "Frame: %" PRId64 "/%" PRId64 "\r", done, total);
            }
        }
    }

    /* Nothing may be torn down while a request is still outstanding, since the callback writes into
       the stream it was handed. Both a clean finish and an aborted one end up here. */
    {
        std::unique_lock<std::mutex> lock(ctx.mutex);
        for (;;) {
            int outstanding = 0;
            for (const auto &stream : streams)
                outstanding += stream.inFlight;
            if (!outstanding)
                break;
            ctx.condition.wait(lock);
        }
    }

    if (ctx.error) {
        fprintf(stderr, "%s\n", ctx.errorMessage.c_str());
        failed = true;
    }

    if (!failed && !writer.finalize(errorMessage)) {
        fprintf(stderr, "%s\n", errorMessage.c_str());
        failed = true;
    }

    if (!failed && jsonFile && fprintf(jsonFile, "%s", "]\n") < 0) {
        fprintf(stderr, "Error: failed to finalize JSON file, errno: %d\n", errno);
        failed = true;
    }

    int64_t videoFrames = 0;
    int64_t audioSamples = 0;
    for (auto &stream : streams) {
        if (stream.pendingFrame)
            vsapi->freeFrame(stream.pendingFrame);
        for (const auto &iter : stream.arrived)
            vsapi->freeFrame(iter.second);
        stream.arrived.clear();
        if (stream.pendingAlphaFrame)
            vsapi->freeFrame(stream.pendingAlphaFrame);
        for (const auto &iter : stream.arrivedAlpha)
            vsapi->freeFrame(iter.second);
        stream.arrivedAlpha.clear();
        vsapi->freeNode(stream.alphaNode);
        videoFrames += stream.framesWritten;
        audioSamples += stream.samplesWritten;
        vsapi->freeNode(stream.node);
    }

    if (!failed && opts.mode == VSPipeMode::Output) {
        std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - startTime;
        fprintf(stderr, "Output %" PRId64 " video frames and %" PRId64 " audio samples in %.2f seconds\n", videoFrames, audioSamples, elapsed.count());
    }

    return failed;
}

static const char *colorFamilyToString(int colorFamily) {
    switch (colorFamily) {
    case cfGray: return "Gray";
    case cfRGB: return "RGB";
    case cfYUV: return "YUV";
    }
    return "Error";
}

static bool svToInt64(const std::string_view &s, int64_t &result) {
    auto res = std::from_chars(s.data(), s.data() + s.size(), result);
    return res.ec == std::errc() && res.ptr == s.data() + s.size();
}

static bool svToInt(const std::string_view &s, int &result) {
    auto res = std::from_chars(s.data(), s.data() + s.size(), result);
    return res.ec == std::errc() && res.ptr == s.data() + s.size();
}

static bool printVersion(const VSAPI *vsapi) {
    VSCore *core = vsapi->createCore(0);
    if (!core) {
        fprintf(stderr, "Failed to create core\n");
        return false;
    }

    VSCoreInfo info;
    vsapi->getCoreInfo(core, &info);
    printf("%s", info.versionString);
    vsapi->freeCore(core);
    return true;
}

static void printHelp() {
    fprintf(stderr,
        "VSPipe R" XSTR(VAPOURSYNTH_CORE_VERSION) " usage:\n"
        "  vspipe [options] <script> <outfile>\n"
        "\n"
        "Available options:\n"
        "  -a, --arg key=value               Argument to pass to the script environment\n"
        "  -s, --start N                     Set output frame/sample range start\n"
        "  -e, --end N                       Set output frame/sample range end (inclusive)\n"
        "  -o, --outputindex N               Select output index\n"
        "  -r, --requests N                  Set number of concurrent frame requests\n"
        "  -c, --container <y4m/wav/w64/mkv> Add headers for the specified format to the output\n"
        "                                    mkv writes every output the script sets, or just the\n"
        "                                    selected one when --outputindex is given, while the\n"
        "                                    other types only ever carry the selected output\n"
        "  -t, --timecodes FILE              Write timecodes v2 file, video output only\n"
        "  -j, --json FILE                   Write properties of output frames in json format to file, video output only\n"
        "  -p, --progress                    Print progress to stderr\n"
        "      --filter-time                 Print time spent in individual filters to stderr after processing\n"
        "      --filter-time-graph FILE      Write output node's filter graph in dot format with time information after processing\n"
        "  -i, --info                        Print all set output node info to <outfile> and exit\n"
        "  -g  --graph <simple/full>         Print output node's filter graph in dot format to <outfile> and exit\n"
        "      --frame-ref-debug             Print frame allocation debug information\n"
        "  -v, --version                     Show version info and exit\n"
        "\n"
        "Special output options for <outfile>:\n"
        "  -                                 Write to stdout\n"
        "  --                                No output, GPU resident frames are not downloaded\n"
        "\n"
        "Examples:\n"
        "  Show script info:\n"
        "    vspipe --info script.vpy\n"
        "  Write to stdout:\n"
        "    vspipe [options] script.vpy -\n"
#ifdef _WIN32
        "  Write to a named pipe (Windows only):\n"
        "    vspipe [options] script.vpy \"\\\\.\\pipe\\<pipename>\"\n"
#endif
        "  Request all frames but don't output them:\n"
        "    vspipe [options] script.vpy --\n"
        "  Write frames 5-100 to file:\n"
        "    vspipe --start 5 --end 100 script.vpy output.raw\n"
        "  Pass values to a script:\n"
        "    vspipe --arg deinterlace=yes --arg \"message=fluffy kittens\" script.vpy output.raw\n"
        "  Pipe to x264 and write timecodes file:\n"
        "    vspipe script.vpy - -c y4m --timecodes timecodes.txt | x264 --demuxer y4m -o script.mkv -\n"
        );
}

static bool isOptionLike(const char *value) {
    return value[0] == '-' && value[1] != '\0';
}

static int parseOptions(VSPipeOptions &opts, int argc, char **argv) {
    for (int arg = 1; arg < argc; arg++) {
        std::string_view argString = argv[arg];
        if (argString == "-v" || argString == "--version") {
            if (argc > 2) {
                fprintf(stderr, "Cannot combine version information with other options\n");
                return 1;
            }

            opts.mode = VSPipeMode::PrintVersion;
        } else if (argString == "-c" || argString == "--container") {
            if (argc <= arg + 1) {
                fprintf(stderr, "No container type specified\n");
                return 1;
            }

            std::string_view optString = argv[arg + 1];
            if (optString == "y4m") {
                opts.outputHeaders = VSPipeHeaders::Y4M;
            } else if (optString == "wav") {
                opts.outputHeaders = VSPipeHeaders::WAVE;
            } else if (optString == "w64") {
                opts.outputHeaders = VSPipeHeaders::WAVE64;
            } else if (optString == "mkv") {
                opts.outputHeaders = VSPipeHeaders::MATROSKA;
            } else {
                fprintf(stderr, "Unknown container type specified: %s\n", argv[arg + 1]);
                return 1;
            }

            arg++;
        } else if (argString == "-p" || argString == "--progress") {
            opts.printProgress = true;
        } else if (argString == "--frame-ref-debug") {
            opts.frameRefDebug = true;
        } else if (argString == "--filter-time") {
            opts.printFilterTime = true;
        } else if (argString == "--filter-time-graph") {
            if (argc <= arg + 1) {
                fprintf(stderr, "No filter time graph file specified\n");
                return 1;
            }

            if (isOptionLike(argv[arg + 1])) {
                fprintf(stderr, "Expected a filter time graph file name but got the option %s\n", argv[arg + 1]);
                return 1;
            }

            opts.filterTimeGraphFilename = std::filesystem::u8path(argv[arg + 1]);

            arg++;
        } else if (argString == "-i" || argString == "--info") {
            if (opts.mode == VSPipeMode::PrintSimpleGraph || opts.mode == VSPipeMode::PrintFullGraph) {
                fprintf(stderr, "Cannot combine graph and info arguments\n");
                return 1;
            }

            opts.mode = VSPipeMode::PrintInfo;
        } else if (argString == "-g" || argString == "--graph") {
            if (opts.mode == VSPipeMode::PrintInfo) {
                fprintf(stderr, "Cannot combine graph and info arguments\n");
                return 1;
            }

            if (argc <= arg + 1) {
                fprintf(stderr, "No graph type specified\n");
                return 1;
            }

            std::string_view optString = argv[arg + 1];
            if (optString == "simple") {
                opts.mode = VSPipeMode::PrintSimpleGraph;
            } else if (optString == "full") {
                opts.mode = VSPipeMode::PrintFullGraph;
            } else {
                fprintf(stderr, "Unknown graph type specified: %s\n", argv[arg + 1]);
                return 1;
            }

            arg++;
        } else if (argString == "-h" || argString == "--help") {
            if (argc > 2) {
                fprintf(stderr, "Cannot combine help with other options\n");
                return 1;
            }

            opts.mode = VSPipeMode::PrintHelp;
        } else if (argString == "-s" || argString == "--start") {
            if (argc <= arg + 1) {
                fprintf(stderr, "No start frame specified\n");
                return 1;
            }

            if (!svToInt64(argv[arg + 1], opts.startPos)) {
                fprintf(stderr, "Couldn't convert %s to an integer (start)\n", argv[arg + 1]);
                return 1;
            }

            if (opts.startPos < 0) {
                fprintf(stderr, "Negative start position specified\n");
                return 1;
            }

            arg++;
        } else if (argString == "-e" || argString == "--end") {
            if (argc <= arg + 1) {
                fprintf(stderr, "No end frame specified\n");
                return 1;
            }

            if (!svToInt64(argv[arg + 1], opts.endPos)) {
                fprintf(stderr, "Couldn't convert %s to an integer (end)\n", argv[arg + 1]);
                return 1;
            }

            if (opts.endPos < 0) {
                fprintf(stderr, "Negative end frame specified\n");
                return 1;
            }

            arg++;
        } else if (argString == "-o" || argString == "--outputindex") {
            if (argc <= arg + 1) {
                fprintf(stderr, "No output index specified\n");
                return 1;
            }

            if (!svToInt(argv[arg + 1], opts.outputIndex)) {
                fprintf(stderr, "Couldn't convert %s to an integer (index)\n", argv[arg + 1]);
                return 1;
            }

            opts.outputIndexExplicit = true;
            arg++;
        } else if (argString == "-r" || argString == "--requests") {
            if (argc <= arg + 1) {
                fprintf(stderr, "Number of requests not specified\n");
                return 1;
            }

            if (!svToInt(argv[arg + 1], opts.requests)) {
                fprintf(stderr, "Couldn't convert %s to an integer (requests)\n", argv[arg + 1]);
                return 1;
            }

            if (opts.requests < 0) {
                fprintf(stderr, "Negative number of requests specified\n");
                return 1;
            }

            arg++;
        } else if (argString == "-a" || argString == "--arg") {
            if (argc <= arg + 1) {
                fprintf(stderr, "No argument specified\n");
                return 1;
            }

            std::string_view optString = argv[arg + 1];
            size_t equalsPos = optString.find("=");
            if (equalsPos == std::string::npos) {
                fprintf(stderr, "No value specified for argument: %s\n", argv[arg + 1]);
                return 1;
            }

            if (equalsPos == 0) {
                fprintf(stderr, "No name specified for argument: %s\n", argv[arg + 1]);
                return 1;
            }

            opts.scriptArgs[std::string(optString.substr(0, equalsPos))] = optString.substr(equalsPos + 1);

            arg++;
        } else if (argString == "-t" || argString == "--timecodes") {
            if (argc <= arg + 1) {
                fprintf(stderr, "No timecodes file specified\n");
                return 1;
            }

            if (isOptionLike(argv[arg + 1])) {
                fprintf(stderr, "Expected a timecodes file name but got the option %s\n", argv[arg + 1]);
                return 1;
            }

            opts.timecodesFilename = std::filesystem::u8path(argv[arg + 1]);

            arg++;
        } else if (argString == "-j" || argString == "--json") {
            if (argc <= arg + 1) {
                fprintf(stderr, "No JSON file specified\n");
                return 1;
            }

            if (isOptionLike(argv[arg + 1])) {
                fprintf(stderr, "Expected a JSON file name but got the option %s\n", argv[arg + 1]);
                return 1;
            }

            opts.jsonFilename = std::filesystem::u8path(argv[arg + 1]);

            arg++;
        } else if (opts.scriptFilename.empty() && !argString.empty() && argString.substr(0, 1) != "-") {
            opts.scriptFilename = std::filesystem::u8path(argString);
        } else if (opts.outputFilename.empty() && !argString.empty() && (argString == "-" || argString == "--" || (argString.substr(0, 1) != "-"))) {
            opts.outputFilename = std::filesystem::u8path(argString);
        } else {
            fprintf(stderr, "Unknown argument: %s\n", argv[arg]);
            return 1;
        }
    }

    // Print help if no options provided
    if (argc <= 1)
        opts.mode = VSPipeMode::PrintHelp;

    if ((opts.mode == VSPipeMode::Output || opts.mode == VSPipeMode::PrintInfo || opts.mode == VSPipeMode::PrintSimpleGraph || opts.mode == VSPipeMode::PrintFullGraph) && opts.scriptFilename.empty()) {
        fprintf(stderr, "No script file specified\n");
        return 1;
    } else if (opts.mode == VSPipeMode::Output && opts.outputFilename.empty()) {
        fprintf(stderr, "No output file specified\n");
        return 1;
    }

    return 0;
}

#ifdef VS_TARGET_OS_WINDOWS
static std::string utf16_to_utf8(const std::wstring &wstr) {
    int required_size = WideCharToMultiByte(CP_UTF8, 0, wstr.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string buffer;
    buffer.resize(required_size - 1);
    WideCharToMultiByte(CP_UTF8, 0, wstr.c_str(), static_cast<int>(wstr.size()), &buffer[0], required_size, nullptr, nullptr);
    return buffer;
}

static int main8(int argc, char **argv);

int wmain(int argc, wchar_t **argv) {
    std::vector<std::string> argv8storage;
    std::vector<char *> argv8;
    for (int i = 0; i < argc; i++)
        argv8storage.push_back(utf16_to_utf8(argv[i]));
    for (int i = 0; i < argc; i++)
        argv8.push_back(const_cast<char *>(argv8storage[i].c_str()));
    return main8(argc, argv8.data());
}

static int main8(int argc, char **argv) {
    if (GetConsoleOutputCP() != CP_UTF8 && !SetConsoleOutputCP(CP_UTF8))
        fprintf(stderr, "Failed to set UTF-8 console codepage, some characters may not be correctly displayed\n");
#else
int main(int argc, char **argv) {
#endif
    const VSSCRIPTAPI *vssapi = getVSScriptAPI(VSSCRIPT_API_VERSION);
    if (!vssapi) {
        fprintf(stderr, "Failed to initialize VSScript. VSScript reported error: %s\n", getVSScriptAPILastError());
        return 1;
    }

    const VSAPI *vsapi = vssapi->getVSAPI(VAPOURSYNTH_API_VERSION);
    if (!vsapi) {
        fprintf(stderr, "Failed to get VapourSynth API pointer\n");
        return 1;
    }

    // Set the signal handler AFTER python initialization because it handles signals even if you tell it not to
#ifdef VS_TARGET_OS_WINDOWS
    if (!SetConsoleCtrlHandler(HandlerRoutine, TRUE))
        fprintf(stderr, "Failed to register signal handler\n");
#else
    struct sigaction sa{};
    sa.sa_handler = HandlerRoutine;
    sigemptyset(&sa.sa_mask);
    if (sigaction(SIGINT, &sa, nullptr) != 0)
        fprintf(stderr, "Failed to register signal handler\n");
#endif

    VSPipeOptions opts{};
    int parseResult = parseOptions(opts, argc, argv);
    if (parseResult)
        return parseResult;

    if (opts.mode == VSPipeMode::PrintVersion) {
        return printVersion(vsapi) ? 0 : 1;
    } else if (opts.mode == VSPipeMode::PrintHelp) {
        printHelp();
        return 0;
    }

    /* The functions the graphs are made with aren't part of the stable API, other versions of the
       core have them elsewhere. Checked before any file is opened, which empties it. */
    const bool printsGraph = opts.mode == VSPipeMode::PrintSimpleGraph || opts.mode == VSPipeMode::PrintFullGraph
        || (opts.mode == VSPipeMode::Output && !opts.filterTimeGraphFilename.empty());
    const int apiVersion = vsapi->getAPIVersion();
    if (printsGraph && apiVersion != VAPOURSYNTH_API_VERSION) {
        fprintf(stderr, "Error: printing graphs needs a core with API %d.%d, the one vspipe was built for, but this one has %d.%d\n",
            VAPOURSYNTH_API_MAJOR, VAPOURSYNTH_API_MINOR, apiVersion >> 16, apiVersion & 0xFFFF);
        return 1;
    }

    OutputFile outFileHolder;

    if (opts.outputFilename.empty() || opts.outputFilename == "-") {
        outFileHolder = OutputFile(stdout, false);
    } else if (opts.outputFilename == "." || opts.outputFilename == "--") {
        // do nothing
#ifdef _WIN32
    } else if (opts.outputFilename.u8string().substr(0, 9) == "\\\\.\\pipe\\") {
        if (opts.outputFilename.u8string().length() <= 9) {
            fprintf(stderr, "Pipe name can't be empty\n");
            return 1;
        }

        HANDLE outFile2 = CreateNamedPipeW(opts.outputFilename.c_str(), PIPE_ACCESS_OUTBOUND, PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_ACCEPT_REMOTE_CLIENTS, PIPE_UNLIMITED_INSTANCES, 1024 * 1024, 0, 0, nullptr);
        if (outFile2 == INVALID_HANDLE_VALUE) {
            fprintf(stderr, "Failed to create pipe \"%s\"\n", opts.outputFilename.u8string().c_str());
            return 1;
        }

        fprintf(stderr, "Waiting for client to connect to named pipe...\n");
        if (ConnectNamedPipe(outFile2, nullptr) ? true : (GetLastError() == ERROR_PIPE_CONNECTED)) {
            fprintf(stderr, "Client connected to named pipe\n");
        } else {
            fprintf(stderr, "Client failed to connect to pipe, error code: %d\n", static_cast<int>(GetLastError()));
            return 1;
        }

        /* Not owned: the pipe is closed through the handle it was created from. */
        outFileHolder = OutputFile(_fdopen(_open_osfhandle(reinterpret_cast<intptr_t>(outFile2), 0), "wb"), false);
#endif
    } else {
        FILE *opened = OpenFile(opts.outputFilename);
        if (!opened) {
            fprintf(stderr, "Failed to open output for writing\n");
            return 1;
        }
        outFileHolder = OutputFile(opened, true);
    }

    FILE *outFile = outFileHolder.get();

    OutputFile timecodesHolder;
    if (opts.mode == VSPipeMode::Output && !opts.timecodesFilename.empty()) {
        FILE *opened = OpenFile(opts.timecodesFilename);
        if (!opened) {
            fprintf(stderr, "Failed to open timecodes file for writing\n");
            return 1;
        }
        timecodesHolder = OutputFile(opened, true);
    }
    FILE *timecodesFile = timecodesHolder.get();

    OutputFile jsonHolder;
    if (opts.mode == VSPipeMode::Output && !opts.jsonFilename.empty()) {
        FILE *opened = OpenFile(opts.jsonFilename);
        if (!opened) {
            fprintf(stderr, "Failed to open JSON file for writing\n");
            return 1;
        }
        jsonHolder = OutputFile(opened, true);
    }
    FILE *jsonFile = jsonHolder.get();

    OutputFile filterTimeGraphHolder;
    if (opts.mode == VSPipeMode::Output && !opts.filterTimeGraphFilename.empty()) {
        FILE *opened = OpenFile(opts.filterTimeGraphFilename);
        if (!opened) {
            fprintf(stderr, "Failed to open filter time graph file for writing\n");
            return 1;
        }
        filterTimeGraphHolder = OutputFile(opened, true);
    }
    FILE *filterTimeGraphFile = filterTimeGraphHolder.get();

    vsapi = vssapi->getVSAPI(VAPOURSYNTH_API_VERSION);
    if (!vsapi) {
        fprintf(stderr, "Failed to get VapourSynth API pointer\n");
        return 1;
    }

    std::chrono::time_point<std::chrono::steady_clock> scriptEvaluationStart = std::chrono::steady_clock::now();

    int creationFlags = 0;
    if (opts.frameRefDebug)
        creationFlags |= ccfEnableFrameRefDebug;
    if (printsGraph)
        creationFlags |= ccfEnableGraphInspection;
    VSCore *core = vsapi->createCore(creationFlags);
    vsapi->addLogHandler(logMessageHandler, nullptr, nullptr, core);
    vsapi->setCoreNodeTiming(core, opts.printFilterTime || filterTimeGraphFile);
    ScriptHandle scriptHolder = wrapScript(vssapi->createScript(core), vssapi);
    VSScript *se = scriptHolder.get();
    if (!se) {
        fprintf(stderr, "Failed to create the script environment\n");
        return 1;
    }
    vssapi->evalSetWorkingDir(se, 1);
    if (!opts.scriptArgs.empty()) {
        VSMap *foldedArgs = vsapi->createMap();
        for (const auto &iter : opts.scriptArgs) {
            if (vsapi->mapSetData(foldedArgs, iter.first.c_str(), iter.second.c_str(), static_cast<int>(iter.second.size()), dtUtf8, maAppend) != 0) {
                fprintf(stderr, "Invalid argument name: %s\n", iter.first.c_str());
                vsapi->freeMap(foldedArgs);
                return 1;
            }
        }
        vssapi->setVariables(se, foldedArgs);
        vsapi->freeMap(foldedArgs);
    }
    vssapi->evaluateFile(se, opts.scriptFilename.u8string().c_str());

    if (vssapi->getError(se)) {
        int code = vssapi->getExitCode(se);
        if (code == 0) code = 1;
        fprintf(stderr, "Script evaluation failed:\n%s\n", vssapi->getError(se));
        return code;
    }

    std::chrono::duration<double> scriptEvaluationTime = std::chrono::steady_clock::now() - scriptEvaluationStart;
    if (opts.printProgress)
        fprintf(stderr, "Script evaluation done in %.2f seconds\n", scriptEvaluationTime.count());

    if (opts.mode == VSPipeMode::PrintInfo) {
        int numOutputs = vssapi->getAvailableOutputNodes(se, 0, nullptr);
        std::vector<int> setIdx;
        setIdx.resize(numOutputs);
        vssapi->getAvailableOutputNodes(se, numOutputs, setIdx.data());
        bool first = true;
        for (const auto &iter : setIdx) {
            VSNode *mainNode = vssapi->getOutputNode(se, iter);
            assert(mainNode);

            if (!first && outFile)
                fprintf(outFile, "\n");
            first = false;

            if (vsapi->getNodeType(mainNode) == mtVideo) {
                VSNode *alphaNode = vssapi->getOutputAlphaNode(se, iter);
                const VSVideoInfo *vi = vsapi->getVideoInfo(mainNode);

                if (outFile) {
                    fprintf(outFile, "Output Index: %d\n", iter);
                    fprintf(outFile, "Type: Video\n");

                    if (vi->width && vi->height) {
                        fprintf(outFile, "Width: %d\n", vi->width);
                        fprintf(outFile, "Height: %d\n", vi->height);
                    } else {
                        fprintf(outFile, "Width: Variable\n");
                        fprintf(outFile, "Height: Variable\n");
                    }
                    fprintf(outFile, "Frames: %d\n", vi->numFrames);
                    if (vi->fpsNum && vi->fpsDen)
                        fprintf(outFile, "FPS: %" PRId64 "/%" PRId64 " (%.3f fps)\n", vi->fpsNum, vi->fpsDen, vi->fpsNum / static_cast<double>(vi->fpsDen));
                    else
                        fprintf(outFile, "FPS: Variable\n");

                    if (vi->format.colorFamily != cfUndefined) {
                        char nameBuffer[32];
                        vsapi->getVideoFormatName(&vi->format, nameBuffer);
                        fprintf(outFile, "Format Name: %s\n", nameBuffer);
                        fprintf(outFile, "Color Family: %s\n", colorFamilyToString(vi->format.colorFamily));
                        fprintf(outFile, "Alpha: %s\n", alphaNode ? "Yes" : "No");
                        fprintf(outFile, "Sample Type: %s\n", (vi->format.sampleType == stInteger) ? "Integer" : "Float");
                        fprintf(outFile, "Bits: %d\n", vi->format.bitsPerSample);
                        fprintf(outFile, "SubSampling W: %d\n", vi->format.subSamplingW);
                        fprintf(outFile, "SubSampling H: %d\n", vi->format.subSamplingH);
                    } else {
                        fprintf(outFile, "Format Name: Variable\n");
                    }
                }

                vsapi->freeNode(alphaNode);
            } else {
                if (outFile) {
                    fprintf(outFile, "Output Index: %d\n", iter);
                    fprintf(outFile, "Type: Audio\n");

                    const VSAudioInfo *ai = vsapi->getAudioInfo(mainNode);

                    char nameBuffer[32];
                    vsapi->getAudioFormatName(&ai->format, nameBuffer);
                    fprintf(outFile, "Samples: %" PRId64 "\n", ai->numSamples);
                    fprintf(outFile, "Sample Rate: %d\n", ai->sampleRate);
                    fprintf(outFile, "Format Name: %s\n", nameBuffer);
                    fprintf(outFile, "Sample Type: %s\n", (ai->format.sampleType == stInteger) ? "Integer" : "Float");
                    fprintf(outFile, "Bits: %d\n", ai->format.bitsPerSample);
                    fprintf(outFile, "Channels: %d\n", ai->format.numChannels);
                    fprintf(outFile, "Layout: %s\n", channelMaskToName(ai->format.channelLayout).c_str());
                }
            }

            vsapi->freeNode(mainNode);
        }
        return finishOutput(outFile, outFileHolder, "output") ? 0 : 1;
    }

    /* Matroska output without a named index takes every output the script set, so assuming index
       zero would be wrong on both counts: a lone output living at some other index is the single
       track wanted, and with several outputs no one node is wanted at all. */
    bool matroskaAllTracks = false;
    if (opts.mode == VSPipeMode::Output && opts.outputHeaders == VSPipeHeaders::MATROSKA && !opts.outputIndexExplicit) {
        int numOutputs = vssapi->getAvailableOutputNodes(se, 0, nullptr);
        if (numOutputs == 1)
            vssapi->getAvailableOutputNodes(se, 1, &opts.outputIndex);
        else
            matroskaAllTracks = true;
    }

    /* The holders own these for the rest of the function, the bare pointers alongside them are
       what everything below reads. They are refreshed together wherever the node is replaced. */
    NodeHandle nodeHolder;
    NodeHandle alphaHolder;
    VSNode *node = nullptr;
    VSNode *alphaNode = nullptr;
    if (!matroskaAllTracks) {
        nodeHolder = wrapNode(vssapi->getOutputNodeEx(se, opts.outputIndex, outputNodeFlags(outFile)), vsapi);
        node = nodeHolder.get();
        if (!node) {
            fprintf(stderr, "Failed to retrieve output node. Invalid index specified?\n");
            return 1;
        }

        alphaHolder = wrapNode(vssapi->getOutputAlphaNodeEx(se, opts.outputIndex, outputNodeFlags(outFile)), vsapi);
        alphaNode = alphaHolder.get();

        // disable cache since no frame is ever requested twice
        vsapi->setCacheMode(node, cmForceDisable);
        if (alphaNode)
            vsapi->setCacheMode(alphaNode, cmForceDisable);
    }

    bool success = true;

    if (opts.mode == VSPipeMode::PrintSimpleGraph || opts.mode == VSPipeMode::PrintFullGraph) {
        std::string graph = printNodeGraph(opts.mode == VSPipeMode::PrintSimpleGraph ? NodePrintMode::Simple : NodePrintMode::Full, node, alphaNode, 0, vsapi);
        if (outFile && fprintf(outFile, "%s\n", graph.c_str()) < 0)
            success = false;
        if (!finishOutput(outFile, outFileHolder, "output"))
            success = false;
    } else {
#ifdef VS_TARGET_OS_WINDOWS
        if (outFile == stdout) {
            if (_setmode(_fileno(stdout), _O_BINARY) == -1)
                fprintf(stderr, "Failed to set stdout to binary mode\n");
        }
#endif

        /* A range makes no sense across several tracks at once: the same frame numbers mean
           different amounts of time to a video and an audio track. Writing a single track is what
           makes it meaningful again, whether because one was selected or because the script only
           set one, and that case runs through the ordinary trim below and reuses its node. */
        bool matroskaSingleTrack = opts.outputHeaders == VSPipeHeaders::MATROSKA && !matroskaAllTracks;

        /* Every file and handle the mux used is released by its holder on the way out, so the
           only thing left to decide here is the status. */
        auto matroskaExit = [&](bool muxFailed) -> int {
            bool written = finishOutput(outFile, outFileHolder, "output");
            written = finishOutput(timecodesFile, timecodesHolder, "timecodes file") && written;
            written = finishOutput(jsonFile, jsonHolder, "json file") && written;
            written = finishOutput(filterTimeGraphFile, filterTimeGraphHolder, "filter time graph") && written;
            return (muxFailed || !written) ? 1 : 0;
        };

        if (matroskaAllTracks) {
            if (opts.startPos != 0 || opts.endPos != -1) {
                fprintf(stderr, "Error: --start and --end can only be used with mkv output when a single track is written, select one with --outputindex\n");
                return 1;
            }

            /* The per filter times are reported by walking the graph from one node, so they get
               the same single track rule as the range options. */
            if (opts.printFilterTime || filterTimeGraphFile) {
                fprintf(stderr, "Error: --filter-time and --filter-time-graph can only be used with mkv output when a single track is written, select one with --outputindex\n");
                return 1;
            }

            return matroskaExit(outputMatroska(opts, outFile, timecodesFile, jsonFile, se, vsapi, vssapi, nullptr, nullptr));
        }

        int nodeType = vsapi->getNodeType(node);

        if (nodeType == mtAudio && (timecodesFile || jsonFile)) {
            fprintf(stderr, "Error: --timecodes and --json can only be used with video output\n");
            return 1;
        }

        if (opts.startPos != 0 || opts.endPos != -1) {
            MapHandle args = wrapMap(vsapi->createMap(), vsapi);
            vsapi->mapSetNode(args.get(), "clip", node, maAppend);
            if (opts.startPos != 0)
                vsapi->mapSetInt(args.get(), "first", opts.startPos, maAppend);
            if (opts.endPos > -1)
                vsapi->mapSetInt(args.get(), "last", opts.endPos, maAppend);

            VSPlugin *stdPlugin = vsapi->getPluginByID(VSH_STD_PLUGIN_ID, vssapi->getCore(se));
            MapHandle result = wrapMap(vsapi->invoke(stdPlugin, (nodeType == mtVideo) ? "Trim" : "AudioTrim", args.get()), vsapi);

            MapHandle alphaResult;
            if (alphaNode) {
                vsapi->mapSetNode(args.get(), "clip", alphaNode, maReplace);
                alphaResult = wrapMap(vsapi->invoke(stdPlugin, "Trim", args.get()), vsapi);
            }

            args.reset();

            /* Whichever map carries the error is one of the two already held, not a third, so it
               is only read here and released with the rest when they go out of scope. */
            const char *trimError = vsapi->mapGetError(result.get());
            if (!trimError && alphaResult)
                trimError = vsapi->mapGetError(alphaResult.get());

            if (trimError) {
                fprintf(stderr, "%s\n", trimError);
                return 1;
            }

            nodeHolder = wrapNode(vsapi->mapGetNode(result.get(), "clip", 0, nullptr), vsapi);
            node = nodeHolder.get();
            if (alphaResult) {
                alphaHolder = wrapNode(vsapi->mapGetNode(alphaResult.get(), "clip", 0, nullptr), vsapi);
                alphaNode = alphaHolder.get();
            }
        }

        /* The single track case, now holding whatever the trim above produced. */
        if (matroskaSingleTrack) {
            /* The mux owns and frees the nodes it is handed, so the timing report holds its own
               references to walk the graph with afterwards. Timing collection itself was switched
               on with the core earlier, all that happens here is reading the result out. An alpha
               the format has no layout for isn't written, so there is nothing to report for it. */
            const bool timed = opts.printFilterTime || filterTimeGraphFile;
            uint32_t fourCC;
            const bool writesAlpha = alphaNode && MatroskaWriter::getVideoFourCC(vsapi->getVideoInfo(node)->format, true, fourCC);
            NodeHandle timingNode = wrapNode(timed ? vsapi->addNodeRef(node) : nullptr, vsapi);
            NodeHandle timingAlpha = wrapNode(timed && writesAlpha ? vsapi->addNodeRef(alphaNode) : nullptr, vsapi);

            auto muxStartTime = std::chrono::steady_clock::now();
            /* Released to the mux, which frees them itself once it is done with them. */
            bool muxFailed = outputMatroska(opts, outFile, timecodesFile, jsonFile, se, vsapi, vssapi, nodeHolder.release(), alphaHolder.release());
            std::chrono::duration<double> muxElapsed = std::chrono::steady_clock::now() - muxStartTime;

            if (opts.printFilterTime)
                fprintf(stderr, "%s", printNodeTimes(timingNode.get(), timingAlpha.get(), muxElapsed.count(), vsapi->getFreedNodeProcessingTime(core, 0), vsapi).c_str());
            bool graphFailed = false;
            if (filterTimeGraphFile) {
                std::string graph = printNodeGraph(NodePrintMode::FullWithTimes, timingNode.get(), timingAlpha.get(), muxElapsed.count(), vsapi);
                graphFailed = fprintf(filterTimeGraphFile, "%s", graph.c_str()) < 0;
            }

            return matroskaExit(muxFailed || graphFailed);
        }

        std::unique_ptr<VSPipeOutputData> data(new VSPipeOutputData());

        data->vsapi = vsapi;
        data->outputHeaders = opts.outputHeaders;
        data->printProgress = opts.printProgress;
        data->node = node;
        data->alphaNode = alphaNode;
        data->outFile = outFile;
        data->timecodesFile = timecodesFile;
        data->jsonFile = jsonFile;
        
        if (nodeType == mtVideo) {

            const VSVideoInfo *vi = vsapi->getVideoInfo(node);

            if (!isConstantVideoFormat(vi)) {
                fprintf(stderr, "Cannot output clips with varying dimensions\n");
                return 1;
            }

            data->totalFrames = vi->numFrames;

            success = initializeVideoOutput(data.get());
            if (success) {
                data->lastFPSReportTime = std::chrono::steady_clock::now();
                success = !outputNode(opts, data.get(), vssapi->getCore(se));
            }
            if (success)
                success = finalizeVideoOutput(data.get());
            
        } else if (nodeType == mtAudio) {

            const VSAudioInfo *ai = vsapi->getAudioInfo(node);

            data->totalFrames = ai->numFrames;
            data->totalSamples = ai->numSamples;

            success = initializeAudioOutput(data.get());
            if (success)                
                success = !outputNode(opts, data.get(), vssapi->getCore(se));
        }

        if (!finishOutput(outFile, outFileHolder, "output"))
            success = false;
        if (!finishOutput(timecodesFile, timecodesHolder, "timecodes file"))
            success = false;
        if (!finishOutput(jsonFile, jsonHolder, "json file"))
            success = false;

        std::chrono::duration<double> elapsedSeconds = std::chrono::steady_clock::now() - data->startTime;
        const int writtenFrames = data->outputFrames;
        if (opts.mode == VSPipeMode::Output) {
            if (vsapi->getNodeType(node) == mtVideo)
                fprintf(stderr, "Output %d frames in %.2f seconds (%.2f fps)\n", writtenFrames, elapsedSeconds.count(), writtenFrames / elapsedSeconds.count());
            else
                fprintf(stderr, "Output %" PRId64 " samples in %.2f seconds (%.2f sps)\n",
                    std::min(static_cast<int64_t>(writtenFrames) * VS_AUDIO_FRAME_SAMPLES, data->totalSamples),
                    elapsedSeconds.count(), (writtenFrames / elapsedSeconds.count()) * VS_AUDIO_FRAME_SAMPLES);
        }

        if (opts.printFilterTime)
            fprintf(stderr, "%s", printNodeTimes(node, alphaNode, elapsedSeconds.count(), vsapi->getFreedNodeProcessingTime(core, 0), vsapi).c_str());
        if (filterTimeGraphFile) {
            std::string graph = printNodeGraph(NodePrintMode::FullWithTimes, node, alphaNode, elapsedSeconds.count(), vsapi);
            if (fprintf(filterTimeGraphFile, "%s", graph.c_str()) < 0)
                success = false;
        }
    }

    if (!finishOutput(filterTimeGraphFile, filterTimeGraphHolder, "filter time graph"))
        success = false;

    return success ? 0 : 1;
}
