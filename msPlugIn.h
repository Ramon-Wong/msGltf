// SPDX-License-Identifier: MIT
// msPlugIn.h - minimal, MinGW-compatible declaration of MilkShape's plugin base class.
// vtable layout must match the MSVC-built host:
//   slot 0: destructor (stand-in), slot 1: GetType, slot 2: GetTitle, slot 3: Execute
#ifndef MSPLUGIN_H
#define MSPLUGIN_H

#define MS_THISCALL __attribute__((thiscall))

struct msModel;

class cMsPlugIn {
public:
    enum {
        eTypeImport = 1,
        eTypeExport = 2,
        eTypeTool   = 3
    };

    // Stand-in for MSVC's scalar deleting destructor. bit0 = also free memory.
    virtual void*       MS_THISCALL DtorSlot(unsigned int flags) = 0;
    virtual int         MS_THISCALL GetType() = 0;
    virtual const char* MS_THISCALL GetTitle() = 0;
    virtual int         MS_THISCALL Execute(msModel* pModel) = 0;
};

#endif
