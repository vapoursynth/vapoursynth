/*
* Copyright (c) 2013-2020 Fredrik Mellbin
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

#ifndef VSSCRIPT4_H
#define VSSCRIPT4_H

#include "VapourSynth4.h"

/* Note that the base version of the API is 4.1 due to that change happening very soon after the API4 release */
#define VSSCRIPT_API_MAJOR 4
/* The newest minor version this header describes. */
#define VSSCRIPT_API_LATEST_MINOR 4

/* The minor version of the API to build against, chosen like VapourSynth4.h's: define
   VSSCRIPT_USE_API_MINOR to it before including this header, 3 for API 4.3, or
   VSSCRIPT_USE_LATEST_API for the newest. Without either it is 1. VSSCRIPT_USE_API_42 to
   VSSCRIPT_USE_API_44 are the older way to say 2 to 4; later versions have no such macro. */
#if defined(VSSCRIPT_USE_API_MINOR)
#if defined(VSSCRIPT_USE_LATEST_API) || defined(VSSCRIPT_USE_API_42) || defined(VSSCRIPT_USE_API_43) || defined(VSSCRIPT_USE_API_44)
#error "Define VSSCRIPT_USE_API_MINOR or one of VSSCRIPT_USE_LATEST_API and VSSCRIPT_USE_API_42 to VSSCRIPT_USE_API_44, not both"
#endif
#define VSSCRIPT_API_MINOR VSSCRIPT_USE_API_MINOR
#elif defined(VSSCRIPT_USE_LATEST_API)
#define VSSCRIPT_API_MINOR VSSCRIPT_API_LATEST_MINOR
#elif defined(VSSCRIPT_USE_API_44)
#define VSSCRIPT_API_MINOR 4
#elif defined(VSSCRIPT_USE_API_43)
#define VSSCRIPT_API_MINOR 3
#elif defined(VSSCRIPT_USE_API_42)
#define VSSCRIPT_API_MINOR 2
#else
#define VSSCRIPT_API_MINOR 1
#endif

#if VSSCRIPT_API_MINOR < 1 || VSSCRIPT_API_MINOR > VSSCRIPT_API_LATEST_MINOR
#error "VSSCRIPT_USE_API_MINOR is the minor version alone, 3 for API 4.3, from 1 and at most VSSCRIPT_API_LATEST_MINOR"
#endif

#define VSSCRIPT_API_VERSION VS_MAKE_VERSION(VSSCRIPT_API_MAJOR, VSSCRIPT_API_MINOR)

typedef struct VSScript VSScript;
typedef struct VSSCRIPTAPI VSSCRIPTAPI;

#if VSSCRIPT_API_MINOR >= 4
typedef enum VSScriptGetFlags {
    sgfAllowGPUResident = 1 /* return nodes and frames with the residency the script gave them */
} VSScriptGetFlags;
#endif

struct VSSCRIPTAPI {
    /* Returns the highest supported VSSCRIPT_API_VERSION */
    int (VS_CC *getAPIVersion)(void) VS_NOEXCEPT;

    /* Convenience function for retrieving a VSAPI pointer without having to use the VapourSynth library. Always pass VAPOURSYNTH_API_VERSION */
    const VSAPI *(VS_CC *getVSAPI)(int version) VS_NOEXCEPT;

    /* 
    * Providing a pre-created core is useful for setting core creation flags, log callbacks, preload specific plugins and many other things.
    * You must create a VSScript object before evaluating a script. Always takes ownership of the core even on failure. Returns NULL on failure.
    * Pass NULL to have a core automatically created with the default options.
    */
    VSScript *(VS_CC *createScript)(VSCore *core) VS_NOEXCEPT;

    /* The core is valid as long as the environment exists, return NULL on error */
    VSCore *(VS_CC *getCore)(VSScript *handle) VS_NOEXCEPT;

    /*
    * Evaluates a script passed in the buffer argument. The scriptFilename is only used for display purposes. in Python
    * it means that the main module won't be unnamed in error messages.
    * 
    * Returns 0 on success.
    * 
    * Note that calling any function other than getError(), getExitCode() and freeScript() on a VSScript object in the
    * error state will result in undefined behavior.
    */
    int (VS_CC *evaluateBuffer)(VSScript *handle, const char *buffer, const char *scriptFilename) VS_NOEXCEPT;

