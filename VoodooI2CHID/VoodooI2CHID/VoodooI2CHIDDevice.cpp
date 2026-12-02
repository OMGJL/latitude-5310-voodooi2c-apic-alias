//
//  VoodooI2CHIDDevice.cpp
//  VoodooI2CHID
//
//  Created by Alexandre on 25/08/2017.
//  Copyright © 2017 Alexandre Daoud. All rights reserved.
//

#include <IOKit/hid/IOHIDDevice.h>
#include <kern/locks.h>
#include "VoodooI2CHIDDevice.hpp"
#include "../../../VoodooI2C/VoodooI2C/VoodooI2CDevice/VoodooI2CDeviceNub.hpp"

#define super IOHIDDevice
OSDefineMetaClassAndStructors(VoodooI2CHIDDevice, IOHIDDevice);

extern volatile AbsoluteTime last_multi_touch_event;

bool VoodooI2CHIDDevice::init(OSDictionary* properties) {
    if (!super::init(properties))
        return false;
    awake = true;
    bool temp = false;
    reset_event = &temp;
    memset(&hid_descriptor, 0, sizeof(VoodooI2CHIDDeviceHIDDescriptor));
    acpi_device = NULL;
    api = NULL;
    command_gate = NULL;
    interrupt_simulator = NULL;
    interrupt_source = NULL;
    ready_for_input = false;

    client_lock = IOLockAlloc();

    clients = OSArray::withCapacity(1);

    if (!client_lock || !clients) {
        OSSafeReleaseNULL(clients);
        return false;
    }

    return true;
}

void VoodooI2CHIDDevice::free() {
    if (client_lock)
        IOLockFree(client_lock);

    super::free();
}

IOReturn VoodooI2CHIDDevice::getHIDDescriptor() {
    VoodooI2CHIDDeviceCommand command;
    command.c.reg = hid_descriptor_register;

    if (api->writeReadI2C(command.data, 2, (UInt8*)&hid_descriptor, (UInt16)sizeof(VoodooI2CHIDDeviceHIDDescriptor)) != kIOReturnSuccess) {
        IOLog("%s::%s Request for HID descriptor failed\n", getName(), name);
        return kIOReturnIOError;
    }

    return parseHIDDescriptor();
}

IOReturn VoodooI2CHIDDevice::parseHIDDescriptor() {
    if (hid_descriptor.bcdVersion != 0x0100) {
        IOLog("%s::%s Incorrect BCD version %d\n", getName(), name, hid_descriptor.bcdVersion);
        return kIOReturnInvalid;
    }

    if (hid_descriptor.wHIDDescLength != sizeof(VoodooI2CHIDDeviceHIDDescriptor)) {
        IOLog("%s::%s Unexpected size of HID descriptor\n", getName(), name);
        return kIOReturnInvalid;
    }

    OSDictionary* property_array = OSDictionary::withCapacity(1);
    if (!property_array)
        return kIOReturnNoMemory;

    setOSDictionaryNumber(property_array, "HIDDescLength",      hid_descriptor.wHIDDescLength);
    setOSDictionaryNumber(property_array, "BCDVersion",         hid_descriptor.bcdVersion);
    setOSDictionaryNumber(property_array, "ReportDescLength",   hid_descriptor.wReportDescLength);
    setOSDictionaryNumber(property_array, "ReportDescRegister", hid_descriptor.wReportDescRegister);
    setOSDictionaryNumber(property_array, "MaxInputLength",     hid_descriptor.wMaxInputLength);
    setOSDictionaryNumber(property_array, "InputRegister",      hid_descriptor.wInputRegister);
    setOSDictionaryNumber(property_array, "MaxOutputLength",    hid_descriptor.wMaxOutputLength);
    setOSDictionaryNumber(property_array, "OutputRegister",     hid_descriptor.wOutputRegister);
    setOSDictionaryNumber(property_array, "CommandRegister",    hid_descriptor.wCommandRegister);
    setOSDictionaryNumber(property_array, "DataRegister",       hid_descriptor.wDataRegister);
    setOSDictionaryNumber(property_array, "VendorID",           hid_descriptor.wVendorID);
    setOSDictionaryNumber(property_array, "ProductID",          hid_descriptor.wProductID);
    setOSDictionaryNumber(property_array, "VersionID",          hid_descriptor.wVersionID);

    setProperty("HIDDescriptor", property_array);

    OSSafeReleaseNULL(property_array);

    return kIOReturnSuccess;
}

