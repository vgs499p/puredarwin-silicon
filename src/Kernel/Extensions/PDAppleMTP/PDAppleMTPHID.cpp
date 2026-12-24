// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
#include "PDAppleMTPHID.h"

OSDefineMetaClassAndStructors(PDAppleMTPHID, IOHIDDevice);

static const UInt32 kMaxReport = 1024;
static const UInt32 kLocationBase = 0x4d545000; /* "MTP\0" */

PDAppleMTPHID *
PDAppleMTPHID::withInterface(UInt8 index, const char *name, const UInt8 *descriptor, UInt32 length,
                             UInt16 vendor, UInt16 product, UInt16 version, const char *serial)
{
    PDAppleMTPHID *hid = OSTypeAlloc(PDAppleMTPHID);

    if (hid == NULL || !hid->init()) {
        OSSafeReleaseNULL(hid);
        return NULL;
    }
    hid->fIndex = index;
    hid->fVendor = vendor;
    hid->fProduct = product;
    hid->fVersion = version;
    strlcpy(hid->fName, name, sizeof(hid->fName));
    strlcpy(hid->fSerial, serial != NULL ? serial : "", sizeof(hid->fSerial));
    hid->fDescriptor = OSData::withBytes(descriptor, length);
    hid->fReport = IOBufferMemoryDescriptor::withCapacity(kMaxReport, kIODirectionNone);
    if (hid->fDescriptor == NULL || hid->fReport == NULL) {
        OSSafeReleaseNULL(hid);
    }
    return hid;
}

void
PDAppleMTPHID::free(void)
{
    OSSafeReleaseNULL(fDescriptor);
    OSSafeReleaseNULL(fReport);
    IOHIDDevice::free();
}

bool
PDAppleMTPHID::handleStart(IOService *provider)
{
    if (!IOHIDDevice::handleStart(provider)) {
        return false;
    }
    setProperty("HIDDefaultBehavior", kOSBooleanTrue);
    return true;
}

void
PDAppleMTPHID::input(const UInt8 *report, UInt32 length)
{
    if (length == 0 || length > kMaxReport) {
        return;
    }
    memcpy(fReport->getBytesNoCopy(), report, length);
    fReport->setLength(length);
    handleReport(fReport, kIOHIDReportTypeInput);
}

/* the lights of the lock keys. The MTP's own thread sends it, since only that one may talk to the MTP */
IOReturn
PDAppleMTPHID::setReport(IOMemoryDescriptor *report, IOHIDReportType type, IOOptionBits options)
{
    UInt8 bytes[kMaxOutput];
    UInt32 length = report != NULL ? (UInt32)report->getLength() : 0;
    UInt64 packed = length;

    if (type != kIOHIDReportTypeOutput || length < 2 || length > kMaxOutput) {
        return kIOReturnUnsupported;
    }
    if (report->readBytes(0, bytes, length) != length || bytes[0] != (options & 0xff)) {
        return kIOReturnBadArgument;
    }
    for (UInt32 i = 0; i < length; i++) {
        packed |= (UInt64)bytes[i] << (8 * (i + 1));
    }
    /* the newest state is the one that counts */
    __atomic_store_n(&fOutput, packed, __ATOMIC_RELEASE);
    return kIOReturnSuccess;
}

UInt32
PDAppleMTPHID::takeOutput(UInt8 report[kMaxOutput])
{
    UInt64 packed = __atomic_exchange_n(&fOutput, 0, __ATOMIC_ACQUIRE);

    for (UInt32 i = 0; i < kMaxOutput; i++) {
        report[i] = (UInt8)(packed >> (8 * (i + 1)));
    }
    return (UInt32)(packed & 0xff);
}

IOReturn
PDAppleMTPHID::newReportDescriptor(IOMemoryDescriptor **descriptor) const
{
    *descriptor = IOBufferMemoryDescriptor::withBytes(fDescriptor->getBytesNoCopy(), fDescriptor->getLength(),
                                                      kIODirectionNone);
    return *descriptor != NULL ? kIOReturnSuccess : kIOReturnNoMemory;
}

OSString *
PDAppleMTPHID::newTransportString() const
{
    return OSString::withCString("DockChannel");
}

OSString *
PDAppleMTPHID::newManufacturerString() const
{
    return OSString::withCString("Apple Inc.");
}

OSString *
PDAppleMTPHID::newProductString() const
{
    char name[64];

    snprintf(name, sizeof(name), "Apple Internal %s", fName);
    return OSString::withCString(name);
}

OSString *
PDAppleMTPHID::newSerialNumberString() const
{
    return OSString::withCString(fSerial);
}

OSNumber *
PDAppleMTPHID::newVendorIDNumber() const
{
    return OSNumber::withNumber(fVendor, 32);
}

OSNumber *
PDAppleMTPHID::newProductIDNumber() const
{
    return OSNumber::withNumber(fProduct, 32);
}

OSNumber *
PDAppleMTPHID::newVersionNumber() const
{
    return OSNumber::withNumber(fVersion, 32);
}

OSNumber *
PDAppleMTPHID::newCountryCodeNumber() const
{
    return OSNumber::withNumber(0ULL, 32);
}

OSNumber *
PDAppleMTPHID::newLocationIDNumber() const
{
    return OSNumber::withNumber(kLocationBase | fIndex, 32);
}
