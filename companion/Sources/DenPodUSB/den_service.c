#include "den_service.h"
#include <IOKit/IOCFPlugIn.h>
#include <IOKit/usb/IOUSBLib.h>

/* Use the device control pipe without detaching the mass storage driver.
 * The caller has already matched this exact ancestor of the selected disk. */
int32_t den_service_request(uint32_t device, uint8_t action, uint8_t reply[16])
{
    IOCFPlugInInterface **plugin = NULL;
    IOUSBDeviceInterface320 **usb = NULL;
    SInt32 score = 0;
    IOUSBDevRequestTO request = {
        .bmRequestType = 0xc0, .bRequest = 0xe0, .wValue = action,
        .wIndex = 0x5044, .wLength = 16, .pData = reply,
        .noDataTimeout = 15000, .completionTimeout = 25000
    };
    if (!device || !reply || action < 1 || action > 3)
        return kIOReturnBadArgument;
    IOReturn result = IOCreatePlugInInterfaceForService(device,
        kIOUSBDeviceUserClientTypeID, kIOCFPlugInInterfaceID, &plugin, &score);
    if (result != kIOReturnSuccess)
        return result;
    if (!plugin)
        return kIOReturnUnsupported;
    HRESULT query = (*plugin)->QueryInterface(plugin,
        CFUUIDGetUUIDBytes(kIOUSBDeviceInterfaceID320), (LPVOID *)&usb);
    (*plugin)->Release(plugin);
    if (query != S_OK || !usb)
        return kIOReturnUnsupported;
    result = (*usb)->DeviceRequestTO(usb, &request);
    (*usb)->Release(usb);
    if (result == kIOReturnSuccess && request.wLenDone != 16)
        return kIOReturnUnderrun;
    return result;
}