IOReturn VoodooI2CHIDDevice::getHIDDescriptorAddress() {
    IOReturn ret;
    OSObject *obj = nullptr;

    ret = api->evaluateDSM(I2C_DSM_HIDG, HIDG_DESC_INDEX, &obj);
    if (ret == kIOReturnSuccess) {
        OSNumber *number = OSDynamicCast(OSNumber, obj);
        if (number != nullptr) {
            hid_descriptor_register = number->unsigned16BitValue();
            setProperty("HIDDescriptorAddress", hid_descriptor_register, 16);
        } else {
            IOLog("%s::%s HID descriptor address invalid\n", getName(), name);
            ret = kIOReturnInvalid;
        }
    } else {
        IOLog("%s::%s unable to parse HID descriptor address\n", getName(), name);
        ret = kIOReturnNotFound;
    }
    if (obj) obj->release();
    return ret;
}

void VoodooI2CHIDDevice::getInputReport() {
    IOBufferMemoryDescriptor* buffer;
    IOReturn ret;
    unsigned char* report = (unsigned char *)IOMalloc(hid_descriptor.wMaxInputLength);

    api->readI2C(report, hid_descriptor.wMaxInputLength);

    int return_size = report[0] | report[1] << 8;

    if (!return_size) {
        // IOLog("%s::%s Device sent a 0-length report\n", getName(), name);
        command_gate->commandWakeup(&reset_event);
        goto exit;
    }

    if (!ready_for_input)
        goto exit;

    // A 2-byte report is just the length field with no payload: the device's "nothing to report"
    // packet (HID over I2C spec; Linux i2c-hid drops these too). The Dell ALPS pad sends them between
    // multi-finger frames. Passing a 0-byte report up makes the multitouch driver forward a stale frame.
    if (return_size <= 2)
        goto exit;

    if (return_size > hid_descriptor.wMaxInputLength) {
        // IOLog("%s: Incomplete report %d/%d\n", getName(), hid_descriptor.wMaxInputLength, return_size);
        goto exit;
    }

    buffer = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, 0, return_size);
    buffer->writeBytes(0, report + 2, return_size - 2);

    ret = handleReport(buffer, kIOHIDReportTypeInput);

    if (ret != kIOReturnSuccess)
        IOLog("%s::%s Error handling input report: 0x%.8x\n", getName(), name, ret);

    OSSafeReleaseNULL(buffer);
exit:
    IOFree(report, hid_descriptor.wMaxInputLength);
    return;
}

IOReturn VoodooI2CHIDDevice::getReport(IOMemoryDescriptor* report, IOHIDReportType reportType, IOOptionBits options) {
    if (reportType != kIOHIDReportTypeFeature && reportType != kIOHIDReportTypeInput)
        return kIOReturnBadArgument;

    UInt8 args[3];
    IOReturn ret;
    int args_len = 0;
    UInt16 read_register = hid_descriptor.wDataRegister;
    UInt8 report_id = options & 0xFF;
    UInt8 raw_report_type = (reportType == kIOHIDReportTypeFeature) ? 0x03 : 0x01;

    UInt8* buffer = (UInt8*)IOMalloc(report->getLength()+2);


    if (report_id >= 0x0F) {
        args[args_len++] = report_id;
        report_id = 0x0F;
    }

    args[args_len++] = read_register & 0xFF;
    args[args_len++] = read_register >> 8;

    UInt8 length = 4;

    VoodooI2CHIDDeviceCommand* command = (VoodooI2CHIDDeviceCommand*)IOMalloc(4 + args_len);
    memset(command, 0, 4+args_len);
    command->c.reg = hid_descriptor.wCommandRegister;
    command->c.opcode = 0x02;
    command->c.report_type_id = report_id | raw_report_type << 4;

    UInt8* raw_command = (UInt8*)command;

    memcpy(raw_command + length, args, args_len);
    length += args_len;
    ret = api->writeReadI2C(raw_command, length, buffer, report->getLength()+2);

    report->writeBytes(0, buffer+2, report->getLength());

    IOFree(buffer, report->getLength()+2);
    IOFree(command, 4+args_len);

    return ret;
}

void VoodooI2CHIDDevice::interruptOccured(OSObject* owner, IOInterruptEventSource* src, int intCount) {
    if (!awake)
        return;

    command_gate->attemptAction(OSMemberFunctionCast(IOCommandGate::Action, this, &VoodooI2CHIDDevice::getInputReport));

    if (apic_alias) {
        alias_irq_count++;
        drainAlias();
    }
}