    /* Convenience version of the above function that loads the script from scriptFilename and passes as the buffer to evaluateBuffer */
    int (VS_CC *evaluateFile)(VSScript *handle, const char *scriptFilename) VS_NOEXCEPT;

    /* Returns NULL on success, otherwise an error message */
    const char *(VS_CC *getError)(VSScript *handle) VS_NOEXCEPT;

    /* Returns the script's reported exit code */
    int (VS_CC *getExitCode)(VSScript *handle) VS_NOEXCEPT;

    /*
    * Fetches a variable of any VSMap storable type set in a script. It is stored in the key with the same name in dst. Returns 0 on success.
    * Behaves like getVariableEx with flags 0: GPU resident nodes come back GPUDownload wrapped and a variable holding a GPU resident frame fails.
    */
    int (VS_CC *getVariable)(VSScript *handle, const char *name, VSMap *dst) VS_NOEXCEPT;

    /* Sets all keys in the provided VSMap as variables in the script. Returns 0 on success. */
    int (VS_CC *setVariables)(VSScript *handle, const VSMap *vars) VS_NOEXCEPT;

    /*
    * The returned nodes must be freed using freeNode() before calling freeScript() since they may depend on data in the VSScript
    * environment. Returns NULL if no node was set as output in the script. Index 0 is used by default in scripts and other
    * values are rarely used.
    * Behaves like the Ex variants with flags 0: a GPU resident output comes back with a GPUDownload automatically
    * inserted, so the frames these nodes produce are always CPU readable.
    */
    VSNode *(VS_CC *getOutputNode)(VSScript *handle, int index) VS_NOEXCEPT;
    VSNode *(VS_CC *getOutputAlphaNode)(VSScript *handle, int index) VS_NOEXCEPT;
    int (VS_CC *getAltOutputMode)(VSScript *handle, int index) VS_NOEXCEPT;

    void (VS_CC *freeScript)(VSScript *handle) VS_NOEXCEPT;

    /*
    * Set whether or not the working directory is temporarily changed to the same
    * location as the script file when evaluateFile is called. Off by default.
    */
    void (VS_CC *evalSetWorkingDir)(VSScript *handle, int setCWD) VS_NOEXCEPT;

#if VSSCRIPT_API_MINOR >= 2
    /*
    * Write a list of set output index values to dst but at most size values.
    * Always returns the total number of available output index values.
    */
    int (VS_CC *getAvailableOutputNodes)(VSScript *handle, int size, int *dst) VS_NOEXCEPT;
#endif

#if VSSCRIPT_API_MINOR >= 4
    /*
    * The Ex variants take additional VSScriptGetFlags. These flags control whether
    * GPU resident nodes and frames are returned or if they are automatically downloaded
    * or silently rejected respectively.
    */
    VSNode *(VS_CC *getOutputNodeEx)(VSScript *handle, int index, int flags) VS_NOEXCEPT;
    VSNode *(VS_CC *getOutputAlphaNodeEx)(VSScript *handle, int index, int flags) VS_NOEXCEPT;
    int (VS_CC *getAvailableOutputNodesEx)(VSScript *handle, int size, int *dst, int flags) VS_NOEXCEPT;
    int (VS_CC *getVariableEx)(VSScript *handle, const char *name, VSMap *dst, int flags) VS_NOEXCEPT;
#endif
};

VS_API(const VSSCRIPTAPI *) getVSScriptAPI(int version) VS_NOEXCEPT;

/*
* Returns why getVSScriptAPI() returned NULL, or NULL if it never has. A failure to initialize (Python or the vapoursynth
* module could not be found or loaded, or the module is older than this library) is reported in preference to an unsupported
* version, and is permanent for the process since initialization is only attempted once. The string belongs to the library
* and stays valid.
*/
#if VSSCRIPT_API_MINOR >= 3
VS_API(const char *) getVSScriptAPILastError() VS_NOEXCEPT;
#endif

#endif /* VSSCRIPT4_H */
