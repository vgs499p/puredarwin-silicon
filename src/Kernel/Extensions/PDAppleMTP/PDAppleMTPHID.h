// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * One HID interface of the M4 MacBook Air's multi-touch processor (the
 * internal keyboard), published as an IOHIDDevice with the descriptor the
 * MTP sends at init, so IOHIDFamily parses its reports.
 */
#ifndef PD_APPLE_MTP_HID_H
#define PD_APPLE_MTP_HID_H

#include <IOKit/IOBufferMemoryDescriptor.h>

#include "IOHIDDevice.h"

class PDAppleMTPHID : public IOHIDDevice {
    OSDeclareDefaultStructors(PDAppleMTPHID);

public:
    static PDAppleMTPHID *withInterface(UInt8 index, const char *name, const UInt8 *descriptor, UInt32 length,
                                        UInt16 vendor, UInt16 product, UInt16 version, const char *serial);
    void input(const UInt8 *report, UInt32 length);

    virtual bool handleStart(IOService *provider) APPLE_KEXT_OVERRIDE;
    virtual void free(void) APPLE_KEXT_OVERRIDE;
    virtual IOReturn newReportDescriptor(IOMemoryDescriptor **descriptor) const APPLE_KEXT_OVERRIDE;
    virtual OSString *newTransportString() const APPLE_KEXT_OVERRIDE;
    virtual OSString *newManufacturerString() const APPLE_KEXT_OVERRIDE;
    virtual OSString *newProductString() const APPLE_KEXT_OVERRIDE;
    virtual OSString *newSerialNumberString() const APPLE_KEXT_OVERRIDE;
    virtual OSNumber *newVendorIDNumber() const APPLE_KEXT_OVERRIDE;
    virtual OSNumber *newProductIDNumber() const APPLE_KEXT_OVERRIDE;
    virtual OSNumber *newVersionNumber() const APPLE_KEXT_OVERRIDE;
    virtual OSNumber *newCountryCodeNumber() const APPLE_KEXT_OVERRIDE;
    virtual OSNumber *newLocationIDNumber() const APPLE_KEXT_OVERRIDE;

private:
    UInt8 fIndex;
    UInt16 fVendor;
    UInt16 fProduct;
    UInt16 fVersion;
    char fName[32];
    char fSerial[64];
    OSData *fDescriptor;
    IOBufferMemoryDescriptor *fReport;
};

#endif