VoodooI2CHIDDevice* VoodooI2CHIDDevice::probe(IOService* provider, SInt32* score) {
    if (!super::probe(provider, score))
        return NULL;

    name = getMatchedName(provider);

    acpi_device = OSDynamicCast(IOACPIPlatformDevice, provider->getProperty("acpi-device"));
    //acpi_device->retain();

    if (!acpi_device) {
        IOLog("%s::%s Could not get ACPI device\n", getName(), name);
        return NULL;
    }

    // Sometimes an I2C HID will have power state methods, lets turn it on in case

    acpi_device->evaluateObject("_PS0");

    api = OSDynamicCast(VoodooI2CDeviceNub, provider);
    //api->retain();

    if (!api) {
        IOLog("%s::%s Could not get VoodooI2C API access\n", getName(), name);
        return NULL;
    }

    if (getHIDDescriptorAddress() != kIOReturnSuccess) {
        IOLog("%s::%s Could not get HID descriptor\n", getName(), name);
        return NULL;
    }

    if (getHIDDescriptor() != kIOReturnSuccess) {
        IOLog("%s::%s Could not get HID descriptor\n", getName(), name);
        return NULL;
    }

    return this;
}

void VoodooI2CHIDDevice::releaseResources() {
    if (command_gate) {
        command_gate->disable();
        work_loop->removeEventSource(command_gate);
        OSSafeReleaseNULL(command_gate);
    }

    stopInterrupt();

    teardownApicAlias();

    if (interrupt_simulator) {
        work_loop->removeEventSource(interrupt_simulator);
        OSSafeReleaseNULL(interrupt_simulator);
    }

    if (interrupt_source) {
        work_loop->removeEventSource(interrupt_source);
        OSSafeReleaseNULL(interrupt_source);
    }

    if (work_loop) {
        OSSafeReleaseNULL(work_loop);
    }

    if (acpi_device) {
        OSSafeReleaseNULL(acpi_device);
    }

    if (api) {
        if (api->isOpen(this))
            api->close(this);
        OSSafeReleaseNULL(api);
    }
}

IOReturn VoodooI2CHIDDevice::resetHIDDevice() {
    return command_gate->runAction(OSMemberFunctionCast(IOCommandGate::Action, this, &VoodooI2CHIDDevice::resetHIDDeviceGated));
}

IOReturn VoodooI2CHIDDevice::resetHIDDeviceGated() {
    setHIDPowerState(kVoodooI2CStateOn);

    VoodooI2CHIDDeviceCommand command;
    command.c.reg = hid_descriptor.wCommandRegister;
    command.c.opcode = 0x01;
    command.c.report_type_id = 0;

    api->writeI2C(command.data, 4);

    if (quirks & I2C_HID_QUIRK_NO_IRQ_AFTER_RESET) {
        IOSleep(100);
    } else {
        // Device is required to complete a host-initiated reset in at most 5 seconds. We give it 12 as Linux quirks don't handle some devices.

        AbsoluteTime absolute_time, deadline;
        nanoseconds_to_absolutetime(12000000000, &absolute_time);
        clock_absolutetime_interval_to_deadline(absolute_time, &deadline);

        IOReturn sleep = command_gate->commandSleep(&reset_event, deadline, THREAD_UNINT);

        if (sleep == THREAD_TIMED_OUT) {
            IOLog("%s::%s Timeout waiting for device to complete host initiated reset\n", getName(), name);
            return kIOReturnTimeout;
        } else if (sleep == THREAD_AWAKENED) {
            IOLog("%s::%s Device initiated reset accomplished\n", getName(), name);
        }
    }

    return kIOReturnSuccess;
}

IOReturn VoodooI2CHIDDevice::setHIDPowerState(VoodooI2CState state) {
    VoodooI2CHIDDeviceCommand command;
    IOReturn ret = kIOReturnSuccess;
    int attempts = 5;
    do {
        command.c.reg = hid_descriptor.wCommandRegister;
        command.c.opcode = 0x08;
        command.c.report_type_id = state ? I2C_HID_PWR_ON : I2C_HID_PWR_SLEEP;

        ret = api->writeI2C(command.data, 4);
        IOSleep(100);
    } while (ret != kIOReturnSuccess && --attempts >= 0);
    return ret;
}

IOReturn VoodooI2CHIDDevice::setReport(IOMemoryDescriptor* report, IOHIDReportType reportType, IOOptionBits options) {
    if (reportType != kIOHIDReportTypeFeature && reportType != kIOHIDReportTypeOutput)
        return kIOReturnBadArgument;

    UInt16 data_register = hid_descriptor.wDataRegister;
    UInt8 raw_report_type = (reportType == kIOHIDReportTypeFeature) ? 0x03 : 0x02;
    UInt8 idx = 0;
    UInt16 size;
    UInt16 arguments_length;
    UInt8 report_id = options & 0xFF;
    UInt16 report_length = report->getLength();
    UInt8* buffer = (UInt8*)IOMalloc(report_length);
    UInt8* orig_buffer = buffer;
    
    report->readBytes(0, buffer, report_length);
    if(report_id == buffer[0]){
        buffer++;
        report_length--;
    }
    size = 2 +
    (report_id ? 1 : 0)     /* reportID */ +
    report_length     /* buf */;

    arguments_length = (report_id >= 0x0F ? 1 : 0)  /* optional third byte */ +
    2                                               /* dataRegister */ +
    size                                            /* args */;

    UInt8* arguments = (UInt8*)IOMalloc(arguments_length);
    memset(arguments, 0, arguments_length);

    if (report_id >= 0x0F) {
        arguments[idx++] = report_id;
        report_id = 0x0F;
    }

    arguments[idx++] = data_register & 0xFF;
    arguments[idx++] = data_register >> 8;

    arguments[idx++] = size & 0xFF;
    arguments[idx++] = size >> 8;

    if (report_id)
        arguments[idx++] = report_id;

    memcpy(&arguments[idx], buffer, report_length);

    UInt8 length = 4;

    VoodooI2CHIDDeviceCommand* command = (VoodooI2CHIDDeviceCommand*)IOMalloc(4 + arguments_length);
    memset(command, 0, 4+arguments_length);
    command->c.reg = hid_descriptor.wCommandRegister;
    command->c.opcode = 0x03;
    command->c.report_type_id = report_id | raw_report_type << 4;

    UInt8* raw_command = (UInt8*)command;

    memcpy(raw_command + length, arguments, arguments_length);
    length += arguments_length;
    IOReturn ret = api->writeI2C(raw_command, length);
    IOSleep(10);
    IOFree(command, 4+arguments_length);
    IOFree(arguments, arguments_length);
    IOFree(orig_buffer, report->getLength());

    return ret;
}

void VoodooI2CHIDDevice::lookupQuirks() {
    quirks = 0;
    for (size_t n = 0; i2c_hid_quirks[n].idVendor; n++) {
        if (i2c_hid_quirks[n].idVendor == hid_descriptor.wVendorID &&
            (i2c_hid_quirks[n].idProduct == HID_ANY_ID ||
             i2c_hid_quirks[n].idProduct == hid_descriptor.wProductID)) {
            quirks = i2c_hid_quirks[n].quirks;
        }
    }
}

IOReturn VoodooI2CHIDDevice::setPowerState(unsigned long whichState, IOService* whatDevice) {
    if (whatDevice != this)
        return kIOReturnInvalid;
    if (whichState == 0) {
        if (awake) {
            setHIDPowerState(kVoodooI2CStateOff);

            stopInterrupt();

            IOLog("%s::%s Going to sleep\n", getName(), name);
            awake = false;
        }
    } else {
        if (!awake) {
            awake = true;

            startInterrupt();

            if (quirks & I2C_HID_QUIRK_RESET_ON_RESUME) {
                resetHIDDevice();
            } else {
                setHIDPowerState(kVoodooI2CStateOn);
            }

            IOLog("%s::%s Woke up\n", getName(), name);
        }
    }
    return kIOPMAckImplied;
}

bool VoodooI2CHIDDevice::handleStart(IOService* provider) {
    if (!IOHIDDevice::handleStart(provider)) {
        return false;
    }

    work_loop = getWorkLoop();

    if (!work_loop) {
        IOLog("%s::%s Could not get work loop\n", getName(), name);
        goto exit;
    }

    work_loop->retain();

    command_gate = IOCommandGate::commandGate(this);
    if (!command_gate || (work_loop->addEventSource(command_gate) != kIOReturnSuccess)) {
        IOLog("%s::%s Could not open command gate\n", getName(), name);
        goto exit;
    }

    acpi_device->retain();
    api->retain();

    if (!api->open(this)) {
        IOLog("%s::%s Could not open API\n", getName(), name);
        goto exit;
    }

    interrupt_source = IOInterruptEventSource::interruptEventSource(this, OSMemberFunctionCast(IOInterruptEventAction, this, &VoodooI2CHIDDevice::interruptOccured), api, 0);
    if (interrupt_source) {
        work_loop->addEventSource(interrupt_source);
    } else {
        IOLog("%s::%s Warning: Could not get interrupt event source, using polling instead\n", getName(), name);
        interrupt_simulator = IOTimerEventSource::timerEventSource(this, OSMemberFunctionCast(IOTimerEventSource::Action, this, &VoodooI2CHIDDevice::simulateInterrupt));

        if (!interrupt_simulator) {
            IOLog("%s::%s Could not get timer event source\n", getName(), name);
            goto exit;
        }

        work_loop->addEventSource(interrupt_simulator);
    }

    if (interrupt_source)
        setupApicAlias();

    startInterrupt();

    lookupQuirks();
    resetHIDDevice();


    PMinit();
    api->joinPMtree(this);
    registerPowerDriver(this, VoodooI2CIOPMPowerStates, kVoodooI2CIOPMNumberPowerStates);

    // Give the reset a bit of time so that IOHIDDevice doesnt happen to start requesting the report
    // descriptor before the driver is ready

    IOSleep(100);

    return true;
exit:
    releaseResources();
    return false;
}

bool VoodooI2CHIDDevice::start(IOService* provider) {
    if (!super::start(provider))
        return false;

    ready_for_input = true;

    setProperty("VoodooI2CServices Supported", kOSBooleanTrue);

    return true;
}

void VoodooI2CHIDDevice::stop(IOService* provider) {
    IOLockLock(client_lock);
    for(;;) {
        if (!clients->getCount()) {
            break;
        }

        IOLockSleep(client_lock, &client_lock, THREAD_UNINT);
    }
    IOLockUnlock(client_lock);

    releaseResources();
    OSSafeReleaseNULL(clients);
    PMstop();
    super::stop(provider);
}

IOReturn VoodooI2CHIDDevice::newReportDescriptor(IOMemoryDescriptor** descriptor) const {
    if (!hid_descriptor.wReportDescLength) {
        IOLog("%s::%s Invalid report descriptor size\n", getName(), name);
        return kIOReturnDeviceError;
    }

    VoodooI2CHIDDeviceCommand command;
    command.c.reg = hid_descriptor.wReportDescRegister;

    UInt8* buffer = reinterpret_cast<UInt8*>(IOMalloc(hid_descriptor.wReportDescLength));
    memset(buffer, 0, hid_descriptor.wReportDescLength);

    if (api->writeReadI2C(command.data, 2, buffer, hid_descriptor.wReportDescLength) != kIOReturnSuccess) {
        IOLog("%s::%s Could not get report descriptor\n", getName(), name);
        IOFree(buffer, hid_descriptor.wReportDescLength);
        return kIOReturnIOError;
    }

    IOBufferMemoryDescriptor* report_descriptor = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, 0, hid_descriptor.wReportDescLength);

    if (!report_descriptor) {
        IOLog("%s::%s Could not allocated buffer for report descriptor\n", getName(), name);
        return kIOReturnNoResources;
    }

    report_descriptor->writeBytes(0, buffer, hid_descriptor.wReportDescLength);
    *descriptor = report_descriptor;

    IOFree(buffer, hid_descriptor.wReportDescLength);

    return kIOReturnSuccess;
}

OSNumber* VoodooI2CHIDDevice::newVendorIDNumber() const {
    return OSNumber::withNumber(hid_descriptor.wVendorID, 16);
}

OSNumber* VoodooI2CHIDDevice::newProductIDNumber() const {
    return OSNumber::withNumber(hid_descriptor.wProductID, 16);
}

OSNumber* VoodooI2CHIDDevice::newVersionNumber() const {
    return OSNumber::withNumber(hid_descriptor.wVersionID, 16);
}

OSString* VoodooI2CHIDDevice::newTransportString() const {
    return OSString::withCString("I2C");
}

OSString* VoodooI2CHIDDevice::newManufacturerString() const {
    return OSString::withCString("Apple");
}

void VoodooI2CHIDDevice::simulateInterrupt(OSObject* owner, IOTimerEventSource* timer) {
    AbsoluteTime prev_time = last_multi_touch_event;
    if (awake) {
        VoodooI2CHIDDevice::getInputReport();
    }

    if (last_multi_touch_event == 0) {
        interrupt_simulator->setTimeoutMS(INTERRUPT_SIMULATOR_TIMEOUT);
        return;
    }

    IOSleep(1);
    if (last_multi_touch_event != prev_time) {
        interrupt_simulator->setTimeoutMS(INTERRUPT_SIMULATOR_TIMEOUT_BUSY);
        return;
    }

    uint64_t        nsecs;
    AbsoluteTime    cur_time;
    clock_get_uptime(&cur_time);
    SUB_ABSOLUTETIME(&cur_time, &last_multi_touch_event);
    absolutetime_to_nanoseconds(cur_time, &nsecs);
    interrupt_simulator->setTimeoutMS((nsecs > 1500000000) ? INTERRUPT_SIMULATOR_TIMEOUT_IDLE : INTERRUPT_SIMULATOR_TIMEOUT_BUSY);
}

bool VoodooI2CHIDDevice::open(IOService *forClient, IOOptionBits options, void *arg) {
    IOLockLock(client_lock);
    clients->setObject(forClient);
    IOUnlock(client_lock);

    return super::open(forClient, options, arg);
}

void VoodooI2CHIDDevice::close(IOService *forClient, IOOptionBits options) {
    IOLockLock(client_lock);

    for(int i = 0; i < clients->getCount(); i++) {
        OSObject* service = clients->getObject(i);

        if (service == forClient) {
            clients->removeObject(i);
            break;
        }
    }

    IOUnlock(client_lock);

    IOLockWakeup(client_lock, &client_lock, true);

    super::close(forClient, options);
}

void VoodooI2CHIDDevice::startInterrupt() {
    if (is_interrupt_started) {
        return;
    }

    if (interrupt_simulator) {
        interrupt_simulator->setTimeoutMS(200);
        interrupt_simulator->enable();
    } else if (interrupt_source) {
        interrupt_source->enable();
        if (apic_alias) {
            // AppleAPIC has now programmed RTE k; alias RTE 51 onto it before any reset is sent.
            if (programApicAlias()) {
                drain_timer->setTimeoutMS(1);  // catch a line that was already low (no edge)
            } else {
                IOLog("%s::%s APIC alias: programming failed, alias disabled\n", getName(), name);
                apic_alias = false;
            }
        }
    }
    is_interrupt_started = true;
}

void VoodooI2CHIDDevice::stopInterrupt() {
    if (!is_interrupt_started) {
        return;
    }

    if (interrupt_simulator) {
        interrupt_simulator->disable();
    } else if (interrupt_source) {
        if (apic_alias) {
            if (drain_timer)
                drain_timer->cancelTimeout();
            maskApicAlias();
        }
        interrupt_source->disable();
    }
    is_interrupt_started = false;
}

/* ======================================================================
 * APIC alias mode — see VoodooI2CHIDDevice.hpp for the rationale.
 * Only enabled for the Dell ALPS touchpad (HID name DELL099F) when ACPI gave it an
 * IOAPIC input below 48 and the GPIO pad is routed to an IOAPIC input >= 48.
 * ====================================================================== */

#define ALIAS_HID_NAME          "DELL099F"
#define ALIAS_IOAPIC_PHYS       0xFEC00000ULL   // IOAPIC 0 (ACPI MADT)
#define ALIAS_PAD_DW0_PHYS      0xFD6E07C0ULL   // SBREG 0xFD000000 + port 0x6E + PADCFG GPP_B3
#define ALIAS_MAX_READS         16
#define ALIAS_RECHECK_MS        1
#define ALIAS_WATCHDOG_MS       250

#define RTE_LO(n)               (0x10 + 2 * (n))
#define RTE_HI(n)               (0x11 + 2 * (n))
#define RTE_MASKED              (1U << 16)
#define RTE_LEVEL               (1U << 15)
#define RTE_ACTIVE_LOW          (1U << 13)
#define RTE_KEEP_MASK           0x00000FFFU     // vector, delivery mode, destination mode

UInt32 VoodooI2CHIDDevice::ioapicRead(UInt32 reg) {
    ioapic_regs[0] = reg;           // IOREGSEL
    return ioapic_regs[4];          // IOWIN (offset 0x10)
}

void VoodooI2CHIDDevice::ioapicWrite(UInt32 reg, UInt32 value) {
    ioapic_regs[0] = reg;
    ioapic_regs[4] = value;
}

void VoodooI2CHIDDevice::setupApicAlias() {
    apic_alias = false;

    if (strcmp(name, ALIAS_HID_NAME) != 0)
        return;

    OSString* mode = OSDynamicCast(OSString, api->getProperty("Interrupt Mode"));
    if (!mode || !mode->isEqualTo("APIC")) {
        IOLog("%s::%s APIC alias: nub is not in APIC mode, alias not used\n", getName(), name);
        return;
    }

    OSArray* specs = OSDynamicCast(OSArray, acpi_device->getProperty(gIOInterruptSpecifiersKey));
    OSData* spec = specs ? OSDynamicCast(OSData, specs->getObject(0)) : NULL;
    if (!spec || spec->getLength() < 4) {
        IOLog("%s::%s APIC alias: no interrupt specifier\n", getName(), name);
        return;
    }
    alias_src_gsi = *reinterpret_cast<const UInt32*>(spec->getBytesNoCopy());
    if (alias_src_gsi < 16 || alias_src_gsi > 0x2f) {
        IOLog("%s::%s APIC alias: unexpected source GSI %u\n", getName(), name, alias_src_gsi);
        return;
    }

    IOMemoryDescriptor* md = IOMemoryDescriptor::withPhysicalAddress(ALIAS_PAD_DW0_PHYS, 8, kIODirectionIn);
    if (md) {
        pad_map = md->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly);
        md->release();
    }
    md = IOMemoryDescriptor::withPhysicalAddress(ALIAS_IOAPIC_PHYS, 0x20, kIODirectionInOut);
    if (md) {
        ioapic_map = md->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapInhibitCache);
        md->release();
    }
    if (!pad_map || !ioapic_map) {
        IOLog("%s::%s APIC alias: MMIO mapping failed\n", getName(), name);
        teardownApicAlias();
        return;
    }
    pad_dw0 = reinterpret_cast<volatile UInt32*>(pad_map->getVirtualAddress());
    ioapic_regs = reinterpret_cast<volatile UInt32*>(ioapic_map->getVirtualAddress());

    UInt32 dw0 = pad_dw0[0];
    UInt32 dw1 = pad_dw0[1];
    alias_dst_gsi = dw1 & 0x7F;                       // PADCFG DW1 INTSEL

    ioapic_lock = IOSimpleLockAlloc();
    UInt32 mre = 0;
    if (ioapic_lock) {
        IOInterruptState is = IOSimpleLockLockDisableInterrupt(ioapic_lock);
        mre = (ioapicRead(0x01) >> 16) & 0xFF;        // IOAPIC version: max redirection entry
        IOSimpleLockUnlockEnableInterrupt(ioapic_lock, is);
    }

    IOLog("%s::%s APIC alias: pad DW0=0x%08x DW1=0x%08x src GSI %u -> dst GSI %u, IOAPIC MRE %u\n",
          getName(), name, dw0, dw1, alias_src_gsi, alias_dst_gsi, mre);

    if (!ioapic_lock || !(dw0 & (1U << 20)) || alias_dst_gsi < 48 || alias_dst_gsi > mre) {
        IOLog("%s::%s APIC alias: sanity check failed (IOxAPIC route %u), alias not used\n",
              getName(), name, (dw0 >> 20) & 1);
        teardownApicAlias();
        return;
    }

    drain_timer = IOTimerEventSource::timerEventSource(this, OSMemberFunctionCast(IOTimerEventSource::Action, this, &VoodooI2CHIDDevice::drainTimerFired));
    if (!drain_timer || work_loop->addEventSource(drain_timer) != kIOReturnSuccess) {
        IOLog("%s::%s APIC alias: could not create drain timer\n", getName(), name);
        OSSafeReleaseNULL(drain_timer);
        teardownApicAlias();
        return;
    }

    apic_alias = true;
    setProperty("apic-alias", kOSBooleanTrue);
    setProperty("apic-alias-src-gsi", alias_src_gsi, 32);
    setProperty("apic-alias-dst-gsi", alias_dst_gsi, 32);
}

bool VoodooI2CHIDDevice::programApicAlias() {
    if (!ioapic_regs || !ioapic_lock)
        return false;

    bool ok = false;
    UInt32 lo_k = 0, hi_k = 0, lo_new = 0;

    for (int attempt = 0; attempt < 2 && !ok; attempt++) {
        IOInterruptState is = IOSimpleLockLockDisableInterrupt(ioapic_lock);

        lo_k = ioapicRead(RTE_LO(alias_src_gsi));
        hi_k = ioapicRead(RTE_HI(alias_src_gsi));

        UInt32 vector = lo_k & 0xFF;
        UInt32 delivery = (lo_k >> 8) & 0x7;
        bool remappable = (hi_k >> 16) & 1;            // RTE bit 48: interrupt-remapping format

        if (vector < 0x10 || delivery != 0 || remappable) {
            IOSimpleLockUnlockEnableInterrupt(ioapic_lock, is);
            IOLog("%s::%s APIC alias: RTE %u not usable (lo 0x%08x hi 0x%08x)\n", getName(), name, alias_src_gsi, lo_k, hi_k);
            return false;
        }

        // active-low, edge-triggered, same vector/destination as RTE k
        lo_new = (lo_k & RTE_KEEP_MASK) | RTE_ACTIVE_LOW;

        ioapicWrite(RTE_LO(alias_dst_gsi), lo_new | RTE_MASKED);   // mask while updating
        ioapicWrite(RTE_HI(alias_dst_gsi), hi_k);
        ioapicWrite(RTE_LO(alias_dst_gsi), lo_new);
        ioapicWrite(RTE_LO(alias_src_gsi), lo_k | RTE_MASKED);     // silence the spare input

        UInt32 rb_lo = ioapicRead(RTE_LO(alias_dst_gsi));
        UInt32 rb_hi = ioapicRead(RTE_HI(alias_dst_gsi));
        UInt32 rb_k = ioapicRead(RTE_LO(alias_src_gsi));

        IOSimpleLockUnlockEnableInterrupt(ioapic_lock, is);

        // Delivery status (bit 12) and remote IRR (bit 14) are read-only; ignore them.
        ok = ((rb_lo & ~0x5000U) == lo_new) && (rb_hi == hi_k) && (rb_k & RTE_MASKED);
    }

    IOLog("%s::%s APIC alias: RTE %u lo 0x%08x hi 0x%08x -> RTE %u lo 0x%08x (%s)\n",
          getName(), name, alias_src_gsi, lo_k, hi_k, alias_dst_gsi, lo_new, ok ? "ok" : "verify failed");
    return ok;
}

void VoodooI2CHIDDevice::maskApicAlias() {
    if (!ioapic_regs || !ioapic_lock || !alias_dst_gsi)
        return;
    IOInterruptState is = IOSimpleLockLockDisableInterrupt(ioapic_lock);
    UInt32 lo = ioapicRead(RTE_LO(alias_dst_gsi));
    ioapicWrite(RTE_LO(alias_dst_gsi), lo | RTE_MASKED);
    IOSimpleLockUnlockEnableInterrupt(ioapic_lock, is);
}

bool VoodooI2CHIDDevice::aliasLineAsserted() {
    // GPIORXSTATE (bit 1) is the raw pad level, unaffected by RXINV. The line is active-low.
    return pad_dw0 && ((pad_dw0[0] & 0x2) == 0);
}

void VoodooI2CHIDDevice::drainAlias() {
    if (!apic_alias || !awake)
        return;

    UInt32 reads = 0;
    while (reads < ALIAS_MAX_READS && aliasLineAsserted()) {
        command_gate->attemptAction(OSMemberFunctionCast(IOCommandGate::Action, this, &VoodooI2CHIDDevice::getInputReport));
        reads++;
    }
    alias_drain_reads += reads;

    // Still low after the cap: yield the work loop briefly and continue; otherwise arm the slow watchdog.
    drain_timer->setTimeoutMS(aliasLineAsserted() ? ALIAS_RECHECK_MS : ALIAS_WATCHDOG_MS);
}

void VoodooI2CHIDDevice::drainTimerFired(OSObject* owner, IOTimerEventSource* timer) {
    if (!apic_alias || !awake)
        return;

    static UInt32 ticks = 0;
    if ((++ticks & 0x1F) == 0) {   // refresh diagnostics every ~8 s of idle watchdog ticks
        setProperty("apic-alias-irqs", alias_irq_count, 32);
        setProperty("apic-alias-drain-reads", alias_drain_reads, 32);
    }

    drainAlias();
}

void VoodooI2CHIDDevice::teardownApicAlias() {
    if (drain_timer) {
        drain_timer->cancelTimeout();
        if (work_loop)
            work_loop->removeEventSource(drain_timer);
        OSSafeReleaseNULL(drain_timer);
    }
    if (apic_alias)
        maskApicAlias();
    apic_alias = false;
    pad_dw0 = NULL;
    ioapic_regs = NULL;
    OSSafeReleaseNULL(pad_map);
    OSSafeReleaseNULL(ioapic_map);
    if (ioapic_lock) {
        IOSimpleLockFree(ioapic_lock);
        ioapic_lock = NULL;
    }
}
